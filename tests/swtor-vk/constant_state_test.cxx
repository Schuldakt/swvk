/// @file constant_state_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the bit layouts and the normalization of the fixed-function state
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <bit>
#include <cstdlib>
#include <limits>
#include <type_traits>

#include <support/check.hxx>
#include <swtor-vk/constant_state.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Steps through values without any visible pattern
class Sequence {

  public:
    [[nodiscard]] auto next() noexcept -> uint32t {
      constexpr uint64t kStep    = 0x9E3779B97F4A7C15ULL;
      constexpr uint64t kFactor  = 0xBF58476D1CE4E5B9ULL;
      constexpr uint32t kShift   = 32U;

      m_value                   += kStep;
      return static_cast<uint32t>(((m_value ^ (m_value >> kShift)) * kFactor) >> kShift);
    }

    [[nodiscard]] auto nextBool() noexcept -> bool { return (next() & 1U) != 0U; }

  private:
    uint64t m_value = 0U;
};

/// The unsigned integer with the size of a state
template <typename State>
using WordOf = dakt::conditional_t<sizeof(State) == 1U,
                                   uint8t,
                                   dakt::conditional_t<sizeof(State) == 2U, uint16t, uint32t>>;

/// @brief A member of a packed state and the bits where upstream has it
template <typename State> struct Field {
    void    (*set)(State& state, uint32t value) = nullptr;
    uint32t (*get)(const State& state)          = nullptr;
    uint32t mask                                = 0U;
};

/// @brief Writes every value to every field, over all-zero and all-one states
template <typename State, usize N>
void checkFields(test::Checker& checker, const dakt::array<Field<State>, N>& fields) {
  using Word = WordOf<State>;

  for (const Field<State>& field : fields) {
    const auto    Shift = static_cast<uint32t>(dakt::countr_zero(field.mask));
    const uint32t Limit = field.mask >> Shift;

    for (const Word Background : {Word{0U}, dakt::numeric_limits<Word>::max()}) {
      for (uint32t value = 0U; value <= Limit; value++) {
        auto state = dakt::bit_cast<State>(Background);
        field.set(state, value);

        const auto Expected =
          static_cast<Word>((uint32t{Background} & ~field.mask) | (value << Shift));
        checker.check(dakt::bit_cast<Word>(state) == Expected, "bits of a field");
        checker.check(field.get(state) == value, "a value is read back");
      }
    }
  }

  checker.check(dakt::bit_cast<Word>(State()) == 0U, "the default is zero");
}

template <typename T> constexpr auto toUint(T value) noexcept -> uint32t {
  return static_cast<uint32t>(value);
}

// clang-format off
constexpr auto kInputAssemblyFields = dakt::to_array<Field<SwvkInputAssemblyState>>({
  {.set  = [](SwvkInputAssemblyState& s, uint32t v) -> void { s.setPrimitiveRestart(v != 0U); },
   .get  = [](const SwvkInputAssemblyState& s) -> uint32t { return toUint(s.primitiveRestart()); },
   .mask = 0x0010U},
  {.set  = [](SwvkInputAssemblyState& s, uint32t v) -> void { s.setPatchVertexCount(v); },
   .get  = [](const SwvkInputAssemblyState& s) -> uint32t { return s.patchVertexCount(); },
   .mask = 0x07E0U},
});

