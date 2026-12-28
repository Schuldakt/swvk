/// @file context_draw_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the draws of the context on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <config/config.hxx>
#include <log/log.hxx>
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
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::context::Access;
using test::draws::Feature;
using test::draws::Features;
using test::draws::Layout;
using test::draws::Scene;
using test::draws::State;
using test::real::RealDevice;
using test::samples::SampleIo;
using Flag                     = SwvkContextFlag;

constexpr float kColorSteps    = test::draws::kColorSteps;

/// Values that change between draws
constexpr uint32t kFirstValue  = 9U;
constexpr uint32t kSecondValue = 17U;
constexpr float   kFirstTint   = 20.0F / kColorSteps;
constexpr float   kSecondTint  = 30.0F / kColorSteps;

/// @brief One piece of state that changes between two draws
struct Change {
    dakt::string_view name;
    /// The flag that the change has to set
    Flag flag                     = Flag::kDirtyPushData;
    /// Changes the state that both draws have in common
    void (*prepare)(State& state) = nullptr;
    void (*change)(State& state)  = nullptr;
    /// Whether the flag is only set in the middle of a draw
    bool isLate                   = false;
    /// Whether it takes multisampled targets
    bool isMultisampled           = false;
    /// Whether the state is never set with commands, so that its flag is never clear
    bool isStatic                 = false;
};

/// @returns A stencil operation for both faces that changes the attachment
[[nodiscard]] auto makeStencilTest(VkCompareOp op, VkStencilOp pass) noexcept
  -> SwvkDepthStencilState {
  constexpr uint8t kMask = 0x3FU;

  SwvkStencilOp    face;
  face.setCompareOp(op);
  face.setPassOp(pass);
  face.setFailOp(VK_STENCIL_OP_INVERT);
  face.setDepthFailOp(VK_STENCIL_OP_INCREMENT_AND_WRAP);
  face.setCompareMask(kMask);
  face.setWriteMask(kMask);

  SwvkDepthStencilState result;
  result.setStencilTest(true);
  result.setStencilOpFront(face);
  face.setPassOp(VK_STENCIL_OP_DECREMENT_AND_WRAP);
  result.setStencilOpBack(face);
  return result;
}

