/// @file sampler_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks sampler keys, and samplers and their pool on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_sampler.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/sampler.hxx>
#include <util/error.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake                         = test::fake::sampler;
namespace fake_descriptor              = test::fake::descriptor;
namespace fake_memory                  = test::fake::memory;

using Words                            = dakt::array<uint32t, 4>;
using Color                            = dakt::array<float, 4>;
using Chain                            = dakt::vector<VkStructureType>;

constexpr VkComponentMapping kIdentity = {
 .r = VK_COMPONENT_SWIZZLE_IDENTITY,
 .g = VK_COMPONENT_SWIZZLE_IDENTITY,
 .b = VK_COMPONENT_SWIZZLE_IDENTITY,
 .a = VK_COMPONENT_SWIZZLE_IDENTITY,
};

constexpr Color   kRed         = {1.0F, 0.0F, 0.0F, 1.0F};
constexpr Color   kTransparent = {0.0F, 0.0F, 0.0F, 0.0F};
constexpr Color   kOpaqueBlack = {0.0F, 0.0F, 0.0F, 1.0F};
constexpr Color   kOpaqueWhite = {1.0F, 1.0F, 1.0F, 1.0F};

constexpr uint32t kPoolSize    = 2'048U;

// The size and layout of upstream's key, which is hashed and compared as eight 32-bit words
constexpr usize kKeySize       = 32U;
static_assert(sizeof(SwvkSamplerKey) == kKeySize);
static_assert(dakt::is_trivially_copyable_v<SwvkSamplerKey>);
static_assert(SwvkSamplerPool::kMaxSamplerCount == kPoolSize);
static_assert(!dakt::is_copy_constructible_v<SwvkSampler>);
static_assert(!dakt::is_copy_constructible_v<SwvkSamplerPool>);
static_assert(!dakt::is_move_constructible_v<SwvkSamplerPool>);

/// @brief A member of the packed key and the bits where upstream has it
struct Field {
    void  (*set)(SwvkSamplerProperties& properties, uint32t value) = nullptr;
    Words words                                                    = {};
};

// clang-format off
constexpr auto kFields = dakt::to_array<Field>({
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.minFilter = value; }, .words = {0x00000001U, 0U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.magFilter = value; }, .words = {0x00000002U, 0U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.mipMode = value; }, .words = {0x00000004U, 0U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.anisotropy = value; }, .words = {0x000000F8U, 0U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.addressU = value; }, .words = {0x00000700U, 0U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.addressV = value; }, .words = {0x00003800U, 0U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.addressW = value; }, .words = {0x0001C000U, 0U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.hasBorder = value; }, .words = {0x00020000U, 0U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.lodBias = value; }, .words = {0xFFFC0000U, 0U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.minLod = value; }, .words = {0U, 0x00000FFFU, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.maxLod = value; }, .words = {0U, 0x00FFF000U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.compareEnable = value; }, .words = {0U, 0x01000000U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.compareOp = value; }, .words = {0U, 0x0E000000U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.reduction = value; }, .words = {0U, 0x30000000U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.pixelCoord = value; }, .words = {0U, 0x40000000U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.legacyCube = value; }, .words = {0U, 0x80000000U, 0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.viewSwizzleR = value; }, .words = {0U, 0U, 0x0000000FU, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.viewSwizzleG = value; }, .words = {0U, 0U, 0x000000F0U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.viewSwizzleB = value; }, .words = {0U, 0U, 0x00000F00U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.viewSwizzleA = value; }, .words = {0U, 0U, 0x0000F000U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.reserved0 = value; }, .words = {0U, 0U, 0xFFFF0000U, 0U}},
  {.set = [](SwvkSamplerProperties& p, uint32t value) -> void { p.viewFormat = value; }, .words = {0U, 0U, 0U, ~0U}},
});
// clang-format on

/// @brief Steps through values without any visible pattern
class Sequence {

  public:
    /// @returns A number below @p count
    [[nodiscard]] auto next(uint32t count) noexcept -> uint32t {
      constexpr uint64t kStep    = 0x9E3779B97F4A7C15ULL;
      constexpr uint64t kFactor  = 0xBF58476D1CE4E5B9ULL;
      constexpr uint32t kShift   = 32U;

      m_value                   += kStep;
      return static_cast<uint32t>(((m_value ^ (m_value >> kShift)) * kFactor) >> kShift) % count;
    }

    [[nodiscard]] auto nextBool() noexcept -> bool { return next(2U) != 0U; }

    /// @returns A multiple of 1/1000 with an absolute value of at most @p limit
    [[nodiscard]] auto nextFloat(uint32t limit) noexcept -> float {
      constexpr uint32t kSteps = 1'000U;
      const auto        Value  = static_cast<float>(next((2U * limit * kSteps) + 1U));
      return (Value / static_cast<float>(kSteps)) - static_cast<float>(limit);
    }

  private:
    uint64t m_value = 0U;
};

/// @returns The value that upstream stores for a level of detail limit
auto referenceLod(float lod) -> uint32t {
  constexpr float kScale = 256.0F;
  constexpr float kMax   = 4'095.0F;
  constexpr float kHalf  = 0.5F;

  if (dakt::isnan(lod)) {
    return 0U;
  }

  return static_cast<uint32t>(dakt::clamp(lod * kScale, 0.0F, kMax) + kHalf);
}

/// @returns The 14 bits that upstream stores for a level of detail bias
auto referenceLodBias(float bias) -> uint32t {
  constexpr float   kScale = 256.0F;
  constexpr float   kMin   = -8'192.0F;
  constexpr float   kMax   = 8'191.0F;
  constexpr float   kHalf  = 0.5F;
  constexpr uint32t kMask  = 0x3FFFU;

  if (dakt::isnan(bias)) {
    return 0U;
  }

  const float fScaled = dakt::clamp(bias * kScale, kMin, kMax);
  return static_cast<uint32t>(
           static_cast<int32t>(fScaled < 0.0F ? fScaled - kHalf : fScaled + kHalf))
         & kMask;
}

/// @returns The FNV-1a hash of the words, which is what upstream computes on 64-bit
auto referenceHash(dakt::span<const uint32t> words) -> usize {
  constexpr usize kOffset = 0xCBF29CE484222325ULL;
  constexpr usize kPrime  = 0x100000001B3ULL;

  usize           result  = kOffset;

  for (const uint32t Word : words) {
    result = (result ^ Word) * kPrime;
  }

  return result;
}

