/// @file shader_key.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Identifies a shader by stage, size and code hash
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_SHADER_KEY_HXX
#define SWVK_SWTOR_VK_SHADER_KEY_HXX

#include <core/config>

#include <array>
#include <span>
#include <string>

#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Shader hash
///
/// Folds a hash of the shader code, and optionally of its metadata, into 128 bits. Usable as a
/// key with @ref SwvkHash and @ref SwvkEq.
class SwvkShaderHash {

  public:
    constexpr SwvkShaderHash() noexcept = default;

    /// @param stage Shader stage
    /// @param codeSize Size of the shader code in bytes
    /// @param hash Hash of the code. Its size has to be a multiple of 4 bytes.
    /// @param metaHash Hash of the shader metadata, may be empty. Same size rule.
    SwvkShaderHash(VkShaderStageFlagBits    stage,
                   uint32t                  codeSize,
                   dakt::span<const uint8t> hash,
                   dakt::span<const uint8t> metaHash = {}) noexcept;

    [[nodiscard]] auto stage() const noexcept -> VkShaderStageFlagBits {
      return static_cast<VkShaderStageFlagBits>(m_stage);
    }

    /// @returns The stage as a short prefix, a dot, and the hash as 32 hexadecimal digits
    [[nodiscard]] auto toString() const -> dakt::string;

    [[nodiscard]] auto eq(const SwvkShaderHash& other) const noexcept -> bool;

    [[nodiscard]] auto hash() const noexcept -> usize;

  private:
    static constexpr uint32t kNoStage = ~0U;

    uint32t                  m_stage  = kNoStage;
    uint32t                  m_size   = 0U;
    dakt::array<uint32t, 4>  m_hash   = {};

    /// @brief Folds a byte string into the hash, 4 bytes at a time
    /// @param index Hash word to start with
    /// @returns Hash word to continue with
    auto fold(dakt::span<const uint8t> bytes, usize index) noexcept -> usize;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_SHADER_KEY_HXX
