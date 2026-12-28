/// @file context_draw_random_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws with random state on the Vulkan driver of the machine, and repeats it on the host
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/context_draw.hxx>
#include <support/context_samples.hxx>
#include <support/context_shaders.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/context.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::draws::Call;
using test::draws::Feature;
using test::draws::Layout;
using test::draws::Scene;
using test::draws::State;
using test::real::RealDevice;
using test::samples::Color;
using test::samples::SampleIo;
using test::samples::Sequence;

constexpr float kColorSteps = test::draws::kColorSteps;

/// @brief Changes state and draws, over and over
class RandomDraws {

  public:
    RandomDraws(test::Checker& checker, const RealDevice& real, VkSampleCountFlagBits samples)
        : m_checker(&checker)
        , m_io(real.device())
        , m_scene(real.device(), m_io, {.samples = samples, .targets = kTargets}) {}

    void run(uint32t steps) {
      constexpr uint32t kStepsPerCheck = 25U;

      for (uint32t i = 1U; i <= steps; i++) {
        step();

        if (i % kStepsPerCheck == 0U) {
          m_scene.compare(*m_checker, "random draws");
        }
      }
    }

  private:
    static constexpr usize kTargets                              = 3U;
    /// Colors of constants and specialization constants are less than this
    static constexpr uint32t                          kConstants = 20U;

    test::Checker*                                    m_checker;
    SampleIo                                          m_io;
    Scene                                             m_scene;
    Sequence                                          m_random;
    State                                             m_state;

    template <typename T, usize N> [[nodiscard]] auto pick(const dakt::array<T, N>& values) -> T {
      return values[m_random.next(static_cast<uint32t>(N))];
    }

    [[nodiscard]] auto flip() -> bool { return m_random.next(2U) == 0U; }

    void               step() {
      constexpr uint32t kMaxChanges = 4U;

      for (uint32t i = m_random.next(kMaxChanges); i != 0U; i--) {
        change();
      }

      makeValid();
      interrupt();

      const uint32t Repeats = 1U + m_random.next(3U);

      for (uint32t i = 0U; i < Repeats; i++) {
        draw();
      }
    }

    void change() {
      constexpr uint32t kKinds = 5U;

      switch (m_random.next(kKinds)) {
        case 0U: changeShaders(); break;
        case 1U: changeTargets(); break;
        case 2U: changeVertexInput(); break;
        case 3U: changeRasterizer(); break;
        default: changeOutput(); break;
      }
    }

    /// @brief Calls one of several functions with this object
    template <usize N> void callOne(const dakt::array<void (*)(RandomDraws&), N>& functions) {
      pick(functions)(*this);
    }

    /// @returns A color without alpha
    [[nodiscard]] auto randomTint() -> Color {
      return {randomConstant(), randomConstant(), randomConstant(), 0.0F};
    }

    [[nodiscard]] auto randomConstant() -> float {
      return static_cast<float>(m_random.next(kConstants)) / kColorSteps;
    }

    void toggleFeature() {
      constexpr auto kFeatures = dakt::to_array<Feature>({
       Feature::kVsConstants,
       Feature::kVsPushData,
       Feature::kInstanced,
       Feature::kPsConstants,
       Feature::kPsPushData,
       Feature::kSpecConstant,
       Feature::kTexture,
       Feature::kSecondTarget,
       Feature::kSampleRate,
       Feature::kSampleMask,
      });

      const Feature  Changed   = pick(kFeatures);

      if (m_state.features.test(Changed)) {
        m_state.features.clr(Changed);
      } else {
        m_state.features.set(Changed);
      }
    }

    void changeShaders() {
      using Self = RandomDraws&;

      callOne(dakt::to_array<void (*)(Self)>({
       [](Self self) -> void { self.m_state.vsPushData = self.randomTint(); },
       [](Self self) -> void { self.m_state.psPushData = self.randomTint(); },
       [](Self self) -> void { self.m_state.specConstant = self.m_random.next(kConstants); },
       [](Self self) -> void {
         self.m_state.vsConstants = self.pickIndex(test::draws::kBufferCount);
       },
       [](Self self) -> void {
         self.m_state.psConstants = self.pickIndex(test::draws::kBufferCount);
       },
       [](Self self) -> void {
         self.m_state.psRange = self.m_random.next(test::draws::kEntryCount);
       },
       [](Self self) -> void {
         self.m_state.texture = self.pickIndex(self.m_scene.textureCount());
       },
       [](Self self) -> void { self.toggleFeature(); },
       [](Self self) -> void { self.toggleFeature(); },
      }));
    }

    /// @returns An index, or sometimes nothing
    [[nodiscard]] auto pickIndex(usize count) -> dakt::optional<usize> {
      constexpr uint32t kNothing = 6U;

      if (m_random.next(kNothing) == 0U) {
        return dakt::nullopt;
      }

      return m_random.next(static_cast<uint32t>(count));
    }

