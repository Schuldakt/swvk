/// @file constant_copy_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the packing of shader constants against a model of it
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include <d3d9/constant_copy.hxx>
#include <support/check.hxx>
#include <util/bit.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr usize kConstants = 256U;
constexpr usize kMaskSize  = kConstants / bit::kBitsPerDword;

using ConstantMask         = dakt::array<uint32t, kMaskSize>;

/// @brief Buffer for 16-byte aligned constants that starts out filled with a pattern
class ConstantMemory {

  public:
    ConstantMemory() { m_data.fill(kPattern); }

    [[nodiscard]] auto first(usize size) -> dakt::span<dakt::byte> {
      return dakt::span(m_data).first(size);
    }

    /// @returns The object at an index, if the memory is an array of them
    template <typename T> [[nodiscard]] auto read(usize index) const -> T {
      T value = {};
      dakt::memcpy(&value, dakt::span(m_data).subspan(index * sizeof(T)).data(), sizeof(T));
      return value;
    }

    /// @returns Whether nothing was written from an offset on
    [[nodiscard]] auto isUntouched(usize offset) const -> bool {
      return dakt::ranges::all_of(dakt::span(m_data).subspan(offset),
                                  [](dakt::byte value) -> bool { return value == kPattern; });
    }

    /// @returns Whether a range of bytes is zero
    [[nodiscard]] auto isZero(usize offset, usize size) const -> bool {
      return dakt::ranges::all_of(dakt::span(m_data).subspan(offset, size),
                                  [](dakt::byte value) -> bool { return value == dakt::byte{}; });
    }

  private:
    static constexpr dakt::byte kPattern{0xCDU};
    /// Room for all constants and some padding
    static constexpr usize kSize = (kConstants + 16U) * sizeof(Vector4);

    alignas(sizeof(Vector4)) dakt::array<dakt::byte, kSize> m_data = {};
};

/// @brief Sequence of numbers that are spread over all bit patterns
class Sequence {

  public:
    auto next() noexcept -> uint32t {
      constexpr uint32t kStep        = 0x9E37'79B1U;
      constexpr uint32t kMultiplier  = 0x85EB'CA6BU;
      constexpr uint32t kShift       = 15U;

      m_state                       += kStep;
      const uint32t Mixed            = (m_state ^ (m_state >> kShift)) * kMultiplier;
      return Mixed ^ (Mixed >> kShift);
    }

  private:
    uint32t m_state = 0U;
};

auto isSet(const ConstantMask& mask, usize index) -> bool {
  return ((mask[index / bit::kBitsPerDword] >> (index % bit::kBitsPerDword)) & 1U) != 0U;
}

/// @returns A mask with runs of set and clear bits
auto makeMask(Sequence& sequence) -> ConstantMask {
  ConstantMask mask = {};

  for (uint32t& dword : mask) {
    // All bits, no bits, single bits and runs of bits
    switch (sequence.next() % 4U) {
      case 0U: dword = dakt::numeric_limits<uint32t>::max(); break;
      case 1U: dword = 0U; break;
      case 2U: dword = sequence.next(); break;
      default: dword = ~0U << (sequence.next() % bit::kBitsPerDword); break;
    }
  }

  return mask;
}

/// @returns Float constants that can be told apart
auto makeFloats(float base) -> dakt::vector<Vector4> {
  dakt::vector<Vector4> result;

  for (usize i = 0U; i < kConstants; i++) {
    const float fValue = base + static_cast<float>(i);
    result.emplace_back(fValue, -fValue, fValue + fValue, 1.0F);
  }

  return result;
}

void checkTrivialLayout(test::Checker& checker) {
  constexpr uint32t              kCount = 10U;

  const D3D9ConstantBufferLayout Empty;
  checker.check(Empty.getRanges().empty()
                  && Empty.computeConstantCount(kCount)
                  == 0U
                  && !Empty.findConstant(0U).has_value(),
                "empty layout");
  checker.check(D3D9ConstantBufferLayout(0U).getRanges().empty(), "layout for no constants");

  const D3D9ConstantBufferLayout Layout(kCount);
  checker.check(Layout.getRanges().size()
                  == 1U
                  && Layout.getRanges()[0].eq({.count = kCount})
                  && Layout.computeConstantCount(0U)
                  == kCount
                  && !Layout.isDynamicallyIndexed(),
                "layout with all constants");
  checker.check(
    Layout.findConstant(kCount - 1U) == kCount - 1U && !Layout.findConstant(kCount).has_value(),
    "constants keep their index");
}

