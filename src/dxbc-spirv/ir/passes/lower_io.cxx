/// @file lower_io.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Adjusts the inputs and outputs of a shader to the pipeline it is used in
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/lower_io.hxx>
#include <dxbc-spirv/ir/passes/remove_unused.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/util/bit.hxx>
#include <dxbc-spirv/util/flags.hxx>
#include <dxbc-spirv/util/log.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <util/small_vector.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// Number of uses that are copied without a separate allocation
constexpr usize kMaxEmbeddedUses = 64U;

using UseList                    = SmallVector<SsaDef, kMaxEmbeddedUses>;

[[nodiscard]] auto copyUses(const Builder& builder, SsaDef def) -> UseList {
  UseList uses;
  builder.getUses(def, uses);
  return uses;
}

[[nodiscard]] auto isBuiltInDeclaration(OpCode opCode) noexcept -> bool {
  return opCode == OpCode::kDclInputBuiltIn || opCode == OpCode::kDclOutputBuiltIn;
}

[[nodiscard]] auto isInputDeclaration(OpCode opCode) noexcept -> bool {
  return opCode == OpCode::kDclInput || opCode == OpCode::kDclInputBuiltIn;
}

[[nodiscard]] auto isOutputDeclaration(OpCode opCode) noexcept -> bool {
  return opCode == OpCode::kDclOutput || opCode == OpCode::kDclOutputBuiltIn;
}

/// @returns Whether a built-in is an array of scalars
[[nodiscard]] auto builtInIsArray(BuiltIn builtIn) noexcept -> bool {
  return builtIn
         == BuiltIn::kClipDistance
         || builtIn
         == BuiltIn::kCullDistance
         || builtIn
         == BuiltIn::kTessFactorInner
         || builtIn
         == BuiltIn::kTessFactorOuter;
}

/// @returns Whether an instruction reads an input variable. The address is the second operand.
[[nodiscard]] auto isInputRead(OpCode opCode) noexcept -> bool {
  return opCode
         == OpCode::kInputLoad
         || opCode
         == OpCode::kInterpolateAtCentroid
         || opCode
         == OpCode::kInterpolateAtOffset
         || opCode
         == OpCode::kInterpolateAtSample;
}

/// @returns Literal operand of a declaration. The index does not count other operands.
template <typename T> [[nodiscard]] auto getLiteral(const Op& op, uint32t index) -> T {
  return op.getOperand(op.getFirstLiteralOperandIndex() + index).as<T>();
}

} // namespace

auto IoSemantic::matches(const IoSemantic& other) const noexcept -> bool {
  return str::compareCaseInsensitive(name, other.name) && index == other.index;
}

void IoMap::add(IoLocation entry, IoSemantic semantic) {
  // Keep the entries in order
  m_entries.insert(
    dakt::ranges::find_if_not(
      m_entries, [&entry](const IoLocation& e) -> bool { return e.isOrderedBefore(entry); }),
    entry);

  if (semantic) {
    m_semantics.push_back({.location = entry, .semantic = dakt::move(semantic)});
  }
}

auto IoMap::getSemanticForEntry(IoLocation entry) const -> IoSemantic {
  for (const SemanticEntry& e : m_semantics) {
    if (e.location == entry) {
      return e.semantic;
    }
  }

  return {};
}

auto IoMap::getLocationForSemantic(const IoSemantic& semantic) const -> dakt::optional<IoLocation> {
  for (const SemanticEntry& e : m_semantics) {
    if (e.semantic.matches(semantic)) {
      return e.location;
    }
  }

  return dakt::nullopt;
}

auto IoMap::forInputs(const Builder& builder) -> IoMap {
  const ShaderStage Stage = getStageForBuilder(builder);
  IoMap             result;

  for (const Op& op : builder.getDeclarations()) {
    if (isInputDeclaration(op.getOpCode())) {
      result.add(getEntryForOp(Stage, op), getSemanticForOp(builder, op));
    }
  }

  return result;
}

auto IoMap::forOutputs(const Builder& builder, uint32t stream) -> IoMap {
  const ShaderStage Stage = getStageForBuilder(builder);
  IoMap             result;

  for (const Op& op : builder.getDeclarations()) {
    if (!isOutputDeclaration(op.getOpCode())) {
      continue;
    }

    // The stream comes after the location and component, or after the built-in
    const uint32t StreamIndex = isBuiltInDeclaration(op.getOpCode()) ? 1U : 2U;

    if (Stage != ShaderStage::kGeometry || stream == getLiteral<uint32t>(op, StreamIndex)) {
      result.add(getEntryForOp(Stage, op), getSemanticForOp(builder, op));
    }
  }

  return result;
}

auto IoMap::checkCompatibility(ShaderStage  prevStage,
                               const IoMap& prevStageOut,
                               ShaderStage  stage,
                               const IoMap& stageIn,
                               bool         matchSemantics) -> bool {
  const Locations& outputs = prevStageOut.m_entries;
  usize            index   = 0U;

  for (const IoLocation& input : stageIn.m_entries) {
    const bool bIsBuiltIn = input.getType() == IoEntryType::kBuiltIn;

    if (bIsBuiltIn && builtInIsGenerated(input.getBuiltIn(), prevStage, stage)) {
      continue;
    }

    // Find the matching output
    while (index < outputs.size() && outputs[index].isOrderedBefore(input)) {
      index++;
    }

    if (index == outputs.size()) {
      return false;
    }

    const IoLocation& output = outputs[index];

    // Every component that is read has to be written, and built-ins have to match exactly
    if (!output.covers(input) || input.isOrderedBefore(output) || (bIsBuiltIn && input != output)) {
      return false;
    }

    if (matchSemantics
        && !stageIn.getSemanticForEntry(input).matches(prevStageOut.getSemanticForEntry(output))) {
      return false;
    }
  }

  return true;
}

auto IoMap::builtInIsGenerated(BuiltIn builtIn, ShaderStage prevStage, ShaderStage stage) noexcept
  -> bool {
  switch (builtIn) {
    // Special semantic in pixel shaders
    case BuiltIn::kPosition: return stage == ShaderStage::kPixel;

    // Generated for the first stage after the vertex shader, and for the domain shader
    case BuiltIn::kPrimitiveId:
      return prevStage == ShaderStage::kVertex || prevStage == ShaderStage::kHull;

    // Must always be written by the previous stage
    case BuiltIn::kClipDistance:
    case BuiltIn::kCullDistance:
    case BuiltIn::kTessFactorInner:
    case BuiltIn::kTessFactorOuter: return false;

    default                       : return true;
  }
}

auto IoMap::getEntryForOp(ShaderStage stage, const Op& op) -> IoLocation {
  return isBuiltInDeclaration(op.getOpCode()) ? getEntryForBuiltIn(op)
                                              : getEntryForLocation(stage, op);
}

