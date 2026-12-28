/// @file lower_consume.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Lowers ConsumeAs instructions to casts and conversions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cassert>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/lower_consume.hxx>
#include <dxbc-spirv/ir/utils.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// @returns Opcode that converts between two sizes of the same kind of type
auto resizeOpCode(BasicType type) -> OpCode {
  return type.isFloatType() ? OpCode::kConvertFtoF : OpCode::kConvertItoI;
}

} // namespace

void LowerConsumePass::lowerConsume() {
  auto iter = m_builder->getCode().first;

  while (iter != m_builder->end()) {
    if (iter->getOpCode() == OpCode::kConsumeAs) {
      iter = handleConsume(iter);
    } else {
      ++iter;
    }
  }

  // This may result in redundant bitcasts being generated
  resolveCastChains();
}

auto LowerConsumePass::resolveCastChains() -> bool {
  auto iter     = m_builder->getCode().first;
  bool feedback = false;

  while (iter != m_builder->end()) {
    if (iter->getOpCode() == OpCode::kConsumeAs || iter->getOpCode() == OpCode::kCast) {
      const auto [bProgress, Next]  = handleCastChain(iter);
      feedback                     |= bProgress;
      iter                          = Next;
    } else {
      ++iter;
    }
  }

  return feedback;
}

auto LowerConsumePass::resolveCastChain(SsaDef def) -> dakt::pair<bool, SsaDef> {
  const auto [bProgress, Next] = handleCastChain(m_builder->iter(def));
  return {bProgress, Next->getDef()};
}

void LowerConsumePass::runLowerConsumePass(Builder& builder) {
  LowerConsumePass(builder).lowerConsume();
}

auto LowerConsumePass::runResolveCastChainsPass(Builder& builder) -> bool {
  return LowerConsumePass(builder).resolveCastChains();
}

auto LowerConsumePass::handleCastChain(Builder::Iterator op)
  -> dakt::pair<bool, Builder::Iterator> {
  const Op& value = m_builder->getOpForOperand(*op, 0U);

  // If the consumed value is already in the correct type, use
  // it directly and remove the cast instruction
  if (value.getType() == op->getType()) {
    return {true, m_builder->iter(m_builder->rewriteDef(op->getDef(), value.getDef()))};
  }

  // If the argument is another cast, use its operand instead, and
  // remove the source instruction if it goes unused
  if (value.getOpCode() == op->getOpCode()) {
    m_builder->rewriteOp(op->getDef(),
                         Op(op->getOpCode(), op->getType()).addOperand(value.getOperand(0U)));
    removeIfUnused(*m_builder, value.getDef());

    // Same iterator, we might merge more
    return {true, op};
  }

  // Promote constant and undef right away
  if (value.isUndef()) {
    const SsaDef Undef = m_builder->makeUndef(op->getType());
    return {true, m_builder->iter(m_builder->rewriteDef(op->getDef(), Undef))};
  }

  if (value.isConstant() && op->getType().isBasicType()) {
    const BasicType DstType = op->getType().getBaseType(0U);
    const SsaDef    Constant =
      m_builder->add(op->getOpCode() == OpCode::kConsumeAs ? consumeConstant(value, DstType)
                                                           : castConstant(value, DstType));

    return {true, m_builder->iter(m_builder->rewriteDef(op->getDef(), Constant))};
  }

  return {false, ++op};
}

auto LowerConsumePass::handleConsume(Builder::Iterator op) -> Builder::Iterator {
  assert(op->getType().isBasicType());

  const auto [bRemoved, Next] = removeIfUnused(*m_builder, op->getDef());

  if (bRemoved) {
    return m_builder->iter(Next);
  }

  const Op&       value   = m_builder->getOpForOperand(*op, 0U);

  const BasicType SrcType = value.getType().getBaseType(0U);
  const BasicType DstType = op->getType().getBaseType(0U);

  if (value.isUndef() && SrcType != DstType) {
    // Promote constant and undef right away
    const SsaDef Undef = m_builder->makeUndef(op->getType());
    return m_builder->iter(m_builder->rewriteDef(op->getDef(), Undef));
  }

  if (value.isConstant() && SrcType != DstType) {
    const SsaDef Constant = m_builder->add(consumeConstant(value, DstType));
    return m_builder->iter(m_builder->rewriteDef(op->getDef(), Constant));
  }

  // If one plain cast or conversion is enough, it can replace the instruction
  const bool bSameKind = (SrcType.isFloatType() && DstType.isFloatType())
                         || (SrcType.isIntType() && DstType.isIntType());

  if (SrcType != DstType && (bSameKind || SrcType.byteSize() == DstType.byteSize())) {
    const OpCode Code =
      SrcType.byteSize() == DstType.byteSize() ? OpCode::kCast : resizeOpCode(SrcType);
    m_builder->rewriteOp(op->getDef(), Op(Code, Type(DstType)).addOperand(value.getDef()));
    return ++op;
  }

  const SsaDef Result = convertValue(op->getDef(), value.getDef(), SrcType, DstType);
  return m_builder->iter(m_builder->rewriteDef(op->getDef(), Result));
}

auto LowerConsumePass::convertValue(SsaDef ref, SsaDef value, BasicType srcType, BasicType dstType)
  -> SsaDef {
  // Redundant consume
  if (srcType == dstType) {
    return value;
  }

  // Normalize types to 32-bit first and then perform appropriate conversions
  const BasicType SrcNormalized = normalizeTypeForConsume(srcType);
  const BasicType DstNormalized = normalizeTypeForConsume(dstType);

  if (srcType != SrcNormalized) {
    value =
      m_builder->addBefore(ref, Op(resizeOpCode(srcType), Type(SrcNormalized)).addOperand(value));
  }

  value = m_builder->addBefore(ref, Op::makeCast(Type(DstNormalized), value));

  if (dstType != DstNormalized) {
    value = m_builder->addBefore(ref, Op(resizeOpCode(dstType), Type(dstType)).addOperand(value));
  }

  return value;
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
