/// @file builder.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Translates the intermediate representation to a SPIR-V module
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_SPIRV_BUILDER_HXX
#define SWVK_DXBC_SPIRV_SPIRV_BUILDER_HXX

#include <core/config>

#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/spirv/mapping.hxx>
#include <dxbc-spirv/spirv/types.hxx>
#include <spirv/include.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::spirv {

/// @brief SPIR-V lowering pass
///
/// Consumes the instructions of a legalized shader one by one and translates them to SPIR-V 1.6,
/// with optional extensions as given by the options.
///
/// Where a method below takes an instruction, it emits the code for this instruction and assigns
/// the resulting SPIR-V ID to its definition. IDs are called @c id, or @c somethingId, to tell
/// them apart from definitions of the intermediate representation.
class SpirvBuilder {
  public:
    static constexpr float kDefaultMaxTessFactor = 64.0F;

    struct Options {
        /// Whether to include debug names
        bool includeDebugNames  = true;
        /// Whether to use NV raw access chains for raw and structured buffer access
        bool nvRawAccessChains  = false;
        /// Whether dual-source blending is enabled. This affects output location mapping in
        /// fragment shaders only.
        bool dualSourceBlending = false;
        /// Whether FloatControls2 is fully supported
        bool floatControls2     = false;
        /// Supported rounding modes for the given float types
        ir::RoundModes supportedRoundModesF16;
        ir::RoundModes supportedRoundModesF32;
        ir::RoundModes supportedRoundModesF64;
        /// Supported denorm modes for the given float types
        ir::DenormModes supportedDenormModesF16;
        ir::DenormModes supportedDenormModesF32;
        ir::DenormModes supportedDenormModesF64;
        /// Supported signed zero / inf / nan preserve modes for legacy float control extensions
        bool supportsZeroInfNanPreserveF16 = false;
        bool supportsZeroInfNanPreserveF32 = false;
        bool supportsZeroInfNanPreserveF64 = false;
        /// Zero-initialize scratch variables. Useful in case games rely on undefined behaviour, but
        /// may cause performance issues in some cases.
        bool zeroInitializeScratch         = false;
        /// Maximum size for constant buffers. Larger buffers will be emitted as storage buffers
        /// instead. If 0, constant buffers can have any size.
        uint32t maxCbvSize                 = 0U;
        /// Maximum number of constant buffers. Excess buffers will be emitted as storage buffers,
        /// ordered by space and register numbers. If negative, the number of constant buffers is
        /// effectively unlimited.
        int32t maxCbvCount                 = -1;
        /// Maximum tessellation factor supported by the device
        float maxTessFactor                = kDefaultMaxTessFactor;
    };

    /// @param builder The shader. It must not change before the module is built.
    /// @param mapping Descriptor and push constant mapping, which is only used while the module is
    ///                built
    SpirvBuilder(const ir::Builder& builder DAKTLIB_LIFETIMEBOUND,
                 ResourceMapping& mapping   DAKTLIB_LIFETIMEBOUND,
                 const Options&             options);

    ~SpirvBuilder()                                      = default;

    SpirvBuilder(const SpirvBuilder&)                    = delete;
    SpirvBuilder(SpirvBuilder&&)                         = delete;
    auto operator=(const SpirvBuilder&) -> SpirvBuilder& = delete;
    auto operator=(SpirvBuilder&&) -> SpirvBuilder&      = delete;

    /// @brief Translates the shader. Must be called exactly once.
    void buildSpirvBinary();

    /// @returns The SPIR-V module
    [[nodiscard]] auto getSpirvBinary() const -> dakt::vector<uint32t>;

  private:
    /// Default floating point flags for each type
    struct FpModes {
        ir::OpFlags f16;
        ir::OpFlags f32;
        ir::OpFlags f64;
    };

    struct GeometryInfo {
        uint32t streamMask    = 0U;
        uint32t inputVertices = 0U;
    };

