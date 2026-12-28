/// @file dominance_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares dominance relations with a search for paths
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/test_shader.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

constexpr uint32t kBlocks = 70U;
constexpr uint32t kGraphs = 12U;

/// @brief Blocks and the indices of their successors
struct Graph {
    dakt::vector<SsaDef>                blocks;
    dakt::vector<dakt::vector<uint32t>> successors;
};

/// @returns Whether there is a path from @p start to a block without successors that does not go
///          through @p avoid
auto canLeave(const Graph& graph, uint32t start, uint32t avoid) -> bool {
  dakt::vector<uint32t> queue = {start};
  dakt::vector<bool>    seen(graph.blocks.size());

  while (!queue.empty()) {
    const uint32t Block = queue.back();
    queue.pop_back();

    if (Block == avoid || seen[Block]) {
      continue;
    }

    if (graph.successors[Block].empty()) {
      return true;
    }

    seen[Block] = true;
    queue.insert(queue.end(), graph.successors[Block].begin(), graph.successors[Block].end());
  }

  return false;
}

/// @returns Whether each block can be reached from the first one without going through @p avoid
auto findReachable(const Graph& graph, uint32t avoid) -> dakt::vector<bool> {
  dakt::vector<uint32t> queue = {0U};
  dakt::vector<bool>    seen(graph.blocks.size());

  while (!queue.empty()) {
    const uint32t Block = queue.back();
    queue.pop_back();

    if (Block == avoid || seen[Block]) {
      continue;
    }

    seen[Block] = true;
    queue.insert(queue.end(), graph.successors[Block].begin(), graph.successors[Block].end());
  }

  return seen;
}

/// @brief Builds a graph in which every block can be reached and leads to the last one
auto makeGraph(Builder& builder, uint32t seed) -> Graph {
  constexpr uint32t kMultiplier = 1103515245U;
  constexpr uint32t kIncrement  = 12345U;
  constexpr uint32t kShift      = 16U;

  Graph             graph;
  graph.successors.resize(kBlocks);

  const SsaDef Condition = builder.makeConstant(true);
  builder.add(Op::makeFunction(Type()));

  for (uint32t i = 0U; i < kBlocks; i++) {
    graph.blocks.push_back(builder.add(Op::makeLabel()));
  }

  for (uint32t i = 0U; i + 1U < kBlocks; i++) {
    seed                 = (seed * kMultiplier) + kIncrement;
    const uint32t Random = seed >> kShift;
    // Going back to the first block would make it have a predecessor
    const uint32t Target = 1U + (Random % (kBlocks - 1U));
    graph.successors[i]  = {i + 1U, Target};
    builder.addAfter(
      graph.blocks[i],
      Op::makeBranchConditional(Condition, graph.blocks[i + 1U], graph.blocks[Target]));
  }

  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());
  return graph;
}

/// @brief Checks both relations for one block against their definition
void checkBlock(test::Checker&        checker,
                const DominanceGraph& dominance,
                const Graph&          graph,
                uint32t               block) {
  const auto Reachable = findReachable(graph, block);

  for (uint32t i = 0U; i < kBlocks; i++) {
    checker.check(dominance.dominates(graph.blocks[block], graph.blocks[i]) == !Reachable[i],
                  "dominates");
    checker.check(dominance.postDominates(graph.blocks[block], graph.blocks[i])
                    == !canLeave(graph, i, block),
                  "post-dominates");
  }

  const SsaDef Block     = graph.blocks[block];
  const SsaDef Dominator = dominance.getImmediateDominator(Block);
  const SsaDef PostDom   = dominance.getImmediatePostDominator(Block);
  checker.check(static_cast<bool>(Dominator)
                  == (block != 0U)
                  && static_cast<bool>(PostDom)
                  == (block + 1U != kBlocks),
                "roots of the trees");

  for (const SsaDef Other : graph.blocks) {
    if (Dominator && Other != Block && dominance.dominates(Other, Block)) {
      checker.check(dominance.dominates(Other, Dominator), "immediate dominator is the closest");
    }

    if (PostDom && Other != Block && dominance.postDominates(Other, Block)) {
      checker.check(dominance.postDominates(Other, PostDom),
                    "immediate post-dominator is the closest");
    }

    const SsaDef Common = dominance.getClosestCommonDominator(Block, Other);
    checker.check(!Common
                    || (dominance.dominates(Common, Block) && dominance.dominates(Common, Other)),
                  "common dominator");
  }
}

void checkGraphs(test::Checker& checker) {
  for (uint32t seed = 0U; seed < kGraphs; seed++) {
    Builder              builder;
    const Graph          Blocks = makeGraph(builder, seed);
    const DominanceGraph Dominance(builder);

    for (uint32t i = 0U; i < kBlocks; i++) {
      checkBlock(checker, Dominance, Blocks, i);
    }
  }
}

void checkDefinitions(test::Checker& checker) {
  Builder        builder;
  const Shader   Parts = makeShader(builder);
  DominanceGraph dominance(builder);

  checker.check(
    dominance.getBlockForDef(Parts.load)
      == Parts.entry
      && dominance.getBlockForDef(Parts.entry)
      == Parts.entry
      && isBranchInstruction(builder.getOp(dominance.getBlockTerminator(Parts.entry)).getOpCode()),
    "blocks of instructions");
  checker.check(dominance.defDominates(Parts.load, Parts.derivative)
                  && !dominance.defDominates(Parts.derivative, Parts.load)
                  && dominance.defDominates(Parts.derivative, Parts.exit)
                  && dominance.defDominates(Parts.input, Parts.load)
                  && !dominance.defDominates(Parts.load, Parts.input),
                "defDominates");
  checker.check(dominance.getClosestCommonDominator(Parts.thenBlock, Parts.exit)
                  == Parts.merge
                  || dominance.getClosestCommonDominator(Parts.thenBlock, Parts.exit)
                  == Parts.entry,
                "common dominator of a branch");

  const SsaDef Added =
    builder.addAfter(Parts.merge, Op::makeFNeg(Type(ScalarType::kF32), Parts.load));
  dominance.setBlockForDef(Added, Parts.merge);
  checker.check(
    dominance.getBlockForDef(Added) == Parts.merge && dominance.defDominates(Parts.load, Added),
    "setBlockForDef");
}

auto run() -> int {
  test::Checker checker;

  checkGraphs(checker);
  checkDefinitions(checker);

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