constexpr auto kRasterizerFields = dakt::to_array<Field<SwvkRasterizerState>>({
  {.set  = [](SwvkRasterizerState& s, uint32t v) -> void { s.setPolygonMode(static_cast<VkPolygonMode>(v)); },
   .get  = [](const SwvkRasterizerState& s) -> uint32t { return toUint(s.polygonMode()); },
   .mask = 0x0003U},
  {.set  = [](SwvkRasterizerState& s, uint32t v) -> void { s.setCullMode(v); },
   .get  = [](const SwvkRasterizerState& s) -> uint32t { return s.cullMode(); },
   .mask = 0x000CU},
  {.set  = [](SwvkRasterizerState& s, uint32t v) -> void { s.setFrontFace(static_cast<VkFrontFace>(v)); },
   .get  = [](const SwvkRasterizerState& s) -> uint32t { return toUint(s.frontFace()); },
   .mask = 0x0010U},
  {.set  = [](SwvkRasterizerState& s, uint32t v) -> void { s.setDepthClip(v != 0U); },
   .get  = [](const SwvkRasterizerState& s) -> uint32t { return toUint(s.depthClip()); },
   .mask = 0x0020U},
  {.set  = [](SwvkRasterizerState& s, uint32t v) -> void { s.setConservativeMode(static_cast<VkConservativeRasterizationModeEXT>(v)); },
   .get  = [](const SwvkRasterizerState& s) -> uint32t { return toUint(s.conservativeMode()); },
   .mask = 0x00C0U},
  {.set  = [](SwvkRasterizerState& s, uint32t v) -> void { s.setSampleCount(v); },
   .get  = [](const SwvkRasterizerState& s) -> uint32t { return s.sampleCount(); },
   .mask = 0x1F00U},
  {.set  = [](SwvkRasterizerState& s, uint32t v) -> void { s.setFlatShading(v != 0U); },
   .get  = [](const SwvkRasterizerState& s) -> uint32t { return toUint(s.flatShading()); },
   .mask = 0x2000U},
  {.set  = [](SwvkRasterizerState& s, uint32t v) -> void { s.setLineMode(static_cast<VkLineRasterizationModeEXT>(v)); },
   .get  = [](const SwvkRasterizerState& s) -> uint32t { return toUint(s.lineMode()); },
   .mask = 0xC000U},
});

constexpr auto kMultisampleFields = dakt::to_array<Field<SwvkMultisampleState>>({
  {.set  = [](SwvkMultisampleState& s, uint32t v) -> void { s.setSampleMask(static_cast<uint16t>(v)); },
   .get  = [](const SwvkMultisampleState& s) -> uint32t { return s.sampleMask(); },
   .mask = 0x0000FFFFU},
  {.set  = [](SwvkMultisampleState& s, uint32t v) -> void { s.setAlphaToCoverage(v != 0U); },
   .get  = [](const SwvkMultisampleState& s) -> uint32t { return toUint(s.alphaToCoverage()); },
   .mask = 0x00010000U},
});

constexpr auto kStencilFields = dakt::to_array<Field<SwvkStencilOp>>({
  {.set  = [](SwvkStencilOp& s, uint32t v) -> void { s.setFailOp(static_cast<VkStencilOp>(v)); },
   .get  = [](const SwvkStencilOp& s) -> uint32t { return toUint(s.failOp()); },
   .mask = 0x00000007U},
  {.set  = [](SwvkStencilOp& s, uint32t v) -> void { s.setPassOp(static_cast<VkStencilOp>(v)); },
   .get  = [](const SwvkStencilOp& s) -> uint32t { return toUint(s.passOp()); },
   .mask = 0x00000038U},
  {.set  = [](SwvkStencilOp& s, uint32t v) -> void { s.setDepthFailOp(static_cast<VkStencilOp>(v)); },
   .get  = [](const SwvkStencilOp& s) -> uint32t { return toUint(s.depthFailOp()); },
   .mask = 0x000001C0U},
  {.set  = [](SwvkStencilOp& s, uint32t v) -> void { s.setCompareOp(static_cast<VkCompareOp>(v)); },
   .get  = [](const SwvkStencilOp& s) -> uint32t { return toUint(s.compareOp()); },
   .mask = 0x00000E00U},
  {.set  = [](SwvkStencilOp& s, uint32t v) -> void { s.setCompareMask(static_cast<uint8t>(v)); },
   .get  = [](const SwvkStencilOp& s) -> uint32t { return s.compareMask(); },
   .mask = 0x00FF0000U},
  {.set  = [](SwvkStencilOp& s, uint32t v) -> void { s.setWriteMask(static_cast<uint8t>(v)); },
   .get  = [](const SwvkStencilOp& s) -> uint32t { return s.writeMask(); },
   .mask = 0xFF000000U},
});