    struct TessControlInfo {
        /// Whether control point outputs are read back
        bool    needsIoBarrier      = false;
        uint32t invocationId        = 0U;
        uint32t controlPointFuncId  = 0U;
        uint32t patchConstantFuncId = 0U;
    };

    struct DrawParameterInfo {
        uint32t baseVertexId   = 0U;
        uint32t baseInstanceId = 0U;
    };

    /// Member of the push constant block
    struct PushDataMember {
        ir::SsaDef def;
        /// Member of the declared struct
        uint32t member = 0U;
        uint32t offset = 0U;
    };

    struct PushDataInfo {
        uint32t                      blockId = 0U;
        dakt::vector<PushDataMember> members;
    };

    /// Instructions that take part in the access to a buffer
    struct BufferAccess {
        const ir::Op*     op           = nullptr;
        const ir::Op*     descriptorOp = nullptr;
        const ir::Op*     dclOp        = nullptr;
        ir::SsaDef        address;
        spv::StorageClass storageClass = spv::StorageClassStorageBuffer;
    };

    /// Enough for a wrapper struct and four levels of nesting
    static constexpr usize kMaxAccessChainIndices = 5U;

    using AccessChainIndices                      = SmallVector<uint32t, kMaxAccessChainIndices>;

    static constexpr uint32t               kSpirvVersion = 0x10600U;

    const ir::Builder*                     m_builder;
    ResourceMapping*                       m_mapping;
    Options                                m_options;

    ir::ShaderStage                        m_stage = ir::ShaderStage::kNone;

    dakt::unordered_map<ir::Type, uint32t> m_types;
    /// Instructions that name a definition
    dakt::unordered_map<ir::SsaDef, ir::SsaDef>             m_debug_names;
    dakt::unordered_map<SpirvPointerTypeKey, uint32t>       m_ptr_types;
    dakt::unordered_map<SpirvFunctionTypeKey, uint32t>      m_func_types;
    dakt::unordered_map<SpirvImageTypeKey, uint32t>         m_image_types;
    dakt::unordered_map<SpirvConstant, uint32t>             m_constants;
    dakt::unordered_set<spv::Capability>                    m_enabled_caps;
    dakt::unordered_set<dakt::string_view>                  m_enabled_extensions;
    dakt::unordered_map<SpirvFunctionParameterKey, uint32t> m_func_param_ids;
    dakt::unordered_map<uint32t, uint32t>                   m_sampled_image_types;
    /// Types that the pointers to descriptors point to
    dakt::unordered_map<ir::SsaDef, uint32t> m_descriptor_types;
    /// Private variables that hold constant data
    dakt::unordered_map<ir::SsaDef, uint32t>      m_constant_vars;
    dakt::unordered_map<SpirvBdaTypeKey, uint32t> m_bda_types;
    /// Constant buffers that are declared as storage buffers
    dakt::unordered_set<ir::SsaDef> m_storage_buffer_cbvs;

    /// SPIR-V IDs, indexed by definition. 0 if none has been assigned yet.
    dakt::vector<uint32t> m_def_ids;
    uint32t               m_bound_ids = 1U;

    // Parts of the module, in order
    SpirvCode m_capabilities;
    SpirvCode m_extensions;
    SpirvCode m_imports;
    SpirvCode m_memory_model;
    SpirvCode m_entry_point;
    SpirvCode m_execution_modes;
    SpirvCode m_source;
    SpirvCode m_debug;
    SpirvCode m_decorations;
    SpirvCode m_declarations;
    SpirvCode m_code;

    uint32t   m_entry_point_id  = 0U;
    uint32t   m_glsl_ext_id     = 0U;
    uint32t   m_sampler_type_id = 0U;

    /// Label of the current block, or null outside of a block
    ir::SsaDef        m_block_label;

    FpModes           m_fp_mode;
    GeometryInfo      m_geometry;
    TessControlInfo   m_tess_control;
    DrawParameterInfo m_draw_params;
    PushDataInfo      m_push_data;

