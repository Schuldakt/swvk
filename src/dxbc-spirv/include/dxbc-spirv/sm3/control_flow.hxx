/// @file control_flow.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Keeps track of nested control flow while a shader is converted
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_SM3_CONTROL_FLOW_HXX
#define SWVK_DXBC_SPIRV_SM3_CONTROL_FLOW_HXX

#include <core/config>

#include <cassert>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

/// @brief Sets the reference from the start of a scoped construct to its end
/// @param construct The @c ScopedIf, @c ScopedLoop or @c ScopedSwitch instruction
inline void linkScopeEnd(ir::Builder& builder, ir::SsaDef construct, ir::SsaDef end) {
  ir::Op op = builder.getOp(construct);
  op.setOperand(0U, end);
  builder.rewriteOp(construct, dakt::move(op));
}

/// @brief Ends a @c ScopedIf
inline void endScopedIf(ir::Builder& builder, ir::SsaDef construct) {
  linkScopeEnd(builder, construct, builder.add(ir::Op::makeScopedEndIf(construct)));
}

/// @brief Ends a @c ScopedLoop
inline void endScopedLoop(ir::Builder& builder, ir::SsaDef construct) {
  linkScopeEnd(builder, construct, builder.add(ir::Op::makeScopedEndLoop(construct)));
}

/// @brief Ends a @c ScopedSwitch
inline void endScopedSwitch(ir::Builder& builder, ir::SsaDef construct) {
  linkScopeEnd(builder, construct, builder.add(ir::Op::makeScopedEndSwitch(construct)));
}

/// @brief A conditional or a loop
struct ControlFlowConstruct {
    ir::SsaDef def;         ///< The @c ScopedIf or @c ScopedLoop instruction
    ir::SsaDef loopCounter; ///< Variable with the counter, or null if the shader cannot read it
    ir::SsaDef loopStep;    ///< Added to the loop counter after each iteration
};

/// @brief Stack of the constructs around the current instruction
class ControlFlow {
  public:
    /// @returns The innermost construct and its opcode, or null and an unknown opcode
    [[nodiscard]] auto getConstruct(const ir::Builder& builder) const
      -> dakt::pair<const ControlFlowConstruct*, ir::OpCode> {
      if (m_constructs.empty()) {
        return {nullptr, ir::OpCode::kUnknown};
      }

      const ControlFlowConstruct& construct = m_constructs.back();
      return {&construct, builder.getOp(construct.def).getOpCode()};
    }

    /// @returns The innermost loop counter that the shader can read, or a null definition
    [[nodiscard]] auto getLoopCounter() const noexcept -> ir::SsaDef {
      ir::SsaDef result;

      for (const ControlFlowConstruct& construct : m_constructs) {
        if (construct.loopCounter) {
          result = construct.loopCounter;
        }
      }

      return result;
    }

    /// @returns Definition of the innermost loop, or a null definition
    [[nodiscard]] auto getInnermostLoop(const ir::Builder& builder) const -> ir::SsaDef {
      ir::SsaDef result;

      for (const ControlFlowConstruct& construct : m_constructs) {
        if (builder.getOp(construct.def).getOpCode() == ir::OpCode::kScopedLoop) {
          result = construct.def;
        }
      }

      return result;
    }

    /// @brief Enters a construct that has no loop counter
    void push(ir::SsaDef def) { push({.def = def, .loopCounter = {}, .loopStep = {}}); }

    /// @brief Enters a construct
    void push(const ControlFlowConstruct& construct) { m_constructs.push_back(construct); }

    /// @brief Leaves the innermost construct
    void pop() {
      assert(!m_constructs.empty());
      m_constructs.pop_back();
    }

  private:
    static constexpr usize                          kMaxEmbedded = 8U;

    SmallVector<ControlFlowConstruct, kMaxEmbedded> m_constructs;
};

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_SM3_CONTROL_FLOW_HXX
