/// @file device.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The Direct3D 9 device
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstring>
#include <exception>
#include <iterator>
#include <memory>
#include <span>
#include <utility>

#include <com/guid.hxx>
#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/constant_buffer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_child.hxx>
#include <d3d9/dlaa.hxx>
#include <d3d9/include.hxx>
#include <d3d9/known_pipelines.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/state.hxx>
#include <d3d9/timed_device.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/frame_calls.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <swtor-vk/paged_resource.hxx>
#include <swtor-vk/staging.hxx>
#include <sync/signal.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/flush.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns Pointer into mapped memory. The offset may be out of range, as long as nobody follows
///          the pointer.
auto offsetPointer(void* base, uint32t offset) noexcept -> void* {
  return dakt::next(static_cast<char*>(base), ptrdifft{offset});
}

/// @brief Creates all constant buffers
template <usize... Index>
auto makeConstantBuffers(D3D9DeviceEx& device, dakt::index_sequence<Index...> /*indices*/)
  -> dakt::array<D3D9ConstantBuffer, sizeof...(Index)> {
  return {D3D9ConstantBuffer(device, static_cast<D3D9ConstantBufferIndex>(Index))...};
}

} // namespace

auto getDeviceInterface(D3D9DeviceEx* device) noexcept -> IDirect3DDevice9Ex* {
  return device->getInterface();
}

auto getFrameDiagnostics(const D3D9DeviceEx* device) noexcept -> SwvkFrameDiagnostics* {
  return device->getSwvkDevice()->diagnostics();
}

void D3D9VbSlotTracking::markNeedsUpload(
  dakt::span<const D3D9VertexBufferBinding, caps::kMaxStreams> bindings,
  const D3D9CommonBuffer&                                      buffer) noexcept {
  for (const uint32t Slot : bit::BitMask(uint32t{bound})) {
    if (getCommonBuffer(bindings[Slot].vertexBuffer) == &buffer) {
      needsUpload = static_cast<uint16t>(needsUpload | (1U << Slot));
    }
  }
}

D3D9DeviceEx::D3D9DeviceEx(D3D9Adapter&                 adapter,
                           D3DDEVTYPE                   deviceType,
                           HWND                         focusWindow,
                           DWORD                        behaviorFlags,
                           Rc<SwvkDevice>               device,
                           dakt::unique_ptr<SwvkNgxApi> ngxApi)
    : m_options(device->adapter().ptr(), device->instance()->config())
    , m_device_type(deviceType)
    , m_window(focusWindow)
    , m_behavior_flags(behaviorFlags)
    , m_adapter(&adapter)
    , m_device(dakt::move(device))
    , m_dlaa(D3D9Dlaa::isNeeded(m_options, m_device->instance()->ngxLibrary().has_value())
               ? dakt::make_unique<D3D9Dlaa>(m_device, m_options, dakt::move(ngxApi))
               : nullptr)
    , m_ff_modules(m_options.forceSampleRateShading)
    , m_constant_buffers(
        makeConstantBuffers(*this, dakt::make_index_sequence<kD3D9ConstantBufferCount>()))
    , m_staging_buffer(m_device, kStagingBufferSize)
    , m_staging_buffer_fence(makeRc<sync::Fence>())
    , m_multithread((behaviorFlags & D3DCREATE_MULTITHREADED) != 0U)
    , m_cs_thread(m_device, m_device->createContext())
    , m_cs_chunk(allocCsChunk())
    , m_submission_fence(makeRc<sync::Fence>())
    , m_flush_tracker(getMaxFlushType()) {
  // This option might lead to long-running submissions
  if (m_options.reproducibleCommandStream) {
    m_device->setSubmissionTimeout(~uint64t{0U});
  }

  emitCs([cDevice = m_device](SwvkContext* context) -> void {
    context->beginRecording(cDevice->createCommandList());

    // Disable logic op once and for all
    context->setLogicOpState(SwvkLogicOpState());
  });

  synchronizeCsThread(SwvkCsThread::kSynchronizeAll);

  // The known pipelines and all images depend on the answer
  if (m_dlaa != nullptr) [[unlikely]] {
    startDlaa();
    applyDlaaActivity(m_dlaa != nullptr && m_dlaa->isActive());
  }

  // Before the first shader, so that nothing else is compiled before them
  m_device->addKnownPipelines(getKnownPipelines());

  // The game binds these without creating them first. They are the largest shaders of all, and
  // upstream only compiles them once something is drawn with them, which takes 0.6 s.
  for (const D3D9ShaderType Stage : {D3D9ShaderType::kVertexShader, D3D9ShaderType::kPixelShader}) {
    m_device->registerShader(m_ff_modules.getShader(Stage));
    m_device->requestCompileShader(m_ff_modules.getShader(Stage));
  }

  initState();

  if (SwvkFrameDiagnostics* pDiagnostics = m_device->diagnostics(); pDiagnostics != nullptr)
    [[unlikely]] {
    m_timed_device = dakt::make_unique<D3D9TimedDevice>(*this, *pDiagnostics);
  }
}

