/// @file context_draw_game_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws with shaders of the game on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25
///
/// What the shaders compute is not known here. Every pass is drawn twice, once after all others in
/// one context and once in a context of its own, which has to give the same image. The shaders are
/// not part of the repository, so the test is skipped if they are missing. Their folder is
/// swtor_shader_dump, or what SWVK_SHADER_CORPUS says.

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader.hxx>
#include <d3d9/shader_analysis.hxx>
#include <d3d9/shader_converter.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/spec_data.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_samples.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/shader.hxx>
#include <util/bit.hxx>
#include <util/env.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fs = dakt::filesystem;

using test::real::RealDevice;
using test::samples::Color;
using test::samples::Contents;
using test::samples::Position;
using test::samples::Recording;
using test::samples::SampleIo;
using test::samples::Subject;
using Vector                       = dakt::array<float, 4U>;

constexpr VkExtent3D   kSize       = {.width = 32U, .height = 16U, .depth = 1U};
constexpr uint32t      kTargets    = 2U;
constexpr uint32t      kVariants   = 3U;
constexpr uint32t      kFaces      = 6U;
constexpr VkDeviceSize kBufferSize = 65'536U;

/// @brief The files of a vertex and a pixel shader that are used together
struct Pass {
    fs::path vs;
    fs::path ps;
};

/// @brief The shaders of a device, created as the frontend does
class ShaderFactory {

  public:
    explicit ShaderFactory(SwvkDevice& device)
        : m_device(&device) {
      m_info.irCreateInfo.options = device.getShaderCompileOptions();
      m_info.irCreateInfo.options.flags.set(SwvkShaderCompileFlag::kSemanticIo);
    }

    [[nodiscard]] auto get(const fs::path& path) -> Rc<SwvkShader> {
      Rc<SwvkShader>& shader = m_shaders[path];

      if (shader == nullptr) {
        shader = create(path);
      }

      return shader;
    }

  private:
    SwvkDevice*                         m_device;
    D3D9ShaderCreateInfo                m_info;
    D3D9ShaderModuleSet                 m_modules;
    dakt::map<fs::path, Rc<SwvkShader>> m_shaders;

    [[nodiscard]] auto                  create(const fs::path& path) -> Rc<SwvkShader> {
      dakt::ifstream           file(path, dakt::ios_base::binary);
      const dakt::vector<char> Chars{dakt::istreambuf_iterator<char>(file),
                                     dakt::istreambuf_iterator<char>()};
      dakt::vector<uint8t>     data(Chars.size());
      dakt::memcpy(data.data(), Chars.data(), data.size());

      const D3D9ShaderAnalysis Analysis(dxbc_spv::util::ByteReader(data), false);

      if (!Analysis) {
        return nullptr;
      }

      const bool           bPixel = path.filename().string().starts_with("ps_");
      const D3D9ShaderType Type =
        bPixel ? D3D9ShaderType::kPixelShader : D3D9ShaderType::kVertexShader;
      const auto           Code           = dakt::span(data).first(Analysis.getLength());

      D3D9ShaderCreateInfo info           = m_info;
      info.irCreateInfo.flatShadingInputs = Analysis.getFlatShadingMask();

      return m_modules
        .getShaderModule(
          *m_device, computeShaderKey(Type, Code, info.shaderOptions), Analysis, info, Code)
        .getShader();
    }
};

/// @brief What the shaders read. Each pass uses one of a few variants.
class Resources {

  public:
    Resources(Recording& context, SampleIo& io) {
      SwvkDevice&    device = context.device();
      SwvkSamplerKey key;
      key.setFilter(VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST);
      key.setLodRange(0.0F, 0.0F, 0.0F);

      for (uint32t i = 0U; i < kVariants; i++) {
        m_constants[i] = createBuffer(device, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, i);
        m_vertices[i]  = createBuffer(device, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, i);
        m_samplers[i]  = device.createSampler(key);
        key.setFilter(VK_FILTER_NEAREST, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST);
        key.setAddressModes(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                            i == 0U ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
                                    : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                            VK_SAMPLER_ADDRESS_MODE_REPEAT);

        m_flat[i]   = createTexture(device, VK_IMAGE_VIEW_TYPE_2D, i + 1U);
        m_cube[i]   = createTexture(device, VK_IMAGE_VIEW_TYPE_CUBE, kFaces);
        m_volume[i] = createTexture(device, VK_IMAGE_VIEW_TYPE_3D, 1U);

        for (const Rc<SwvkImageView>& view : {m_flat[i], m_cube[i], m_volume[i]}) {
          io.fill(*context, Rc<SwvkImage>(view->image()));
        }
      }
    }

