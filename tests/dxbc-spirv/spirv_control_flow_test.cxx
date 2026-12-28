/// @file spirv_control_flow_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks functions, structured control flow and barriers of the SPIR-V back end
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <string_view>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <log/log.hxx>
#include <spirv/include.hxx>
#include <spirv/instruction.hxx>
#include <support/check.hxx>

#include "spirv_module_test.hxx"
#include "test_shader.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv {

namespace {

using namespace ir;
using test::SpirvModule;
using test::SpirvShader;

void checkBranches(test::Checker& checker) {
  Builder           builder;
  const Shader      Ids = makeShader(builder);
  const SpirvModule Module(builder);

  checker.check(Module.isWellFormed(), "branch and loop");

  // Entry, then, merge, header, body and exit
  constexpr usize kLabelCount = 6U;
  const auto      Labels      = Module.findAll(spv::OpLabel);
  checker.check(Ids.entry && Labels.size() == kLabelCount, "blocks");
  checker.check(Module.has(spv::OpSelectionMerge, 1U, {Labels[2U].arg(1U), 0U}), "selection");
  checker.check(
    Module.has(spv::OpLoopMerge, 1U, {Labels[kLabelCount - 1U].arg(1U), Labels[4U].arg(1U), 0U}),
    "loop");

  const auto Branches = Module.findAll(spv::OpBranchConditional);
  checker.check(Branches.size()
                  == 2U
                  && Branches[0U].arg(2U)
                  == Labels[1U].arg(1U)
                  && Branches[0U].arg(3U)
                  == Labels[2U].arg(1U),
                "conditional branch");
  checker.check(Module.find(spv::OpSelectionMerge).offset() + 3U == Branches[0U].offset(),
                "the merge instruction comes right before the branch");
}

void checkSwitch(test::Checker& checker) {
  constexpr uint32t kCaseValue = 9U;

  SpirvShader       shader(ShaderStage::kCompute);
  const Type        Uint(ScalarType::kU32);
  const SsaDef      Value   = shader.builder.makeConstant(3U);
  const SsaDef      Case    = shader.add(Op::makeLabel());
  const SsaDef      Default = shader.add(Op::makeLabel());
  const SsaDef      Merge   = shader.add(Op::makeLabel());
  shader.add(
    Op::makePhi(Uint).addPhi(Case, shader.builder.makeConstant(1U)).addPhi(Default, Value));
  shader.finish();

  shader.builder.rewriteOp(shader.label, Op::makeLabelSelection(Merge));
  shader.builder.addBefore(
    Case, Op::makeSwitch(Value, Default).addCase(shader.builder.makeConstant(kCaseValue), Case));
  shader.builder.addBefore(Default, Op::makeBranch(Merge));
  shader.builder.addBefore(Merge, Op::makeBranch(Merge));

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "switch");

  const auto Labels = Module.findAll(spv::OpLabel);
  checker.check(
    Module.has(spv::OpSwitch,
               1U,
               {Module.constantId(3U), Labels[2U].arg(1U), kCaseValue, Labels[1U].arg(1U)}),
    "cases are literals");
  checker.check(
    Module.has(
      spv::OpPhi,
      3U,
      {Module.constantId(1U), Labels[1U].arg(1U), Module.constantId(3U), Labels[2U].arg(1U)}),
    "values come before blocks");
}

void checkFunctions(test::Checker& checker) {
  Builder      builder;
  const Type   Float(ScalarType::kF32);
  const SsaDef Param  = builder.add(Op::makeDclParam(Float));
  const SsaDef Callee = builder.add(Op::makeFunction(Float).addParam(Param));
  builder.add(Op::makeLabel());
  const SsaDef Load = builder.add(Op::makeParamLoad(Float, Callee, Param));
  builder.add(Op::makeReturn(Float, Load));
  builder.add(Op::makeFunctionEnd());

  const SsaDef Main = builder.add(Op::makeFunction(Type()));
  builder.add(Op::makeEntryPoint(Main, ShaderStage::kCompute));
  builder.add(Op::makeLabel());
  builder.add(Op::makeFunctionCall(Float, Callee).addParam(builder.makeConstant(1.0F)));
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());

  const SpirvModule Module(builder);
  checker.check(Module.isWellFormed(), "function with a parameter");
  checker.check(Module.has(spv::OpReturnValue, 1U, {Module.find(spv::OpFunctionParameter).arg(2U)}),
                "parameters are used without a load");
  checker.check(
    Module.has(spv::OpFunctionCall,
               3U,
               {Module.find(spv::OpFunction).arg(2U), Module.find(spv::OpConstant).arg(2U)}),
    "call");
}

void checkBarriers(test::Checker& checker) {
  constexpr uint32t kSemantics = static_cast<uint32t>(spv::MemorySemanticsAcquireReleaseMask)
                                 | static_cast<uint32t>(spv::MemorySemanticsWorkgroupMemoryMask)
                                 | static_cast<uint32t>(spv::MemorySemanticsMakeAvailableMask)
                                 | static_cast<uint32t>(spv::MemorySemanticsMakeVisibleMask);

  SpirvShader       shader(ShaderStage::kCompute);
  shader.add(Op::makeBarrier(Scope::kWorkgroup, Scope::kWorkgroup, MemoryType::kLds));
  shader.add(Op::makeBarrier(Scope::kThread, Scope::kGlobal, MemoryType::kUav));
  shader.finish();

  const SpirvModule Module(shader.builder);
  const uint32t     WorkgroupId = Module.constantId(spv::ScopeWorkgroup);
  checker.check(Module.isWellFormed(), "barriers");
  checker.check(Module.has(spv::OpControlBarrier,
                           1U,
                           {WorkgroupId, WorkgroupId, Module.constantId(kSemantics)}),
                "control barrier");
  checker.check(Module.has(spv::OpMemoryBarrier, 1U, {Module.constantId(spv::ScopeQueueFamily)}),
                "memory barrier");
}

void checkLock(test::Checker& checker) {
  SpirvShader shader(ShaderStage::kPixel);
  shader.add(Op::makeRovScopedLockBegin(MemoryType::kUav, RovScope::kSample));
  shader.add(Op::makeRovScopedLockEnd(MemoryType::kUav));
  shader.add(Op::makeDemote());
  shader.finish();

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "lock");
  checker.check(Module.hasExtension("SPV_EXT_fragment_shader_interlock")
                  && Module.hasMode(spv::ExecutionModeSampleInterlockOrderedEXT),
                "lock scope");
  checker.check(Module.find(spv::OpBeginInvocationInterlockEXT).offset()
                  < Module.find(spv::OpEndInvocationInterlockEXT).offset()
                  && Module.count(spv::OpMemoryBarrier)
                  == 2U,
                "both ends have a barrier");
  checker.check(Module.hasCapability(spv::CapabilityDemoteToHelperInvocation)
                  && Module.count(spv::OpDemoteToHelperInvocation)
                  == 1U,
                "demote");
}

void run(test::Checker& checker) {
  checkBranches(checker);
  checkSwitch(checker);
  checkFunctions(checker);
  checkBarriers(checker);
  checkLock(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runSpirvTest(dakt::swvk::dxbc_spv::run);
}
