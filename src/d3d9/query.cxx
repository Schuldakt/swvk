/// @file query.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Direct3D 9 queries
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <cstring>

#include <com/guid.hxx>
#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_child.hxx>
#include <d3d9/include.hxx>
#include <d3d9/query.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/frame_calls.hxx>
#include <swtor-vk/gpu_event.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/flush.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// What Microsoft's runtime answers. Tools use it to optimize the order of vertices.
constexpr D3DDEVINFO_VCACHE kVertexCache = {
 .Pattern     = MAKEFOURCC('C', 'A', 'C', 'H'),
 .OptMethod   = 1U,
 .CacheSize   = 16U,
 .MagicNumber = 7U,
};

} // namespace

D3D9Query::D3D9Query(D3D9DeviceEx* device, D3DQUERYTYPE queryType)
    : D3D9DeviceChild<IDirect3DQuery9>(device)
    , m_query_type(queryType) {
  const Rc<SwvkDevice>& backend = device->getSwvkDevice();

  switch (queryType) {
    case D3DQUERYTYPE_VCACHE:
    case D3DQUERYTYPE_TIMESTAMPFREQ: break;

    case D3DQUERYTYPE_EVENT        : m_event = backend->createGpuEvent(); break;

    case D3DQUERYTYPE_OCCLUSION:
      m_queries[0] = backend->createGpuQuery(VK_QUERY_TYPE_OCCLUSION, VK_QUERY_CONTROL_PRECISE_BIT);
      break;

    case D3DQUERYTYPE_TIMESTAMP:
      m_queries[0] = backend->createGpuQuery(VK_QUERY_TYPE_TIMESTAMP, 0U);
      break;

    case D3DQUERYTYPE_TIMESTAMPDISJOINT:
      for (Rc<SwvkQuery>& query : m_queries) {
        query = backend->createGpuQuery(VK_QUERY_TYPE_TIMESTAMP, 0U);
      }
      break;

    default:
      throw SwvkError(
        str::format("D3D9Query: Unsupported query type ", static_cast<uint32t>(queryType)));
  }
}

auto STDMETHODCALLTYPE D3D9Query::QueryInterface(REFIID riid, void** ppvObject) -> HRESULT {
  if (ppvObject == nullptr) {
    return E_POINTER;
  }

  *ppvObject = nullptr;

  if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DQuery9)) {
    *ppvObject = ref<IDirect3DQuery9>(this);
    return S_OK;
  }

  if (logQueryInterfaceError(__uuidof(IDirect3DQuery9), riid)) {
    Logger::warn("D3D9Query::QueryInterface: Unknown interface query");
    Logger::warn(str::format(riid));
  }

  return E_NOINTERFACE;
}

auto STDMETHODCALLTYPE D3D9Query::GetType() -> D3DQUERYTYPE {
  return m_query_type;
}

auto STDMETHODCALLTYPE D3D9Query::GetDataSize() -> DWORD {
  // Only the types that can be created. Nothing else ever gets here.
  switch (m_query_type) {
    case D3DQUERYTYPE_VCACHE           : return sizeof(D3DDEVINFO_VCACHE);
    case D3DQUERYTYPE_OCCLUSION        : return sizeof(DWORD);
    case D3DQUERYTYPE_EVENT            :
    case D3DQUERYTYPE_TIMESTAMPDISJOINT: return sizeof(BOOL);
    case D3DQUERYTYPE_TIMESTAMP        :
    case D3DQUERYTYPE_TIMESTAMPFREQ    : return sizeof(UINT64);
    default                            : return 0U;
  }
}

