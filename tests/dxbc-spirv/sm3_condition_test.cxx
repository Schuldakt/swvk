/// @file sm3_condition_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks which branch the conditions of Direct3D 9 shaders take, above all negated ones
/// @version 0.1
/// @date 2026-12-26
///
/// Boolean registers and predicates can have the modifier "!". DXVK ignores it for "if", so all of
/// this is checked against what Microsoft's Direct3D 9 does and not against upstream.
/// tests/d3d9/condition_real_test.cxx draws with the same kinds of conditions.

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/legalize.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_convert.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv::sm3 {

namespace {

using test::bits;
using test::Bytecode;
using test::Converted;
using test::kVersionMajor3;
using test::makeDst;
using test::makeOp;
using test::makeSrc;
using util::Component;
using util::Swizzle;

/// Registers of float constants
using Registers            = dakt::set<uint32t>;

constexpr uint32t kR0      = makeDst(RegisterType::kTemp, 0U);
constexpr uint32t kSrc0    = makeSrc(RegisterType::kTemp, 0U);

/// Comparison of an instruction
constexpr uint32t kGreater = 1U;

/// Constant that the shaders with predicates define: 1 in the components X and Z, 0 in the others
constexpr uint32t kPattern = 10U;
/// Constant with one half in all components
constexpr uint32t kHalf    = 11U;

/// @returns A boolean constant as an operand
constexpr auto boolean(uint32t index, bool negated) -> uint32t {
  return makeSrc(RegisterType::kConstBool,
                 index,
                 Swizzle::identity(),
                 negated ? OperandModifier::kNot : OperandModifier::kNone);
}

/// @returns A component of the predicate register as an operand
constexpr auto predicate(Component component, bool negated) -> uint32t {
  return makeSrc(RegisterType::kPredicate,
                 0U,
                 Swizzle(component),
                 negated ? OperandModifier::kNot : OperandModifier::kNone);
}

/// @brief Copies a float constant to r0
void select(Bytecode& code, uint32t index) {
  code.add(OpCode::kMov, {kR0, makeSrc(RegisterType::kConst, index)});
}

/// @brief Sets the predicate to true, false, true, false
void setPredicate(Bytecode& code) {
  constexpr uint32t kOne  = bits(1.0F);
  constexpr uint32t kZero = bits(0.0F);
  constexpr uint32t kMid  = bits(0.5F);

  code.add(OpCode::kDef, {makeDst(RegisterType::kConst, kPattern), kOne, kZero, kOne, kZero})
    .add(OpCode::kDef, {makeDst(RegisterType::kConst, kHalf), kMid, kMid, kMid, kMid})
    .add(makeOp(OpCode::kSetP, kGreater),
         {makeDst(RegisterType::kPredicate, 0U),
          makeSrc(RegisterType::kConst, kPattern),
          makeSrc(RegisterType::kConst, kHalf)});
}

/// @returns Pixel shader 3.0 that copies r0 to the color output after some instructions
template <typename Proc> auto makePixelShader(const Proc& addInstructions) -> Bytecode {
  Bytecode code(ShaderType::kPixel, kVersionMajor3, 0U);
  addInstructions(code);
  code.add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 0U), kSrc0}).end();
  return code;
}

/// @returns The conditions of all branches that belong to instructions of the shader, in order
auto findConditions(const ir::Builder& builder) -> dakt::vector<ir::Op> {
  dakt::vector<ir::Op> conditions;

  for (const ir::Op& op : builder.getCode()) {
    if (op.getOpCode() != ir::OpCode::kScopedIf) {
      continue;
    }

    // The shader also has a function for the alpha test
    const ir::Op& condition = builder.getOpForOperand(op, 1U);
    const ir::Op& source    = condition.getOpCode() == ir::OpCode::kBNot
                                ? builder.getOpForOperand(condition, 0U)
                                : condition;

    if (source.getOpCode()
        == ir::OpCode::kInputLoad
        || source.getOpCode()
        == ir::OpCode::kTmpLoad) {
      conditions.push_back(condition);
    }
  }

  return conditions;
}

/// @returns The float constants that the shader still reads when it is legalized
///
/// If the shader defines what its conditions depend on, these are the ones of the branches taken.
auto findUsedConstants(const Bytecode& code) -> Registers {
  ir::Builder builder;
  Registers   used;

  if (!Converter(code.reader(), {}).convertShader(builder)) {
    return used;
  }

  ir::legalizeIr(builder, {});

  for (const ir::Op& op : builder.getCode()) {
    if (op.getOpCode() != ir::OpCode::kInputLoad) {
      continue;
    }

    const ir::Op& input   = builder.getOpForOperand(op, 0U);
    const ir::Op& address = builder.getOpForOperand(op, 1U);

    if (input.getOpCode()
        == ir::OpCode::kDclInputBuiltIn
        && input.getOperand(1U).as<ir::BuiltIn>()
        == ir::BuiltIn::kLegacyConstFloat
        && address.isConstant()) {
      used.insert(address.getOperand(0U).as<uint32t>());
    }
  }

  return used;
}

