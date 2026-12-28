/// @file scratch.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Optimizes and bound-checks scratch arrays
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_SCRATCH_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_SCRATCH_HXX

#include <core/config>

#include <span>
#include <string>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/container.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to optimize scratch arrays, which drivers tend to have issues with
///
/// Has to run before consume instructions are lowered.
class CleanupScratchPass {
  public:
    /// Largest array with dynamically indexed loads that is unpacked by default
    static constexpr uint32t kDefaultMaxLoadArraySize = 8U;

    struct Options {
        /// Whether to bound-check scratch reads and writes. Constant arrays grow by one element in
        /// each dimension for this, which contains zero.
        bool enableBoundChecking                 = true;
        /// Whether to optimize constant buffer to scratch array copies
        bool resolveCbvCopy                      = true;
        /// Whether to optimize LDS to scratch array copies
        bool resolveLdsCopy                      = true;
        /// Whether to unpack arrays that are only accessed via constant indices. These arrays can
        /// be trivially converted to SSA form.
        bool unpackConstantIndexedArrays         = true;
        /// Whether to unpack small arrays with dynamic indexing. The size thresholds are defined
        /// below.
        bool unpackSmallArrays                   = true;
        /// Maximum array size for arrays using dynamically indexed loads or stores, respectively.
        /// If an array has both, then the store limit takes precedence and should be the smaller of
        /// the two limits.
        uint32t maxUnpackedDynamicLoadArraySize  = kDefaultMaxLoadArraySize;
        uint32t maxUnpackedDynamicStoreArraySize = 2U;
        /// Maximum size for unpacking constant arrays
        uint32t maxUnpackedConstantArraySize     = 4U;
    };

    CleanupScratchPass(Builder& builder DAKTLIB_LIFETIMEBOUND, const Options& options)
        : m_builder(&builder)
        , m_options(options) {}

    ~CleanupScratchPass()                                            = default;

    CleanupScratchPass(const CleanupScratchPass&)                    = delete;
    CleanupScratchPass(CleanupScratchPass&&)                         = delete;
    auto operator=(const CleanupScratchPass&) -> CleanupScratchPass& = delete;
    auto operator=(CleanupScratchPass&&) -> CleanupScratchPass&      = delete;

    /// @brief Optimizes away copies of constant buffers or LDS to scratch arrays in such a way that
    ///        the constant buffer or LDS is accessed directly
    /// @returns Whether any progress was made
    auto propagateCbvScratchCopies() -> bool;

    /// @brief Promotes scratch arrays that only have constant stores that dominate all loads to
    ///        constant arrays. Primarily done to reduce binary size and make more readable code.
    /// @returns Whether any progress was made
    auto promoteConstantScratchToConstantArray() -> bool;

    /// @brief Optimizes small scalar or vector arrays to use temporaries. Dynamic indices turn into
    ///        chains of selects. May invoke SSA construction.
    /// @returns Whether any progress was made
    auto unpackArrays() -> bool;

    /// @brief Adds bound checks to scratch variables. Should be run last in order to not replace
    ///        constant indices with non-constants.
    /// @returns Whether any progress was made
    auto enableBoundChecking() -> bool;

    /// @brief Runs all passes in a sensible order
    /// @returns Whether any progress was made
    static auto runPass(Builder& builder, const Options& options) -> bool;

  private:
    /// Number of definitions that lists store in the object itself
    static constexpr usize kMaxEmbeddedDefs = 256U;

    using DefList                           = SmallVector<SsaDef, kMaxEmbeddedDefs>;

    /// @brief Loads and stores of an array
    struct Accesses {
        DefList loads;
        DefList stores;
    };

    /// @brief Place in a constant buffer that a value is loaded from
    struct CbvInfo {
        SsaDef  cbv;
        SsaDef  cbvIndex;
        SsaDef  cbvOffset;
        uint32t cbvComponent = 0U;
    };

    using CbvInfoList = SmallVector<CbvInfo, kMaxEmbeddedDefs>;

    /// @brief Describes a scratch array that is a copy of a constant buffer
    struct CbvCopy {
        /// Mapping of the first array element that is written
        CbvInfo base;
        /// Index of that element
        uint32t baseIndex = 0U;
        /// Mask of array elements that are written, out of the first 32
        uint32t storeMask = 0U;
    };

    /// @brief LDS load that writes a scalar of a scratch array
    struct LdsScalar {
        SsaDef load;
        /// Component of the loaded vector, or all bits set if the load returns a scalar
        uint32t component = 0U;
    };

    /// @brief Describes a scratch array that is a copy of an LDS variable
    struct LdsCopy {
        SsaDef lds;
        /// One entry for each scalar of the scratch array
        SmallVector<LdsScalar, kMaxEmbeddedDefs> scalars;
    };

    /// @brief Values that an LDS copy needs at every load of the scratch array
    struct LdsLoadInfo {
        SsaDef baseAddress;
        /// Condition for the array index being in bounds
        SsaDef inBounds;
        /// Condition for the LDS variable not having changed since the copy
        SsaDef unchanged;
    };

    /// @brief Index into an array of scalars or vectors
    struct IndexInfo {
        /// Dynamic array index. If null, the index is constant.
        SsaDef  indexDef;
        uint32t index     = 0U;
        uint32t component = 0U;
    };

    /// @brief Range of consecutive array elements with the same value
    struct EqualRange {
        uint64t value = 0U;
        uint32t index = 0U;
        uint32t count = 0U;
    };

