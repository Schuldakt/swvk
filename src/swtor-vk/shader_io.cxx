/// @file shader_io.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Input and output variables of a shader stage
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <utility>

#include <spirv/include.hxx>
#include <swtor-vk/shader_io.hxx>
#include <util/bit.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

void SwvkShaderIo::add(SwvkShaderIoVar var) {
  // After every variable that is ordered before it
  const auto Position =
    dakt::ranges::find_if_not(m_vars, [&var](const SwvkShaderIoVar& other) noexcept -> bool {
      return orderBefore(other, var);
    });

  m_vars.insert(Position, dakt::move(var));
}

auto SwvkShaderIo::computeMask() const noexcept -> uint32t {
  uint32t result = 0U;

  for (const SwvkShaderIoVar& var : m_vars) {
    if (var.builtIn == spv::BuiltInMax) {
      result |= 1U << var.location;
    }
  }

  return result;
}

auto SwvkShaderIo::checkStageCompatibility(VkShaderStageFlagBits stage,
                                           const SwvkShaderIo&   inputs,
                                           VkShaderStageFlagBits prevStage,
                                           const SwvkShaderIo&   outputs,
                                           bool                  matchSemantics) -> bool {
  uint32t j = 0U;

  for (uint32t i = 0U; i < inputs.getVarCount(); i++) {
    // Ignore built-ins that don't need to be written by previous stage
    const SwvkShaderIoVar& input = inputs.getVar(i);

    if (input.builtIn
        != spv::BuiltInMax
        && isBuiltInInputGenerated(stage, prevStage, input.builtIn)) {
      continue;
    }

    // Find corresponding output variable
    while (j < outputs.getVarCount() && orderBefore(outputs.getVar(j), input)) {
      j += 1U;
    }

    if (j >= outputs.getVarCount()) {
      return false;
    }

    const SwvkShaderIoVar& output = outputs.getVar(j);

    if (input.builtIn != spv::BuiltInMax) {
      // Require a full match for built-ins
      if (input.builtIn != output.builtIn || input.componentCount != output.componentCount) {
        return false;
      }

      continue;
    }

    // The only legal mismatch is output stage writing more components than the input stage
    // consumes, everything else has to match.
    if (input.isPatchConstant
        != output.isPatchConstant
        || input.location
        != output.location
        || input.componentIndex
        != output.componentIndex
        || input.componentCount
        > output.componentCount) {
      return false;
    }

    // Only match semantics if explicitly requested, and ignore built-ins since they are
    // inherently matched via the actual built-in anyway.
    if (matchSemantics
        && (!str::compareCaseInsensitive(input.semanticName, output.semanticName)
            || input.semanticIndex
            != output.semanticIndex)) {
      return false;
    }
  }

  return true;
}

auto SwvkShaderIo::forVertexBindings(uint32t bindingMask) -> SwvkShaderIo {
  SwvkShaderIo result;

  for (const uint32t Location : bit::BitMask(bindingMask)) {
    SwvkShaderIoVar var;
    var.location       = static_cast<uint8t>(Location);
    var.componentCount = 4U;
    result.add(dakt::move(var));
  }

  return result;
}

auto SwvkShaderIo::isBuiltInInputGenerated(VkShaderStageFlagBits stage,
                                           VkShaderStageFlagBits prevStage,
                                           spv::BuiltIn          builtIn) noexcept -> bool {
  switch (builtIn) {
    case spv::BuiltInPrimitiveId:
      // Must be exported by DS / GS when read in subsequent stage
      return prevStage
             == VK_SHADER_STAGE_VERTEX_BIT
             || prevStage
             == VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;

    case spv::BuiltInPosition      : return stage == VK_SHADER_STAGE_FRAGMENT_BIT;

    case spv::BuiltInClipDistance  :
    case spv::BuiltInCullDistance  :
    case spv::BuiltInTessLevelInner:
    case spv::BuiltInTessLevelOuter: return false;

    default                        : return true;
  }
}

auto SwvkShaderIo::orderBefore(const SwvkShaderIoVar& a, const SwvkShaderIoVar& b) noexcept
  -> bool {
  if (a.builtIn != b.builtIn) {
    return a.builtIn < b.builtIn;
  }

  if (a.location != b.location) {
    return a.location < b.location;
  }

  return a.componentIndex < b.componentIndex;
}

DAKTLIB_END_NAMESPACE_SWVK
