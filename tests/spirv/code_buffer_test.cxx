/// @file code_buffer_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks SPIR-V code generation and instruction iteration against the DXVK encoding
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <span>
#include <sstream>
#include <string_view>
#include <vector>

#include <spirv/code_buffer.hxx>
#include <spirv/include.hxx>
#include <spirv/instruction.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr uint32t kVersion           = 0x00010600U;
constexpr uint32t kBoundIds          = 10U;

// Word offsets of the three instructions makeModule() writes after the header
constexpr uint32t kCapabilityOffset  = 5U;
constexpr uint32t kMemoryModelOffset = 7U;
constexpr uint32t kNameOffset        = 10U;
constexpr uint32t kMinorVersion      = 6U;

/// @returns The words of the buffer
auto words(const SpirvCodeBuffer& code) -> dakt::vector<uint32t> {
  const dakt::span<const uint32t> Words(code.data(), code.dwords());
  return {Words.begin(), Words.end()};
}

/// @returns The first word of an instruction, as the SPIR-V specification defines it
constexpr auto opWord(spv::Op op, uint32t wordCount) -> uint32t {
  constexpr uint32t kWordCountShift = 16U;
  return (wordCount << kWordCountShift) | static_cast<uint32t>(op);
}

void checkEncoding(test::Checker& checker) {
  constexpr uint64t kWide       = 0x1122334455667788ULL;
  constexpr uint32t kWideLow    = 0x55667788U;
  constexpr uint32t kWideHigh   = 0x11223344U;
  constexpr uint32t kOneFloat   = 0x3F800000U;
  constexpr uint32t kOneDoubleH = 0x3FF00000U;

  checker.check(spvVersion(1U, kMinorVersion) == kVersion, "spvVersion");

  SpirvCodeBuffer code;
  code.putInt32(1U);
  code.putInt64(kWide);
  code.putFloat32(1.0F);
  code.putFloat64(1.0);
  checker.check(words(code)
                  == dakt::vector<uint32t>{1U, kWideLow, kWideHigh, kOneFloat, 0U, kOneDoubleH},
                "literals are stored low word first");
  checker.check(code.dwords() == code.size() / sizeof(uint32t), "size is in bytes");

  // Strings are packed four bytes to a word, first character in the low byte, and always end
  // with at least one null byte
  constexpr uint32t kMain    = 0x6E69616DU;
  constexpr uint32t kGlslStd = 0x4C534C47U;
  constexpr uint32t kDotStd  = 0x6474732EU;
  constexpr uint32t kDot450  = 0x3035342EU;
  constexpr uint32t kTailA   = 0x61U;
  constexpr uint32t kTailAbc = 0x636261U;

  SpirvCodeBuffer   strings;
  strings.putStr("main");
  strings.putStr("a");
  strings.putStr("abc");
  strings.putStr("");
  strings.putStr("GLSL.std.450");
  checker.check(
    words(strings)
      == dakt::vector<uint32t>{kMain, 0U, kTailA, kTailAbc, 0U, kGlslStd, kDotStd, kDot450, 0U},
    "string encoding");
  checker.check(SpirvCodeBuffer::strLen("main")
                  == 2U
                  && SpirvCodeBuffer::strLen("abc")
                  == 1U
                  && SpirvCodeBuffer::strLen("")
                  == 1U
                  && SpirvCodeBuffer::strLen("GLSL.std.450")
                  == 4U,
                "strLen matches what putStr writes");
}

/// @brief Builds a small module: header, OpCapability, OpMemoryModel, OpName
auto makeModule() -> SpirvCodeBuffer {
  SpirvCodeBuffer code;
  code.putHeader(kVersion, kBoundIds);

  code.putIns(spv::OpCapability, 2U);
  code.putWord(spv::CapabilityShader);

  code.putIns(spv::OpMemoryModel, 3U);
  code.putWord(spv::AddressingModelLogical);
  code.putWord(spv::MemoryModelGLSL450);

  code.putIns(spv::OpName, static_cast<uint16t>(2U + SpirvCodeBuffer::strLen("main")));
  code.putWord(4U);
  code.putStr("main");
  return code;
}

