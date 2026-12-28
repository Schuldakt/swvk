/// @file spec_data_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the packing of the specialization constants
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>

#include <d3d9/include.hxx>
#include <d3d9/spec_data.hxx>
#include <d3d9/util.hxx>
#include <support/check.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

void checkCommon(test::Checker& checker) {
  constexpr uint32t kPrecision = 0xAU;
  constexpr uint32t kPacked    = 0xA4U;

  D3D9SpecData      data;

  checker.check(data.setAlphaCompareOp(VK_COMPARE_OP_GREATER)
                  && !data.setAlphaCompareOp(VK_COMPARE_OP_GREATER)
                  && data.setAlphaPrecision(kPrecision)
                  && !data.setAlphaPrecision(kPrecision)
                  && data.alphaTest
                  == kPacked,
                "alpha test: compare operation below the precision");
  checker.check(data.setAlphaCompareOp(VK_COMPARE_OP_NEVER) && data.alphaTest == (kPrecision << 4U),
                "one half does not affect the other");

  checker.check(data.setClipPlaneCount(3U) && !data.setClipPlaneCount(3U), "clip planes");
  checker.check(data.setPointScale(true) && !data.setPointScale(true), "point scale");
  checker.check(data.setPointSprite(true) && !data.setPointSprite(true), "point sprite");
  checker.check(data.setGlobalSpecular(true) && !data.setGlobalSpecular(true), "specular");
  checker.check(data.setSamplerProjectionMask(1U) && !data.setSamplerProjectionMask(1U),
                "projection mask");
  checker.check(data.setVsBoolConstants(1U) && !data.setVsBoolConstants(1U), "VS booleans");
  checker.check(data.setPsBoolConstants(1U) && !data.setPsBoolConstants(1U), "PS booleans");
  checker.check(!data.setPsShaderModel(2U) && data.setPsShaderModel(3U) && data.psIsShaderModel3,
                "shader model");
}

void checkFog(test::Checker& checker) {
  D3D9SpecData data;

  checker.check(!data.setFogMode(false, true, D3DFOG_LINEAR, D3DFOG_EXP),
                "without fog, the modes are not used");
  checker.check(data.setFogMode(true, true, D3DFOG_LINEAR, D3DFOG_EXP)
                  && data.fogEnable
                  && data.fogUseZ
                  && data.fogModeVertex
                  == D3DFOG_NONE
                  && data.fogModePixel
                  == D3DFOG_EXP,
                "pixel fog replaces vertex fog");
  checker.check(data.setFogMode(true, false, D3DFOG_LINEAR, D3DFOG_NONE)
                  && !data.fogUseZ
                  && data.fogModeVertex
                  == D3DFOG_LINEAR
                  && data.fogModePixel
                  == D3DFOG_NONE,
                "vertex fog");
  checker.check(!data.setFogMode(true, false, D3DFOG_LINEAR, D3DFOG_NONE), "no change");
}

void checkSamplers(test::Checker& checker) {
  // Samplers 0 to 3: a cube texture without anything special, no texture, gather, compare
  constexpr uint32t kTypes     = 0b01U;
  constexpr uint32t kNull      = 0b0010U;
  constexpr uint32t kFetch4    = 0b1110U;
  constexpr uint32t kDref      = 0b1000U;
  constexpr uint32t kDrefClamp = 0b1100U;
  constexpr uint32t kTypesOut  = 0b00'00'11'01U;
  constexpr uint32t kModesOut  = 0b11'01'00'00U;
  constexpr uint32t kNullVs    = 0b00'11U;
  constexpr uint32t kModesVs   = 0b10'00U;

  D3D9SpecData      data;
  checker.check(data.setPsSamplers(kTypes, kNull, kFetch4, kDref, kDrefClamp)
                  && data.psSamplerTypes
                  == kTypesOut
                  && data.psSamplerModes
                  == kModesOut,
                "pixel shader samplers");
  checker.check(!data.setPsSamplers(kTypes, kNull, kFetch4, kDref, kDrefClamp), "no change");

  checker.check(data.setVsSamplers(1U << kFirstVsSamplerSlot, 2U << kFirstVsSamplerSlot, 0U)
                  && data.vsSamplerTypes
                  == kNullVs
                  && data.vsSamplerModes
                  == kModesVs,
                "vertex shader samplers");
}

void checkStages(test::Checker& checker) {
  constexpr uint32t kStage       = 7U;
  constexpr uint32t kOps         = 0x8204U;
  constexpr uint32t kArgs        = 0x0004'2862U;
  constexpr uint32t kDisabledOps = 0x0021U;

  // Texture times diffuse, complemented and with replicated alpha, into the temporary register
  D3D9TextureStageOps stage;
  stage.colorOp   = D3DTOP_MODULATE;
  stage.alphaOp   = D3DTOP_SELECTARG1;
  stage.resultArg = D3DTA_TEMP;
  stage.colorArgs = {D3DTA_TEXTURE, D3DTA_TFACTOR, D3DTA_TEXTURE | D3DTA_COMPLEMENT};
  stage.alphaArgs = {D3DTA_SPECULAR, D3DTA_DIFFUSE, D3DTA_DIFFUSE};

  D3D9SpecData data;
  checker.check(data.setTextureStage(kStage, stage) && !data.setTextureStage(kStage, stage),
                "texture stage");
  checker.check(data.stageOps[kStage] == kOps && data.stageArgs[kStage] == kArgs,
                "packed operations and arguments");

  stage.colorOp = D3DTOP_DISABLE;
  stage.alphaOp = D3DTOP_DISABLE;
  checker.check(data.setTextureStage(kStage, stage) && data.stageArgs[kStage] == 0U,
                "arguments of a disabled operation are not used");

  checker.check(data.disableTextureStage(kStage)
                  && !data.disableTextureStage(kStage)
                  && data.stageOps[kStage]
                  == kDisabledOps
                  && data.stageArgs[kStage]
                  == 0U,
                "disabled stage");
}

auto run() -> int {
  test::Checker checker;

  checkCommon(checker);
  checkFog(checker);
  checkSamplers(checker);
  checkStages(checker);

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
