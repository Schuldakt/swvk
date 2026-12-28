#include <cstdio>
#include <cstdlib>
#include <support/check.hxx>
#include <swtor-vk/shaders/present_blit_frag.hxx>
#include <swtor-vk/shaders/present_frag.hxx>
#include <swtor-vk/shaders/present_ms_blit_frag.hxx>
#include <swtor-vk/shaders/present_ms_frag.hxx>
#include <swtor-vk/swapchain_blitter.hxx>
#include <hud/hud.hxx>
static int64_t g_time; void fakeTime(int64_t t) { g_time = t; }
extern "C" BOOL WINAPI fakeCounter(LARGE_INTEGER* v) { v->QuadPart = g_time; return TRUE; }
extern "C" BOOL WINAPI fakeFrequency(LARGE_INTEGER* v) { v->QuadPart = 10'000'000; return TRUE; }
DAKTLIB_BEGIN_NAMESPACE_SWVK
Logger Logger::instance(dakt::string_view{}); Logger::Logger(dakt::string_view) noexcept { m_min_level = LogLevel::kNone; }
void Logger::log(LogLevel, const std::string&) { } void Logger::warn(const std::string&) { } void Logger::error(const std::string&) { } void Logger::info(const std::string&) { }
ShaderNames& presentShaders() { static ShaderNames n { { { shaders::kPresentFrag.data(), 1u }, { shaders::kPresentBlitFrag.data(), 2u }, { shaders::kPresentMsFrag.data(), 3u }, { shaders::kPresentMsBlitFrag.data(), 4u } } }; return n; }
#include "body.inc"
static void case_port(const Case& c, Result& r) {
  SwvkDevice device; Rc<SwvkDevice> d(&device);
  runFrames<Rc<SwvkSwapchainBlitter>, Rc<hud::Hud>>(c, r, [&] { auto h = makeRc<hud::Hud>(d); h->addItem<hud::HudClientApiItem>("api", 1, std::string(c.api)); return h; }, [&] { return makeRc<SwvkSwapchainBlitter>(d); },
    [](auto& b, const Frame& f) { b->setGammaRamp(f.gamma == 2u ? std::span(reinterpret_cast<const SwvkGammaCp*>(f.gammaData.data()), f.gammaData.size() / 4u) : std::span<const SwvkGammaCp>()); },
    [](auto& b, const Frame& f) { if (f.cursor == 2u) b->setCursorTexture({ f.cursorW, f.cursorH }, VkFormat(f.cursorFormat), std::as_bytes(std::span(f.cursorData))); else b->setCursorTexture({ }, VK_FORMAT_UNDEFINED, { }); },
    [](auto& b, auto& cmd, const Rc<hud::Hud>& h, VkClearColorValue clear, auto dst, VkRect2D dr, auto src, VkRect2D sr) { b->present(cmd, h, clear, dst, dr, src, sr); });
}
DAKTLIB_END_NAMESPACE_SWVK
void case_up(const Case& c, Result& r);
using namespace dakt::swvk;

