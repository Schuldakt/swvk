/// @file code_buffer.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Buffer for generating and editing SPIR-V code
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SPIRV_CODE_BUFFER_HXX
#define SWVK_SPIRV_CODE_BUFFER_HXX

#include <core/config>

#include <istream>
#include <ostream>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <spirv/include.hxx>
#include <spirv/instruction.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Makes a SPIR-V version word
/// @param major Major version
/// @param minor Minor version
[[nodiscard]] constexpr auto spvVersion(uint32t major, uint32t minor) noexcept -> uint32t {
  return (major << bit::kBitsPerWord) | (minor << bit::kBitsPerByte);
}

/// @brief SPIR-V code buffer
///
/// Helper class for generating SPIR-V shaders. Stores arbitrary SPIR-V instructions in a
/// format that can be read by Vulkan drivers. Words are inserted at an insertion pointer, which
/// is at the end unless it has been moved with @ref beginInsertion.
class SpirvCodeBuffer {

  public:
    SpirvCodeBuffer() noexcept = default;

    /// @brief Creates a buffer of @p size zero words
    explicit SpirvCodeBuffer(uint32t size);

    /// @brief Creates a buffer with a copy of @p code
    explicit SpirvCodeBuffer(dakt::span<const uint32t> code);

    /// @brief Reads a whole stream. Bytes after the last complete word are ignored.
    explicit SpirvCodeBuffer(dakt::istream& stream);

    /// @brief Takes over @p data
    explicit SpirvCodeBuffer(dakt::vector<uint32t>&& data) noexcept;

    /// @returns The code, valid until the buffer is modified
    [[nodiscard]] auto data() noexcept -> uint32t* { return m_code.data(); }
    [[nodiscard]] auto data() const noexcept -> const uint32t* { return m_code.data(); }

    /// @returns Size of the code in 32-bit words
    [[nodiscard]] auto dwords() const noexcept -> uint32t {
      return static_cast<uint32t>(m_code.size());
    }

    /// @returns Size of the code in bytes
    [[nodiscard]] auto size() const noexcept -> usize { return m_code.size() * sizeof(uint32t); }

    /// @brief Iterates over the instructions of the module, after its header
    [[nodiscard]] auto        begin() noexcept -> SpirvInstructionIterator { return {m_code, 0U}; }
    [[nodiscard]] static auto end() noexcept -> SpirvInstructionIterator { return {}; }

    /// @brief Allocates a new ID
    ///
    /// Returns a new valid ID and increments the maximum ID count stored in the header.
    /// @returns The new ID, or 0 if the buffer has no header
    auto allocId() noexcept -> uint32t;

    /// @brief Appends an instruction at the end of the buffer
    void append(const SpirvInstruction& ins);

    /// @brief Appends the contents of another buffer at the end of this one
    void append(const SpirvCodeBuffer& other);

    /// @brief Inserts a single word at the insertion pointer
    void putWord(uint32t word);

    /// @brief Inserts the first word of an instruction
    /// @param opCode Op code
    /// @param wordCount Number of words of the instruction, this one included
    void putIns(spv::Op opCode, uint16t wordCount);

    /// @brief Inserts a 32-bit literal
    void putInt32(uint32t word);

    /// @brief Inserts a 64-bit literal, low word first
    void putInt64(uint64t value);

    /// @brief Inserts a 32-bit floating point literal
    void putFloat32(float value);

    /// @brief Inserts a 64-bit floating point literal
    void putFloat64(double value);

    /// @brief Inserts a literal string, with its terminating null character and padding
    void putStr(dakt::string_view str);

    /// @brief Inserts a module header
    /// @param version SPIR-V version, see @ref spvVersion
    /// @param boundIds Number of bound IDs
    void putHeader(uint32t version, uint32t boundIds);

    /// @brief Erases @p size words after the insertion pointer
    void erase(usize size);

    /// @returns Number of words @ref putStr inserts for @p str
    [[nodiscard]] static auto strLen(dakt::string_view str) noexcept -> uint32t;

    /// @brief Writes the code to a stream as raw bytes
    void store(dakt::ostream& stream) const;

    /// @returns The insertion pointer, as a word index
    [[nodiscard]] auto getInsertionPtr() const noexcept -> usize { return m_ptr; }

    /// @brief Moves the insertion pointer, so that code can be inserted in the middle
    void beginInsertion(usize ptr) noexcept { m_ptr = ptr; }

    /// @brief Moves the insertion pointer back to the end
    /// @returns The insertion pointer before the call
    auto endInsertion() noexcept -> usize { return dakt::exchange(m_ptr, m_code.size()); }

  private:
    dakt::vector<uint32t> m_code;
    usize                 m_ptr = 0U;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SPIRV_CODE_BUFFER_HXX