    [[nodiscard]] auto constants(uint32t variant) const -> const Rc<SwvkBuffer>& {
      return m_constants[variant % kVariants];
    }

    [[nodiscard]] auto vertices(uint32t variant) const -> const Rc<SwvkBuffer>& {
      return m_vertices[variant % kVariants];
    }

    [[nodiscard]] auto sampler(uint32t variant) const -> const Rc<SwvkSampler>& {
      return m_samplers[variant % kVariants];
    }

    [[nodiscard]] auto texture(VkImageViewType type, uint32t variant) const
      -> const Rc<SwvkImageView>& {
      const uint32t Index = variant % kVariants;

      switch (type) {
        case VK_IMAGE_VIEW_TYPE_CUBE: return m_cube[Index];
        case VK_IMAGE_VIEW_TYPE_3D  : return m_volume[Index];
        default                     : return m_flat[Index];
      }
    }

  private:
    dakt::array<Rc<SwvkBuffer>, kVariants>    m_constants;
    dakt::array<Rc<SwvkBuffer>, kVariants>    m_vertices;
    dakt::array<Rc<SwvkSampler>, kVariants>   m_samplers;
    dakt::array<Rc<SwvkImageView>, kVariants> m_flat;
    dakt::array<Rc<SwvkImageView>, kVariants> m_cube;
    dakt::array<Rc<SwvkImageView>, kVariants> m_volume;

    /// @returns Uniform buffers with unit matrices, or vertices with a rectangle in every attribute
    [[nodiscard]] static auto
    createBuffer(SwvkDevice& device, VkBufferUsageFlags usage, uint32t variant) -> Rc<SwvkBuffer> {
      constexpr float      kStep   = 0.05F;
      constexpr float      kCorner = 0.9F;

      const bool           bVertex = usage == VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
      const Rc<SwvkBuffer> Buffer  = device.createBuffer(
        {
         .size   = kBufferSize,
         .usage  = usage,
         .stages = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT
                   | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
                   | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
         .access = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT,
        },
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

      dakt::vector<Vector> data(kBufferSize / sizeof(Vector));

      for (usize i = 0U; i < data.size(); i++) {
        if (bVertex) {
          // One vertex after the other, for a strip
          const usize Vertex = i / kMaxNumVertexAttributes;
          data[i]            = {(Vertex & 1U) != 0U ? kCorner : -kCorner,
                                (Vertex & 2U) != 0U ? kCorner : -kCorner,
                                test::samples::kTolerance + (kStep * static_cast<float>(variant)),
                                1.0F};
        } else {
          data[i].fill(kStep * static_cast<float>(variant));
          data[i][i % data[i].size()] = 1.0F;
        }
      }

      dakt::memcpy(Buffer->mapPtr(0U), data.data(), kBufferSize);
      return Buffer;
    }

    /// @brief Creates a texture, whose contents differ with the number of layers
    ///
    /// All but volumes have a depth format. The shaders can sample them with a comparison as well,
    /// which a specialization constant turns off. The validation layer does not see that it is off,
    /// and reports formats that do not support it.
    /// @returns A view for shaders
    [[nodiscard]] static auto
    createTexture(SwvkDevice& device, VkImageViewType type, uint32t layers) -> Rc<SwvkImageView> {
      constexpr VkExtent3D kCubeSize   = {.width = 8U, .height = 8U, .depth = 1U};
      constexpr VkExtent3D kVolumeSize = {.width = 8U, .height = 8U, .depth = 4U};

      const bool           bCube       = type == VK_IMAGE_VIEW_TYPE_CUBE;
      const bool           bVolume     = type == VK_IMAGE_VIEW_TYPE_3D;

      const bool           bDepth      = !bVolume;

      SwvkImageCreateInfo  info;
      info.type        = bVolume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
      info.format      = bDepth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
      info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
      info.extent      = kSize;
      info.numLayers   = layers;
      info.mipLevels   = 1U;
      info.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | test::samples::attachmentUsage(info.format);
      info.stages      = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      info.access      = VK_ACCESS_SHADER_READ_BIT;

      if (bDepth) {
        info.stages |=
          VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        info.access |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                       | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
      } else {
        info.stages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        info.access |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      }

      info.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

      if (bCube) {
        info.extent = kCubeSize;
        info.flags  = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
      } else if (bVolume) {
        info.extent = kVolumeSize;
        info.flags  = VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
      }

      SwvkImageViewKey key;
      key.viewType   = type;
      key.format     = info.format;
      key.usage      = VK_IMAGE_USAGE_SAMPLED_BIT;
      key.layout     = info.layout;
      key.aspects    = bDepth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
      key.mipCount   = 1U;
      key.layerIndex = static_cast<uint16t>(bCube || bVolume ? 0U : layers - 1U);
      key.layerCount = static_cast<uint16t>(bCube ? layers : 1U);
      return device.createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)->createView(key);
    }
};

