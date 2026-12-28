/// @file sha1.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief SHA-1 message digest
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SHA1_SHA1_HXX
#define SWVK_SHA1_SHA1_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <span>

#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Size of a SHA-1 digest in bytes
inline constexpr usize kSha1DigestSize = 20U;

/// @brief A SHA-1 digest, in the byte order the standard defines
using Sha1Digest                       = dakt::array<uint8t, kSha1DigestSize>;

/// @brief Incremental SHA-1 computation (FIPS 180-4)
///
/// Feed the message in any number of pieces with @ref update, then call @ref finish once.
class Sha1Context {

  public:
    /// @brief Appends bytes to the message
    constexpr void update(dakt::span<const uint8t> data) noexcept {
      m_length += data.size();

      while (!data.empty()) {
        const usize Count = dakt::min(data.size(), kBlockSize - m_buffered);
        dakt::ranges::copy(data.first(Count), dakt::span(m_buffer).subspan(m_buffered).begin());

        m_buffered += Count;
        data        = data.subspan(Count);

        if (m_buffered == kBlockSize) {
          transform();
          m_buffered = 0U;
        }
      }
    }

    /// @brief Pads the message and computes the digest
    ///
    /// The context must not be used afterwards.
    /// @returns The digest of everything passed to @ref update
    [[nodiscard]] constexpr auto finish() noexcept -> Sha1Digest {
      constexpr uint8t kPadMarker  = 0x80U;
      constexpr usize  kLengthSize = sizeof(uint64t);

      const uint64t    BitLength   = m_length * bit::kBitsPerByte;

      // One marker byte, zeros up to the last 8 bytes of a block, then the length in bits
      update(dakt::array{kPadMarker});

      while (m_buffered != kBlockSize - kLengthSize) {
        update(dakt::array<uint8t, 1>{});
      }

      dakt::array<uint8t, kLengthSize> length = {};
      storeBigEndian(dakt::span(length), BitLength);
      update(length);

      Sha1Digest digest = {};

      for (usize i = 0U; i < m_state.size(); i++) {
        storeBigEndian(dakt::span(digest).subspan(i * sizeof(uint32t), sizeof(uint32t)),
                       dakt::span(m_state)[i]);
      }

      return digest;
    }

  private:
    static constexpr usize                            kBlockSize    = 64U;
    static constexpr usize                            kScheduleSize = 80U;

    static constexpr usize                            kStateSize    = 5U;
    static constexpr dakt::array<uint32t, kStateSize> kInitialState = {
     0x67452301U,
     0xEFCDAB89U,
     0x98BADCFEU,
     0x10325476U,
     0xC3D2E1F0U,
    };

    dakt::array<uint32t, kStateSize> m_state   = kInitialState;

    /// Number of message bytes so far
    uint64t                         m_length   = 0U;
    dakt::array<uint8t, kBlockSize> m_buffer   = {};
    usize                           m_buffered = 0U;

    /// @brief Writes an integer with its most significant byte first, filling @p out
    template <typename T> static constexpr void storeBigEndian(dakt::span<uint8t> out, T value) {
      for (usize i = 0U; i < out.size(); i++) {
        const usize Shift = bit::kBitsPerByte * (out.size() - 1U - i);
        out[i]            = static_cast<uint8t>(value >> Shift);
      }
    }

    /// @brief Mixes the buffered block into the state
    constexpr void transform() noexcept {
      constexpr usize   kRoundsPerStage                 = 20U;
      constexpr uint32t kRotateA                        = 5U;
      constexpr uint32t kRotateB                        = 30U;

      // Round constants of the four stages
      constexpr dakt::array<uint32t, 4> kStageConstants = {
       0x5A827999U,
       0x6ED9EBA1U,
       0x8F1BBCDCU,
       0xCA62C1D6U,
      };

      // Offsets into the schedule that each new word is derived from
      constexpr usize                     kTap0    = 3U;
      constexpr usize                     kTap1    = 8U;
      constexpr usize                     kTap2    = 14U;
      constexpr usize                     kTap3    = 16U;

      dakt::array<uint32t, kScheduleSize> schedule = {};
      const dakt::span                    W(schedule);
      const dakt::span<const uint8t>      Block(m_buffer);

      for (usize i = 0U; i < kTap3; i++) {
        uint32t word = 0U;

        for (const uint8t Byte : Block.subspan(i * sizeof(uint32t), sizeof(uint32t))) {
          word = (word << bit::kBitsPerByte) | Byte;
        }

        W[i] = word;
      }

      for (usize i = kTap3; i < kScheduleSize; i++) {
        W[i] = dakt::rotl(W[i - kTap0] ^ W[i - kTap1] ^ W[i - kTap2] ^ W[i - kTap3], 1);
      }

      uint32t a = m_state[0];
      uint32t b = m_state[1];
      uint32t c = m_state[2];
      uint32t d = m_state[3];
      uint32t e = m_state[4];

      for (usize i = 0U; i < kScheduleSize; i++) {
        const usize Stage = i / kRoundsPerStage;
        uint32t     f     = b ^ c ^ d;

        if (Stage == 0U) {
          f = (b & c) | (~b & d);
        } else if (Stage == 2U) {
          f = (b & c) | (b & d) | (c & d);
        }

        const uint32t Next =
          dakt::rotl(a, kRotateA) + f + e + dakt::span(kStageConstants)[Stage] + W[i];

        e = d;
        d = c;
        c = dakt::rotl(b, kRotateB);
        b = a;
        a = Next;
      }

      m_state[0] += a;
      m_state[1] += b;
      m_state[2] += c;
      m_state[3] += d;
      m_state[4] += e;
    }
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SHA1_SHA1_HXX