    void changeTargets() {
      m_state.target       = pickIndex(kTargets);
      m_state.secondTarget = flip() ? pickIndex(kTargets) : dakt::nullopt;
      m_state.hasDepth     = m_random.next(3U) != 0U;
    }

    void changeVertexInput() {
      using Self = RandomDraws&;

      callOne(dakt::to_array<void (*)(Self)>({
       [](Self self) -> void { self.m_state.positions = self.pickBuffer(); },
       [](Self self) -> void { self.m_state.colors = self.pickBuffer(); },
       [](Self self) -> void { self.m_state.colorShift = self.m_random.next(3U); },
       [](Self self) -> void { self.m_state.indices = self.pickBuffer(); },
       [](Self self) -> void {
         self.m_state.indexType = self.flip() ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
       },
       [](Self self) -> void { self.m_state.instances = self.pickBuffer(); },
       [](Self self) -> void { self.m_state.divisor = self.m_random.next(4U); },
       [](Self self) -> void { self.m_state.strip = self.flip(); },
       [](Self self) -> void {
         self.m_state.layout = static_cast<Layout>(self.m_random.next(test::draws::kLayoutCount));
       },
      }));
    }

    [[nodiscard]] auto pickBuffer() -> uint32t { return m_random.next(test::draws::kBufferCount); }

    void               changeDepthBias() {
      // Rectangles are 1/16 apart, or half of that with a smaller depth range. No combination of
      // these gives a depth that another one has as well, and all of them are exact, since the
      // driver may round in different ways.
      constexpr float kSmall = 393'216.0F;
      constexpr float kLarge = 786'432.0F;
      constexpr float kClamp = 3.0F / 256.0F;

      if (flip()) {
        m_state.depthBias.depthBiasConstant = pick(dakt::array{0.0F, kSmall, -kSmall, kLarge});
      } else {
        m_state.depthBias.depthBiasClamp = pick(dakt::array{0.0F, kClamp, -kClamp});
      }
    }

    void changeRasterizer() {
      using Self = RandomDraws&;

      callOne(dakt::to_array<void (*)(Self)>({
       [](Self self) -> void { self.changeViewport(); },
       [](Self self) -> void { self.changeScissor(); },
       [](Self self) -> void {
         self.m_state.cullMode = self.pick(dakt::array<VkCullModeFlags, 4U>{
          VK_CULL_MODE_NONE, VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT});
       },
       [](Self self) -> void {
         self.m_state.frontFace =
           self.flip() ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
       },
       [](Self self) -> void { self.m_state.depthClip = self.flip(); },
       [](Self self) -> void { self.m_state.centerSamples = self.flip(); },
       [](Self self) -> void { self.changeDepthBias(); },
       [](Self self) -> void { self.changeDepthBias(); },
       [](Self self) -> void {
         constexpr uint32t kAll        = 0xFFFFU;
         constexpr uint32t kEveryOther = 0x5U;
         self.m_state.sampleMask = self.pick(dakt::array<uint32t, 4U>{kAll, kAll, kEveryOther, 3U});
       },
       [](Self self) -> void { self.m_state.alphaToCoverage = self.flip(); },
      }));
    }

    void changeViewport() {
      constexpr auto kViewports = dakt::to_array<VkViewport>({
       {         .x = 0.0F,.y = 0.0F,.width = 32.0F,.height = 16.0F,.minDepth = 0.0F,.maxDepth = 1.0F                                                                                         },
       {         .x = 7.0F, .y = 2.0F, .width = 32.0F, .height = 16.0F, .minDepth = 0.0F, .maxDepth = 1.0F},
       // Twice the size, and partly outside
       {.x        = -20.0F,
        .y        = -9.0F,
        .width    = 64.0F,
        .height   = 32.0F,
        .minDepth = 0.0F,
        .maxDepth = 1.0F                                                                                  },
       // Upside down, as Direct3D has it
       {  .x        = 0.0F,
        .y        = 16.0F,
        .width    = 32.0F,
        .height   = -16.0F,
        .minDepth = 0.0F,
        .maxDepth = 1.0F                                                                                  },
       {  .x        = 0.0F,
        .y        = 0.0F,
        .width    = 32.0F,
        .height   = 16.0F,
        .minDepth = 0.25F,
        .maxDepth = 0.75F                                                                                 },
       {         .x = 3.0F, .y = 3.0F,  .width = 0.0F, .height = 16.0F, .minDepth = 0.0F, .maxDepth = 1.0F},
      });

      m_state.viewport.viewport = pick(kViewports);
    }

