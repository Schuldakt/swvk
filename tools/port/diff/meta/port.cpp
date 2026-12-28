#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <core/config>
#include <support/check.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_builtin.hxx>
#include <swtor-vk/meta_clear.hxx>
#include <swtor-vk/meta_blit.hxx>
#include <swtor-vk/meta_mipgen.hxx>
#include <swtor-vk/meta_copy.hxx>
#include <swtor-vk/meta_resolve.hxx>
Caps g_caps; Result* g_result;
using namespace dakt::swvk;
static VKAPI_ATTR void VKAPI_CALL destroyStub(VkDevice, VkPipeline p, const VkAllocationCallbacks*) { if (p) g_result->put(1u); }
DAKTLIB_BEGIN_NAMESPACE_SWVK Logger Logger::instance(dakt::string_view{});
  Logger::Logger(dakt::string_view) noexcept { m_min_level = LogLevel::kNone; }
  void Logger::log(LogLevel, const std::string&) { } void Logger::warn(const std::string&) { } void Logger::error(const std::string&) { }
  const std::string& SwvkShader::getShaderDumpPath() { static const std::string p; return p; }
  template <auto M> struct Access { friend SwvkPipelineLayoutFlags& flagsOf(SwvkPipelineLayout& l) { return l.*M; } };
  template struct Access<&SwvkPipelineLayout::m_flags>;
  // The friend is inline, so something here has to use it
  auto keepFlagsOf = &flagsOf;
  const Rc<vk::DeviceFn>& SwvkDevice::vkd() {
    // A function table without a driver, of which only one entry is used
    static Rc<vk::DeviceFn> fn = [] { alignas(vk::DeviceFn) static char data[sizeof(vk::DeviceFn)] = { }; auto p = reinterpret_cast<vk::DeviceFn*>(data); const_cast<PFN_vkDestroyPipeline&>(p->vkDestroyPipeline) = &destroyStub; p->incRef(); return Rc<vk::DeviceFn>(p); }();
    return fn; }
DAKTLIB_END_NAMESPACE_SWVK
#define M(x) Swvk##x
#define DEVICE SwvkDevice
#define IMAGEARG(x) *x
#include "body.inc"
void case_up(const Case& c, Result& r);

static std::vector<uint32_t> formats(bool (*fn)(const SwvkFormatInfo&)) { std::vector<uint32_t> r; auto add = [&](uint32_t f) { auto* i = lookupFormatInfo(VkFormat(f)); if (i && i->elementSize && fn(*i)) r.push_back(f); }; for (uint32_t f = 1u; f < 185u; f++) add(f); add(VK_FORMAT_A8_UNORM); add(VK_FORMAT_A1B5G5R5_UNORM_PACK16); add(VK_FORMAT_A4R4G4B4_UNORM_PACK16); add(VK_FORMAT_A4B4G4R4_UNORM_PACK16); return r; }
static bool isInt(uint32_t f) { auto& i = *lookupFormatInfo(VkFormat(f)); return i.flags.test(SwvkFormatFlag::kSampledUInt) || i.flags.test(SwvkFormatFlag::kSampledSInt); }
static auto typeOf(uint32_t f) { return SwvkBuiltInShader::determineSampledType(VkFormat(f), VK_IMAGE_ASPECT_COLOR_BIT); }
// The format of the texel buffer view, as the context picks it
static uint32_t texelFormat(uint32_t f) { switch (f) {
  case VK_FORMAT_S8_UINT: return VK_FORMAT_R8_UINT; case VK_FORMAT_D16_UNORM: return VK_FORMAT_R16_UINT; case VK_FORMAT_D16_UNORM_S8_UINT: return VK_FORMAT_R16G16_UINT;
  case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D32_SFLOAT: return VK_FORMAT_R32_UINT; case VK_FORMAT_D32_SFLOAT_S8_UINT: return VK_FORMAT_R32G32_UINT; case VK_FORMAT_A8_UNORM: return VK_FORMAT_R8_UNORM;
  case VK_FORMAT_R5G6B5_UNORM_PACK16: case VK_FORMAT_B5G6R5_UNORM_PACK16: case VK_FORMAT_A1R5G5B5_UNORM_PACK16: case VK_FORMAT_A1B5G5R5_UNORM_PACK16: return VK_FORMAT_R16_UINT;
  case VK_FORMAT_B8G8R8A8_SRGB: case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM; case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return VK_FORMAT_A2B10G10R10_UNORM_PACK32; case VK_FORMAT_A2R10G10B10_SNORM_PACK32: return VK_FORMAT_A2B10G10R10_SNORM_PACK32;
  default: { auto& i = *lookupFormatInfo(VkFormat(f)); return i.flags.test(SwvkFormatFlag::kBlockCompressed) ? (i.elementSize > 8u ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32_UINT) : f; } } }

