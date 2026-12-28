// Upstream's half, in one piece. The sources are included unmodified.
#include "up_classes.h"
#include <dxvk/dxvk_swapchain_blitter.cpp>
#include <dxvk/hud/dxvk_hud.cpp>
#include <dxvk/hud/dxvk_hud_font.cpp>
#include <dxvk/hud/dxvk_hud_item.cpp>
#include <dxvk/hud/dxvk_hud_renderer.cpp>
namespace dxvk {
Logger Logger::s_instance(""); Logger::Logger(const std::string&) : m_minLevel(LogLevel::None) { } Logger::~Logger() { }
void Logger::log(LogLevel, const std::string&) { } void Logger::warn(const std::string&) { } void Logger::err(const std::string&) { } void Logger::info(const std::string&) { }
ShaderNames& presentShaders() { static ShaderNames n { { { dxvk_present_frag, 1u }, { dxvk_present_frag_blit, 2u }, { dxvk_present_frag_ms, 3u }, { dxvk_present_frag_ms_blit, 4u } } }; return n; }
#include "body.inc"
}
using namespace dxvk;
void case_up(const Case& c, Result& r) {
  DxvkDevice device; Rc<DxvkDevice> d(&device);
  dxvk::runFrames<Rc<DxvkSwapchainBlitter>, Rc<hud::Hud>>(c, r, [&] { auto h = hud::Hud::createHud(d); h->addItem<hud::HudClientApiItem>("api", 1, std::string(c.api)); return h; }, [&] { return Rc<DxvkSwapchainBlitter>(new DxvkSwapchainBlitter(d)); },
    [](auto& b, const Frame& f) { b->setGammaRamp(f.gamma == 2u ? uint32_t(f.gammaData.size() / 4u) : 0u, reinterpret_cast<const DxvkGammaCp*>(f.gammaData.data())); },
    [](auto& b, const Frame& f) { if (f.cursor == 2u) b->setCursorTexture({ f.cursorW, f.cursorH }, VkFormat(f.cursorFormat), f.cursorData.data()); else b->setCursorTexture({ }, VK_FORMAT_UNDEFINED, nullptr); },
    [](auto& b, auto& cmd, const Rc<hud::Hud>& h, VkClearColorValue clear, auto dst, VkRect2D dr, auto src, VkRect2D sr) { b->present(cmd, h, clear, dst, dr, src, sr); });
}