/// @brief The arguments of all setters of a key
struct KeyInput {
    VkFilter                             minFilter  = VK_FILTER_NEAREST;
    VkFilter                             magFilter  = VK_FILTER_NEAREST;
    VkSamplerMipmapMode                  mipMode    = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    uint32t                              aniso      = 0U;
    dakt::array<VkSamplerAddressMode, 3> address    = {};
    float                                minLod     = 0.0F;
    float                                maxLod     = 0.0F;
    float                                lodBias    = 0.0F;
    bool                                 compare    = false;
    VkCompareOp                          compareOp  = VK_COMPARE_OP_NEVER;
    VkSamplerReductionMode               reduction  = VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE;
    bool                                 pixelCoord = false;
    bool                                 legacyCube = false;
    VkComponentMapping                   mapping    = kIdentity;
    VkFormat                             format     = VK_FORMAT_UNDEFINED;
    Color                                color      = {};

    [[nodiscard]] auto                   hasBorder() const noexcept -> bool {
      return dakt::ranges::contains(address, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
    }

    [[nodiscard]] auto key() const -> SwvkSamplerKey {
      SwvkSamplerKey result;
      result.setFilter(minFilter, magFilter, mipMode);
      result.setAniso(aniso);
      result.setAddressModes(address[0U], address[1U], address[2U]);
      result.setLodRange(minLod, maxLod, lodBias);
      result.setDepthCompare(compare, compareOp);
      result.setReduction(reduction);
      result.setUsePixelCoordinates(pixelCoord);
      result.setLegacyCubeFilter(legacyCube);
      result.setViewProperties(mapping, format);
      result.setBorderColor(dakt::bit_cast<VkClearColorValue>(color));
      return result;
    }

    /// @returns The words of the key, put together with upstream's bit positions
    [[nodiscard]] auto words() const -> Words {
      constexpr uint32t kMaxAniso = 16U;

      uint32t           shift     = 0U;
      uint32t           word      = 0U;
      const auto        Add       = [&shift, &word](uint32t value, uint32t bits) -> void {
        word  |= value << shift;
        shift += bits;
      };
      const auto Finish = [&shift, &word]() -> uint32t {
        shift = 0U;
        return dakt::exchange(word, 0U);
      };

      constexpr uint32t kAnisoBits = 5U;
      constexpr uint32t kBiasBits  = 14U;
      constexpr uint32t kLodBits   = 12U;

      Words             result     = {};

      Add(static_cast<uint32t>(minFilter), 1U);
      Add(static_cast<uint32t>(magFilter), 1U);
      Add(static_cast<uint32t>(mipMode), 1U);
      Add(dakt::min(aniso, kMaxAniso), kAnisoBits);
      Add(static_cast<uint32t>(address[0U]), 3U);
      Add(static_cast<uint32t>(address[1U]), 3U);
      Add(static_cast<uint32t>(address[2U]), 3U);
      Add(hasBorder() ? 1U : 0U, 1U);
      Add(referenceLodBias(lodBias), kBiasBits);
      result[0U] = Finish();

      Add(referenceLod(minLod), kLodBits);
      Add(referenceLod(dakt::max(maxLod, minLod)), kLodBits);
      Add(compare ? 1U : 0U, 1U);
      Add(compare ? static_cast<uint32t>(compareOp) : 0U, 3U);
      Add(static_cast<uint32t>(reduction), 2U);
      Add(pixelCoord ? 1U : 0U, 1U);
      Add(legacyCube ? 1U : 0U, 1U);
      result[1U] = Finish();

      Add(static_cast<uint32t>(mapping.r), 4U);
      Add(static_cast<uint32t>(mapping.g), 4U);
      Add(static_cast<uint32t>(mapping.b), 4U);
      Add(static_cast<uint32t>(mapping.a), 4U);
      result[2U] = Finish();

      result[3U] = static_cast<uint32t>(format);
      return result;
    }
};

auto nextInput(Sequence& sequence) -> KeyInput {
  constexpr uint32t kAnisoCount   = 20U;
  constexpr uint32t kAddressCount = 5U;
  constexpr uint32t kLodLimit     = 20U;
  constexpr uint32t kBiasLimit    = 40U;
  constexpr uint32t kCompareCount = 8U;
  constexpr uint32t kSwizzleCount = 7U;
  constexpr uint32t kFormatCount  = 185U;

  const auto        Swizzle       = [&sequence]() -> VkComponentSwizzle {
    return static_cast<VkComponentSwizzle>(sequence.next(kSwizzleCount));
  };

  KeyInput input;
  input.minFilter = static_cast<VkFilter>(sequence.next(2U));
  input.magFilter = static_cast<VkFilter>(sequence.next(2U));
  input.mipMode   = static_cast<VkSamplerMipmapMode>(sequence.next(2U));
  input.aniso     = sequence.next(kAnisoCount);

  for (VkSamplerAddressMode& mode : input.address) {
    mode = static_cast<VkSamplerAddressMode>(sequence.next(kAddressCount));
  }

  input.minLod          = sequence.nextFloat(kLodLimit);
  input.maxLod          = sequence.nextFloat(kLodLimit);
  input.lodBias         = sequence.nextFloat(kBiasLimit);
  input.compare         = sequence.nextBool();
  input.compareOp       = static_cast<VkCompareOp>(sequence.next(kCompareCount));
  input.reduction       = static_cast<VkSamplerReductionMode>(sequence.next(3U));
  input.pixelCoord      = sequence.nextBool();
  input.legacyCube      = sequence.nextBool();
  input.mapping         = {.r = Swizzle(), .g = Swizzle(), .b = Swizzle(), .a = Swizzle()};
  input.format          = static_cast<VkFormat>(sequence.next(kFormatCount));

  // Mostly fixed border colors, some in between
  constexpr float kHalf = 0.5F;

  for (float& component : input.color) {
    component = static_cast<float>(sequence.next(3U)) * kHalf;
  }

  return input;
}

/// @brief Checks the position of every bit field. The compiler cannot do it: it does not support
///        bit fields in constant expressions that look at the bytes of an object.
void checkKeyLayout(test::Checker& checker) {
  for (const Field& field : kFields) {
    SwvkSamplerKey key;
    // Only the bits that fit are stored
    field.set(key.properties, ~0U);
    checker.check(key.propertyWords() == field.words, "position of a member of the key");
  }
}

void checkKeyPacking(test::Checker& checker) {
  constexpr uint32t kCount = 100'000U;

  Sequence          sequence;

  for (uint32t i = 0U; i < kCount; i++) {
    const KeyInput       Input      = nextInput(sequence);
    const SwvkSamplerKey Key        = Input.key();
    const Words          Properties = Input.words();
    const auto           Border     = dakt::bit_cast<Words>(Input.color);

    checker.check(Key.propertyWords() == Properties && Key.borderColorWords() == Border,
                  "packed key");

    dakt::vector<uint32t> hashed(Properties.begin(), Properties.end());

    if (Input.hasBorder()) {
      hashed.insert(hashed.end(), Border.begin(), Border.end());
    }

    checker.check(Key.hash() == referenceHash(hashed), "hash of a key");

    // Another border color is only another key if it is used
    SwvkSamplerKey other                           = Key;
    KeyInput       otherInput                      = Input;
    otherInput.color[i % otherInput.color.size()] += 1.0F;
    other.setBorderColor(dakt::bit_cast<VkClearColorValue>(otherInput.color));

    checker.check(Key.eq(Key)
                    && Key.eq(other)
                    == !Input.hasBorder()
                    && (Key.hash() == other.hash())
                    == !Input.hasBorder(),
                  "the border color matters if it is used");

    // A change of any bit is another key
    constexpr uint32t kBitCount  = 32U;
    Words             words      = Properties;
    words[sequence.next(4U)]    ^= 1U << sequence.next(kBitCount);
    other                        = Key;
    other.properties             = dakt::bit_cast<SwvkSamplerProperties>(words);
    checker.check(!Key.eq(other) && !other.eq(Key), "every property matters");
  }
}

void checkQuantization(test::Checker& checker) {
  constexpr uint32t kAnisoLimit = 16U;
  constexpr uint32t kAnisoTests = 40U;
  constexpr int     kSteps      = 200'000;
  constexpr float   kStep       = 1.0F / 2'000.0F;

  SwvkSamplerKey    key;

  for (uint32t i = 0U; i < kAnisoTests; i++) {
    key.setAniso(i);
    checker.check(key.properties.anisotropy == dakt::min(i, kAnisoLimit), "anisotropy");
  }

  key.setAniso(~0U);
  checker.check(key.properties.anisotropy == kAnisoLimit, "largest anisotropy");

  for (int i = -kSteps; i <= kSteps; i++) {
    const float fValue = static_cast<float>(i) * kStep;
    key.setLodRange(fValue, -fValue, fValue);

    checker.check(key.properties.minLod
                    == referenceLod(fValue)
                    && key.properties.maxLod
                    == referenceLod(dakt::abs(fValue))
                    && key.properties.lodBias
                    == referenceLodBias(fValue),
                  "level of detail range and bias");
  }

  constexpr float   kInfinity = dakt::numeric_limits<float>::infinity();
  constexpr float   kNan      = dakt::numeric_limits<float>::quiet_NaN();
  constexpr uint32t kLargest  = 0xFFFU;
  constexpr uint32t kLowest   = 0x2000U;

  key.setLodRange(-kInfinity, kInfinity, -kInfinity);
  checker.check(key.properties.minLod
                  == 0U
                  && key.properties.maxLod
                  == kLargest
                  && key.properties.lodBias
                  == kLowest,
                "infinite range");

  key.setLodRange(kNan, kNan, kNan);
  checker.check(
    key.properties.minLod == 0U && key.properties.maxLod == 0U && key.properties.lodBias == 0U,
    "NaN gives zero");

  dakt::unordered_set<SwvkSamplerKey, SwvkHash, SwvkEq> set;
  set.insert(key);
  set.insert(key);
  key.setLegacyCubeFilter(true);
  set.insert(key);
  checker.check(set.size() == 2U, "works as the key of an unordered container");
}

/// @brief A device on the fake driver and its sampler pool
struct Setup {
    explicit Setup(fake::Model model)
        : device(fake::createDevice(model))
        , pool(&device->objects().samplerPool()) {}

