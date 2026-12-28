/// @file propagate_resource_types.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Resolves the types of buffers, scratch and LDS variables
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_PROPAGATE_RESOURCE_TYPES_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_PROPAGATE_RESOURCE_TYPES_HXX

#include <core/config>

#include <optional>
#include <span>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Per-element remapping info
struct PropagateResourceTypeElementInfo {
    /// Resolved access type
    ScalarType resolvedType        = ScalarType::kVoid;

    /// Access size for vectorized loads or stores. If 0, this element is never addressed directly,
    /// but may be accessed indirectly via a vector load/store.
    uint8t accessSize              = 0U;

    /// Flag indicating whether or not this field is accessed atomically. If true, the type must not
    /// be overwritten.
    bool isAtomicallyAccessed      = false;

    /// Vector component index, if applicable. If the type being addressed is scalar anyway, this
    /// will be negative. Can be ignored if an access has the same size as the vector.
    int8t componentIndex           = -1;

    /// Struct member index or array element index, if applicable. If the addressed type is a scalar
    /// or vector, this will be negative. If the type is flattened, this is the scalar offset in the
    /// flattened array for a given structure.
    int16t             memberIndex = -1;

    [[nodiscard]] auto isUsed() const noexcept -> bool { return resolvedType != ScalarType::kVoid; }
};

/// @brief Resource type rewrite info
///
/// Stores all the information necessary to rewrite resource declarations and usage instructions to
/// a new type.
struct PropagateResourceTypeRewriteInfo {
    /// Number of elements that are stored in the object itself
    static constexpr usize kMaxEmbeddedElements = 512U;

    using ElementInfo                           = PropagateResourceTypeElementInfo;

    /// Per-dword mapping from the old type to the new type
    SmallVector<ElementInfo, kMaxEmbeddedElements> elements;

    /// Old type of the resource. Must be an array type of an unknown scalar or vector type.
    Type oldType;

    /// New type of the resource. Must be similar in layout to the old type. If this declares a
    /// struct type, the byte size of the struct must match that of the old type.
    Type newType;

    /// Number of outer array dimensions in the old type. This is the number of index components to
    /// ignore in address operands. These dimensions are included in the old type.
    uint32t oldOuterArrayDims    = 0U;

    /// Number of outer array dimensions in the new type. If less than the old outer array dimension
    /// count, the outermost dimensions were removed. If greater, new dimensions were added and must
    /// be indexed with constant 0.
    uint32t newOuterArrayDims    = 0U;

    /// Flag to indicate whether any field in the structure is accessed via an atomic operation.
    /// This is most relevant in combination with dynamic indexing.
    bool isAtomicallyAccessed    = false;

    /// Whether the inner structure itself is dynamically indexed. If true, the old and new inner
    /// types must both be a basic type with the same vector size or an array thereof, and addresses
    /// between the old and new type are fully compatible if the structure was not also flattened.
    bool isDynamicallyIndexed    = false;

    /// Fallback scalar type in case the structure is dynamically indexed. If there are atomic
    /// accesses, this must match the type of the atomic operation.
    ScalarType fallbackType      = ScalarType::kVoid;

    /// Whether to flatten the inner structure. In this case, the new type must be a scalar with at
    /// least one outer array dimension, and any address calculations will be done on the innermost
    /// array index.
    bool isFlattened             = false;

    /// If flattened, this represents the number of scalars per flattened structure and must be
    /// greater than 0.
    uint32t flattenedScalarCount = 0U;

    /// @returns Type without the outer array dimensions
    [[nodiscard]] auto getOldInnerType() const -> Type;
    [[nodiscard]] auto getNewInnerType() const -> Type;

    /// @brief Generates the type of an LDS or scratch variable. Typically emits a basic struct.
    void processLocalLayout(bool flatten, bool allowSubDword, bool removeTrivialArrays);

    /// @brief Generates a constant buffer type
    ///
    /// Respects vec4 layout for constant buffers, but may subdivide vectors depending on the access
    /// patterns. Provides the option to emit a plain vec4 array with adjusted underlying scalar
    /// type.
    void processConstantBufferLayout(bool structured);