    // Module (builder.cxx)
    void processDebugNames();

    /// @brief Selects constant buffers that have to be declared as storage buffers
    void               demoteCbvs();
    [[nodiscard]] auto isStorageBufferCbv(const ir::Op& op) const -> bool;

    void               emitInstruction(const ir::Op& op);

    void               emitMemoryModel();
    void               emitEntryPoint(const ir::Op& op);
    void               emitHullShaderEntryPoint();
    void               emitSourceName(const ir::Op& op);

    void               emitSetFpMode(const ir::Op& op);
    void               emitRoundMode(ir::RoundMode mode, uint32t bitWidth);
    void               emitDenormMode(ir::DenormMode mode, uint32t bitWidth);
    void               emitSetCsWorkgroupSize(const ir::Op& op);
    void               emitSetGsInstances(const ir::Op& op);
    void               emitSetGsInputPrimitive(const ir::Op& op);
    void               emitSetGsOutputVertices(const ir::Op& op);
    void               emitSetGsOutputPrimitive(const ir::Op& op);
    void               emitSetPsDepthMode(const ir::Op& op);
    void               emitSetPsEarlyFragmentTest();
    void               emitSetTessPrimitive(const ir::Op& op);
    void               emitSetTessDomain(const ir::Op& op);
    void               emitSetTessControlPoints(const ir::Op& op);

    /// @brief Adds an execution mode to the entry point
    template <typename... Args> void addExecutionMode(spv::ExecutionMode mode, Args... args) {
      pushOp(m_execution_modes, spv::OpExecutionMode, m_entry_point_id, mode, args...);
    }

    /// @brief Adds a variable to the interface of the entry point
    void addEntryPointId(uint32t id);

    /// @brief Enables a capability and the extension that provides it
    /// @returns Whether the capability was not enabled before
    auto enableCapability(spv::Capability capability) -> bool;
    void enableExtension(dakt::string_view name);

    /// @returns ID of the GLSL extended instruction set
    [[nodiscard]] auto importGlslExt() -> uint32t;

    /// @brief Gives an ID the name of a definition, if it has one
    void emitDebugName(ir::SsaDef def, uint32t id);
    /// @brief Names a type after a resource. Names that come from a semantic are not used.
    void emitDebugTypeName(ir::SsaDef def, uint32t id, dakt::string_view suffix);
    void emitDebugMemberNames(ir::SsaDef def, uint32t structId);
    void emitDebugPushDataName(const PushDataMember& member, uint32t structId, uint32t memberIdx);

    void setDebugName(uint32t id, dakt::string_view name);
    void setDebugMemberName(uint32t id, uint32t member, dakt::string_view name);

    [[nodiscard]] auto isMultiStreamGs() const noexcept -> bool;

    // Declarations (builder_declare.cxx)
    void emitDclSpecConstant(const ir::Op& op);
    void emitDclPushData(const ir::Op& op);
    void emitDclLds(const ir::Op& op);
    void emitDclScratch(const ir::Op& op);
    void emitDclIoVar(const ir::Op& op);
    void emitDclBuiltInIoVar(const ir::Op& op);
    void emitDclXfb(const ir::Op& op);
    void emitDclSampler(const ir::Op& op);
    void emitDclCbv(const ir::Op& op);
    void emitDclSrvUav(const ir::Op& op);
    void emitDclUavCounter(const ir::Op& op);
    void emitDclInputTarget(const ir::Op& op);

    void emitDclPlainBuffer(const ir::Op& op, spv::StorageClass storageClass);
    void emitDclImage(const ir::Op& op, ir::ResourceKind kind);

    void emitInterpolationModes(uint32t id, ir::InterpolationModes modes);

    /// @brief Declares an input that vertex and instance indices are relative to
    /// @returns ID of the variable
    [[nodiscard]] auto emitBuiltInDrawParameter(spv::BuiltIn builtIn) -> uint32t;