    Rc<SwvkDevice>   device;
    SwvkSamplerPool* pool = nullptr;
};

auto handleInfo(const Rc<SwvkSampler>& sampler) -> const fake::Sampler& {
  return fake_descriptor::detail::objectOf<fake::Sampler>(sampler->getDescriptor().samplerObject);
}

/// @returns A key that differs for every index below 2^12 * 2^8
auto makeKey(uint32t index) -> SwvkSamplerKey {
  SwvkSamplerKey key;
  key.properties.minLod  = index;
  key.properties.lodBias = index;
  return key;
}

/// @returns A key with border address modes
auto makeBorderKey(const Color&              color,
                   VkFormat                  format  = VK_FORMAT_R8G8B8A8_UNORM,
                   const VkComponentMapping& mapping = kIdentity) -> SwvkSamplerKey {
  KeyInput input;
  input.address.fill(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
  input.color   = color;
  input.format  = format;
  input.mapping = mapping;
  return input.key();
}

/// @returns The border color of a sampler after applying the view swizzle to it as a device does
auto applySwizzle(const Color& color, const VkComponentMapping& mapping) -> Color {
  const dakt::array<VkComponentSwizzle, 4> Swizzles = {mapping.r, mapping.g, mapping.b, mapping.a};
  Color                                    result   = {};

  for (usize i = 0U; i < result.size(); i++) {
    if (Swizzles[i] == VK_COMPONENT_SWIZZLE_IDENTITY) {
      result[i] = color[i];
    } else if (Swizzles[i] >= VK_COMPONENT_SWIZZLE_R) {
      result[i] =
        color[static_cast<usize>(Swizzles[i]) - static_cast<usize>(VK_COMPONENT_SWIZZLE_R)];
    } else {
      result[i] = Swizzles[i] == VK_COMPONENT_SWIZZLE_ONE ? 1.0F : 0.0F;
    }
  }

  return result;
}

/// @brief Checks the level of detail and anisotropy that a sampler was created with
void checkSampling(test::Checker& checker, const KeyInput& input, const VkSamplerCreateInfo& info) {
  constexpr float   kLodScale  = 256.0F;
  constexpr uint32t kSignBit   = 0x2000U;
  constexpr float   kBiasRange = 16'384.0F;
  constexpr uint32t kMaxAniso  = 16U;

  const uint32t     Bias       = referenceLodBias(input.lodBias);
  const uint32t     MinLod     = referenceLod(input.minLod);
  const uint32t     MaxLod     = referenceLod(dakt::max(input.minLod, input.maxLod));
  const float       fNegative  = (Bias & kSignBit) != 0U ? kBiasRange : 0.0F;

  checker.check(info.mipLodBias
                  == (static_cast<float>(Bias) - fNegative)
                  / kLodScale
                  && info.minLod
                  == static_cast<float>(MinLod)
                  / kLodScale
                  && info.maxLod
                  == static_cast<float>(MaxLod)
                  / kLodScale,
                "level of detail");
  checker.check(info.anisotropyEnable
                  == (input.aniso != 0U ? VK_TRUE : VK_FALSE)
                  && info.maxAnisotropy
                  == static_cast<float>(dakt::min(input.aniso, kMaxAniso)),
                "anisotropy");
}

/// @brief Checks the members of a create info that are copied from the key
void checkModes(test::Checker&             checker,
                const KeyInput&            input,
                const VkSamplerCreateInfo& info,
                bool                       nonSeamless) {
  checker.check(info.sType
                  == VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO
                  && info.minFilter
                  == input.minFilter
                  && info.magFilter
                  == input.magFilter
                  && info.mipmapMode
                  == input.mipMode,
                "filters");
  checker.check(info.addressModeU
                  == input.address[0U]
                  && info.addressModeV
                  == input.address[1U]
                  && info.addressModeW
                  == input.address[2U],
                "address modes");
  checker.check(info.compareEnable
                  == (input.compare ? VK_TRUE : VK_FALSE)
                  && info.compareOp
                  == (input.compare ? input.compareOp : VK_COMPARE_OP_NEVER),
                "depth compare");
  checker.check(info.unnormalizedCoordinates == (input.pixelCoord ? VK_TRUE : VK_FALSE),
                "pixel coordinates");

  const VkSamplerCreateFlags Flags =
    input.legacyCube && nonSeamless ? VK_SAMPLER_CREATE_NON_SEAMLESS_CUBE_MAP_BIT_EXT : 0U;
  checker.check(info.flags == Flags, "seamless cube maps");
}

/// @returns The reduction mode that a sampler was created with
auto reductionOf(const fake::CreateInfo& info) -> VkSamplerReductionMode {
  return info.reduction ? info.reduction->reductionMode
                        : VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE;
}

/// @brief Checks the structures that are chained to a create info
void checkChain(test::Checker& checker, const KeyInput& input, const fake::CreateInfo& created) {
  const VkBorderColor Border     = created.info.borderColor;
  const bool          bReduction = input.reduction != VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE;
  Chain               chain;

  // The last structure that was added comes first
  if (bReduction) {
    chain.push_back(VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO);
  }

  if (Border == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT) {
    chain.push_back(VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT);
  }

  if (input.hasBorder()) {
    chain.push_back(VK_STRUCTURE_TYPE_SAMPLER_BORDER_COLOR_COMPONENT_MAPPING_CREATE_INFO_EXT);
  }

  checker.check(created.chain == chain, "chained structures");
  checker.check(reductionOf(created) == input.reduction, "reduction mode");
  checker.check(input.hasBorder() || Border == VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
                "no border color");
}

/// @brief Checks what samplers with varied keys are created with, except their border colors
void checkCreateInfo(test::Checker& checker) {
  constexpr uint32t kCount = 3'000U;

  for (const bool bNonSeamless : {false, true}) {
    fake::reset();
    fake::state().features.nonSeamlessCubeMap = bNonSeamless;

    {
      const Setup Fake(fake::Model::kLegacy);
      Sequence    sequence;

      for (uint32t i = 0U; i < kCount; i++) {
        const KeyInput          Input   = nextInput(sequence);
        const Rc<SwvkSampler>   Sampler = Fake.pool->createSampler(Input.key());
        const fake::CreateInfo& created = handleInfo(Sampler).info;

        checkSampling(checker, Input, created.info);
        checkModes(checker, Input, created.info, bNonSeamless);
        checkChain(checker, Input, created);
      }
    }

    checker.check(fake::isClean(), "nothing is left behind");
  }
}

void checkFixedBorderColors(test::Checker& checker) {
  constexpr Color kOther = {0.25F, 0.5F, 0.75F, 1.0F};

  fake::reset();

  {
    const Setup Fake(fake::Model::kLegacy);

    const auto  TypeOf = [&Fake](const SwvkSamplerKey& key) -> VkBorderColor {
      return handleInfo(Fake.pool->createSampler(key)).info.info.borderColor;
    };

    checker.check(TypeOf(makeBorderKey(kTransparent)) == VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
                  "transparent black");
    checker.check(TypeOf(makeBorderKey(kOpaqueBlack)) == VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
                  "opaque black");
    checker.check(TypeOf(makeBorderKey(kOpaqueWhite)) == VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
                  "opaque white");
    checker.check(TypeOf(makeBorderKey(kOther)) == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT,
                  "any other color");

    // Only the first component counts for depth comparisons
    SwvkSamplerKey key = makeBorderKey(kRed);
    key.setDepthCompare(true, VK_COMPARE_OP_LESS);
    checker.check(TypeOf(key) == VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE, "depth of one");
    key = makeBorderKey(kOpaqueBlack);
    key.setDepthCompare(true, VK_COMPARE_OP_LESS);
    checker.check(TypeOf(key) == VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, "depth of zero");
    key = makeBorderKey(kOther);
    key.setDepthCompare(true, VK_COMPARE_OP_LESS);
    checker.check(TypeOf(key) == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT, "any other depth");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

/// @brief Checks the fallback for devices without custom border colors
void checkBorderColorFallback(test::Checker& checker) {
  struct Case {
      Color         color = {};
      VkBorderColor type  = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  };

  // The smallest sum of absolute differences wins, the first color if there are several
  constexpr auto kCases = dakt::to_array<Case>({
   {.color = {0.0F, 0.0F, 0.0F, 0.5F}, .type = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK},
   {.color = {0.1F, 0.1F, 0.1F, 0.6F},      .type = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK},
   {.color = {1.0F, 0.0F, 0.0F, 1.0F},      .type = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK},
   {.color = {0.9F, 0.9F, 0.2F, 1.0F},      .type = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE},
   {.color = {2.0F, 2.0F, 2.0F, 0.0F},      .type = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE},
  });

  // Without the extension, and with it but without a format where one is needed
  for (const bool bSupported : {false, true}) {
    fake::reset();
    fake::state().features.customBorderColors        = bSupported;
    fake::state().features.customBorderColorNoFormat = false;

    {
      const Setup Fake(fake::Model::kLegacy);

      for (const Case& test : kCases) {
        const auto Sampler =
          Fake.pool->createSampler(makeBorderKey(test.color, VK_FORMAT_UNDEFINED));
        const fake::CreateInfo& created = handleInfo(Sampler).info;
        checker.check(created.info.borderColor == test.type && !created.customColor,
                      "closest fixed border color");
      }

      const auto Sampler = Fake.pool->createSampler(makeBorderKey(kRed));
      const auto Type    = handleInfo(Sampler).info.info.borderColor;
      checker.check((Type == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT) == bSupported,
                    "a custom border color with a format");
    }

    checker.check(fake::isClean(), "nothing is left behind");
  }
}

/// @brief Checks custom border colors with all combinations of the features about swizzles
void checkBorderColorSwizzle(test::Checker& checker) {
  constexpr uint32t kSwizzleCount = 7U;
  constexpr Color   kColor        = {0.125F, 0.25F, 0.5F, 0.75F};
  constexpr uint32t kCount        = 4U;

  for (uint32t mode = 0U; mode < kCount; mode++) {
    fake::reset();

    fake::Features& features             = fake::state().features;
    features.borderColorSwizzle          = (mode & 1U) != 0U;
    features.borderColorSwizzleFromImage = (mode & 2U) != 0U;
    features.customBorderColorNoFormat   = features.borderColorSwizzle;

    const bool bMapping  = features.borderColorSwizzle && !features.borderColorSwizzleFromImage;
    const bool bNoFormat = features.customBorderColorNoFormat;

    {
      const Setup Fake(fake::Model::kLegacy);

      for (uint32t i = 0U; i < kSwizzleCount * kSwizzleCount * kSwizzleCount; i++) {
        const VkComponentMapping Mapping = {
         .r = static_cast<VkComponentSwizzle>(i % kSwizzleCount),
         .g = static_cast<VkComponentSwizzle>((i / kSwizzleCount) % kSwizzleCount),
         .b = static_cast<VkComponentSwizzle>(i / (kSwizzleCount * kSwizzleCount)),
         .a = VK_COMPONENT_SWIZZLE_IDENTITY,
        };

        const bool     bSrgb  = i % 2U != 0U;
        const VkFormat Format = bSrgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;

        // A color that a view with this swizzle can return if no component is read twice
        const Color Wanted    = applySwizzle(kColor, Mapping);
        const auto  Sampler   = Fake.pool->createSampler(makeBorderKey(Wanted, Format, Mapping));
        const auto& created   = handleInfo(Sampler).info;

        checker.check(created.mapping.has_value() == bMapping, "the mapping is passed on");
        checker.check(!created.mapping
                        || (created.mapping->srgb
                            == (bSrgb ? VK_TRUE : VK_FALSE)
                            && created.mapping->components.r
                            == Mapping.r
                            && created.mapping->components.g
                            == Mapping.g
                            && created.mapping->components.b
                            == Mapping.b
                            && created.mapping->components.a
                            == Mapping.a),
                      "content of the mapping");

        if (created.customColor) {
          const auto Stored = dakt::bit_cast<Color>(created.customColor->customBorderColor);
          checker.check(applySwizzle(Stored, Mapping) == Wanted, "the view returns the color");
          checker.check(created.customColor->format == (bNoFormat ? VK_FORMAT_UNDEFINED : Format),
                        "the format is given if the device needs it");
        }
      }
    }

    checker.check(fake::isClean(), "nothing is left behind");
  }
}

void checkReuse(test::Checker& checker) {
  fake::reset();

  {
    const Setup Fake(fake::Model::kLegacy);
    checker.check(fake::state().samplers.size() == 1U && Fake.pool->getStats().liveCount == 1U,
                  "a default sampler is always there");

    const VkSamplerCreateInfo Default     = fake::state().samplers.front()->info.info;
    constexpr float           kDefaultLod = 4'095.0F / 256.0F;
    checker.check(Default.minFilter
                    == VK_FILTER_LINEAR
                    && Default.magFilter
                    == VK_FILTER_LINEAR
                    && Default.mipmapMode
                    == VK_SAMPLER_MIPMAP_MODE_LINEAR
                    && Default.addressModeU
                    == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                    && Default.addressModeV
                    == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                    && Default.addressModeW
                    == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                    && Default.minLod
                    == 0.0F
                    && Default.maxLod
                    == kDefaultLod
                    && Default.mipLodBias
                    == 0.0F
                    && Default.anisotropyEnable
                    == VK_FALSE,
                  "properties of the default sampler");

    Rc<SwvkSampler> first  = Fake.pool->createSampler(makeKey(1U));
    Rc<SwvkSampler> second = Fake.pool->createSampler(makeKey(2U));
    checker.check(first
                    != second
                    && first->key().eq(makeKey(1U))
                    && second->key().eq(makeKey(2U))
                    && first->getDescriptor().samplerIndex
                    == 1U
                    && second->getDescriptor().samplerIndex
                    == 2U
                    && Fake.pool->getStats().liveCount
                    == 3U,
                  "different keys give different samplers");
    checker.check(Fake.pool->createSampler(makeKey(1U))
                    == first
                    && Fake.pool->getStats().liveCount
                    == 3U
                    && fake::state().samplers.size()
                    == 3U,
                  "the same key gives the same sampler");

    checker.check(
      first->trackId(2U) && !first->trackId(2U) && !first->trackId(1U) && first->trackId(3U),
      "tracking IDs only go up");

    const SwvkSampler* pFirst = first.ptr();
    first                     = nullptr;
    checker.check(
      Fake.pool->getStats().liveCount == 2U && fake::state().samplers[1U]->destroyCalls == 0,
      "an unused sampler is kept");
    first = Fake.pool->createSampler(makeKey(1U));
    checker.check(first.ptr()
                    == pFirst
                    && Fake.pool->getStats().liveCount
                    == 3U
                    && fake::state().samplers.size()
                    == 3U,
                  "an unused sampler is brought back");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

/// @brief Checks which sampler makes room for a new one, and what happens if none can
void checkLimit(test::Checker& checker) {
  fake::reset();

  {
    const Setup Fake(fake::Model::kLegacy);
    const auto  Default = Fake.pool->createSampler([]() -> SwvkSamplerKey {
      constexpr float kMaxLod = 256.0F;

      KeyInput        input;
      input.minFilter = VK_FILTER_LINEAR;
      input.magFilter = VK_FILTER_LINEAR;
      input.mipMode   = VK_SAMPLER_MIPMAP_MODE_LINEAR;
      input.address.fill(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
      input.maxLod       = kMaxLod;
      SwvkSamplerKey key = input.key();
      key.setViewProperties({}, VK_FORMAT_UNDEFINED);
      return key;
    }());
    checker.check(Default->getDescriptor().samplerIndex == 0U, "the default sampler has index 0");

    dakt::vector<Rc<SwvkSampler>> samplers;
    bool                          indexed = true;

    for (uint32t i = 1U; i < kPoolSize; i++) {
      samplers.push_back(Fake.pool->createSampler(makeKey(i)));
      indexed = indexed && samplers.back()->getDescriptor().samplerIndex == i;
    }

    checker.check(indexed && Fake.pool->getStats().liveCount == kPoolSize,
                  "the pool is filled in order");
    checker.check(Fake.pool->createSampler(makeKey(kPoolSize))
                    == Default
                    && Fake.pool->getStats().liveCount
                    == kPoolSize
                    && fake::state().samplers.size()
                    == kPoolSize,
                  "the default sampler is used when the pool is full");
    checker.check(Fake.pool->createSampler(makeKey(3U)) == samplers[2U],
                  "existing samplers can still be found");

    // Release three, bring back the one in the middle
    constexpr dakt::array<usize, 3> kReleased = {40U, 10U, 30U};

    for (const usize Index : kReleased) {
      samplers[Index] = nullptr;
    }

    checker.check(Fake.pool->getStats().liveCount == kPoolSize - 3U, "three are unused");
    samplers[kReleased[1U]] =
      Fake.pool->createSampler(makeKey(static_cast<uint32t>(kReleased[1U]) + 1U));
    checker.check(fake::state().samplers.size() == kPoolSize, "nothing was created");

    // The least recently used one goes first
    for (const usize Index : {kReleased[0U], kReleased[2U]}) {
      const auto& old = *fake::state().samplers[Index + 1U];
      checker.check(old.destroyCalls == 0, "a sampler is kept until its slot is needed");

      samplers[Index] = Fake.pool->createSampler(makeKey(kPoolSize + static_cast<uint32t>(Index)));
      checker.check(
        old.destroyCalls == 1 && samplers[Index]->getDescriptor().samplerIndex == Index + 1U,
        "the least recently used sampler is replaced");
    }

    checker.check(Fake.pool->createSampler(makeKey(kPoolSize)) == Default,
                  "the pool is full again");

    // The old key is forgotten
    samplers[0U] = nullptr;
    samplers[0U] = Fake.pool->createSampler(makeKey(static_cast<uint32t>(kReleased[0U]) + 1U));
    checker.check(fake::state().samplers.size()
                    == kPoolSize
                    + 3U
                    && samplers[0U]->getDescriptor().samplerIndex
                    == 1U,
                  "a replaced sampler is created anew");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

/// @brief Checks reference counting with threads that release and bring back the same samplers
void checkThreads(test::Checker& checker) {
  constexpr uint32t kThreads    = 4U;
  constexpr uint32t kIterations = 20'000U;
  constexpr uint32t kKeys       = 3U;

  fake::reset();

  {
    const Setup           Fake(fake::Model::kLegacy);
    dakt::atomic<uint32t> wrong = {0U};
    dakt::vector<Thread>  threads;
    threads.reserve(kThreads);

    for (uint32t i = 0U; i < kThreads; i++) {
      threads.emplace_back([&Fake, &wrong]() -> void {
        for (uint32t j = 0U; j < kIterations; j++) {
          const SwvkSamplerKey Key = makeKey(1U + (j % kKeys));

          if (!Fake.pool->createSampler(Key)->key().eq(Key)) {
            wrong.fetch_add(1U);
          }
        }
      });
    }

    for (Thread& thread : threads) {
      thread.join();
    }

    checker.check(wrong.load() == 0U, "every thread gets the right sampler");
    checker.check(Fake.pool->getStats().liveCount == 1U, "all samplers are unused again");
    checker.check(fake::state().samplers.size() == kKeys + 1U, "every sampler is created once");

    // The list of unused samplers is intact if each of them can be used exactly once
    dakt::vector<Rc<SwvkSampler>> samplers;
    dakt::unordered_set<uint32t>  indices;

    for (uint32t i = 1U; i < kPoolSize; i++) {
      samplers.push_back(Fake.pool->createSampler(makeKey(i)));
      indices.insert(samplers.back()->getDescriptor().samplerIndex);
    }

    checker.check(indices.size() == kPoolSize - 1U && !indices.contains(0U),
                  "every slot of the pool is usable");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

/// @brief Checks the layout of the global set, which descriptor buffers need as well
void checkSetLayout(test::Checker&                   checker,
                    const SwvkSamplerPool&           pool,
                    VkDescriptorSetLayoutCreateFlags flags) {
  const SwvkSamplerDescriptorSet Info = pool.getDescriptorSetInfo();

  const auto& layout = fake_descriptor::detail::objectOf<fake_descriptor::SetLayout>(Info.layout);
  checker.check(layout.flags == flags && layout.bindings.size() == 1U, "flags of the set layout");

  const VkDescriptorSetLayoutBinding& binding = layout.bindings.front();
  checker.check(binding.binding
                  == 0U
                  && binding.descriptorType
                  == VK_DESCRIPTOR_TYPE_SAMPLER
                  && binding.descriptorCount
                  == kPoolSize
                  && binding.stageFlags
                  == (VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT),
                "binding of the set layout");
}

void checkLegacyModel(test::Checker& checker) {
  fake::reset();

  {
    const Setup Fake(fake::Model::kLegacy);
    checkSetLayout(checker, *Fake.pool, VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT);

    const SwvkSamplerDescriptorSet Info = Fake.pool->getDescriptorSetInfo();
    const auto&                    pool = *fake_descriptor::state().pools.front();
    checker.check(pool.flags
                    == VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT
                    && pool.maxSets
                    == 1U
                    && pool.sizes.size()
                    == 1U
                    && pool.sizes.front().type
                    == VK_DESCRIPTOR_TYPE_SAMPLER
                    && pool.sizes.front().descriptorCount
                    == kPoolSize,
                  "descriptor pool");

    const auto& set = fake_descriptor::detail::objectOf<fake_descriptor::Set>(Info.set);
    checker.check(set.pool == &pool && set.layout == Info.layout, "global set");

    const auto Heap = Fake.pool->getDescriptorHeapInfo();
    checker.check(Heap.buffer
                    == VK_NULL_HANDLE
                    && Heap.gpuAddress
                    == 0U
                    && Heap.reservedSize
                    == 0U
                    && Heap.bufferSize
                    == 0U,
                  "there is no sampler heap");

    const auto            Sampler = Fake.pool->createSampler(makeBorderKey(kRed));
    const fake::SetWrite& write   = fake::state().setWrites.back();
    checker.check(fake::state().setWrites.size()
                    == 2U
                    && write.set
                    == Info.set
                    && write.binding
                    == 0U
                    && write.element
                    == 1U
                    && write.sampler
                    == Sampler->getDescriptor().samplerObject,
                  "samplers are written to the set");
    checker.check(fake::state().memoryWrites.empty() && fake::state().registerCalls == 0,
                  "nothing else is written");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

/// @returns The address of the given descriptor in the memory of a sampler heap
auto heapAddress(const SwvkDescriptorHeapBindingInfo& heap, VkDeviceSize offset) -> uintptrt {
  const auto& buffer = fake_memory::fromHandle<fake_memory::Buffer>(heap.buffer);
  return dakt::bit_cast<uintptrt>(buffer.memory->mapPtr) + buffer.offset + offset;
}

void checkBufferModel(test::Checker& checker) {
  constexpr VkDeviceSize kDescriptorSize = 48U;

  fake::reset();
  test::fake::descriptor_info::state().sizes[static_cast<usize>(VK_DESCRIPTOR_TYPE_SAMPLER)] =
    kDescriptorSize;

  {
    const Setup Fake(fake::Model::kBuffer);
    checkSetLayout(checker, *Fake.pool, VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT);
    checker.check(Fake.pool->getDescriptorSetInfo().set
                    == VK_NULL_HANDLE
                    && fake_descriptor::state().pools.empty(),
                  "there is no global set");

    const SwvkDescriptorHeapBindingInfo Heap = Fake.pool->getDescriptorHeapInfo();
    const auto& buffer = fake_memory::fromHandle<fake_memory::Buffer>(Heap.buffer);

    checker.check(Heap.bufferSize
                    == fake_descriptor::kBufferHeaderSize
                    + (kPoolSize * fake_descriptor::kBufferSlotSize)
                    && Heap.reservedSize
                    == 0U
                    && Heap.gpuAddress
                    == buffer.memory->address
                    + buffer.offset,
                  "size and address of the sampler buffer");
    checker.check(buffer.usage
                    == (VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
                        | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT),
                  "usage of the sampler buffer");

    const auto               Sampler = Fake.pool->createSampler(makeKey(1U));
    const fake::MemoryWrite& write   = fake::state().memoryWrites.back();
    checker.check(fake::state().memoryWrites.size()
                    == 2U
                    && write.sampler
                    == Sampler->getDescriptor().samplerObject
                    && write.size
                    == kDescriptorSize
                    && dakt::bit_cast<uintptrt>(write.address)
                    == heapAddress(Heap, fake_descriptor::kBufferHeaderSize + kDescriptorSize),
                  "samplers are written to the buffer");
    checker.check(fake::state().setWrites.empty(), "no set is written");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

void checkHeapModel(test::Checker& checker) {
  constexpr float        kFirstLod  = 1.0F / 256.0F;
  constexpr VkDeviceSize kReserved  = 768U;
  constexpr VkDeviceSize kSize      = 40U;
  constexpr VkDeviceSize kAlignment = 16U;
  constexpr VkDeviceSize kStride    = 48U;

  fake::reset();
  fake::state().limits.samplerDescriptorSize            = kSize;
  fake::state().limits.samplerHeapReservedRange         = kReserved;
  test::fake::descriptor_info::state().samplerAlignment = kAlignment;

  {
    const Setup Fake(fake::Model::kHeap);
    checker.check(Fake.pool->getDescriptorSetInfo().layout
                    == VK_NULL_HANDLE
                    && Fake.pool->getDescriptorSetInfo().set
                    == VK_NULL_HANDLE
                    && fake_descriptor::state().setLayouts.empty(),
                  "there is no set and no layout");

    const SwvkDescriptorHeapBindingInfo Heap = Fake.pool->getDescriptorHeapInfo();
    const auto& buffer = fake_memory::fromHandle<fake_memory::Buffer>(Heap.buffer);
    checker.check(
      Heap.bufferSize
        == kReserved
        + (kStride * kPoolSize)
        && Heap.reservedSize
        == kReserved
        && Heap.gpuAddress
        == buffer.memory->address
        + buffer.offset
        && buffer.usage
        == (VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT),
      "sampler heap");

    const auto Sampler = Fake.pool->createSampler(makeKey(1U));
    checker.check(Sampler->getDescriptor().samplerObject
                    == VK_NULL_HANDLE
                    && Sampler->getDescriptor().samplerIndex
                    == 1U
                    && fake::state().samplers.empty(),
                  "there are no sampler objects");

    const fake::MemoryWrite& write = fake::state().memoryWrites.back();
    checker.check(fake::state().memoryWrites.size()
                    == 2U
                    && write.size
                    == kStride
                    && dakt::bit_cast<uintptrt>(write.address)
                    == heapAddress(Heap, kReserved + kStride)
                    && write.info.chain.empty()
                    && write.info.info.minLod
                    == kFirstLod,
                  "samplers are written to the heap");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

/// @returns The index of the border color that a sampler uses, or @c ~0U
auto colorIndexOf(const fake::CreateInfo& info) -> uint32t {
  return info.colorIndex ? info.colorIndex->index : ~0U;
}

/// @brief Checks the registration of custom border colors, which descriptor heaps need
void checkBorderColorRegistry(test::Checker& checker) {
  constexpr uint32t kColorCount = 3U;
  constexpr Color   kBlue       = {0.0F, 0.0F, 1.0F, 1.0F};
  constexpr Color   kGreen      = {0.0F, 1.0F, 0.0F, 1.0F};
  constexpr Color   kGray       = {0.5F, 0.5F, 0.5F, 0.5F};

  fake::reset();
  fake::state().limits.maxBorderColors             = kColorCount;
  fake::state().features.customBorderColorNoFormat = false;

  const auto& colors                               = fake::state().borderColors;

  {
    const Setup Fake(fake::Model::kHeap);
    // Somebody else has the first index
    fake::state().borderColors[0U] = {};

    const auto Create              = [&Fake](const SwvkSamplerKey& key) -> Rc<SwvkSampler> {
      return Fake.pool->createSampler(key);
    };
    const auto LastInfo = []() -> const fake::CreateInfo& {
      return fake::state().memoryWrites.back().info;
    };

    const auto RedKey = makeBorderKey(kRed);
    auto       red    = Create(RedKey);
    checker.check(LastInfo().info.borderColor
                    == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT
                    && colorIndexOf(LastInfo())
                    == 1U
                    && LastInfo().customColor
                    && LastInfo().chain.front()
                    == VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_INDEX_CREATE_INFO_EXT,
                  "the first free index is used");
    checker.check(colors.at(1U).format
                    == VK_FORMAT_R8G8B8A8_UNORM
                    && colors.at(1U).color
                    == dakt::bit_cast<fake::ColorWords>(kRed),
                  "the color and its format are registered");

    // The same color with other properties
    SwvkSamplerKey otherRed = RedKey;
    otherRed.setAniso(4U);
    const int  iCalls    = fake::state().registerCalls;
    const auto SecondRed = Create(otherRed);
    checker.check(colorIndexOf(LastInfo()) == 1U && fake::state().registerCalls == iCalls,
                  "a color is only registered once");

    // Another format needs another registration
    const auto RedBgra = Create(makeBorderKey(kRed, VK_FORMAT_B8G8R8A8_UNORM));
    checker.check(colorIndexOf(LastInfo()) == 2U && colors.size() == kColorCount,
                  "the format is a part of the registered color");

    // All indices are taken now
    const auto Blue = Create(makeBorderKey(kBlue));
    checker.check(LastInfo().info.borderColor
                    == VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
                    && !LastInfo().colorIndex,
                  "transparent black is used when no color can be registered");
    fake::state().borderColors.erase(0U);

    // Fill the pool so that unused samplers are replaced
    dakt::vector<Rc<SwvkSampler>> samplers;

    while (Fake.pool->getStats().liveCount < kPoolSize) {
      samplers.push_back(Create(makeKey(1U + static_cast<uint32t>(samplers.size()))));
    }

    // Replace a sampler with a border color by one without, and that one again. The second time
    // there is no color to release.
    red = nullptr;
    red = Create(makeKey(kPoolSize));
    checker.check(colors.contains(1U), "the color is still used by the other sampler");
    red = nullptr;
    red = Create(makeKey(kPoolSize + 1U));
    checker.check(colors.contains(1U), "a color is not released twice");

    // A sampler that never had a border color does not release any, not even index 0
    samplers.back() = nullptr;
    samplers.back() = Create(makeBorderKey(kGreen));
    checker.check(colorIndexOf(LastInfo()) == 0U, "the index that was given up is used");
    samplers.front() = nullptr;
    samplers.front() = Create(makeKey(kPoolSize + 2U));
    checker.check(colors.size() == kColorCount, "no color was released");

    // A sampler that cannot be written gives its color back
    samplers.back()             = nullptr;
    fake::state().writeFailures = 1;
    bool failed                 = false;

    try {
      samplers.back() = Create(makeBorderKey(kGray));
    } catch (const SwvkError& error) {
      failed =
        error.msg() == "Failed to write Vulkan sampler descriptor: VK_ERROR_OUT_OF_HOST_MEMORY";
    }

    checker.check(failed && !colors.contains(0U), "a failed write is an error");
    samplers.back() = Create(makeBorderKey(kGray));
    checker.check(colorIndexOf(LastInfo())
                    == 0U
                    && samplers.back()->getDescriptor().samplerIndex
                    == kPoolSize
                    - 1U,
                  "the slot of the failed sampler is used again");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

/// @returns The message of the error that creating a pool gives, or an empty string
auto poolError(const Rc<SwvkDevice>& device) -> dakt::string {
  try {
    const auto Pool =
      dakt::make_unique<SwvkSamplerPool>(device.ptr(), device->objects().memoryManager());
  } catch (const SwvkError& error) {
    return error.msg();
  }

  return {};
}

void checkFailures(test::Checker& checker) {
  fake::reset();

  {
    const Rc<SwvkDevice>       Device   = fake::createDevice(fake::Model::kLegacy);
    fake_descriptor::Failures& failures = fake_descriptor::state().failures;

    failures.createSetLayout            = 1;
    checker.check(
      poolError(Device)
        == "Failed to create sampler descriptor set layout: VK_ERROR_OUT_OF_HOST_MEMORY",
      "no set layout");

    failures.createPool = 1;
    checker.check(poolError(Device)
                    == "Failed to create sampler pool: VK_ERROR_OUT_OF_DEVICE_MEMORY",
                  "no descriptor pool");

    failures.allocateSets = 1;
    checker.check(poolError(Device)
                    == "Failed to allocate sampler descriptor set: VK_ERROR_FRAGMENTED_POOL",
                  "no descriptor set");

    const dakt::string_view NoSampler =
      "Failed to create sampler object: VK_ERROR_OUT_OF_HOST_MEMORY";

    fake::state().createFailures = 1;
    checker.check(poolError(Device) == NoSampler, "no default sampler");
  }

  checker.check(fake::isClean(), "a pool that cannot be created leaves nothing behind");
  fake::reset();

  {
    const Setup Fake(fake::Model::kLegacy);
    bool        failed           = false;

    fake::state().createFailures = 1;

    try {
      static_cast<void>(Fake.pool->createSampler(makeKey(1U)));
    } catch (const SwvkError&) {
      failed = true;
    }

    checker.check(failed && Fake.pool->getStats().liveCount == 1U, "a sampler that fails");

    const auto Sampler = Fake.pool->createSampler(makeKey(1U));
    checker.check(Sampler->getDescriptor().samplerIndex == 1U && Sampler->key().eq(makeKey(1U)),
                  "its slot is not lost");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  checkKeyLayout(checker);
  checkKeyPacking(checker);
  checkQuantization(checker);
  checkCreateInfo(checker);
  checkFixedBorderColors(checker);
  checkBorderColorFallback(checker);
  checkBorderColorSwizzle(checker);
  checkReuse(checker);
  checkLimit(checker);
  checkThreads(checker);
  checkLegacyModel(checker);
  checkBufferModel(checker);
  checkHeapModel(checker);
  checkBorderColorRegistry(checker);
  checkFailures(checker);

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
