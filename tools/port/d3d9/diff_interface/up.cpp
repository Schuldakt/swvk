// Upstream half: the unmodified d3d9_interface.cpp with d3d9_adapter.cpp and what they need. The instance
// and the adapters of the backend are stand-ins. Compiled with -fno-access-control.
#include "d3d9/d3d9_interface.h"
#include "wsi/wsi_platform.h"
#include <cstring>
#include "shared.h"

using namespace dxvk;

static uint32_t g_creations;
static uint32_t index(VkPhysicalDevice h) { return uint32_t(reinterpret_cast<uintptr_t>(h)) - 1; }

namespace dxvk {
Logger Logger::s_instance("up.log");

DxvkInstance::DxvkInstance(DxvkInstanceFlags) {
  static bool once = (wsi::init(), true);
  m_config = Config::getUserConfig();
  for (uint32_t i = 0; i < g_world.cardCount; i++) {
    // Never freed, since they cannot be destroyed
    auto* a = static_cast<DxvkAdapter*>(calloc(1, sizeof(DxvkAdapter)));
    a->incRef(); a->m_instance = this; a->m_handle = reinterpret_cast<VkPhysicalDevice>(uintptr_t(i + 1));
    m_adapters.emplace_back(a);
  }
}
DxvkInstance::~DxvkInstance() { }
Rc<DxvkAdapter> DxvkInstance::enumAdapters(uint32_t i) const { return i < m_adapters.size() ? m_adapters[i] : nullptr; }

DxvkDeviceCapabilities::DxvkDeviceCapabilities(const DxvkInstance&, VkPhysicalDevice h, const VkDeviceCreateInfo*, bool) {
  const Card& c = g_world.cards[index(h)];
  auto& p = m_properties.core.properties;
  p.vendorID = c.vendorId; p.deviceID = c.deviceId; strcpy(p.deviceName, c.name);
  p.limits.framebufferColorSampleCounts = c.colorCounts; p.limits.framebufferDepthSampleCounts = c.depthCounts;
  p.limits.pointSizeRange[1] = c.pointSize;
  m_properties.vk12.driverID = VkDriverId(c.driverId); m_properties.vk11.deviceLUIDValid = VK_TRUE;
  memcpy(m_properties.vk11.deviceUUID, c.uuid, 16); memcpy(m_properties.vk11.deviceLUID, c.luid, 8);
  m_featuresEnabled.core.features.depthBounds = c.depthBounds;
  m_featuresEnabled.extAttachmentFeedbackLoopLayout.attachmentFeedbackLoopLayout = c.feedbackLoop;
}
DxvkDeviceCapabilities::~DxvkDeviceCapabilities() { }
DxvkFormatFeatures DxvkAdapter::getFormatFeatures(VkFormat f) const {
  return { worldFeatures(index(m_handle), f, false), worldFeatures(index(m_handle), f, true), 0 };
}
std::optional<DxvkFormatLimits> DxvkAdapter::getFormatLimits(const DxvkFormatQuery& q) const {
  DxvkFormatLimits r = { };
  r.sampleCounts = worldSamples(index(m_handle), q.format, q.type, q.tiling, q.usage, q.flags);
  return r.sampleCounts ? std::optional(r) : std::nullopt;
}
Rc<DxvkDevice> DxvkAdapter::createDevice() { g_creations++; throw DxvkError("no device"); }
}

extern "C" {
IDirect3D9Ex* upCreate(bool extended) { return ref(new D3D9InterfaceEx(extended, nullptr, 0)); }
uint32_t upDeviceCreations() { return g_creations; }
HRESULT upValidate(IDirect3D9Ex* d3d9, int kind, const D3DPRESENT_PARAMETERS* p, const D3DDISPLAYMODEEX* mode, HWND window, UINT heads) {
  auto* i = static_cast<D3D9InterfaceEx*>(d3d9);
  return kind == 0 ? i->ValidatePresentationParameters(p) : kind == 1 ? i->ValidatePresentationParametersEx(p, mode) : i->ValidateAdapterGroupParameters(window, p, heads);
}
}