    /// @brief Enables everything that a built-in needs
    /// @param varId ID of the variable
    [[nodiscard]] auto declareBuiltIn(ir::BuiltIn builtIn, uint32t varId) -> spv::BuiltIn;
    /// @copydoc declareBuiltIn
    [[nodiscard]] auto declarePixelBuiltIn(ir::BuiltIn builtIn) -> spv::BuiltIn;

    [[nodiscard]] auto declareImageDim(ir::ResourceKind kind, bool isUav) -> spv::Dim;
    [[nodiscard]] auto declareImageFormat(const ir::Op& uavOp) -> spv::ImageFormat;

    /// @brief Declares the variable for a descriptor, or for an array of them
    /// @param typeId Type of a single descriptor
    void defDescriptor(const ir::Op& op, uint32t typeId, spv::StorageClass storageClass);
    [[nodiscard]] auto mapDescriptor(const ir::Op& op) const -> DescriptorBinding;

    /// @returns Whether an input or output is the same for a whole tessellation patch
    [[nodiscard]] auto isPatchConstant(const ir::Op& op) const -> bool;

    // Types, constants and IDs (builder_type.cxx)
    [[nodiscard]] auto allocId() noexcept -> uint32t { return m_bound_ids++; }

    void               setIdForDef(ir::SsaDef def, uint32t id);
    [[nodiscard]] auto hasIdForDef(ir::SsaDef def) const -> bool;
    /// @returns ID for a definition, or 0 for the null definition. Allocates it if there is none.
    [[nodiscard]] auto getIdForDef(ir::SsaDef def) -> uint32t;
    /// @returns ID for an operand that is a definition
    [[nodiscard]] auto getIdForOperand(const ir::Op& op, uint32t index) -> uint32t;
    /// @brief Appends the IDs of all operands, which must all be definitions, to the code
    void               pushOperandIds(const ir::Op& op, uint32t firstIndex = 0U);

    [[nodiscard]] auto getIdForType(const ir::Type& type) -> uint32t;
    [[nodiscard]] auto getIdForType(ir::BasicType type) -> uint32t;
    [[nodiscard]] auto getIdForType(ir::ScalarType type) -> uint32t;

    /// @brief Declares a type. Scalars and vectors are only declared once.
    /// @param explicitLayout Whether to add offsets and strides
    /// @param dclOp Declaration that has the names of struct members, if any
    [[nodiscard]] auto
    defType(const ir::Type& type, bool explicitLayout, ir::SsaDef dclOp = ir::SsaDef()) -> uint32t;
    void defScalarType(ir::BasicType type, uint32t id);
    void defStructType(const ir::Type& type, uint32t id, bool explicitLayout, ir::SsaDef dclOp);
    void defArrayType(const ir::Type& type, uint32t id, bool explicitLayout, ir::SsaDef dclOp);

    /// @brief Declares a struct with a single member
    [[nodiscard]] auto defStructWrapper(uint32t typeId) -> uint32t;

    [[nodiscard]] auto getIdForPtrType(uint32t typeId, spv::StorageClass storageClass) -> uint32t;
    [[nodiscard]] auto getIdForFuncType(const SpirvFunctionTypeKey& key) -> uint32t;
    [[nodiscard]] auto getIdForImageType(const SpirvImageTypeKey& key) -> uint32t;
    [[nodiscard]] auto getIdForSamplerType() -> uint32t;
    [[nodiscard]] auto getIdForSampledImageType(uint32t imageTypeId) -> uint32t;
    [[nodiscard]] auto getIdForBdaType(const ir::Type& type, ir::UavFlags flags) -> uint32t;

    void               emitConstant(const ir::Op& op);
    void               emitUndef(const ir::Op& op);

    /// @param wordCount Number of constituents that are used
    [[nodiscard]] auto getIdForConstant(const SpirvConstant& constant, uint32t wordCount)
      -> uint32t;
    [[nodiscard]] auto getIdForConstantNull(const ir::Type& type) -> uint32t;