// usage: <random cases> [directory for modules of the port]
int main(int argc, char** argv) {
  test::Checker quiet; Rng rng{1u}; std::vector<Case> cases; uint64_t random = std::strtoull(argv[1], nullptr, 10);
  auto add = [&](uint32_t kind, std::initializer_list<uint32_t> p) { Case c; c.kind = kind; std::copy(p.begin(), p.end(), c.p.begin()); cases.push_back(c); };
  auto color = formats([](const SwvkFormatInfo& i) { return i.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT; });
  auto depth = formats([](const SwvkFormatInfo& i) { return (i.aspectMask & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0u; });
  const uint32_t V1D = VK_IMAGE_VIEW_TYPE_1D, V2D = VK_IMAGE_VIEW_TYPE_2D, V3D = VK_IMAGE_VIEW_TYPE_3D, V1A = VK_IMAGE_VIEW_TYPE_1D_ARRAY, V2A = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  auto all = color; all.insert(all.end(), depth.begin(), depth.end());
  // View type and sample count that go together
  std::vector<std::pair<uint32_t, uint32_t>> shapes = { { V1D, 1u }, { V1A, 1u }, { V3D, 1u } }; for (uint32_t s = 1u; s <= 16u; s *= 2u) { shapes.push_back({ V2D, s }); shapes.push_back({ V2A, s }); }
  for (uint32_t f : color) for (uint32_t v : { V1D, V1A, V2D, V2A, V3D }) add(Clear, { v, f });
  for (uint32_t f : all) { if (f == VK_FORMAT_S8_UINT) continue; for (auto [v, s] : shapes) for (uint32_t d = 1u; d <= 16u; d *= 2u) for (uint32_t m = 0u; m < 3u; m++) { if (s > 1u && m && isInt(f)) continue; add(Blit, { v, f, d, s, m }); } }
  for (uint32_t f : color) add(MipGen, { f });
  for (uint32_t f : all) for (uint32_t b = 0u; b < 96u; b++) add(MipGenSupport, { f, b });
  for (uint32_t f : all) for (auto [v, s] : shapes) { uint32_t a = lookupFormatInfo(VkFormat(f))->aspectMask;
    for (uint32_t m : { 1u, 2u, 4u, 6u }) for (uint32_t b = 0u; b < 2u; b++) if ((a & m) == m && (!b || m == 4u)) add(ImageCopy, { v, f, m, s, b });
    for (uint32_t m : { 1u, 2u, 4u, 6u }) for (uint32_t b = 0u; b < 2u; b++) if ((a & m) == m && (!b || m == 4u)) for (uint32_t d : all) {
      // All pairs of depth formats, and for color the same format
      bool same = m == 1u ? d == f : (lookupFormatInfo(VkFormat(d))->aspectMask & m) == m; if (same) add(BufferToImage, { v, d, f, texelFormat(d), m, s, b }); } }
  for (uint32_t f : all) { if (f == VK_FORMAT_S8_UINT) continue; for (uint32_t v : { V1D, V1A, V2D, V2A, V3D }) add(ImageToBuffer, { v, f, texelFormat(f) }); }
  for (uint32_t a : all) for (uint32_t b : all) for (uint32_t x : { 1u, 2u, 4u, 6u }) for (uint32_t y : { 1u, 2u, 4u, 6u }) add(CopyFormats, { a, x, b, y });
  const uint32_t modes[] = { VK_RESOLVE_MODE_NONE, VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, VK_RESOLVE_MODE_AVERAGE_BIT, VK_RESOLVE_MODE_MIN_BIT, VK_RESOLVE_MODE_MAX_BIT };
  for (uint32_t f : all) for (uint32_t v : { V2D, V2A }) for (uint32_t s = 2u; s <= 16u; s *= 2u) for (uint32_t m : modes) for (uint32_t t : modes) for (uint32_t b = 0u; b < 2u; b++) {
    uint32_t a = lookupFormatInfo(VkFormat(f))->aspectMask;
    if ((a & 3u) ? (a == 1u && !m) : m != 0u) continue; if ((a & 4u) ? t == VK_RESOLVE_MODE_AVERAGE_BIT : t != 0u) continue; if (b && (!t || m)) continue; if (m == VK_RESOLVE_MODE_AVERAGE_BIT && isInt(f)) continue;
    add(Resolve, { v, f, s, m, t, b }); }
  for (uint64_t i = 0u; i < random; i++) {
    auto pick = [&](const std::vector<uint32_t>& f) { return f[rng(uint32_t(f.size()))]; };
    // A render pass with holes, and a render target of the kind of the destination
    uint32_t dst = pick(color), rt = rng(8u); std::array<uint32_t, 8> c; for (auto& x : c) x = rng(3u) ? pick(color) : 0u; do c[rt] = pick(color); while (typeOf(c[rt]) != typeOf(dst));
    add(InputCopy, { rng(2u) ? V2D : V2A, rng(2u) ? V2D : V2A, dst, rt, c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], rng(2u) ? pick(depth) : 0u });
    uint32_t type = rng(3u), mips = 1u + rng(12u); uint32_t f = pick(all);
    add(MipGenViews, { type, 1u + rng(5000u), type ? 1u + rng(5000u) : 1u, type == 2u ? 1u + rng(2000u) : 1u, rng(7u), f, rng(256u), uint32_t(lookupFormatInfo(VkFormat(f))->aspectMask), rng(4u), mips, rng(9u), 1u + rng(9u), rng(2u) });
    // Without stencil on its own: there the port differs, since upstream creates a view without aspects
    uint32_t aspects = 1u + rng(7u); if (aspects == VK_IMAGE_ASPECT_STENCIL_BIT) aspects = 6u;
    add(ResolveViews, { rng(3u), rng(3u), 1u + rng(7u), rng(12u), rng(9u), 1u + rng(3u), aspects, rng(12u), rng(9u), 1u + rng(3u), pick(all), pick(all), (uint32_t[]){ 0u, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT }[rng(3u)], rng(256u) });
  }
  const char* names[KindCount] = { "clear", "blit", "mipgen pipeline", "mipgen support", "mipgen views", "image copy", "input attachment copy", "buffer to image", "image to buffer", "copy formats", "resolve", "resolve views" };
  struct Sum { uint64_t cases, modules, words, values, bad; } sums[KindCount] = { }; uint64_t file = 0u, bad = 0u;
  for (size_t n = 0u; n < cases.size(); n++) { auto& c = cases[n]; auto& sum = sums[c.kind];
    uint32_t b = c.p[1]; g_caps = { true, true, true, ~0ull, 65536u };
    if (c.kind == MipGenSupport) g_caps = { b % 2u != 0u, b / 2u % 2u != 0u, b / 4u % 2u != 0u, (b / 8u % 2u ? VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT : 0u) | (b / 16u % 2u ? VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT : 0u), b / 32u == 0u ? 4095u : b / 32u == 1u ? 8192u : 65536u };
    Result u, p; case_up(c, u); runCase(c, p); sum.cases++; sum.modules += p.modules.size(); sum.values += p.trace.size() / 2u; for (auto& m : p.modules) sum.words += m.size();
    if (u.modules != p.modules || u.trace != p.trace) { sum.bad++; if (bad++ < 10u) { std::printf("%s", names[c.kind]); for (uint32_t x : c.p) std::printf(" %u", x); std::printf(": modules %s, trace %s\n", u.modules == p.modules ? "equal" : "differ", u.trace == p.trace ? "equal" : "differ"); } }
    if (argc > 2 && c.kind != MipGen) for (auto& m : p.modules) if (file++ % (c.kind == InputCopy ? 7u : 23u) == 0u) { std::ofstream f(std::string(argv[2]) + "/" + std::to_string(c.kind) + "_" + std::to_string(n) + "_" + std::to_string(&m - p.modules.data()) + ".spv", std::ios::binary); f.write(reinterpret_cast<const char*>(m.data()), std::streamsize(m.size() * 4u)); } }
  for (uint32_t k = 0u; k < KindCount; k++) std::printf("%-22s %8llu cases %8llu modules %12llu words %10llu values %llu mismatches\n", names[k], (unsigned long long)sums[k].cases, (unsigned long long)sums[k].modules, (unsigned long long)sums[k].words, (unsigned long long)sums[k].values, (unsigned long long)sums[k].bad);
  return bad != 0u;
}
