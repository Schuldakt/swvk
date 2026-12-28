// Upstream side of the adapter comparison. Compiled with -fno-access-control: the interface that an
// adapter belongs to is zeroed memory with only the options and flags set, and the adapter and
// capabilities of the backend are replaced, so that no Vulkan driver is needed.
#include "d3d9/d3d9_interface.h"
#include "wsi/wsi_platform.h"

#include <cstring>

#include "shader_cases.hxx"

using namespace dxvk;

static RawAdapter g_in;

namespace dxvk {
DxvkDeviceCapabilities::DxvkDeviceCapabilities(const DxvkInstance&, VkPhysicalDevice, const VkDeviceCreateInfo*, bool) {
  auto& p = m_properties.core.properties;
  p.vendorID = g_in.vendorId; p.deviceID = g_in.deviceId;
  strncpy(p.deviceName, g_in.name, sizeof(p.deviceName) - 1);
  p.limits.framebufferColorSampleCounts = g_in.colorCounts;
  p.limits.framebufferDepthSampleCounts = g_in.depthCounts;
  p.limits.pointSizeRange[1] = g_in.pointSize;
  m_properties.vk12.driverID = VkDriverId(g_in.driverId);
  m_properties.vk11.deviceLUIDValid = g_in.luidValid;
  memcpy(m_properties.vk11.deviceUUID, g_in.uuid, 16);
  memcpy(m_properties.vk11.deviceLUID, g_in.luid, 8);
  m_featuresEnabled.core.features.depthBounds = g_in.depthBounds;
  m_featuresEnabled.extAttachmentFeedbackLoopLayout.attachmentFeedbackLoopLayout = g_in.feedbackLoop;
}
DxvkDeviceCapabilities::~DxvkDeviceCapabilities() { }
DxvkFormatFeatures DxvkAdapter::getFormatFeatures(VkFormat format) const {
  return { fakeFormatFeatures(format, false), fakeFormatFeatures(format, true), 0 };
}
std::optional<DxvkFormatLimits> DxvkAdapter::getFormatLimits(const DxvkFormatQuery& q) const {
  DxvkFormatLimits r = { };
  r.sampleCounts = fakeSampleCounts(q.format, q.type, q.tiling, q.usage, q.flags);
  if (!r.sampleCounts) return std::nullopt;
  return r;
}
}

static D3D9InterfaceEx* g_interface;
static D3D9Adapter* g_adapter;

extern "C" {

void upCreateAdapter(const RawAdapter* in) {
  g_in = *in;
  static bool once = (wsi::init(), true);
  delete g_adapter;
  if (g_interface) g_interface->m_d3d9Options.~D3D9Options();
  g_interface = static_cast<D3D9InterfaceEx*>(g_interface ? g_interface : calloc(1, sizeof(D3D9InterfaceEx)));
  auto& o = *new (&g_interface->m_d3d9Options) D3D9Options(nullptr, Config());
  g_interface->m_d3dCompatibility = { };
  if (in->extended) g_interface->m_d3dCompatibility.set(D3DCompatibility::D3D9Ex);
  o.customVendorId = in->customVendorId; o.customDeviceId = in->customDeviceId; o.customDeviceDesc = in->customDesc;
  o.hideNvidiaGpu = in->hideNvidia; o.hideNvkGpu = in->hideNvk; o.hideAmdGpu = in->hideAmd; o.hideIntelGpu = in->hideIntel;
  o.shaderModel = in->shaderModel; o.disableA8RT = in->disableA8; o.supportCubeDepthFormats = in->cubeDepth;
  o.supportDFFormats = in->df; o.supportX4R4G4B4 = in->x4r4g4b4; o.useD32forD24 = in->d32;
  o.forceAspectRatio = in->ratio; o.forceRefreshRate = in->refreshRate; o.modeCountCompatibility = in->modeCount;
  static auto* instance = static_cast<DxvkInstance*>(calloc(1, sizeof(DxvkInstance)));
  static auto* backend = static_cast<DxvkAdapter*>(calloc(1, sizeof(DxvkAdapter)));
  // Never released: they cannot be destroyed
  static auto& keepInstance = *new Rc<DxvkInstance>(instance);
  static auto& keepAdapter = *new Rc<DxvkAdapter>(backend);
  g_adapter = new D3D9Adapter(g_interface, nullptr, keepInstance, keepAdapter, in->ordinal, 0, nullptr);
}

void upAdapterInfo(uint32_t format, uint32_t scanline, RawAdapterInfo* out) {
  memset(out, 0, sizeof(*out));
  static_assert(sizeof(D3DADAPTER_IDENTIFIER9) <= sizeof(out->identifier) && sizeof(D3DCAPS9) == sizeof(out->caps) && sizeof(D3DDISPLAYMODEEX) == 24);
  out->vendorId = g_adapter->GetVendorId();
  out->results[0] = g_adapter->GetAdapterIdentifier(0, reinterpret_cast<D3DADAPTER_IDENTIFIER9*>(out->identifier));
  out->results[1] = g_adapter->GetDeviceCaps(D3DDEVTYPE_HAL, reinterpret_cast<D3DCAPS9*>(out->caps));
  if (g_in.luidValid) out->results[2] = g_adapter->GetAdapterLUID(reinterpret_cast<LUID*>(out->luid));
  auto* mode = reinterpret_cast<D3DDISPLAYMODEEX*>(out->mode);
  mode->Size = 24;
  out->results[3] = g_adapter->GetAdapterDisplayModeEx(mode, nullptr);
  out->results[4] = g_adapter->GetDeviceCaps(D3DDEVTYPE_SW, reinterpret_cast<D3DCAPS9*>(out->caps));
  D3DDISPLAYMODEFILTER filter = { sizeof(filter), D3DFORMAT(format), D3DSCANLINEORDERING(scanline) };
  out->modeCount = g_adapter->GetAdapterModeCountEx(&filter);
  for (uint32_t i = 0; i < out->modeCount + 1 && i < 1024; i++)
    out->modeResult = out->modeResult * 31 + g_adapter->EnumAdapterModesEx(&filter, i, reinterpret_cast<D3DDISPLAYMODEEX*>(out->modes[i]));
}

uint32_t upCheckFormat(uint32_t adapterFormat, uint32_t usage, uint32_t type, uint32_t format) {
  return g_adapter->CheckDeviceFormat(D3DDEVTYPE_HAL, D3D9Format(adapterFormat), usage, D3DRESOURCETYPE(type), D3D9Format(format));
}

uint32_t upCheckMultiSample(uint32_t format, uint32_t type, uint32_t* quality) {
  return g_adapter->CheckDeviceMultiSampleType(D3DDEVTYPE_HAL, D3D9Format(format), TRUE, D3DMULTISAMPLE_TYPE(type), reinterpret_cast<DWORD*>(quality));
}

void upCheckFormatPair(uint32_t a, uint32_t b, uint32_t* out) {
  out[0] = g_adapter->CheckDeviceType(D3DDEVTYPE_HAL, D3D9Format(a), D3D9Format(b), TRUE);
  out[1] = g_adapter->CheckDeviceType(D3DDEVTYPE_HAL, D3D9Format(a), D3D9Format(b), FALSE);
  out[2] = g_adapter->CheckDepthStencilMatch(D3DDEVTYPE_HAL, D3D9Format::X8R8G8B8, D3D9Format(a), D3D9Format(b));
  out[3] = g_adapter->CheckDeviceFormatConversion(D3DDEVTYPE_HAL, D3D9Format(a), D3D9Format(b));
}

}