auto IoMap::getEntryForBuiltIn(const Op& op) -> IoLocation {
  const auto BuiltInType = op.getOperand(1U).as<BuiltIn>();

  // The size of clip and cull distance arrays varies
  const uint32t Count = builtInIsArray(BuiltInType) ? op.getType().getArraySize(0U)
                                                    : op.getType().getBaseType(0U).getVectorSize();

  return IoLocation(BuiltInType, util::lowBits<uint32t>(Count));
}

auto IoMap::getEntryForLocation(ShaderStage stage, const Op& op) -> IoLocation {
  const auto Location  = op.getOperand(1U).as<uint32t>();
  const auto Component = op.getOperand(2U).as<uint32t>();
  const auto Mask      = util::lowBits<uint32t>(op.getType().getBaseType(0U).getVectorSize());

  // Hull shader outputs and domain shader inputs that are not arrays are patch constants
  const bool bIsInput  = isInputDeclaration(op.getOpCode());
  const bool bIsPerPatch =
    stage == (bIsInput ? ShaderStage::kDomain : ShaderStage::kHull) && !op.getType().isArrayType();
  const IoEntryType Type = bIsPerPatch ? IoEntryType::kPerPatch : IoEntryType::kPerVertex;

  return IoLocation(Type, Location, Mask << Component);
}

auto IoMap::getSemanticForOp(const Builder& builder, const Op& op) -> IoSemantic {
  for (const Op& use : builder.getUses(op.getDef())) {
    if (use.getOpCode() == OpCode::kSemantic) {
      return {.name  = use.getLiteralString(use.getFirstLiteralOperandIndex() + 1U),
              .index = getLiteral<uint32t>(use, 0U)};
    }
  }

  return {};
}

auto IoMap::getStageForBuilder(const Builder& builder) -> ShaderStage {
  for (const Op& op : builder.getDeclarations()) {
    if (op.getOpCode() == OpCode::kEntryPoint) {
      return getLiteral<ShaderStage>(op, 0U);
    }
  }

  assert(false);
  return ShaderStage::kNone;
}

LowerIoPass::LowerIoPass(Builder& builder)
    : m_builder(&builder) {
  for (const Op& op : builder.getDeclarations()) {
    if (op.getOpCode() == OpCode::kEntryPoint) {
      m_entry_point = op.getDef();
      m_stage       = getLiteral<ShaderStage>(op, 0U);
      break;
    }
  }
}

auto LowerIoPass::getSemanticInfo(dakt::string_view name,
                                  uint32t           index,
                                  IoSemanticType    type,
                                  uint32t           stream) const -> dakt::optional<IoLocation> {
  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() != OpCode::kSemantic || op.getOperand(1U).as<uint32t>() != index) {
      continue;
    }

    const Op&  variable = m_builder->getOpForOperand(op, 0U);
    const bool bMatch =
      type == IoSemanticType::kInput
        ? isInputDeclaration(variable.getOpCode())
        : isOutputDeclaration(variable.getOpCode()) && getStreamForIoVariable(variable) == stream;

    if (bMatch && str::compareCaseInsensitive(op.getLiteralString(2U), name)) {
      return IoMap::getEntryForOp(m_stage, variable);
    }
  }

  return dakt::nullopt;
}

auto LowerIoPass::changeGsInputPrimitiveType(PrimitiveType primitiveType) -> bool {
  const auto Declarations = m_builder->getDeclarations();
  const auto Primitive =
    dakt::ranges::find(Declarations, OpCode::kSetGsInputPrimitive, &Op::getOpCode);

  if (Primitive == Declarations.end()) {
    return false;
  }

  if (getLiteral<PrimitiveType>(*Primitive, 0U) == primitiveType) {
    return true;
  }

  m_builder->rewriteOp(
    Primitive->getDef(),
    Op::makeSetGsInputPrimitive(Primitive->getOperand(0U).as<SsaDef>(), primitiveType));

  // Change the outermost array dimension of inputs, which is the vertex index
  for (const Op& op : Declarations) {
    if (!isInputDeclaration(op.getOpCode()) || !op.getType().isArrayType()) {
      continue;
    }

    Type type(op.getType().getBaseType(0U));

    for (uint32t i = 0U; i + 1U < op.getType().getArrayDimensions(); i++) {
      type.addArrayDimension(op.getType().getArraySize(i));
    }

    type.addArrayDimension(primitiveVertexCount(primitiveType));
    m_builder->setOpType(op.getDef(), type);
  }

  return true;
}

auto LowerIoPass::resolveUnusedOutputs(const IoMap& consumedOutputs) -> bool {
  auto iter     = m_builder->getDeclarations().first;
  bool progress = false;

  while (iter != m_builder->getDeclarations().last) {
    if (iter->getOpCode() == OpCode::kDclOutput) {
      const IoLocation Location = IoMap::getEntryForOp(m_stage, *iter);

      if (dakt::ranges::none_of(consumedOutputs, [&Location](const IoLocation& e) -> bool {
            return e.overlaps(Location);
          })) {
        iter     = removeOutput(iter);
        progress = true;
        continue;
      }
    }

    ++iter;
  }

  if (progress) {
    RemoveUnusedPass::runPass(*m_builder);
  }

  return progress;
}

auto LowerIoPass::resolveXfbOutputs(dakt::span<const IoXfbInfo> entries, int32t rasterizedStream)
  -> bool {
  XfbLocationMap map = {};

  // Locations of the rasterized stream cannot be used. No buffer has this index.
  if (rasterizedStream >= 0) {
    constexpr uint32t kNoBuffer = ~0U;

    for (const IoLocation& e :
         IoMap::forOutputs(*m_builder, static_cast<uint32t>(rasterizedStream))) {
      if (e.getType() == IoEntryType::kPerVertex) {
        map.at(e.getLocationIndex()) = {.buffer = kNoBuffer, .component = 0U};
      }
    }
  }

  // Declare the actual transform feedback variables
  auto iter = m_builder->getDeclarations().first;

  while (iter != m_builder->getDeclarations().last) {
    if (!isOutputDeclaration(iter->getOpCode())) {
      ++iter;
      continue;
    }

    if (!emitXfbForOutput(entries, *iter, map)) {
      return false;
    }

    if (dakt::cmp_not_equal(getStreamForIoVariable(*iter), rasterizedStream)) {
      iter = removeOutput(iter);
    } else {
      ++iter;
    }
  }

  removeUnusedStreams();
  return true;
}

