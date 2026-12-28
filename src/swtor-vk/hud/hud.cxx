/// @file hud.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Performance and driver information on top of the image
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <string>

#include <hud/hud.hxx>
#include <hud/hud_frame_time.hxx>
#include <hud/hud_item.hxx>
#include <hud/hud_memory_details.hxx>
#include <hud/hud_renderer.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <util/env.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace hud {

namespace {

[[nodiscard]] auto getConfig(const SwvkDevice& device) -> dakt::string {
  dakt::string config = env::getEnvVar("SWVK_HUD");
  return config.empty() ? device.config().hud : config;
}

} // namespace

Hud::Hud(const Rc<SwvkDevice>& device)
    : m_renderer(device)
    , m_items(getConfig(*device)) {
  constexpr float kMinScale   = 0.25F;
  constexpr float kMaxScale   = 4.0F;
  constexpr float kMinOpacity = 0.1F;

  m_options.scale             = dakt::clamp(m_items.getOption("scale", 1.0F), kMinScale, kMaxScale);
  m_options.opacity           = dakt::clamp(m_items.getOption("opacity", 1.0F), kMinOpacity, 1.0F);

  addItem<HudVersionItem>("version", -1);
  addItem<HudDeviceInfoItem>("devinfo", -1, *device);
  addItem<HudFpsItem>("fps", -1);
  addItem<HudFrameTimeItem>("frametimes", -1, device);
  addItem<HudSubmissionStatsItem>("submissions", -1, device);
  addItem<HudDrawCallStatsItem>("drawcalls", -1, device);
  addItem<HudPipelineStatsItem>("pipelines", -1, device);
  addItem<HudDescriptorStatsItem>("descriptors", -1, device);
  addItem<HudMemoryStatsItem>("memory", -1, device);
  addItem<HudMemoryDetailsItem>("allocations", -1, device);
  addItem<HudCsThreadItem>("cs", -1, device);
  addItem<HudGpuLoadItem>("gpuload", -1, device);
  addItem<HudCompilerActivityItem>("compiler", -1, device);
}

void Hud::render(const Rc<SwvkCommandList>& cmd, const Rc<SwvkImageView>& dstView) {
  if (empty()) {
    return;
  }

  m_renderer.beginFrame(cmd, dstView, m_options);
  m_items.render(cmd, HudRenderer::getPipelineKey(dstView), m_renderer);
  m_renderer.flushDraws(cmd, dstView);
  m_renderer.endFrame(cmd);
}

} // namespace hud

DAKTLIB_END_NAMESPACE_SWVK