void checkModule(test::Checker& checker) {
  SpirvCodeBuffer                 code = makeModule();

  const dakt::span<const uint32t> Header(code.data(), 5U);
  checker.check(Header[0] == spv::MagicNumber && Header[1] == kVersion && Header[3] == kBoundIds,
                "module header");

  checker.check(code.allocId() == kBoundIds && code.allocId() == kBoundIds + 1U,
                "allocId hands out the bound and raises it");
  checker.check(SpirvCodeBuffer().allocId() == 0U, "allocId without a header");

  dakt::vector<spv::Op> ops;
  dakt::vector<uint32t> offsets;
  dakt::string_view     name;

  for (auto iter = code.begin(); iter != SpirvCodeBuffer::end(); ++iter) {
    const SpirvInstruction Ins = *iter;
    ops.push_back(Ins.opCode());
    offsets.push_back(Ins.offset());

    if (Ins.opCode() == spv::OpName) {
      name = Ins.chr(2U);
    }
  }

  checker.check(ops == dakt::vector<spv::Op>{spv::OpCapability, spv::OpMemoryModel, spv::OpName},
                "iteration skips the header and visits every instruction");
  checker.check(offsets
                  == dakt::vector<uint32t>{kCapabilityOffset, kMemoryModelOffset, kNameOffset},
                "instruction offsets");
  checker.check(name == "main", "literal string argument");

  const SpirvInstruction Capability = *code.begin();
  checker.check(Capability.length()
                  == 2U
                  && Capability.arg(1U)
                  == spv::CapabilityShader
                  && Capability.arg(0U)
                  == opWord(spv::OpCapability, 2U),
                "instruction arguments");

  Capability.setArg(1U, spv::CapabilityGeometry);
  checker.check((*code.begin()).arg(1U) == spv::CapabilityGeometry, "setArg edits the buffer");

  const SpirvInstruction Last(dakt::span(code.data(), code.dwords()), kNameOffset);
  checker.check(Last.arg(code.dwords()) == 0U && Last.chr(code.dwords()) == nullptr,
                "arguments past the end of the module");

  SpirvCodeBuffer empty;
  checker.check(empty.begin() == SpirvCodeBuffer::end(), "empty buffer has no instructions");
}

void checkEditing(test::Checker& checker) {
  SpirvCodeBuffer code      = makeModule();
  const uint32t   Size      = code.dwords();

  // Insert an instruction in front of OpMemoryModel, then go back to appending
  constexpr usize kInsertAt = kMemoryModelOffset;
  code.beginInsertion(kInsertAt);
  code.putIns(spv::OpCapability, 2U);
  code.putWord(spv::CapabilityGeometry);
  checker.check(code.getInsertionPtr() == kInsertAt + 2U, "insertion pointer advances");
  checker.check(code.endInsertion() == kInsertAt + 2U && code.getInsertionPtr() == code.dwords(),
                "endInsertion returns to the end");

  dakt::vector<spv::Op> ops;
  for (auto iter = code.begin(); iter != SpirvCodeBuffer::end(); ++iter) {
    ops.push_back((*iter).opCode());
  }
  checker.check(ops
                  == dakt::vector<spv::Op>{
                    spv::OpCapability,
                    spv::OpCapability,
                    spv::OpMemoryModel,
                    spv::OpName,
                  },
                "inserted instruction is in place");

  code.beginInsertion(kInsertAt);
  code.erase(2U);
  code.endInsertion();
  checker.check(words(code) == words(makeModule()) && code.dwords() == Size,
                "erase removes the inserted words");

  SpirvCodeBuffer combined;
  combined.putHeader(kVersion, kBoundIds);
  for (auto iter = code.begin(); iter != SpirvCodeBuffer::end(); ++iter) {
    combined.append(*iter);
  }
  checker.check(words(combined) == words(code), "appending every instruction rebuilds the module");

  SpirvCodeBuffer twice = code;
  twice.append(code);
  checker.check(twice.dwords() == 2U * Size && twice.getInsertionPtr() == twice.dwords(),
                "appending a buffer");

  dakt::stringstream stream;
  code.store(stream);
  stream << 'x';
  SpirvCodeBuffer loaded(stream);
  checker.check(words(loaded) == words(code), "store and load, ignoring a trailing partial word");

  constexpr dakt::array<uint32t, 3> kRaw = {1U, 2U, 3U};
  checker.check(words(SpirvCodeBuffer(dakt::span(kRaw))) == dakt::vector<uint32t>{1U, 2U, 3U},
                "construction from existing code");
  checker.check(words(SpirvCodeBuffer(dakt::vector<uint32t>{4U}))
                  == dakt::vector<uint32t>{4U}
                  && SpirvCodeBuffer(3U).dwords()
                  == 3U,
                "construction from a vector and a size");
}

auto run() -> int {
  test::Checker checker;

  checkEncoding(checker);
  checkModule(checker);
  checkEditing(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
