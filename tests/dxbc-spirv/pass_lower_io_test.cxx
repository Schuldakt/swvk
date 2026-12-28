/// @file pass_lower_io_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the adjustments of shader inputs and outputs
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <string_view>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/lower_io.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv {

namespace {

using namespace ir;

constexpr uint32t kVec3Mask = 0x7U;
constexpr uint32t kVec4Mask = 0xFU;

/// @brief Starts the entry point, after which declarations and code can be added
/// @returns The entry point declaration
auto beginShader(Builder& builder, ShaderStage stage) -> SsaDef {
  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  const SsaDef Entry    = builder.add(Op::makeEntryPoint(Function, stage));
  builder.add(Op::makeLabel());
  return Entry;
}

void endShader(Builder& builder) {
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());
}

[[nodiscard]] auto perVertex(uint32t location, uint32t mask) -> IoLocation {
  return IoLocation(IoEntryType::kPerVertex, location, mask);
}

void checkLocations(test::Checker& checker) {
  const IoLocation Yzw = perVertex(3U, kVec4Mask - 1U);
  checker.check(Yzw.getType()
                  == IoEntryType::kPerVertex
                  && Yzw.getLocationIndex()
                  == 3U
                  && Yzw.getFirstComponentBit()
                  == 2U
                  && Yzw.getFirstComponentIndex()
                  == 1U
                  && Yzw.computeComponentCount()
                  == 3U,
                "location with three components");

  const IoLocation Clip(BuiltIn::kClipDistance, kVec4Mask);
  checker.check(Clip.getType()
                  == IoEntryType::kBuiltIn
                  && Clip.getBuiltIn()
                  == BuiltIn::kClipDistance
                  && Clip.computeComponentCount()
                  == 4U,
                "built-in");

  checker.check(perVertex(3U, kVec4Mask).covers(Yzw) && !Yzw.covers(perVertex(3U, 1U)), "covers");
  checker.check(Yzw.overlaps(perVertex(3U, 2U)) && !Yzw.overlaps(perVertex(2U, 2U)), "overlaps");
  checker.check(!Yzw.overlaps(IoLocation(IoEntryType::kPerPatch, 3U, 2U)), "types differ");
  checker.check(perVertex(3U, 1U).isOrderedBefore(Yzw) && Yzw.isOrderedBefore(Clip), "order");
}

void checkMap(test::Checker& checker) {
  IoMap outputs;
  outputs.add(IoLocation(BuiltIn::kPosition, kVec4Mask), {.name = "SV_Position", .index = 0U});
  outputs.add(perVertex(2U, kVec4Mask), {.name = "TEXCOORD", .index = 1U});
  outputs.add(perVertex(1U, 3U), {.name = "TEXCOORD", .index = 0U});

  checker.check(outputs.getCount() == 3U && outputs.get(0U) == perVertex(1U, 3U), "map is sorted");
  checker.check(outputs.getSemanticForEntry(perVertex(2U, kVec4Mask)).index == 1U, "semantic");
  checker.check(!outputs.getSemanticForEntry(perVertex(2U, 1U)), "unknown entry");
  checker.check(outputs.getLocationForSemantic({.name = "TexCoord", .index = 1U})
                  == perVertex(2U, kVec4Mask),
                "semantic names are not case sensitive");
  checker.check(!outputs.getLocationForSemantic({.name = "TEXCOORD", .index = 2U}), "wrong index");

  const auto IsCompatible =
    [&outputs](IoLocation location, uint32t index, bool matchSemantics) -> bool {
    IoMap inputs;
    inputs.add(location, {.name = "texcoord", .index = index});
    return IoMap::checkCompatibility(
      ShaderStage::kVertex, outputs, ShaderStage::kPixel, inputs, matchSemantics);
  };

  checker.check(IsCompatible(perVertex(2U, 3U), 1U, true), "part of an output");
  checker.check(!IsCompatible(perVertex(1U, kVec3Mask), 0U, false), "too many components");
  checker.check(!IsCompatible(perVertex(3U, 1U), 0U, false), "no output");
  checker.check(IsCompatible(perVertex(2U, 3U), 0U, false), "semantics are ignored");
  checker.check(!IsCompatible(perVertex(2U, 3U), 0U, true), "semantics differ");
  checker.check(IsCompatible(IoLocation(BuiltIn::kIsFrontFace, 1U), 0U, false), "system value");
  checker.check(!IsCompatible(IoLocation(BuiltIn::kClipDistance, 1U), 0U, false), "no array");
}

/// @brief A pixel shader that writes one input to one output
struct PassThrough {
    SsaDef entry;
    SsaDef input;
    SsaDef load;
    SsaDef output;
    SsaDef store;
};

auto makePassThrough(Builder& builder, uint32t size) -> PassThrough {
  const Type  Vector(ScalarType::kF32, size);
  PassThrough shader;
  shader.entry  = beginShader(builder, ShaderStage::kPixel);
  shader.input  = builder.add(Op::makeDclInput(Vector, shader.entry, 1U, 0U, InterpolationModes()));
  shader.output = builder.add(Op::makeDclOutput(Vector, shader.entry, 0U, 0U));
  builder.add(Op::makeSemantic(shader.input, 0U, "COLOR"));
  builder.add(Op::makeSemantic(shader.output, 0U, "SV_Target"));
  shader.load  = builder.add(Op::makeInputLoad(Vector, shader.input, SsaDef()));
  shader.store = builder.add(Op::makeOutputStore(shader.output, SsaDef(), shader.load));
  endShader(builder);
  return shader;
}

void checkSemanticInfo(test::Checker& checker) {
  Builder builder;
  makePassThrough(builder, 3U);
  const LowerIoPass Pass(builder);

  checker.check(Pass.getSemanticInfo("color", 0U, IoSemanticType::kInput, 0U)
                  == perVertex(1U, kVec3Mask),
                "input with a semantic");
  checker.check(!Pass.getSemanticInfo("color", 0U, IoSemanticType::kOutput, 0U), "not an output");
  checker.check(!Pass.getSemanticInfo("colo", 0U, IoSemanticType::kInput, 0U), "part of a name");
  checker.check(!Pass.getSemanticInfo("sv_target", 0U, IoSemanticType::kOutput, 1U),
                "wrong stream");
}

void checkMismatch(test::Checker& checker) {
  Builder builder;
  makePassThrough(builder, 3U);

  // The previous stage only writes two components
  IoMap outputs;
  outputs.add(perVertex(1U, 3U), {});
  LowerIoPass(builder).resolveMismatchedIo(ShaderStage::kVertex, outputs);

  const auto Inputs = test::findAll(builder, OpCode::kDclInput);
  checker.check(
    Inputs.size() == 1U && builder.getOp(Inputs.front()).getType() == Type(ScalarType::kF32, 2U),
    "the input is declared like the output");

  const Op& vector = test::findFirst(builder, OpCode::kCompositeConstruct);
  checker.check(builder.getOpForOperand(vector, 1U)
                  .isEquivalent(Op::makeInputLoad(
                    Type(ScalarType::kF32), Inputs.front(), builder.makeConstant(1U))),
                "component that is written");
  checker.check(test::operandOf(vector, 2U) == builder.makeConstant(0.0F),
                "component that is not written");
}

void checkMismatchedClipDistance(test::Checker& checker) {
  constexpr uint32t kInputSize = 4U;

  Builder           builder;
  const Type        Float(ScalarType::kF32);
  const SsaDef      Entry  = beginShader(builder, ShaderStage::kPixel);
  const SsaDef      Input  = builder.add(Op::makeDclInputBuiltIn(
    Type(ScalarType::kF32).addArrayDimension(kInputSize), Entry, BuiltIn::kClipDistance, {}));
  const SsaDef      Output = builder.add(Op::makeDclOutput(Float, Entry, 0U, 0U));
  const SsaDef      Load =
    builder.add(Op::makeInputLoad(Float, Input, builder.makeConstant(kInputSize - 1U)));
  builder.add(Op::makeOutputStore(Output, SsaDef(), Load));
  endShader(builder);

  IoMap outputs;
  outputs.add(IoLocation(BuiltIn::kClipDistance, 3U), {});
  LowerIoPass(builder).resolveMismatchedIo(ShaderStage::kVertex, outputs);

  checker.check(builder.getOp(Input).getType().getArraySize(0U) == 2U, "array size of the output");
  checker.check(builder.getOp(Load).getOpCode()
                  == OpCode::kSelect
                  && test::operandOf(builder.getOp(Load), 2U)
                  == builder.makeConstant(0.0F),
                "loads are checked against the size");

  LowerIoPass(builder).resolveMismatchedIo(ShaderStage::kVertex, IoMap());
  checker.check(test::findAll(builder, OpCode::kDclInputBuiltIn).empty(), "input without output");
}

void checkSemanticIo(test::Checker& checker) {
  constexpr uint32t kNewLocation = 5U;

  Builder           builder;
  const PassThrough Shader = makePassThrough(builder, 2U);

  IoMap             outputs;
  outputs.add(perVertex(kNewLocation, 3U << 2U), {.name = "Color", .index = 0U});
  checker.check(LowerIoPass(builder).resolveSemanticIo(outputs), "location changed");
  checker.check(builder.getOp(Shader.input).getOperand(1U)
                  == Operand(kNewLocation)
                  && builder.getOp(Shader.input).getOperand(2U)
                  == Operand(2U),
                "location and component of the output");
  checker.check(!LowerIoPass(builder).resolveSemanticIo(outputs), "nothing left to change");
  checker.check(LowerIoPass(builder).resolveSemanticIo(IoMap()), "input removed");
  checker.check(test::findAll(builder, OpCode::kDclInput).empty(), "no matching output");
}

void checkPixelOutputs(test::Checker& checker) {
  Builder           builder;
  const PassThrough Shader = makePassThrough(builder, 2U);
  LowerIoPass       pass(builder);
  pass.resolveUnwrittenPsOutputs();

  checker.check(builder.getOp(Shader.output).getType() == Type(ScalarType::kF32, 4U),
                "outputs are vectors with four components");

  const auto Stores = test::findAll(builder, OpCode::kOutputStore);
  checker.check(Stores.size()
                  == 4U
                  && builder.getOp(Stores.back())
                       .isEquivalent(Op::makeOutputStore(
                         Shader.output, builder.makeConstant(3U), builder.makeConstant(0.0F))),
                "missing components are zero");

  IoMap consumed;
  consumed.add(perVertex(0U, 1U), {});
  checker.check(!pass.resolveUnusedOutputs(consumed), "used output");
  checker.check(pass.resolveUnusedOutputs(IoMap()), "unused output");
  checker.check(test::codeOf(builder)
                  == dakt::vector<OpCode>{OpCode::kFunction,
                                          OpCode::kLabel,
                                          OpCode::kReturn,
                                          OpCode::kFunctionEnd},
                "code for the output is removed as well");
}

void checkOutputRead(test::Checker& checker) {
  const Type        Vector(ScalarType::kF32, 2U);
  Builder           builder;
  const PassThrough Shader = makePassThrough(builder, 2U);
  const SsaDef      Load =
    builder.addAfter(Shader.store, Op::makeOutputLoad(Vector, Shader.output, SsaDef()));
  const SsaDef Other = builder.add(Op::makeDclOutput(Vector, Shader.entry, 1U, 0U));
  builder.addAfter(Load, Op::makeOutputStore(Other, SsaDef(), Load));

  IoMap consumed;
  consumed.add(perVertex(1U, kVec4Mask), {});
  checker.check(LowerIoPass(builder).resolveUnusedOutputs(consumed), "unused output that is read");
  checker.check(builder.getOp(Shader.output).getOpCode()
                  == OpCode::kDclScratch
                  && builder.getOp(Load).getOpCode()
                  == OpCode::kScratchLoad
                  && builder.getOp(Shader.store).getOpCode()
                  == OpCode::kScratchStore,
                "becomes a scratch variable");
}

void checkSwizzle(test::Checker& checker) {
  Builder           builder;
  const PassThrough Shader       = makePassThrough(builder, 2U);
  const SsaDef      MainFunction = test::operandOf(builder.getOp(Shader.entry), 0U);
  LowerIoPass       pass(builder);

  checker.check(pass.swizzleOutputs(dakt::array<IoOutputSwizzle, 2U>())
                  && test::findAll(builder, OpCode::kFunction).size()
                  == 1U,
                "identity swizzles change nothing");

  const dakt::array<IoOutputSwizzle, 1U> Swizzles = {
   {{.x = IoOutputComponent::kY, .y = IoOutputComponent::kOne}}};
  checker.check(pass.swizzleOutputs(Swizzles), "swizzle applied");

  const auto Functions = test::findAll(builder, OpCode::kFunction);
  checker.check(Functions.size() == 2U && Functions.back() == MainFunction,
                "the entry point comes after the original code");
  checker.check(test::operandOf(test::findFirst(builder, OpCode::kFunctionCall), 0U)
                  == Functions.front(),
                "and calls it");

  const auto   Stores = test::findAll(builder, OpCode::kOutputStore);
  const SsaDef Load   = test::findFirst(builder, OpCode::kOutputLoad).getDef();
  const SsaDef One    = builder.makeConstant(1U);
  checker.check(
    test::operandOf(builder.getOp(Load), 1U)
      == One
      && builder.getOp(Stores[1U])
           .isEquivalent(Op::makeOutputStore(Shader.output, builder.makeConstant(0U), Load))
      && builder.getOp(Stores[2U])
           .isEquivalent(Op::makeOutputStore(Shader.output, One, builder.makeConstant(1.0F))),
    "swizzled components");
}

void checkInterpolation(test::Checker& checker) {
  Builder           builder;
  const PassThrough Shader = makePassThrough(builder, 1U);
  const SsaDef      Flat   = builder.add(
    Op::makeDclInput(Type(ScalarType::kF32), Shader.entry, 2U, 0U, InterpolationModes()));
  const auto GetMode = [&builder](SsaDef def) -> InterpolationModes {
    return builder.getOp(def).getOperand(3U).as<InterpolationModes>();
  };

  LowerIoPass pass(builder);
  pass.enableFlatInterpolation(1U << 2U);
  pass.enableSampleInterpolation();
  checker.check(GetMode(Flat) == InterpolationMode::kFlat, "flat input");
  checker.check(GetMode(Shader.input) == InterpolationMode::kSample, "input at sample positions");
}

void checkSpecConstants(test::Checker& checker) {
  Builder           builder;
  const Type        Float(ScalarType::kF32);
  const PassThrough Shader = makePassThrough(builder, 1U);
  LowerIoPass       pass(builder);
  checker.check(!pass.lowerSpecConstantsToCbv(0U, 0U), "no constants");

  const SsaDef Constant = builder.add(Op::makeDclSpecConstant(Float, Shader.entry, 2U, 1.0F));
  const SsaDef Sum = builder.addBefore(Shader.store, Op::makeFAdd(Float, Shader.load, Constant));
  builder.add(Op::makeDebugName(Constant, "scale"));
  builder.rewriteOp(Shader.store, Op::makeOutputStore(Shader.output, SsaDef(), Sum));

  const SsaDef Cbv = pass.lowerSpecConstantsToCbv(1U, 3U);
  checker.check(
    builder.getOp(Cbv).isEquivalent(Op::makeDclCbv(
      Type(ScalarType::kU32).addStructMember(ScalarType::kU32).addStructMember(ScalarType::kF32),
      Shader.entry,
      1U,
      3U,
      1U)),
    "a member for every constant up to the last one");

  const Op& load = builder.getOpForOperand(Sum, 1U);
  checker.check(load.getOpCode()
                  == OpCode::kBufferLoad
                  && test::operandOf(load, 1U)
                  == builder.makeConstant(2U),
                "the constant is loaded from the buffer");
  checker.check(test::findFirst(builder, OpCode::kDebugMemberName)
                  .isEquivalent(Op::makeDebugMemberName(Cbv, 2U, "scale")),
                "name of the member");
  checker.check(test::findAll(builder, OpCode::kDclSpecConstant).empty(), "declaration removed");
}

void checkPatchConstants(test::Checker& checker) {
  constexpr uint32t kPatchLocation = 7U;
  constexpr uint32t kVertexCount   = 3U;

  Builder           builder;
  const Type        Vector(ScalarType::kF32, 4U);
  const SsaDef      Entry = beginShader(builder, ShaderStage::kDomain);
  const SsaDef      Point = builder.add(
    Op::makeDclInput(Type(ScalarType::kF32, 4U).addArrayDimension(kVertexCount), Entry, 2U, 0U));
  const SsaDef Constant = builder.add(Op::makeDclInput(Vector, Entry, kPatchLocation, 0U));
  endShader(builder);

  const IoMap Inputs = IoMap::forInputs(builder);
  checker.check(Inputs.get(1U) == IoLocation(IoEntryType::kPerPatch, kPatchLocation, kVec4Mask),
                "patch constant");
  checker.check(LowerIoPass(builder).resolvePatchConstantLocations(Inputs), "enough locations");
  checker.check(builder.getOp(Point).getOperand(1U)
                  == Operand(0U)
                  && builder.getOp(Constant).getOperand(1U)
                  == Operand(1U),
                "patch constants come after the control points");
}

void checkGeometry(test::Checker& checker) {
  Builder      builder;
  const Type   Vector(ScalarType::kF32, 2U);
  const SsaDef Entry = beginShader(builder, ShaderStage::kGeometry);
  builder.add(Op::makeSetGsInputPrimitive(Entry, PrimitiveType::kTriangles));
  const SsaDef Primitive =
    builder.add(Op::makeSetGsOutputPrimitive(Entry, PrimitiveType::kPoints, 3U));
  const SsaDef Input =
    builder.add(Op::makeDclInput(Type(ScalarType::kF32, 2U).addArrayDimension(3U), Entry, 0U, 0U));
  const SsaDef First  = builder.add(Op::makeDclOutput(Vector, Entry, 0U, 0U, 0U));
  const SsaDef Second = builder.add(Op::makeDclOutput(Vector, Entry, 0U, 0U, 1U));
  builder.add(Op::makeSemantic(First, 0U, "A"));
  builder.add(Op::makeSemantic(Second, 0U, "B"));
  const SsaDef Load = builder.add(Op::makeInputLoad(Vector, Input, builder.makeConstant(0U)));
  builder.add(Op::makeOutputStore(First, SsaDef(), Load));
  builder.add(Op::makeOutputStore(Second, SsaDef(), Load));
  builder.add(Op::makeEmitVertex(0U));
  builder.add(Op::makeEmitVertex(1U));
  endShader(builder);

  LowerIoPass pass(builder);
  checker.check(pass.changeGsInputPrimitiveType(PrimitiveType::kPoints)
                  && builder.getOp(Input).getType().getArraySize(0U)
                  == 1U,
                "array size for the new primitive");

  constexpr uint32t       kStride = 16U;
  constexpr uint32t       kOffset = 8U;
  dakt::vector<IoXfbInfo> entries(1U);
  entries[0U].semanticName  = "a";
  entries[0U].componentMask = 2U;
  entries[0U].buffer        = 1U;
  entries[0U].offset        = kOffset;
  entries[0U].stride        = kStride;

  // Nothing is rasterized, so only the component that is written to a buffer is left
  checker.check(pass.resolveXfbOutputs(entries, -1), "outputs resolved");
  const auto Outputs = test::findAll(builder, OpCode::kDclOutput);
  checker.check(Outputs.size()
                  == 1U
                  && builder.getOp(Outputs.front())
                       .isEquivalent(Op::makeDclOutput(Type(ScalarType::kF32), Entry, 0U, 0U, 0U)),
                "scalar output");
  checker.check(test::findFirst(builder, OpCode::kDclXfb)
                  .isEquivalent(Op::makeDclXfb(Outputs.front(), 1U, kStride, kOffset)),
                "buffer and offset");
  checker.check(test::findAll(builder, OpCode::kOutputStore).size() == 1U, "store of the scalar");
  checker.check(builder.getOp(Primitive).getOperand(2U)
                  == Operand(1U)
                  && test::findAll(builder, OpCode::kEmitVertex).size()
                  == 1U,
                "the other stream is removed");
}

void checkMultisampled(test::Checker& checker) {
  Builder      builder;
  const Type   Vector(ScalarType::kF32, 4U);
  const SsaDef Entry = beginShader(builder, ShaderStage::kPixel);
  const SsaDef Srv =
    builder.add(Op::makeDclSrv(Vector, Entry, 0U, 0U, 1U, ResourceKind::kImage2DMSArray));
  const SsaDef Zero       = builder.makeConstant(0U);
  const SsaDef Coord      = builder.makeConstant(1U, 1U);
  const SsaDef Descriptor = builder.add(Op::makeDescriptorLoad(Type(ScalarType::kSrv), Srv, Zero));
  const SsaDef Load       = builder.add(Op::makeImageLoad(
    Vector, Descriptor, SsaDef(), Zero, Coord, builder.makeConstant(2U), SsaDef()));
  const SsaDef Samples = builder.add(Op::makeImageQuerySamples(Type(ScalarType::kU32), Descriptor));
  const SsaDef Use     = builder.add(Op::makeDrain(Type(ScalarType::kU32), Samples));
  endShader(builder);

  LowerIoPass(builder).demoteMultisampledSrv();
  checker.check(builder.getOp(Srv).getOperand(4U) == Operand(ResourceKind::kImage2DArray),
                "single-sampled resource");
  checker.check(builder.getOp(Load).isEquivalent(
                  Op::makeImageLoad(Vector, Descriptor, Zero, Zero, Coord, SsaDef(), SsaDef())),
                "load without a sample index");
  checker.check(test::operandOf(builder.getOp(Use), 0U) == builder.makeConstant(1U), "one sample");
}

void run(test::Checker& checker) {
  checkLocations(checker);
  checkMap(checker);
  checkSemanticInfo(checker);
  checkMismatch(checker);
  checkMismatchedClipDistance(checker);
  checkSemanticIo(checker);
  checkPixelOutputs(checker);
  checkOutputRead(checker);
  checkSwizzle(checker);
  checkInterpolation(checker);
  checkSpecConstants(checker);
  checkPatchConstants(checker);
  checkGeometry(checker);
  checkMultisampled(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