/// @brief Checks a layout that holds the constants of a mask without gaps
void checkStaticLayout(test::Checker& checker, const ConstantMask& mask) {
  const D3D9ConstantBufferLayout Layout{dakt::span<const uint32t>(mask)};
  uint32t                        count = 0U;
  bool                           found = true;

  for (uint32t i = 0U; i < kConstants; i++) {
    const dakt::optional<uint32t> Index = Layout.findConstant(i);

    if (isSet(mask, i)) {
      found  = found && Index == count;
      count += 1U;
    } else {
      found = found && !Index.has_value();
    }
  }

  checker.check(found, "used constants are packed in order");
  checker.check(
    Layout.computeConstantCount(0U) == count && Layout.computeConstantCount(kConstants) == count,
    "the size is the number of used constants");

  // Ranges are merged across dwords, so no range continues the one before it
  const auto Ranges = Layout.getRanges();
  bool       merged = true;

  for (usize i = 1U; i < Ranges.size(); i++) {
    merged = merged && Ranges[i].srcIndex > Ranges[i - 1U].srcIndex + Ranges[i - 1U].count;
  }

  checker.check(merged, "ranges are as long as possible");

  // Copy them
  const dakt::vector<Vector4>  Floats = makeFloats(1.0F);
  const D3D9ConstantBufferCopy Copy(Layout, {}, {});
  const usize                  Size = Copy.getAllocationSizes(0U).floatBufferSize;
  ConstantMemory               memory;

  D3D9ConstantBufferCopyArgs   args;
  args.floatBuffer   = memory.first(Size);
  args.constFloatApi = Floats;
  Copy.copyConstantData(args);

  bool  copied = Size == count * sizeof(Vector4) && memory.isUntouched(Size);
  usize index  = 0U;

  for (usize i = 0U; i < kConstants; i++) {
    if (isSet(mask, i)) {
      copied  = copied && memory.read<Vector4>(index) == Floats[i];
      index  += 1U;
    }
  }

  checker.check(copied, "used constants are copied, and nothing past the end of the buffer");
}

/// @brief Checks a layout that keeps all constants in place, with shader-defined ones among them
void checkDynamicLayout(test::Checker&      checker,
                        const ConstantMask& useMask,
                        const ConstantMask& defMask,
                        uint32t             maxCount,
                        uint32t             floatCount) {
  constexpr float                          kDefBase = 1000.0F;

  const dakt::vector<Vector4>              Api      = makeFloats(1.0F);
  const dakt::vector<Vector4>              Defined  = makeFloats(kDefBase);
  dakt::vector<D3D9ImmediateFloatConstant> defData;
  uint32t                                  minCount = 0U;

  for (usize i = 0U; i < useMask.size(); i++) {
    if (useMask[i] != 0U) {
      const auto Base = static_cast<uint32t>(i) * bit::kBitsPerDword;
      minCount        = dakt::min(Base + bit::tzCnt(useMask[i]) + 1U, maxCount);
    }
  }

  // In reverse order, and with a second definition that has to be ignored
  for (uint32t i = kConstants; i != 0U; i--) {
    if (isSet(defMask, i - 1U)) {
      defData.push_back({.index = i - 1U, .value = Defined[i - 1U]});
      defData.push_back({.index = i - 1U, .value = Vector4()});

      if (i <= maxCount) {
        minCount = dakt::max(minCount, i);
      }
    }
  }

  const D3D9ConstantBufferLayout Layout(maxCount, useMask, defData);
  checker.check(Layout.isDynamicallyIndexed() && !Layout.findConstant(0U).has_value(),
                "constants of a dynamic layout cannot be looked up");
  checker.check(Layout.computeConstantCount(0U)
                  == minCount
                  && Layout.computeConstantCount(kConstants)
                  == maxCount,
                "smallest and largest size");

  const uint32t                Count = dakt::clamp(floatCount, minCount, maxCount);
  const D3D9ConstantBufferCopy Copy(Layout, {}, {});
  const usize                  Size       = Copy.getAllocationSizes(floatCount).floatBufferSize;
  const usize                  PaddedSize = Size + (4U * sizeof(Vector4));
  ConstantMemory               memory;

  D3D9ConstantBufferCopyArgs   args;
  args.floatBuffer        = memory.first(PaddedSize);
  args.constFloatApi      = Api;
  args.floatConstantCount = floatCount;
  Copy.copyConstantData(args);

  bool copied = Size == Count * sizeof(Vector4);

  for (usize i = 0U; i < Count; i++) {
    copied = copied && memory.read<Vector4>(i) == (isSet(defMask, i) ? Defined[i] : Api[i]);
  }

  checker.check(copied, "constants of a dynamic layout");
  checker.check(memory.isZero(Size, PaddedSize - Size) && memory.isUntouched(PaddedSize),
                "the rest of the buffer is cleared");
}