auto STDMETHODCALLTYPE D3D9Query::Issue(DWORD dwIssueFlags) -> HRESULT {
  const auto Timer = parent()->timeCall(SwvkFrameCall::kIssueQuery);

  // Note: No need to submit to CS if we don't do anything!
  if (dwIssueFlags == D3DISSUE_BEGIN) {
    if (isBeginnable()) {
      if (m_state == D3D9QueryState::kBegun && isEndable()) {
        m_reset_counter.fetch_add(1U);
        parent()->endQuery(*this);
      }

      parent()->beginQuery(*this);

      m_state = D3D9QueryState::kBegun;
    }
  } else {
    if (isEndable()) {
      if (m_state != D3D9QueryState::kBegun && isBeginnable()) {
        parent()->beginQuery(*this);
      }

      m_reset_counter.fetch_add(1U);

      parent()->endQuery(*this);
    }

    m_state = D3D9QueryState::kEnded;
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9Query::GetData(void* pData, DWORD dwSize, DWORD dwGetDataFlags)
  -> HRESULT {
  const auto Timer  = parent()->timeCall(SwvkFrameCall::kGetQueryData);
  const auto Lock   = parent()->lockDevice();

  const bool bFlush = (dwGetDataFlags & D3DGETDATA_FLUSH) != 0U;

  if (parent()->isDeviceLost()) [[unlikely]] {
    return bFlush ? D3DERR_DEVICELOST : S_FALSE;
  }

  if (m_state == D3D9QueryState::kCached) {
    // Query data was already retrieved once. Use cached query data to prevent having to check the
    // VK event and having to iterate over the VK queries again.
    copyCachedData(pData, dwSize);
    return D3D_OK;
  }

  const HRESULT Result = getQueryData(pData, dwSize);

  // If we get S_FALSE and it's not from the fact they didn't call end, do some flushy stuff...
  if (bFlush && Result == S_FALSE && m_state != D3D9QueryState::kBegun) {
    notifyStall();
    parent()->considerFlush(GpuFlushType::kImplicitSynchronization);
  }

  return Result;
}

auto D3D9Query::getQueryData(void* data, DWORD size) -> HRESULT {
  // Let the game know that calling end might be a good idea...
  if (m_state == D3D9QueryState::kBegun) {
    return S_FALSE;
  }

  if (data == nullptr && size != 0U) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // The game forgot to even issue the query! Let's do it for them... This will issue both the
  // begin, and the end.
  if (m_state == D3D9QueryState::kInitial) {
    Issue(D3DISSUE_END);
  }

  if (m_reset_counter.load() != 0U) {
    return S_FALSE;
  }

  if (isEvent()) {
    return getEventData(data);
  }

  dakt::array<SwvkQueryData, kMaxGpuQueries> queryData = {};

  for (usize i = 0U; i < kMaxGpuQueries && m_queries[i] != nullptr; i++) {
    const SwvkGpuQueryStatus Status = m_queries[i]->getData(queryData[i]);

    if (Status == SwvkGpuQueryStatus::kInvalid || Status == SwvkGpuQueryStatus::kFailed) {
      return D3DERR_INVALIDCALL;
    }

    if (Status == SwvkGpuQueryStatus::kPending) {
      return S_FALSE;
    }
  }

  if (data == nullptr) {
    return D3D_OK;
  }

  switch (m_query_type) {
    case D3DQUERYTYPE_VCACHE   : cacheData(kVertexCache); break;

    case D3DQUERYTYPE_OCCLUSION: cacheData(static_cast<DWORD>(queryData[0].value)); break;

    case D3DQUERYTYPE_TIMESTAMP: cacheData(UINT64{queryData[0].value}); break;

    case D3DQUERYTYPE_TIMESTAMPDISJOINT:
      cacheData(BOOL{queryData[0].value < queryData[1].value});
      break;

    case D3DQUERYTYPE_TIMESTAMPFREQ: cacheData(getTimestampFrequency()); break;

    default                        : break;
  }

  copyCachedData(data, size);

  m_state = D3D9QueryState::kCached;
  return D3D_OK;
}

auto D3D9Query::getEventData(void* data) -> HRESULT {
  const SwvkGpuEventStatus Status = m_event->test();

  if (Status == SwvkGpuEventStatus::kInvalid) {
    return D3DERR_INVALIDCALL;
  }

  const bool bSignaled = Status == SwvkGpuEventStatus::kSignaled;

  if (data != nullptr) {
    *static_cast<BOOL*>(data) = BOOL{bSignaled};
  }

  if (!bSignaled) {
    return S_FALSE;
  }

  m_state = D3D9QueryState::kCached;
  return D3D_OK;
}

void D3D9Query::copyCachedData(void* data, DWORD size) const noexcept {
  if (data == nullptr || size == 0U) [[unlikely]] {
    return;
  }

  if (isEvent()) {
    // Only the lowest byte, the application may have asked for less than a BOOL
    *static_cast<bool*>(data) = true;
  } else {
    dakt::memcpy(data, m_data_cache.data(), dakt::min(usize{size}, m_data_cache.size()));
  }
}

template <typename T> void D3D9Query::cacheData(const T& value) noexcept {
  static_assert(sizeof(T) <= sizeof(m_data_cache));
  dakt::memcpy(m_data_cache.data(), &value, sizeof(T));
}

auto D3D9Query::getTimestampFrequency() const noexcept -> UINT64 {
  constexpr float               kNanosecondsPerSecond = 1'000'000'000.0F;

  const VkPhysicalDeviceLimits& limits =
    parent()->getSwvkDevice()->properties().core.properties.limits;
  return static_cast<UINT64>(kNanosecondsPerSecond / limits.timestampPeriod);
}

void D3D9Query::begin(SwvkContext& context) {
  if (m_query_type == D3DQUERYTYPE_OCCLUSION) {
    context.beginQuery(m_queries[0]);
  } else if (m_query_type == D3DQUERYTYPE_TIMESTAMPDISJOINT) {
    context.writeTimestamp(m_queries[1]);
  }
}

void D3D9Query::end(SwvkContext& context) {
  switch (m_query_type) {
    case D3DQUERYTYPE_TIMESTAMP:
    case D3DQUERYTYPE_TIMESTAMPDISJOINT: context.writeTimestamp(m_queries[0]); break;

    case D3DQUERYTYPE_OCCLUSION        : context.endQuery(m_queries[0]); break;

    case D3DQUERYTYPE_EVENT            : context.signalGpuEvent(m_event); break;

    default                            : break;
  }

  m_reset_counter.fetch_sub(1U);
}

auto D3D9Query::isBeginnable() const noexcept -> bool {
  return m_query_type == D3DQUERYTYPE_OCCLUSION || m_query_type == D3DQUERYTYPE_TIMESTAMPDISJOINT;
}

auto D3D9Query::isEndable() const noexcept -> bool {
  return isBeginnable()
         || m_query_type
         == D3DQUERYTYPE_TIMESTAMP
         || m_query_type
         == D3DQUERYTYPE_EVENT;
}

void D3D9Query::notifyStall() noexcept {
  // Half of the last times
  constexpr uint32t kStallThreshold  = 16U;

  m_stall_mask                      |= 1U;
  m_stall_flag                       = m_stall_flag || bit::popCnt(m_stall_mask) >= kStallThreshold;
}

auto D3D9Query::checkSupport(const D3D9DeviceEx& device, D3DQUERYTYPE queryType) noexcept
  -> HRESULT {
  switch (queryType) {
    case D3DQUERYTYPE_VCACHE           : return device.supportsVCacheQuery() ? D3D_OK : D3DERR_NOTAVAILABLE;

    case D3DQUERYTYPE_EVENT            :
    case D3DQUERYTYPE_OCCLUSION        :
    case D3DQUERYTYPE_TIMESTAMP        :
    case D3DQUERYTYPE_TIMESTAMPDISJOINT:
    case D3DQUERYTYPE_TIMESTAMPFREQ    : return D3D_OK;

    default                            : return D3DERR_NOTAVAILABLE;
  }
}

DAKTLIB_END_NAMESPACE_SWVK