/// @brief Tells the context about everything that a pass needs, and draws a rectangle
void drawPass(const Recording&             context,
              const Resources&             resources,
              const dakt::vector<Subject>& targets,
              const Rc<SwvkShader>&        vs,
              const Rc<SwvkShader>&        ps,
              uint32t                      index) {
  constexpr uint32t kStride = kMaxNumVertexAttributes * sizeof(Vector);

  SwvkRenderTargets renderTargets;

  for (usize i = 0U; i < targets.size(); i++) {
    if ((ps->metadata().outputs.computeMask() & (1U << i)) != 0U) {
      renderTargets.color[i].view = test::samples::createView(*targets[i].image);
    }
  }

  context->bindRenderTargets(dakt::move(renderTargets), 0U);
  context->bindShader<VK_SHADER_STAGE_VERTEX_BIT>(Rc<SwvkShader>(vs));
  context->bindShader<VK_SHADER_STAGE_FRAGMENT_BIT>(Rc<SwvkShader>(ps));

  dakt::vector<SwvkVertexInput> attributes;

  for (const uint32t Location : bit::BitMask(vs->metadata().inputs.computeMask())) {
    attributes.emplace_back(
      SwvkVertexAttribute{.location = Location,
                          .binding  = 0U,
                          .format   = VK_FORMAT_R32G32B32A32_SFLOAT,
                          .offset   = Location * static_cast<uint32t>(sizeof(Vector))});
  }

  const SwvkVertexInput Binding(SwvkVertexBinding{.binding = 0U, .extent = kStride});
  context->setInputLayout(attributes, dakt::span(&Binding, 1U));
  context->bindVertexBuffer(0U, SwvkBufferSlice(resources.vertices(index)), kStride);
  context->setInputAssemblyState(
    SwvkInputAssemblyState(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false));

  for (uint32t i = 0U; i < kD3D9ConstantBufferCount; i++) {
    const auto Stage = i < static_cast<uint32t>(D3D9ConstantBufferIndex::kPsShared)
                         ? VK_SHADER_STAGE_VERTEX_BIT
                         : VK_SHADER_STAGE_FRAGMENT_BIT;
    context->bindUniformBuffer(Stage, i, SwvkBufferSlice(resources.constants(index + i)));
  }

  for (const SwvkShaderDescriptor& binding : ps->getLayout().getBindings()) {
    const uint32t Slot = binding.getResourceIndex();

    if (binding.getDescriptorType() == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) {
      context->bindResourceImageView(
        VK_SHADER_STAGE_FRAGMENT_BIT,
        Slot,
        Rc<SwvkImageView>(resources.texture(binding.getViewType(), index + Slot)));
    } else if (binding.getDescriptorType() == VK_DESCRIPTOR_TYPE_SAMPLER) {
      context->bindResourceSampler(
        VK_SHADER_STAGE_FRAGMENT_BIT, Slot, Rc<SwvkSampler>(resources.sampler(index + Slot)));
    }
  }

  D3D9SpecData data;
  data.setPsShaderModel(3U);
  data.setAlphaCompareOp(index % 4U == 0U ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_ALWAYS);
  data.setPsBoolConstants(index);
  context->setSpecConstants(0U, dakt::bit_cast<dakt::array<uint32t, kMaxNumSpecConstants>>(data));

  dakt::array<uint32t, 4U> pushData = {};
  pushData.fill(index);
  context->pushData(VK_SHADER_STAGE_ALL_GRAPHICS, 0U, dakt::as_bytes(dakt::span(pushData)));

  SwvkRasterizerState rasterizer;
  rasterizer.setDepthClip(index % 2U == 0U);
  context->setRasterizerState(rasterizer);

  SwvkMultisampleState multisample;
  multisample.setSampleMask(1U);
  context->setMultisampleState(multisample);

  SwvkBlendMode blend;
  blend.setWriteMask(VK_COLOR_COMPONENT_R_BIT
                     | VK_COLOR_COMPONENT_G_BIT
                     | VK_COLOR_COMPONENT_B_BIT
                     | VK_COLOR_COMPONENT_A_BIT);

  if (index % 3U == 1U) {
    blend.setBlendEnable(true);
    blend.setColorOp(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_OP_ADD);
    context->setBlendConstants({.r = 1.0F, .g = 0.0F, .b = 1.0F, .a = 1.0F});
  }

  context->setBlendMode(0U, blend);
  context->setBlendMode(1U, blend);

  const SwvkViewport Viewport = {
   .viewport = {.x        = 0.0F,
                .y        = 0.0F,
                .width    = static_cast<float>(kSize.width),
                .height   = static_cast<float>(kSize.height),
                .minDepth = 0.0F,
                .maxDepth = 1.0F},
   .scissor  = {.offset = {.x = static_cast<int32t>(index % 4U), .y = 0},
                .extent = {.width = kSize.width, .height = kSize.height}},
  };
  context->setViewports(dakt::span(&Viewport, 1U));

  constexpr VkDrawIndirectCommand kDraw = {
   .vertexCount = 4U, .instanceCount = 1U, .firstVertex = 0U, .firstInstance = 0U};
  context->draw(dakt::span(&kDraw, 1U));
}