/// @brief Everything that sets a dirty flag, with a change that shows in the image
[[nodiscard]] auto getChanges() -> dakt::vector<Change> {
  return {
   {.name    = "render target",
    .flag    = Flag::kGpDirtyRenderTargets,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void { state.target = 1U; }},
   {.name    = "no depth target",
    .flag    = Flag::kGpDirtyRenderTargets,
    .prepare = [](State& state) -> void {
      state.depthStencil = State::makeDepthTest(VK_COMPARE_OP_LESS, true);
    }, .change = [](State& state) -> void { state.hasDepth = false; }},
   {.name    = "pixel shader",
    .flag    = Flag::kGpDirtyPipeline,
    .prepare = [](State& state) -> void { state.features.clr(Feature::kPsConstants); },
    .change  = [](State& state) -> void { state.features.set(Feature::kPsConstants); }},
   {.name    = "vertex shader",
    .flag    = Flag::kGpDirtyPipeline,
    .prepare = [](State& state) -> void { state.features.clr(Feature::kVsConstants); },
    .change  = [](State& state) -> void { state.features.set(Feature::kVsConstants); }},
   {.name    = "blending",
    .flag    = Flag::kGpDirtyPipelineState,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void {
      state.blend =
        State::makeBlend(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_REVERSE_SUBTRACT);
    }},
   {.name    = "write mask",
    .flag    = Flag::kGpDirtyPipelineState,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void { state.blend.setWriteMask(VK_COLOR_COMPONENT_G_BIT); }},
   {.name    = "logic operation",
    .flag    = Flag::kGpDirtyPipelineState,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void {
      state.hasLogicOp = true;
      state.logicOp    = VK_LOGIC_OP_XOR;
    }},
   {.name    = "input layout",
    .flag    = Flag::kGpDirtyPipelineState,
    .prepare = [](State& state) -> void { state.colorShift = 1U; },
    .change  = [](State& state) -> void { state.layout = Layout::kInterleaved; }},
   {.name    = "vertex buffer",
    .flag    = Flag::kGpDirtyVertexBuffers,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void { state.colors = 1U; }},
   {.name    = "range of a vertex buffer",
    .flag    = Flag::kGpDirtyVertexBuffers,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void { state.colorShift = 1U; }},
   {.name    = "stride of a vertex buffer",
    .flag    = Flag::kGpDirtyVertexBuffers,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void { state.layout = Layout::kConstant; }},
   {.name    = "index buffer",
    .flag    = Flag::kGpDirtyIndexBuffer,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void { state.indices = 1U; }},
   {.name    = "blend constants",
    .flag    = Flag::kGpDirtyBlendConstants,
    .prepare = [](State& state) -> void {
      state.blend = State::makeBlend(
        VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR, VK_BLEND_OP_ADD);
    }, .change = [](State& state) -> void {
      state.blendConstants = {.r = 1.0F, .g = 0.0F, .b = 1.0F, .a = 1.0F};
    }},
   {.name    = "depth bias",
    .flag    = Flag::kGpDirtyDepthBias,
    .prepare = [](State& state) -> void {
      state.depthStencil = State::makeDepthTest(VK_COMPARE_OP_ALWAYS, true);
    }, .change = [](State& state) -> void {
      constexpr float kSixteenth        = 1'048'576.0F;
      state.depthBias.depthBiasConstant = kSixteenth;
    }},
   {.name    = "unit of the depth bias",
    .flag    = Flag::kGpDirtyDepthBias,
    .prepare = [](State& state) -> void {
      constexpr float kSixteenth = 1'048'576.0F;
      state.depthStencil         = State::makeDepthTest(VK_COMPARE_OP_ALWAYS, true);
      state.rawBias              = kSixteenth;
    }, .change = [](State& state) -> void { state.hasExactBias = true; }},
   {.name    = "depth bounds",
    .flag    = Flag::kGpDirtyDepthBounds,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void {
      constexpr float kLow  = 0.25F;
      constexpr float kHigh = 0.75F;
      state.depthBounds     = {.minDepthBounds = kLow, .maxDepthBounds = kHigh};
    }},
   {.name    = "depth clip",
    .flag    = Flag::kGpDirtyDepthClip,
    .prepare = [](State& state) -> void { state.positions = 1U; },
    .change  = [](State& state) -> void { state.depthClip = false; }},
   {.name    = "depth test",
    .flag    = Flag::kGpDirtyDepthTest,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void {
      state.depthStencil = State::makeDepthTest(VK_COMPARE_OP_GREATER_OR_EQUAL, true);
    }},
   {.name    = "depth write",
    .flag    = Flag::kGpDirtyDepthTest,
    .prepare = [](State& state) -> void {
      state.depthStencil = State::makeDepthTest(VK_COMPARE_OP_ALWAYS, false);
    }, .change = [](State& state) -> void { state.depthStencil.setDepthWrite(true); }},
   {.name    = "stencil test",
    .flag    = Flag::kGpDirtyStencilTest,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void {
      state.depthStencil = makeStencilTest(VK_COMPARE_OP_LESS, VK_STENCIL_OP_REPLACE);
    }},
   {.name    = "stencil reference",
    .flag    = Flag::kGpDirtyStencilRef,
    .prepare = [](State& state) -> void {
      state.depthStencil = makeStencilTest(VK_COMPARE_OP_LESS, VK_STENCIL_OP_REPLACE);
    }, .change = [](State& state) -> void {
      constexpr uint32t kReference = 40U;
      state.stencilReference       = kReference;
    }},
   {.name           = "sample mask",
    .flag           = Flag::kGpDirtyMultisampleState,
    .prepare        = [](State&) -> void {},
    .change         = [](State& state) -> void { state.sampleMask = 2U; },
    .isMultisampled = true,
    .isStatic       = true},
   {.name           = "sample mask with sample shading",
    .flag           = Flag::kGpDirtyMultisampleState,
    .prepare        = [](State& state) -> void { state.features.set(Feature::kSampleRate); },
    .change         = [](State& state) -> void { state.sampleMask = 2U; },
    .isMultisampled = true},
   {.name           = "alpha to coverage",
    .flag           = Flag::kGpDirtyMultisampleState,
    .prepare        = [](State&) -> void {},
    .change         = [](State& state) -> void { state.alphaToCoverage = true; },
    .isMultisampled = true,
    .isStatic       = true},
   {.name    = "cull mode",
    .flag    = Flag::kGpDirtyRasterizerState,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void { state.cullMode = VK_CULL_MODE_FRONT_BIT; }},
   {.name    = "front face",
    .flag    = Flag::kGpDirtyRasterizerState,
    .prepare = [](State& state) -> void { state.cullMode = VK_CULL_MODE_BACK_BIT; },
    .change  = [](State& state) -> void { state.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; }},
   {.name           = "sample locations",
    .flag           = Flag::kGpDirtySampleLocations,
    .prepare        = [](State&) -> void {},
    .change         = [](State& state) -> void { state.centerSamples = true; },
    .isMultisampled = true},
   {.name    = "viewport",
    .flag    = Flag::kGpDirtyViewport,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void {
      constexpr float kLeft     = 7.0F;
      constexpr float kTop      = 2.0F;
      state.viewport.viewport.x = kLeft;
      state.viewport.viewport.y = kTop;
    }},
   {.name    = "scissor",
    .flag    = Flag::kGpDirtyViewport,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void {
      constexpr VkRect2D kScissor = {
       .offset = {.x = 9, .y = 2}, .extent = {.width = 9U, .height = 8U}};
      state.viewport.scissor = kScissor;
    }},
   {.name    = "scissor that begins before the viewport",
    .flag    = Flag::kGpDirtyViewport,
    .prepare = [](State& state) -> void {
      constexpr float kLeft     = 7.0F;
      constexpr float kTop      = 2.0F;
      state.viewport.viewport.x = kLeft;
      state.viewport.viewport.y = kTop;
    }, .change = [](State& state) -> void {
      constexpr VkExtent2D kExtent  = {.width = 20U, .height = 9U};
      state.viewport.scissor.extent = kExtent;
    }},
   {.name    = "specialization constant",
    .flag    = Flag::kGpDirtySpecConstants,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void { state.specConstant = kFirstValue; }},
   {.name    = "specialization data",
    .flag    = Flag::kGpDirtySpecDataBlock,
    .prepare = [](State& state) -> void { state.specConstant = 3U; },
    .change  = [](State& state) -> void { state.specConstant = kSecondValue; },
    .isLate  = true},
   {.name    = "push data of a stage",
    .flag    = Flag::kDirtyPushData,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void { state.vsPushData = {0.0F, kFirstTint, 0.0F, 0.0F}; }},
   {.name    = "push data of all stages",
    .flag    = Flag::kDirtyPushData,
    .prepare = [](State&) -> void {},
    .change  = [](State& state) -> void { state.psPushData = {0.0F, 0.0F, kSecondTint, 0.0F}; }},
  };
}

