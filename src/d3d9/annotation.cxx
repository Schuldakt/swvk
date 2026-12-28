/// @file annotation.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Debug markers of the application, for capture tools
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <mutex>
#include <span>
#include <string>

#include <com/include.hxx>
#include <d3d9/annotation.hxx>
#include <d3d9/device.hxx>
#include <d3d9/include.hxx>
#include <swtor-vk/context.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @param name The text, which has to outlive the label
auto makeLabel(D3DCOLOR color, const dakt::string& name) -> VkDebugUtilsLabelEXT {
  auto label       = vk::makeStruct<VkDebugUtilsLabelEXT>(VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT);
  label.pLabelName = name.c_str();

  // From blue in the lowest byte to alpha in the highest
  constexpr uint32t kColorMask = 0xFFU;
  constexpr auto    kShifts    = dakt::to_array<uint32t>({16U, 8U, 0U, 24U});

  dakt::ranges::transform(
    kShifts, dakt::span(label.color).begin(), [color](uint32t shift) -> float {
      return static_cast<float>((color >> shift) & kColorMask) / static_cast<float>(kColorMask);
    });

  return label;
}

auto toString(LPCWSTR name) -> dakt::string {
  return name != nullptr ? str::fromWs(name) : dakt::string();
}

} // namespace

void D3D9GlobalAnnotationList::registerAnnotator(ID3D9Annotator* annotation) {
  const dakt::scoped_lock Lock(m_mutex);

  m_annotations.push_back(annotation);
  m_should_annotate = true;
}

void D3D9GlobalAnnotationList::unregisterAnnotator(ID3D9Annotator* annotation) {
  const dakt::scoped_lock Lock(m_mutex);

  const auto              Iter = dakt::ranges::find(m_annotations, annotation);

  if (Iter != m_annotations.end()) {
    m_annotations.erase(Iter);
  }
}

auto D3D9GlobalAnnotationList::beginEvent(D3DCOLOR color, LPCWSTR name) -> INT {
  if (!m_should_annotate) {
    return -1;
  }

  const dakt::scoped_lock Lock(m_mutex);

  for (ID3D9Annotator* pAnnotation : m_annotations) {
    pAnnotation->beginColoredEvent(color, name);
  }

  return m_event_depth++;
}

auto D3D9GlobalAnnotationList::endEvent() -> INT {
  if (!m_should_annotate) {
    return -1;
  }

  const dakt::scoped_lock Lock(m_mutex);

  for (ID3D9Annotator* pAnnotation : m_annotations) {
    pAnnotation->endEvent();
  }

  return m_event_depth--;
}

void D3D9GlobalAnnotationList::setMarker(D3DCOLOR color, LPCWSTR name) {
  if (!m_should_annotate) {
    return;
  }

  const dakt::scoped_lock Lock(m_mutex);

  for (ID3D9Annotator* pAnnotation : m_annotations) {
    pAnnotation->setColoredMarker(color, name);
  }
}

auto D3D9GlobalAnnotationList::instance() noexcept -> D3D9GlobalAnnotationList& {
  static D3D9GlobalAnnotationList list;
  return list;
}

D3D9UserDefinedAnnotation::D3D9UserDefinedAnnotation(D3D9DeviceEx& device)
    : m_device(&device) {
  D3D9GlobalAnnotationList::instance().registerAnnotator(this);
}

D3D9UserDefinedAnnotation::~D3D9UserDefinedAnnotation() {
  D3D9GlobalAnnotationList::instance().unregisterAnnotator(this);
}

auto STDMETHODCALLTYPE D3D9UserDefinedAnnotation::AddRef() -> ULONG {
  return m_device->AddRef();
}

auto STDMETHODCALLTYPE D3D9UserDefinedAnnotation::Release() -> ULONG {
  return m_device->Release();
}

auto STDMETHODCALLTYPE D3D9UserDefinedAnnotation::QueryInterface(REFIID riid, void** ppvObject)
  -> HRESULT {
  return m_device->QueryInterface(riid, ppvObject);
}

// The return values of the methods below do not matter, the list counts the events

auto STDMETHODCALLTYPE D3D9UserDefinedAnnotation::beginColoredEvent(D3DCOLOR color, LPCWSTR name)
  -> INT {
  const auto Lock = m_device->lockDevice();

  m_device->emitCs([cColor = color, cName = toString(name)](SwvkContext* context) -> void {
    context->beginDebugLabel(makeLabel(cColor, cName));
  });

  return 0;
}

auto STDMETHODCALLTYPE D3D9UserDefinedAnnotation::endEvent() -> INT {
  const auto Lock = m_device->lockDevice();

  m_device->emitCs([](SwvkContext* context) -> void { context->endDebugLabel(); });

  return 0;
}

void STDMETHODCALLTYPE D3D9UserDefinedAnnotation::setColoredMarker(D3DCOLOR color, LPCWSTR name) {
  const auto Lock = m_device->lockDevice();

  m_device->emitCs([cColor = color, cName = toString(name)](SwvkContext* context) -> void {
    context->insertDebugLabel(makeLabel(cColor, cName));
  });
}

auto STDMETHODCALLTYPE D3D9UserDefinedAnnotation::getStatus() -> BOOL {
  return TRUE;
}

DAKTLIB_END_NAMESPACE_SWVK
