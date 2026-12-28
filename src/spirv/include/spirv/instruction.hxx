/// @file instruction.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Reads and edits single instructions of a SPIR-V module
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SPIRV_INSTRUCTION_HXX
#define SWVK_SPIRV_INSTRUCTION_HXX

#include <core/config>

#include <span>

#include <spirv/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief SPIR-V instruction
///
/// Helps parsing a single instruction, providing access to the op code, instruction length and
/// instruction arguments. It refers to the code it was created from and does not own it.
class SpirvInstruction {

  public:
    constexpr SpirvInstruction() noexcept = default;

    /// @param code The whole module
    /// @param offset Index of the first word of the instruction
    constexpr SpirvInstruction(dakt::span<uint32t> code, uint32t offset) noexcept
        : m_code(code)
        , m_offset(offset) {}

    /// @returns The op code
    [[nodiscard]] constexpr auto opCode() const noexcept -> spv::Op {
      return static_cast<spv::Op>(arg(0U) & spv::OpCodeMask);
    }

    /// @returns Length of the instruction in words, op code word included
    [[nodiscard]] constexpr auto length() const noexcept -> uint32t {
      return arg(0U) >> spv::WordCountShift;
    }

    /// @returns Index of the first word of the instruction within the module
    [[nodiscard]] constexpr auto offset() const noexcept -> uint32t { return m_offset; }

    /// @brief Argument value
    ///
    /// Retrieves an argument word. Note that some instructions take 64-bit arguments which require
    /// more than one word. Arguments start at index 1. Calling this method with an argument index
    /// of 0 will return the op code token.
    /// @param idx Argument index, starting at 1
    /// @returns The argument value, or 0 if the index is past the end of the module
    [[nodiscard]] constexpr auto arg(uint32t idx) const noexcept -> uint32t {
      const usize Index = usize{m_offset} + idx;
      return Index < m_code.size() ? m_code[Index] : 0U;
    }

    /// @brief Argument string
    /// @param idx Argument index, starting at 1
    /// @returns Pointer to the UTF-8 literal string that starts at this argument, or @c nullptr
    ///          if the index is past the end of the module
    [[nodiscard]] auto chr(uint32t idx) const noexcept -> const char* {
      const usize Index = usize{m_offset} + idx;

      if (Index >= m_code.size()) {
        return nullptr;
      }

      // SPIR-V stores strings in the bytes of consecutive words
      const void* pWords = m_code.subspan(Index).data();
      return static_cast<const char*>(pWords);
    }

    /// @brief Changes the value of an argument
    /// @param idx Argument index, starting at 1
    /// @param word New argument word
    constexpr void setArg(uint32t idx, uint32t word) const noexcept {
      const usize Index = usize{m_offset} + idx;

      if (Index < m_code.size()) {
        m_code[Index] = word;
      }
    }

  private:
    dakt::span<uint32t> m_code;
    uint32t             m_offset = 0U;
};

/// @brief SPIR-V instruction iterator
///
/// Convenient iterator that can be used to process raw SPIR-V shader code. Skips the module
/// header, and becomes equal to a default-constructed iterator at the end of the code.
class SpirvInstructionIterator {

  public:
    constexpr SpirvInstructionIterator() noexcept = default;

    /// @param code The whole module
    /// @param offset Index of the word to start at
    constexpr SpirvInstructionIterator(dakt::span<uint32t> code, uint32t offset) noexcept
        : m_code(code)
        , m_offset(code.empty() ? 0U : offset) {
      if (code.size() >= kHeaderSize && offset == 0U && code[0] == spv::MagicNumber) {
        advance(kHeaderSize);
      }
    }

    constexpr auto operator++() noexcept -> SpirvInstructionIterator& {
      advance(SpirvInstruction(m_code, m_offset).length());
      return *this;
    }

    constexpr auto operator++(int) noexcept -> SpirvInstructionIterator {
      const SpirvInstructionIterator Result = *this;
      ++*this;
      return Result;
    }

    [[nodiscard]] constexpr auto operator*() const noexcept -> SpirvInstruction {
      return {m_code, m_offset};
    }

    [[nodiscard]] constexpr auto operator==(const SpirvInstructionIterator& other) const noexcept
      -> bool {
      return m_code.data()
             == other.m_code.data()
             && m_code.size()
             == other.m_code.size()
             && m_offset
             == other.m_offset;
    }

  private:
    /// Number of words in a SPIR-V module header
    static constexpr uint32t kHeaderSize = 5U;

    dakt::span<uint32t>      m_code;
    uint32t                  m_offset = 0U;

    constexpr void           advance(uint32t n) noexcept {
      if (usize{m_offset} + n < m_code.size()) {
        m_offset += n;
      } else {
        m_code   = {};
        m_offset = 0U;
      }
    }
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SPIRV_INSTRUCTION_HXX
