/// @file shader_spirv.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Shader object that holds a SPIR-V module and patches it for each pipeline
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_SHADER_SPIRV_HXX
#define SWVK_SWTOR_VK_SHADER_SPIRV_HXX

#include <core/config>

#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <unordered_map>

#include <spirv/code_buffer.hxx>
#include <spirv/include.hxx>
#include <spirv/instruction.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief SPIR-V shader create info
struct SwvkSpirvShaderCreateInfo {
    /// Descriptor info. Only read while the shader is created.
    dakt::span<const SwvkBindingInfo> bindings;
    /// Flat shading input mask
    uint32t flatShadingInputs = 0U;
    /// Push data blocks
    SwvkPushDataBlock sharedPushData;
    SwvkPushDataBlock localPushData;
    /// Descriptor set and binding of global sampler heap
    SwvkShaderBinding samplerHeap;
    /// Descriptor set and binding of spec constant UBO
    SwvkShaderBinding specDataBuffer;
    /// Tess control patch vertex count
    uint32t patchVertexCount = 0U;
    /// Manually assigned debug name
    dakt::string debugName;
};

/// @brief SPIR-V shader
class SwvkSpirvShader final : public SwvkShader {

  public:
    /// @param info Properties of the shader that the code does not tell
    /// @param code The SPIR-V module
    /// @throws SwvkError if the module has no entry point of a supported stage
    SwvkSpirvShader(const SwvkSpirvShaderCreateInfo& info, SpirvCodeBuffer&& code);

    /// @brief Queries shader binding layout
    /// @returns Pipeline layout builder
    [[nodiscard]] auto getLayout() -> SwvkPipelineLayoutBuilder override;

    /// @brief Queries shader metadata
    /// @returns Shader metadata
    [[nodiscard]] auto getShaderMetadata() -> SwvkShaderMetadata override;

    /// @brief Does nothing, since SPIR-V is already compiled
    void compile() override;

    /// @brief Patches code using given info
    ///
    /// Rewrites binding IDs and potentially fixes up other parts of the code depending on
    /// pipeline state.
    /// @param bindings Binding map
    /// @param linkage Pipeline state info, or null if the state is not known yet. In that case
    ///        the spec data buffer stays a buffer.
    /// @returns SPIR-V code
    [[nodiscard]] auto getCode(const SwvkShaderBindingMap* bindings,
                               const SwvkShaderLinkage*    linkage) -> SpirvCodeBuffer override;

    /// @brief Dumps the SPIR-V binary, as it was before patching, to a stream
    /// @param outputStream Stream to write to
    void dump(dakt::ostream& outputStream) override;

    /// @brief Retrieves debug name for this shader
    /// @returns The name in the create info, else the source file name in the module, else the
    ///          cookie
    [[nodiscard]] auto debugName() -> dakt::string override;

  private:
    /// Maps the IDs of types, constants, variables and strings to the word index of their
    /// declaration
    using IdOffsets                   = dakt::unordered_map<uint32t, uint32t>;

    /// Member index of the decorations of an object that is not a structure member
    static constexpr int32t kNoMember = -1;

    /// @brief Decorations of an ID, or of one member of a structure type
    struct Decorations {
        int32t                       memberIndex = kNoMember;
        dakt::optional<uint32t>      location;
        dakt::optional<uint32t>      index;
        dakt::optional<uint32t>      component;
        dakt::optional<uint32t>      set;
        dakt::optional<uint32t>      binding;
        dakt::optional<uint32t>      stream;
        dakt::optional<spv::BuiltIn> builtIn;
        bool                         patch = false;
    };

    SwvkSpirvShaderCreateInfo                      m_info;

    SpirvCodeBuffer                                m_code;
    SwvkPipelineLayoutBuilder                      m_layout;

    dakt::string                                   m_debug_name;
    uint32t                                        m_push_data_struct_id = 0U;

    SwvkShaderMetadata                             m_code_metadata;

    dakt::unordered_multimap<uint32t, Decorations> m_decorations;

    /// @brief Reads everything that is needed to compile pipelines from the code
    void gatherMetadata();

    void handleCapability(spv::Capability capability) noexcept;

    void handleExecutionMode(spv::ExecutionMode mode) noexcept;

    /// @param ins The decoration instruction
    /// @param member Structure member index, or @ref kNoMember
    /// @param baseArg Index of the argument with the decoration type
    void handleDecoration(const SpirvInstruction& ins, int32t member, uint32t baseArg);

    /// @brief Uses a string in the code as debug name
    void handleDebugName(const IdOffsets& idOffsets, uint32t stringId);

    /// @brief Handles input and output variables and push data blocks
    void handleVariable(const IdOffsets& idOffsets, const SpirvInstruction& ins);

    /// @brief Adds an input or output, or a member of one, to the metadata
    void handleIoVariable(const IdOffsets&        idOffsets,
                          const SpirvInstruction& type,
                          spv::StorageClass       storage,
                          uint32t                 id,
                          int32t                  member);

    void addPushData();

    /// @brief Marks the spec constant that an access chain into the spec data buffer reads
    void handleSpecDataAccess(const IdOffsets& idOffsets, const SpirvInstruction& ins);

    [[nodiscard]] auto isSpecDataBuffer(const SpirvInstruction& variable) const -> bool;

    /// @returns Whether variables that are not patch constants have one element per vertex
    [[nodiscard]] auto isPerVertexArray(spv::StorageClass storage) const noexcept -> bool;

    [[nodiscard]] auto usesSpecDataBuffer() const noexcept -> bool;

    [[nodiscard]] auto getDecorations(uint32t id, int32t member) const -> const Decorations&;

    void               patchResourceBindingsAndIoLocations(SpirvCodeBuffer&            code,
                                                           const SwvkShaderBindingMap& bindings,
                                                           const SwvkShaderLinkage*    linkage) const;

    void patchDecoration(const SpirvInstruction& ins, const SwvkShaderBindingMap& bindings) const;

    /// @brief Moves output location 1 to location 0, index 1
    void patchDualSourceBlending(SpirvCodeBuffer&        code,
                                 const IdOffsets&        idOffsets,
                                 const SpirvInstruction& ins) const;

    /// @brief Replaces the spec data buffer with specialization constants
    void lowerSpecDataBufferToConstants(SpirvCodeBuffer& code) const;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_SHADER_SPIRV_HXX