auto LowerIoPass::resolvePatchConstantLocations(const IoMap& hullOutput) -> bool {
  if (m_stage != ShaderStage::kHull && m_stage != ShaderStage::kDomain) {
    return true;
  }

  // Gather patch constants and regular outputs
  uint32t perVertexMask = 0U;
  uint32t perPatchMask  = 0U;

  for (const IoLocation& e : hullOutput) {
    if (e.getType() == IoEntryType::kPerVertex) {
      perVertexMask |= 1U << e.getLocationIndex();
    } else if (e.getType() == IoEntryType::kPerPatch) {
      perPatchMask |= 1U << e.getLocationIndex();
    }
  }

  const OpCode Declaration = m_stage == ShaderStage::kHull ? OpCode::kDclOutput : OpCode::kDclInput;

  return dakt::ranges::all_of(m_builder->getDeclarations(), [&](const Op& op) -> bool {
    return op.getOpCode() != Declaration || remapTessIoLocation(op, perPatchMask, perVertexMask);
  });
}

auto LowerIoPass::resolveSemanticIo(const IoMap& prevStageOut) -> bool {
  bool hasRemovedInputs     = false;
  bool hasRewrittenLocation = false;

  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() != OpCode::kDclInput) {
      continue;
    }

    const IoSemantic Semantic = IoMap::getSemanticForOp(*m_builder, op);

    if (!Semantic) {
      continue;
    }

    const auto       Output = prevStageOut.getLocationForSemantic(Semantic);
    const IoLocation Input  = IoMap::getEntryForOp(m_stage, op);

    if (!Output || Input.getType() != Output->getType()) {
      // There is no matching semantic
      for (uint32t i = 0U; i < Input.computeComponentCount(); i++) {
        resolveMismatchedIoVar(op, i, {});
      }

      hasRemovedInputs = true;
    } else if (Input.getLocationIndex()
               != Output->getLocationIndex()
               || Input.getFirstComponentIndex()
               != Output->getFirstComponentIndex()) {
      Op newOp(op);
      newOp.setOperand(1U, Output->getLocationIndex());
      newOp.setOperand(2U, Output->getFirstComponentIndex());
      m_builder->rewriteOp(op.getDef(), dakt::move(newOp));

      hasRewrittenLocation = true;
    }
  }

  if (hasRemovedInputs) {
    RemoveUnusedPass::runPass(*m_builder);
  }

  return hasRemovedInputs || hasRewrittenLocation;
}

void LowerIoPass::resolveMismatchedIo(ShaderStage prevStage, const IoMap& prevStageOut) {
  // Scalar loads are easier to rewrite
  scalarizeInputLoads();

  OutputInfoMap outputs = {};

  for (const IoLocation& e : prevStageOut) {
    if (e.getType() != IoEntryType::kBuiltIn) {
      outputs.at(getSlot(e)).componentCounts.at(e.getFirstComponentIndex()) =
        e.computeComponentCount();
    }
  }

  // Find out which locations have to be changed. Built-ins are changed right away.
  uint64t mismatchedSlots = 0U;
  auto    iter            = m_builder->getDeclarations().first;

  while (iter != m_builder->getDeclarations().last) {
    if (iter->getOpCode() == OpCode::kDclInputBuiltIn) {
      iter = resolveMismatchedBuiltIn(prevStage, prevStageOut, iter);
      continue;
    }

    if (iter->getOpCode() == OpCode::kDclInput && !mergeInputInfo(*iter, outputs)) {
      mismatchedSlots |= uint64t{1} << getSlot(IoMap::getEntryForOp(m_stage, *iter));
    }

    ++iter;
  }

  for (uint32t slot = 0U; slot < kIoSlotCount; slot++) {
    if (((mismatchedSlots >> slot) & 1U) != 0U) {
      resolveMismatchedLocation(slot, outputs[slot]);
    }
  }

  RemoveUnusedPass::runPass(*m_builder);
}

void LowerIoPass::resolveUnwrittenPsOutputs() {
  assert(m_stage == ShaderStage::kPixel);

  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() == OpCode::kDclOutput) {
      resolveUnwrittenPsOutput(op.getDef());
    }
  }
}

void LowerIoPass::demoteMultisampledSrv() {
  constexpr uint32t kKindIndex = 3U;

  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() != OpCode::kDclSrv) {
      continue;
    }

    const auto Kind = getLiteral<ResourceKind>(op, kKindIndex);

    if (!resourceIsMultisampled(Kind)) {
      continue;
    }

    // Rewrite image loads and queries
    for (const Op& use : m_builder->getUses(op.getDef())) {
      rewriteMultisampledDescriptorUses(use.getDef());
    }

    Op newOp(op);
    newOp.setOperand(op.getFirstLiteralOperandIndex() + kKindIndex,
                     resourceIsLayered(Kind) ? ResourceKind::kImage2DArray
                                             : ResourceKind::kImage2D);
    m_builder->rewriteOp(op.getDef(), dakt::move(newOp));
  }
}

void LowerIoPass::enableFlatInterpolation(uint32t locationMask) {
  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode()
        == OpCode::kDclInput
        && ((locationMask >> getLiteral<uint32t>(op, 0U)) & 1U)
        != 0U) {
      Op newOp(op);
      newOp.setOperand(op.getFirstLiteralOperandIndex() + 2U, InterpolationMode::kFlat);
      m_builder->rewriteOp(op.getDef(), dakt::move(newOp));
    }
  }
}

void LowerIoPass::enableSampleInterpolation() {
  for (const Op& op : m_builder->getDeclarations()) {
    uint32t index = op.getFirstLiteralOperandIndex();

    if (op.getOpCode() == OpCode::kDclInput) {
      index += 2U;
    } else if (op.getOpCode() == OpCode::kDclInputBuiltIn) {
      const auto BuiltInType = getLiteral<BuiltIn>(op, 0U);

      if (BuiltInType != BuiltIn::kClipDistance && BuiltInType != BuiltIn::kCullDistance) {
        continue;
      }

      index += 1U;
    } else {
      continue;
    }

    auto interpolation = op.getOperand(index).as<InterpolationModes>();

    if (!interpolation.test(InterpolationMode::kFlat)) {
      // Centroid interpolation prevents extrapolation, and so does sample interpolation
      interpolation.clr(InterpolationMode::kCentroid);
      interpolation.set(InterpolationMode::kSample);

      Op newOp(op);
      newOp.setOperand(index, interpolation);
      m_builder->rewriteOp(op.getDef(), dakt::move(newOp));
    }
  }
}

