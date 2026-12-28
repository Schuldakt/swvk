/// @file lower_consume.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Lowers ConsumeAs instructions to casts and conversions
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_LOWER_CONSUME_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_LOWER_CONSUME_HXX

#include <core/config>

#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to lower @c ConsumeAs instructions to casts and conversions
///
/// Also deals with chains of consume instructions while those are still present.
class LowerConsumePass {
  public:
    explicit LowerConsumePass(Builder& builder DAKTLIB_LIFETIMEBOUND)
        : m_builder(&builder) {}

    ~LowerConsumePass()                                          = default;

    LowerConsumePass(const LowerConsumePass&)                    = delete;
    LowerConsumePass(LowerConsumePass&&)                         = delete;
    auto operator=(const LowerConsumePass&) -> LowerConsumePass& = delete;
    auto operator=(LowerConsumePass&&) -> LowerConsumePass&      = delete;

    /// @brief Lowers consume instructions to equivalent sequences of @c Cast and @c Convert
    void lowerConsume();

    /// @brief Eliminates redundant consume and cast operations
    /// @returns Whether any progress was made
    auto resolveCastChains() -> bool;

    /// @brief Eliminates a specific cast chain
    /// @returns Whether any progress was made, and the instruction to continue with
    auto resolveCastChain(SsaDef def) -> dakt::pair<bool, SsaDef>;

    /// @brief Initializes and runs the lowering pass
    static void runLowerConsumePass(Builder& builder);

    /// @brief Initializes and runs the pass to resolve cast chains only
    /// @returns Whether any progress was made
    static auto runResolveCastChainsPass(Builder& builder) -> bool;

  private:
    Builder* m_builder = nullptr;

    auto     handleCastChain(Builder::Iterator op) -> dakt::pair<bool, Builder::Iterator>;
    auto     handleConsume(Builder::Iterator op) -> Builder::Iterator;

    /// @brief Converts a value between types of a different kind and size
    /// @param ref Instruction to insert the conversions before
    auto convertValue(SsaDef ref, SsaDef value, BasicType srcType, BasicType dstType) -> SsaDef;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_LOWER_CONSUME_HXX