constexpr auto kLogicOpFields = dakt::to_array<Field<SwvkLogicOpState>>({
  {.set  = [](SwvkLogicOpState& s, uint32t v) -> void { s.setLogicOp(v != 0U, s.logicOp()); },
   .get  = [](const SwvkLogicOpState& s) -> uint32t { return toUint(s.logicOpEnable()); },
   .mask = 0x01U},
  {.set  = [](SwvkLogicOpState& s, uint32t v) -> void { s.setLogicOp(s.logicOpEnable(), static_cast<VkLogicOp>(v)); },
   .get  = [](const SwvkLogicOpState& s) -> uint32t { return toUint(s.logicOp()); },
   .mask = 0x1EU},
});

constexpr auto kBlendFields = dakt::to_array<Field<SwvkBlendMode>>({
  {.set  = [](SwvkBlendMode& s, uint32t v) -> void { s.setBlendEnable(v != 0U); },
   .get  = [](const SwvkBlendMode& s) -> uint32t { return toUint(s.blendEnable()); },
   .mask = 0x00000001U},
  {.set  = [](SwvkBlendMode& s, uint32t v) -> void { s.setColorOp(static_cast<VkBlendFactor>(v), s.colorDstFactor(), s.colorBlendOp()); },
   .get  = [](const SwvkBlendMode& s) -> uint32t { return toUint(s.colorSrcFactor()); },
   .mask = 0x0000003EU},
  {.set  = [](SwvkBlendMode& s, uint32t v) -> void { s.setColorOp(s.colorSrcFactor(), static_cast<VkBlendFactor>(v), s.colorBlendOp()); },
   .get  = [](const SwvkBlendMode& s) -> uint32t { return toUint(s.colorDstFactor()); },
   .mask = 0x000007C0U},
  {.set  = [](SwvkBlendMode& s, uint32t v) -> void { s.setColorOp(s.colorSrcFactor(), s.colorDstFactor(), static_cast<VkBlendOp>(v)); },
   .get  = [](const SwvkBlendMode& s) -> uint32t { return toUint(s.colorBlendOp()); },
   .mask = 0x00003800U},
  {.set  = [](SwvkBlendMode& s, uint32t v) -> void { s.setAlphaOp(static_cast<VkBlendFactor>(v), s.alphaDstFactor(), s.alphaBlendOp()); },
   .get  = [](const SwvkBlendMode& s) -> uint32t { return toUint(s.alphaSrcFactor()); },
   .mask = 0x0007C000U},
  {.set  = [](SwvkBlendMode& s, uint32t v) -> void { s.setAlphaOp(s.alphaSrcFactor(), static_cast<VkBlendFactor>(v), s.alphaBlendOp()); },
   .get  = [](const SwvkBlendMode& s) -> uint32t { return toUint(s.alphaDstFactor()); },
   .mask = 0x00F80000U},
  {.set  = [](SwvkBlendMode& s, uint32t v) -> void { s.setAlphaOp(s.alphaSrcFactor(), s.alphaDstFactor(), static_cast<VkBlendOp>(v)); },
   .get  = [](const SwvkBlendMode& s) -> uint32t { return toUint(s.alphaBlendOp()); },
   .mask = 0x07000000U},
  {.set  = [](SwvkBlendMode& s, uint32t v) -> void { s.setWriteMask(v); },
   .get  = [](const SwvkBlendMode& s) -> uint32t { return s.writeMask(); },
   .mask = 0x78000000U},
});