D3D9DeviceEx::~D3D9DeviceEx() {
  // Avoids hanging when in this state, see comment in SwvkDevice::~SwvkDevice.
  if (this_thread::isInModuleDetachment()) {
    return;
  }

  try {
    executeFlush(true);
    synchronizeCsThread(SwvkCsThread::kSynchronizeAll);

    m_device->waitForIdle();

    if (m_dlaa != nullptr) [[unlikely]] {
      stopDlaa();
    }
  } catch (...) {
    // The CS thread may still use the members
    dakt::terminate();
  }
}

auto D3D9DeviceEx::getInterface() noexcept -> IDirect3DDevice9Ex* {
  if (m_timed_device != nullptr) [[unlikely]] {
    return m_timed_device.get();
  }

  return this;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::QueryInterface(REFIID riid, void** ppvObject) -> HRESULT {
  if (ppvObject == nullptr) {
    return E_POINTER;
  }

  *ppvObject             = nullptr;

  const bool bExtendedId = riid == __uuidof(IDirect3DDevice9Ex);

  if (riid
      == __uuidof(IUnknown)
      || riid
      == __uuidof(IDirect3DDevice9)
      || (bExtendedId && isExtended())) {
    *ppvObject = ref(getInterface());
    return S_OK;
  }

  // We want to ignore this if the extended device is queried and we weren't made extended.
  if (bExtendedId) {
    return E_NOINTERFACE;
  }

  if (logQueryInterfaceError(__uuidof(IDirect3DDevice9), riid)) {
    Logger::warn("D3D9DeviceEx::QueryInterface: Unknown interface query");
    Logger::warn(str::format(riid));
  }

  return E_NOINTERFACE;
}

auto STDMETHODCALLTYPE
D3D9DeviceEx::GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* pParameters) -> HRESULT {
  if (pParameters == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  pParameters->AdapterOrdinal = m_adapter->getOrdinal();
  pParameters->BehaviorFlags  = m_behavior_flags;
  pParameters->DeviceType     = m_device_type;
  pParameters->hFocusWindow   = m_window;

  return D3D_OK;
}

auto D3D9DeviceEx::lockBuffer(D3D9CommonBuffer& buffer,
                              UINT              offsetToLock,
                              UINT              sizeToLock,
                              void**            data,
                              DWORD             flags) -> HRESULT {
  const auto Timer = timeCall(SwvkFrameCall::kLockBuffer);
  const auto Lock  = lockDevice();

  if (data == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const D3D9BufferDesc& desc = buffer.desc();
  const D3D9BufferLock  Resolved =
    D3D9CommonBuffer::resolveLock(desc, offsetToLock, sizeToLock, flags, m_options, isDeviceLost());

  if (!buffer.hasCopy() && !restoreBufferCopy(buffer, Resolved.flags)) [[unlikely]] {
    return D3DERR_OUTOFVIDEOMEMORY;
  }

  if (!Resolved.dirtyRange.isDegenerate()) {
    buffer.dirtyRange().conjoin(Resolved.dirtyRange);
    m_vb_slot_tracking.markNeedsUpload(*m_state.vertexBuffers, buffer);
  }

  // If we're not directly mapped, we can rely on needsReadback to tell us whether the buffer is
  // used by anyone else. A buffer that is not has nothing to discard or to wait for.
  const bool bShared =
    buffer.getMapMode() == D3D9CommonBufferMapMode::kDirect || buffer.needsReadback();

  // NOOVERWRITE promises that they will not write in a currently used area. READONLY is only left
  // for managed buffers, which are not directly mapped.
  if (bShared && (Resolved.flags & D3DLOCK_NOOVERWRITE) == 0U) {
    const bool bDiscarded = (Resolved.flags & D3DLOCK_DISCARD) != 0U && discardBuffer(buffer);

    if (!bDiscarded
        && !waitForResource(*buffer.getBuffer(D3D9CommonBufferType::kMapping),
                            buffer.getMappingBufferSequenceNumber(),
                            Resolved.flags)) {
      return D3DERR_WASSTILLDRAWING;
    }

    buffer.setNeedsReadback(false);
  }

  // Use the map pointer of the last discard. This way we don't have to synchronize with the CS
  // thread if the map mode is D3DLOCK_NOOVERWRITE. The offset is not clamped to or affected by the
  // desc size.
  *data          = offsetPointer(buffer.getMappedSlice()->mapPtr(), offsetToLock);

  DWORD mapFlags = buffer.getMapFlags();

  // We need to remove the READONLY flags from the map flags if there was ever a non-readonly
  // upload.
  if ((Resolved.flags & D3DLOCK_READONLY) == 0U) {
    mapFlags &= ~D3DLOCK_READONLY;
  }

  buffer.setMapFlags(Resolved.flags | mapFlags);
  buffer.incrementLockCount();

  return D3D_OK;
}

auto D3D9DeviceEx::restoreBufferCopy(D3D9CommonBuffer& buffer, DWORD flags) -> bool {
  try {
    buffer.createCopy();
  } catch (const SwvkError& e) {
    Logger::error(e.msg());
    return false;
  }

  if (!buffer.hasContents() || (flags & D3DLOCK_DISCARD) != 0U) {
    return true;
  }

  // The application may read, and leave out parts of what it locks. Whoever does this once may do
  // it again, so do not wait another time.
  buffer.keepCopy();
  m_buffer_readbacks += 1U;

  emitCs([cDst    = buffer.getBuffer(D3D9CommonBufferType::kStaging),
          cSrc    = buffer.getBuffer(D3D9CommonBufferType::kReal),
          cLength = VkDeviceSize{buffer.desc().size}](SwvkContext* context) -> void {
    context->copyBuffer(cDst, 0U, cSrc, 0U, cLength);
  });

  buffer.trackMappingBufferSequenceNumber(getCurrentSequenceNumber());

  // Not with the flags of the application: without a copy there is nothing to return early for
  return waitForResource(*buffer.getBuffer(D3D9CommonBufferType::kStaging),
                         buffer.getMappingBufferSequenceNumber(),
                         D3DLOCK_READONLY);
}

void D3D9DeviceEx::releaseBufferCopy(D3D9CommonBuffer& buffer) const noexcept {
  // Each one is a wait for the GPU, so an application that needs many gets no more of them
  constexpr uint32t kMaxReadbacks = 16U;

  if (m_buffer_readbacks < kMaxReadbacks) {
    buffer.releaseCopy();
  }
}

auto D3D9DeviceEx::discardBuffer(D3D9CommonBuffer& buffer) -> bool {
  m_discard_memory_counter += buffer.desc().size;
  throttleAllocation();

  // Allocate a new backing slice for the buffer and set it as the 'new' mapped slice. This assumes
  // that the only way to invalidate a buffer is by mapping it.
  Rc<SwvkResourceAllocation> slice = buffer.discardMapSlice();

  if (slice == nullptr) [[unlikely]] {
    return false;
  }

  emitCs([cBuffer      = buffer.getBuffer(D3D9CommonBufferType::kMapping),
          cBufferSlice = dakt::move(slice)](SwvkContext* context) mutable -> void {
    context->invalidateBuffer(cBuffer, dakt::move(cBufferSlice));
  });

  return true;
}

void D3D9DeviceEx::flushBuffer(D3D9CommonBuffer& buffer) {
  // Wait until the amount of used staging memory is under a certain threshold to avoid using too
  // much memory.
  throttleAllocation();

  const D3D9Range       Range = buffer.dirtyRange();
  const D3D9BufferSlice Slice = allocStagingBuffer(Range.length());
  noteUpload(SwvkFrameUpload::kBuffer, Range.length());
  dakt::memcpy(
    Slice.mapPtr, offsetPointer(buffer.getMappedSlice()->mapPtr(), Range.min), Range.length());

  emitCs([cDstBuffer = buffer.getBuffer(D3D9CommonBufferType::kReal),
          cSrcSlice  = Slice.slice,
          cDstOffset = Range.min](SwvkContext* context) -> void {
    context->copyBuffer(
      cDstBuffer, cDstOffset, cSrcSlice.buffer(), cSrcSlice.offset(), cSrcSlice.length());
  });

  buffer.setHasContents();
  buffer.dirtyRange().clear();
  buffer.trackMappingBufferSequenceNumber(getCurrentSequenceNumber());

  considerFlush(GpuFlushType::kImplicitWeakHint);
}

auto D3D9DeviceEx::unlockBuffer(D3D9CommonBuffer& buffer) -> HRESULT {
  const auto Timer = timeCall(SwvkFrameCall::kUnlockBuffer);
  const auto Lock  = lockDevice();

  if (buffer.decrementLockCount() != 0U) {
    return D3D_OK;
  }

  // Nothing else to do for directly mapped buffers. Those were already written.
  if (buffer.getMapMode() != D3D9CommonBufferMapMode::kBuffer) {
    return D3D_OK;
  }

  // There is no part of the buffer that hasn't been uploaded yet. This shouldn't happen.
  if (buffer.dirtyRange().isDegenerate()) {
    releaseBufferCopy(buffer);
    return D3D_OK;
  }

  buffer.setMapFlags(0U);

  // Only D3DPOOL_DEFAULT buffers get uploaded here. D3DPOOL_SYSTEMMEM and D3DPOOL_MANAGED get
  // uploaded at draw time.
  if (buffer.desc().pool == D3DPOOL_DEFAULT && !m_options.forceDrawTimeBufferUpload) {
    flushBuffer(buffer);
    releaseBufferCopy(buffer);
  }

  return D3D_OK;
}

auto D3D9DeviceEx::waitForResource(const SwvkPagedResource& resource,
                                   uint64t                  sequenceNumber,
                                   DWORD                    mapFlags) -> bool {
  // Determine access type to wait for based on map mode
  const SwvkAccess Access =
    (mapFlags & D3DLOCK_READONLY) != 0U ? SwvkAccess::kWrite : SwvkAccess::kRead;

  // Wait for any pending D3D9 command to be executed on the CS thread so that we can determine
  // whether the resource is currently in use or not.
  if (!resource.isInUse(Access)) {
    synchronizeCsThread(sequenceNumber);
  }

  if (!resource.isInUse(Access)) {
    return true;
  }

  if ((mapFlags & D3DLOCK_DONOTWAIT) != 0U) {
    // We don't have to wait, but misbehaving games may still try to spin on `Map` until the
    // resource is idle, so we should flush pending commands
    considerFlush(GpuFlushType::kImplicitWeakHint);
    return false;
  }

  // Make sure pending commands using the resource get executed on the the GPU if we have to wait
  // for it
  executeFlush(false);
  synchronizeCsThread(sequenceNumber);

  m_device->waitForResource(resource, Access);
  return true;
}

void D3D9DeviceEx::synchronizeCsThread(uint64t sequenceNumber) {
  const auto Lock = lockDevice();

  // Dispatch current chunk so that all commands recorded prior to this function will be run
  if (sequenceNumber > m_cs_seq_num) {
    flushCsChunk();
  }

  m_cs_thread.synchronize(sequenceNumber);
}

void D3D9DeviceEx::flush(SwvkFrameFlush cause) {
  const auto Lock = lockDevice();
  executeFlush(false, cause);
}

void D3D9DeviceEx::considerFlush(GpuFlushType flushType, SwvkFrameFlush cause) {
  // The tracker only looks at the difference to the ID of the last submission, in 32 bits
  const auto LastComplete = static_cast<uint32t>(m_submission_fence->value());

  if (m_flush_tracker.considerFlush(flushType, getCurrentSequenceNumber(), LastComplete, 0U)) {
    executeFlush(false, cause);
  }
}

void D3D9DeviceEx::emitCsChunk(SwvkCsChunkRef&& chunk) {
  // Flush init commands so that the CS thread can process them before the first use
  m_initializer.flushCsChunk();

  // Reset last CS command since it is no longer safe to access
  m_cs_data_type = D3D9CmdType::kNone;
  m_cs_data      = nullptr;

  // Constant buffers may hold a pointer into the current chunk, reset that here so the data won't
  // get overwritten
  for (D3D9ConstantBuffer& buffer : m_constant_buffers) {
    buffer.resetStreamCommand();
  }

  m_cs_seq_num = m_cs_thread.dispatchChunk(dakt::move(chunk));
}

void D3D9DeviceEx::flushCsChunk() {
  if (!m_cs_chunk->empty()) [[likely]] {
    emitCsChunk(dakt::move(m_cs_chunk));
    m_cs_chunk = allocCsChunk();
  }
}

auto D3D9DeviceEx::beginSubmission(SwvkFrameFlush cause) -> uint64t {
  m_device->frameLog().addFlush(cause);

  // Update signaled staging buffer counter and signal the fence
  m_staging_memory_signaled  = getStagingMemoryStatistics().allocatedTotal;

  // Reset counter for discarded memory in flight
  m_discard_memory_on_flush  = m_discard_memory_counter;

  const uint64t SubmissionId = ++m_submission_id;

  emitCs<false>(
    [cSubmissionFence        = m_submission_fence,
     cSubmissionId           = SubmissionId,
     cStagingBufferFence     = m_staging_buffer_fence,
     cStagingBufferAllocated = m_staging_memory_signaled](SwvkContext* context) -> void {
      context->signal(cSubmissionFence, cSubmissionId);
      context->signal(cStagingBufferFence, cStagingBufferAllocated);
    });

  return SubmissionId;
}

void D3D9DeviceEx::endSubmission(uint64t submissionId) {
  flushCsChunk();

  m_flush_tracker.notifyFlush(m_cs_seq_num, submissionId);

  // Notify the initializer that the context has been flushed, this resets some resource
  // initialization heuristics
  m_initializer.notifyContextFlush();
}

void D3D9DeviceEx::executeFlush(bool synchronize, SwvkFrameFlush cause) {
  const auto Lock            = lockDevice();

  // Add commands to flush the threaded context, then flush the command list
  const uint64t SubmissionId = beginSubmission(cause);

  emitCs<false>([cSubmissionId = SubmissionId](SwvkContext* context) -> void {
    context->flushCommandList(nullptr, cSubmissionId);
  });

  endSubmission(SubmissionId);

  // If necessary, block calling thread until the Vulkan queue submission is performed.
  if (synchronize) {
    const int64t Start = SwvkFrameLog::now();
    m_device->waitForSubmission(SubmissionId);
    m_device->frameLog().addWait(SwvkFrameWait::kSubmission, Start);
  }
}

auto D3D9DeviceEx::allocStagingBuffer(VkDeviceSize size) -> D3D9BufferSlice {
  D3D9BufferSlice result;
  result.slice  = m_staging_buffer.alloc(size);
  result.mapPtr = result.slice.mapPtr(0U);
  return result;
}

void D3D9DeviceEx::noteUpload(SwvkFrameUpload upload, VkDeviceSize size) const noexcept {
  if (SwvkFrameDiagnostics* pDiagnostics = m_device->diagnostics(); pDiagnostics != nullptr)
    [[unlikely]] {
    pDiagnostics->addUpload(upload, size);
  }
}

void D3D9DeviceEx::throttleAllocation() {
  // Threshold at which to submit eagerly. This is useful to ensure that staging buffer memory gets
  // recycled relatively soon.
  constexpr VkDeviceSize kMaxMemoryPerSubmission = VkDeviceSize{30U} << 20U;

  // Threshold for staging memory in flight. Since the staging buffer granularity is somewhat
  // coarse, it is possible for one additional allocation to be in use, but otherwise this is a hard
  // upper bound.
  constexpr VkDeviceSize kMaxMemoryInFlight      = kMaxMemoryPerSubmission * 3U;

  const VkDeviceSize     Allocated               = getStagingMemoryStatistics().allocatedTotal;

  if (Allocated > m_staging_memory_signaled + kMaxMemoryPerSubmission) {
    // Perform submission. If the amount of staging memory allocated since the last submission
    // exceeds the hard limit, we need to submit to guarantee forward progress. Ideally, this should
    // not happen very often.
    if (Allocated <= m_staging_memory_signaled + kMaxMemoryInFlight) {
      considerFlush(GpuFlushType::kImplicitSynchronization);
    } else {
      executeFlush(false);
    }
  }

  // Wait for staging memory to get recycled.
  if (Allocated > kMaxMemoryInFlight) {
    m_device->waitForFence(*m_staging_buffer_fence, Allocated - kMaxMemoryInFlight);
  }
}

auto D3D9DeviceEx::getStagingMemoryStatistics() const noexcept -> SwvkStagingBufferStats {
  SwvkStagingBufferStats stats   = m_staging_buffer.getStatistics();
  stats.allocatedTotal          += m_discard_memory_counter;
  stats.allocatedSinceLastReset += m_discard_memory_counter - m_discard_memory_on_flush;
  return stats;
}

auto D3D9DeviceEx::getMaxFlushType() const noexcept -> GpuFlushType {
  if (m_options.reproducibleCommandStream) {
    return GpuFlushType::kExplicitFlush;
  }

  return m_device->perfHints().preferRenderPassOps ? GpuFlushType::kImplicitStrongHint
                                                   : GpuFlushType::kImplicitCapacityHint;
}

DAKTLIB_END_NAMESPACE_SWVK
