/// @file arithmetic_fold.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Evaluates arithmetic instructions with constant operands
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_context.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/util/bit.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// Shift amounts and bit field positions wrap at 32 bits regardless of the type, as in Direct3D
constexpr uint32t kShiftMask = bit::kBitsPerDword - 1U;

/// @brief One component of all operands of an instruction
class Component {
  public:
    Component(const ArithmeticContext& ctx, const Op& op, uint32t index) noexcept
        : m_ctx(&ctx)
        , m_op(&op)
        , m_index(index) {}

    [[nodiscard]] auto asBool(uint32t operand) const -> bool {
      return constant(operand).getOperand(m_index).as<bool>();
    }

    [[nodiscard]] auto asUint(uint32t operand) const -> uint64t {
      return getConstantAsUint(constant(operand), m_index);
    }

    [[nodiscard]] auto asSint(uint32t operand) const -> int64t {
      return getConstantAsSint(constant(operand), m_index);
    }

    [[nodiscard]] auto asFloat(uint32t operand) const -> double {
      return getConstantAsFloat(constant(operand), m_index);
    }

    /// @returns Shift amount, or offset or size of a bit field
    [[nodiscard]] auto asShift(uint32t operand) const -> uint32t {
      return static_cast<uint32t>(asUint(operand)) & kShiftMask;
    }

    /// @returns Bits as they are stored
    [[nodiscard]] auto raw(uint32t operand) const -> uint64t {
      return constant(operand).getOperand(m_index).as<uint64t>();
    }

  private:
    const ArithmeticContext* m_ctx = nullptr;
    const Op*                m_op  = nullptr;
    uint32t                  m_index;

    [[nodiscard]] auto       constant(uint32t operand) const -> const Op& {
      return m_ctx->operand(*m_op, operand);
    }
};

auto extractSigned(uint64t base, uint32t offset, uint32t count) -> uint64t {
  const uint64t Value = util::bextract(base, offset, count);
  const uint64t Sign  = count != 0U ? Value & (uint64t{1U} << (count - 1U)) : 0U;
  return Value | (0U - Sign);
}

auto shiftRightSigned(int64t value, uint32t count) -> uint64t {
  // Sign-extends 32-bit values again. This is also done for 64-bit ones, where it can be wrong.
  constexpr uint64t kSignBit = uint64t{1U} << (bit::kBitsPerDword - 1U);

  const auto        Shifted  = static_cast<uint64t>(value >> count);
  const uint64t     Sign     = Shifted & (kSignBit >> count);
  return Shifted | (0U - Sign);
}

/// @returns The result as an integer of any size. Bits that the type does not have are ignored.
auto evaluateInteger(OpCode opCode, const Component& args) -> uint64t {
  constexpr uint64t kDivisionByZero = ~uint64t{0U};

  switch (opCode) {
    case OpCode::kIAnd: return args.asUint(0U) & args.asUint(1U);
    case OpCode::kIOr : return args.asUint(0U) | args.asUint(1U);
    case OpCode::kIXor: return args.asUint(0U) ^ args.asUint(1U);
    case OpCode::kINot: return ~args.asUint(0U);

    case OpCode::kIBitInsert:
      return util::binsert(args.asUint(0U), args.asUint(1U), args.asShift(2U), args.asShift(3U));

    case OpCode::kUBitExtract:
      return util::bextract(args.asUint(0U), args.asShift(1U), args.asShift(2U));

    case OpCode::kSBitExtract:
      return extractSigned(args.asUint(0U), args.asShift(1U), args.asShift(2U));

    case OpCode::kIShl: return args.asUint(0U) << args.asShift(1U);
    case OpCode::kSShr: return shiftRightSigned(args.asSint(0U), args.asShift(1U));
    case OpCode::kUShr: return args.asUint(0U) >> args.asShift(1U);

    // Computed as unsigned integers, so that an overflow wraps around
    case OpCode::kIAdd: return args.asUint(0U) + args.asUint(1U);
    case OpCode::kISub: return args.asUint(0U) - args.asUint(1U);
    case OpCode::kIMul: return args.asUint(0U) * args.asUint(1U);
    case OpCode::kINeg: return 0U - args.asUint(0U);

    case OpCode::kIAbs: return args.asSint(0U) < 0 ? 0U - args.asUint(0U) : args.asUint(0U);

    case OpCode::kUDiv:
      return args.asUint(1U) != 0U ? args.asUint(0U) / args.asUint(1U) : kDivisionByZero;

    case OpCode::kUMod:
      return args.asUint(1U) != 0U ? args.asUint(0U) % args.asUint(1U) : kDivisionByZero;

    case OpCode::kSMin: return static_cast<uint64t>(dakt::min(args.asSint(0U), args.asSint(1U)));
    case OpCode::kSMax: return static_cast<uint64t>(dakt::max(args.asSint(0U), args.asSint(1U)));

    case OpCode::kSClamp:
      return static_cast<uint64t>(
        dakt::min(dakt::max(args.asSint(0U), args.asSint(1U)), args.asSint(2U)));

    case OpCode::kUMin: return dakt::min(args.asUint(0U), args.asUint(1U));
    case OpCode::kUMax: return dakt::max(args.asUint(0U), args.asUint(1U));

    case OpCode::kUClamp:
      return dakt::min(dakt::max(args.asUint(0U), args.asUint(1U)), args.asUint(2U));

    default: break;
  }

  assert(false);
  return 0U;
}

