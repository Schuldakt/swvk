/// @file sm3_disasm_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the text form of Direct3D 9 shader instructions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <initializer_list>
#include <string>
#include <string_view>

#include <dxbc-spirv/sm3/disasm.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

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

/// @returns Text of an instruction of pixel shader 3.0
auto print(uint32t op, dakt::initializer_list<uint32t> operands) -> dakt::string {
  Bytecode code(ShaderType::kPixel, kVersionMajor3, 0U);
  code.add(op, operands);
  const dakt::string Table = test::makeConstantTable({
   {.name = "color", .registerSet = 2U, .index = 3U, .count = 2U}
  });
  Bytecode           comment(ShaderType::kPixel, kVersionMajor3, 0U);
  comment.addComment(Table);

  Parser            parser(code.reader());
  Parser            commentParser(comment.reader());
  const Instruction Comment = commentParser.parseInstruction();
  const auto        Info    = parser.getShaderInfo();
  return disassembleOp(
    parser.parseInstruction(), Info, ConstantTable(util::ByteReader(Comment.getCommentData())));
}

void checkInstructions(swvk::test::Checker& checker) {
  constexpr uint32t kLarge = 0x100000U;
  const uint32t     R0     = makeDst(RegisterType::kTemp, 0U);

  checker.check(
    print(makeOp(OpCode::kAdd),
          {
           token::kSaturate.set(makeDst(RegisterType::kTemp, 0U, ComponentBit::kY), 1U),
           makeSrc(RegisterType::kConst, 4U, Swizzle(Component::kW)),
           makeSrc(RegisterType::kInput, 1U, Swizzle::identity(), OperandModifier::kNeg),
          })
      == "  add_sat r0.y, c4_color[1].w, -v1",
    "operands");
  checker.check(print(makeOp(OpCode::kDcl),
                      {
                       test::makeTextureType(TextureType::kTexture3D),
                       makeDst(RegisterType::kSampler, 1U),
                      })
                  == "  dcl_3d s1",
                "sampler declaration");
  checker.check(
    print(makeOp(OpCode::kDefI), {makeDst(RegisterType::kConstInt, 0U), 1U, ~0U, 0U, kLarge})
      == "  defi i0, (1, -1, 0, 0x00100000)",
    "integer constant");
  checker.check(print(token::kOpPredicated.set(makeOp(OpCode::kMov), 1U),
                      {R0, makeSrc(RegisterType::kPredicate, 0U), makeSrc(RegisterType::kTemp, 1U)})
                  == "  (p0) mov r0, r1",
                "predicate");
  checker.check(print(makeOp(OpCode::kIfC, 1U),
                      {makeSrc(RegisterType::kTemp, 0U), makeSrc(RegisterType::kTemp, 1U)})
                  == "  if_gt r0, r1",
                "comparison");
}

auto run() -> int {
  swvk::test::Checker checker;

  checkInstructions(checker);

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
