/// @file builder_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the instruction list, use lists and the container for definitions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/container.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <support/check.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

using Ids = dakt::vector<uint32t>;

/// @returns The definitions of a range of instructions, in order
template <typename Range> auto defs(const Range& range) -> dakt::vector<uint32t> {
  dakt::vector<uint32t> result;

  for (const Op& op : range) {
    result.push_back(op.getDef().getId());
  }

  return result;
}

void checkContainer(test::Checker& checker) {
  constexpr uint32t  kFar = 100000U;

  Container<uint32t> container;
  uint32t&           first = container[SsaDef(1U)];
  first                    = 1U;
  container[SsaDef(kFar)]  = 2U;

  const auto& kView        = container;
  checker.check(&container.at(SsaDef(1U)) == &first && kView.at(SsaDef(1U)) == 1U,
                "elements do not move");
  checker.check(container.getMaxValidDef()
                  == SsaDef(kFar)
                  && kView[SsaDef(kFar)]
                  == 2U
                  && kView[SsaDef(kFar + 1U)]
                  == 0U
                  && container.getMaxValidDef()
                  == SsaDef(kFar),
                "reading does not grow");
  checker.check(container.allocSsaDef() == SsaDef(kFar + 1U), "allocation");

  const Container<uint32t> Moved = dakt::move(container);
  checker.check(&Moved.at(SsaDef(1U)) == &first, "moving keeps elements in place");
}

void checkOrder(test::Checker& checker) {
  const Type   Float(ScalarType::kF32);
  Builder      builder;

  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  const SsaDef End      = builder.add(Op::makeFunctionEnd());
  const SsaDef One      = builder.makeConstant(1.0F);
  builder.setCursor(Function);
  const SsaDef Neg = builder.add(Op::makeFNeg(Float, One));
  const SsaDef Abs = builder.add(Op::makeFAbs(Float, Neg));

  checker.check(defs(builder.getDeclarations())
                  == Ids{One.getId()}
                  && defs(builder.getCode())
                  == Ids{Function.getId(), Neg.getId(), Abs.getId(), End.getId()},
                "declarations go first, code goes to the cursor");
  checker.check(builder.makeConstant(1.0F) == One && builder.makeConstant(-1.0F) != One,
                "constants are unique");
  checker.check(builder.makeConstantZero(Type(ScalarType::kF32, 2U))
                  == builder.makeConstant(0.0F, 0.0F)
                  && builder.makeUndef(Float)
                  == builder.makeUndef(Float),
                "zero and undefined");

  const SsaDef Before = builder.addBefore(End, Op::makeFSqrt(Float, One));
  const SsaDef After  = builder.addAfter(Function, Op::makeFRcp(Float, One));
  builder.reorderBefore(Neg, Before, Before);
  checker.check(defs(builder.getCode())
                  == Ids{Function.getId(),
                         After.getId(),
                         Before.getId(),
                         Neg.getId(),
                         Abs.getId(),
                         End.getId()},
                "insertion and reordering");

  auto iter = builder.iter(Neg);
  ++iter;
  const auto Second = iter++;
  checker.check(Second->getDef() == Abs && (*iter).getDef() == End, "iterating forwards");
  --iter;
  const auto Previous = iter--;
  checker.check(Previous == Second && iter == builder.iter(Neg), "iterating backwards");
  checker.check(builder.getPrev(Neg) == Before && !builder.getNext(End), "neighbors");

  // The cursor falls back to the instruction before the one that is removed
  checker.check(builder.setCursor(Neg) == Abs, "adding moves the cursor");
  builder.setCursor(Abs);
  checker.check(builder.remove(Abs) == End && builder.setCursor(SsaDef()) == Neg, "removal");
  checker.check(builder.add(Op::makeFAbs(Float, Neg)) == Abs && builder.getPrev(Abs) == End,
                "definitions are used again");

  builder.clear();
  checker.check(builder.begin()
                  == builder.end()
                  && builder.getDefCount()
                  == 1U
                  && builder.makeConstant(1.0F)
                  == SsaDef(1U),
                "clear");
}

void checkUses(test::Checker& checker) {
  const Type   Float(ScalarType::kF32);
  Builder      builder;

  const SsaDef One = builder.makeConstant(1.0F);
  const SsaDef Two = builder.makeConstant(-1.0F);
  const SsaDef Sum = builder.add(Op::makeFAdd(Float, One, One));
  const SsaDef Mul = builder.add(Op::makeFMul(Float, One, Sum));

  checker.check(
    defs(builder.getUses(One)) == Ids{Sum.getId(), Mul.getId()} && builder.getUseCount(One) == 2U,
    "every user is listed once");

  SmallVector<SsaDef, 2U> uses;
  builder.getUses(One, uses);
  checker.check(uses.size() == 2U && uses.back() == Mul, "copied uses");

  const auto Range = builder.getUses(One);
  auto       iter  = Range.begin();
  const auto First = iter++;
  checker.check(First->getDef() == Sum && iter->getDef() == Mul, "iterating uses forwards");
  const auto Second = iter--;
  checker.check(Second->getDef() == Mul && iter == First, "iterating uses backwards");
  ++iter;
  ++iter;
  checker.check(iter == Range.end(), "end of the uses");
  --iter;
  checker.check((*iter).getDef() == Mul, "last use");

  builder.rewriteOp(Sum, Op::makeFAdd(Float, Two, Two));
  checker.check(defs(builder.getUses(One))
                  == Ids{Mul.getId()}
                  && defs(builder.getUses(Two))
                  == Ids{Sum.getId()}
                  && builder.getOp(Sum).getDef()
                  == Sum,
                "rewriteOp");

  checker.check(builder.rewriteDef(Sum, Two)
                  == Mul
                  && !builder.getOp(Sum)
                  && builder.getOpForOperand(Mul, 1U).isConstant()
                  && defs(builder.getUses(Two))
                  == Ids{Mul.getId()},
                "rewriteDef");

  builder.setOpFlags(Mul, OpFlag::kPrecise);
  builder.setOpType(Mul, Type(ScalarType::kMinF16));
  checker.check(builder.getOp(Mul).getFlags().test(OpFlag::kPrecise)
                  && builder.getOp(Mul).getType()
                  == ScalarType::kMinF16,
                "flags and type");

  builder.removeOp(builder.getOp(Mul));
  builder.remove(One);
  checker.check(builder.getUseCount(Two) == 0U && builder.makeConstant(1.0F) == One,
                "a removed constant can be added again");
}

auto run() -> int {
  test::Checker checker;

  checkContainer(checker);
  checkOrder(checker);
  checkUses(checker);

  return checker.exitCode();
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::dxbc_spv::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
