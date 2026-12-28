/// @file shader_ir.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Shader object that holds translator IR and lowers it to SPIR-V for each pipeline
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_SHADER_IR_HXX
#define SWVK_SWTOR_VK_SHADER_IR_HXX

#include <core/config>

#include <atomic>
#include <ostream>
#include <span>
#include <string>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief IR shader properties
///
/// Stores some metadata that cannot be inferred from the IR, as well as the options that the
/// shader is compiled with. Together with the name of the shader, this is the key of the shader
/// cache.
struct SwvkIrShaderCreateInfo {
    /// Shader compile options
    SwvkShaderOptions options;
    /// Mask of user input locations to enable flat shading for
    uint32t            flatShadingInputs = 0U;

    [[nodiscard]] auto hash() const noexcept -> usize;

    [[nodiscard]] auto eq(const SwvkIrShaderCreateInfo& other) const noexcept -> bool;
};

/// @brief Source of an IR shader
///
/// Performs the initial shader conversion and provides a method for the shader implementation to
/// map resource registers to SWVK binding slots. Implemented by the frontend.
class SwvkIrShaderConverter : public RcObject {

  public:
    SwvkIrShaderConverter()                                                              = default;

    virtual ~SwvkIrShaderConverter()                                                     = default;

    SwvkIrShaderConverter(const SwvkIrShaderConverter&)                                  = delete;
    SwvkIrShaderConverter(SwvkIrShaderConverter&&)                                       = delete;
    auto operator=(const SwvkIrShaderConverter&) -> SwvkIrShaderConverter&               = delete;
    auto operator=(SwvkIrShaderConverter&&) -> SwvkIrShaderConverter&                    = delete;

    /// @brief Performs initial shader conversion
    ///
    /// Called at most once unless it throws, on any thread.
    /// @param builder Receives the shader. Empty when passed in.
    /// @throws SwvkError if the source cannot be converted
    virtual void convertShader(dxbc_spv::ir::Builder& builder)                           = 0;

    /// @brief Maps IR binding to internal resource index
    /// @param stage Shader stage
    /// @param type Descriptor type: @c kCbv, @c kSrv or @c kSampler
    /// @param regSpace Register space
    /// @param regIndex Register index
    /// @returns Binding slot of the resource
    [[nodiscard]] virtual auto determineResourceIndex(dxbc_spv::ir::ShaderStage stage,
                                                      dxbc_spv::ir::ScalarType  type,
                                                      uint32t                   regSpace,
                                                      uint32t regIndex) const -> uint32t = 0;

    /// @brief Dumps source to a file in the given directory
    /// @param path Directory to create the file in
    virtual void dumpSource(const dakt::string& path) const                              = 0;

    /// @brief Queries shader debug name
    /// @returns Shader debug name
    [[nodiscard]] virtual auto getDebugName() const -> dakt::string                      = 0;
};

/// @brief Shader in the IR of the shader translator
///
/// Converts the source, legalizes the IR and gathers metadata and bindings when something first
/// asks for them, or when @ref compile is called. All methods can be called from any thread.
///
/// Only vertex and pixel shaders are supported, since Direct3D 9 has no others.
class SwvkIrShader final : public SwvkShader {

  public:
    /// Descriptor set of the spec data buffer before bindings are mapped. Arbitrarily chosen
    /// number that we know we won't use anywhere else.
    static constexpr uint32t kSpecDataSet = 7U;

    /// @brief Creates a shader that is converted on demand
    /// @param info Shader properties
    /// @param converter The source. Released once the shader is converted.
    SwvkIrShader(const SwvkIrShaderCreateInfo& info, Rc<SwvkIrShaderConverter> converter);

    /// @brief Creates a shader from the results of an earlier conversion
    /// @param name Debug name
    /// @param info Shader properties
    /// @param metadata Result of @ref getShaderMetadata
    /// @param layout Result of @ref getLayout
    /// @param ir Result of @ref getSerializedIr
    SwvkIrShader(dakt::string                  name,
                 const SwvkIrShaderCreateInfo& info,
                 SwvkShaderMetadata            metadata,
                 SwvkPipelineLayoutBuilder     layout,
                 dakt::vector<uint8t>          ir);

    /// @brief Queries shader create info
    /// @returns Shader create info
    [[nodiscard]] auto getShaderCreateInfo() const noexcept -> const SwvkIrShaderCreateInfo& {
      return m_info;
    }

    /// @brief Queries shader metadata
    ///
    /// Converts the shader on demand.
    /// @returns Shader metadata
    [[nodiscard]] auto getShaderMetadata() -> SwvkShaderMetadata override;

    /// @brief Converts shader to internal IR
    void compile() override;

    /// @brief Lowers the shader to SPIR-V
    ///
    /// Rewrites binding IDs and potentially fixes up other parts of the code depending on
    /// pipeline state.
    /// @param bindings Binding map, or null to keep the bindings of the shader
    /// @param linkage Pipeline state info, or null if the state is not known yet. In that case
    ///        specialization constants are read from the spec data buffer.
    /// @returns SPIR-V code
    /// @throws SwvkError if the stored IR is damaged
    [[nodiscard]] auto getCode(const SwvkShaderBindingMap* bindings,
                               const SwvkShaderLinkage*    linkage) -> SpirvCodeBuffer override;

    /// @brief Queries shader binding layout
    ///
    /// Converts the shader on demand.
    /// @returns Pipeline layout builder
    [[nodiscard]] auto getLayout() -> SwvkPipelineLayoutBuilder override;

    /// @brief Dumps SPIR-V binary to a stream
    /// @param outputStream Stream to write to
    void dump(dakt::ostream& outputStream) override;

    /// @brief Queries serialized IR
    ///
    /// Converts the shader on demand.
    /// @returns The IR, valid as long as the shader exists
    [[nodiscard]] auto getSerializedIr() -> dakt::span<const uint8t>;

    /// @brief Retrieves debug name for this shader
    /// @returns Shader debug name
    [[nodiscard]] auto debugName() -> dakt::string override;

  private:
    /// Null once the shader is converted
    Rc<SwvkIrShaderConverter> m_base_ir;
    dakt::string              m_debug_name;

    SwvkIrShaderCreateInfo    m_info;
    SwvkPipelineLayoutBuilder m_layout;

    /// Held while the shader is converted
    Mutex                m_mutex;
    WorkPriority         m_priority;

    dakt::vector<uint8t> m_ir;
    /// Set once everything the conversion produces can be read
    dakt::atomic<bool> m_converted_ir = {false};

    SwvkShaderMetadata m_ir_metadata;

    /// @brief Converts the shader if that has not happened yet
    /// @param reason What needs the result, or null if the conversion was asked for explicitly
    void convertIr(const char* reason);

    void convertShader();

    void serializeIr(const dxbc_spv::ir::Builder& builder);

    void deserializeIr(dxbc_spv::ir::Builder& builder) const;

    /// @brief Adjusts inputs, outputs and specialization constants to the pipeline
    void lowerIo(dxbc_spv::ir::Builder& builder, const SwvkShaderLinkage* linkage) const;

    void dumpSpv(const dakt::string& path);
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_SHADER_IR_HXX