    Builder*          m_builder = nullptr;
    Options           m_options;

    Container<SsaDef> m_functions_for_def;

    /// @returns All scratch loads and stores of an array
    [[nodiscard]] auto gatherAccesses(SsaDef def) const -> Accesses;

    /// @returns Whether every store is executed before any load
    [[nodiscard]] auto storesDominateLoads(const Accesses& accesses) const -> bool;

    // Promotion to constant arrays
    auto promoteScratchToConstant(SsaDef def) -> bool;

    /// @returns Constant with all stored values, or an invalid instruction if any stores overlap
    [[nodiscard]] auto buildConstantFromStores(const Type&              type,
                                               dakt::span<const SsaDef> stores) const -> Op;

    // Copies of constant buffers
    auto               promoteScratchCbvCopy(SsaDef def) -> bool;
    [[nodiscard]] auto getCbvCopyMapping(const Op& op) -> CbvInfo;

    /// @returns Whether all stores copy from a constant buffer with constant scratch indices
    auto gatherCbvStores(dakt::span<const SsaDef> stores,
                         uint32t                  componentCount,
                         CbvInfoList&             storeInfos,
                         uint32t&                 storeMask) -> bool;

    /// @returns Whether the stores copy consecutive elements of the same constant buffer
    [[nodiscard]] auto isContiguousCbvCopy(const CbvInfoList& storeInfos,
                                           uint32t            componentCount,
                                           const CbvCopy&     copy) const -> bool;

    /// @returns Whether one index is another one plus a constant
    [[nodiscard]] auto hasConstantIndexOffset(SsaDef baseIndex, SsaDef index, uint32t offset) const
      -> bool;
    [[nodiscard]] auto extractBaseAndOffset(const Op& op) const -> dakt::pair<SsaDef, uint64t>;

    void               rewriteLoadToCbvCall(SsaDef load, SsaDef function, SsaDef cbvOffset);

    /// @brief Creates the function that loads an element from the constant buffer
    auto emitScratchCbvFunction(SsaDef def, const CbvCopy& copy) -> SsaDef;
    auto emitScratchCbvBoundCheck(const Type& type, const CbvCopy& copy, SsaDef index) -> SsaDef;
    [[nodiscard]] auto getScratchCbvFunctionName(SsaDef def) const -> dakt::string;

    // Copies of LDS variables
    auto promoteScratchLdsCopy(SsaDef def) -> bool;

    /// @returns Whether a store copies from the same element of the LDS variable
    [[nodiscard]] auto gatherLdsStore(const Op& scratch, const Op& store, LdsCopy& copy) const
      -> bool;

    /// @returns Whether all array elements are copied in the same way
    [[nodiscard]] auto isUniformLdsCopy(const Op& scratch, const LdsCopy& copy) const -> bool;
    [[nodiscard]] auto hasSameInnerIndex(const LdsScalar& a, const LdsScalar& b) const -> bool;

    /// @brief Adds a temporary variable that changes with every write to an LDS variable
    auto trackLdsVersion(const Op& entryPoint, SsaDef lds) -> SsaDef;

    void
    rewriteScratchLoadToLds(SsaDef load, const LdsCopy& copy, const Op& isSameOp, SsaDef version);

    /// @returns Value of one component, or an undefined value if the component is never written
    auto emitLdsLoad(SsaDef             load,
                     const LdsCopy&     copy,
                     uint32t            component,
                     const LdsLoadInfo& info,
                     ScalarType         type) -> SsaDef;

    // Conversion to temporaries
    auto               tryUnpackArray(SsaDef def) -> bool;
    auto               unpackArray(SsaDef def) -> bool;
    [[nodiscard]] auto determineMaxUnpackedSize(const Op& arrayOp) const -> uint32t;

    void               determineFunctionForDefs();
    [[nodiscard]] auto isAccessedInOneFunction(SsaDef def) const -> bool;

    void               rewriteConstantLoadToSelect(const Op& loadOp);
    auto emitConstantSelect(const Op& loadOp, const IndexInfo& index, uint32t component) -> SsaDef;

    void rewriteScratchLoadToTemp(const Op& loadOp, dakt::span<const SsaDef> temps);
    void rewriteScratchStoreToTemp(const Op& storeOp, dakt::span<const SsaDef> temps);

    // Bound checks
    auto boundCheckScratchArray(SsaDef def) -> bool;
    void boundCheckScratchStore(SsaDef use, const Type& arrayType);
    void boundCheckScratchLoad(SsaDef use, const Type& arrayType);

    auto boundCheckConstantArray(SsaDef def) -> bool;
    void boundCheckConstantLoad(SsaDef use, const Type& arrayType);

    /// @brief Adds an element with zeroes to each array dimension of a constant
    /// @returns The instruction to continue with
    auto rewriteBoundCheckedConstant(const Op& op) -> Builder::Iterator;

    /// @brief Reads a component of an index vector before an instruction
    auto extractIndex(SsaDef ref, const Op& indexOp, uint32t component) -> SsaDef;

    // Properties of indices
    [[nodiscard]] auto allIndicesConstant(SsaDef def, dakt::span<const OpCode> opCodes) const
      -> bool;
    [[nodiscard]] auto isConstantIndex(const Op& op) const -> bool;
    [[nodiscard]] auto extractConstantIndex(const Op& op) const -> IndexInfo;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_SCRATCH_HXX
