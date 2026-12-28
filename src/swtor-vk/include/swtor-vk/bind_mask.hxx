/// @file bind_mask.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Bit mask with one bit per binding slot
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_BIND_MASK_HXX
#define SWVK_SWTOR_VK_BIND_MASK_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <span>
#include <type_traits>

#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Binding mask
///
/// Tracks one bit of state per resource slot, for instance which slots have a binding or which
/// ones have changed. All bindings are inactive at first.
///
/// No method checks the slot, except that @ref findNext accepts any number.
/// @tparam BindingCount Number of binding slots
template <uint32t BindingCount> class SwvkBindingSet {
    using MaskType = dakt::conditional_t<(BindingCount > bit::kBitsPerDword), uint64t, uint32t>;

    static constexpr MaskType kSetBit   = MaskType{1U};
    static constexpr MaskType kSetMask  = ~MaskType{0U};

    static constexpr uint32t  kBitCount = bit::kBitsOf<MaskType>;
    static constexpr uint32t  kIntCount = (BindingCount + kBitCount - 1U) / kBitCount;

    static_assert(BindingCount != 0U);

  public:
    /// @brief Tests whether a binding is active
    /// @param slot The binding ID
    /// @returns @c true if the binding is active
    [[nodiscard]] constexpr auto test(uint32t slot) const noexcept -> bool {
      return (m_slots[computeIntId(slot)] & (kSetBit << computeBitId(slot))) != 0U;
    }

    /// @brief Changes a single binding
    /// @param slot The binding ID
    /// @param value New binding state
    /// @returns @c true if the state has changed
    constexpr auto set(uint32t slot, bool value) noexcept -> bool {
      const uint32t  IntId = computeIntId(slot);
      const MaskType Mask  = kSetBit << computeBitId(slot);

      const MaskType Prev  = m_slots[IntId];
      const MaskType Next  = value ? Prev | Mask : Prev & ~Mask;

      m_slots[IntId]       = Next;
      return Prev != Next;
    }

    /// @brief Marks a binding as active
    /// @param slot The binding ID
    /// @returns @c true if the state has changed
    constexpr auto set(uint32t slot) noexcept -> bool { return set(slot, true); }

    /// @brief Marks a binding as inactive
    /// @param slot The binding ID
    /// @returns @c true if the state has changed
    constexpr auto clr(uint32t slot) noexcept -> bool { return set(slot, false); }

    /// @brief Marks all bindings as inactive
    constexpr void clear() noexcept { m_slots.fill(0U); }

    /// @brief Enables multiple bindings
    ///
    /// Leaves bindings outside of this range unaffected.
    /// @param first First binding to enable
    /// @param count Number of bindings to enable
    constexpr void setRange(uint32t first, uint32t count) noexcept {
      if (count == 0U) {
        return;
      }

      const uint32t  Last      = first + count - 1U;
      const uint32t  FirstInt  = computeIntId(first);
      const uint32t  LastInt   = computeIntId(Last);

      const MaskType FirstMask = kSetMask << computeBitId(first);
      const MaskType LastMask  = kSetMask >> (kBitCount - 1U - computeBitId(Last));

      if (FirstInt == LastInt) {
        m_slots[FirstInt] |= FirstMask & LastMask;
        return;
      }

      m_slots[FirstInt] |= FirstMask;
      m_slots[LastInt]  |= LastMask;

      dakt::ranges::fill(dakt::span(m_slots).subspan(FirstInt + 1U, LastInt - FirstInt - 1U),
                         kSetMask);
    }

    /// @brief Finds the next active binding
    ///
    /// Visits all active bindings with
    /// @code
    /// for (int32t i = set.findNext(0U); i >= 0; i = set.findNext(static_cast<uint32t>(i) + 1U))
    /// @endcode
    /// @param first First binding to consider
    /// @returns Binding ID, or -1 if none was found
    [[nodiscard]] constexpr auto findNext(uint32t first) const noexcept -> int32t {
      if (first >= BindingCount) [[unlikely]] {
        return -1;
      }

      uint32t  intId = computeIntId(first);
      MaskType mask  = m_slots[intId] & (kSetMask << computeBitId(first));

      while (mask == 0U && ++intId < kIntCount) {
        mask = m_slots[intId];
      }

      return mask != 0U ? static_cast<int32t>((kBitCount * intId) + bit::tzCnt(mask)) : -1;
    }

    [[nodiscard]] constexpr auto operator==(const SwvkBindingSet&) const noexcept -> bool = default;

  private:
    dakt::array<MaskType, kIntCount>    m_slots = {};

    [[nodiscard]] static constexpr auto computeIntId(uint32t slot) noexcept -> uint32t {
      if constexpr (kIntCount > 1U) {
        return slot / kBitCount;
      } else {
        return 0U;
      }
    }

    [[nodiscard]] static constexpr auto computeBitId(uint32t slot) noexcept -> uint32t {
      if constexpr (kIntCount > 1U) {
        return slot % kBitCount;
      } else {
        return slot;
      }
    }
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_BIND_MASK_HXX