[[nodiscard]] auto createTargets(Recording& context, SampleIo& io) -> dakt::vector<Subject> {
  dakt::vector<Subject> targets;
  targets.reserve(kTargets);

  for (uint32t i = 0U; i < kTargets; i++) {
    targets.push_back(test::samples::createFilled(io, context, {.extent = kSize}));
  }

  return targets;
}

/// @returns Number of texels that differ
[[nodiscard]] auto countDifferences(Contents& a, const Contents& b) -> usize {
  usize count = 0U;

  a.forEach([&](VkImageAspectFlags aspect, const Position& at, const Color& value) -> void {
    count += dakt::bit_cast<dakt::array<uint32t, 4U>>(value)
                 == dakt::bit_cast<dakt::array<uint32t, 4U>>(b.at(aspect, at))
               ? 0U
               : 1U;
  });

  return count;
}

void checkPasses(test::Checker& checker, const RealDevice& real, dakt::span<const Pass> passes) {
  ShaderFactory                       shaders(*real.device());
  SampleIo                            io(real.device());
  Recording                           all(real.device());
  const Resources                     Shared(all, io);

  dakt::vector<dakt::vector<Subject>> targets;
  targets.reserve(passes.size());
  uint32t visible = 0U;

  for (uint32t i = 0U; i < passes.size(); i++) {
    targets.push_back(createTargets(all, io));
  }

  // Everything in one list, and most of it in a random order of state
  for (uint32t i = 0U; i < passes.size(); i++) {
    const Rc<SwvkShader> Vs = shaders.get(passes[i].vs);
    const Rc<SwvkShader> Ps = shaders.get(passes[i].ps);
    checker.check(Vs != nullptr && Ps != nullptr, "the shaders are valid");
    drawPass(all, Shared, targets[i], Vs, Ps, i);
  }

  dakt::vector<SampleIo::Pending> results;
  results.reserve(usize{kTargets} * targets.size());

  for (const dakt::vector<Subject>& subjects : targets) {
    for (const Subject& subject : subjects) {
      results.push_back(io.read(*all, subject.image));
    }
  }

  all.finish();

  for (uint32t i = 0U; i < passes.size(); i++) {
    Recording                   alone(real.device());
    const dakt::vector<Subject> Targets = createTargets(alone, io);
    drawPass(alone, Shared, Targets, shaders.get(passes[i].vs), shaders.get(passes[i].ps), i);

    dakt::vector<SampleIo::Pending> expected;
    expected.reserve(Targets.size());

    for (const Subject& subject : Targets) {
      expected.push_back(io.read(*alone, subject.image));
    }

    alone.finish();
    usize changed = 0U;

    for (usize t = 0U; t < Targets.size(); t++) {
      Contents found = results[(usize{i} * kTargets) + t].get();
      checker.check(countDifferences(found, expected[t].get()) == 0U,
                    passes[i].ps.filename().string());
      changed += countDifferences(found, Targets[t].model);
    }

    visible += changed != 0U ? 1U : 0U;
  }

  dakt::cout << "  " << visible << " of " << passes.size() << " passes draw something\n";
  checker.check(visible > passes.size() / 2U, "most passes draw something");
}

