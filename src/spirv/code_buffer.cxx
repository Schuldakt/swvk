/// @file code_buffer.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Buffer for generating and editing SPIR-V code
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <bit>
#include <cstring>
#include <ios>
#include <istream>
#include <iterator>
#include <limits>
#include <ostream>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <spirv/code_buffer.hxx>
#include <spirv/include.hxx>
#include <spirv/instruction.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Reads a whole stream as 32-bit words. Bytes after the last complete word are ignored.
auto readWords(dakt::istream& stream) -> dakt::vector<uint32t> {
  // Reading to the end of the stream gives its length
  stream.ignore(dakt::numeric_limits<dakt::streamsize>::max());
  const dakt::streamsize Length = stream.gcount();

  stream.clear();
  stream.seekg(0, dakt::ios_base::beg);

  dakt::vector<char> buffer(static_cast<usize>(Length));
  stream.read(buffer.data(), Length);
  buffer.resize(static_cast<usize>(stream.gcount()));

  dakt::vector<uint32t> words(buffer.size() / sizeof(uint32t));
  dakt::memcpy(words.data(), buffer.data(), words.size() * sizeof(uint32t));
  return words;
}

} // namespace

SpirvCodeBuffer::SpirvCodeBuffer(uint32t size)
    : m_code(size)
    , m_ptr(size) {
}

SpirvCodeBuffer::SpirvCodeBuffer(dakt::span<const uint32t> code)
    : m_code(code.begin(), code.end())
    , m_ptr(code.size()) {
}

SpirvCodeBuffer::SpirvCodeBuffer(dakt::istream& stream)
    : SpirvCodeBuffer(readWords(stream)) {
}

SpirvCodeBuffer::SpirvCodeBuffer(dakt::vector<uint32t>&& data) noexcept
    : m_code(dakt::move(data))
    , m_ptr(m_code.size()) {
}

auto SpirvCodeBuffer::allocId() noexcept -> uint32t {
  // Index of the ID bound in the module header
  constexpr usize kBoundIdsOffset = 3U;

  if (m_code.size() <= kBoundIdsOffset) {
    return 0U;
  }

  return m_code[kBoundIdsOffset]++;
}

void SpirvCodeBuffer::append(const SpirvInstruction& ins) {
  const uint32t Length = ins.length();

  m_code.reserve(m_code.size() + Length);

  for (uint32t i = 0U; i < Length; i++) {
    m_code.push_back(ins.arg(i));
  }

  m_ptr += Length;
}

void SpirvCodeBuffer::append(const SpirvCodeBuffer& other) {
  m_code.insert(m_code.end(), other.m_code.begin(), other.m_code.end());
  m_ptr += other.m_code.size();
}

void SpirvCodeBuffer::putWord(uint32t word) {
  m_code.insert(dakt::next(m_code.begin(), static_cast<ptrdifft>(m_ptr)), word);
  m_ptr += 1U;
}

void SpirvCodeBuffer::putIns(spv::Op opCode, uint16t wordCount) {
  putWord(static_cast<uint32t>(opCode) | (uint32t{wordCount} << spv::WordCountShift));
}

void SpirvCodeBuffer::putInt32(uint32t word) {
  putWord(word);
}

void SpirvCodeBuffer::putInt64(uint64t value) {
  putWord(static_cast<uint32t>(value));
  putWord(static_cast<uint32t>(value >> bit::kBitsPerDword));
}

void SpirvCodeBuffer::putFloat32(float value) {
  putInt32(dakt::bit_cast<uint32t>(value));
}

void SpirvCodeBuffer::putFloat64(double value) {
  putInt64(dakt::bit_cast<uint64t>(value));
}

void SpirvCodeBuffer::putStr(dakt::string_view str) {
  constexpr uint32t kByteMask = 0xFFU;

  uint32t           word      = 0U;
  uint32t           nbit      = 0U;

  for (const char cUnit : str) {
    word |= (static_cast<uint32t>(cUnit) & kByteMask) << nbit;
    nbit += bit::kBitsPerByte;

    if (nbit == bit::kBitsPerDword) {
      putWord(word);
      word = 0U;
      nbit = 0U;
    }
  }

  // Commit current word. It holds the terminating null character, also when the string filled
  // the previous word completely.
  putWord(word);
}

void SpirvCodeBuffer::putHeader(uint32t version, uint32t boundIds) {
  putWord(spv::MagicNumber);
  putWord(version);
  putWord(0U); // Generator
  putWord(boundIds);
  putWord(0U); // Schema
}

void SpirvCodeBuffer::erase(usize size) {
  const auto First = dakt::next(m_code.begin(), static_cast<ptrdifft>(m_ptr));
  m_code.erase(First, dakt::next(First, static_cast<ptrdifft>(size)));
}

auto SpirvCodeBuffer::strLen(dakt::string_view str) noexcept -> uint32t {
  // Null-termination plus padding
  return static_cast<uint32t>((str.size() + sizeof(uint32t)) / sizeof(uint32t));
}

void SpirvCodeBuffer::store(dakt::ostream& stream) const {
  const void* pBytes = m_code.data();
  stream.write(static_cast<const char*>(pBytes), static_cast<dakt::streamsize>(size()));
}

DAKTLIB_END_NAMESPACE_SWVK
