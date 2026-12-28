/// @file condition_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws with every kind of condition that a Direct3D 9 shader can have, on the driver of
/// the
///        machine, and looks at which branch ran
/// @version 0.1
/// @date 2026-12-26
///
/// The expected results are those of Microsoft's Direct3D 9. DXVK ignores the "!" of "if !b0" and
/// the predicate of texkill, and makes an invalid shader of "breakp p0.x".

#include <core/config>

#include <array>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace sm3 = dxbc_spv::sm3;

using dxbc_spv::util::Component;
using dxbc_spv::util::Swizzle;
using sm3::OpCode;
using sm3::OperandModifier;
using sm3::RegisterType;
using sm3::test::Bytecode;
using sm3::test::makeDst;
using sm3::test::makeOp;
using sm3::test::makeSrc;
using test::DeviceSetup;
using test::draw::Canvas;
using test::draw::Color;
using test::draw::Image;
using test::draw::kSize;
using test::real::RealDevice;

/// Size of the square that one draw covers
constexpr LONG kCell            = 4;
constexpr LONG kCellsInRow      = kSize / kCell;

/// Every shader is drawn with all values of two booleans
constexpr uint32t kCombinations = 4U;

constexpr uint32t kGreater      = 1U;

constexpr uint32t kR0           = makeDst(RegisterType::kTemp, 0U);
constexpr uint32t kLoop         = makeSrc(RegisterType::kConstInt, 0U);

// Float constants: 0 to 3 are the colors

constexpr uint32t kValues       = 4U; ///< The booleans as 0 or 1 in X and Y, then 1 and 0
constexpr uint32t kHalf         = 5U; ///< One half
constexpr uint32t kNegativeY    = 6U; ///< Only Y is negative

constexpr dakt::array<D3DCOLOR, 4> kColors = {
 Color::kGreen, Color::kRed, Color::kBlue, Color::kWhite};

/// What is left of a pixel that the shader discards
constexpr D3DCOLOR kDiscarded = Color::kBlack;

using Add                     = dakt::function<void(Bytecode& code)>;
using Expect                  = dakt::function<D3DCOLOR(bool first, bool second)>;

/// @brief A shader, and its color for the values of b0 and b1, or of p0.x and p0.y
struct Case {
    dakt::string name;
    Add          add;
    Expect       expect;
};

constexpr auto modifier(bool negated) -> OperandModifier {
  return negated ? OperandModifier::kNot : OperandModifier::kNone;
}

constexpr auto boolean(uint32t index, bool negated) -> uint32t {
  return makeSrc(RegisterType::kConstBool, index, Swizzle::identity(), modifier(negated));
}

constexpr auto predicate(Swizzle swizzle, bool negated) -> uint32t {
  return makeSrc(RegisterType::kPredicate, 0U, swizzle, modifier(negated));
}

constexpr auto constant(uint32t index, OperandModifier operandModifier = OperandModifier::kNone)
  -> uint32t {
  return makeSrc(RegisterType::kConst, index, Swizzle::identity(), operandModifier);
}

constexpr auto predicated(OpCode opCode) -> uint32t {
  return sm3::token::kOpPredicated.set(makeOp(opCode), 1U);
}

/// @brief Copies a constant to r0, which is the color in the end
auto select(Bytecode& code, uint32t index) -> Bytecode& {
  return code.add(OpCode::kMov, {kR0, constant(index)});
}

/// @brief Sets the predicate to both booleans, true and false
auto setPredicate(Bytecode& code) -> Bytecode& {
  return code.add(makeOp(OpCode::kSetP, kGreater),
                  {makeDst(RegisterType::kPredicate, 0U), constant(kValues), constant(kHalf)});
}

/// @returns The first color if a value is true, or false if it is negated
auto choose(bool value, bool negated) -> D3DCOLOR {
  return value != negated ? kColors[0U] : kColors[1U];
}

