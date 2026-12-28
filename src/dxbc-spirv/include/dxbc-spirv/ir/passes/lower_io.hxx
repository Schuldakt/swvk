/// @file lower_io.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Adjusts the inputs and outputs of a shader to the pipeline it is used in
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_LOWER_IO_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_LOWER_IO_HXX

#include <core/config>

#include <array>
#include <bit>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/util/hash.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Type of an input or output variable
enum class IoEntryType : uint8t {
  kPerVertex = 0U,
  kPerPatch  = 1U,
  kBuiltIn   = 2U,
};

/// @brief Location and components of an input or output variable
class IoLocation {
  public:
    constexpr IoLocation() = default;

    /// @brief Creates the location of a built-in variable
    constexpr explicit IoLocation(BuiltIn builtIn, uint32t mask) noexcept
        : IoLocation(IoEntryType::kBuiltIn, dakt::to_underlying(builtIn), mask) {}

    /// @brief Creates the location of a regular variable
    constexpr explicit IoLocation(IoEntryType type, uint32t location, uint32t mask) noexcept
        : m_info(static_cast<uint8t>((uint32t{dakt::to_underlying(type)} << kTypeShift) | location))
        , m_mask(static_cast<uint8t>(mask)) {}

    [[nodiscard]] constexpr auto getType() const noexcept -> IoEntryType {
      return static_cast<IoEntryType>(m_info >> kTypeShift);
    }

    /// @returns The built-in. Undefined for regular variables.
    [[nodiscard]] constexpr auto getBuiltIn() const noexcept -> BuiltIn {
      return static_cast<BuiltIn>(m_info & kInfoMask);
    }

    /// @returns Location index of a regular variable. Undefined for built-ins.
    [[nodiscard]] constexpr auto getLocationIndex() const noexcept -> uint32t {
      return m_info & kInfoMask;
    }

    /// @returns Component mask. For arrays of clip and cull distances or tessellation factors, the
    ///          number of bits is the array size.
    [[nodiscard]] constexpr auto getComponentMask() const noexcept -> uint32t { return m_mask; }

    /// @returns The lowest bit of the component mask
    [[nodiscard]] constexpr auto getFirstComponentBit() const noexcept -> uint32t {
      return getComponentMask() & (0U - getComponentMask());
    }

    [[nodiscard]] constexpr auto getFirstComponentIndex() const noexcept -> uint32t {
      return static_cast<uint32t>(dakt::countr_zero(m_mask));
    }

    [[nodiscard]] constexpr auto computeComponentCount() const noexcept -> uint32t {
      return static_cast<uint32t>(dakt::popcount(m_mask));
    }

    /// @brief Checks whether the entry comes before another one
    ///
    /// If neither of two entries comes before the other, they have the same type, location or
    /// built-in, and first component. Only the exact component mask may differ.
    [[nodiscard]] constexpr auto isOrderedBefore(const IoLocation& other) const noexcept -> bool {
      return m_info != other.m_info ? m_info < other.m_info
                                    : getFirstComponentBit() < other.getFirstComponentBit();
    }

    /// @returns Whether both have a component of the same variable
    [[nodiscard]] constexpr auto overlaps(const IoLocation& other) const noexcept -> bool {
      return m_info == other.m_info && (m_mask & other.m_mask) != 0U;
    }

    /// @returns Whether this has all components of the other entry
    [[nodiscard]] constexpr auto covers(const IoLocation& other) const noexcept -> bool {
      return m_info == other.m_info && (~getComponentMask() & other.getComponentMask()) == 0U;
    }

    [[nodiscard]] constexpr auto operator==(const IoLocation& other) const noexcept
      -> bool = default;

  private:
    static constexpr uint32t kTypeShift = 6U;
    static constexpr uint32t kInfoMask  = (1U << kTypeShift) - 1U;

    /// Entry type in the upper bits, location or built-in in the lower ones
    uint8t m_info                       = 0U;
    uint8t m_mask                       = 0U;
};

/// @brief Semantic name and index of a variable
struct IoSemantic {
    dakt::string name;
    uint32t      index = 0U;

    /// @returns Whether two semantics are the same. Names are not case sensitive.
    [[nodiscard]] auto     matches(const IoSemantic& other) const noexcept -> bool;

    [[nodiscard]] explicit operator bool() const noexcept { return !name.empty(); }
};

/// @brief All input or output variables of a shader
///
/// Can also be used to represent vertex input, in which case every entry must be a vector with
/// four components at a unique location.
class IoMap {
  public:
    static constexpr usize kMaxEmbeddedEntries   = 32U;
    static constexpr usize kMaxEmbeddedSemantics = 16U;