    // These read the literals of a constant, starting at the given operand index and advancing it
    [[nodiscard]] auto makeScalarConst(ir::ScalarType type, const ir::Op& op, uint32t& operandIndex)
      -> uint32t;
    [[nodiscard]] auto makeBasicConst(ir::BasicType type, const ir::Op& op, uint32t& operandIndex)
      -> uint32t;
    [[nodiscard]] auto makeConstant(const ir::Type& type, const ir::Op& op, uint32t& operandIndex)
      -> uint32t;

    /// @brief Makes a constant of a type that has one word
    [[nodiscard]] auto makeConstWord(ir::ScalarType type, uint32t word) -> uint32t;
    [[nodiscard]] auto makeConstBool(bool value) -> uint32t;
    [[nodiscard]] auto makeConstU32(uint32t value) -> uint32t;
    [[nodiscard]] auto makeConstF32(float value) -> uint32t;

    // Variables, buffers and memory (builder_memory.cxx)
    void emitPushDataLoad(const ir::Op& op);
    void emitConstantLoad(const ir::Op& op);
    void emitDescriptorLoad(const ir::Op& op);
    void emitBufferLoad(const ir::Op& op);
    void emitBufferStore(const ir::Op& op);
    void emitBufferQuery(const ir::Op& op);
    void emitBufferAtomic(const ir::Op& op);
    void emitMemoryLoad(const ir::Op& op);
    void emitMemoryStore(const ir::Op& op);
    void emitMemoryAtomic(const ir::Op& op);
    void emitCounterAtomic(const ir::Op& op);
    void emitLdsAtomic(const ir::Op& op);
    void emitPointer(const ir::Op& op);
    void emitLoadVariable(const ir::Op& op);
    void emitStoreVariable(const ir::Op& op);

    void emitPlainBufferLoad(const BufferAccess& access);
    void emitPlainBufferStore(const BufferAccess& access);

    /// @returns Whether the instruction needed special care and has been emitted
    [[nodiscard]] auto emitLoadBuiltIn(const ir::Op& op, ir::BuiltIn builtIn) -> bool;
    void               emitLoadDrawParameter(const ir::Op& op, uint32t baseVarId);
    void               emitLoadBuiltInConstant(const ir::Op& op, uint32t constantId);
    void               emitLoadSamplePosition(const ir::Op& op);

    /// @returns ID of the push constant block, which is declared on first use
    [[nodiscard]] auto getIdForPushDataBlock() -> uint32t;
    /// @returns ID of the private variable for constant data, which is declared on first use
    [[nodiscard]] auto getIdForConstantVar(const ir::Op& constantOp) -> uint32t;

    /// @brief Emits an atomic operation
    /// @param type Type of the variable
    /// @param id ID of the result
    /// @param operandDef Scalar or vector with the arguments, or a null definition
    void emitAtomic(const ir::Op&   op,
                    const ir::Type& type,
                    uint32t         id,
                    ir::SsaDef      operandDef,
                    uint32t         ptrId,
                    spv::Scope      scope);

    void emitLoad(uint32t typeId, uint32t id, uint32t ptrId, const SpirvMemoryOperands& operands);
    void emitStore(uint32t ptrId, uint32t valueId, const SpirvMemoryOperands& operands);

    /// @returns ID of a scalar address plus a constant offset
    [[nodiscard]] auto emitAddressOffset(ir::SsaDef def, uint32t offset) -> uint32t;

    /// @brief Emits an access chain
    /// @param baseType Type that the base pointer points to, without the wrapper
    /// @param address Scalar or vector with the indices, or a null definition
    /// @param offset Offset to add to the last index
    /// @param wrapped Whether the base type is the only member of a struct or array
    /// @returns ID of the pointer
    [[nodiscard]] auto emitAccessChain(spv::Op           op,
                                       spv::StorageClass storageClass,
                                       const ir::Type&   baseType,
                                       uint32t           baseId,
                                       ir::SsaDef        address,
                                       uint32t           offset,
                                       bool              wrapped) -> uint32t;

