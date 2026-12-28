/// @file test_shader.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief A small shader that the tests of the intermediate representation share
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_DXBC_SPIRV_TEST_SHADER_HXX
#define SWVK_TESTS_DXBC_SPIRV_TEST_SHADER_HXX

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Definitions of the parts of a test shader
struct Shader {
    SsaDef input;
    SsaDef flatInput;
    SsaDef entry;
    SsaDef thenBlock;
    SsaDef merge;
    SsaDef header;
    SsaDef body;
    SsaDef exit;
    SsaDef load;
    SsaDef derivative;
};

/// @brief Builds a pixel shader with a branch on an interpolated input, and a loop on a flat one
inline auto makeShader(Builder& builder) -> Shader {
  const Type   Float(ScalarType::kF32);
  const Type   Bool(ScalarType::kBool);
  Shader       shader;

  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  const SsaDef Entry    = builder.add(Op::makeEntryPoint(Function, ShaderStage::kPixel));
  const SsaDef Zero     = builder.makeConstant(0.0F);
  builder.add(Op::makeDebugName(Function, "main"));
  shader.input     = builder.add(Op::makeDclInput(Float, Entry, 0U, 0U, InterpolationModes()));
  shader.flatInput = builder.add(Op::makeDclInput(Float, Entry, 1U, 0U, InterpolationMode::kFlat));
  builder.add(Op::makeDebugName(shader.input, "input"));

  shader.entry           = builder.add(Op::makeLabel());
  shader.load            = builder.add(Op::makeInputLoad(Float, shader.input, SsaDef()));
  shader.derivative      = builder.add(Op::makeDerivX(Float, shader.load, DerivativeMode::kCoarse));
  const SsaDef Condition = builder.add(Op::makeFLt(Bool, shader.load, Zero));
  shader.thenBlock       = builder.add(Op::makeLabel());
  shader.merge           = builder.add(Op::makeLabel());
  const SsaDef Flat      = builder.add(Op::makeInputLoad(Float, shader.flatInput, SsaDef()));
  const SsaDef Continue  = builder.add(Op::makeFLt(Bool, Flat, Zero));
  shader.header          = builder.add(Op::makeLabel());
  shader.body            = builder.add(Op::makeLabel());
  shader.exit            = builder.add(Op::makeLabel());

  builder.rewriteOp(shader.entry, Op::makeLabelSelection(shader.merge));
  builder.addBefore(shader.thenBlock,
                    Op::makeBranchConditional(Condition, shader.thenBlock, shader.merge));
  builder.addBefore(shader.merge, Op::makeBranch(shader.merge));
  builder.addBefore(shader.header, Op::makeBranch(shader.header));
  builder.rewriteOp(shader.header, Op::makeLabelLoop(shader.exit, shader.body));
  builder.addBefore(shader.body, Op::makeBranch(shader.body));
  builder.addBefore(shader.exit, Op::makeBranchConditional(Continue, shader.header, shader.exit));
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());
  return shader;
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_DXBC_SPIRV_TEST_SHADER_HXX