auto name(const char* text, bool negated, bool value) -> dakt::string {
  return dakt::string(text) + (negated ? ", negated" : "") + (value ? ", true" : ", false");
}

/// @brief Looks at the instructions for conditions whose value is not known
void checkInstructions(swvk::test::Checker& checker) {
  using Add = void                                       (*)(Bytecode& code, bool negated);

  constexpr dakt::array<dakt::pair<const char*, Add>, 4> kShaders = {
   {
    {"if b0",
     [](Bytecode& code, bool negated) -> void {
       code.add(OpCode::kIf, {boolean(0U, negated)});
       select(code, 0U);
       code.add(OpCode::kEndIf);
     }},
    {"if p0.y",
     [](Bytecode& code, bool negated) -> void {
       setPredicate(code);
       code.add(OpCode::kIf, {predicate(Component::kY, negated)});
       select(code, 0U);
       code.add(OpCode::kEndIf);
     }},
    {"breakp p0.y",
     [](Bytecode& code, bool negated) -> void {
       setPredicate(code);
       code.add(OpCode::kRep, {makeSrc(RegisterType::kConstInt, 0U)})
         .add(OpCode::kBreakP, {predicate(Component::kY, negated)})
         .add(OpCode::kEndRep);
     }},
    {"else",
     [](Bytecode& code, bool negated) -> void {
       code.add(OpCode::kIf, {boolean(3U, negated)});
       select(code, 0U);
       code.add(OpCode::kElse);
       select(code, 1U);
       code.add(OpCode::kEndIf);
     }},
    }
  };

  for (const auto& [szName, pAdd] : kShaders) {
    for (const bool bNegated : {false, true}) {
      const Converted Shader(
        makePixelShader([&](Bytecode& code) -> void { pAdd(code, bNegated); }));
      const auto Conditions = findConditions(Shader.builder());
      const auto Name       = name(szName, bNegated, true);

      checker.check(Shader && Conditions.size() == 1U, "one condition: " + Name);
      checker.check(Conditions.size()
                      == 1U
                      && (Conditions.front().getOpCode() == ir::OpCode::kBNot)
                      == bNegated,
                    "a negation only if there is a modifier: " + Name);
      checker.check(
        Conditions.size() == 1U && Conditions.front().getType() == ir::Type(ir::ScalarType::kBool),
        "the condition is a boolean: " + Name);
    }
  }
}

/// @brief One condition with both values
void checkBranches(swvk::test::Checker& checker) {
  for (const bool bNegated : {false, true}) {
    for (const bool bValue : {false, true}) {
      const uint32t  Definition = bValue ? 1U : 0U;
      const uint32t  Taken      = bNegated != bValue ? 0U : 1U;

      const Bytecode Else       = makePixelShader([=](Bytecode& code) -> void {
        code.add(OpCode::kDefB, {makeDst(RegisterType::kConstBool, 0U), Definition})
          .add(OpCode::kIf, {boolean(0U, bNegated)});
        select(code, 0U);
        code.add(OpCode::kElse);
        select(code, 1U);
        code.add(OpCode::kEndIf);
      });
      checker.check(findUsedConstants(Else) == Registers{Taken},
                    name("if with else", bNegated, bValue));

      const Bytecode Single = makePixelShader([=](Bytecode& code) -> void {
        code.add(OpCode::kDefB, {makeDst(RegisterType::kConstBool, 0U), Definition});
        select(code, 1U);
        code.add(OpCode::kIf, {boolean(0U, bNegated)});
        select(code, 0U);
        code.add(OpCode::kEndIf);
      });
      checker.check(findUsedConstants(Single) == Registers{Taken},
                    name("if without else", bNegated, bValue));

      const Component Selected   = bValue ? Component::kZ : Component::kW;
      const Bytecode  Predicated = makePixelShader([=](Bytecode& code) -> void {
        setPredicate(code);
        code.add(OpCode::kIf, {predicate(Selected, bNegated)});
        select(code, 0U);
        code.add(OpCode::kElse);
        select(code, 1U);
        code.add(OpCode::kEndIf);
      });
      checker.check(findUsedConstants(Predicated) == Registers{Taken},
                    name("if with a predicate", bNegated, bValue));
    }
  }
}