    /// @brief Appends the IDs of the indices for an access chain
    void pushAccessChainIndices(AccessChainIndices& indexIds, ir::SsaDef address, uint32t offset);

    /// @brief Emits the access chain for a load or store, the first two operands of which are the
    ///        variable and the address
    [[nodiscard]] auto emitVariableAccessChain(const ir::Op& op, bool wrapped) -> uint32t;

    /// @brief Emits the access chain for one scalar of a buffer access, or for all of it
    [[nodiscard]] auto emitBufferAccessChain(const BufferAccess& access, uint32t component)
      -> uint32t;
    /// @brief Emits an access chain relative to a pointer to physical memory
    [[nodiscard]] auto emitPointerAccessChain(const ir::Op& op, const ir::Op& ptrOp) -> uint32t;

    [[nodiscard]] auto useRawAccessChain(const BufferAccess& access) const -> bool;
    /// @param type Type to load or store
    [[nodiscard]] auto emitRawAccessChainNv(const BufferAccess& access, const ir::Type& type)
      -> uint32t;
    [[nodiscard]] auto emitRawElementAddress(const ir::Op& op, uint32t stride) -> uint32t;
    [[nodiscard]] auto emitStructuredByteOffset(const ir::Op& op, ir::Type type) -> uint32t;

    /// @returns Memory operands for a load or store through a pointer to physical memory
    [[nodiscard]] auto getPointerMemoryOperands(const ir::Op& op, const ir::Op& ptrOp) const
      -> SpirvMemoryOperands;

    /// @returns Value of a component of an address if it is known at compile time
    [[nodiscard]] auto getConstantIndex(const ir::Op& addressOp, uint32t component) const
      -> dakt::optional<uint32t>;

    /// @returns ID of the descriptor array index, or 0 if the resource is not an array
    [[nodiscard]] auto getDescriptorArrayIndex(const ir::Op& op) -> uint32t;
    [[nodiscard]] auto getDescriptorArraySize(const ir::Op& op) const -> uint32t;

    /// @brief Decorates an ID if the flags of the descriptor say that it is not uniform
    void decorateNonUniform(ir::OpFlags flags, uint32t id);

    /// @returns Scope in which other threads can access the resource
    [[nodiscard]] auto getUavCoherentScope(ir::UavFlags flags) const -> spv::Scope;

    /// @returns Type that results from indexing into a type
    [[nodiscard]] auto traverseType(ir::Type type, ir::SsaDef address) const -> ir::Type;

    // Images (builder_image.cxx)
    void emitImageLoad(const ir::Op& op);
    void emitImageStore(const ir::Op& op);
    void emitImageAtomic(const ir::Op& op);
    void emitImageSample(const ir::Op& op);
    void emitImageGather(const ir::Op& op);
    void emitImageComputeLod(const ir::Op& op);
    void emitImageQuerySize(const ir::Op& op);
    void emitImageQueryMips(const ir::Op& op);
    void emitImageQuerySamples(const ir::Op& op);
    void emitInputTargetLoad(const ir::Op& op);
    void emitCheckSparseAccess(const ir::Op& op);

    /// @brief Emits a read from a storage image, or a fetch from a sampled one
    /// @param op Instruction that loads from an image or typed buffer
    void emitImageRead(const ir::Op& op, uint32t coordId, const SpirvImageOperands& operands);

    /// @param uavOp Declaration of the storage image
    void emitImageWrite(const ir::Op& uavOp, uint32t imageId, uint32t coordId, uint32t valueId);

    /// @brief Emits an instruction that returns a property of an image
    void emitImageQuery(const ir::Op& op, spv::Op query, uint32t imageId);
    /// @brief Takes the size out of the result of a size query for an image with layers
    [[nodiscard]] auto emitImageSizeWithoutLayers(uint32t queryId, const ir::Type& sizeType)
      -> uint32t;