constexpr auto kAttributeFields = dakt::to_array<Field<SwvkPackedVertexAttribute>>({
  {.set  = [](SwvkPackedVertexAttribute& s, uint32t v) -> void { s.location = v; },
   .get  = [](const SwvkPackedVertexAttribute& s) -> uint32t { return s.unpack().location; },
   .mask = 0x0000001FU},
  {.set  = [](SwvkPackedVertexAttribute& s, uint32t v) -> void { s.binding = v; },
   .get  = [](const SwvkPackedVertexAttribute& s) -> uint32t { return s.unpack().binding; },
   .mask = 0x000003E0U},
  {.set  = [](SwvkPackedVertexAttribute& s, uint32t v) -> void { s.format = v; },
   .get  = [](const SwvkPackedVertexAttribute& s) -> uint32t { return toUint(s.unpack().format); },
   .mask = 0x0001FC00U},
  {.set  = [](SwvkPackedVertexAttribute& s, uint32t v) -> void { s.offset = v; },
   .get  = [](const SwvkPackedVertexAttribute& s) -> uint32t { return s.unpack().offset; },
   .mask = 0x0FFE0000U},
});

constexpr auto kBindingFields = dakt::to_array<Field<SwvkPackedVertexBinding>>({
  {.set  = [](SwvkPackedVertexBinding& s, uint32t v) -> void { s.binding = v; },
   .get  = [](const SwvkPackedVertexBinding& s) -> uint32t { return s.unpack().binding; },
   .mask = 0x0000001FU},
  {.set  = [](SwvkPackedVertexBinding& s, uint32t v) -> void { s.extent = v; },
   .get  = [](const SwvkPackedVertexBinding& s) -> uint32t { return s.unpack().extent; },
   .mask = 0x0001FFE0U},
  {.set  = [](SwvkPackedVertexBinding& s, uint32t v) -> void { s.inputRate = v; },
   .get  = [](const SwvkPackedVertexBinding& s) -> uint32t { return toUint(s.unpack().inputRate); },
   .mask = 0x00020000U},
  {.set  = [](SwvkPackedVertexBinding& s, uint32t v) -> void { s.divisor = v; },
   .get  = [](const SwvkPackedVertexBinding& s) -> uint32t { return s.unpack().divisor; },
   .mask = 0xFFFC0000U},
});
// clang-format on

void checkInputAssembly(test::Checker& checker) {
  constexpr uint32t kTopologies   = 16U;
  constexpr uint16t kTopologyMask = 0x000FU;
  constexpr uint16t kRestartBit   = 0x0010U;
  constexpr uint16t kOtherBits    = 0xFFF0U;

  for (uint32t i = 0U; i < kTopologies; i++) {
    const auto Topology = static_cast<VkPrimitiveTopology>(i);
    const auto Expected =
      Topology <= VK_PRIMITIVE_TOPOLOGY_PATCH_LIST ? Topology : VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;

    auto state = dakt::bit_cast<SwvkInputAssemblyState>(kOtherBits);
    state.setPrimitiveTopology(Topology);
    checker.check(
      state.primitiveTopology() == Expected && dakt::bit_cast<uint16t>(state) == (kOtherBits | i),
      "topology");

    const SwvkInputAssemblyState Restart(Topology, true);
    checker.check(dakt::bit_cast<uint16t>(Restart)
                    == (kRestartBit | i)
                    && Restart.primitiveRestart()
                    && Restart.patchVertexCount()
                    == 0U,
                  "constructor");
  }

  // What client APIs pass for a topology that does not exist
  const SwvkInputAssemblyState Invalid(VK_PRIMITIVE_TOPOLOGY_MAX_ENUM, false);
  checker.check(Invalid.primitiveTopology()
                  == VK_PRIMITIVE_TOPOLOGY_MAX_ENUM
                  && dakt::bit_cast<uint16t>(Invalid)
                  == kTopologyMask,
                "invalid topology");
}