void checkLayouts(test::Checker& checker) {
  constexpr int kRounds = 2'000;

  Sequence      sequence;

  checkStaticLayout(checker, {});
  checkDynamicLayout(checker, {}, {}, kConstants, 0U);

  for (int i = 0; i < kRounds; i++) {
    const ConstantMask UseMask    = makeMask(sequence);
    const ConstantMask DefMask    = makeMask(sequence);
    const uint32t      MaxCount   = (sequence.next() % kConstants) + 1U;
    const uint32t      FloatCount = sequence.next() % kConstants;

    checkStaticLayout(checker, UseMask);
    checkDynamicLayout(checker, UseMask, DefMask, MaxCount, FloatCount);
    checkDynamicLayout(checker, UseMask, {}, MaxCount, FloatCount);
  }
}

void checkNanFlush(test::Checker& checker) {
  constexpr float              kNan      = dakt::numeric_limits<float>::quiet_NaN();
  constexpr float              kInfinity = dakt::numeric_limits<float>::infinity();
  constexpr float              kTwo      = 2.0F;

  const dakt::array            Floats    = {Vector4(kNan, 1.0F, -kNan, -0.0F),
                                            Vector4(kInfinity, -kInfinity, kTwo, kNan)};
  const D3D9ConstantBufferCopy Copy(D3D9ConstantBufferLayout(Floats.size()), {}, {});
  constexpr usize              kSize = sizeof(Floats);

  using Bits                         = dakt::array<uint32t, 4>;

  ConstantMemory             kept;
  D3D9ConstantBufferCopyArgs args;
  args.floatBuffer   = kept.first(kSize);
  args.constFloatApi = Floats;
  Copy.copyConstantData(args);
  checker.check(kept.read<Bits>(0U)
                  == dakt::bit_cast<Bits>(Floats[0])
                  && kept.read<Bits>(1U)
                  == dakt::bit_cast<Bits>(Floats[1]),
                "constants are copied bit by bit");

  ConstantMemory             flushed;
  D3D9ConstantBufferCopyArgs flushArgs;
  flushArgs.floatBuffer   = flushed.first(kSize);
  flushArgs.constFloatApi = Floats;
  flushArgs.flushNan      = true;
  Copy.copyConstantData(flushArgs);
  checker.check(flushed.read<Bits>(0U)
                  == dakt::bit_cast<Bits>(Vector4(0.0F, 1.0F, 0.0F, -0.0F))
                  && flushed.read<Bits>(1U)
                  == dakt::bit_cast<Bits>(Vector4(kInfinity, -kInfinity, kTwo, 0.0F)),
                "only NaN is replaced");
}

