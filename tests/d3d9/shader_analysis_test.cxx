/// @file shader_analysis_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks what the analysis finds out about hand-assembled shaders
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <initializer_list>
#include <string_view>

#include <d3d9/caps.hxx>
#include <d3d9/constant_copy.hxx>
#include <d3d9/constant_set.hxx>
#include <d3d9/shader_analysis.hxx>
#include <d3d9/util.hxx>
#include <dxbc-spirv/sm3/io_map.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace sm3 = dxbc_spv::sm3;

using sm3::OpCode;
using sm3::RegisterType;
using sm3::Semantic;
using sm3::SemanticUsage;
using sm3::ShaderType;
using sm3::test::bits;
using sm3::test::Bytecode;
using sm3::test::kVersionMajor3;
using sm3::test::makeDst;
using sm3::test::makeSemantic;
using sm3::test::makeSrc;
using sm3::test::makeTextureType;

auto analyze(const Bytecode& code, bool swvp = false) -> D3D9ShaderAnalysis {
  return {code.reader(), swvp};
}

/// @returns Token of a source operand with relative addressing
auto makeRelative(RegisterType type, uint32t index) -> uint32t {
  return sm3::token::kRelativeAddressing.set(makeSrc(type, index), 1U);
}

/// @returns Bit mask with the given bits
constexpr auto mask(dakt::initializer_list<uint32t> indices) -> uint32t {
  uint32t result = 0U;

  for (const uint32t Index : indices) {
    result |= 1U << Index;
  }

  return result;
}

/// @brief Adds an instruction that copies a register to r0
auto addMove(Bytecode& code, RegisterType type, uint32t index) -> void {
  code.add(OpCode::kMov, {makeDst(RegisterType::kTemp, 0U), makeSrc(type, index)});
}

void checkInvalid(test::Checker& checker) {
  checker.check(!D3D9ShaderAnalysis()
                  && D3D9ShaderAnalysis().getConstantLayout()
                  == nullptr
                  && D3D9ShaderAnalysis().getLength()
                  == 0U,
                "no shader");
  checker.check(!D3D9ShaderAnalysis(dxbc_spv::util::ByteReader(), false), "no code");
  checker.check(!analyze(Bytecode(ShaderType::kVertex, 4U, 0U).end()), "unknown shader model");
  checker.check(!analyze(Bytecode(ShaderType::kVertex, 2U, 0U)), "no end token");

  // The operand lacks the bit that marks a register
  const auto Broken = analyze(Bytecode(ShaderType::kPixel, 2U, 0U)
                                .add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 0U), 0U})
                                .end());
  checker.check(!Broken && Broken.getLength() == 0U && Broken.getConstantLayout() == nullptr,
                "broken instruction");
  checker.check(Broken.getShaderInfo().getType() == ShaderType::kPixel, "type of a broken shader");
}

void checkLength(test::Checker& checker) {
  Bytecode code(ShaderType::kVertex, 2U, 0U);
  code.addComment("some comment").end();
  const usize Length = code.size();

  // Applications do not tell the length, so there can be anything after the shader
  code.end().end();

  const D3D9ShaderAnalysis Analysis = analyze(code);
  checker.check(Analysis && Analysis.getLength() == Length, "length ends with the end token");
  checker.check(Analysis.getShaderInfo().getVersion()
                  == sm3::ShaderVersion{.major = 2U, .minor = 0U}
                  && Analysis.getShaderInfo().getType()
                  == ShaderType::kVertex,
                "shader model");
  checker.check(Analysis.getConstantsInfo().floatCount
                  == 0U
                  && Analysis.getSamplerMask()
                  == 0U
                  && Analysis.getRenderTargetMask()
                  == 0U
                  && Analysis.getInputSignature().size()
                  == 0U
                  && Analysis.getFlatShadingMask()
                  == 0U,
                "a shader without instructions uses nothing");
}