auto LowerIoPass::swizzleOutputs(dakt::span<const IoOutputSwizzle> swizzles) -> bool {
  if (dakt::ranges::all_of(
        swizzles, [](const IoOutputSwizzle& e) -> bool { return e == IoOutputSwizzle(); })) {
    return true;
  }

  if (!m_entry_point) {
    util::logError("No entry point found.");
    return false;
  }

  assert(m_stage == ShaderStage::kPixel);

  // The code of the entry point becomes a new function, which the entry point calls
  const SsaDef EntryFunction = m_builder->getOpForOperand(m_entry_point, 0U).getDef();
  const SsaDef WrappedFunction =
    m_builder->addAfter(EntryFunction, Op::makeFunction(Type(ScalarType::kVoid)));
  m_builder->add(Op::makeDebugName(WrappedFunction, "main_pre_swizzle"));

  m_builder->setCursor(EntryFunction);
  m_builder->add(Op::makeLabel());
  m_builder->add(Op::makeFunctionCall(Type(ScalarType::kVoid), WrappedFunction));

  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() == OpCode::kDclOutput) {
      const auto Location = getLiteral<uint32t>(op, 0U);

      if (Location < swizzles.size() && swizzles[Location] != IoOutputSwizzle()) {
        swizzleOutput(op, swizzles[Location]);
      }
    }
  }

  m_builder->add(Op::makeReturn());
  const SsaDef FunctionEnd = m_builder->add(Op::makeFunctionEnd());

  // Move the entry point to the end, so that the wrapped function is defined before it
  m_builder->reorderBefore(SsaDef(), EntryFunction, FunctionEnd);
  return true;
}

void LowerIoPass::swizzleOutput(const Op& output, const IoOutputSwizzle& swizzle) {
  const BasicType                          Type       = output.getType().getBaseType(0U);
  const dakt::array<IoOutputComponent, 4U> Components = {
   swizzle.x, swizzle.y, swizzle.z, swizzle.w};
  dakt::array<SsaDef, util::kMaxComponents> scalars = {};

  // Scalars have no component index
  const auto GetAddress                             = [this, Type](uint32t index) -> SsaDef {
    return Type.isVector() ? m_builder->makeConstant(index) : SsaDef();
  };

  for (uint32t i = 0U; i < Type.getVectorSize(); i++) {
    const IoOutputComponent Component = Components.at(i);
    const uint32t           Index     = dakt::to_underlying(Component);

    if (Component == IoOutputComponent::kOne || Component == IoOutputComponent::kZero) {
      scalars.at(i) = makeTypedConstant(
        *m_builder, BasicType(Type.getBaseType()), Component == IoOutputComponent::kOne ? 1U : 0U);
    } else if (Index < Type.getVectorSize()) {
      scalars.at(i) = m_builder->add(
        Op::makeOutputLoad(ir::Type(Type.getBaseType()), output.getDef(), GetAddress(Index)));
    } else {
      scalars.at(i) = m_builder->makeConstantZero(ir::Type(Type.getBaseType()));
    }
  }

  for (uint32t i = 0U; i < Type.getVectorSize(); i++) {
    m_builder->add(Op::makeOutputStore(output.getDef(), GetAddress(i), scalars.at(i)));
  }
}

auto LowerIoPass::lowerSpecConstantsToCbv(uint32t regSpace, uint32t regIndex) -> SsaDef {
  constexpr usize kMaxEmbeddedConstants = 32U;

  // Declarations by constant ID
  SmallVector<SsaDef, kMaxEmbeddedConstants> constants;

  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() == OpCode::kDclSpecConstant) {
      const auto SpecId = getLiteral<uint32t>(op, 0U);
      assert(op.getType().isBasicType());

      if (SpecId >= constants.size()) {
        constants.resize(SpecId + 1U);
      }

      constants[SpecId] = op.getDef();
    }
  }

  if (constants.empty()) {
    return {};
  }

  Type type;

  for (const SsaDef Constant : constants) {
    type.addStructMember(Constant ? m_builder->getOp(Constant).getType().getBaseType(0U)
                                  : BasicType(ScalarType::kU32));
  }

  const SsaDef Cbv = m_builder->add(Op::makeDclCbv(type, m_entry_point, regSpace, regIndex, 1U));

  if (type.isStructType()) {
    m_builder->add(Op::makeDebugName(Cbv, "specData"));
  }

  for (const SsaDef Constant : constants) {
    if (Constant) {
      for (const SsaDef Use : copyUses(*m_builder, Constant)) {
        rewriteSpecConstantUse(m_builder->getOp(Use), m_builder->getOp(Constant), Cbv);
      }
    }
  }

  RemoveUnusedPass::runPass(*m_builder);
  return Cbv;
}

void LowerIoPass::rewriteSpecConstantUse(const Op& use, const Op& constant, SsaDef cbv) {
  const auto SpecId    = getLiteral<uint32t>(constant, 0U);
  const bool bIsStruct = m_builder->getOp(cbv).getType().isStructType();

  if (use.getOpCode() == OpCode::kDebugName) {
    // Name the member of the constant buffer
    const dakt::string Name = use.getLiteralString(use.getFirstLiteralOperandIndex());
    m_builder->add(bIsStruct ? Op::makeDebugMemberName(cbv, SpecId, Name)
                             : Op::makeDebugName(cbv, Name));
    return;
  }

  if (use.isDeclarative()) {
    return;
  }

  // Load the value right before the instruction that uses it
  const SsaDef Descriptor = m_builder->addBefore(
    use.getDef(), Op::makeDescriptorLoad(Type(ScalarType::kCbv), cbv, m_builder->makeConstant(0U)));
  const SsaDef    Address      = bIsStruct ? m_builder->makeConstant(SpecId) : SsaDef();

  const BasicType ConstantType = constant.getType().getBaseType(0U);
  const SsaDef    Load         = m_builder->addBefore(
    use.getDef(),
    Op::makeBufferLoad(
      Type(ConstantType), Descriptor, Address, byteSize(ConstantType.getBaseType())));

  Op newOp(use);

  for (uint32t i = 0U; i < use.getFirstLiteralOperandIndex(); i++) {
    if (use.getOperand(i).as<SsaDef>() == constant.getDef()) {
      newOp.setOperand(i, Load);
    }
  }

  m_builder->rewriteOp(use.getDef(), dakt::move(newOp));
}

void LowerIoPass::scalarizeInputLoads() {
  for (const Op& op : m_builder->getDeclarations()) {
    if (!isInputDeclaration(op.getOpCode())) {
      continue;
    }

    for (const SsaDef Use : copyUses(*m_builder, op.getDef())) {
      const Op& load = m_builder->getOp(Use);

      if (load.getOpCode() == OpCode::kInputLoad && load.getType().getBaseType(0U).isVector()) {
        scalarizeInputLoad(load);
      }
    }
  }
}