    void changeScissor() {
      constexpr auto kScissors = dakt::to_array<VkRect2D>({
       { .offset = {.x = 0, .y = 0}, .extent = {.width = 32U, .height = 16U}},
       { .offset = {.x = 0, .y = 0}, .extent = {.width = 64U, .height = 64U}},
       { .offset = {.x = 5, .y = 4},  .extent = {.width = 18U, .height = 9U}},
       {.offset = {.x = 15, .y = 0}, .extent = {.width = 40U, .height = 12U}},
       {.offset = {.x = 40, .y = 0},   .extent = {.width = 8U, .height = 8U}},
      });

      m_state.viewport.scissor = pick(kScissors);
    }

    void changeDepthBounds() {
      // In between the depths that there are
      constexpr float kBottom = 0.2501F;
      constexpr float kTop    = 0.7503F;

      m_state.depthBounds     = {.minDepthBounds = 0.0F, .maxDepthBounds = 1.0F};

      if (flip()) {
        m_state.depthBounds = {.minDepthBounds = kBottom,
                               .maxDepthBounds = pick(dakt::array{kTop, 1.0F})};
      }
    }

    void changeOutput() {
      using Self = RandomDraws&;

      callOne(dakt::to_array<void (*)(Self)>({
       [](Self self) -> void { self.m_state.blend = self.randomBlend(); },
       [](Self self) -> void { self.m_state.secondBlend = self.randomBlend(); },
       [](Self self) -> void {
         // Factors that give exact colors
         constexpr dakt::array kFactors = {0.0F, 1.0F};
         self.m_state.blendConstants    = {.r = self.pick(kFactors),
                                           .g = self.pick(kFactors),
                                           .b = self.pick(kFactors),
                                           .a = self.pick(kFactors)};
       },
       [](Self self) -> void { self.changeDepthBounds(); },
       [](Self self) -> void {
         self.m_state.hasLogicOp = self.m_random.next(4U) == 0U;
         self.m_state.logicOp    = self.pick(dakt::array{
          VK_LOGIC_OP_XOR, VK_LOGIC_OP_AND, VK_LOGIC_OP_OR, VK_LOGIC_OP_INVERT, VK_LOGIC_OP_COPY});
       },
       [](Self self) -> void {
         self.m_state.stencilReference = self.m_random.next(test::samples::kCodeMask + 1U);
       },
       [](Self self) -> void { self.changeDepthStencil(); },
       [](Self self) -> void { self.changeDepthStencil(); },
       [](Self self) -> void { self.changeDepthStencil(); },
      }));
    }

    [[nodiscard]] auto randomBlend() -> SwvkBlendMode {
      constexpr auto    kFactors = dakt::to_array<VkBlendFactor>({
       VK_BLEND_FACTOR_ZERO,
       VK_BLEND_FACTOR_ONE,
       VK_BLEND_FACTOR_SRC_ALPHA,
       VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
       VK_BLEND_FACTOR_CONSTANT_COLOR,
       VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
       VK_BLEND_FACTOR_CONSTANT_ALPHA,
      });
      constexpr auto    kOps     = dakt::to_array<VkBlendOp>({
       VK_BLEND_OP_ADD,
       VK_BLEND_OP_ADD,
       VK_BLEND_OP_SUBTRACT,
       VK_BLEND_OP_REVERSE_SUBTRACT,
       VK_BLEND_OP_MIN,
       VK_BLEND_OP_MAX,
      });
      constexpr uint32t kMasks   = 16U;

      SwvkBlendMode     mode     = State::makeOpaque();

      if (m_random.next(3U) != 0U) {
        mode.setBlendEnable(true);
        mode.setColorOp(pick(kFactors), pick(kFactors), pick(kOps));
        mode.setAlphaOp(pick(kFactors), pick(kFactors), pick(kOps));
      }

      if (m_random.next(3U) == 0U) {
        mode.setWriteMask(m_random.next(kMasks));
      }

      mode.normalize();
      return mode;
    }

    [[nodiscard]] auto randomCompareOp() -> VkCompareOp {
      constexpr uint32t kCount = 8U;
      return static_cast<VkCompareOp>(m_random.next(kCount));
    }

    [[nodiscard]] auto randomStencilOp() -> SwvkStencilOp {
      constexpr uint32t kCount = 8U;
      const auto        Next   = [this]() -> VkStencilOp {
        return static_cast<VkStencilOp>(m_random.next(kCount));
      };

      SwvkStencilOp op;
      op.setCompareOp(randomCompareOp());
      op.setFailOp(Next());
      op.setPassOp(Next());
      op.setDepthFailOp(Next());
      op.setCompareMask(static_cast<uint8t>(m_random.next(test::samples::kCodeMask + 1U)));
      op.setWriteMask(static_cast<uint8t>(m_random.next(test::samples::kCodeMask + 1U)));
      return op;
    }