    using Locations                              = SmallVector<IoLocation, kMaxEmbeddedEntries>;

    /// @brief Adds an entry
    /// @param semantic Semantic of the entry. Can be empty.
    void add(IoLocation entry, IoSemantic semantic);

    /// @returns Semantic of an entry, or an empty one if there is no such entry
    [[nodiscard]] auto getSemanticForEntry(IoLocation entry) const -> IoSemantic;

    [[nodiscard]] auto getLocationForSemantic(const IoSemantic& semantic) const
      -> dakt::optional<IoLocation>;

    [[nodiscard]] auto getCount() const noexcept -> uint32t {
      return static_cast<uint32t>(m_entries.size());
    }

    [[nodiscard]] auto get(uint32t index) const noexcept -> const IoLocation& {
      return m_entries[index];
    }

    // Entries are sorted, see IoLocation::isOrderedBefore
    [[nodiscard]] auto begin() const noexcept { return m_entries.begin(); }
    [[nodiscard]] auto end() const noexcept { return m_entries.end(); }

    /// @brief Gathers the inputs of a shader
    [[nodiscard]] static auto forInputs(const Builder& builder) -> IoMap;

    /// @brief Gathers the outputs of a shader
    /// @param stream Geometry stream. Ignored for other stages.
    [[nodiscard]] static auto forOutputs(const Builder& builder, uint32t stream) -> IoMap;

    /// @returns Whether every entry of the input map is covered by an entry of the output map
    /// @param matchSemantics Whether the semantics of the entries have to match as well
    [[nodiscard]] static auto checkCompatibility(ShaderStage  prevStage,
                                                 const IoMap& prevStageOut,
                                                 ShaderStage  stage,
                                                 const IoMap& stageIn,
                                                 bool         matchSemantics) -> bool;

    /// @returns Whether an input is generated by the system, so that it does not need an output
    [[nodiscard]] static auto
    builtInIsGenerated(BuiltIn builtIn, ShaderStage prevStage, ShaderStage stage) noexcept -> bool;

    /// @returns Stage of a shader
    [[nodiscard]] static auto getStageForBuilder(const Builder& builder) -> ShaderStage;

    /// @returns Location of an input or output declaration
    [[nodiscard]] static auto getEntryForOp(ShaderStage stage, const Op& op) -> IoLocation;

    /// @returns Semantic of an input or output declaration, or an empty one
    [[nodiscard]] static auto getSemanticForOp(const Builder& builder, const Op& op) -> IoSemantic;

  private:
    struct SemanticEntry {
        IoLocation location;
        IoSemantic semantic;
    };

    Locations                                         m_entries;
    SmallVector<SemanticEntry, kMaxEmbeddedSemantics> m_semantics;

    [[nodiscard]] static auto getEntryForBuiltIn(const Op& op) -> IoLocation;
    [[nodiscard]] static auto getEntryForLocation(ShaderStage stage, const Op& op) -> IoLocation;
};

/// @brief Output of a geometry shader that is written to a transform feedback buffer
struct IoXfbInfo {
    dakt::string       semanticName;
    uint8t             semanticIndex                                             = 0U;
    uint8t             componentMask                                             = 0U;
    uint8t             stream                                                    = 0U;
    uint8t             buffer                                                    = 0U;
    uint16t            offset                                                    = 0U;
    uint16t            stride                                                    = 0U;

    [[nodiscard]] auto operator==(const IoXfbInfo& other) const noexcept -> bool = default;
};

/// @brief Whether to look for an input or an output
enum class IoSemanticType : uint8t {
  kInput  = 0U,
  kOutput = 1U,
};

/// @brief Source of a render target component
enum class IoOutputComponent : uint8t {
  kX    = 0U,
  kY    = 1U,
  kZ    = 2U,
  kW    = 3U,
  kOne  = 4U,
  kZero = 5U,
};

/// @brief Swizzle of a render target
struct IoOutputSwizzle {
    IoOutputComponent            x = IoOutputComponent::kX;
    IoOutputComponent            y = IoOutputComponent::kY;
    IoOutputComponent            z = IoOutputComponent::kZ;
    IoOutputComponent            w = IoOutputComponent::kW;

    [[nodiscard]] constexpr auto operator==(const IoOutputSwizzle& other) const noexcept
      -> bool = default;
};

