/// @file shader_builtin.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Builds the shaders of built-in operations from shader IR
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_SHADER_BUILTIN_HXX
#define SWVK_SWTOR_VK_SHADER_BUILTIN_HXX

#include <core/config>

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/spirv/mapping.hxx>
#include <log/log.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Inputs of a built-in vertex shader
struct SwvkBuiltInVertexShader {
    /// Vertex index, a scalar uint
    dxbc_spv::ir::SsaDef vertexIndex;
    /// Instance index, a scalar uint
    dxbc_spv::ir::SsaDef instanceIndex;
    /// Unscaled vertex coordinate, a 2D float vector. 0 is the top-left corner of the viewport and
    /// 1 the bottom-right one.
    dxbc_spv::ir::SsaDef coord;
};

/// @brief Inputs of a built-in pixel shader
struct SwvkBuiltInPixelShader {
    /// Sample ID, a scalar uint. If a shader uses it, it runs once per sample.
    dxbc_spv::ir::SsaDef sampleId;
};

/// @brief Inputs of a built-in compute shader
struct SwvkBuiltInComputeShader {
    /// Global thread ID, a 3D uint vector
    dxbc_spv::ir::SsaDef globalId;
    /// Workgroup ID, a 3D uint vector
    dxbc_spv::ir::SsaDef groupId;
    /// Local thread ID, a 3D uint vector
    dxbc_spv::ir::SsaDef localId;
    /// Flattened local thread index, a scalar uint
    dxbc_spv::ir::SsaDef localIndex;
};

/// @brief Trivial resource mapping for built-in shaders
///
/// Bindings and push data layouts are explicit anyway, so all this needs to do is to sort out the
/// set index.
class SwvkBuiltInResourceMapping final : public dxbc_spv::spirv::ResourceMapping {

  public:
    /// @param layout Layout of the pipeline, only used during construction
    explicit SwvkBuiltInResourceMapping(const SwvkPipelineLayout* layout) noexcept
        : m_set_index(layout->usesSamplerHeap() ? 1U : 0U) {}

    [[nodiscard]] auto
    mapDescriptor(dxbc_spv::ir::ScalarType type, uint32t regSpace, uint32t regIndex)
      -> dxbc_spv::spirv::DescriptorBinding override;

    [[nodiscard]] auto mapPushData(dxbc_spv::ir::ShaderStageMask stages) -> uint32t override;

  private:
    uint32t m_set_index = 0U;
};

/// @brief Built-in shader builder
///
/// Provides common functionality to dynamically build IR shaders for built-in operations. The
/// functions that only add instructions do not need an object and are static.
///
/// Shaders must be built in such a way that no legalization passes need to be run, i.e. they must
/// be in SSA form and not use scoped control flow. It is however allowed to use vectorized
/// arithmetic, since @ref buildShader runs the scalarization pass.
///
/// One of @ref buildComputeShader, @ref buildPixelShader and @ref buildFullscreenVertexShader
/// has to be called first. It leaves the cursor of the IR builder inside of the entry point, and
/// everything else adds its code there.
class SwvkBuiltInShader {

  public:
    /// @param layout Layout of the pipeline, only used during construction
    /// @param name Name of the shader, for debugging. Also the name of the dumped file.
    SwvkBuiltInShader(const SwvkPipelineLayout* layout, dakt::string_view name)
        : m_resource_mapping(layout)
        , m_name(name) {}

    ~SwvkBuiltInShader()                                           = default;

    SwvkBuiltInShader(const SwvkBuiltInShader&)                    = delete;
    SwvkBuiltInShader(SwvkBuiltInShader&&)                         = delete;
    auto operator=(const SwvkBuiltInShader&) -> SwvkBuiltInShader& = delete;
    auto operator=(SwvkBuiltInShader&&) -> SwvkBuiltInShader&      = delete;

    /// @brief Creates empty compute shader template
    /// @param builder Shader builder
    /// @param groupSize Workgroup size
    /// @returns Compute shader inputs
    auto buildComputeShader(dxbc_spv::ir::Builder& builder, VkExtent3D groupSize) const
      -> SwvkBuiltInComputeShader;