void LowerIoPass::scalarizeInputLoad(const Op& load) {
  const Op&       address    = m_builder->getOpForOperand(load, 1U);
  const BasicType VectorType = load.getType().getBaseType(0U);

  Op              composite(OpCode::kCompositeConstruct, Type(VectorType));

  for (uint32t i = 0U; i < VectorType.getVectorSize(); i++) {
    SsaDef index = m_builder->makeConstant(i);

    if (address) {
      index = appendToAddress(load.getDef(), address, index);
    }

    composite.addOperand(m_builder->addBefore(
      load.getDef(),
      Op::makeInputLoad(Type(VectorType.getBaseType()), load.getOperand(0U).as<SsaDef>(), index)));
  }

  m_builder->rewriteOp(load.getDef(), dakt::move(composite));
}

auto LowerIoPass::appendToAddress(SsaDef ref, const Op& address, SsaDef index) -> SsaDef {
  const BasicType AddressType = address.getType().getBaseType(0U);
  const uint32t   Size        = AddressType.getVectorSize();

  Op composite(OpCode::kCompositeConstruct, Type(AddressType.getBaseType(), Size + 1U));

  for (uint32t i = 0U; i < Size; i++) {
    composite.addOperand(
      AddressType.isVector()
        ? m_builder->addBefore(ref,
                               Op::makeCompositeExtract(Type(AddressType.getBaseType()),
                                                        address.getDef(),
                                                        m_builder->makeConstant(i)))
        : address.getDef());
  }

  composite.addOperand(index);
  return m_builder->addBefore(ref, dakt::move(composite));
}

auto LowerIoPass::mergeInputInfo(const Op& input, OutputInfoMap& outputs) const -> bool {
  const IoLocation Location   = IoMap::getEntryForOp(m_stage, input);
  const ScalarType Scalar     = input.getType().getBaseType(0U).getBaseType();
  OutputInfo&      outputInfo = outputs.at(getSlot(Location));

  if (input.getType().isArrayType()) {
    outputInfo.arraySize = input.getType().getArraySize(0U);
  }

  if (m_stage == ShaderStage::kPixel) {
    outputInfo.interpolation = getLiteral<InterpolationModes>(input, 2U);
  }

  if (outputInfo.scalarType == ScalarType::kVoid) {
    outputInfo.scalarType = Scalar;
  } else if (outputInfo.scalarType != Scalar) {
    outputInfo.scalarType =
      outputInfo.interpolation.test(InterpolationMode::kFlat) ? ScalarType::kU32 : ScalarType::kF32;
  }

  return outputInfo.componentCounts.at(Location.getFirstComponentIndex())
         >= Location.computeComponentCount();
}

auto LowerIoPass::resolveMismatchedBuiltIn(ShaderStage              prevStage,
                                           const IoMap&             prevStageOut,
                                           const Builder::Iterator& op) -> Builder::Iterator {
  const IoLocation Input = IoMap::getEntryForOp(m_stage, *op);

  if (IoMap::builtInIsGenerated(Input.getBuiltIn(), prevStage, m_stage)) {
    return m_builder->iter(m_builder->getNext(op->getDef()));
  }

  uint32t outputMask = 0U;

  for (const IoLocation& e : prevStageOut) {
    if (Input.overlaps(e)) {
      outputMask = e.getComponentMask();
    }
  }

  // If the array size differs, fix up the declaration
  if (outputMask != 0U && outputMask != Input.getComponentMask()) {
    assert(op->getType().isArrayType());

    Type type(op->getType().getBaseType(0U));
    type.addArrayDimension(static_cast<uint32t>(dakt::popcount(outputMask)));

    for (uint32t i = 1U; i < op->getType().getArrayDimensions(); i++) {
      type.addArrayDimension(op->getType().getArraySize(i));
    }

    m_builder->setOpType(op->getDef(), type);
  }

  const uint32t UndefinedMask = Input.getComponentMask() & ~outputMask;

  if (UndefinedMask != 0U) {
    rewriteBuiltInInputToZero(*op, static_cast<uint32t>(dakt::countr_zero(UndefinedMask)));
  }

  if (UndefinedMask == 0U || outputMask != 0U) {
    return m_builder->iter(m_builder->getNext(op->getDef()));
  }

  // The remaining uses are debug and semantic names
  for (const SsaDef Use : copyUses(*m_builder, op->getDef())) {
    assert(m_builder->getOp(Use).isDeclarative());
    m_builder->remove(Use);
  }

  return m_builder->iter(m_builder->removeOp(*op));
}

void LowerIoPass::resolveMismatchedLocation(uint32t slot, const OutputInfo& outputs) {
  const uint32t Location                                   = slot % kIoLocationCount;

  // Declare inputs that match the outputs of the previous stage exactly
  dakt::array<InputScalar, util::kMaxComponents> newInputs = {};

  for (uint32t i = 0U; i < outputs.componentCounts.size(); i++) {
    const uint32t Size = outputs.componentCounts[i];

    if (Size == 0U) {
      continue;
    }

    Type type(outputs.scalarType, Size);

    if (outputs.arraySize != 0U) {
      type.addArrayDimension(outputs.arraySize);
    }

    const SsaDef Input =
      m_builder->add(m_stage == ShaderStage::kPixel
                       ? Op::makeDclInput(type, m_entry_point, Location, i, outputs.interpolation)
                       : Op::makeDclInput(type, m_entry_point, Location, i));

    for (uint32t j = 0U; j < Size; j++) {
      newInputs.at(i + j) = {.variable  = Input,
                             .component = Size > 1U ? m_builder->makeConstant(j) : SsaDef()};
    }
  }

  // Rewrite loads of the old inputs at the same location
  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode()
        != OpCode::kDclInput
        || dakt::ranges::contains(newInputs, op.getDef(), &InputScalar::variable)) {
      continue;
    }

    const IoLocation Input = IoMap::getEntryForOp(m_stage, op);

    if (getSlot(Input) == slot) {
      for (uint32t i = 0U; i < Input.computeComponentCount(); i++) {
        resolveMismatchedIoVar(op, i, newInputs.at(Input.getFirstComponentIndex() + i));
      }
    }
  }
}

void LowerIoPass::resolveMismatchedIoVar(const Op&   oldVar,
                                         uint32t     oldComponent,
                                         InputScalar scalar) {
  const bool bIsVector = oldVar.getType().getBaseType(0U).isVector();

  for (const SsaDef Use : copyUses(*m_builder, oldVar.getDef())) {
    const Op& load = m_builder->getOp(Use);

    if (!isInputRead(load.getOpCode()) || (bIsVector && !loadsComponent(load, oldComponent))) {
      continue;
    }

    if (scalar.variable) {
      rewriteLoadToScalar(load, bIsVector, scalar);
    } else {
      // The component is undefined
      m_builder->rewriteDef(Use, m_builder->makeConstantZero(load.getType()));
    }
  }
}