    /// @brief Generates a resource buffer layout
    ///
    /// For raw buffers, this may merely change the underlying scalar type. Structured buffers can
    /// be emitted as either nested arrays or fully typed structs depending on usage patterns.
    void processResourceBufferLayout(bool structured);

  private:
    /// Number of components of a constant buffer element, and the largest vector size
    static constexpr usize kVec4Size = 4U;

    using MemberTypes                = SmallVector<BasicType, kVec4Size * Type::kMaxStructMembers>;

    void normalizeElementAccess();

    /// @brief Makes sure all accessed elements have a non-void type
    void resolveAccessedElements();

    /// @brief Makes sure access sizes don't exceed the structure
    void clampAccessSizes();

    /// @brief Ensures that all elements used in a single vector access have the same type
    void unifyVectorTypes(usize first);

    void normalizeTypesTo32Bit();

    /// @brief Marks elements that are not used as unknown, so that they become part of the type
    void markUnusedElements();
    void handleConstantBufferUnusedElements();

    auto setupLocalType() -> bool;
    void setupLocalVectorType();
    auto setupLocalStructType() -> bool;

    auto setupConstantBufferType() -> bool;

    /// @brief Adds members for one vec4 of a constant buffer
    /// @returns Whether no access straddles the vec4 boundary
    auto setupConstantBufferVector(usize first, MemberTypes& types) -> bool;
    auto setupResourceBufferType() -> bool;

    /// @brief Merges scalar elements of the same type to a vector
    /// @param limit First element that can not be part of the vector
    [[nodiscard]] auto mergeElements(usize first, usize limit) const -> BasicType;

    /// @brief Assigns consecutive elements to a new struct member
    void addMember(usize first, BasicType type, MemberTypes& types);

    /// @brief Creates a struct as the new type, without any array dimensions
    /// @returns Whether the number of members is within the limit
    auto setupStructType(dakt::span<const BasicType> types) -> bool;

    void setupArrayType();

    /// @brief Adds the outer array dimensions of the old type to the new type
    void               copyOuterArrayDimensions();

    void               flattenStructureType();
    void               flattenTrivialArrays();

    void               normalizeFinalElementTypes();
    void               normalizeTrivialStructType();

    [[nodiscard]] auto hasOverlappingVectorAccess() const -> bool;
    [[nodiscard]] auto determineCommonScalarType() const -> ScalarType;
};

/// @brief Pass to resolve types of buffer resources, scratch and LDS variables
class PropagateResourceTypesPass {
  public:
    struct Options {
        /// Whether to allow sub-dword types for scratch and LDS memory. If not set, loads and
        /// stores will always be promoted to 32-bit.
        bool allowSubDwordScratchAndLds = true;
        /// Whether to flatten structured LDS arrays to a scalar array
        bool flattenLds                 = false;
        /// Whether to flatten vectorized scratch arrays to a scalar array
        bool flattenScratch             = false;
        /// Whether to allow fully structured constant buffers. If false, constant buffers are
        /// guaranteed to be a vector array.
        bool structuredCbv              = true;
        /// Whether to allow fully structured resource buffers. If false, structured buffers are
        /// represented as a nested array.
        bool structuredSrvUav           = true;
    };

    PropagateResourceTypesPass(Builder& builder DAKTLIB_LIFETIMEBOUND, const Options& options)
        : m_builder(&builder)
        , m_options(options) {}

    ~PropagateResourceTypesPass()                                                    = default;

    PropagateResourceTypesPass(const PropagateResourceTypesPass&)                    = delete;
    PropagateResourceTypesPass(PropagateResourceTypesPass&&)                         = delete;
    auto operator=(const PropagateResourceTypesPass&) -> PropagateResourceTypesPass& = delete;
    auto operator=(PropagateResourceTypesPass&&) -> PropagateResourceTypesPass&      = delete;

