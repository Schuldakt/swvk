/// @file types.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Building blocks of SPIR-V code and look-up keys of the SPIR-V back end
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_SPIRV_TYPES_HXX
#define SWVK_DXBC_SPIRV_SPIRV_TYPES_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <cassert>
#include <functional>
#include <iterator>
#include <string_view>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/util/hash.hxx>
#include <spirv/include.hxx>
#include <util/bit.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::spirv {

/// Words of a part of a SPIR-V module
using SpirvCode = dakt::vector<uint32t>;

/// @returns First word of an instruction
/// @param length Number of words of the instruction, this one included
[[nodiscard]] constexpr auto makeOpcodeToken(spv::Op op, usize length) noexcept -> uint32t {
  return static_cast<uint32t>(op) | (static_cast<uint32t>(length) << spv::WordCountShift);
}

/// @returns Number of words of a literal string, with its terminating null character
[[nodiscard]] constexpr auto getStringWordCount(dakt::string_view string) noexcept -> usize {
  return (string.size() / sizeof(uint32t)) + 1U;
}

/// @brief Combines bits of a SPIR-V mask
///
/// The operators that the SPIR-V headers define return values that are not enumerators.
template <typename... Bits> [[nodiscard]] constexpr auto maskOf(Bits... bits) noexcept -> uint32t {
  return (static_cast<uint32t>(bits) | ...);
}

/// @brief Appends an instruction
///
/// The arguments of a function call are evaluated in an order that the compiler chooses. If more
/// than one of them allocates an ID, that order determines the IDs.
/// @param args Words after the first one. SPIR-V enums can be passed as they are.
template <typename... Args> void pushOp(SpirvCode& code, spv::Op op, Args... args) {
  code.push_back(makeOpcodeToken(op, 1U + sizeof...(args)));
  (code.push_back(static_cast<uint32t>(args)), ...);
}

/// @brief Appends a literal string, with its terminating null character and padding
inline void pushString(SpirvCode& code, dakt::string_view string) {
  uint32t word  = 0U;
  uint32t shift = 0U;

  for (const char cChar : string) {
    word  |= uint32t{static_cast<uint8t>(cChar)} << shift;
    shift += bit::kBitsPerByte;

    if (shift == bit::kBitsPerDword) {
      code.push_back(word);
      word  = 0U;
      shift = 0U;
    }
  }

  code.push_back(word);
}

/// @brief Key for pointer type look-up. Associates an existing type with a storage class.
struct SpirvPointerTypeKey {
    uint32t            baseTypeId   = 0U;
    spv::StorageClass  storageClass = spv::StorageClassUniformConstant;

    [[nodiscard]] auto operator==(const SpirvPointerTypeKey&) const noexcept -> bool = default;
};

/// @brief Key for image type look-up
struct SpirvImageTypeKey {
    uint32t  sampledTypeId     = 0U;
    spv::Dim dim               = spv::Dim1D;
    uint32t  arrayed           = 0U;
    uint32t  ms                = 0U;
    /// 1 for a sampled image, 2 for a storage image
    uint32t            sampled = 0U;
    spv::ImageFormat   format  = spv::ImageFormatUnknown;

    [[nodiscard]] auto operator==(const SpirvImageTypeKey&) const noexcept -> bool = default;
};

/// @brief Key for function type look-up
///
/// Consists of a return value type, which may be void, and a list of parameter types.
struct SpirvFunctionTypeKey {
    /// Number of parameters that are stored in the object itself
    static constexpr usize                    kMaxEmbeddedParams = 4U;

    ir::Type                                  returnType;
    SmallVector<ir::Type, kMaxEmbeddedParams> paramTypes;

    [[nodiscard]] auto operator==(const SpirvFunctionTypeKey& other) const noexcept -> bool {
      return returnType == other.returnType && dakt::ranges::equal(paramTypes, other.paramTypes);
    }
};

/// @brief Function parameter association
///
/// Used to generate a unique ID for a function parameter in a given function.
struct SpirvFunctionParameterKey {
    ir::SsaDef         funcDef;
    ir::SsaDef         paramDef;

