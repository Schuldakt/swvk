/// @file eval.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Evaluates instructions that must be resolved at compile time
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/eval.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

auto hasOperand(const Op& op, Operand operand) -> bool {
  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    if (op.getOperand(i) == operand) {
      return true;
    }
  }

  return false;
}

} // namespace

EvalCompileTimePass::EvalCompileTimePass(Builder& builder)
    : m_builder(&builder) {
}

auto EvalCompileTimePass::run(bool positiveOnly) -> bool {
  bool feedback = false;
  auto iter     = m_builder->getCode().first;

  while (iter != m_builder->end()) {
    if (iter->getOpCode() != OpCode::kEvalIsSame) {
      ++iter;
      continue;
    }

    const bool bValue = evalIsSame(*iter);

    if (bValue || !positiveOnly) {
      iter =
        m_builder->iter(m_builder->rewriteDef(iter->getDef(), m_builder->makeConstant(bValue)));
      feedback = true;
    } else {
      ++iter;
    }
  }

  return feedback;
}

auto EvalCompileTimePass::runPass(Builder& builder, bool positiveOnly) -> bool {
  return EvalCompileTimePass(builder).run(positiveOnly);
}

auto EvalCompileTimePass::evalIsSame(const Op& op) -> bool {
  // Even if we can't fully evaluate yet, at least deduplicate the operands.
  Op newOp = Op::makeEvalIsSame(Type(ScalarType::kBool));

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    if (!hasOperand(newOp, op.getOperand(i))) {
      newOp.addOperand(op.getOperand(i));
    }
  }

  if (newOp.getOperandCount() < 2U) {
    return true;
  }

  m_builder->rewriteOp(op.getDef(), dakt::move(newOp));
  return false;
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