void checkStaticConstants(test::Checker& checker) {
  constexpr uint32t kFloat  = 40U;
  constexpr uint32t kMatrix = 8U;
  constexpr uint32t kInt    = 5U;
  constexpr uint32t kBool   = 9U;

  Bytecode          code(ShaderType::kVertex, 2U, 0U);
  addMove(code, RegisterType::kConst, kFloat);
  code.add(OpCode::kM4x3,
           {makeDst(RegisterType::kTemp, 0U),
            makeSrc(RegisterType::kConst, 2U),
            makeSrc(RegisterType::kConst, kMatrix)});
  code.add(OpCode::kRep, {makeSrc(RegisterType::kConstInt, kInt)});
  code.add(OpCode::kEndRep);
  code.add(OpCode::kIf, {makeSrc(RegisterType::kConstBool, kBool)});
  code.add(OpCode::kEndIf).end();

  const D3D9ShaderAnalysis       Analysis  = analyze(code);
  const D3D9ShaderConstantsInfo& constants = Analysis.getConstantsInfo();

  checker.check(constants.floatCount
                  == kFloat
                  + 1U
                  && constants.intCount
                  == kInt
                  + 1U
                  && constants.boolCount
                  == kBool
                  + 1U,
                "counts are the highest index plus one");
  checker.check(constants.boolMask == mask({kBool}) && !constants.floatsAccessedDynamically,
                "boolean mask");

  const D3D9ConstantBufferLayout& floats =
    Analysis.getConstantLayout()->getLayout(D3D9ConstantType::kFloat);

  // Constants are packed: c2, then three rows of the matrix, then c40
  constexpr uint32t kPackedCount = 5U;
  checker.check(floats.computeConstantCount(0U) == kPackedCount && !floats.isDynamicallyIndexed(),
                "used float constants");
  checker.check(floats.findConstant(2U)
                  == 0U
                  && floats.findConstant(kMatrix)
                  == 1U
                  && floats.findConstant(kMatrix + 2U)
                  == 3U
                  && !floats.findConstant(kMatrix + 3U)
                  && floats.findConstant(kFloat)
                  == 4U,
                "a matrix has one register per row, a vector has one");
  checker.check(Analysis.getConstantLayout()->getLayout(D3D9ConstantType::kInt).findConstant(kInt)
                  == 0U,
                "used integer constants");
  checker.check(
    Analysis.getConstantLayout()->getLayout(D3D9ConstantType::kBool).computeConstantCount(0U) == 0U,
    "booleans are not in the buffer");
  checker.check(analyze(code).getConstantLayout() == Analysis.getConstantLayout(),
                "equal layouts are the same object");
}

/// @returns A shader that defines c1, i1 and b1 and reads c0 to c1, i0 to i1 and b1
auto makeShaderWithDefinitions(bool relative) -> Bytecode {
  constexpr float kX = 0.5F;
  constexpr float kY = -2.0F;

  Bytecode        code(ShaderType::kVertex, kVersionMajor3, 0U);
  code.add(OpCode::kDef,
           {makeDst(RegisterType::kConst, 1U), bits(kX), bits(kY), bits(0.0F), bits(1.0F)});
  code.add(OpCode::kDefI, {makeDst(RegisterType::kConstInt, 1U), 1U, 2U, 3U, 4U});
  code.add(OpCode::kDefB, {makeDst(RegisterType::kConstBool, 1U), 1U});
  addMove(code, RegisterType::kConst, 0U);
  addMove(code, RegisterType::kConst, 1U);
  code.add(OpCode::kRep, {makeSrc(RegisterType::kConstInt, 0U)}).add(OpCode::kEndRep);
  code.add(OpCode::kRep, {makeSrc(RegisterType::kConstInt, 1U)}).add(OpCode::kEndRep);
  code.add(OpCode::kIf, {makeSrc(RegisterType::kConstBool, 1U)}).add(OpCode::kEndIf);

  if (relative) {
    code.add(OpCode::kMov,
             {makeDst(RegisterType::kTemp, 0U),
              makeRelative(RegisterType::kConst, 4U),
              makeSrc(RegisterType::kAddr, 0U)});
  }

  code.end();
  return code;
}