auto LowerIoPass::loadsComponent(const Op& load, uint32t component) const -> bool {
  const Op& address = m_builder->getOpForOperand(load, 1U);

  if (!address) {
    return true;
  }

  // The component index is the last one
  const uint32t Last = address.getType().getBaseType(0U).getVectorSize() - 1U;

  if (address.isConstant()) {
    return address.getOperand(Last).as<uint32t>() == component;
  }

  if (address.getOpCode() == OpCode::kCompositeConstruct) {
    return m_builder->getOpForOperand(address, Last).getOperand(0U).as<uint32t>() == component;
  }

  assert(false);
  return false;
}

void LowerIoPass::rewriteLoadToScalar(const Op& load, bool hasComponent, InputScalar scalar) {
  const Op&                                 address     = m_builder->getOpForOperand(load, 1U);
  const BasicType                           AddressType = address.getType().getBaseType(0U);
  SmallVector<SsaDef, util::kMaxComponents> scalars;

  if (address) {
    const uint32t Size = AddressType.getVectorSize() - (hasComponent ? 1U : 0U);

    for (uint32t i = 0U; i < Size; i++) {
      scalars.push_back(
        AddressType.isVector()
          ? m_builder->addBefore(load.getDef(),
                                 Op::makeCompositeExtract(Type(AddressType.getBaseType()),
                                                          address.getDef(),
                                                          m_builder->makeConstant(i)))
          : address.getDef());
    }
  }

  if (scalar.component) {
    scalars.push_back(scalar.component);
  }

  SsaDef newAddress = scalars.empty() ? SsaDef() : scalars.front();

  if (scalars.size() > 1U) {
    Op composite(OpCode::kCompositeConstruct,
                 Type(AddressType.getBaseType(), static_cast<uint32t>(scalars.size())));

    for (const SsaDef Scalar : scalars) {
      composite.addOperand(Scalar);
    }

    newAddress = m_builder->addBefore(load.getDef(), dakt::move(composite));
  }

  Op newOp(load.getOpCode(),
           Type(m_builder->getOp(scalar.variable).getType().getBaseType(0U).getBaseType()));
  newOp.setFlags(load.getFlags());
  newOp.addOperands(scalar.variable, newAddress);

  for (uint32t i = 2U; i < load.getOperandCount(); i++) {
    newOp.addOperand(load.getOperand(i));
  }

  // Insert a cast if the types of the variables differ
  if (newOp.getType() != load.getType()) {
    newOp = Op::makeCast(load.getType(), m_builder->addBefore(load.getDef(), dakt::move(newOp)));
  }

  m_builder->rewriteOp(load.getDef(), dakt::move(newOp));
}

void LowerIoPass::rewriteBuiltInInputToZero(const Op& input, uint32t firstComponent) {
  assert(firstComponent == 0U || builtInIsArray(IoMap::getEntryForOp(m_stage, input).getBuiltIn()));

  for (const SsaDef Use : copyUses(*m_builder, input.getDef())) {
    const Op& load = m_builder->getOp(Use);

    if (!isInputRead(load.getOpCode())) {
      continue;
    }

    if (firstComponent != 0U) {
      zeroLoadOutOfBounds(load, firstComponent);
    } else {
      m_builder->rewriteDef(Use, m_builder->makeConstantZero(load.getType()));
    }
  }
}

void LowerIoPass::zeroLoadOutOfBounds(const Op& load, uint32t arraySize) {
  const Op&       address     = m_builder->getOpForOperand(load, 1U);
  const BasicType AddressType = address.getType().getBaseType(0U);
  SsaDef          index       = address.getDef();

  // Check the innermost array index. This is rare in practice, so do not bother to fold constants.
  if (AddressType.isVector()) {
    index = m_builder->addBefore(
      load.getDef(),
      Op::makeCompositeExtract(Type(AddressType.getBaseType()),
                               index,
                               m_builder->makeConstant(AddressType.getVectorSize() - 1U)));
  }

  const SsaDef InBounds = m_builder->addBefore(
    load.getDef(), Op::makeULt(Type(ScalarType::kBool), index, m_builder->makeConstant(arraySize)));

  // Do not read out of bounds either
  const SsaDef NewAddress =
    m_builder->addBefore(load.getDef(),
                         Op::makeSelect(address.getType(),
                                        InBounds,
                                        address.getDef(),
                                        m_builder->makeConstantZero(address.getType())));

  Op newOp(load.getOpCode(), load.getType());
  newOp.addOperands(load.getOperand(0U), NewAddress);

  for (uint32t i = 2U; i < load.getOperandCount(); i++) {
    newOp.addOperand(load.getOperand(i));
  }

  // Upstream creates the constant before the load: arguments are evaluated from right to left
  const SsaDef Zero    = m_builder->makeConstantZero(load.getType());
  const SsaDef NewLoad = m_builder->addBefore(load.getDef(), dakt::move(newOp));
  m_builder->rewriteOp(load.getDef(), Op::makeSelect(load.getType(), InBounds, NewLoad, Zero));
}

auto LowerIoPass::emitXfbForOutput(dakt::span<const IoXfbInfo> entries,
                                   const Op&                   output,
                                   XfbLocationMap&             map) -> bool {
  const IoXfbInfo* pEntry = findXfbEntry(entries, output);

  if (pEntry == nullptr) {
    return true;
  }

  const auto Variable = getSemanticInfo(
    pEntry->semanticName, pEntry->semanticIndex, IoSemanticType::kOutput, pEntry->stream);

  if (!Variable) {
    return false;
  }

  const uint32t OutputMask =
    IoMap::getEntryForOp(ShaderStage::kGeometry, output).getComponentMask();
  const Type Scalar(output.getType().getBaseType(0U).getBaseType());

  uint32t    offset = pEntry->offset;
  uint32t    mask   = (uint32t{pEntry->componentMask} << Variable->getFirstComponentIndex())
                      & Variable->getComponentMask();

  while (mask != 0U) {
    // Component index relative to the actual output
    const uint32t Bit            = mask & (0U - mask);
    const auto    ComponentIndex = static_cast<uint32t>(dakt::popcount(OutputMask & (Bit - 1U)));

    // Insert the declarations before the original one, so that the caller does not process them
    const auto [Location, Component] = allocXfbOutput(map, pEntry->buffer);
    const SsaDef ScalarOutput        = m_builder->addBefore(
      output.getDef(),
      Op::makeDclOutput(
        Scalar, output.getOperand(0U).as<SsaDef>(), Location, Component, pEntry->stream));
    m_builder->addBefore(output.getDef(),
                         Op::makeDclXfb(ScalarOutput, pEntry->buffer, pEntry->stride, offset));

    emitXfbStores(output, ScalarOutput, ComponentIndex);

    offset += static_cast<uint32t>(sizeof(uint32t));
    mask   &= mask - 1U;
  }

  return true;
}