void checkVertexInput(test::Checker& checker) {
  constexpr uint32t kCount        = 200'000U;
  constexpr uint32t kSlotMask     = 0x1FU;
  constexpr uint32t kFormatMask   = 0x7FU;
  constexpr uint32t kOffsetMask   = 0x7FFU;
  constexpr uint32t kExtentMask   = 0xFFFU;
  constexpr uint32t kDivisorLimit = 1U << 14U;

  Sequence          sequence;

  for (uint32t i = 0U; i < kCount; i++) {
    const SwvkVertexAttribute Attribute = {
     .location = sequence.next() & kSlotMask,
     .binding  = sequence.next() & kSlotMask,
     .format   = static_cast<VkFormat>(sequence.next() & kFormatMask),
     .offset   = sequence.next() & kOffsetMask,
    };
    const SwvkVertexBinding Binding = {
     .binding   = sequence.next() & kSlotMask,
     .extent    = sequence.next() & kExtentMask,
     .inputRate = static_cast<VkVertexInputRate>(sequence.next() & 1U),
     .divisor   = sequence.next() % (2U * kDivisorLimit),
    };

    const SwvkVertexAttribute A = SwvkVertexInput(Attribute).attribute();
    checker.check(A.location
                    == Attribute.location
                    && A.binding
                    == Attribute.binding
                    && A.format
                    == Attribute.format
                    && A.offset
                    == Attribute.offset,
                  "attribute round trip");

    const SwvkVertexBinding B = SwvkVertexInput(Binding).binding();
    checker.check(B.binding
                    == Binding.binding
                    && B.extent
                    == Binding.extent
                    && B.inputRate
                    == Binding.inputRate
                    && B.divisor
                    == (Binding.divisor < kDivisorLimit ? Binding.divisor : 0U),
                  "binding round trip; a divisor that does not fit becomes 0");
  }
}

void checkComparisons(test::Checker& checker) {
  constexpr uint32t            kCount    = 100'000U;
  constexpr uint32t            kBitCount = 32U;
  constexpr float              kNan      = dakt::numeric_limits<float>::quiet_NaN();

  constexpr SwvkBlendConstants kBlend    = {.r = 0.0F, .g = 1.0F, .b = 2.0F, .a = 3.0F};
  SwvkBlendConstants           blend     = kBlend;
  checker.check(blend == kBlend && !(blend != kBlend), "equal blend constants");
  blend.r = -0.0F;
  checker.check(blend == kBlend, "blend constants are compared as numbers");
  blend.a = kNan;
  checker.check(blend != kBlend && blend != blend, "NaN is not equal to itself");

  checker.check(SwvkDepthBias{.depthBiasClamp = 1.0F}
                  != SwvkDepthBias{}
                  && SwvkDepthBounds{.maxDepthBounds = 1.0F}
                  != SwvkDepthBounds{}
                  && SwvkDepthBiasRepresentation{.depthBiasExact = VK_TRUE}
                  != SwvkDepthBiasRepresentation{},
                "the last member matters");

  Sequence sequence;

  for (uint32t i = 0U; i < kCount; i++) {
    const uint32t Word    = sequence.next();
    const uint32t Other   = Word ^ (1U << (sequence.next() % kBitCount));
    const auto    Op      = dakt::bit_cast<SwvkStencilOp>(Word);
    const auto    Same    = dakt::bit_cast<SwvkStencilOp>(Word);
    const auto    Changed = dakt::bit_cast<SwvkStencilOp>(Other);

    checker.check(Op.eq(Same) && !Op.eq(Changed) && !Changed.eq(Op), "every bit matters");
  }
}

/// @returns The results that a comparison can have: bit 0 for failing, bit 1 for passing
constexpr auto outcomes(VkCompareOp op) noexcept -> uint32t {
  switch (op) {
    case VK_COMPARE_OP_NEVER : return 1U;
    case VK_COMPARE_OP_ALWAYS: return 2U;
    default                  : return 3U;
  }
}

/// @brief What happens to a pixel for one result of the stencil test and one of the depth test
struct Effect {
    bool               possible                                         = false;
    bool               visible                                          = false;
    bool               writesDepth                                      = false;
    VkStencilOp        stencilOp                                        = VK_STENCIL_OP_KEEP;
    uint32t            writeMask                                        = 0U;

    [[nodiscard]] auto operator==(const Effect&) const noexcept -> bool = default;
};

/// The effects for failing and passing stencil tests with failing and passing depth tests
using Effects = dakt::array<Effect, 4>;