    void changeDepthStencil() {
      SwvkDepthStencilState state;
      state.setDepthTest(m_random.next(3U) != 0U);
      state.setDepthWrite(flip());
      state.setDepthCompareOp(randomCompareOp());
      state.setStencilTest(flip());
      state.setStencilOpFront(randomStencilOp());
      state.setStencilOpBack(randomStencilOp());
      state.normalize();
      m_state.depthStencil = state;
    }

    /// @brief Resolves combinations that the frontend does not make, or whose result is not defined
    void makeValid() {
      if (!m_state.hasDepth && !m_state.target) {
        m_state.target = 0U;
      }

      if (m_state.target == m_state.secondTarget) {
        m_state.secondTarget.reset();
      }

      // A shader must not read its render target
      if (m_state.texture && *m_state.texture + kTargets >= m_scene.textureCount()) {
        const usize First = m_scene.textureCount() - kTargets;

        if (*m_state.texture
            >= First
            && (m_state.target
                == *m_state.texture
                - First
                || m_state.secondTarget
                == *m_state.texture
                - First)) {
          m_state.texture = 0U;
        }
      }

      m_state.features.clr(Feature::kDepthOnly);

      if (!m_state.target) {
        // Writing a color to nothing gives a warning
        m_state.features.set(Feature::kDepthOnly);
        m_state.features.clr(Feature::kSampleMask, Feature::kSampleRate);
        m_state.secondTarget.reset();
        m_state.alphaToCoverage = false;
      }

      if (!m_state.secondTarget) {
        m_state.features.clr(Feature::kSecondTarget);
      }

      if (m_state.centerSamples) {
        m_state.features.clr(Feature::kSampleRate);
      }

      if (m_state.alphaToCoverage) {
        m_state.features.clr(Feature::kSampleMask);
      }
    }

    /// @brief Sometimes does something else in between draws
    void interrupt() {
      using Self               = RandomDraws&;

      constexpr uint32t kOften = 4U;

      if (m_random.next(kOften) != 0U) {
        return;
      }

      callOne(dakt::to_array<void (*)(Self)>({
       [](Self self) -> void { self.m_scene.context()->flushCommandList(nullptr, 0U); },
       [](Self self) -> void {
         static_cast<void>(self.m_scene.context()->beginExternalRendering());
       },
       [](Self self) -> void {
         self.m_scene.changeColors(self.pickBuffer(), self.m_random, self.flip());
       },
       [](Self self) -> void {
         self.m_scene.changeConstants(self.pickBuffer(), self.m_random, self.flip());
       },
       [](Self self) -> void {
         self.m_checker->check(self.m_scene.waitForPipelines(), "pipelines are compiled");
       },
      }));
    }

    void draw() {
      constexpr uint32t kMaxCalls  = 5U;
      constexpr uint32t kQuads     = 13U;
      constexpr uint32t kHalf      = test::draws::kQuadCount / 2U;

      const bool        bIndexed   = flip();
      const bool        bInstanced = m_state.features.test(Feature::kInstanced);
      // Nothing behind the end of the buffers
      const uint32t      Limit     = bIndexed && m_state.colorShift != 0U ? kHalf : kQuads;

      dakt::vector<Call> calls(m_random.next(3U) == 0U ? 1U + m_random.next(kMaxCalls) : 1U);
      Call               call = {};

      for (Call& next : calls) {
        // Runs of draws that can be merged
        if (m_random.next(3U) == 0U) {
          call.instanceCount = 1U + m_random.next(bInstanced ? 3U : 2U);
          call.firstInstance = m_random.next(2U);
        }

        call.quad = m_random.next(Limit);
        next      = call;
      }

      if (bIndexed) {
        m_scene.drawIndexed(m_state, calls);
      } else {
        m_scene.draw(m_state, calls);
      }
    }
};

void run(test::Checker& checker) {
  constexpr uint32t kSteps   = 400U;
  constexpr auto    kConfigs = dakt::to_array<const char*>({
   "",
   "swvk.enableGraphicsPipelineLibrary = True",
   "swvk.enableDescriptorUpdateTemplates = True;swvk.trackPipelineLifetime = True",
   "swvk.enableUnifiedImageLayouts = False",
   "swvk.tilerMode = True",
   "swvk.tilerMode = True;swvk.enableUnifiedImageLayouts = False",
  });

  const auto        CheckAll = [&checker](const RealDevice& real) -> void {
    RandomDraws(checker, real, VK_SAMPLE_COUNT_1_BIT).run(kSteps);
    RandomDraws(checker, real, VK_SAMPLE_COUNT_4_BIT).run(kSteps);
  };

  // Every access is checked against the barriers of the context
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  for (const char* szConfig : kConfigs) {
    dakt::cout << "\"" << szConfig << "\"\n" << dakt::flush;
    test::real::forEachModel(checker, CheckAll, {.config = szConfig});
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