/// @brief Conditions within both branches of another one, with every combination of values and
///        modifiers
void checkNested(swvk::test::Checker& checker) {
  constexpr uint32t kCombinations = 16U;
  uint32t           correct       = 0U;

  for (uint32t i = 0U; i < kCombinations; i++) {
    const bool     bOuter        = (i & 1U) != 0U;
    const bool     bInner        = (i & 2U) != 0U;
    const bool     bOuterNegated = (i & 4U) != 0U;
    const bool     bInnerNegated = (i >> 3U) != 0U;

    const Bytecode Code          = makePixelShader([=](Bytecode& code) -> void {
      code.add(OpCode::kDefB, {makeDst(RegisterType::kConstBool, 0U), bOuter ? 1U : 0U})
        .add(OpCode::kDefB, {makeDst(RegisterType::kConstBool, 1U), bInner ? 1U : 0U})
        .add(OpCode::kIf, {boolean(0U, bOuterNegated)})
        .add(OpCode::kIf, {boolean(1U, bInnerNegated)});
      select(code, 0U);
      code.add(OpCode::kElse);
      select(code, 1U);
      code.add(OpCode::kEndIf).add(OpCode::kElse).add(OpCode::kIf, {boolean(1U, bInnerNegated)});
      select(code, 2U);
      code.add(OpCode::kElse);
      select(code, 3U);
      code.add(OpCode::kEndIf).add(OpCode::kEndIf);
    });

    const uint32t  Expected =
      (bOuter != bOuterNegated ? 0U : 2U) + (bInner != bInnerNegated ? 0U : 1U);
    correct += findUsedConstants(Code) == Registers{Expected} ? 1U : 0U;
  }

  checker.check(correct == kCombinations, "nested conditions");
}

/// @brief A subroutine that is called depending on a condition
void checkCall(swvk::test::Checker& checker) {
  for (const bool bNegated : {false, true}) {
    Bytecode code(ShaderType::kPixel, kVersionMajor3, 0U);
    code.add(OpCode::kCallNz, {makeSrc(RegisterType::kLabel, 0U), boolean(0U, bNegated)})
      .add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 0U), kSrc0})
      .add(OpCode::kRet)
      .add(OpCode::kLabel, {makeDst(RegisterType::kLabel, 0U)})
      .add(OpCode::kMov, {kR0, makeSrc(RegisterType::kConst, 0U)})
      .add(OpCode::kRet)
      .end();

    const Converted Shader(code);
    const auto      Conditions = findConditions(Shader.builder());
    checker.check(Shader
                    && Conditions.size()
                    == 1U
                    && (Conditions.front().getOpCode() == ir::OpCode::kBNot)
                    == bNegated,
                  name("callnz", bNegated, true));
  }
}

/// @brief Modifiers that Direct3D does not allow for a condition
void checkInvalid(swvk::test::Checker& checker) {
  constexpr uint32t kNegative =
    makeSrc(RegisterType::kConstBool, 0U, Swizzle::identity(), OperandModifier::kNeg);

  checker.check(!Converted(makePixelShader([](Bytecode& code) -> void {
    code.add(OpCode::kIf, {kNegative}).add(OpCode::kEndIf);
  })),
                "a boolean has no sign");
}

/// @brief The predicate of texkill applies to each component
void checkPredicatedKill(swvk::test::Checker& checker) {
  constexpr uint32t kPredicated = token::kOpPredicated.set(makeOp(OpCode::kTexKill), 1U);

  const auto        HasDemote   = [](Swizzle swizzle, bool negated, util::WriteMask mask) -> bool {
    const Bytecode Code = makePixelShader([=](Bytecode& code) -> void {
      setPredicate(code);
      code
        .add(OpCode::kDef,
             {makeDst(RegisterType::kConst, 0U), bits(1.0F), bits(-1.0F), bits(1.0F), bits(1.0F)})
        .add(OpCode::kMov, {kR0, makeSrc(RegisterType::kConst, 0U)})
        .add(kPredicated,
             {makeDst(RegisterType::kTemp, 0U, mask),
              makeSrc(RegisterType::kPredicate,
                      0U,
                      swizzle,
                      negated ? OperandModifier::kNot : OperandModifier::kNone)});
    });

    ir::Builder    builder;

    if (!Converter(Code.reader(), {}).convertShader(builder)) {
      return false;
    }

    // One more discards pixels that fail the alpha test
    ir::legalizeIr(builder, {});
    return dakt::ranges::count(builder, ir::OpCode::kDemote, &ir::Op::getOpCode) == 2;
  };

  constexpr util::WriteMask kAll = util::ComponentBit::kAll;
  constexpr util::WriteMask kY   = util::ComponentBit::kY;

  // Only Y is negative, for which the predicate is false
  checker.check(!HasDemote(Swizzle::identity(), false, kY), "texkill, predicate is false");
  checker.check(HasDemote(Swizzle::identity(), true, kAll), "texkill, negated predicate");
  checker.check(HasDemote(Swizzle(Component::kX), false, kAll), "texkill, replicated predicate");
  checker.check(!HasDemote(Swizzle(Component::kX), true, kAll), "texkill, both");
  checker.check(HasDemote(Swizzle::identity(), true, kY), "texkill, one component");
}

auto run() -> int {
  swvk::test::Checker checker;

  checkInstructions(checker);
  checkBranches(checker);
  checkNested(checker);
  checkCall(checker);
  checkInvalid(checker);
  checkPredicatedKill(checker);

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