void checkIntsAndBools(test::Checker& checker) {
  constexpr dakt::array<uint32t, 1> kIntMask = {0b1011U};
  constexpr usize                   kPadding = 64U;
  constexpr dakt::array             kInts    = {
   Vector4i(1, 2, 3, 4), Vector4i(-1, -2, -3, -4), Vector4i(0, 0, 0, 1), Vector4i(4, 3, 2, 1)};
  constexpr dakt::array<uint32t, 8> kBools = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U};

  // From one dword to all of them: sizes that are not a multiple of a vector are padded as well
  for (uint32t bools = 1U; bools <= kBools.size(); bools++) {
    const D3D9ConstantBufferCopy Copy({},
                                      D3D9ConstantBufferLayout{dakt::span<const uint32t>(kIntMask)},
                                      D3D9ConstantBufferLayout(bools));
    const D3D9ConstantBufferSizes Sizes = Copy.getAllocationSizes(0U);

    checker.check(Sizes.floatBufferSize
                    == 0U
                    && Sizes.intBufferSize
                    == 3U
                    * sizeof(Vector4i)
                    && Sizes.boolBufferSize
                    == bools
                    * sizeof(uint32t),
                  "buffer sizes");

    ConstantMemory             intMemory;
    ConstantMemory             boolMemory;
    D3D9ConstantBufferCopyArgs args;
    args.intBuffer    = intMemory.first(Sizes.intBufferSize + kPadding);
    args.boolBuffer   = boolMemory.first(kPadding);
    args.constIntApi  = kInts;
    args.constBoolApi = kBools;
    Copy.copyConstantData(args);

    checker.check(intMemory.read<Vector4i>(0U)
                    == kInts[0]
                    && intMemory.read<Vector4i>(1U)
                    == kInts[1]
                    && intMemory.read<Vector4i>(2U)
                    == kInts[3]
                    && intMemory.isZero(Sizes.intBufferSize, kPadding)
                    && intMemory.isUntouched(Sizes.intBufferSize + kPadding),
                  "integer constants");

    bool copied = true;

    for (usize i = 0U; i < bools; i++) {
      copied = copied && boolMemory.read<uint32t>(i) == kBools[i];
    }

    checker.check(copied
                    && boolMemory.isZero(Sizes.boolBufferSize, kPadding - Sizes.boolBufferSize)
                    && boolMemory.isUntouched(kPadding),
                  "boolean constants");
  }
}

void checkRegistry(test::Checker& checker) {
  constexpr uint32t              kCount = 16U;
  constexpr uint32t              kOther = 8U;

  const D3D9ConstantBufferLayout Layout(kCount);
  const D3D9ConstantBufferLayout Smaller(kOther);

  const auto*                    pFirst  = D3D9ConstantBufferCopy::getOrCreate(Layout, {}, {});
  const auto*                    pSecond = D3D9ConstantBufferCopy::getOrCreate(Smaller, {}, {});
  const auto*                    pThird  = D3D9ConstantBufferCopy::getOrCreate({}, Layout, {});

  checker.check(pFirst != pSecond && pFirst != pThird && pSecond != pThird,
                "different layouts have their own objects");
  checker.check(D3D9ConstantBufferCopy::getOrCreate(D3D9ConstantBufferLayout(kCount), {}, {})
                  == pFirst
                  && pFirst->getLayout(D3D9ConstantType::kFloat).eq(Layout)
                  && pThird->getLayout(D3D9ConstantType::kInt).eq(Layout)
                  && pThird->getLayout(D3D9ConstantType::kBool).eq({}),
                "equal layouts share one");

  // Layouts that only differ in the value of a shader-defined constant
  const auto Defined = [](float value) -> D3D9ConstantBufferLayout {
    const dakt::array Data = {
     D3D9ImmediateFloatConstant{.index = 1U, .value = Vector4(value)}
    };
    return {kCount, {}, Data};
  };

  checker.check(Defined(1.0F).eq(Defined(1.0F))
                  && Defined(1.0F).hash()
                  == Defined(1.0F).hash()
                  && !Defined(0.0F).eq(Defined(-0.0F))
                  && Defined(0.0F).hash()
                  != Defined(-0.0F).hash(),
                "shader-defined constants are compared bit by bit");
}

auto run() -> int {
  test::Checker checker;

  checkTrivialLayout(checker);
  checkLayouts(checker);
  checkNanFlush(checker);
  checkIntsAndBools(checker);
  checkRegistry(checker);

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
