/// @file spirv_mapping_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the basic mapping of descriptors and push constants
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/spirv/mapping.hxx>
#include <support/check.hxx>

#include "spirv_module_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

void run(test::Checker& checker) {
  constexpr uint32t           kPixelOffset  = 64U;
  constexpr uint32t           kVertexOffset = 64U + 32U;

  spirv::BasicResourceMapping mapping;

  for (uint32t i = 0U; i < 4U; i++) {
    const auto Binding = mapping.mapDescriptor(ScalarType::kSrv, 3U, 2U);
    checker.check(Binding.set == 0U && Binding.binding == i, "descriptors are numbered");
  }

  checker.check(mapping.mapPushData(ShaderStage::kVertex) == kVertexOffset, "vertex block");
  checker.check(mapping.mapPushData(ShaderStage::kPixel) == kPixelOffset, "pixel block");
  checker.check(mapping.mapPushData(ShaderStage::kCompute) == 0U, "compute block");
  checker.check(mapping.mapPushData(ShaderStageMask(ShaderStage::kVertex, ShaderStage::kPixel))
                  == 0U,
                "shared block");
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runSpirvTest(dakt::swvk::dxbc_spv::run);
}