    /// @brief Emits an atomic operation on a texel
    void               emitTexelAtomic(const ir::Op& op, uint32t coordId, ir::SsaDef operandDef);

    [[nodiscard]] auto getImageDescriptorPointer(const ir::Op& op) -> uint32t;
    [[nodiscard]] auto emitSampledImage(ir::SsaDef imageDef, ir::SsaDef samplerDef) -> uint32t;
    /// @brief Appends the array layer, if there is one, to a coordinate vector
    [[nodiscard]] auto emitMergeImageCoordLayer(ir::SsaDef coordDef, ir::SsaDef layerDef)
      -> uint32t;

    void setUavImageReadOperands(SpirvImageOperands& operands,
                                 const ir::Op&       uavOp,
                                 const ir::Op&       loadOp) const;

    // Arithmetic, conversions and vectors (builder_arithmetic.cxx)
    void emitConvert(const ir::Op& op);
    void emitDerivative(const ir::Op& op);
    void emitCompositeExtract(const ir::Op& op);
    void emitCompositeConstruct(const ir::Op& op);
    void emitSimpleArithmetic(const ir::Op& op);
    void emitExtendedGlslArithmetic(const ir::Op& op);
    void emitExtendedIntArithmetic(const ir::Op& op);
    void emitFRcp(const ir::Op& op);
    void emitFRound(const ir::Op& op);
    void emitInterpolation(const ir::Op& op);

    /// @brief Reads a component of a vector without emitting code if it is already known
    [[nodiscard]] auto emitExtractComponent(ir::SsaDef vectorDef, uint32t index) -> uint32t;

    /// @brief Decorates the result of a floating point instruction with its math mode
    /// @param mask Fast math flags to add
    void emitFpMode(const ir::Op& op, uint32t id, uint32t mask = 0U);
    /// @returns Default floating point flags for the operands of an instruction
    [[nodiscard]] auto getDefaultFpMode(const ir::Op& op) const -> ir::OpFlags;

    // Functions, control flow and synchronization (builder_control_flow.cxx)
    void emitFunction(const ir::Op& op);
    void emitFunctionEnd();
    void emitFunctionCall(const ir::Op& op);
    void emitParamLoad(const ir::Op& op);
    void emitLabel(const ir::Op& op);
    void emitBranch(const ir::Op& op);
    void emitBranchConditional(const ir::Op& op);
    void emitSwitch(const ir::Op& op);
    void emitUnreachable();
    void emitReturn(const ir::Op& op);
    void emitPhi(const ir::Op& op);
    void emitBarrier(const ir::Op& op);
    void emitGsEmit(const ir::Op& op);
    void emitDemote();
    void emitRovLockBegin(const ir::Op& op);
    void emitRovLockEnd(const ir::Op& op);
    void emitDrain(const ir::Op& op);

    /// @brief Emits the merge instruction of the current block, if it needs one
    void emitStructuredInfo();

    // Properties of instructions

    /// @returns Whether a declaration is for a buffer that is accessed through pointers, as opposed
    ///          to a sampler, image or typed buffer
    [[nodiscard]] static auto declaresPlainBufferResource(const ir::Op& op) -> bool;

    /// @returns Kind of an SRV, UAV or input target
    [[nodiscard]] static auto getResourceKind(const ir::Op& op) -> ir::ResourceKind;

    [[nodiscard]] static auto getUavFlags(const ir::Op& op) -> ir::UavFlags;

    /// @returns SPIR-V fast math flags for the flags of an instruction
    [[nodiscard]] static auto getFpModeFlags(ir::OpFlags flags) -> uint32t;

    [[nodiscard]] static auto getAccessChainOp(const ir::Op& op) -> spv::Op;
};

} // namespace dxbc_spv::spirv

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_SPIRV_BUILDER_HXX