/// @brief Conditions of if, with and without else
void addBranches(dakt::vector<Case>& cases, bool negated) {
  const dakt::string Not = negated ? "!" : "";

  cases.push_back({.name = "if " + Not + "b0",
                   .add  = [negated](Bytecode& code) -> void {
                     select(code, 1U).add(OpCode::kIf, {boolean(0U, negated)});
                     select(code, 0U).add(OpCode::kEndIf);
                   },
                   .expect = [negated](bool first, bool /*second*/) -> D3DCOLOR {
                     return choose(first, negated);
                   }});

  cases.push_back({.name = "if " + Not + "b1, else",
                   .add  = [negated](Bytecode& code) -> void {
                     code.add(OpCode::kIf, {boolean(1U, negated)});
                     select(code, 0U).add(OpCode::kElse);
                     select(code, 1U).add(OpCode::kEndIf);
                   },
                   .expect = [negated](bool /*first*/, bool second) -> D3DCOLOR {
                     return choose(second, negated);
                   }});

  cases.push_back({.name = "if " + Not + "p0.y",
                   .add  = [negated](Bytecode& code) -> void {
                     setPredicate(code).add(OpCode::kIf,
                                            {predicate(Swizzle(Component::kY), negated)});
                     select(code, 0U).add(OpCode::kElse);
                     select(code, 1U).add(OpCode::kEndIf);
                   },
                   .expect = [negated](bool /*first*/, bool second) -> D3DCOLOR {
                     return choose(second, negated);
                   }});

  for (const bool bInnerNegated : {false, true}) {
    cases.push_back(
      {.name = "nested, if " + Not + "b0 and " + (bInnerNegated ? "!b1" : "b1"),
       .add  = [negated, bInnerNegated](Bytecode& code) -> void {
         code.add(OpCode::kIf, {boolean(0U, negated)})
           .add(OpCode::kIf, {boolean(1U, bInnerNegated)});
         select(code, 0U).add(OpCode::kElse);
         select(code, 1U).add(OpCode::kEndIf).add(OpCode::kElse);
         code.add(OpCode::kIf, {boolean(1U, bInnerNegated)});
         select(code, 2U).add(OpCode::kElse);
         select(code, 3U).add(OpCode::kEndIf).add(OpCode::kEndIf);
       },
       .expect = [negated, bInnerNegated](bool first, bool second) -> D3DCOLOR {
         return kColors[(first != negated ? 0U : 2U) + (second != bInnerNegated ? 0U : 1U)];
       }});
  }
}

/// @brief Other instructions with a condition or a predicate
void addOthers(dakt::vector<Case>& cases, bool negated) {
  const dakt::string Not = negated ? "!" : "";

  cases.push_back({.name = "breakp " + Not + "p0.y",
                   .add  = [negated](Bytecode& code) -> void {
                     setPredicate(code).add(OpCode::kRep, {kLoop});
                     select(code, 0U).add(OpCode::kBreakP,
                                          {predicate(Swizzle(Component::kY), negated)});
                     select(code, 1U).add(OpCode::kBreak).add(OpCode::kEndRep);
                   },
                   .expect = [negated](bool /*first*/, bool second) -> D3DCOLOR {
                     return choose(second, negated);
                   }});

  cases.push_back({.name = "mov with " + Not + "p0.x",
                   .add  = [negated](Bytecode& code) -> void {
                     select(setPredicate(code), 1U)
                       .add(predicated(OpCode::kMov),
                            {kR0, predicate(Swizzle(Component::kX), negated), constant(0U)});
                   },
                   .expect = [negated](bool first, bool /*second*/) -> D3DCOLOR {
                     return choose(first, negated);
                   }});

  // Only the component Y can discard the pixel
  for (const bool bReplicated : {false, true}) {
    const Swizzle Selected = bReplicated ? Swizzle(Component::kX) : Swizzle::identity();

    cases.push_back({.name = "texkill with " + Not + (bReplicated ? "p0.x" : "p0"),
                     .add  = [negated, Selected](Bytecode& code) -> void {
                       select(setPredicate(code), kNegativeY)
                         .add(predicated(OpCode::kTexKill), {kR0, predicate(Selected, negated)});
                       select(code, 0U);
                     },
                     .expect = [negated, bReplicated](bool first, bool second) -> D3DCOLOR {
                       return (bReplicated ? first : second) != negated ? kDiscarded : kColors[0U];
                     }});
  }
}