/// @returns Everything that a state can do to a pixel on one face
auto effectsOf(const SwvkDepthStencilState& state, const SwvkStencilOp& face) -> Effects {
  constexpr uint32t kPass         = 2U;
  const uint32t     DepthResults  = state.depthTest() ? outcomes(state.depthCompareOp()) : kPass;
  const uint32t     StencilResult = state.stencilTest() ? outcomes(face.compareOp()) : kPass;

  Effects           effects;

  for (uint32t i = 0U; i < effects.size(); i++) {
    const uint32t Depth   = i & 1U;
    const uint32t Stencil = i >> 1U;

    if ((DepthResults & (1U << Depth)) == 0U || (StencilResult & (1U << Stencil)) == 0U) {
      continue;
    }

    Effect& effect           = effects[i];
    effect.possible          = true;
    effect.visible           = i == effects.size() - 1U;

    // Writing a depth that is equal to the old one changes nothing
    effect.writesDepth       = effect.visible
                               && state.depthTest()
                               && state.depthWrite()
                               && state.depthCompareOp()
                               != VK_COMPARE_OP_EQUAL;

    const VkStencilOp PassOp = Depth != 0U ? face.passOp() : face.depthFailOp();
    const VkStencilOp Op     = Stencil != 0U ? PassOp : face.failOp();

    if (state.stencilTest() && face.writeMask() != 0U && Op != VK_STENCIL_OP_KEEP) {
      effect.stencilOp = Op;
      effect.writeMask = face.writeMask();
    }
  }

  return effects;
}

/// @returns A stencil op with values that the normalization looks for more often than others
auto nextStencilOp(Sequence& sequence) -> SwvkStencilOp {
  constexpr uint32t kOpCount = 8U;

  const auto        Next     = [&sequence]() -> VkStencilOp {
    return sequence.nextBool() ? VK_STENCIL_OP_KEEP
                               : static_cast<VkStencilOp>(sequence.next() % kOpCount);
  };

  constexpr auto kCompareOps = dakt::to_array<VkCompareOp>({
   VK_COMPARE_OP_ALWAYS,
   VK_COMPARE_OP_ALWAYS,
   VK_COMPARE_OP_NEVER,
   VK_COMPARE_OP_LESS,
  });

  SwvkStencilOp  op;
  op.setFailOp(Next());
  op.setPassOp(Next());
  op.setDepthFailOp(Next());
  op.setCompareOp(kCompareOps[sequence.next() % kCompareOps.size()]);
  op.setCompareMask(static_cast<uint8t>(sequence.next()));
  op.setWriteMask(sequence.nextBool() ? static_cast<uint8t>(sequence.next()) : uint8t{0U});
  return op;
}

using DepthStencilWords = dakt::array<uint16t, sizeof(SwvkDepthStencilState) / sizeof(uint16t)>;

/// @brief A normalized state does the same as before, and has one form for all that do nothing
void checkDepthStencilNormalize(test::Checker& checker) {
  constexpr uint32t kCount      = 300'000U;
  constexpr uint32t kCompareOps = 8U;

  Sequence          sequence;

  for (uint32t i = 0U; i < kCount; i++) {
    SwvkDepthStencilState state;
    state.setDepthTest(sequence.nextBool());
    state.setDepthWrite(sequence.nextBool());
    state.setStencilTest(sequence.nextBool());
    state.setDepthCompareOp(static_cast<VkCompareOp>(sequence.next() % kCompareOps));
    state.setStencilOpFront(nextStencilOp(sequence));
    state.setStencilOpBack(nextStencilOp(sequence));

    SwvkDepthStencilState normal = state;
    normal.normalize();

    checker.check(effectsOf(state, state.stencilOpFront())
                    == effectsOf(normal, normal.stencilOpFront())
                    && effectsOf(state, state.stencilOpBack())
                    == effectsOf(normal, normal.stencilOpBack()),
                  "the effect stays the same");
    checker.check(normal.depthTest()
                    || (!normal.depthWrite() && normal.depthCompareOp() == VK_COMPARE_OP_ALWAYS),
                  "a disabled depth test");
    checker.check(normal.stencilTest()
                    || (normal.stencilOpFront().eq(SwvkStencilOp())
                        && normal.stencilOpBack().eq(SwvkStencilOp())),
                  "a disabled stencil test");

    SwvkDepthStencilState again = normal;
    again.normalize();
    checker.check(dakt::bit_cast<DepthStencilWords>(again)
                    == dakt::bit_cast<DepthStencilWords>(normal),
                  "normalizing twice changes nothing");
  }
}

