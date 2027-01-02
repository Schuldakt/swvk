/// @file shaders_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the SPIR-V modules of the built-in shaders
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <span>
#include <string_view>

#include <d3d9/shaders/convert_a2w10v10u10_comp.hxx>
#include <d3d9/shaders/convert_l6v5u5_comp.hxx>
#include <d3d9/shaders/convert_nv12_comp.hxx>
#include <d3d9/shaders/convert_w11v11u10_comp.hxx>
#include <d3d9/shaders/convert_x8l8v8u8_comp.hxx>
#include <d3d9/shaders/convert_yuy2_uyvy_comp.hxx>
#include <d3d9/shaders/convert_yv12_comp.hxx>
#include <d3d9/shaders/dlaa_compose_comp.hxx>
#include <d3d9/shaders/dlaa_view_comp.hxx>
#include <d3d9/shaders/fixed_function_frag.hxx>
#include <d3d9/shaders/fixed_function_sample_frag.hxx>
#include <d3d9/shaders/fixed_function_vert.hxx>
#include <hud/shaders/chunk_background_frag.hxx>
#include <hud/shaders/chunk_background_vert.hxx>
#include <hud/shaders/chunk_visualize_frag.hxx>
#include <hud/shaders/chunk_visualize_vert.hxx>
#include <hud/shaders/graph_frag.hxx>
#include <hud/shaders/graph_vert.hxx>
#include <hud/shaders/text_frag.hxx>
#include <hud/shaders/text_vert.hxx>
#include <hud/shaders/time_eval_comp.hxx>
#include <spirv/code_buffer.hxx>
#include <spirv/include.hxx>
#include <spirv/instruction.hxx>
#include <support/check.hxx>
#include <swtor-vk/shaders/cursor_frag.hxx>
#include <swtor-vk/shaders/cursor_vert.hxx>
#include <swtor-vk/shaders/dummy_frag.hxx>
#include <swtor-vk/shaders/mipgen_comp.hxx>
#include <swtor-vk/shaders/motion_vectors_comp.hxx>
#include <swtor-vk/shaders/object_motion_frag.hxx>
#include <swtor-vk/shaders/object_motion_vert.hxx>
#include <swtor-vk/shaders/present_blit_frag.hxx>
#include <swtor-vk/shaders/present_frag.hxx>
#include <swtor-vk/shaders/present_ms_blit_frag.hxx>
#include <swtor-vk/shaders/present_ms_frag.hxx>
#include <swtor-vk/shaders/present_vert.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief A generated array and the stage its GLSL source is written for
struct ShaderCase {
    dakt::string_view         name;
    dakt::span<const uint32t> code;
    spv::ExecutionModel       model;
};

constexpr auto kShaders         = dakt::to_array<ShaderCase>({
 {                  .name = "CursorFrag",.code = shaders::kCursorFrag,.model = spv::ExecutionModelFragment                                                                          },
 {                  .name = "CursorVert",    .code = shaders::kCursorVert,    .model = spv::ExecutionModelVertex},
 {                   .name = "DummyFrag",     .code = shaders::kDummyFrag,  .model = spv::ExecutionModelFragment},
 {                  .name = "MipgenComp",    .code = shaders::kMipgenComp, .model = spv::ExecutionModelGLCompute},
 {          .name  = "MotionVectorsComp",
  .code  = shaders::kMotionVectorsComp,
  .model = spv::ExecutionModelGLCompute                                                                         },
 {           .name  = "ObjectMotionFrag",
  .code  = shaders::kObjectMotionFrag,
  .model = spv::ExecutionModelFragment                                                                          },
 {           .name  = "ObjectMotionVert",
  .code  = shaders::kObjectMotionVert,
  .model = spv::ExecutionModelVertex                                                                            },
 {            .name  = "PresentBlitFrag",
  .code  = shaders::kPresentBlitFrag,
  .model = spv::ExecutionModelFragment                                                                          },
 {                 .name = "PresentFrag",   .code = shaders::kPresentFrag,  .model = spv::ExecutionModelFragment},
 {          .name  = "PresentMsBlitFrag",
  .code  = shaders::kPresentMsBlitFrag,
  .model = spv::ExecutionModelFragment                                                                          },
 {               .name = "PresentMsFrag", .code = shaders::kPresentMsFrag,  .model = spv::ExecutionModelFragment},
 {                 .name = "PresentVert",   .code = shaders::kPresentVert,    .model = spv::ExecutionModelVertex},
 {     .name  = "HudChunkBackgroundFrag",
  .code  = shaders::kHudChunkBackgroundFrag,
  .model = spv::ExecutionModelFragment                                                                          },
 {     .name  = "HudChunkBackgroundVert",
  .code  = shaders::kHudChunkBackgroundVert,
  .model = spv::ExecutionModelVertex                                                                            },
 {      .name  = "HudChunkVisualizeFrag",
  .code  = shaders::kHudChunkVisualizeFrag,
  .model = spv::ExecutionModelFragment                                                                          },
 {      .name  = "HudChunkVisualizeVert",
  .code  = shaders::kHudChunkVisualizeVert,
  .model = spv::ExecutionModelVertex                                                                            },
 {                .name = "HudGraphFrag",  .code = shaders::kHudGraphFrag,  .model = spv::ExecutionModelFragment},
 {                .name = "HudGraphVert",  .code = shaders::kHudGraphVert,    .model = spv::ExecutionModelVertex},
 {                 .name = "HudTextFrag",   .code = shaders::kHudTextFrag,  .model = spv::ExecutionModelFragment},
 {                 .name = "HudTextVert",   .code = shaders::kHudTextVert,    .model = spv::ExecutionModelVertex},
 {            .name  = "HudTimeEvalComp",
  .code  = shaders::kHudTimeEvalComp,
  .model = spv::ExecutionModelGLCompute                                                                         },
 { .name  = "D3d9ConvertA2w10v10u10Comp",
  .code  = shaders::kD3d9ConvertA2w10v10u10Comp,
  .model = spv::ExecutionModelGLCompute                                                                         },
 {      .name  = "D3d9ConvertL6v5u5Comp",
  .code  = shaders::kD3d9ConvertL6v5u5Comp,
  .model = spv::ExecutionModelGLCompute                                                                         },
 {        .name  = "D3d9ConvertNv12Comp",
  .code  = shaders::kD3d9ConvertNv12Comp,
  .model = spv::ExecutionModelGLCompute                                                                         },
 {   .name  = "D3d9ConvertW11v11u10Comp",
  .code  = shaders::kD3d9ConvertW11v11u10Comp,
  .model = spv::ExecutionModelGLCompute                                                                         },
 {    .name  = "D3d9ConvertX8l8v8u8Comp",
  .code  = shaders::kD3d9ConvertX8l8v8u8Comp,
  .model = spv::ExecutionModelGLCompute                                                                         },
 {    .name  = "D3d9ConvertYuy2UyvyComp",
  .code  = shaders::kD3d9ConvertYuy2UyvyComp,
  .model = spv::ExecutionModelGLCompute                                                                         },
 {        .name  = "D3d9ConvertYv12Comp",
  .code  = shaders::kD3d9ConvertYv12Comp,
  .model = spv::ExecutionModelGLCompute                                                                         },
 {        .name  = "D3d9DlaaComposeComp",
  .code  = shaders::kD3d9DlaaComposeComp,
  .model = spv::ExecutionModelGLCompute                                                                         },
 {           .name  = "D3d9DlaaViewComp",
  .code  = shaders::kD3d9DlaaViewComp,
  .model = spv::ExecutionModelGLCompute                                                                         },
 {      .name  = "D3d9FixedFunctionFrag",
  .code  = shaders::kD3d9FixedFunctionFrag,
  .model = spv::ExecutionModelFragment                                                                          },
 {.name  = "D3d9FixedFunctionSampleFrag",
  .code  = shaders::kD3d9FixedFunctionSampleFrag,
  .model = spv::ExecutionModelFragment                                                                          },
 {      .name  = "D3d9FixedFunctionVert",
  .code  = shaders::kD3d9FixedFunctionVert,
  .model = spv::ExecutionModelVertex                                                                            },
});