/// @brief Pass to investigate and fix up shader inputs and outputs for various use cases
///
/// This includes adjusting locations of tessellation shaders to meet Vulkan requirements, moving
/// transform feedback outputs to dedicated locations, and making inputs match the outputs of the
/// previous stage. Every method is a separate transform; there is no method that runs all.
class LowerIoPass {
  public:
    explicit LowerIoPass(Builder& builder DAKTLIB_LIFETIMEBOUND);
    ~LowerIoPass()                                     = default;

    LowerIoPass(const LowerIoPass&)                    = delete;
    LowerIoPass(LowerIoPass&&)                         = delete;
    auto operator=(const LowerIoPass&) -> LowerIoPass& = delete;
    auto operator=(LowerIoPass&&) -> LowerIoPass&      = delete;

    /// @brief Finds the variable with a given semantic
    /// @param stream Geometry stream. Ignored for inputs.
    [[nodiscard]] auto getSemanticInfo(dakt::string_view name,
                                       uint32t           index,
                                       IoSemanticType    type,
                                       uint32t stream) const -> dakt::optional<IoLocation>;

    /// @brief Changes the input primitive of a geometry shader, and the array size of its inputs
    ///        to match the new vertex count
    /// @returns Whether the shader declares an input primitive
    auto changeGsInputPrimitiveType(PrimitiveType primitiveType) -> bool;

    /// @brief Removes outputs that are not in the given set, and all code that only contributes
    ///        to them. Built-ins stay.
    /// @returns Whether anything was removed
    auto resolveUnusedOutputs(const IoMap& consumedOutputs) -> bool;

    /// @brief Adjusts outputs for transform feedback
    ///
    /// Outputs may be rewritten, replaced or removed, depending on whether they get written to a
    /// transform feedback buffer or are used in the rasterized stream.
    /// @param rasterizedStream Index of the stream, or a negative number for none
    /// @returns Whether all entries could be resolved
    auto resolveXfbOutputs(dakt::span<const IoXfbInfo> entries, int32t rasterizedStream) -> bool;

    /// @brief Moves patch constants of a hull or domain shader to locations that are not in use
    /// @param hullOutput Outputs of the hull shader
    /// @returns False if there are not enough locations
    auto resolvePatchConstantLocations(const IoMap& hullOutput) -> bool;

    /// @brief Changes locations and components of inputs to the ones of the output with the same
    ///        semantic. Inputs without such an output read zero. Built-ins stay.
    /// @returns Whether anything was changed
    auto resolveSemanticIo(const IoMap& prevStageOut) -> bool;

    /// @brief Makes inputs match the outputs of the previous stage
    ///
    /// Components that the previous stage does not write read zero. Inputs that are fully defined
    /// but incompatible with the output declaration are declared again. Can be used for vertex
    /// shader inputs as well. Should not be called if the stages are compatible.
    void resolveMismatchedIo(ShaderStage prevStage, const IoMap& prevStageOut);

    /// @brief Makes all regular pixel shader outputs vectors with four components, and writes zero
    ///        to the ones that are never written
    ///
    /// This gives well-defined behavior if the shader is used with an incompatible blend state.
    void resolveUnwrittenPsOutputs();

    /// @brief Replaces multisampled shader resources with single-sampled ones
    void demoteMultisampledSrv();

    /// @brief Sets flat interpolation for regular pixel shader inputs
    /// @param locationMask Locations of the inputs
    void enableFlatInterpolation(uint32t locationMask);

    /// @brief Sets sample interpolation for all pixel shader inputs that are not flat, which
    ///        enables sample rate shading
    void enableSampleInterpolation();

    /// @brief Swizzles render target outputs of a pixel shader
    ///
    /// Needed to support certain render target formats. The entry point is replaced with a
    /// function that calls the original one and then changes the outputs.
    /// @param swizzles Swizzle for each location
    /// @returns False if the shader has no entry point
    auto swizzleOutputs(dakt::span<const IoOutputSwizzle> swizzles) -> bool;

    /// @brief Replaces specialization constants with members of a constant buffer
    ///
    /// The member index is the specialization constant ID.
    /// @returns The constant buffer, or a null definition if there are no such constants
    auto lowerSpecConstantsToCbv(uint32t regSpace, uint32t regIndex) -> SsaDef;

  private:
    static constexpr uint32t kIoLocationCount = 32U;
    static constexpr uint32t kIoSlotCount     = 2U * kIoLocationCount;

    /// @brief What is known about one location between two stages
    struct OutputInfo {
        ScalarType         scalarType = ScalarType::kVoid;
        uint32t            arraySize  = 0U;
        InterpolationModes interpolation;
        /// Size of the output that starts at a component, or 0 if there is none
        dakt::array<uint32t, 4> componentCounts = {};
    };