    /// @brief Runs type propagation
    ///
    /// Assumes that consume chains have been eliminated already, i.e. there are no @c ConsumeAs
    /// instructions that have another @c ConsumeAs as an operand.
    void run();

    /// @brief Rewrites partial vector loads, i.e. loads that access multiple vector components from
    ///        a larger vector, to load the full vector and emit a swizzle
    void rewritePartialVectorLoads();

    /// @brief Initializes and runs the pass
    static void runPass(Builder& builder, const Options& options);

  private:
    using RewriteInfo  = PropagateResourceTypeRewriteInfo;
    using ElementInfo  = PropagateResourceTypeElementInfo;

    Builder* m_builder = nullptr;
    Options  m_options;

    // Analysis of declarations
    [[nodiscard]] static auto isUntypedDeclaration(const Op& op) -> bool;

    void                      determineDeclarationType(const Op& op, RewriteInfo& info) const;
    void                      determineElementTypeForUses(const Op& op, RewriteInfo& info) const;
    void determineElementTypeForAccess(const Op& op, RewriteInfo& info, BasicType accessType) const;

    [[nodiscard]] auto determineAccessTypeForLoad(const Op& op) const -> BasicType;
    [[nodiscard]] auto determineAccessTypeForStore(const Op& op) const -> BasicType;
    [[nodiscard]] auto determineAccessTypeForAtomic(const Op& op) const -> BasicType;

    /// @returns Whether outer array dimensions with a size of 1 can be removed
    [[nodiscard]] auto canRemoveTrivialArrays(const Op& op) const -> bool;

    /// @returns Whether the first components of an address are constant zero
    [[nodiscard]] auto isZeroIndex(const Op& indexOp, uint32t components) const -> bool;

    // Rewriting of declarations and accesses
    void rewriteDeclaration(SsaDef def, const RewriteInfo& info);
    void rewriteConstant(const Op& op, const RewriteInfo& info);
    void rewriteAccessOps(SsaDef def, const RewriteInfo& info);
    void rewriteLoad(SsaDef def, const RewriteInfo& info);
    void rewriteStore(SsaDef def, const RewriteInfo& info);
    void rewriteAtomic(SsaDef def, const RewriteInfo& info);

    auto rewriteAddress(const RewriteInfo& info, SsaDef address, uint32t accessVectorSize)
      -> SsaDef;

    /// @brief Adds the indices into the inner type to an address
    void addInnerIndices(const RewriteInfo& info, SsaDef address, uint32t accessVectorSize, Op& op);
    auto rewriteValue(SsaDef value, ScalarType type) -> SsaDef;

    auto computeFlattenedScalarIndex(const RewriteInfo& info, SsaDef address) -> SsaDef;
    auto computeDynamicScalarIndex(const RewriteInfo& info, SsaDef address) -> SsaDef;

    // Partial vector loads
    void rewritePartialVectorLoadsForDescriptor(const Type& type, SsaDef def);
    void rewritePartialVectorLoad(const Type& type, SsaDef def);

    /// @returns Type of the vector that a load reads a part of, or void if the load is fine
    [[nodiscard]] auto findPartiallyLoadedVector(const Type& type,
                                                 const Type& loadType,
                                                 const Op&   addressOp) const -> BasicType;

    /// @returns Address without its last component
    auto removeLastIndex(SsaDef ref, SsaDef address) -> SsaDef;

    // Addresses
    [[nodiscard]] auto getMappedType(const RewriteInfo& info, SsaDef address) const -> ScalarType;
    [[nodiscard]] auto lookupElement(const RewriteInfo& info, SsaDef address) const -> ElementInfo;

    /// @returns Index of the element that an address refers to, if it is constant
    [[nodiscard]] auto computeDwordIndex(Type type, SsaDef address, uint32t firstComponent) const
      -> dakt::optional<uint32t>;
    [[nodiscard]] auto extractConstantFromAddress(SsaDef address, uint32t component) const
      -> dakt::optional<uint32t>;
    auto extractIndexFromAddress(SsaDef address, uint32t component) -> SsaDef;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_PROPAGATE_RESOURCE_TYPES_HXX