/// @brief Cases with a known result
void checkDepthStencilCases(test::Checker& checker) {
  constexpr uint8t      kMask = 0xFFU;

  SwvkDepthStencilState state;
  state.setDepthTest(true);
  state.setDepthWrite(true);
  state.setDepthCompareOp(VK_COMPARE_OP_ALWAYS);
  state.normalize();
  checker.check(state.depthTest() && state.depthWrite(), "a depth test that only writes is kept");

  state.setDepthWrite(false);
  state.normalize();
  checker.check(!state.depthTest(), "a depth test that does nothing is turned off");

  for (const VkCompareOp Op : {VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_NEVER}) {
    state = {};
    state.setDepthTest(true);
    state.setDepthWrite(true);
    state.setDepthCompareOp(Op);
    state.normalize();
    checker.check(state.depthTest() && !state.depthWrite(), "writes without effect");
  }

  // Counts what passes, on the front face only
  SwvkStencilOp count;
  count.setCompareOp(VK_COMPARE_OP_ALWAYS);
  count.setFailOp(VK_STENCIL_OP_ZERO);
  count.setPassOp(VK_STENCIL_OP_INCREMENT_AND_CLAMP);
  count.setDepthFailOp(VK_STENCIL_OP_INVERT);
  count.setCompareMask(kMask);
  count.setWriteMask(kMask);

  SwvkStencilOp nothing;
  nothing.setCompareOp(VK_COMPARE_OP_ALWAYS);

  state = {};
  state.setStencilTest(true);
  state.setStencilOpFront(count);
  state.setStencilOpBack(nothing);
  state.normalize();
  checker.check(state.stencilTest()
                  && state.stencilOpFront().passOp()
                  == VK_STENCIL_OP_INCREMENT_AND_CLAMP
                  && state.stencilOpFront().failOp()
                  == VK_STENCIL_OP_KEEP
                  && state.stencilOpFront().depthFailOp()
                  == VK_STENCIL_OP_KEEP,
                "ops that are never used are reset");

  state.setStencilOpFront(nothing);
  state.normalize();
  checker.check(!state.stencilTest(), "a stencil test that does nothing is turned off");
}

/// @brief What a blend mode does to the color or to the alpha channel
struct ChannelEffect {
    VkColorComponentFlags mask     = 0U;
    bool                  replaces = false;
    VkBlendFactor         src      = VK_BLEND_FACTOR_ZERO;
    VkBlendFactor         dst      = VK_BLEND_FACTOR_ZERO;
    VkBlendOp             op       = VK_BLEND_OP_ADD;

    [[nodiscard]] auto    operator==(const ChannelEffect&) const noexcept -> bool = default;
};

auto channelEffect(bool                  enable,
                   VkColorComponentFlags mask,
                   VkBlendFactor         src,
                   VkBlendFactor         dst,
                   VkBlendOp             op) -> ChannelEffect {
  const bool bAdd      = op == VK_BLEND_OP_ADD;
  const bool bKeeps    = bAdd && src == VK_BLEND_FACTOR_ZERO && dst == VK_BLEND_FACTOR_ONE;
  const bool bReplaces = bAdd && src == VK_BLEND_FACTOR_ONE && dst == VK_BLEND_FACTOR_ZERO;

  if (mask == 0U || (enable && bKeeps)) {
    return {};
  }

  if (!enable || bReplaces) {
    return {.mask = mask, .replaces = true};
  }

  return {.mask = mask, .replaces = false, .src = src, .dst = dst, .op = op};
}

auto colorEffect(const SwvkBlendMode& mode) -> ChannelEffect {
  return channelEffect(mode.blendEnable(),
                       mode.writeMask() & ~toUint(VK_COLOR_COMPONENT_A_BIT),
                       mode.colorSrcFactor(),
                       mode.colorDstFactor(),
                       mode.colorBlendOp());
}