/// Dirty flags in the order of their values. The first and the last one of a run, and push data.
constexpr auto kFirstDirtyFlag = static_cast<uint64t>(Flag::kGpDirtyRenderTargets);
constexpr auto kLastDirtyFlag  = static_cast<uint64t>(Flag::kGpDirtySpecDataBlock);
constexpr auto kDirtyFlags =
  ((2U * kLastDirtyFlag) - kFirstDirtyFlag) | static_cast<uint64t>(Flag::kDirtyPushData);

/// @brief What happens between the two draws
enum class Separation : uint8t {
  kNothing  = 0U,
  kBarrier  = 1U, ///< The render pass ends
  kSubmit   = 2U, ///< The command list ends
  kExternal = 3U, ///< Something else is bound
};

void separate(Scene& scene, Separation separation) {
  SwvkContext& context = *scene.context();

  switch (separation) {
    case Separation::kNothing: break;

    case Separation::kBarrier:
      context.emitGraphicsBarrier(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                  VK_ACCESS_SHADER_READ_BIT,
                                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                  VK_ACCESS_SHADER_READ_BIT);
      break;

    case Separation::kSubmit  : context.flushCommandList(nullptr, 0U); break;
    case Separation::kExternal: static_cast<void>(context.beginExternalRendering()); break;
  }
}

/// @brief Changes one piece of state between two draws, for every dirty flag
class ChangeMatrix {

  public:
    ChangeMatrix(test::Checker& checker, const RealDevice& real, VkSampleCountFlagBits samples)
        : m_checker(&checker)
        , m_io(real.device())
        , m_scene(real.device(), m_io, {.samples = samples})
        , m_access(*m_scene.context())
        , m_multisampled(samples != VK_SAMPLE_COUNT_1_BIT)
        , m_only_linked(real.device()->config().enableGraphicsPipelineLibrary
                        == Tristate::kTrue
                        && real.device()->canUseGraphicsPipelineLibrary()) {
      // Beyond the depth range, for depth clipping
      constexpr float                 kOutside = 1.5F;
      dakt::vector<test::draws::Quad> quads;

      for (uint32t i = 0U; i < test::draws::kQuadCount; i++) {
        quads.push_back(m_scene.quad(1U, i));
        quads.back().depth = kOutside;
      }

      m_scene.setQuads(1U, quads);
    }