void checkDefinitions(test::Checker& checker) {
  const D3D9ShaderAnalysis          Analysis    = analyze(makeShaderWithDefinitions(false));
  const D3D9ImmediateConstantsInfo& definitions = Analysis.getImmediateConstants();

  checker.check(
    definitions.floatCount == 2U && definitions.intCount == 2U && definitions.boolCount == 2U,
    "definitions of every type");
  checker.check(Analysis.getConstantsInfo().floatCount == 2U, "defined constants count as used");

  const D3D9ConstantBufferCopy& layout = *Analysis.getConstantLayout();
  checker.check(layout.getLayout(D3D9ConstantType::kFloat).findConstant(0U)
                  == 0U
                  && !layout.getLayout(D3D9ConstantType::kFloat).findConstant(1U),
                "defined float constants are not in the buffer");
  checker.check(layout.getLayout(D3D9ConstantType::kInt).findConstant(0U)
                  == 0U
                  && !layout.getLayout(D3D9ConstantType::kInt).findConstant(1U),
                "defined integer constants are not in the buffer");
}

void checkDynamicConstants(test::Checker& checker) {
  constexpr float kX    = 0.5F;
  constexpr float kY    = -2.0F;

  const Bytecode  Code  = makeShaderWithDefinitions(true);

  const auto      Check = [&checker, &Code](bool swvp, uint32t count) -> void {
    const D3D9ShaderAnalysis        Analysis = analyze(Code, swvp);
    const D3D9ConstantBufferLayout& floats =
      Analysis.getConstantLayout()->getLayout(D3D9ConstantType::kFloat);

    checker.check(Analysis.getConstantsInfo().floatsAccessedDynamically
                    && Analysis.getConstantsInfo().floatCount
                    == count
                    && Analysis.getConstantsInfo().floatLimit
                    == count,
                  "with a relative index, every constant can be used");
    checker.check(floats.isDynamicallyIndexed()
                    && floats.computeConstantCount(count)
                    == count
                    && floats.getShaderDefinedConstants().size()
                    == 1U
                    && floats.getShaderDefinedConstants().front()
                    == Vector4(kX, kY, 0.0F, 1.0F),
                  "the buffer has the defined constants as well");
  };

  Check(false, caps::kMaxFloatConstantsVs);
  Check(true, caps::kMaxFloatConstantsSoftware);

  // Pixel shaders never have the constants of software vertex processing
  Bytecode pixel(ShaderType::kPixel, kVersionMajor3, 0U);
  pixel.add(OpCode::kMov,
            {makeDst(RegisterType::kTemp, 0U),
             makeRelative(RegisterType::kConst, 0U),
             makeSrc(RegisterType::kLoop, 0U)});
  pixel.end();

  for (const bool bSwvp : {false, true}) {
    checker.check(analyze(pixel, bSwvp).getConstantsInfo().floatCount
                    == caps::kMaxSm3FloatConstantsPs,
                  "float constants of a pixel shader");
  }
}

/// @brief How many constants have to be uploaded for indices that the shader computes
void checkFloatLimit(test::Checker& checker) {
  constexpr uint32t kArray  = 12U;
  constexpr uint32t kCount  = 30U;
  constexpr uint32t kBeyond = 60U;
  constexpr uint32t kOther  = 100U;

  const auto        Limit   = [](bool table, uint32t staticIndex, bool relative) -> uint32t {
    Bytecode code(ShaderType::kVertex, kVersionMajor3, 0U);

    if (table) {
      code.addComment(sm3::test::makeConstantTable({
       { .name = "bones", .registerSet = 2U, .index = kArray, .count = kCount},
       {.name = "matrix", .registerSet = 2U,     .index = 0U,     .count = 4U},
       // Another register set with a higher index
       {  .name = "loop", .registerSet = 1U, .index = kOther,     .count = 1U}
      }));
    }

    if (relative) {
      code.add(OpCode::kMov,
               {makeDst(RegisterType::kTemp, 0U),
                makeRelative(RegisterType::kConst, kArray),
                makeSrc(RegisterType::kAddr, 0U)});
    }

    addMove(code, RegisterType::kConst, staticIndex);
    code.end();
    return analyze(code).getConstantsInfo().floatLimit;
  };

  checker.check(Limit(true, 0U, true) == kArray + kCount, "up to the end of the last variable");
  checker.check(Limit(true, kBeyond, true) == kBeyond + 1U,
                "constants that the table does not have");
  checker.check(Limit(false, 0U, true) == caps::kMaxFloatConstantsVs, "everything without a table");
  checker.check(Limit(true, 3U, false) == 4U, "nothing else if all indices are known");
}