auto alphaEffect(const SwvkBlendMode& mode) -> ChannelEffect {
  return channelEffect(mode.blendEnable(),
                       mode.writeMask() & toUint(VK_COLOR_COMPONENT_A_BIT),
                       mode.alphaSrcFactor(),
                       mode.alphaDstFactor(),
                       mode.alphaBlendOp());
}

/// @brief Goes through all write masks with all combinations of a few factors and operations
void checkBlendNormalize(test::Checker& checker) {
  constexpr uint32t kMaskCount = 16U;
  constexpr auto    kFactors   = dakt::to_array<VkBlendFactor>({
   VK_BLEND_FACTOR_ZERO,
   VK_BLEND_FACTOR_ONE,
   VK_BLEND_FACTOR_SRC_ALPHA,
   VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA,
  });
  constexpr auto    kOps       = dakt::to_array<VkBlendOp>({VK_BLEND_OP_ADD, VK_BLEND_OP_MAX});
  constexpr usize   kEquations = kFactors.size() * kFactors.size() * kOps.size();

  const auto Src = [&kFactors](usize i) -> VkBlendFactor { return kFactors[i % kFactors.size()]; };
  const auto Dst = [&kFactors](usize i) -> VkBlendFactor {
    return kFactors[(i / kFactors.size()) % kFactors.size()];
  };
  const auto Op = [&kOps, &kFactors](usize i) -> VkBlendOp {
    return kOps[i / (kFactors.size() * kFactors.size())];
  };

  for (usize i = 0U; i < kEquations * kEquations * kMaskCount * 2U; i++) {
    const usize   Color = i % kEquations;
    const usize   Alpha = (i / kEquations) % kEquations;
    const usize   Rest  = i / (kEquations * kEquations);

    SwvkBlendMode mode;
    mode.setBlendEnable(Rest >= kMaskCount);
    mode.setWriteMask(static_cast<VkColorComponentFlags>(Rest % kMaskCount));
    mode.setColorOp(Src(Color), Dst(Color), Op(Color));
    mode.setAlphaOp(Src(Alpha), Dst(Alpha), Op(Alpha));

    SwvkBlendMode normal = mode;
    normal.normalize();

    checker.check(
      colorEffect(mode) == colorEffect(normal) && alphaEffect(mode) == alphaEffect(normal),
      "the effect stays the same");
    checker.check(normal.writeMask() == (colorEffect(mode).mask | alphaEffect(mode).mask),
                  "channels that are kept are not written");
    checker.check(normal.blendEnable()
                    == ((colorEffect(mode).mask != 0U && !colorEffect(mode).replaces)
                        || (alphaEffect(mode).mask != 0U && !alphaEffect(mode).replaces)),
                  "blending is only on if it is needed");

    SwvkBlendMode expected;
    expected.setWriteMask(normal.writeMask());

    checker.check(
      normal.blendEnable() || dakt::bit_cast<uint32t>(normal) == dakt::bit_cast<uint32t>(expected),
      "without blending only the write mask is left");

    SwvkBlendMode again = normal;
    again.normalize();
    checker.check(dakt::bit_cast<uint32t>(again) == dakt::bit_cast<uint32t>(normal),
                  "normalizing twice changes nothing");
  }
}

auto run() -> int {
  test::Checker checker;

  checkFields(checker, kInputAssemblyFields);
  checkFields(checker, kRasterizerFields);
  checkFields(checker, kMultisampleFields);
  checkFields(checker, kStencilFields);
  checkFields(checker, kLogicOpFields);
  checkFields(checker, kBlendFields);
  checkFields(checker, kAttributeFields);
  checkFields(checker, kBindingFields);

  checkInputAssembly(checker);
  checkVertexInput(checker);
  checkComparisons(checker);
  checkDepthStencilNormalize(checker);
  checkDepthStencilCases(checker);
  checkBlendNormalize(checker);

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