void LowerIoPass::emitXfbStores(const Op& output, SsaDef scalarOutput, uint32t componentIndex) {
  const Type Scalar(output.getType().getBaseType(0U).getBaseType());

  for (const Op& use : m_builder->getUses(output.getDef())) {
    if (use.getOpCode() != OpCode::kOutputStore) {
      continue;
    }

    const Op& address = m_builder->getOpForOperand(use, 1U);
    const Op& value   = m_builder->getOpForOperand(use, 2U);
    SsaDef    scalar  = value.getDef();

    if (!output.getType().isScalarType()) {
      if (address.isConstant() && address.getOperand(0U).as<uint32t>() != componentIndex) {
        continue;
      }

      if (!value.getType().isScalarType()) {
        scalar = m_builder->addBefore(
          use.getDef(),
          Op::makeCompositeExtract(Scalar, scalar, m_builder->makeConstant(componentIndex)));
      }

      // The index can be dynamic for clip and cull distances. Keep the old value if it is not the
      // one of this component.
      if (address && !address.isConstant()) {
        const SsaDef Condition = m_builder->addBefore(
          use.getDef(),
          Op::makeIEq(
            Type(ScalarType::kBool), address.getDef(), m_builder->makeConstant(componentIndex)));
        const SsaDef Load =
          m_builder->addBefore(use.getDef(), Op::makeOutputLoad(Scalar, scalarOutput, SsaDef()));

        scalar =
          m_builder->addBefore(use.getDef(), Op::makeSelect(Scalar, Condition, scalar, Load));
      }
    }

    m_builder->addBefore(use.getDef(), Op::makeOutputStore(scalarOutput, SsaDef(), scalar));
  }
}

auto LowerIoPass::findXfbEntry(dakt::span<const IoXfbInfo> entries, const Op& output) const
  -> const IoXfbInfo* {
  const IoLocation Location = IoMap::getEntryForOp(ShaderStage::kGeometry, output);
  const uint32t    Stream   = getStreamForIoVariable(output);

  for (const IoXfbInfo& e : entries) {
    if (e.stream != Stream) {
      continue;
    }

    const auto Variable =
      getSemanticInfo(e.semanticName, e.semanticIndex, IoSemanticType::kOutput, e.stream);

    if (Variable && Variable->overlaps(Location)) {
      return &e;
    }
  }

  return nullptr;
}

auto LowerIoPass::allocXfbOutput(XfbLocationMap& map, uint32t buffer)
  -> dakt::pair<uint32t, uint32t> {
  // A location only has outputs of one buffer
  for (uint32t i = 0U; i < map.size(); i++) {
    XfbLocation&  location = map[i];
    const uint32t Next     = location.component.value_or(0U);

    if (!location.component) {
      location.buffer = buffer;
    }

    if (location.buffer == buffer && Next < util::kMaxComponents) {
      location.component = Next + 1U;
      return {i, Next};
    }
  }

  return {~0U, ~0U};
}

auto LowerIoPass::removeOutput(const Builder::Iterator& op) -> Builder::Iterator {
  const UseList Uses = copyUses(*m_builder, op->getDef());

  // If the output is read, which should not happen in practice, make it a scratch variable
  if (dakt::ranges::any_of(Uses, [this](SsaDef use) -> bool {
        return m_builder->getOp(use).getOpCode() == OpCode::kOutputLoad;
      })) {
    demoteOutputToScratch(*op, Uses);
    return m_builder->iter(m_builder->getNext(op->getDef()));
  }

  for (const SsaDef Use : Uses) {
    assert(m_builder->getOp(Use).isDeclarative()
           || m_builder->getOp(Use).getOpCode()
           == OpCode::kOutputStore);
    m_builder->remove(Use);
  }

  return m_builder->iter(m_builder->removeOp(*op));
}

void LowerIoPass::demoteOutputToScratch(const Op& output, dakt::span<const SsaDef> uses) {
  const SsaDef Variable = output.getDef();
  m_builder->rewriteOp(Variable,
                       Op::makeDclScratch(output.getType(), output.getOperand(0U).as<SsaDef>()));

  for (const SsaDef Use : uses) {
    const Op&  use     = m_builder->getOp(Use);
    const auto Address = use.getOperand(1U).as<SsaDef>();

    switch (use.getOpCode()) {
      case OpCode::kOutputLoad:
        m_builder->rewriteOp(Use, Op::makeScratchLoad(use.getType(), Variable, Address));
        break;

      case OpCode::kOutputStore:
        m_builder->rewriteOp(
          Use, Op::makeScratchStore(Variable, Address, use.getOperand(2U).as<SsaDef>()));
        break;

      case OpCode::kSemantic: m_builder->remove(Use); break;

      default               : break;
    }
  }
}

void LowerIoPass::removeUnusedStreams() {
  uint32t streamMask   = 0U;
  uint32t declaredMask = 0U;
  SsaDef  primitive;

  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() == OpCode::kSetGsOutputPrimitive) {
      declaredMask = getLiteral<uint32t>(op, 1U);
      primitive    = op.getDef();
    } else if (isOutputDeclaration(op.getOpCode())) {
      streamMask |= 1U << getStreamForIoVariable(op);
    }
  }

  if (streamMask == declaredMask || !primitive) {
    return;
  }

  // Declare at least one stream, even if the shader is empty
  streamMask            = dakt::max(streamMask, 1U);

  const Op& declaration = m_builder->getOp(primitive);
  m_builder->rewriteOp(primitive,
                       Op::makeSetGsOutputPrimitive(declaration.getOperand(0U).as<SsaDef>(),
                                                    declaration.getOperand(1U).as<PrimitiveType>(),
                                                    streamMask));

  removeEmitsForUnusedStreams(streamMask);
}

void LowerIoPass::removeEmitsForUnusedStreams(uint32t streamMask) {
  auto iter = m_builder->getCode().first;

  while (iter != m_builder->end()) {
    const bool bIsEmit =
      iter->getOpCode() == OpCode::kEmitVertex || iter->getOpCode() == OpCode::kEmitPrimitive;

    if (bIsEmit && ((streamMask >> getLiteral<uint32t>(*iter, 0U)) & 1U) == 0U) {
      iter = m_builder->iter(m_builder->removeOp(*iter));
    } else {
      ++iter;
    }
  }
}