void checkSoftwareBooleans(test::Checker& checker) {
  constexpr uint32t kBool       = 130U;
  constexpr uint32t kDwordCount = 8U;

  Bytecode          code(ShaderType::kVertex, 2U, 0U);
  code.add(OpCode::kIf, {makeSrc(RegisterType::kConstBool, kBool)}).add(OpCode::kEndIf).end();

  const D3D9ShaderAnalysis Analysis = analyze(code, true);
  checker.check(Analysis.getConstantsInfo().boolCount
                  == kBool
                  + 1U
                  && Analysis.getConstantsInfo().boolMask
                  == 0U,
                "no mask with software vertex processing");
  checker.check(
    Analysis.getConstantLayout()->getLayout(D3D9ConstantType::kBool).computeConstantCount(0U)
      == kDwordCount,
    "five dwords of booleans, padded to whole vectors");
}

void checkSamplers(test::Checker& checker) {
  constexpr uint32t kSampler  = 7U;
  constexpr uint32t kDeclared = 15U;

  // Before 2.0, the sampler has the index of the destination
  Bytecode old(ShaderType::kPixel, 1U, 1U);
  old.add(OpCode::kTexLd, {makeDst(RegisterType::kTexture, 1U)});
  old.add(OpCode::kTexBem,
          {makeDst(RegisterType::kTexture, 2U), makeSrc(RegisterType::kTexture, 0U)});
  old.add(OpCode::kTexCrd, {makeDst(RegisterType::kTexture, 3U)}).end();
  checker.check(analyze(old).getSamplerMask() == mask({1U, 2U}), "samplers in shader model 1");

  // In 1.4, the source is a texture coordinate
  Bytecode last(ShaderType::kPixel, 1U, 4U);
  last.add(OpCode::kTexLd, {makeDst(RegisterType::kTemp, 4U), makeSrc(RegisterType::kTexture, 1U)});
  last.end();
  checker.check(analyze(last).getSamplerMask() == mask({4U}), "sampler in pixel shader 1.4");

  Bytecode pixel(ShaderType::kPixel, 2U, 0U);
  pixel.add(
    OpCode::kDcl,
    {makeTextureType(sm3::TextureType::kTextureCube), makeDst(RegisterType::kSampler, kDeclared)});
  pixel.add(OpCode::kTexLd,
            {makeDst(RegisterType::kTemp, 1U),
             makeSrc(RegisterType::kTexture, 2U),
             makeSrc(RegisterType::kSampler, kSampler)});
  pixel.end();
  checker.check(analyze(pixel).getSamplerMask() == mask({kSampler, kDeclared}),
                "used and declared samplers");

  Bytecode vertex(ShaderType::kVertex, kVersionMajor3, 0U);
  vertex.add(OpCode::kTexLdl,
             {makeDst(RegisterType::kTemp, 1U),
              makeSrc(RegisterType::kTemp, 0U),
              makeSrc(RegisterType::kSampler, 2U)});
  vertex.end();
  checker.check(analyze(vertex).getSamplerMask() == mask({kFirstVsSamplerSlot + 2U}),
                "samplers of vertex shaders come after the ones of pixel shaders");
  checker.check(analyze(vertex).getExplicitLodMask() == mask({kFirstVsSamplerSlot + 2U}),
                "and so do those with a level of detail from the shader");
  checker.check(
    analyze(old).getExplicitLodMask() == 0U && analyze(pixel).getExplicitLodMask() == 0U,
    "the hardware chooses the level");

  // One sampler for each instruction, and one for two of them
  constexpr uint32t kGradients = 3U;
  constexpr uint32t kBoth      = 5U;

  const auto        Read       = [](Bytecode& code, OpCode opCode, uint32t sampler) -> void {
    code.add(opCode,
             {makeDst(RegisterType::kTemp, 1U),
              makeSrc(RegisterType::kTemp, 0U),
              makeSrc(RegisterType::kSampler, sampler)});
  };

  Bytecode levels(ShaderType::kPixel, kVersionMajor3, 0U);
  Read(levels, OpCode::kTexLd, 1U);
  Read(levels, OpCode::kTexLdl, 2U);
  levels.add(OpCode::kTexLdd,
             {makeDst(RegisterType::kTemp, 1U),
              makeSrc(RegisterType::kTemp, 0U),
              makeSrc(RegisterType::kSampler, kGradients),
              makeSrc(RegisterType::kTemp, 0U),
              makeSrc(RegisterType::kTemp, 0U)});
  Read(levels, OpCode::kTexLdl, kBoth);
  Read(levels, OpCode::kTexLd, kBoth);
  levels.end();
  checker.check(analyze(levels).getSamplerMask() == mask({1U, 2U, kGradients, kBoth}),
                "samplers of all instructions");
  checker.check(analyze(levels).getExplicitLodMask() == mask({2U, kBoth}),
                "one instruction with its own level is enough");
}

