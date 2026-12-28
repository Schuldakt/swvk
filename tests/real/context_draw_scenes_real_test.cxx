/// @file context_draw_scenes_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws with every kind of resource on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <iostream>
#include <span>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_access.hxx>
#include <support/context_draw.hxx>
#include <support/context_samples.hxx>
#include <support/context_shaders.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/shader.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::context::Access;
using test::draws::Call;
using test::draws::Feature;
using test::draws::Quad;
using test::draws::Scene;
using test::draws::State;
using test::real::RealDevice;
using test::samples::Color;
using test::samples::Position;
using test::samples::SampleIo;
using test::samples::Subject;

constexpr VkImageAspectFlags    kColorAspect = VK_IMAGE_ASPECT_COLOR_BIT;
constexpr VkSampleCountFlagBits kFour        = VK_SAMPLE_COUNT_4_BIT;

/// @brief What a texture is created with
struct TextureDesc {
    VkFormat              format  = VK_FORMAT_R8G8B8A8_UNORM;
    VkImageType           type    = VK_IMAGE_TYPE_2D;
    VkExtent3D            extent  = test::draws::kTargetSize;
    uint32t               layers  = 1U;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    VkImageCreateFlags    flags   = 0U;
};

/// @returns A texture that has a pattern
auto createTexture(Scene& scene, const TextureDesc& desc) -> Subject {
  const bool          bDepth = test::samples::isDepthFormat(desc.format);

  SwvkImageCreateInfo info;
  info.type        = desc.type;
  info.format      = desc.format;
  info.flags       = desc.flags;
  info.sampleCount = desc.samples;
  info.extent      = desc.extent;
  info.numLayers   = desc.layers;
  info.mipLevels   = 1U;
  info.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | test::samples::attachmentUsage(desc.format);
  info.stages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                | (bDepth ? VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                              | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
                          : VkPipelineStageFlags{VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT});
  info.access =
    VK_ACCESS_SHADER_READ_BIT
    | (bDepth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                  | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
              : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
  info.layout               = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

  const Rc<SwvkImage> Image = scene.device().createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  return {.image = Image, .model = scene.io().fill(*scene.context(), Image)};
}

/// @returns A view of the whole texture for shaders
auto createSampledView(SwvkImage& image, VkImageViewType type) -> Rc<SwvkImageView> {
  SwvkImageViewKey key;
  key.viewType   = type;
  key.format     = image.info().format;
  key.usage      = VK_IMAGE_USAGE_SAMPLED_BIT;
  key.layout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  key.aspects    = test::samples::isDepthFormat(key.format) ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                            : VK_IMAGE_ASPECT_COLOR_BIT;
  key.mipCount   = 1U;
  key.layerCount = static_cast<uint16t>(image.info().numLayers);
  return image.createView(key);
}

void bindTexture(Scene& scene, uint32t slot, Rc<SwvkImageView> view) {
  scene.context()->bindResourceImageView(VK_SHADER_STAGE_FRAGMENT_BIT, slot, dakt::move(view));
}

[[nodiscard]] auto add(const Color& a, const Color& b) noexcept -> Color {
  return {a[0U] + b[0U], a[1U] + b[1U], a[2U] + b[2U], a[3U] + b[3U]};
}

/// @returns A state with one color target and nothing else
[[nodiscard]] auto makeState(Feature feature) -> State {
  State state;
  state.features = feature;
  state.hasDepth = false;
  state.texture.reset();
  return state;
}

/// @brief Draws all rectangles
void drawAll(Scene& scene, const State& state) {
  for (uint32t i = 0U; i < test::draws::kQuadCount; i++) {
    scene.draw(state, i);
  }
}

/// @brief Textures of each type, and what is read without them
void checkTextures(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t kFaces  = 6U;
  constexpr uint32t kSlices = 4U;

  SampleIo          io(real.device());
  Scene             scene(real.device(), io);

  // The color is the direction or the coordinate, so the vertices have those
  const auto SetColors = [&scene](const auto& colorOf) -> void {
    dakt::vector<Quad> quads;

    for (uint32t i = 0U; i < test::draws::kQuadCount; i++) {
      quads.push_back(scene.quad(1U, i));
      quads.back().color = colorOf(i);
    }

    scene.setQuads(1U, quads);
  };

  State state        = makeState(Feature::kCube);
  state.colors       = 1U;

  const Subject Cube = createTexture(scene,
                                     {
                                      .extent = {.width = 1U, .height = 1U, .depth = 1U},
                                      .layers = kFaces,
                                      .flags  = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT
  });
  bindTexture(
    scene, test::draws::kCubeSlot, createSampledView(*Cube.image, VK_IMAGE_VIEW_TYPE_CUBE));
  scene.context()->bindResourceSampler(
    VK_SHADER_STAGE_FRAGMENT_BIT, test::draws::kCubeSlot, Rc<SwvkSampler>(scene.sampler()));
  SetColors([](uint32t index) -> Color {
    const uint32t Face      = index % kFaces;
    Color         direction = {};
    direction[Face / 2U]    = Face % 2U == 0U ? 1.0F : -1.0F;
    return direction;
  });
  scene.setShading([&Cube](const Color& color, const Position& /*at*/) -> Color {
    uint32t face = 0U;

    for (uint32t i = 0U; i < 3U; i++) {
      if (color[i] != 0.0F) {
        face = (2U * i) + (color[i] < 0.0F ? 1U : 0U);
      }
    }

    return Cube.model.at(kColorAspect, {.layer = face});
  });
  drawAll(scene, state);
  scene.compare(checker, "a cube map");

  const Subject Volume = createTexture(scene,
                                       {
                                        .type   = VK_IMAGE_TYPE_3D,
                                        .extent = {.width = 2U, .height = 2U, .depth = kSlices},
                                        .flags  = VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT
  });
  bindTexture(
    scene, test::draws::kVolumeSlot, createSampledView(*Volume.image, VK_IMAGE_VIEW_TYPE_3D));
  scene.context()->bindResourceSampler(
    VK_SHADER_STAGE_FRAGMENT_BIT, test::draws::kVolumeSlot, Rc<SwvkSampler>(scene.sampler()));
  SetColors([](uint32t index) -> Color {
    constexpr float kFirst = 0.25F;
    constexpr float kSlice = 0.125F;
    return {kFirst + (test::draws::kHalf * static_cast<float>(index % 2U)),
            kFirst + (test::draws::kHalf * static_cast<float>((index / 2U) % 2U)),
            kSlice + (kFirst * static_cast<float>((index / 4U) % kSlices)),
            0.0F};
  });
  scene.setShading([&Volume](const Color& color, const Position& /*at*/) -> Color {
    return Volume.model.at(kColorAspect,
                           {.x     = color[0U] > test::draws::kHalf ? 1U : 0U,
                            .y     = color[1U] > test::draws::kHalf ? 1U : 0U,
                            .layer = static_cast<uint32t>(color[2U] * kSlices)});
  });
  state.features = Feature::kVolume;
  drawAll(scene, state);
  scene.compare(checker, "a volume texture");

  state               = makeState(Feature::kArray);
  const Subject Array = createTexture(scene, {.layers = 3U});
  scene.setShading([&Array](const Color& color, const Position& at) -> Color {
    return add(color, Array.model.at(kColorAspect, {.x = at.x, .y = at.y, .layer = 1U}));
  });
  bindTexture(
    scene, test::draws::kArraySlot, createSampledView(*Array.image, VK_IMAGE_VIEW_TYPE_2D_ARRAY));
  drawAll(scene, state);
  scene.compare(checker, "an array texture");

  state                      = makeState(Feature::kMultisampled);
  const Subject Multisampled = createTexture(scene, {.samples = kFour});
  scene.setShading([&Multisampled](const Color& color, const Position& at) -> Color {
    return add(color, Multisampled.model.at(kColorAspect, {.x = at.x, .y = at.y, .sample = 2U}));
  });
  bindTexture(scene,
              test::draws::kMultisampleSlot,
              createSampledView(*Multisampled.image, VK_IMAGE_VIEW_TYPE_2D));
  drawAll(scene, state);
  scene.compare(checker, "a multisampled texture");

  // Nothing is bound, not even a sampler, in the middle of draws with something
  scene.setShading({});
  bindTexture(scene, test::draws::kMultisampleSlot, nullptr);
  scene.draw(state, 3U);
  state         = makeState(Feature::kTexture);
  state.texture = 1U;
  scene.draw(state, 0U);
  scene.context()->bindResourceSampler(
    VK_SHADER_STAGE_FRAGMENT_BIT, test::draws::kTextureSlot, nullptr);
  scene.draw(state, 1U);
  state.texture.reset();
  scene.draw(state, 2U);
  scene.compare(checker, "no texture and no sampler");
}

/// @brief A depth texture that is read with a comparison, as the shadow map of the game
void checkShadowMap(test::Checker& checker, const RealDevice& real) {
  SampleIo       io(real.device());
  Scene          scene(real.device(), io);
  State          state  = makeState(Feature::kCompare);

  const Subject  Shadow = createTexture(scene, {.format = VK_FORMAT_D24_UNORM_S8_UINT});

  SwvkSamplerKey key    = scene.sampler()->key();
  key.setDepthCompare(true, VK_COMPARE_OP_LESS_OR_EQUAL);
  scene.context()->bindResourceSampler(
    VK_SHADER_STAGE_FRAGMENT_BIT, test::draws::kCompareSlot, real.device()->createSampler(key));
  bindTexture(
    scene, test::draws::kCompareSlot, createSampledView(*Shadow.image, VK_IMAGE_VIEW_TYPE_2D));

  scene.setShading([&Shadow](const Color& color, const Position& at) -> Color {
    const float fDepth  = Shadow.model.at(VK_IMAGE_ASPECT_DEPTH_BIT, at)[0U];
    const float fResult = test::draws::kCompareReference <= fDepth ? 1.0F : 0.0F;
    return add(color, {fResult, fResult, fResult, fResult});
  });
  // Only half of the colors, so that not everything is white
  state.blend = State::makeBlend(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
  drawAll(scene, state);
  scene.compare(checker, "a shadow map");

  // The other way around, by changing only the sampler
  key.setDepthCompare(true, VK_COMPARE_OP_GREATER);
  scene.draw(state, 0U);
  scene.context()->bindResourceSampler(
    VK_SHADER_STAGE_FRAGMENT_BIT, test::draws::kCompareSlot, real.device()->createSampler(key));
  scene.setShading([&Shadow](const Color& color, const Position& at) -> Color {
    const float fDepth  = Shadow.model.at(VK_IMAGE_ASPECT_DEPTH_BIT, at)[0U];
    const float fResult = test::draws::kCompareReference > fDepth ? 1.0F : 0.0F;
    return add(color, {fResult, fResult, fResult, fResult});
  });
  scene.draw(state, 1U);
  scene.compare(checker, "another sampler");
}

/// @brief A pass that reads its own render target, as the depth of field of the game does
void checkFeedbackLoop(test::Checker& checker, const RealDevice& real) {
  SampleIo   io(real.device());
  Scene      scene(real.device(), io);
  State      state = makeState(Feature::kTexture);

  const bool bExtension =
    real.device()->features().extAttachmentFeedbackLoopLayout.attachmentFeedbackLoopLayout
    != VK_FALSE;

  SwvkImageUsageInfo usage;
  usage.layout =
    bExtension ? VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT : VK_IMAGE_LAYOUT_GENERAL;
  usage.usage =
    bExtension ? VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT : VkImageUsageFlags{0U};

  // A regular draw to the target first
  state.texture = 0U;
  scene.draw(state, 0U);

  checker.check(scene.context()->ensureImageCompatibility(scene.target(0U).image, usage),
                "the image can be used in a feedback loop");

  // The targets come after the textures
  state.texture      = scene.textureCount() - 2U;
  state.feedbackLoop = kColorAspect;

  for (uint32t i = 0U; i < test::draws::kQuadCount; i++) {
    // As the frontend does before every such draw
    scene.context()->emitGraphicsBarrier(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                         VK_ACCESS_SHADER_READ_BIT);
    scene.draw(state, i);
  }

  state.texture      = 1U;
  state.feedbackLoop = 0U;
  scene.draw(state, 1U);
  scene.compare(checker, "a feedback loop");
}

/// @brief A multisampled image where the shader expects a regular one
void checkImplicitResolve(test::Checker& checker, const RealDevice& real) {
  SampleIo      io(real.device());
  Scene         scene(real.device(), io);
  State         state   = makeState(Feature::kTexture);

  const Subject Texture = createTexture(scene, {.samples = kFour});

  // The scene does not know the texture, so it is bound after its state
  scene.setState(state);
  bindTexture(
    scene, test::draws::kTextureSlot, createSampledView(*Texture.image, VK_IMAGE_VIEW_TYPE_2D));

  if (real.device()->config().enableImplicitResolves) {
    // Of the first sample, not of the average
    scene.setShading([&Texture](const Color& color, const Position& at) -> Color {
      return add(color, Texture.model.at(kColorAspect, at));
    });
  }

  drawAll(scene, state);
  scene.compare(checker, "an implicit resolve");

  // The next draw reads the contents that the image has then
  const test::samples::Value Value = {
   .codes = {50U, 60U, 70U, 255U}
  };
  const Rc<SwvkImageView> View = test::samples::createView(*Texture.image);
  test::samples::clearTarget(scene.context(), View, kColorAspect, Value);

  if (real.device()->config().enableImplicitResolves) {
    scene.setShading([Value](const Color& color, const Position& /*at*/) -> Color {
      return add(color, Value.color());
    });
  }

  scene.context()->flushCommandList(nullptr, 0U);
  drawAll(scene, state);
  scene.compare(checker, "an implicit resolve of new contents");
}

/// @brief Draws without rasterization, in between others
void checkRasterizerDiscard(test::Checker& checker, const RealDevice& real) {
  SampleIo io(real.device());
  Scene    scene(real.device(), io);
  State    state = makeState(Feature::kVsPushData);
  State    none  = makeState(Feature::kNoPosition);
  none.features.set(Feature::kDepthOnly);

  for (uint32t i = 0U; i < 4U; i++) {
    scene.draw(state, i);
    scene.draw(none, i);
    state.blend.setWriteMask(VK_COLOR_COMPONENT_G_BIT);
    scene.draw(state, i + 4U);
  }

  scene.compare(checker, "draws without rasterization");
}

/// @brief Two blend sources
void checkDualSource(test::Checker& checker, const RealDevice& real) {
  SampleIo io(real.device());
  Scene    scene(real.device(), io);
  State    state = makeState(Feature::kDualSource);
  state.blend = State::makeBlend(VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_SRC1_COLOR, VK_BLEND_OP_ADD);

  scene.draw(state, 0U);
  scene.draw(makeState(Feature::kVsPushData), 1U);

  // Products are rounded
  constexpr float kTolerance = 1.1F / test::draws::kColorSteps;
  test::samples::compare(
    checker, io, scene.context(), scene.subjects(), "two blend sources", kTolerance);
}

/// @brief A depth bias that depends on the slope
void checkSlope(test::Checker& checker, const RealDevice& real) {
  // The bias of a slope of 0 is 0, whatever the factor is
  constexpr float kFactor = 4.0F;

  SampleIo        io(real.device());
  Scene           scene(real.device(), io);
  State           state;
  state.depthStencil = State::makeDepthTest(VK_COMPARE_OP_ALWAYS, true);
  state.texture.reset();
  scene.draw(state, 0U);
  state.depthBias.depthBiasSlope = kFactor;
  scene.draw(state, 1U);
  scene.compare(checker, "a slope of 0");
}

/// @brief A big pass without a depth buffer, which is not synchronized at first
void checkManyDraws(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t kDraws = 150U;

  SampleIo          io(real.device());
  Scene             scene(real.device(), io);
  const Access      Context(*scene.context());
  State             state    = makeState(Feature::kPsConstants);
  bool              unsynced = false;
  bool              synced   = false;

  for (uint32t i = 0U; i < kDraws; i++) {
    state.psRange = i % test::draws::kEntryCount;
    scene.draw(state, i % test::draws::kQuadCount);

    const bool bFlag = Context.flags().test(SwvkContextFlag::kGpRenderPassUnsynchronized);
    unsynced         = unsynced || bFlag;
    synced           = synced || !bFlag;
  }

  checker.check(unsynced && synced, "a big pass becomes a regular one");
  scene.compare(checker, "many draws");

  // With writes to the buffers in between
  test::samples::Sequence random;

  for (uint32t i = 0U; i < kDraws; i++) {
    if (i % 4U == 0U) {
      scene.changeConstants(0U, random, i % 3U == 0U);
      scene.changeColors(0U, random, i % 3U == 1U);
    }

    scene.draw(state, i % test::draws::kQuadCount);
  }

  scene.compare(checker, "buffers that change between draws");

  // Only uniform buffers, which are not bound again. Nothing else may cause the barrier.
  for (uint32t i = 0U; i < test::draws::kQuadCount; i++) {
    scene.changeConstants(0U, random, false);
    scene.draw(state, i);
  }

  scene.compare(checker, "a uniform buffer that changes between draws");
}

/// @brief Clears of the bound targets in between draws
void checkClears(test::Checker& checker, const RealDevice& real) {
  constexpr VkImageAspectFlags kDepthStencil =
    VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
  constexpr uint32t       kRounds = 6U;

  SampleIo                io(real.device());
  Scene                   scene(real.device(), io);
  test::samples::Sequence random;

  State                   state;
  state.texture.reset();
  state.depthStencil = State::makeDepthTest(VK_COMPARE_OP_LESS, true);

  const auto Clear   = [&](Subject& subject, VkImageAspectFlags aspects) -> void {
    const test::samples::Value Value = test::samples::randomValue(random);
    test::samples::clearTarget(
      scene.context(), test::samples::createView(*subject.image), aspects, Value);
    subject.clear({}, aspects, subject.whole({}), Value);
  };

  for (uint32t i = 0U; i < kRounds; i++) {
    scene.draw(state, i);
    Clear(scene.target(0U), kColorAspect);
    scene.draw(state, i + 1U);

    if (i % 2U == 0U) {
      Clear(scene.depth(), kDepthStencil);
    } else {
      Clear(scene.depth(), VK_IMAGE_ASPECT_STENCIL_BIT);
    }

    scene.draw(state, i + 2U);
    scene.draw(state, i + 3U);
    scene.compare(checker, "clears between draws");
  }
}

/// @brief More descriptors than a heap has space for
///
/// The specialization constants of linked pipelines are in the heap too and stay the same.
void checkManyDescriptors(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t kDraws = 70'000U;
  // Only some draws have vertices, but all of them have new descriptors
  constexpr uint32t kStep  = 997U;

  SampleIo          io(real.device());
  Scene             scene(real.device(), io);
  State             state = makeState(Feature::kPsConstants);
  // These stay the same, so they are only in the new heap if the context puts them there
  state.features.set(Feature::kSpecConstant, Feature::kVsConstants, Feature::kTexture);
  state.specConstant         = kDraws % kStep;

  // Take the first parts of the heap, which has eight, so that the draws go beyond the last one
  constexpr uint32t kTaken   = 6U;
  bool              hasSpace = true;

  if (real.device()->canUseDescriptorHeap() || real.device()->canUseDescriptorBuffer()) {
    for (uint32t i = 0U; i < kTaken; i++) {
      hasSpace = Access(*scene.context()).list().createDescriptorRange() && hasSpace;
    }
  }

  checker.check(hasSpace, "parts of the descriptor heap");

  for (uint32t i = 0U; i < kDraws; i++) {
    state.psRange = i % test::draws::kEntryCount;
    // Uniform buffers are not in the heap in every model
    state.texture = i % 2U;

    if (i % kStep == 0U) {
      scene.draw(state, (i / kStep) % test::draws::kQuadCount);
    } else {
      scene.drawNothing(state);
    }
  }

  scene.compare(checker, "many descriptors");
}

/// @brief Counts the samples of draws
void checkQueries(test::Checker& checker, const RealDevice& real) {
  SampleIo            io(real.device());
  Scene               scene(real.device(), io);
  State               state = makeState(Feature::kVsPushData);

  const Rc<SwvkQuery> Query =
    real.device()->createGpuQuery(VK_QUERY_TYPE_OCCLUSION, VK_QUERY_CONTROL_PRECISE_BIT);
  uint64t    expected = 0U;
  const auto Draw     = [&](uint32t index) -> void {
    const Quad& quad  = scene.quad(0U, index);
    expected         += static_cast<uint64t>(quad.right - quad.left + test::draws::kHalf)
                        * static_cast<uint64t>(quad.bottom - quad.top + test::draws::kHalf);
    scene.draw(state, index);
  };

  scene.draw(state, 0U);
  Query->begin();
  scene.context()->beginQuery(Query);
  Draw(1U);
  state.target = 1U;
  Draw(2U);
  scene.context()->flushCommandList(nullptr, 0U);
  Draw(3U);
  scene.context()->endQuery(Query);
  Query->end();
  scene.draw(state, 4U);
  scene.compare(checker, "draws in a query");

  SwvkQueryData data;
  checker.check(Query->getData(data) == SwvkGpuQueryStatus::kAvailable && data.value == expected,
                "the samples of all draws");
}

void checkAll(test::Checker& checker, const RealDevice& real) {
  checkTextures(checker, real);
  checkShadowMap(checker, real);
  checkFeedbackLoop(checker, real);
  checkImplicitResolve(checker, real);
  checkDualSource(checker, real);
  checkSlope(checker, real);
  checkManyDraws(checker, real);
  checkClears(checker, real);
  checkQueries(checker, real);
}

void run(test::Checker& checker) {
  constexpr auto kConfigs = dakt::to_array<const char*>({
   "",
   "swvk.enableDescriptorUpdateTemplates = True",
   "swvk.enableUnifiedImageLayouts = False",
   "swvk.tilerMode = True",
   "swvk.tilerMode = True;swvk.enableUnifiedImageLayouts = False",
  });

  const auto     CheckAll = [&checker](const RealDevice& real) -> void { checkAll(checker, real); };
  const auto     CheckDescriptors = [&checker](const RealDevice& real) -> void {
    checkManyDescriptors(checker, real);
  };

  // Every access is checked against the barriers of the context
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  for (const char* szConfig : kConfigs) {
    dakt::cout << "\"" << szConfig << "\"\n" << dakt::flush;
    test::real::forEachModel(checker, CheckAll, {.config = szConfig});
  }

  // With all debug labels
  dakt::cout << "debug labels\n" << dakt::flush;
  test::real::forEachModel(checker, CheckAll, {.debug = "capture"});

  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", nullptr);

  // Pipeline libraries of vertex shaders without a position are not valid if the shader has fewer
  // descriptor sets than there are, so this is not done with linked pipelines
  test::real::forEachModel(
    checker,
    [&checker](const RealDevice& real) -> void { checkRasterizerDiscard(checker, real); },
    {.config = "swvk.enableGraphicsPipelineLibrary = False"});

  // Too many draws for synchronization validation
  for (const char* szConfig : {"swvk.enableGraphicsPipelineLibrary = True",
                               "swvk.enableGraphicsPipelineLibrary = True;swvk.tilerMode = True"}) {
    dakt::cout << "\"" << szConfig << "\", many descriptors\n" << dakt::flush;
    test::real::forEachModel(checker, CheckDescriptors, {.config = szConfig});
  }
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