/// @returns Folder of the dump
/// @throws SkipError if there is none
auto findCorpus() -> fs::path {
  const dakt::string Variable = env::getEnvVar("SWVK_SHADER_CORPUS");
  fs::path           path     = str::toPath(Variable.empty() ? SWVK_SHADER_CORPUS_DIR : Variable);

  if (!fs::exists(path / "manifest.json")) {
    throw test::real::SkipError("the shaders of the game are not there");
  }

  return path;
}

/// @returns The value if a line of the manifest has the key, or an empty string
auto findValue(const dakt::string& line, dakt::string_view key) -> dakt::string {
  const dakt::string Prefix = str::format('"', key, "\": \"");
  const usize        Start  = line.find(Prefix);

  if (Start == dakt::string::npos) {
    return {};
  }

  const usize First = Start + Prefix.size();
  return line.substr(First, line.find('"', First) - First);
}

/// @returns Different pairs of a manifest, evenly spread over all of them
///
/// The manifest has one value per line, with the pixel shader of a pass before the vertex shader.
auto readPasses(const fs::path& manifest, const fs::path& directory, usize count)
  -> dakt::vector<Pass> {
  dakt::vector<Pass>      all;
  dakt::set<dakt::string> known;
  dakt::string            ps;
  dakt::ifstream          file(manifest);

  for (dakt::string line; dakt::getline(file, line);) {
    if (dakt::string pixel = findValue(line, "ps"); !pixel.empty()) {
      ps = dakt::move(pixel);
    } else if (const dakt::string Vs = findValue(line, "vs");
               !Vs.empty() && !ps.empty() && known.insert(ps).second) {
      all.push_back({.vs = directory / Vs, .ps = directory / ps});
    }
  }

  dakt::vector<Pass> result;
  const usize        Count = dakt::min(count, all.size());
  result.reserve(Count);

  for (usize i = 0U; i < Count; i++) {
    result.push_back(all[i * all.size() / Count]);
  }

  return result;
}

void run(test::Checker& checker) {
  constexpr usize    kMaterials = 24U;
  constexpr usize    kInterface = 16U;

  const fs::path     Corpus     = findCorpus();
  dakt::vector<Pass> passes = readPasses(Corpus / "manifest.json", Corpus / "shaders", kMaterials);

  // Those of the interface, if they are there
  dakt::ranges::copy(
    readPasses(Corpus / "manifest_trace.json", Corpus / "shaders_trace", kInterface),
    dakt::back_inserter(passes));

  checker.check(!passes.empty(), "there are shaders");

  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  // Only complete pipelines, since linked ones may differ from them in the last bit
  for (const char* szConfig :
       {"swvk.enableGraphicsPipelineLibrary = False",
        "swvk.enableGraphicsPipelineLibrary = False;swvk.tilerMode = True"}) {
    dakt::cout << "\"" << szConfig << "\"\n" << dakt::flush;
    test::real::forEachModel(
      checker,
      [&checker, &passes](const RealDevice& real) -> void { checkPasses(checker, real, passes); },
      {.config = szConfig});
  }

  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", nullptr);
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