/// @brief FXAA is found by the name of its constant, in pixel shaders only
void checkFxaa(test::Checker& checker) {
  using dxbc_spv::sm3::test::makeConstantTable;

  constexpr uint32t kFloats   = 2U;
  constexpr uint32t kRegister = 36U;

  const auto        Make      = [](ShaderType type, const char* name) -> Bytecode {
    Bytecode code(type, kVersionMajor3, 0U);
    code.addComment(makeConstantTable({
     {.name = "screenSize", .registerSet = kFloats,        .index = 1U, .count = 1U},
     {        .name = name, .registerSet = kFloats, .index = kRegister, .count = 1U},
    }));
    return code.end();
  };

  checker.check(analyze(Make(ShaderType::kPixel, "fxaaQualityEdgeThresholdMin")).getFxaaThreshold()
                  == kRegister,
                "a pixel shader with FXAA");
  checker.check(!analyze(Make(ShaderType::kPixel, "fxaaQualitySubpix")).getFxaaThreshold(),
                "another constant");
  checker.check(
    !analyze(Make(ShaderType::kVertex, "fxaaQualityEdgeThresholdMin")).getFxaaThreshold(),
    "a vertex shader");
}

void checkRenderTargets(test::Checker& checker) {
  checker.check(analyze(Bytecode(ShaderType::kPixel, 1U, 4U).end()).getRenderTargetMask() == 1U,
                "shader model 1 always writes the first render target");

  Bytecode pixel(ShaderType::kPixel, 2U, 0U);
  pixel.add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 0U), makeSrc(RegisterType::kTemp, 0U)});
  pixel.add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 3U), makeSrc(RegisterType::kTemp, 0U)});
  pixel.add(OpCode::kMov, {makeDst(RegisterType::kDepthOut, 1U), makeSrc(RegisterType::kTemp, 0U)});
  pixel.end();
  checker.check(analyze(pixel).getRenderTargetMask() == mask({0U, 3U}), "color outputs");
}