    void run() {
      // Once with linked pipelines and once with those that replace them, if the device has both
      for (uint32t round = 0U; round < 2U; round++) {
        for (const Change& change : getChanges()) {
          if (isPossible(change)) {
            check(change);
          }
        }

        m_checker->check(m_scene.waitForPipelines(), "pipelines are compiled");
      }

      if (!m_multisampled) {
        m_covered |= static_cast<uint64t>(Flag::kGpDirtyMultisampleState)
                     | static_cast<uint64t>(Flag::kGpDirtySampleLocations);
      }

      m_checker->check(m_covered == kDirtyFlags, "every dirty flag is covered");
    }

  private:
    test::Checker*     m_checker;
    SampleIo           m_io;
    Scene              m_scene;
    Access             m_access;
    bool               m_multisampled = false;
    bool               m_only_linked  = false;
    uint64t            m_covered      = 0U;

    [[nodiscard]] auto isPossible(const Change& change) const -> bool {
      return (m_multisampled || !change.isMultisampled)
             && (change.name != "unit of the depth bias" || m_scene.canChangeBiasUnit());
    }

    void check(const Change& change) {
      State state;
      state.features = Features(Feature::kVsConstants,
                                Feature::kPsConstants,
                                Feature::kVsPushData,
                                Feature::kPsPushData,
                                Feature::kSpecConstant,
                                Feature::kTexture);
      state.texture.reset();
      change.prepare(state);

      State changed = state;
      change.change(changed);

      bool wasClear = false;

      for (const Separation Between : {Separation::kNothing,
                                       Separation::kBarrier,
                                       Separation::kSubmit,
                                       Separation::kExternal}) {
        wasClear = checkBetween(change, state, changed, Between) || wasClear;
      }

      // Only linked pipelines set all state with commands. For others, some flags are always set.
      m_checker->check(wasClear || !m_only_linked || change.isStatic, change.name);
      m_covered |= static_cast<uint64t>(change.flag);
    }

    /// @returns Whether the flag was clear before the change
    auto checkBetween(const Change& change,
                      const State&  state,
                      const State&  changed,
                      Separation    separation) -> bool {
      const bool bIndexed = change.flag == Flag::kGpDirtyIndexBuffer;
      uint32t    quad     = 1U;

      const auto Draw     = [&](const State& next, uint32t index) -> void {
        if (bIndexed) {
          m_scene.drawIndexed(next, index);
        } else {
          m_scene.draw(next, index);
        }
      };

      Draw(state, 0U);

      while (quad
             + 2U
             < test::draws::kQuadCount
             && !m_scene.isDifferent(state, changed, quad, bIndexed)) {
        quad += 1U;
      }

      m_checker->check(m_scene.isDifferent(state, changed, quad, bIndexed),
                       "the change makes a difference");

      separate(m_scene, separation);

      // A flag that is set already would hide that the change does not set it
      const bool bWasClear = !m_access.flags().test(change.flag);
      m_scene.setState(changed);
      m_checker->check(change.isLate || m_access.flags().test(change.flag),
                       "the change sets the flag");
      Draw(changed, quad);

      // What the draw has changed has to stay visible, so the next one is elsewhere
      m_scene.compare(*m_checker, change.name);

      // And back
      Draw(changed, quad);
      Draw(state, quad + 1U);
      m_scene.compare(*m_checker, change.name);
      return bWasClear;
    }
};

void checkAll(test::Checker& checker, const RealDevice& real) {
  ChangeMatrix(checker, real, VK_SAMPLE_COUNT_1_BIT).run();
  ChangeMatrix(checker, real, VK_SAMPLE_COUNT_4_BIT).run();
}

void run(test::Checker& checker) {
  constexpr auto kConfigs = dakt::to_array<const char*>({
   "",
   // Only linked pipelines, and only optimized ones
   "swvk.enableGraphicsPipelineLibrary = True",
   "swvk.enableGraphicsPipelineLibrary = False",
   "swvk.enableDescriptorUpdateTemplates = True",
   "swvk.enableUnifiedImageLayouts = False",
   "swvk.tilerMode = True",
   "swvk.tilerMode = True;swvk.enableUnifiedImageLayouts = False",
  });

  const auto     CheckAll = [&checker](const RealDevice& real) -> void { checkAll(checker, real); };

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
