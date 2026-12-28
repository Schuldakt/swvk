/// @file sm3_parser_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the parser for Direct3D 9 shader bytecode
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv::sm3 {

namespace {

using test::Bytecode;
using test::kVersionMajor3;
using test::makeDst;
using test::makeOp;
using test::makeSrc;
using util::Component;
using util::ComponentBit;
using util::Swizzle;
using util::WriteMask;

constexpr Swizzle kReversed(Component::kW, Component::kZ, Component::kY, Component::kX);

/// @returns The only instruction of a shader
auto parseOne(const Bytecode& code) -> Instruction {
  Parser parser(code.reader());
  return parser.parseInstruction();
}

auto isValidVersion(ShaderType type, uint32t major, uint32t minor) -> bool {
  const Bytecode   Code(type, major, minor);
  util::ByteReader reader = Code.reader();
  return static_cast<bool>(ShaderInfo(reader));
}

void checkVersion(swvk::test::Checker& checker) {
  const Bytecode   Code(ShaderType::kPixel, 2U, 1U);
  const ShaderInfo Info = Parser(Code.reader()).getShaderInfo();

  checker.check(Info && Info.getType() == ShaderType::kPixel, "pixel shader");
  checker.check(Info.getVersion() == ShaderVersion{.major = 2U, .minor = 1U}, "version");
  checker.check(str::format(Info) == "ps_2_1", "version text");
  checker.check(resolveShaderStage(ShaderType::kPixel) == ir::ShaderStage::kPixel, "pixel stage");
  checker.check(resolveShaderStage(ShaderType::kVertex) == ir::ShaderStage::kVertex,
                "vertex stage");

  checker.check(isValidVersion(ShaderType::kPixel, 1U, 4U), "ps_1_4");
  checker.check(!isValidVersion(ShaderType::kVertex, 1U, 4U), "there is no vs_1_4");
  checker.check(!isValidVersion(ShaderType::kVertex, kVersionMajor3, 1U), "there is no vs_3_1");
  checker.check(!isValidVersion(ShaderType::kVertex, 4U, 0U), "vs_4_0 has another format");

  util::ByteReader empty;
  checker.check(!ShaderInfo(empty), "no version token");
}

void checkOperands(swvk::test::Checker& checker) {
  constexpr uint32t kDstIndex = 7U;
  constexpr uint32t kSrcIndex = 100U;
  constexpr uint32t kHalf     = 0xFU; // The shift is signed

  uint32t           dst       = makeDst(RegisterType::kTemp, kDstIndex, ComponentBit::kY);
  dst                         = token::kSaturate.set(dst, 1U);
  dst                         = token::kPartialPrecision.set(dst, 1U);
  dst                         = token::kResultShift.set(dst, kHalf);

  const Instruction Op =
    parseOne(Bytecode(ShaderType::kPixel, 2U, 0U)
               .add(OpCode::kAdd,
                    {
                     dst,
                     makeSrc(RegisterType::kConst, kSrcIndex, kReversed, OperandModifier::kAbsNeg),
                     makeSrc(RegisterType::kConst3, 1U),
                    }));
  const ShaderInfo Info = Parser(Bytecode(ShaderType::kPixel, 2U, 0U).reader()).getShaderInfo();

  checker.check(Op && Op.getOpCode() == OpCode::kAdd, "opcode");
  checker.check(Op.hasDst() && !Op.hasDcl() && !Op.hasImm() && Op.getSrcCount() == 2U, "kinds");

  const Operand& Dst = Op.getDst();
  checker.check(Dst.getRegisterType() == RegisterType::kTemp && Dst.getIndex() == kDstIndex,
                "destination register");
  checker.check(Dst.getWriteMask(Info) == WriteMask(ComponentBit::kY), "write mask");
  checker.check(Dst.isSaturated() && Dst.isPartialPrecision() && !Dst.isCentroid(),
                "destination flags");
  checker.check(Dst.getShift() == -1, "negative shift");
  checker.check(!Dst.isPredicated() && !Dst.hasRelativeAddressing(), "plain destination");
  checker.check(Dst.getSelectionMode(Info) == SelectionMode::kMask, "destination has a mask");
  checker.check(Dst.withWriteMask(ComponentBit::kAll).getWriteMask(Info)
                  == WriteMask(ComponentBit::kAll),
                "changed write mask");

  const Operand& Src = Op.getSrc(0U);
  checker.check(Src.getRegisterType() == RegisterType::kConst && Src.getIndex() == kSrcIndex,
                "source register");
  checker.check(Src.getSwizzle(Info) == kReversed, "swizzle");
  checker.check(Src.getModifier() == OperandModifier::kAbsNeg, "modifier");
  checker.check(Src.getSelectionMode(Info) == SelectionMode::kSwizzle, "source has a swizzle");
  checker.check(Src.withIndex(2U).getIndex() == 2U, "changed index");

  constexpr uint32t kHighIndex = 4097U;
  checker.check(Op.getSrc(1U).getRegisterType()
                  == RegisterType::kConst
                  && Op.getSrc(1U).getIndex()
                  == kHighIndex,
                "high constants");
}

void checkScalars(swvk::test::Checker& checker) {
  constexpr uint32t kFace = 1U;

  const Bytecode    Vs1(ShaderType::kVertex, 1U, 1U);
  const Bytecode    Vs2(ShaderType::kVertex, 2U, 0U);
  const ShaderInfo  Info1    = Parser(Vs1.reader()).getShaderInfo();
  const ShaderInfo  Info2    = Parser(Vs2.reader()).getShaderInfo();

  const auto        ParseSrc = [](RegisterType type, uint32t index) -> Operand {
    return parseOne(Bytecode(ShaderType::kVertex, 2U, 0U)
                      .add(OpCode::kMov,
                           {
                            makeDst(RegisterType::kTemp, 0U),
                            makeSrc(type, index, kReversed),
                           }))
      .getSrc(0U);
  };

  const Operand Address = ParseSrc(RegisterType::kAddr, 0U);
  checker.check(Address.isScalar(Info1) && !Address.isScalar(Info2), "address register");
  checker.check(
    Address.getSwizzle(Info1) == Swizzle(Component::kX) && Address.getSwizzle(Info2) == kReversed,
    "swizzle of a scalar");
  checker.check(ParseSrc(RegisterType::kMiscType, kFace).isScalar(Info2), "front face");
  checker.check(!ParseSrc(RegisterType::kMiscType, 0U).isScalar(Info2), "pixel position");
  checker.check(ParseSrc(RegisterType::kConstBool, 0U).isScalar(Info2), "bool constant");
  checker.check(ParseSrc(RegisterType::kRasterizerOut, 1U).isScalar(Info2), "fog");
  checker.check(!ParseSrc(RegisterType::kRasterizerOut, 0U).isScalar(Info2), "position");
}

void checkDeclarations(swvk::test::Checker& checker) {
  constexpr uint32t kTexCoord = 5U;
  constexpr float   kFloat    = -2.5F;
  constexpr int32t  kInt      = -7;

  const Instruction Input =
    parseOne(Bytecode(ShaderType::kPixel, kVersionMajor3, 0U)
               .add(OpCode::kDcl,
                    {
                     test::makeSemantic(SemanticUsage::kTexCoord, kTexCoord),
                     makeDst(RegisterType::kInput, 2U),
                    }));
  checker.check(Input && Input.hasDcl() && Input.hasDst() && Input.getSrcCount() == 0U,
                "input declaration");
  checker.check(Input.getDcl().getSemantic()
                  == Semantic{.usage = SemanticUsage::kTexCoord, .index = kTexCoord},
                "semantic");
  checker.check(Input.getDst().getIndex() == 2U, "input register");

  const Instruction Sampler = parseOne(Bytecode(ShaderType::kPixel, 2U, 0U)
                                         .add(OpCode::kDcl,
                                              {
                                               test::makeTextureType(TextureType::kTexture3D),
                                               makeDst(RegisterType::kSampler, 4U),
                                              }));
  checker.check(Sampler.getDcl().getTextureType() == TextureType::kTexture3D, "texture type");

  // The length of these is not stored
  const Instruction Def = parseOne(Bytecode(ShaderType::kPixel, 1U, 1U)
                                     .add(OpCode::kDef,
                                          {
                                           makeDst(RegisterType::kConst, 1U),
                                           test::bits(1.0F),
                                           test::bits(kFloat),
                                           0U,
                                           static_cast<uint32t>(kInt),
                                          }));
  checker.check(Def && Def.hasImm() && Def.getSrcCount() == 0U, "float constant");
  checker.check(Def.getImm().getImmediate<float>(1U) == kFloat, "float value");
  checker.check(Def.getImm().getImmediate<int32t>(3U) == kInt, "last component");

  const Instruction DefB = parseOne(Bytecode(ShaderType::kVertex, 2U, 0U)
                                      .add(OpCode::kDefB,
                                           {
                                            makeDst(RegisterType::kConstBool, 0U),
                                            1U,
                                           }));
  checker.check(DefB && DefB.getImm().getImmediate<uint32t>(0U) == 1U, "bool constant");
}

void checkRelativeAddressing(swvk::test::Checker& checker) {
  constexpr uint32t kIndex    = 12U;
  constexpr uint32t kRelative = token::kRelativeAddressing.set(0U, 1U);

  const uint32t     Src       = makeSrc(RegisterType::kConst, kIndex) | kRelative;
  const uint32t     Dst       = makeDst(RegisterType::kTemp, 0U);

  const auto        Parse     = [](uint32t address) -> Instruction {
    return parseOne(Bytecode(ShaderType::kVertex, 2U, 0U).add(OpCode::kMov, {Dst, Src, address}));
  };

  const Instruction Op = Parse(makeSrc(RegisterType::kAddr, 0U, Swizzle(Component::kZ)));
  checker.check(Op && Op.getSrc(0U).hasRelativeAddressing(), "relative addressing");
  checker.check(Op.getSrc(0U).getRelativeAddressingRegisterType()
                  == RegisterType::kAddr
                  && Op.getSrc(0U).getRelativeAddressingSwizzle().x()
                  == Component::kZ,
                "address register");
  checker.check(Parse(makeSrc(RegisterType::kLoop, 0U)).getSrc(0U).getIndex() == kIndex,
                "loop counter");

  checker.check(!Parse(makeSrc(RegisterType::kTemp, 0U)), "wrong address register");
  checker.check(!Parse(makeSrc(RegisterType::kAddr, 1U)), "wrong address register index");
  checker.check(!Parse(makeSrc(RegisterType::kAddr, 0U) | kRelative), "nested addressing");

  // Before 2.0, the address register is implied
  const Instruction Old =
    parseOne(Bytecode(ShaderType::kVertex, 1U, 1U).add(OpCode::kMov, {Dst, Src}));
  checker.check(Old
                  && Old.getSrc(0U).getRelativeAddressingRegisterType()
                  == RegisterType::kAddr
                  && Old.getSrc(0U).getRelativeAddressingSwizzle().x()
                  == Component::kX,
                "implied address register");

  const uint32t BadSrc = makeSrc(RegisterType::kTemp, 0U) | kRelative;
  checker.check(!parseOne(Bytecode(ShaderType::kVertex, 1U, 1U).add(OpCode::kMov, {Dst, BadSrc})),
                "temporary registers cannot be indexed");
}

void checkPredication(swvk::test::Checker& checker) {
  constexpr uint32t kPredicated = token::kOpPredicated.set(makeOp(OpCode::kMov), 1U);

  const auto        Parse       = [](uint32t predicate) -> Instruction {
    return parseOne(Bytecode(ShaderType::kPixel, kVersionMajor3, 0U)
                      .add(kPredicated,
                           {
                            makeDst(RegisterType::kTemp, 0U),
                            predicate,
                            makeSrc(RegisterType::kTemp, 1U),
                           }));
  };

  const Instruction Op =
    Parse(makeSrc(RegisterType::kPredicate, 0U, kReversed, OperandModifier::kNot));
  checker.check(Op && Op.isPredicated() && !Op.isCoissued(), "predicated instruction");
  checker.check(Op.getDst().isPredicated() && !Op.getSrc(0U).isPredicated(),
                "only the destination is predicated");
  checker.check(Op.getDst().getPredicateSwizzle() == kReversed, "predicate swizzle");
  checker.check(Op.getDst().getPredicateModifier() == OperandModifier::kNot, "predicate modifier");

  checker.check(!Parse(makeSrc(RegisterType::kTemp, 0U)), "wrong predicate register");
  checker.check(!Parse(makeSrc(RegisterType::kPredicate, 1U)), "wrong predicate index");
  checker.check(!Parse(makeSrc(RegisterType::kPredicate, 0U, kReversed, OperandModifier::kNeg)),
                "wrong predicate modifier");
  checker.check(!Parse(0U), "not a register");
}

void checkLayouts(swvk::test::Checker& checker) {
  const auto GetOperandCount = [](uint32t op, uint32t major, uint32t minor) -> usize {
    Bytecode code(ShaderType::kPixel, major, minor);
    code.add(op);
    util::ByteReader  reader = code.reader();
    const ShaderInfo  Info(reader);
    const Instruction Op(reader, Info);
    return Op.getLayout(Info).operands().size();
  };

  checker.check(GetOperandCount(makeOp(OpCode::kSinCos), 2U, 0U) == 4U, "sincos in 2.0");
  checker.check(GetOperandCount(makeOp(OpCode::kSinCos), kVersionMajor3, 0U) == 2U,
                "sincos in 3.0");
  checker.check(GetOperandCount(makeOp(OpCode::kTexLd), 1U, 3U) == 1U, "tex in 1.3");
  checker.check(GetOperandCount(makeOp(OpCode::kTexLd), 1U, 4U) == 2U, "texld in 1.4");
  checker.check(GetOperandCount(makeOp(OpCode::kTexLd), 2U, 0U) == 3U, "texld in 2.0");
  checker.check(GetOperandCount(makeOp(OpCode::kTexCrd), 1U, 1U) == 1U, "texcoord in 1.1");
  checker.check(GetOperandCount(makeOp(OpCode::kTexCrd), 1U, 4U) == 2U, "texcrd in 1.4");
  checker.check(GetOperandCount(makeOp(OpCode::kTexLdd), kVersionMajor3, 0U)
                  == InstructionLayout::kMaxOperands,
                "texldd");

  constexpr uint32t kUnknownOp = 50U;
  checker.check(GetOperandCount(kUnknownOp, 2U, 0U) == 0U, "unknown opcode");
  checker.check(
    str::format(parseOne(Bytecode(ShaderType::kPixel, 2U, 0U).add(kUnknownOp)).getOpCode())
      == "Opcode(50)",
    "name of an unknown opcode");
}

void checkAllLayouts(swvk::test::Checker& checker) {
  // One digit for each opcode, starting at the given one
  constexpr dakt::string_view kCountsFromNop = "0233432233333322234233333122001233422210120002222";
  constexpr dakt::string_view kCountsFromTexCrd = "213222222220322242222221434225331";

  const auto                  Check = [&checker](dakt::string_view counts, OpCode first) -> void {
    uint32t op = dakt::to_underlying(first);

    for (const char cCount : counts) {
      Bytecode code(ShaderType::kPixel, kVersionMajor3, 0U);
      code.add(op++);
      util::ByteReader  reader = code.reader();
      const ShaderInfo  Info(reader);
      const Instruction Op(reader, Info);
      checker.check(Op.getLayout(Info).operands().size() == static_cast<usize>(cCount - '0'),
                    "number of operands");
    }
  };

  Check(kCountsFromNop, OpCode::kNop);
  Check(kCountsFromTexCrd, OpCode::kTexCrd);
  Check("000", OpCode::kPhase);
}

void checkStream(swvk::test::Checker& checker) {
  constexpr dakt::string_view kComment = "comment";
  constexpr uint32t           kCoissue = token::kOpCoissued.set(makeOp(OpCode::kMov), 1U);

  Bytecode                    code(ShaderType::kPixel, 1U, 1U);
  code.addComment(kComment)
    .add(OpCode::kTexLd, {makeDst(RegisterType::kTexture, 1U)})
    .add(kCoissue, {makeDst(RegisterType::kTemp, 0U), makeSrc(RegisterType::kTexture, 1U)})
    .end();
  const usize Size = code.size();
  code.end(); // Not a part of the shader

  Parser            parser(code.reader());
  const Instruction Comment = parser.parseInstruction();
  checker.check(Comment
                  && Comment.getOpCode()
                  == OpCode::kComment
                  && Comment.getCommentData().size()
                  == kComment.size()
                  + 1U,
                "comment");
  checker.check(parser.parseInstruction().getDst().getRegisterType() == RegisterType::kTexture,
                "instruction after a comment");
  checker.check(parser.parseInstruction().isCoissued(), "coissued instruction");
  checker.check(static_cast<bool>(parser), "the end has not been reached");
  checker.check(parser.parseInstruction().getOpCode() == OpCode::kEnd && !parser, "end");
  checker.check(parser.getByteOffset() == Size, "size of the shader");

  Bytecode truncated(ShaderType::kPixel, 1U, 1U);
  truncated.add(OpCode::kMov, {makeDst(RegisterType::kTemp, 0U)});
  Parser truncatedParser(truncated.reader());
  checker.check(!truncatedParser.parseInstruction(), "missing operand");
  checker.check(!parseOne(Bytecode(ShaderType::kPixel, 1U, 1U)), "missing instruction");
}

void checkConstantTable(swvk::test::Checker& checker) {
  constexpr uint32t kMatrixIndex = 4U;

  // Sampler 0 is sorted in between the float constants
  const dakt::string  Data       = test::makeConstantTable({
   { .name = "matrix", .registerSet = 2U, .index = kMatrixIndex, .count = 4U},
   {  .name = "color", .registerSet = 2U,           .index = 0U, .count = 1U},
   {.name = "texture", .registerSet = 3U,           .index = 0U, .count = 2U},
  });

  Bytecode            code(ShaderType::kPixel, 2U, 0U);
  const Instruction   Comment = parseOne(code.addComment(Data));
  const ConstantTable Table(util::ByteReader(Comment.getCommentData()));

  checker.check(static_cast<bool>(Table) && Table.entries().size() == 3U, "entries");
  checker.check(Table.entries().back().name == "matrix", "entries are sorted");

  const auto GetName = [&Table](RegisterType type, uint32t index) -> dakt::string_view {
    const ConstantInfo* pInfo = Table.findConstantInfo(type, index);
    return pInfo != nullptr ? dakt::string_view(pInfo->name) : dakt::string_view();
  };

  checker.check(GetName(RegisterType::kConst, 0U) == "color", "float constant");
  checker.check(GetName(RegisterType::kConst, 1U).empty(), "no such constant");
  checker.check(GetName(RegisterType::kConst, kMatrixIndex + 3U) == "matrix", "last matrix row");
  checker.check(GetName(RegisterType::kConst, kMatrixIndex + 4U).empty(), "after the matrix");
  checker.check(GetName(RegisterType::kSampler, 1U) == "texture", "sampler");
  checker.check(GetName(RegisterType::kConstInt, 0U).empty(), "other register set");
  checker.check(GetName(RegisterType::kTemp, 0U).empty(), "not a constant");

  Bytecode          other(ShaderType::kPixel, 2U, 0U);
  const Instruction Unknown = parseOne(other.addComment(test::makeConstantTable(
    {
     {.name = "color", .registerSet = 2U, .index = 0U, .count = 1U}
  },
    "Other compiler")));
  checker.check(!ConstantTable(util::ByteReader(Unknown.getCommentData())), "unknown compiler");
}

auto run() -> int {
  swvk::test::Checker checker;

  checkVersion(checker);
  checkOperands(checker);
  checkScalars(checker);
  checkDeclarations(checker);
  checkRelativeAddressing(checker);
  checkPredication(checker);
  checkLayouts(checker);
  checkAllLayouts(checker);
  checkStream(checker);
  checkConstantTable(checker);

  return checker.exitCode();
}

} // namespace

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::dxbc_spv::sm3::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
