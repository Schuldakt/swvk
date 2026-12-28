/// @file lower_min16.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Lowers minimum precision types to explicit types
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_LOWER_MIN16_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_LOWER_MIN16_HXX

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Simple pass to lower minimum precision types to explicit types
///
/// This pass should be run early, and must be run before scalarization.
class LowerMin16Pass {
  public:
    struct Options {
        /// Whether to map @c kMinF16 to @c kF16 or @c kF32
        bool enableFloat16 = true;
        /// Whether to map minimum precision integer types to the respective 16-bit or 32-bit type
        bool enableInt16   = true;
    };

    LowerMin16Pass(Builder& builder DAKTLIB_LIFETIMEBOUND, const Options& options)
        : m_builder(&builder)
        , m_options(options) {}

    ~LowerMin16Pass()                                        = default;

    LowerMin16Pass(const LowerMin16Pass&)                    = delete;
    LowerMin16Pass(LowerMin16Pass&&)                         = delete;
    auto operator=(const LowerMin16Pass&) -> LowerMin16Pass& = delete;
    auto operator=(LowerMin16Pass&&) -> LowerMin16Pass&      = delete;

    void run();

    /// @brief Initializes and runs the pass
    static void runPass(Builder& builder, const Options& options);

  private:
    Builder* m_builder = nullptr;
    Options  m_options;

    auto     handleConstant(Builder::Iterator op) -> Builder::Iterator;
    auto     handleUndef(Builder::Iterator op) -> Builder::Iterator;

    /// @brief Changes the type of an instruction but keeps the instruction itself intact
    auto               handleOp(Builder::Iterator op) -> Builder::Iterator;

    [[nodiscard]] auto convertScalarConstant(Operand srcValue, ScalarType srcType) const -> Operand;

    [[nodiscard]] auto resolveType(const Type& type) const -> Type;
    [[nodiscard]] auto resolveScalarType(ScalarType type) const -> ScalarType;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_LOWER_MIN16_HXX