/// @brief Subroutines with a condition, which come after the main function
auto makeCallShader(uint32t condition) -> Bytecode {
  Bytecode code(sm3::ShaderType::kPixel, test::draw::kModel3, 0U);
  select(setPredicate(code), 1U)
    .add(OpCode::kCallNz, {makeSrc(RegisterType::kLabel, 0U), condition})
    .add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 0U), makeSrc(RegisterType::kTemp, 0U)})
    .add(OpCode::kRet)
    .add(OpCode::kLabel, {makeDst(RegisterType::kLabel, 0U)});
  select(code, 0U).add(OpCode::kRet);
  return code.end();
}

/// @brief Modifiers of the operands of a comparison, which are not booleans
void addComparisons(dakt::vector<Case>& cases) {
  const auto IsFirst = [](bool first, bool /*second*/) -> D3DCOLOR { return choose(first, false); };
  const auto IsNotFirst = [](bool first, bool /*second*/) -> D3DCOLOR {
    return choose(first, true);
  };

  // -c4.x > -c5.x is c4.x < c5.x
  cases.push_back(
    {.name = "if_gt with signs",
     .add  = [](Bytecode& code) -> void {
       code.add(makeOp(OpCode::kIfC, kGreater),
                {constant(kValues, OperandModifier::kNeg), constant(kHalf, OperandModifier::kNeg)});
       select(code, 0U).add(OpCode::kElse);
       select(code, 1U).add(OpCode::kEndIf);
     },
     .expect = IsNotFirst});

  cases.push_back({.name = "setp_gt with signs and absolute values",
                   .add  = [](Bytecode& code) -> void {
                     code
                       .add(makeOp(OpCode::kSetP, kGreater),
                            {makeDst(RegisterType::kPredicate, 0U),
                             constant(kValues, OperandModifier::kAbs),
                             constant(kHalf, OperandModifier::kAbs)})
                       .add(OpCode::kIf, {predicate(Swizzle(Component::kX), false)});
                     select(code, 0U).add(OpCode::kElse);
                     select(code, 1U).add(OpCode::kEndIf);
                   },
                   .expect = IsFirst});
}

/// @brief A shader that is ready to be drawn
struct Drawable {
    dakt::string               name;
    Com<IDirect3DPixelShader9> shader;
    Expect                     expect;
};

auto createShaders(const Canvas& canvas) -> dakt::vector<Drawable> {
  dakt::vector<Case> cases;

  for (const bool bNegated : {false, true}) {
    addBranches(cases, bNegated);
    addOthers(cases, bNegated);
  }

  addComparisons(cases);

  dakt::vector<Drawable> shaders;

  for (const Case& entry : cases) {
    Bytecode code(sm3::ShaderType::kPixel, test::draw::kModel3, 0U);
    entry.add(code);
    code.add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 0U), makeSrc(RegisterType::kTemp, 0U)})
      .end();
    shaders.push_back(
      {.name = entry.name, .shader = canvas.createPixelShader(code), .expect = entry.expect});
  }

  for (const bool bNegated : {false, true}) {
    shaders.push_back({.name   = bNegated ? "callnz !b0" : "callnz b0",
                       .shader = canvas.createPixelShader(makeCallShader(boolean(0U, bNegated))),
                       .expect = [bNegated](bool first, bool /*second*/) -> D3DCOLOR {
                         return choose(first, bNegated);
                       }});
    shaders.push_back({.name   = bNegated ? "callnz !p0.y" : "callnz p0.y",
                       .shader = canvas.createPixelShader(
                         makeCallShader(predicate(Swizzle(Component::kY), bNegated))),
                       .expect = [bNegated](bool /*first*/, bool second) -> D3DCOLOR {
                         return choose(second, bNegated);
                       }});
  }

  return shaders;
}