    /// @brief Creates empty pixel shader template
    /// @param builder Shader builder
    /// @returns Pixel shader inputs
    auto buildPixelShader(dxbc_spv::ir::Builder& builder) const -> SwvkBuiltInPixelShader;

    /// @brief Creates vertex shader for full-screen triangle
    ///
    /// Already exports the position.
    /// @param builder Shader builder
    /// @returns Vertex shader inputs
    auto buildFullscreenVertexShader(dxbc_spv::ir::Builder& builder) const
      -> SwvkBuiltInVertexShader;

    /// @brief Declares an image SRV and loads its descriptor
    /// @param builder Shader builder
    /// @param binding Binding index
    /// @param name Debug name
    /// @param viewType Image view type
    /// @param viewFormat Expected format
    /// @param viewAspect Format aspect
    /// @param samples Expected sample count
    /// @returns The descriptor
    static auto declareImageSrv(dxbc_spv::ir::Builder& builder,
                                uint32t                binding,
                                dakt::string_view      name,
                                VkImageViewType        viewType,
                                VkFormat               viewFormat,
                                VkImageAspectFlagBits  viewAspect,
                                VkSampleCountFlagBits  samples) -> dxbc_spv::ir::SsaDef;

    /// @brief Declares a typed buffer SRV and loads its descriptor
    /// @param builder Shader builder
    /// @param binding Binding index
    /// @param name Debug name
    /// @param viewFormat Expected format
    /// @returns The descriptor
    static auto declareTexelBufferSrv(dxbc_spv::ir::Builder& builder,
                                      uint32t                binding,
                                      dakt::string_view      name,
                                      VkFormat               viewFormat) -> dxbc_spv::ir::SsaDef;

    /// @brief Declares a structured buffer SRV and loads its descriptor
    /// @param builder Shader builder
    /// @param binding Binding index
    /// @param name Debug name
    /// @param elementType Element type
    /// @returns The descriptor
    static auto declareBufferSrv(dxbc_spv::ir::Builder&  builder,
                                 uint32t                 binding,
                                 dakt::string_view       name,
                                 dxbc_spv::ir::BasicType elementType) -> dxbc_spv::ir::SsaDef;

    /// @brief Declares a write-only image UAV and loads its descriptor
    /// @param builder Shader builder
    /// @param binding Binding index
    /// @param name Debug name
    /// @param viewType Image view type
    /// @param viewFormat Expected format
    /// @returns The descriptor
    static auto declareImageUav(dxbc_spv::ir::Builder& builder,
                                uint32t                binding,
                                dakt::string_view      name,
                                VkImageViewType        viewType,
                                VkFormat               viewFormat) -> dxbc_spv::ir::SsaDef;

    /// @brief Declares a write-only typed buffer UAV and loads its descriptor
    /// @param builder Shader builder
    /// @param binding Binding index
    /// @param name Debug name
    /// @param viewFormat Expected format
    /// @returns The descriptor
    static auto declareTexelBufferUav(dxbc_spv::ir::Builder& builder,
                                      uint32t                binding,
                                      dakt::string_view      name,
                                      VkFormat               viewFormat) -> dxbc_spv::ir::SsaDef;

    /// @brief Declares a write-only structured buffer UAV and loads its descriptor
    /// @param builder Shader builder
    /// @param binding Binding index
    /// @param name Debug name
    /// @param elementType Element type
    /// @returns The descriptor
    static auto declareBufferUav(dxbc_spv::ir::Builder&  builder,
                                 uint32t                 binding,
                                 dakt::string_view       name,
                                 dxbc_spv::ir::BasicType elementType) -> dxbc_spv::ir::SsaDef;

    /// @brief Declares a sampler index and loads the sampler
    ///
    /// In built-in shaders, sampler indices are declared as @c uint32t since no more than one
    /// sampler should be required anyway, if any. The pipeline layout must use the sampler heap.
    /// @param builder Shader builder
    /// @param pushDataOffset Offset of the index in the push data, in bytes
    /// @param name Debug name
    /// @returns The descriptor
    static auto declareSampler(dxbc_spv::ir::Builder& builder,
                               uint32t                pushDataOffset,
                               dakt::string_view      name) -> dxbc_spv::ir::SsaDef;

