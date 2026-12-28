/// @file function.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Turns shared temporaries into parameters, and removes unused parameters
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_FUNCTION_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_FUNCTION_HXX

#include <core/config>

#include <map>
#include <set>
#include <span>
#include <unordered_map>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass that changes the parameters and return values of functions
class FunctionCleanupPass {
  public:
    explicit FunctionCleanupPass(Builder& builder DAKTLIB_LIFETIMEBOUND)
        : m_builder(&builder) {}

    ~FunctionCleanupPass()                                             = default;

    FunctionCleanupPass(const FunctionCleanupPass&)                    = delete;
    FunctionCleanupPass(FunctionCleanupPass&&)                         = delete;
    auto operator=(const FunctionCleanupPass&) -> FunctionCleanupPass& = delete;
    auto operator=(FunctionCleanupPass&&) -> FunctionCleanupPass&      = delete;

    /// @brief Converts temporary variables that functions share to parameters on input, and a
    ///        return struct on output
    ///
    /// Must be run before SSA construction.
    void resolveSharedTemps();

    /// @brief Initializes the pass and resolves shared temporaries
    static void runResolveSharedTempPass(Builder& builder);

    /// @brief Removes unused parameters and return values from functions
    /// @returns Whether anything changed
    auto removeUnusedParameters() -> bool;

    /// @brief Initializes the pass and removes unused parameters
    /// @returns Whether anything changed
    static auto runRemoveParameterPass(Builder& builder) -> bool;

  private:
    /// @brief A shared temporary, and the variable that replaces it inside a function
    struct TmpParamInfo {
        BasicType type;
        SsaDef    sharedTemp;
        SsaDef    localTemp;
    };

    using FunctionMap   = dakt::multimap<SsaDef, SsaDef>;
    using FunctionDepth = dakt::pair<SsaDef, uint32t>;

    /// Pairs of function and parameter
    using ParamSet      = dakt::set<dakt::pair<SsaDef, SsaDef>>;

    static constexpr usize              kMaxEmbeddedFunctions = 64U;

    Builder*                            m_builder             = nullptr;

    dakt::map<SsaDef, uint32t>          m_call_depth;

    FunctionMap                         m_function_temps;
    FunctionMap                         m_function_calls;

    dakt::unordered_map<SsaDef, SsaDef> m_function_ends;

    void                                gatherSharedTempUses();
    void                                propagateSharedTempUses();
    void                                resolveSharedTempsForFunction(SsaDef function);

    [[nodiscard]] auto                  isEntryPointFunction(SsaDef function) const -> bool;

    /// @brief Makes a function use its local variables, and determines their types
    void rewriteSharedTempUses(SsaDef function, dakt::span<TmpParamInfo> temps);
    void resolveLocalTempTypes(dakt::span<TmpParamInfo> temps) const;

    /// @brief Passes shared temporaries to all calls of a function, and writes the results back
    void adjustFunctionCallsForSharedTemps(SsaDef function, dakt::span<const TmpParamInfo> temps);
    void adjustFunctionCall(SsaDef                         call,
                            const Type&                    oldReturnType,
                            const Type&                    newReturnType,
                            dakt::span<const TmpParamInfo> temps);

    /// @brief Loads the local variables of a function from parameters, and returns them
    void adjustFunctionForSharedTemps(SsaDef function, dakt::span<const TmpParamInfo> temps);
    void adjustReturn(SsaDef                         ref,
                      const Type&                    oldReturnType,
                      const Type&                    newReturnType,
                      dakt::span<const TmpParamInfo> temps);

    /// @brief Appends the members of a struct value to the operands of an instruction
    void extractMembers(Op& op, SsaDef ref, const Type& structType, SsaDef value);

    void determineFunctionCallDepth();

    /// @brief Moves functions in front of the ones that call them
    void orderFunctionsByCallDepth();

    void removeParametersFromCall(SsaDef          call,
                                  const Op&       oldFunction,
                                  const Type&     returnType,
                                  const ParamSet& usedParams);
    void removeReturnValue(SsaDef function);

    /// @returns Whether the return value of a function is used, or if there is none
    [[nodiscard]] auto usesReturnValue(const Op& function) const -> bool;

    /// @returns All calls of a function
    [[nodiscard]] auto getFunctionCalls(SsaDef function) const
      -> SmallVector<SsaDef, kMaxEmbeddedFunctions>;

    [[nodiscard]] auto findFunctionStart(SsaDef function) const -> Builder::Iterator;

    [[nodiscard]] auto determineLocalTempType(BasicType type, const Op& op) const -> BasicType;

    /// @returns Whether the value was added, or false if the function already had it
    static auto insertUnique(FunctionMap& map, SsaDef function, SsaDef value) -> bool;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_FUNCTION_HXX
