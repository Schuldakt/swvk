/// @file shader_io.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Input and output variables of a shader stage
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_SHADER_IO_HXX
#define SWVK_SWTOR_VK_SHADER_IO_HXX

#include <core/config>

#include <string>

#include <spirv/include.hxx>
#include <swtor-vk/hash.hxx>
#include <util/bit.hxx>
#include <util/small_vector.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief I/O variable
struct SwvkShaderIoVar {
    /// Built-in. If the variable represents a user varying instead, this will be BuiltInMax.
    spv::BuiltIn builtIn             = spv::BuiltInMax;
    /// User varying location
    uint8t location                  = 0U;
    /// User varying component index
    uint8t componentIndex            = 0U;
    /// Component count or array size
    uint8t componentCount            = 0U;
    /// Whether the declaration is a patch constant. Only used in tessellation shaders.
    bool isPatchConstant             = false;
    /// Semantic name and index
    uint32t            semanticIndex = 0U;
    dakt::string       semanticName;

    [[nodiscard]] auto eq(const SwvkShaderIoVar& other) const noexcept -> bool {
      return builtIn
             == other.builtIn
             && location
             == other.location
             && componentIndex
             == other.componentIndex
             && componentCount
             == other.componentCount
             && isPatchConstant
             == other.isPatchConstant
             && semanticIndex
             == other.semanticIndex
             && semanticName
             == other.semanticName;
    }

    [[nodiscard]] auto hash() const noexcept -> usize {
      SwvkHashState state;
      state.add(static_cast<uint32t>(builtIn));
      state.add(uint32t{location});
      state.add(uint32t{componentIndex});
      state.add(uint32t{componentCount});
      state.add(static_cast<uint32t>(isPatchConstant));
      state.add(semanticIndex);
      state.add(bit::fnv1aHash(semanticName.data(), semanticName.size()));
      return state.value();
    }
};

/// @brief I/O variable set
///
/// Stores all input or output variables of a shader, ordered by built-in, location and
/// component index.
class SwvkShaderIo {

  public:
    [[nodiscard]] auto getVarCount() const noexcept -> uint32t {
      return static_cast<uint32t>(m_vars.size());
    }

    [[nodiscard]] auto getVar(uint32t index) const noexcept -> const SwvkShaderIoVar& {
      return m_vars[index];
    }

    /// @brief Adds a variable, keeping the set ordered
    void add(SwvkShaderIoVar var);

    /// @returns Bit mask of the user varying locations that the set uses
    [[nodiscard]] auto computeMask() const noexcept -> uint32t;

    /// @brief Checks whether the outputs of one stage satisfy the inputs of the next
    /// @param stage Stage that consumes the inputs
    /// @param inputs Inputs of that stage
    /// @param prevStage Stage that provides the outputs
    /// @param outputs Outputs of that stage
    /// @param matchSemantics Whether semantic names and indices have to match as well
    [[nodiscard]] static auto checkStageCompatibility(VkShaderStageFlagBits stage,
                                                      const SwvkShaderIo&   inputs,
                                                      VkShaderStageFlagBits prevStage,
                                                      const SwvkShaderIo&   outputs,
                                                      bool                  matchSemantics) -> bool;

    /// @brief Creates the variable set of a vertex stage that reads the given bindings
    /// @param bindingMask One bit per vertex input location
    [[nodiscard]] static auto forVertexBindings(uint32t bindingMask) -> SwvkShaderIo;

  private:
    static constexpr usize                      kEmbeddedVars = 32U;

    SmallVector<SwvkShaderIoVar, kEmbeddedVars> m_vars;

    [[nodiscard]] static auto isBuiltInInputGenerated(VkShaderStageFlagBits stage,
                                                      VkShaderStageFlagBits prevStage,
                                                      spv::BuiltIn builtIn) noexcept -> bool;

    [[nodiscard]] static auto orderBefore(const SwvkShaderIoVar& a,
                                          const SwvkShaderIoVar& b) noexcept -> bool;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_SHADER_IO_HXX