void checkFlatShading(test::Checker& checker) {
  const uint32t Color0 =
    1U << sm3::IoMap::findFixedFunctionLocation({.usage = SemanticUsage::kColor, .index = 0U})
            .value_or(0U);
  const uint32t Color1 =
    1U << sm3::IoMap::findFixedFunctionLocation({.usage = SemanticUsage::kColor, .index = 1U})
            .value_or(0U);

  Bytecode undeclared(ShaderType::kPixel, 2U, 0U);
  addMove(undeclared, RegisterType::kInput, 1U);
  undeclared.end();
  checker.check(analyze(undeclared).getFlatShadingMask() == Color1,
                "before 3.0, inputs are colors");

  Bytecode declared(ShaderType::kPixel, kVersionMajor3, 0U);
  declared.add(OpCode::kDcl,
               {makeSemantic(SemanticUsage::kColor, 0U), makeDst(RegisterType::kInput, 1U)});
  declared.add(OpCode::kDcl,
               {makeSemantic(SemanticUsage::kColor, 2U), makeDst(RegisterType::kInput, 2U)});
  declared.add(OpCode::kDcl,
               {makeSemantic(SemanticUsage::kTexCoord, 1U), makeDst(RegisterType::kInput, 3U)});
  addMove(declared, RegisterType::kInput, 1U);
  declared.end();
  checker.check(analyze(declared).getFlatShadingMask() == Color0,
                "from 3.0 on, the first two color semantics");
  checker.check(analyze(declared).getInputSignature().size() == 0U,
                "pixel shaders have no input signature");
}

void checkInputs(test::Checker& checker) {
  constexpr uint32t kRegister = 9U;

  Bytecode          code(ShaderType::kVertex, 2U, 0U);
  code.add(OpCode::kDcl,
           {makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kInput, kRegister)});
  code.add(OpCode::kDcl,
           {makeSemantic(SemanticUsage::kTexCoord, 3U), makeDst(RegisterType::kInput, 0U)});
  code.end();

  const D3D9ShaderAnalysis  Analysis  = analyze(code);
  const D3D9InputSignature& signature = Analysis.getInputSignature();
  const Semantic            Position  = {.usage = SemanticUsage::kPosition, .index = 0U};
  const Semantic            TexCoord  = {.usage = SemanticUsage::kTexCoord, .index = 3U};

  checker.check(
    signature.size() == 2U && signature.get(0U) == Position && signature.get(1U) == TexCoord,
    "inputs in the order of their declarations");
  checker.check(signature.find(Position) == 0U && signature.find(TexCoord) == 1U, "find inputs");
  checker.check(!signature.find({.usage = SemanticUsage::kTexCoord, .index = 2U}),
                "input that does not exist");
}

void checkSignature(test::Checker& checker) {
  constexpr uint32t  kUsages    = 14U;
  constexpr uint32t  kIndices   = 16U;
  constexpr uint32t  kMaxInputs = 31U;

  D3D9InputSignature signature;
  uint32t            count = 0U;

  // Goes on after the signature is full
  for (uint32t index = 0U; index < kIndices; index++) {
    for (uint32t usage = 0U; usage < kUsages; usage++) {
      const Semantic Input = {.usage = static_cast<SemanticUsage>(usage), .index = index};
      checker.check(!signature.find(Input), "input before it is added");

      signature.add(Input);
      const bool bAdded = count < kMaxInputs;
      checker.check(bAdded ? signature.find(Input) == count && signature.get(count) == Input
                           : !signature.find(Input),
                    "input after it is added");

      count += bAdded ? 1U : 0U;
      checker.check(signature.size() == count, "size of the signature");
    }
  }
}

void checkConstantSets(test::Checker& checker) {
  // The state that a device starts with
  const D3D9ConstantSets Sets;
  checker.check(Sets.dirty
                  && Sets.layout.totalSize()
                  == 0U
                  && Sets.shaderConstantsInfo.floatCount
                  == 0U
                  && Sets.changedFloatCount
                  == 0U
                  && Sets.changedIntCount
                  == 0U
                  && Sets.changedBoolCount
                  == 0U,
                "constants have to be uploaded for the first draw");
}

auto run() -> int {
  test::Checker checker;

  checkInvalid(checker);
  checkLength(checker);
  checkStaticConstants(checker);
  checkDefinitions(checker);
  checkDynamicConstants(checker);
  checkFloatLimit(checker);
  checkSoftwareBooleans(checker);
  checkSamplers(checker);
  checkFxaa(checker);
  checkRenderTargets(checker);
  checkFlatShading(checker);
  checkInputs(checker);
  checkSignature(checker);
  checkConstantSets(checker);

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
