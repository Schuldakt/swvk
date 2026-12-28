/// @file remove_unused.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Removes instructions whose result is not used
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_REMOVE_UNUSED_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_REMOVE_UNUSED_HXX

#include <core/config>

#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to remove unused instructions
///
/// This will thoroughly clean up any instructions whose result is unused and that do not have any
/// observable side effects. This includes unused resource declarations, but not I/O variables.
///
/// This pass will also remove any debug instructions of instructions that get removed.
class RemoveUnusedPass {
  public:
    explicit RemoveUnusedPass(Builder& builder DAKTLIB_LIFETIMEBOUND)
        : m_builder(&builder) {}

    ~RemoveUnusedPass()                                          = default;

    RemoveUnusedPass(const RemoveUnusedPass&)                    = delete;
    RemoveUnusedPass(RemoveUnusedPass&&)                         = delete;
    auto operator=(const RemoveUnusedPass&) -> RemoveUnusedPass& = delete;
    auto operator=(RemoveUnusedPass&&) -> RemoveUnusedPass&      = delete;

    /// @brief Removes unused instructions
    void run();

    /// @brief Removes the modes of floating point types that the shader does not use
    void removeUnusedFloatModes();

    /// @brief Initializes and runs the pass
    static void runPass(Builder& builder);

    /// @brief Initializes the pass and removes unused floating point modes
    static void runRemoveUnusedFloatModePass(Builder& builder);

  private:
    static constexpr usize                                       kMaxEmbeddedFunctions = 64U;

    Builder*                                                     m_builder             = nullptr;

    SmallVector<dakt::pair<SsaDef, bool>, kMaxEmbeddedFunctions> m_functions_with_side_effects;

    /// @returns Whether a variable is only written
    [[nodiscard]] auto canRemoveVariable(const Op& op) const -> bool;
    [[nodiscard]] auto canRemoveOp(const Op& op) const -> bool;

    /// @brief Removes an instruction and its debug instructions
    void               removeOp(SsaDef def);

    [[nodiscard]] auto functionHasSideEffects(const Op& op) const -> bool;
    [[nodiscard]] auto hasSideEffect(const Op& op) const -> bool;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_REMOVE_UNUSED_HXX