void LowerIoPass::resolveUnwrittenPsOutput(SsaDef declaration) {
  const util::WriteMask Mask = determineOutputStoreComponentMask(declaration);

  if (Mask == util::ComponentBit::kAll) {
    return;
  }

  // Declare all components
  const BasicType OldType = m_builder->getOp(declaration).getType().getBaseType(0U);
  const BasicType NewType(OldType.getBaseType(), util::kMaxComponents);

  if (OldType != NewType) {
    m_builder->setOpType(declaration, Type(NewType));
    widenPsOutputUses(declaration, OldType.isScalar());
  }

  // Write zero to the missing ones at the end of the shader
  SsaDef ref = m_builder->getOpForOperand(m_entry_point, 0U).getDef();

  while (ref && m_builder->getOp(ref).getOpCode() != OpCode::kFunctionEnd) {
    if (m_builder->getOp(ref).getOpCode() == OpCode::kReturn) {
      for (const util::ComponentBit Bit :
           util::eachFlag(util::WriteMask(util::ComponentBit::kAll) & ~Mask)) {
        // Zero comes before the index: upstream's arguments are evaluated from right to left
        const SsaDef Zero = m_builder->makeConstantZero(Type(NewType.getBaseType()));
        const SsaDef Index =
          m_builder->makeConstant(uint32t{dakt::to_underlying(util::componentFromBit(Bit))});
        m_builder->addBefore(ref, Op::makeOutputStore(declaration, Index, Zero));
      }
    }

    ref = m_builder->getNext(ref);
  }
}

void LowerIoPass::widenPsOutputUses(SsaDef declaration, bool isScalar) {
  for (const SsaDef Use : copyUses(*m_builder, declaration)) {
    const Op& use = m_builder->getOp(Use);

    if (use.getOpCode() == OpCode::kOutputLoad) {
      widenPsOutputLoad(declaration, use, isScalar);
    } else if (use.getOpCode() == OpCode::kOutputStore) {
      widenPsOutputStore(declaration, use, isScalar);
    }
  }
}

void LowerIoPass::widenPsOutputLoad(SsaDef declaration, const Op& load, bool isScalar) {
  const BasicType LoadType = load.getType().getBaseType(0U);

  if (LoadType.isVector()) {
    Op composite(OpCode::kCompositeConstruct, Type(LoadType));

    for (uint32t i = 0U; i < LoadType.getVectorSize(); i++) {
      composite.addOperand(m_builder->addBefore(
        load.getDef(),
        Op::makeOutputLoad(Type(LoadType.getBaseType()), declaration, m_builder->makeConstant(i))));
    }

    m_builder->rewriteOp(load.getDef(), dakt::move(composite));
  } else if (isScalar) {
    m_builder->rewriteOp(
      load.getDef(), Op::makeOutputLoad(Type(LoadType), declaration, m_builder->makeConstant(0U)));
  }
}

void LowerIoPass::widenPsOutputStore(SsaDef declaration, const Op& store, bool isScalar) {
  const Op&       value     = m_builder->getOpForOperand(store, 2U);
  const BasicType ValueType = value.getType().getBaseType(0U);

  if (ValueType.isVector()) {
    for (uint32t i = 0U; i < ValueType.getVectorSize(); i++) {
      const SsaDef Index  = m_builder->makeConstant(i);
      const SsaDef Scalar = m_builder->addBefore(
        store.getDef(),
        Op::makeCompositeExtract(Type(ValueType.getBaseType()), value.getDef(), Index));

      m_builder->addBefore(store.getDef(), Op::makeOutputStore(declaration, Index, Scalar));
    }

    m_builder->remove(store.getDef());
  } else if (isScalar) {
    m_builder->rewriteOp(
      store.getDef(),
      Op::makeOutputStore(declaration, m_builder->makeConstant(0U), value.getDef()));
  }
}

auto LowerIoPass::determineOutputStoreComponentMask(SsaDef declaration) const -> util::WriteMask {
  assert(m_builder->getOp(declaration).getType().isBasicType());

  util::WriteMask mask;

  for (const Op& use : m_builder->getUses(declaration)) {
    if (use.getOpCode() != OpCode::kOutputStore) {
      continue;
    }

    const Op& address = m_builder->getOpForOperand(use, 1U);
    const Op& value   = m_builder->getOpForOperand(use, 2U);
    assert(value.getType().isBasicType() && (!address || address.isConstant()));

    const auto StoreMask  = util::lowBits<uint32t>(value.getType().getBaseType(0U).getVectorSize());
    const uint32t Shift   = address ? address.getOperand(0U).as<uint32t>() : 0U;

    mask                 |= util::WriteMask(static_cast<uint8t>(StoreMask << Shift));
  }

  return mask;
}

auto LowerIoPass::remapTessIoLocation(const Op& op, uint32t perPatchMask, uint32t perVertexMask)
  -> bool {
  const uint32t LowerLocations = (1U << op.getOperand(1U).as<uint32t>()) - 1U;

  // Patch constants are not arrays. Their locations follow the ones of the control points.
  const int iNewLocation =
    op.getType().isArrayType()
      ? dakt::popcount(perVertexMask & LowerLocations)
      : dakt::popcount(perVertexMask) + dakt::popcount(perPatchMask & LowerLocations);

  if (dakt::cmp_greater_equal(iNewLocation, kIoLocationCount)) {
    util::logError("No free patch constant location found.");
    return false;
  }

  Op newOp(op);
  newOp.setOperand(1U, static_cast<uint32t>(iNewLocation));
  m_builder->rewriteOp(op.getDef(), dakt::move(newOp));
  return true;
}

void LowerIoPass::rewriteMultisampledDescriptorUses(SsaDef descriptor) {
  constexpr uint32t kSampleOperand = 4U;

  for (const SsaDef Use : copyUses(*m_builder, descriptor)) {
    Op useOp(m_builder->getOp(Use));

    switch (useOp.getOpCode()) {
      case OpCode::kImageLoad:
        useOp.setOperand(1U, m_builder->makeConstant(0U));
        useOp.setOperand(kSampleOperand, SsaDef());
        m_builder->rewriteOp(Use, dakt::move(useOp));
        break;

      case OpCode::kImageQuerySize:
        useOp.setOperand(1U, m_builder->makeConstant(0U));
        m_builder->rewriteOp(Use, dakt::move(useOp));
        break;

      case OpCode::kImageQuerySamples:
        assert(useOp.getType() == ScalarType::kU32);
        m_builder->rewriteDef(Use, m_builder->makeConstant(1U));
        break;

      default: break;
    }
  }
}

auto LowerIoPass::getSlot(const IoLocation& location) noexcept -> uint32t {
  assert(
    location.getType() != IoEntryType::kBuiltIn && location.getLocationIndex() < kIoLocationCount);

  return location.getLocationIndex()
         + (location.getType() == IoEntryType::kPerPatch ? kIoLocationCount : 0U);
}

auto LowerIoPass::getStreamForIoVariable(const Op& op) -> uint32t {
  // Only geometry shaders declare a stream. The operand is null otherwise.
  return getLiteral<uint32t>(op, isBuiltInDeclaration(op.getOpCode()) ? 1U : 2U);
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