auto evaluateArithmetic(OpCode opCode, ScalarType type, const Component& args) -> Operand {
  if (opCode != OpCode::kFNeg && opCode != OpCode::kFAbs) {
    return makeLiteral(type, evaluateInteger(opCode, args));
  }

  assert(bitWidth(type) != 0U);

  // Only change the sign, so that the bits of a NaN are preserved
  const uint64t SignBit = uint64t{1U} << (bitWidth(type) - 1U);
  return Operand(opCode == OpCode::kFNeg ? args.raw(0U) ^ SignBit : args.raw(0U) & ~SignBit);
}

/// @returns Result of a boolean instruction or a comparison
auto evaluateCondition(OpCode opCode, const Component& args) -> bool {
  switch (opCode) {
    case OpCode::kBAnd  : return args.asBool(0U) && args.asBool(1U);
    case OpCode::kBOr   : return args.asBool(0U) || args.asBool(1U);
    case OpCode::kBEq   : return args.asBool(0U) == args.asBool(1U);
    case OpCode::kBNe   : return args.asBool(0U) != args.asBool(1U);
    case OpCode::kBNot  : return !args.asBool(0U);

    // A comparison with NaN is false, except for inequality
    case OpCode::kFEq   : return args.asFloat(0U) == args.asFloat(1U);
    case OpCode::kFNe   : return args.asFloat(0U) != args.asFloat(1U);
    case OpCode::kFLt   : return args.asFloat(0U) < args.asFloat(1U);
    case OpCode::kFLe   : return args.asFloat(0U) <= args.asFloat(1U);
    case OpCode::kFGt   : return args.asFloat(0U) > args.asFloat(1U);
    case OpCode::kFGe   : return args.asFloat(0U) >= args.asFloat(1U);
    case OpCode::kFIsNan: return dakt::isnan(args.asFloat(0U));

    case OpCode::kIEq   : return args.asUint(0U) == args.asUint(1U);
    case OpCode::kINe   : return args.asUint(0U) != args.asUint(1U);
    case OpCode::kSLt   : return args.asSint(0U) < args.asSint(1U);
    case OpCode::kSLe   : return args.asSint(0U) <= args.asSint(1U);
    case OpCode::kSGt   : return args.asSint(0U) > args.asSint(1U);
    case OpCode::kSGe   : return args.asSint(0U) >= args.asSint(1U);
    case OpCode::kULt   : return args.asUint(0U) < args.asUint(1U);
    case OpCode::kULe   : return args.asUint(0U) <= args.asUint(1U);
    case OpCode::kUGt   : return args.asUint(0U) > args.asUint(1U);
    case OpCode::kUGe   : return args.asUint(0U) >= args.asUint(1U);

    default             : break;
  }

  assert(false);
  return false;
}

/// @brief Replaces an instruction with a constant if all its operands are constants
/// @param isCondition Whether the result is a boolean
auto foldComponents(ArithmeticContext& ctx, const Op& op, bool isCondition) -> ArithmeticProgress {
  if (!ctx.allOperandsConstant(op)) {
    return {};
  }

  const BasicType ResultType = op.getType().getBaseType(0U);
  Op              constant(OpCode::kConstant, op.getType());

  for (uint32t i = 0U; i < ResultType.getVectorSize(); i++) {
    const Component Args(ctx, op, i);

    constant.addOperand(isCondition
                          ? Operand(evaluateCondition(op.getOpCode(), Args))
                          : evaluateArithmetic(op.getOpCode(), ResultType.getBaseType(), Args));
  }

  return ctx.replace(op, ctx.builder().add(dakt::move(constant)));
}

auto foldSelect(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& condition = ctx.operand(op, 0U);

  if (!condition.isConstant()) {
    return {};
  }

  const bool bCondition = condition.getOperand(0U).as<bool>();
  return ctx.replace(op, op.getOperand(bCondition ? 1U : 2U).as<SsaDef>());
}

} // namespace

auto foldConstants(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  switch (op.getOpCode()) {
    case OpCode::kFAbs:
    case OpCode::kFNeg:
    case OpCode::kIAnd:
    case OpCode::kIOr:
    case OpCode::kIXor:
    case OpCode::kINot:
    case OpCode::kIBitInsert:
    case OpCode::kUBitExtract:
    case OpCode::kSBitExtract:
    case OpCode::kIShl:
    case OpCode::kSShr:
    case OpCode::kUShr:
    case OpCode::kIAdd:
    case OpCode::kISub:
    case OpCode::kIAbs:
    case OpCode::kINeg:
    case OpCode::kIMul:
    case OpCode::kUDiv:
    case OpCode::kUMod:
    case OpCode::kSMin:
    case OpCode::kSMax:
    case OpCode::kSClamp:
    case OpCode::kUMin:
    case OpCode::kUMax:
    case OpCode::kUClamp     : return foldComponents(ctx, op, false);

    case OpCode::kBAnd       :
    case OpCode::kBOr        :
    case OpCode::kBEq        :
    case OpCode::kBNe        :
    case OpCode::kBNot       :
    case OpCode::kFEq        :
    case OpCode::kFNe        :
    case OpCode::kFLt        :
    case OpCode::kFLe        :
    case OpCode::kFGt        :
    case OpCode::kFGe        :
    case OpCode::kFIsNan     :
    case OpCode::kIEq        :
    case OpCode::kINe        :
    case OpCode::kSLt        :
    case OpCode::kSLe        :
    case OpCode::kSGt        :
    case OpCode::kSGe        :
    case OpCode::kULt        :
    case OpCode::kULe        :
    case OpCode::kUGt        :
    case OpCode::kUGe        : return foldComponents(ctx, op, true);

    case OpCode::kSelect     : return foldSelect(ctx, op);

    default                  : return {};
  }
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