    [[nodiscard]] auto operator==(const SpirvFunctionParameterKey&) const noexcept
      -> bool = default;
};

/// @brief Basic scalar or vector constant look-up structure for constant deduplication
struct SpirvConstant {
    spv::Op op                                                                      = spv::OpNop;
    uint32t typeId                                                                  = 0U;
    /// Literal words of a scalar, or IDs of the components of a vector
    dakt::array<uint32t, 4> constituents                                            = {};

    [[nodiscard]] auto      operator==(const SpirvConstant&) const noexcept -> bool = default;
};

/// @brief Key for look-up of pointers to physical memory
struct SpirvBdaTypeKey {
    ir::Type           type;
    ir::UavFlags       flags;

    [[nodiscard]] auto operator==(const SpirvBdaTypeKey& other) const noexcept -> bool {
      return type == other.type && flags == other.flags;
    }
};

/// @brief Memory operands of a load or store
class SpirvMemoryOperands {
  public:
    /// @brief Adds a flag that has no argument
    void addFlag(spv::MemoryAccessMask flag) noexcept { m_flags |= maskOf(flag); }

    /// @param alignment Guaranteed alignment of the pointer in bytes
    void setAlignment(uint32t alignment) noexcept {
      addFlag(spv::MemoryAccessAlignedMask);
      m_alignment = alignment;
    }

    /// @returns Number of words that @ref pushTo appends
    [[nodiscard]] auto getWordCount() const noexcept -> uint32t {
      if (m_flags == 0U) {
        return 0U;
      }

      return hasAlignment() ? 2U : 1U;
    }

    void pushTo(SpirvCode& code) const {
      if (m_flags == 0U) {
        return;
      }

      code.push_back(m_flags);

      if (hasAlignment()) {
        code.push_back(m_alignment);
      }
    }

  private:
    uint32t            m_flags     = 0U;
    uint32t            m_alignment = 0U;

    [[nodiscard]] auto hasAlignment() const noexcept -> bool {
      return (m_flags & maskOf(spv::MemoryAccessAlignedMask)) != 0U;
    }
};

/// @brief Image operands of an image instruction. All arguments are IDs.
class SpirvImageOperands {
  public:
    /// @brief Adds a flag that has no argument
    void addFlag(spv::ImageOperandsMask flag) noexcept { m_flags |= maskOf(flag); }

    void setLodBias(uint32t id) noexcept { set(spv::ImageOperandsBiasMask, Arg::kLodBias, id); }

    void setLodIndex(uint32t id) noexcept { set(spv::ImageOperandsLodMask, Arg::kLodIndex, id); }

    void setGradients(uint32t idX, uint32t idY) noexcept {
      set(spv::ImageOperandsGradMask, Arg::kGradX, idX);
      set(spv::ImageOperandsGradMask, Arg::kGradY, idY);
    }

    void setConstOffset(uint32t id) noexcept {
      set(spv::ImageOperandsConstOffsetMask, Arg::kConstOffset, id);
    }

    void setDynamicOffset(uint32t id) noexcept {
      set(spv::ImageOperandsOffsetMask, Arg::kDynamicOffset, id);
    }

    void setSample(uint32t id) noexcept { set(spv::ImageOperandsSampleMask, Arg::kSample, id); }

    void setMinLod(uint32t id) noexcept { set(spv::ImageOperandsMinLodMask, Arg::kMinLod, id); }

    /// @returns Whether the level of detail is given by an index or by derivatives
    [[nodiscard]] auto hasExplicitLod() const noexcept -> bool {
      return (m_flags & maskOf(spv::ImageOperandsLodMask, spv::ImageOperandsGradMask)) != 0U;
    }

    /// @returns Number of words that @ref pushTo appends
    [[nodiscard]] auto getWordCount() const noexcept -> usize {
      if (m_flags == 0U) {
        return 0U;
      }

      return m_args.size() + 1U - static_cast<usize>(dakt::ranges::count(m_args, 0U));
    }

    void pushTo(SpirvCode& code) const {
      if (m_flags != 0U) {
        code.push_back(m_flags);
        dakt::ranges::copy_if(
          m_args, dakt::back_inserter(code), [](uint32t id) -> bool { return id != 0U; });
      }
    }