    /// @brief Per-vertex locations, followed by per-patch ones
    using OutputInfoMap = dakt::array<OutputInfo, kIoSlotCount>;

    /// @brief Usage of an output location for transform feedback
    struct XfbLocation {
        uint32t buffer = 0U;
        /// Next free component, or nothing if the location is not in use
        dakt::optional<uint32t> component;
    };

    using XfbLocationMap = dakt::array<XfbLocation, kIoLocationCount>;

    /// @brief A scalar in an input variable
    struct InputScalar {
        SsaDef variable;
        /// Component index, or a null definition if the variable is a scalar
        SsaDef component;
    };

    Builder*    m_builder;

    SsaDef      m_entry_point;
    ShaderStage m_stage = ShaderStage::kNone;

    void        scalarizeInputLoads();
    void        scalarizeInputLoad(const Op& load);
    auto        appendToAddress(SsaDef ref, const Op& address, SsaDef index) -> SsaDef;

    /// @brief Adds what an input declares to the information about its location
    /// @returns Whether there is an output with all components of the input
    auto mergeInputInfo(const Op& input, OutputInfoMap& outputs) const -> bool;

    auto resolveMismatchedBuiltIn(ShaderStage              prevStage,
                                  const IoMap&             prevStageOut,
                                  const Builder::Iterator& op) -> Builder::Iterator;
    void resolveMismatchedLocation(uint32t slot, const OutputInfo& outputs);
    void resolveMismatchedIoVar(const Op& oldVar, uint32t oldComponent, InputScalar scalar);
    void rewriteLoadToScalar(const Op& load, bool hasComponent, InputScalar scalar);
    [[nodiscard]] auto loadsComponent(const Op& load, uint32t component) const -> bool;

    void               rewriteBuiltInInputToZero(const Op& input, uint32t firstComponent);
    void               zeroLoadOutOfBounds(const Op& load, uint32t arraySize);

    auto               emitXfbForOutput(dakt::span<const IoXfbInfo> entries,
                                        const Op&                   output,
                                        XfbLocationMap&             map) -> bool;
    void               emitXfbStores(const Op& output, SsaDef scalarOutput, uint32t componentIndex);
    [[nodiscard]] auto findXfbEntry(dakt::span<const IoXfbInfo> entries, const Op& output) const
      -> const IoXfbInfo*;
    [[nodiscard]] static auto allocXfbOutput(XfbLocationMap& map, uint32t buffer)
      -> dakt::pair<uint32t, uint32t>;

    auto               removeOutput(const Builder::Iterator& op) -> Builder::Iterator;
    void               demoteOutputToScratch(const Op& output, dakt::span<const SsaDef> uses);
    void               removeUnusedStreams();
    void               removeEmitsForUnusedStreams(uint32t streamMask);

    void               resolveUnwrittenPsOutput(SsaDef declaration);
    void               widenPsOutputUses(SsaDef declaration, bool isScalar);
    void               widenPsOutputLoad(SsaDef declaration, const Op& load, bool isScalar);
    void               widenPsOutputStore(SsaDef declaration, const Op& store, bool isScalar);
    [[nodiscard]] auto determineOutputStoreComponentMask(SsaDef declaration) const
      -> util::WriteMask;

    void swizzleOutput(const Op& output, const IoOutputSwizzle& swizzle);

    auto remapTessIoLocation(const Op& op, uint32t perPatchMask, uint32t perVertexMask) -> bool;

    void rewriteMultisampledDescriptorUses(SsaDef descriptor);

    void rewriteSpecConstantUse(const Op& use, const Op& constant, SsaDef cbv);

    [[nodiscard]] static auto getSlot(const IoLocation& location) noexcept -> uint32t;
    [[nodiscard]] static auto getStreamForIoVariable(const Op& op) -> uint32t;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

template <> struct std::hash<dakt::swvk::dxbc_spv::ir::IoXfbInfo> {
    [[nodiscard]] auto operator()(const dakt::swvk::dxbc_spv::ir::IoXfbInfo& xfb) const noexcept
      -> usize {
      using dakt::swvk::dxbc_spv::util::hashCombine;

      usize value = std::hash<std::string>()(xfb.semanticName);
      value       = hashCombine(value, xfb.semanticIndex);
      value       = hashCombine(value, xfb.componentMask);
      value       = hashCombine(value, xfb.stream);
      value       = hashCombine(value, xfb.buffer);
      value       = hashCombine(value, xfb.offset);
      value       = hashCombine(value, xfb.stride);
      return value;
    }
};

#endif // SWVK_DXBC_SPIRV_IR_PASSES_LOWER_IO_HXX
