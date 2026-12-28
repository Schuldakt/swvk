/// @file divergence_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the scope in which values of a pixel shader are uniform
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <string_view>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/divergence.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/test_shader.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv {

namespace {

using namespace ir;

void checkPixelShader(test::Checker& checker) {
  Builder                  builder;
  const Shader             Parts = makeShader(builder);
  const DominanceGraph     Dominance(builder);
  const DivergenceAnalysis Analysis(builder, Dominance);

  checker.check(Analysis.getUniformScopeForDef(Parts.input)
                  == Scope::kThread
                  && Analysis.getUniformScopeForDef(Parts.flatInput)
                  == Scope::kQuad
                  && Analysis.getUniformScopeForDef(Parts.load)
                  == Scope::kThread
                  && Analysis.getUniformScopeForDef(Parts.derivative)
                  == Scope::kQuad
                  && Analysis.getUniformScopeForDef(SsaDef())
                  == Scope::kGlobal,
                "values");
  checker.check(Analysis.getUniformScopeForDef(Parts.entry)
                  == Scope::kGlobal
                  && Analysis.getUniformScopeForDef(Parts.thenBlock)
                  == Scope::kThread
                  && Analysis.getUniformScopeForDef(Parts.merge)
                  == Scope::kGlobal,
                "selection");
  checker.check(Analysis.getUniformScopeForDef(Parts.body)
                  == Scope::kQuad
                  && Analysis.getUniformScopeForDef(Parts.exit)
                  == Scope::kGlobal,
                "loop");
}

void checkComputeShader(test::Checker& checker) {
  constexpr uint32t kGroupSize = 8U;
  const Type        Id(ScalarType::kU32, 3U);
  const Type        Integer(ScalarType::kU32);
  Builder           builder;

  const SsaDef      Pure = builder.add(Op::makeFunction(Integer));
  builder.add(Op::makeLabel());
  builder.add(Op::makeReturn(Integer, builder.makeConstant(1U)));
  builder.add(Op::makeFunctionEnd());

  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  const SsaDef Entry    = builder.add(Op::makeEntryPoint(Function, ShaderStage::kCompute));
  builder.add(Op::makeSetCsWorkgroupSize(Entry, kGroupSize, 1U, 1U));
  const SsaDef Thread = builder.add(Op::makeDclInputBuiltIn(Id, Entry, BuiltIn::kLocalThreadId));
  const SsaDef Shared = builder.add(Op::makeDclLds(Integer, Entry));

  builder.add(Op::makeLabel());
  const SsaDef X    = builder.add(Op::makeInputLoad(Integer, Thread, builder.makeConstant(0U)));
  const SsaDef Y    = builder.add(Op::makeInputLoad(Integer, Thread, builder.makeConstant(1U)));
  const SsaDef Call = builder.add(Op::makeFunctionCall(Integer, Pure));
  builder.add(Op::makeBarrier(Scope::kWorkgroup, Scope::kWorkgroup, MemoryType::kLds));
  const SsaDef Load = builder.add(Op::makeLdsLoad(Integer, Shared, SsaDef()));
  const SsaDef Add  = builder.add(
    Op::makeLdsAtomic(AtomicOp::kAdd, Integer, Shared, SsaDef(), builder.makeConstant(1U)));
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());

  const DominanceGraph     Dominance(builder);
  const DivergenceAnalysis Analysis(builder, Dominance);

  checker.check(Analysis.getUniformScopeForDef(X)
                  == Scope::kThread
                  && Analysis.getUniformScopeForDef(Y)
                  == Scope::kWorkgroup,
                "thread ID");
  checker.check(Analysis.getUniformScopeForDef(Call)
                  == Scope::kGlobal
                  && Analysis.getUniformScopeForDef(Load)
                  == Scope::kWorkgroup
                  && Analysis.getUniformScopeForDef(Add)
                  == Scope::kThread,
                "call and memory");
  checker.check(Analysis.functionIsPure(Pure) && !Analysis.functionIsPure(Function),
                "pure functions");
}

auto run() -> int {
  test::Checker checker;

  checkPixelShader(checker);
  checkComputeShader(checker);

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