static Case makeCase(Rng& rng) {
  Case c = { }; const char* names[] = { "version", "devinfo", "fps", "frametimes", "submissions", "drawcalls", "pipelines", "descriptors", "memory", "allocations", "cs", "gpuload", "compiler", "api" };
  std::string hud; auto add = [&](std::string s) { hud += (hud.empty() ? "" : ",") + s; }; bool full = !rng(5u); if (full) add("full");
  for (auto n : names) if (!rng(3u)) add(n); if (!rng(6u)) add("1"); if (!rng(3u)) add(std::string("scale=") + (const char*[]){ "2", "0.1", "1.25", "junk", "9", "", " 1.5x" }[rng(7u)]); if (!rng(3u)) add(std::string("opacity=") + (const char*[]){ "0.5", "0", "7", "x", ".3" }[rng(5u)]); if (!rng(8u)) add("scale=3"); if (!rng(9u)) hud += ","; if (!rng(9u)) add("unknown");
  if (rng(2u)) c.env = hud; else { c.config = hud; } if (!rng(9u)) c.env.clear(), c.config.clear(), hud.clear();
  auto has = [&](const char* n) { return ("," + hud + ",").find(std::string(",") + n + ",") != std::string::npos; }; c.changedText = has("full") || has("version") || has("drawcalls") || has("pipelines");
  auto word = [&](uint32_t max) { std::string s; for (uint32_t i = rng(max); i; i--) s += char(32u + rng(95u)); return s; }; c.deviceName = word(60u); c.driverName = word(40u); c.driverInfo = rng(3u) ? word(30u) : ""; c.api = word(12u); c.driverVersion = uint32_t(rng.next()); c.timestampPeriod = float(1u + rng(1000u)) / 16.0f; for (auto& f : c.heapFlags) f = rng(2u);
  c.capture = !rng(4u); c.unified = rng(2u); int64_t time = 1'000'000'000 + rng(1000u); std::array<uint64_t, kCounters> counters = { }; uint64_t frameId = 0u, present = 100u; uint64_t scale = 1ull << rng(24u);
  const uint32_t formats[] = { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_R5G6B5_UNORM_PACK16, VK_FORMAT_R16G16B16A16_SFLOAT }; const uint32_t spaces[] = { 0u, 0u, 0u, VK_COLOR_SPACE_HDR10_ST2084_EXT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT, VK_COLOR_SPACE_PASS_THROUGH_EXT };
  for (uint32_t n = 1u + rng(8u); n; n--) { Frame f = { }; time += rng(3u) ? rng(400'000u) : rng(30'000'000u); f.ticks = time;
    for (auto& x : counters) if (rng(3u)) x += rng.next() % scale; f.counters = counters; if (rng(2u)) f.counters[8] = std::min(f.counters[8], f.counters[9]); else f.counters[8] = f.counters[9]; counters = f.counters;
    for (auto& h : f.heaps) { h[0] = rng.next() >> (20u + rng(44u)); h[1] = rng.next() >> (24u + rng(40u)); h[2] = rng(5u) ? 1u + (rng.next() >> (20u + rng(20u))) : 0u; }
    for (auto& t : f.types) { t = { rng(16u), rng(kHeaps), uint32_t(f.chunks.size()), rng(3u) ? rng(9u) : 0u }; for (uint32_t i = 0; i < t.count; i++) { Chunk k = { rng.next() >> 40u, rng.next() >> (30u + rng(30u)), uint32_t(f.masks.size()), uint16_t(1u + rng(4096u)), rng(4u) == 0u, rng(2u) == 0u }; f.chunks.push_back(k); for (uint32_t w = (k.pageCount + 31u) / 32u; w; w--) f.masks.push_back(uint32_t(rng.next())); } }
    f.requests = rng(3u) ? rng(100000u) : 0u; f.misses = f.requests ? rng(f.requests + 1u) : 0u; f.cacheSize = rng.next() >> 36u;
    if (rng(8u)) { frameId += rng(200u); present += 1000u + rng(60'000'000u); } else frameId = frameId ? rng(uint32_t(frameId)) : 0u; f.frameId = frameId; f.presentTime = present;
    f.gamma = rng(5u) ? 0u : 1u + rng(2u); for (uint32_t i = (rng(2u) ? 256u : 1u + rng(300u)) * 4u; i; i--) f.gammaData.push_back(uint16_t(rng.next()));
    f.cursor = rng(4u) ? 0u : 1u + (rng(3u) != 0u); f.cursorW = 1u + rng(64u); f.cursorH = 1u + rng(64u); f.cursorFormat = rng(2u) ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM; for (uint32_t i = f.cursorW * f.cursorH * 4u; i; i--) f.cursorData.push_back(uint8_t(rng.next()));
    f.setPos = rng(2u); f.pos = { int32_t(rng(600u)) - 60, int32_t(rng(500u)) - 60, rng(8u) ? rng(2u) ? f.cursorW : 1u + rng(90u) : 0u, rng(8u) ? rng(2u) ? f.cursorH : 1u + rng(90u) : 0u };
    f.hud = rng(6u); f.sameImage = rng(3u); auto view = [&](bool dst) { View v = { formats[rng(6u)], dst ? 1u : 1u << rng(5u), spaces[rng(6u)], 1u + rng(500u), 1u + rng(400u) }; return v; }; f.src = view(false); f.dst = view(true); if (rng(2u)) { f.src.width = f.dst.width; f.src.height = f.dst.height; }
    auto rect = [&](const View& v) { return rng(2u) ? Rect { int32_t(rng(50u)), int32_t(rng(50u)), rng(6u) ? 0u : rng(9u), 0u } : Rect { int32_t(rng(120u)) - 60, int32_t(rng(120u)) - 60, 1u + rng(v.width * 2u), 1u + rng(v.height * 2u) }; }; f.srcRect = rect(f.src); f.dstRect = rect(f.dst); if (!rng(4u)) f.dstRect.w = f.srcRect.w, f.dstRect.h = f.srcRect.h; for (auto& x : f.clear) x = uint32_t(rng.next());
    c.frames.push_back(std::move(f)); }
  // Upstream begins a debug label and does not end it if nothing of the image is visible, which the port fixes
  View dst = { }; for (auto& f : c.frames) { if (!f.sameImage || !dst.width) dst = f.dst; auto& r = f.dstRect; if (c.capture && r.w && r.h && (r.x >= int32_t(dst.width) || r.y >= int32_t(dst.height) || r.x + int32_t(r.w) <= 0 || r.y + int32_t(r.h) <= 0)) r = { }; }
  return c;
}
// Takes out what the port does not show: the lines for dispatches and compute shaders, which always
// are 0 there. What is below them moves up by one line. The version has another name.
static void normalize(std::vector<std::vector<Text>>& texts, bool up) {
  for (auto& frame : texts) { std::vector<Text> out; int32_t shift = 0; for (size_t i = 0; i < frame.size(); i++) { Text t = frame[i]; if (up && (t.text == "Dispatch calls:" || t.text == "Compute shaders:")) { shift += 20; i++; continue; } if (t.y >= 0) t.y -= shift; if (t.text.starts_with("DXVK v") || t.text.starts_with("SWVK ")) t.text = "version"; out.push_back(t); } frame = out; } }

int main(int argc, char** argv) {
  test::Checker quiet; Rng rng{ 1u }; uint64_t n = std::strtoull(argv[1], nullptr, 10), bad = 0u, values = 0u, frames = 0u, texts = 0u, raw = 0u; std::map<std::string, uint64_t> sums;
  for (uint64_t i = 0u; i < n; i++) { Case c = makeCase(rng); Result u, p; case_up(c, u); case_port(c, p); frames += c.frames.size(); raw += !c.changedText; normalize(u.texts, true); normalize(p.texts, false);
    for (auto& [k, v] : p.streams) { sums[k] += v.size(); values += v.size(); } for (auto& f : p.texts) texts += f.size();
    if (u.streams == p.streams && u.texts == p.texts && u.tracked == p.tracked) continue; if (bad++ >= 8u) continue;
    std::printf("case %llu, HUD \"%s%s\":", (unsigned long long)i, c.env.c_str(), c.config.c_str());
    for (auto* s : { &u, &p }) for (auto& [k, v] : s->streams) { auto& a = u.streams[k]; auto& b = p.streams[k]; if (a != b) { size_t at = std::mismatch(a.begin(), a.end(), b.begin(), b.end()).first - a.begin(); if (s == &u) std::printf(" [%s at %zu of %zu/%zu]", k.c_str(), at, a.size(), b.size()); } }
    if (u.tracked != p.tracked) std::printf(" tracked objects"); if (u.texts != p.texts) { std::printf(" text"); for (size_t f = 0; f < std::min(u.texts.size(), p.texts.size()); f++) for (size_t k = 0; k < std::max(u.texts[f].size(), p.texts[f].size()); k++) { Text a = k < u.texts[f].size() ? u.texts[f][k] : Text(), b = k < p.texts[f].size() ? p.texts[f][k] : Text(); if (a != b) { std::printf(" \"%s\" %d,%d / \"%s\" %d,%d", a.text.c_str(), a.x, a.y, b.text.c_str(), b.x, b.y); f = 99999u; break; } } }
    std::printf("\n"); }
  for (auto& [k, v] : sums) std::printf("%-28s %12llu values\n", k.c_str(), (unsigned long long)v);
  std::printf("%llu cases (%llu with raw text buffers), %llu frames, %llu texts, %llu values, %llu mismatches\n", (unsigned long long)n, (unsigned long long)raw, (unsigned long long)frames, (unsigned long long)texts, (unsigned long long)values, (unsigned long long)bad); return bad != 0u;
}