    /// @brief Declares an input attachment and loads its descriptor
    /// @param builder Shader builder
    /// @param binding Binding index
    /// @param name Debug name
    /// @param attachment Render target index
    /// @param format Render target format
    /// @param samples Sample count
    /// @returns The descriptor
    static auto declareInputTarget(dxbc_spv::ir::Builder& builder,
                                   uint32t                binding,
                                   dakt::string_view      name,
                                   uint32t                attachment,
                                   VkFormat               format,
                                   VkSampleCountFlagBits  samples) -> dxbc_spv::ir::SsaDef;

    /// @brief Declares and loads push data parameter
    ///
    /// For graphics shaders, push data is unconditionally made visible to both vertex and fragment
    /// shaders for simplicity.
    /// @param builder Shader builder
    /// @param type Push data type
    /// @param pushDataOffset Push data offset, in bytes
    /// @param name Debug name
    /// @returns The value
    static auto declarePushData(dxbc_spv::ir::Builder&  builder,
                                dxbc_spv::ir::BasicType type,
                                uint32t                 pushDataOffset,
                                dakt::string_view       name) -> dxbc_spv::ir::SsaDef;

    /// @brief Declares and loads built-in input variable
    /// @param builder Shader builder
    /// @param type Variable type
    /// @param builtIn Built-in type
    /// @param interpolation Interpolation mode. Only used in pixel shaders, and for float types.
    /// @returns The value
    static auto declareBuiltInInput(dxbc_spv::ir::Builder&           builder,
                                    dxbc_spv::ir::BasicType          type,
                                    dxbc_spv::ir::BuiltIn            builtIn,
                                    dxbc_spv::ir::InterpolationModes interpolation = {})
      -> dxbc_spv::ir::SsaDef;

    /// @brief Declares and loads shader input variable
    ///
    /// Used to load vertex shader outputs in the pixel shader.
    /// @param builder Shader builder
    /// @param type Variable type
    /// @param location Location of the vertex shader output
    /// @param name Debug name
    /// @param interpolation Interpolation mode. Only used in pixel shaders, and for float types.
    /// @returns The value
    static auto declareInput(dxbc_spv::ir::Builder&           builder,
                             dxbc_spv::ir::BasicType          type,
                             uint32t                          location,
                             dakt::string_view                name,
                             dxbc_spv::ir::InterpolationModes interpolation = {})
      -> dxbc_spv::ir::SsaDef;

    /// @brief Declares a built-in output variable and stores the given value
    /// @param builder Shader builder
    /// @param builtIn Built-in to export
    /// @param value The value, whose type is used for the variable
    static void exportBuiltIn(dxbc_spv::ir::Builder& builder,
                              dxbc_spv::ir::BuiltIn  builtIn,
                              dxbc_spv::ir::SsaDef   value);

    /// @brief Declares an output variable and stores the given value
    ///
    /// Useful for built-in pixel shaders to write color output.
    /// @param builder Shader builder
    /// @param location Output location
    /// @param value The value, whose type is used for the variable
    /// @param name Debug name
    static void exportOutput(dxbc_spv::ir::Builder& builder,
                             uint32t                location,
                             dxbc_spv::ir::SsaDef   value,
                             dakt::string_view      name);

    /// @brief Emits manual bound check
    /// @param builder Shader builder
    /// @param coord Coordinate or index value
    /// @param size Size value
    /// @param dims Number of dimensions to consider
    /// @returns Condition that will be @c true if all checked dimensions of @p coord are less than
    ///          the corresponding @p size. Null if @p dims is 0.
    static auto emitBoundCheck(dxbc_spv::ir::Builder& builder,
                               dxbc_spv::ir::SsaDef   coord,
                               dxbc_spv::ir::SsaDef   size,
                               uint32t                dims) -> dxbc_spv::ir::SsaDef;

    /// @brief Emits conditional 'if' block
    ///
    /// Moves the cursor into the conditional block.
    /// @param builder Shader builder
    /// @param cond Condition that must be @c true to enter the block
    /// @returns Label of the merge block. Set the cursor to it to continue after the block.
    static auto emitConditionalBlock(dxbc_spv::ir::Builder& builder, dxbc_spv::ir::SsaDef cond)
      -> dxbc_spv::ir::SsaDef;