  private:
    /// Arguments in the order in which SPIR-V stores them
    enum class Arg : uint8t {
      kLodBias,
      kLodIndex,
      kGradX,
      kGradY,
      kConstOffset,
      kDynamicOffset,
      kSample,
      kMinLod,
      kCount,
    };

    uint32t m_flags                                               = 0U;
    /// IDs of the arguments, 0 for those that are not used
    dakt::array<uint32t, dakt::to_underlying(Arg::kCount)> m_args = {};

    void set(spv::ImageOperandsMask flag, Arg arg, uint32t id) noexcept {
      assert(id != 0U);
      addFlag(flag);
      m_args[dakt::to_underlying(arg)] = id;
    }
};

} // namespace dxbc_spv::spirv

DAKTLIB_END_NAMESPACE_SWVK

template <> struct std::hash<dakt::swvk::dxbc_spv::spirv::SpirvPointerTypeKey> {
    [[nodiscard]] auto
    operator()(const dakt::swvk::dxbc_spv::spirv::SpirvPointerTypeKey& key) const noexcept
      -> usize {
      return dakt::swvk::dxbc_spv::util::hashCombine(key.baseTypeId,
                                                     static_cast<uint32t>(key.storageClass));
    }
};

template <> struct std::hash<dakt::swvk::dxbc_spv::spirv::SpirvFunctionTypeKey> {
    [[nodiscard]] auto
    operator()(const dakt::swvk::dxbc_spv::spirv::SpirvFunctionTypeKey& key) const noexcept
      -> usize {
      using TypeHash = std::hash<dakt::swvk::dxbc_spv::ir::Type>;

      usize value    = TypeHash()(key.returnType);

      for (const dakt::swvk::dxbc_spv::ir::Type& type : key.paramTypes) {
        value = dakt::swvk::dxbc_spv::util::hashCombine(value, TypeHash()(type));
      }

      return value;
    }
};

template <> struct std::hash<dakt::swvk::dxbc_spv::spirv::SpirvImageTypeKey> {
    [[nodiscard]] auto
    operator()(const dakt::swvk::dxbc_spv::spirv::SpirvImageTypeKey& key) const noexcept -> usize {
      using dakt::swvk::dxbc_spv::util::hashCombine;

      usize value = hashCombine(key.sampledTypeId, static_cast<uint32t>(key.dim));
      value       = hashCombine(value, key.arrayed);
      value       = hashCombine(value, key.ms);
      value       = hashCombine(value, key.sampled);
      return hashCombine(value, static_cast<uint32t>(key.format));
    }
};

template <> struct std::hash<dakt::swvk::dxbc_spv::spirv::SpirvFunctionParameterKey> {
    [[nodiscard]] auto
    operator()(const dakt::swvk::dxbc_spv::spirv::SpirvFunctionParameterKey& key) const noexcept
      -> usize {
      return dakt::swvk::dxbc_spv::util::hashCombine(key.funcDef.getId(), key.paramDef.getId());
    }
};

template <> struct std::hash<dakt::swvk::dxbc_spv::spirv::SpirvConstant> {
    [[nodiscard]] auto
    operator()(const dakt::swvk::dxbc_spv::spirv::SpirvConstant& constant) const noexcept -> usize {
      using dakt::swvk::dxbc_spv::util::hashCombine;

      usize value = hashCombine(static_cast<uint32t>(constant.op), constant.typeId);

      for (const uint32t Word : constant.constituents) {
        value = hashCombine(value, Word);
      }

      return value;
    }
};

template <> struct std::hash<dakt::swvk::dxbc_spv::spirv::SpirvBdaTypeKey> {
    [[nodiscard]] auto
    operator()(const dakt::swvk::dxbc_spv::spirv::SpirvBdaTypeKey& key) const noexcept -> usize {
      return dakt::swvk::dxbc_spv::util::hashCombine(
        std::hash<dakt::swvk::dxbc_spv::ir::Type>()(key.type), key.flags.raw());
    }
};

#endif // SWVK_DXBC_SPIRV_SPIRV_TYPES_HXX
