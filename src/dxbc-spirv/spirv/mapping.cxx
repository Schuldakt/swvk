/// @file mapping.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Mapping of D3D resource registers to Vulkan descriptors and push constants
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <bit>

#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/spirv/mapping.hxx>
#include <dxbc-spirv/util/flags.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::spirv {

auto BasicResourceMapping::mapDescriptor(ir::ScalarType /*type*/,
                                         uint32t /*regSpace*/,
                                         uint32t /*regIndex*/) -> DescriptorBinding {
  return {.set = 0U, .binding = m_descriptor_index++};
}

auto BasicResourceMapping::mapPushData(ir::ShaderStageMask stages) -> uint32t {
  /// Size of the block that all stages share, which comes first
  constexpr uint32t kSharedSize = 64U;
  /// Size of the block that each graphics stage has for itself
  constexpr uint32t kStageSize  = 32U;

  if (stages != util::firstFlag(stages) || stages == ir::ShaderStage::kCompute) {
    return 0U;
  }

  const uint32t Mask = stages.raw();
  return kSharedSize + (kStageSize * static_cast<uint32t>(dakt::countr_zero(Mask)));
}

} // namespace dxbc_spv::spirv

DAKTLIB_END_NAMESPACE_SWVK