// Layout of the module header
constexpr usize   kVersionWord  = 1U;
constexpr usize   kBoundWord    = 3U;
constexpr usize   kSchemaWord   = 4U;
constexpr uint32t kHeaderSize   = 5U;

// What glslang writes for Vulkan 1.3
constexpr uint32t kMinorVersion = 6U;

/// @brief What a walk over the instructions of a module finds
struct ModuleInfo {
    uint32t             words        = 0U;
    uint32t             entryPoints  = 0U;
    uint32t             functions    = 0U;
    uint32t             functionEnds = 0U;
    spv::Op             lastOp       = spv::OpNop;
    spv::ExecutionModel model        = spv::ExecutionModelMax;
    dakt::string_view   entryPointName;
};

/// @returns What the module contains. The name points into @p code.
auto inspect(SpirvCodeBuffer& code) -> ModuleInfo {
  // Argument indices of OpEntryPoint
  constexpr uint32t kModelArg = 1U;
  constexpr uint32t kNameArg  = 3U;

  ModuleInfo        info;
  info.words = kHeaderSize;

  for (const SpirvInstruction Ins : code) {
    // The iterator would never get past an instruction without a length
    if (Ins.length() == 0U) {
      break;
    }

    info.words  += Ins.length();
    info.lastOp  = Ins.opCode();

    if (Ins.opCode() == spv::OpEntryPoint) {
      info.entryPoints    += 1U;
      info.model           = static_cast<spv::ExecutionModel>(Ins.arg(kModelArg));
      info.entryPointName  = Ins.chr(kNameArg);
    } else if (Ins.opCode() == spv::OpFunction) {
      info.functions += 1U;
    } else if (Ins.opCode() == spv::OpFunctionEnd) {
      info.functionEnds += 1U;
    }
  }

  return info;
}

void checkShader(test::Checker& checker, const ShaderCase& shader) {
  if (shader.code.size() <= kHeaderSize) {
    checker.check(false, shader.name);
    return;
  }

  checker.check(shader.code[0U] == spv::MagicNumber, shader.name);
  checker.check(shader.code[kVersionWord] == spvVersion(1U, kMinorVersion), shader.name);
  checker.check(shader.code[kSchemaWord] == 0U, shader.name);

  // Every ID takes at least one word to define
  checker.check(shader.code[kBoundWord] > 1U && shader.code[kBoundWord] < shader.code.size(),
                shader.name);

  SpirvCodeBuffer  code(shader.code);
  const ModuleInfo Info = inspect(code);

  // The instruction lengths add up to the module exactly, and it ends with a function
  checker.check(Info.words == shader.code.size(), shader.name);
  checker.check(Info.functions > 0U && Info.functions == Info.functionEnds, shader.name);
  checker.check(Info.lastOp == spv::OpFunctionEnd, shader.name);

  checker.check(Info.entryPoints == 1U, shader.name);
  checker.check(Info.model == shader.model, shader.name);
  checker.check(Info.entryPointName == "main", shader.name);
}

auto run() -> int {
  test::Checker checker;

  for (const ShaderCase& shader : kShaders) {
    checkShader(checker, shader);
  }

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
