/// @file sha1_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks SHA-1 against the FIPS 180 test vectors
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>

#include <sha1/sha1.hxx>
#include <sha1/util.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

struct Vector {
    dakt::string_view message;
    dakt::string_view digest;
};

constexpr dakt::string_view kOneBlock = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";

constexpr dakt::string_view kTwoBlocks =
  "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqk"
  "lmnopqrlmnopqrsmnopqrstnopqrstu";

constexpr dakt::string_view kSentence = "The quick brown fox jumps over the lazy dog";

constexpr auto              kVectors  = dakt::to_array<Vector>({
 {        .message = "", .digest = "da39a3ee5e6b4b0d3255bfef95601890afd80709"},
 {     .message = "abc", .digest = "a9993e364706816aba3e25717850c26c9cd0d89d"},
 { .message = kOneBlock, .digest = "84983e441c3bd26ebaae4aa1f95129e5e54670f1"},
 {.message = kTwoBlocks, .digest = "a49b2446a02c645bf419f995b67091253a04a259"},
 { .message = kSentence, .digest = "2fd4e1c67a2d28fced849ee1bb76e7391b93eb12"},
});

auto                        hash(dakt::string_view message) -> Sha1Hash {
  return Sha1Hash::compute(message.data(), message.size());
}

void checkVectors(test::Checker& checker) {
  for (const Vector& vector : kVectors) {
    checker.check(hash(vector.message).toString() == vector.digest, "test vector");
  }

  // One million repetitions of 'a', fed in uneven pieces to cross block boundaries
  constexpr usize    kMillion = 1'000'000U;
  constexpr usize    kPiece   = 997U;

  const dakt::string Piece(kPiece, 'a');
  Sha1Context        context;

  for (usize done = 0U; done < kMillion;) {
    const usize Count = dakt::min(kPiece, kMillion - done);
    context.update({static_cast<const uint8t*>(static_cast<const void*>(Piece.data())), Count});
    done += Count;
  }

  checker.check(Sha1Hash(context.finish()).toString() == "34aa973cd4c4daa4f61eeb2bdbad27316534016f",
                "one million 'a'");
}

void checkHash(test::Checker& checker) {
  constexpr dakt::string_view kMessage   = "abc";
  constexpr uint32t           kDword0    = 0x363E99A9U;
  constexpr uint32t           kDword4    = 0x9DD8D09CU;
  constexpr uint8t            kFirstByte = 0xA9U;

  const Sha1Hash              Abc        = hash(kMessage);

  // The digest starts a9 99 3e 36 and ends 9c d0 d8 9d; dwords are read little-endian
  checker.check(Abc.dword(0U) == kDword0 && Abc.dword(4U) == kDword4, "dword");
  checker.check(Abc.digest()[0] == kFirstByte && Abc.digest().size() == kSha1DigestSize, "digest");
  checker.check(Abc == hash(kMessage) && Abc != hash("abd") && Sha1Hash() != Abc, "comparison");
  checker.check(Sha1Hash().toString() == dakt::string(2U * kSha1DigestSize, '0'),
                "default is zero");

  const auto Chunks = dakt::to_array<Sha1Data>({
   {           .data = kMessage.data(), .size = 1U},
   {                   .data = nullptr, .size = 0U},
   {.data = kMessage.substr(1U).data(), .size = 2U},
  });
  checker.check(Sha1Hash::compute(dakt::span<const Sha1Data>(Chunks)) == Abc,
                "chunks hash like their concatenation");

  constexpr dakt::array<char, 3> kObject = {'a', 'b', 'c'};
  checker.check(Sha1Hash::compute(kObject) == Abc, "hashing an object representation");
}

auto run() -> int {
  test::Checker checker;

  checkVectors(checker);
  checkHash(checker);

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