    /// @brief Extracts given number of dimensions from a vector
    /// @param builder Shader builder
    /// @param vector Input vector
    /// @param first First dimension to extract
    /// @param count Number of dimensions
    /// @returns Resulting scalar or vector
    static auto emitExtractVector(dxbc_spv::ir::Builder& builder,
                                  dxbc_spv::ir::SsaDef   vector,
                                  uint32t                first,
                                  uint32t                count) -> dxbc_spv::ir::SsaDef;

    /// @brief Concatenates two values to a vector
    /// @param builder Shader builder
    /// @param a First scalar or vector
    /// @param b Second scalar or vector
    /// @returns Concatenated vector
    static auto emitConcatVector(dxbc_spv::ir::Builder& builder,
                                 dxbc_spv::ir::SsaDef   a,
                                 dxbc_spv::ir::SsaDef   b) -> dxbc_spv::ir::SsaDef;

    /// @brief Replicates scalar into a vector
    /// @param builder Shader builder
    /// @param type Vector type
    /// @param value Scalar value
    /// @returns The vector, or the value itself if the type is a scalar
    static auto emitReplicateScalar(dxbc_spv::ir::Builder&  builder,
                                    dxbc_spv::ir::BasicType type,
                                    dxbc_spv::ir::SsaDef    value) -> dxbc_spv::ir::SsaDef;

    /// @brief Masks output vector for a given format
    ///
    /// Replaces all color components that are not part of the given format with zero.
    /// @param builder Shader builder
    /// @param format Format
    /// @param vector Vector
    /// @returns A scalar for depth or depth-stencil formats, otherwise a four-component vector
    static auto emitFormatVector(dxbc_spv::ir::Builder& builder,
                                 VkFormat               format,
                                 dxbc_spv::ir::SsaDef   vector) -> dxbc_spv::ir::SsaDef;

    /// @brief Builds function for linear to sRGB conversion
    ///
    /// Leaves the cursor where it is.
    /// @param builder Shader builder
    /// @param type Parameter and return type. If this is a four-component vector type, the last
    ///             component will be passed through unmodified.
    /// @returns Function that performs the conversion
    static auto buildLinearToSrgbFn(dxbc_spv::ir::Builder& builder, const dxbc_spv::ir::Type& type)
      -> dxbc_spv::ir::SsaDef;

    /// @brief Prints disassembled shader to the log
    ///
    /// Useful for debugging purposes.
    /// @param level Log level
    /// @param builder Shader builder
    static void printShader(LogLevel level, const dxbc_spv::ir::Builder& builder);

    /// @brief Builds SPIR-V shader
    ///
    /// Runs a minimal set of passes to eliminate unused inputs and converts the shader to SPIR-V.
    /// @param builder Shader builder. The passes change the shader.
    /// @returns SPIR-V binary
    [[nodiscard]] auto buildShader(dxbc_spv::ir::Builder& builder) -> dakt::vector<uint32t>;

    /// @brief Determines scalar type for Vulkan image formats
    /// @param format Vulkan format to check
    /// @param aspect Image aspect to check
    /// @returns @c kF32, @c kU32 or @c kI32, depending on the format. For depth aspects this is
    ///          always @c kF32, and @c kU32 for stencil.
    [[nodiscard]] static auto determineSampledType(VkFormat format, VkImageAspectFlagBits aspect)
      -> dxbc_spv::ir::ScalarType;

    /// @brief Determines resource kind for an image view type
    /// @param viewType Image view type
    /// @param samples Image sample count
    /// @returns Resource kind
    [[nodiscard]] static auto determineResourceKind(VkImageViewType       viewType,
                                                    VkSampleCountFlagBits samples)
      -> dxbc_spv::ir::ResourceKind;

  private:
    SwvkBuiltInResourceMapping m_resource_mapping;
    dakt::string               m_name;

    auto declareEntryPoint(dxbc_spv::ir::Builder& builder, dxbc_spv::ir::ShaderStage stage) const
      -> dxbc_spv::ir::SsaDef;

    void dumpShader(dakt::span<const uint32t> code) const;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_SHADER_BUILTIN_HXX