/// @returns The square of a draw
auto cellRect(usize index) -> RECT {
  const LONG lLeft = static_cast<LONG>(index) % kCellsInRow * kCell;
  const LONG lTop  = static_cast<LONG>(index) / kCellsInRow * kCell;
  return {.left = lLeft, .top = lTop, .right = lLeft + kCell, .bottom = lTop + kCell};
}

/// @returns Whether a part of an image has only one color
auto hasColor(const Image& image, const RECT& rect, D3DCOLOR color) -> bool {
  for (LONG y = rect.top; y < rect.bottom; y++) {
    for (LONG x = rect.left; x < rect.right; x++) {
      if (image.at(x, y) != color) {
        return false;
      }
    }
  }

  return true;
}

void setConstants(const Canvas& canvas, bool first, bool second) {
  using Vector                           = dakt::array<float, 4>;
  constexpr float               kMiddle  = 0.5F;
  constexpr dakt::array<int, 4> kCounts  = {3, 0, 0, 0};

  const dakt::array<BOOL, 2>    Booleans = {first ? TRUE : FALSE, second ? TRUE : FALSE};
  const dakt::array<Vector, 7>  Vectors  = {
   {
    {0.0F, 1.0F, 0.0F, 1.0F},
    {1.0F, 0.0F, 0.0F, 1.0F},
    {0.0F, 0.0F, 1.0F, 1.0F},
    {1.0F, 1.0F, 1.0F, 1.0F},
    {first ? 1.0F : 0.0F, second ? 1.0F : 0.0F, 1.0F, 0.0F},
    {kMiddle, kMiddle, kMiddle, kMiddle},
    {1.0F, -1.0F, 1.0F, 1.0F},
    }
  };

  canvas->SetPixelShaderConstantB(0U, Booleans.data(), static_cast<UINT>(Booleans.size()));
  canvas->SetPixelShaderConstantI(0U, kCounts.data(), 1U);
  canvas->SetPixelShaderConstantF(0U, Vectors.front().data(), static_cast<UINT>(Vectors.size()));
}

void checkDevice(test::Checker& checker, const RealDevice& real) {
  const DeviceSetup            Setup(real.device());
  const Canvas                 Target(Setup);
  const dakt::vector<Drawable> Shaders = createShaders(Target);
  const auto                   Surface = Target.createTarget();

  Target.bind(Surface.ptr(), kDiscarded);

  for (uint32t i = 0U; i < kCombinations; i++) {
    setConstants(Target, (i & 1U) != 0U, (i & 2U) != 0U);

    for (usize k = 0U; k < Shaders.size(); k++) {
      Target->SetPixelShader(Shaders[k].shader.ptr());
      Target.drawQuad(cellRect((k * kCombinations) + i), Color::kWhite);
    }
  }

  const Image Result = Target.read(Surface.ptr());

  for (usize k = 0U; k < Shaders.size(); k++) {
    const Drawable& shader = Shaders[k];
    checker.check(shader.shader != nullptr, "the shader can be created: " + shader.name);

    for (uint32t i = 0U; i < kCombinations; i++) {
      const bool bFirst  = (i & 1U) != 0U;
      const bool bSecond = (i & 2U) != 0U;
      checker.check(
        hasColor(Result, cellRect((k * kCombinations) + i), shader.expect(bFirst, bSecond)),
        shader.name + (bFirst ? ", true" : ", false") + (bSecond ? ", true" : ", false"));
    }
  }

  Target.reset();
  // The state still holds the last objects
  Setup->flush();
}

void run(test::Checker& checker) {
  test::real::forEachModel(
    checker, [&checker](const RealDevice& real) -> void { checkDevice(checker, real); });
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
