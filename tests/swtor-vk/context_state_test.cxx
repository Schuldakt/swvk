/// @file context_state_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the defaults of the context state, and the parts of it that have logic
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <bit>
#include <cstdlib>
#include <optional>
#include <span>
#include <string_view>

#include <log/log.hxx>
#include <support/check.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/limits.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

// Passed to SwvkPipelineLayout::gatherPushData, which takes spans of exactly this size
static_assert(sizeof(SwvkPushDataState) == 2U * kMaxTotalPushDataSize);

void checkDefaults(test::Checker& checker) {
  const SwvkDynamicState Dynamic;

  checker.check(Dynamic.depthBounds
                  == SwvkDepthBounds{.minDepthBounds = 0.0F, .maxDepthBounds = 1.0F},
                "the depth bounds include everything");
  checker.check(Dynamic.blendConstants == SwvkBlendConstants(), "blend constants are 0");
  checker.check(Dynamic.depthBias == SwvkDepthBias(), "there is no depth bias");
  checker.check(Dynamic.depthBiasRepresentation.depthBiasRepresentation
                  == VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORMAT_EXT
                  && Dynamic.depthBiasRepresentation.depthBiasExact
                  == VK_FALSE,
                "depth bias representation");
  checker.check(Dynamic.cullMode == VK_CULL_MODE_BACK_BIT, "back faces are culled");
  checker.check(Dynamic.frontFace == VK_FRONT_FACE_CLOCKWISE, "front faces are clockwise");
  checker.check(Dynamic.stencilReference == 0U, "the stencil reference is 0");

  const SwvkVertexInputState Input;
  checker.check(Input.indexType == VK_INDEX_TYPE_UINT32 && !Input.indexBuffer.defined(),
                "there is no index buffer");
}

void checkFlags(test::Checker& checker) {
  constexpr int kFlagCount = 38;

  // The last flag has the highest bit, and no two flags share one
  checker.check(dakt::bit_width(SwvkContextFlags(SwvkContextFlag::kDirtyPushData).raw())
                  == kFlagCount,
                "context flags");

  SwvkContextFlags flags(SwvkContextFlag::kGpDynamicViewport, SwvkContextFlag::kGpDirtyViewport);
  flags.clr(SwvkContextFlag::kGpDirtyViewport);
  checker.check(flags.test(SwvkContextFlag::kGpDynamicViewport)
                  && !flags.test(SwvkContextFlag::kGpDirtyViewport),
                "flags above and below bit 32");
}

/// @brief An area that is rendered to, and what the render area is afterwards
struct RenderAreaStep {
    VkRect2D   rect      = {};
    bool       layered   = false;
    VkOffset2D low       = {};
    VkOffset2D high      = {};
    bool       isLayered = false;
};

void checkRenderArea(test::Checker& checker) {
  // The first area, one that extends it at the top, and one that extends it to the left and right
  constexpr dakt::array<RenderAreaStep, 3> kSteps = {
   {
    {.rect      = {.offset = {.x = 10, .y = 20}, .extent = {.width = 30U, .height = 40U}},
     .layered   = false,
     .low       = {.x = 10, .y = 20},
     .high      = {.x = 40, .y = 60},
     .isLayered = false},
    {.rect      = {.offset = {.x = 15, .y = 5}, .extent = {.width = 5U, .height = 5U}},
     .layered   = true,
     .low       = {.x = 10, .y = 5},
     .high      = {.x = 40, .y = 60},
     .isLayered = true},
    {.rect      = {.offset = {.x = 0, .y = 0}, .extent = {.width = 100U, .height = 1U}},
     .layered   = false,
     .low       = {.x = 0, .y = 0},
     .high      = {.x = 100, .y = 60},
     .isLayered = true},
    }
  };
  constexpr VkOffset2D kSize = {.x = 640, .y = 480};

  // As at the start of a render pass: nothing rendered yet
  SwvkOutputMergerState state;
  state.renderAreaLo = kSize;

  for (const RenderAreaStep& step : kSteps) {
    state.adjustRenderArea(step.rect, step.layered);

    checker.check(state.renderAreaLo.x == step.low.x && state.renderAreaLo.y == step.low.y,
                  "low end of the render area");
    checker.check(state.renderAreaHi.x == step.high.x && state.renderAreaHi.y == step.high.y,
                  "high end of the render area");
    checker.check(state.renderLayered == step.isLayered, "a layered render pass stays layered");
  }
}

/// @brief Compares updates of every range with a model
void checkSpecConstants(test::Checker& checker) {
  constexpr uint32t                          kMaskStep  = 0x9E3779B9U;
  constexpr uint32t                          kValueStep = 0x01000193U;
  constexpr uint32t                          kConstants = kMaxNumSpecConstants;
  constexpr uint32t                          kAll       = (1U << kConstants) - 1U;

  SwvkSpecConstantState                      state;
  dakt::array<uint32t, kMaxNumSpecConstants> model  = {};
  uint32t                                    mask   = 0U;
  uint32t                                    random = 0U;

  for (uint32t first = 0U; first < kConstants; first++) {
    for (uint32t count = 0U; first + count <= kConstants; count++) {
      dakt::array<uint32t, kMaxNumSpecConstants> values  = {};
      bool                                       dirty   = false;

      mask                                              += kMaskStep;
      state.mask                                         = mask & kAll;

      for (uint32t i = 0U; i < count; i++) {
        // Half of the values stay the same
        random    += kValueStep;
        values[i]  = (random & (1U << 4U)) != 0U ? random : model[first + i];

        if (values[i] != model[first + i]) {
          model[first + i] = values[i];
          dirty            = dirty || ((state.mask >> (first + i)) & 1U) != 0U;
        }
      }

      checker.check(state.update(first, dakt::span(values).first(count)) == dirty,
                    "an update reports constants that are in use");
      checker.check(state.data == model, "an update stores the values");
    }
  }
}

void checkClearBatch(test::Checker& checker) {
  constexpr uint32t kClears = 20U;

  SwvkClearBatch    batch;
  checker.check(batch.empty() && batch.entries().empty(), "a new batch is empty");

  batch.add(dakt::nullopt);
  checker.check(batch.empty(), "no clear is not added");

  // More than are stored without an allocation
  for (uint32t i = 0U; i < kClears; i++) {
    SwvkClearInfo info;
    info.clearAspects = i;
    batch.add(info);
    batch.add(dakt::nullopt);
  }

  const auto Entries = batch.entries();
  checker.check(!batch.empty() && Entries.size() == kClears, "all clears are added");

  bool inOrder = true;

  for (uint32t i = 0U; i < Entries.size(); i++) {
    inOrder = inOrder && Entries[i].clearAspects == i;
  }

  checker.check(inOrder, "clears stay in order");
}

auto run() -> int {
  test::Checker checker;

  checkDefaults(checker);
  checkFlags(checker);
  checkRenderArea(checker);
  checkSpecConstants(checker);
  checkClearBatch(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
