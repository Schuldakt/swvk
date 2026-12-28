/// @file eval.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Evaluates instructions that must be resolved at compile time
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_EVAL_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_EVAL_HXX

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to evaluate compile-time instructions
class EvalCompileTimePass {
  public:
    explicit EvalCompileTimePass(Builder& builder DAKTLIB_LIFETIMEBOUND);
    ~EvalCompileTimePass()                                             = default;

    EvalCompileTimePass(const EvalCompileTimePass&)                    = delete;
    EvalCompileTimePass(EvalCompileTimePass&&)                         = delete;
    auto operator=(const EvalCompileTimePass&) -> EvalCompileTimePass& = delete;
    auto operator=(EvalCompileTimePass&&) -> EvalCompileTimePass&      = delete;

    /// @brief Runs the pass
    /// @param positiveOnly Whether to only replace conditions that are true. One that is false now
    ///                     can still become true once other passes have run.
    /// @returns Whether any instruction was replaced
    auto run(bool positiveOnly) -> bool;

    /// @brief Creates and runs the pass. See @ref run.
    static auto runPass(Builder& builder, bool positiveOnly) -> bool;

  private:
    Builder* m_builder = nullptr;

    /// @brief Evaluates whether all operands are the same, and removes duplicates among them
    auto evalIsSame(const Op& op) -> bool;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_EVAL_HXX
