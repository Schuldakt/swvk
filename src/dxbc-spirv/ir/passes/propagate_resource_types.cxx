/// @file propagate_resource_types.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Resolves the types of buffers, scratch and LDS variables
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <map>
#include <optional>
#include <span>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/lower_consume.hxx>
#include <dxbc-spirv/ir/passes/propagate_resource_types.hxx>
#include <dxbc-spirv/ir/passes/scalarize.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

constexpr uint32t kDwordSize       = sizeof(uint32t);
constexpr usize   kMaxEmbeddedUses = 256U;

using DefList                      = SmallVector<SsaDef, kMaxEmbeddedUses>;

auto promoteTo32BitType(ScalarType type) -> ScalarType {
  switch (type) {
    case ScalarType::kUnknown: return ScalarType::kUnknown;

    case ScalarType::kU8     :
    case ScalarType::kU16    :
    case ScalarType::kU32    : return ScalarType::kU32;

    case ScalarType::kI8     :
    case ScalarType::kI16    :
    case ScalarType::kI32    : return ScalarType::kI32;

    case ScalarType::kF16    :
    case ScalarType::kF32    : return ScalarType::kF32;

    default                  : break;
  }

  assert(false);
  return ScalarType::kUnknown;
}

auto combineTypes(BasicType base, BasicType incoming) -> BasicType {
  // Void is used as a placeholder for when we have no type
  // info yet, override it with the incoming type.
  if (base.isVoidType() || base == incoming) {
    return incoming;
  }

  // Incoming Void means unused element, ignore it. Also do
  // not resolve any further if the type is ambiguous.
  if (base.isUnknownType() || incoming.isVoidType()) {
    return base;
  }

  // If both types are int, or if both types are float, keep
  // the larger one of the two and ignore signedness.
  if ((base.isIntType() && incoming.isIntType())
      || (base.isFloatType() && incoming.isFloatType())) {
    return base.byteSize() >= incoming.byteSize() ? base : incoming;
  }

  // If the incoming type is unknown, simply promote the base
  // type to 32-bit and do not assume ambiguity just yet.
  if (incoming.isUnknownType()) {
    return BasicType(promoteTo32BitType(base.getBaseType()), base.getVectorSize());
  }

  // Otherwise, the type is entirely ambiguous
  return BasicType(ScalarType::kUnknown, base.getVectorSize());
}

auto combineTypes(ScalarType base, ScalarType incoming) -> ScalarType {
  return combineTypes(BasicType(base), BasicType(incoming)).getBaseType();
}

/// @returns The type itself, or an integer type if it could not be resolved
auto resolveUnknownType(ScalarType type) -> ScalarType {
  return type == ScalarType::kVoid || type == ScalarType::kUnknown ? ScalarType::kU32 : type;
}

/// @returns Type without the outer array dimensions
auto traverseType(Type type, uint32t count) -> Type {
  for (uint32t i = 0U; i < count; i++) {
    type = type.getSubType(0U);
  }

  return type;
}

/// @returns Kind of the resource that an SRV or UAV declaration declares
auto getResourceKind(const Op& op) -> ResourceKind {
  return op.getOperand(op.getFirstLiteralOperandIndex() + 3U).as<ResourceKind>();
}

/// @returns Whether an instruction declares a raw or structured buffer
auto isUntypedBuffer(const Op& op) -> bool {
  if (op.getOpCode() != OpCode::kDclSrv && op.getOpCode() != OpCode::kDclUav) {
    return false;
  }

  const ResourceKind Kind = getResourceKind(op);
  return Kind == ResourceKind::kBufferRaw || Kind == ResourceKind::kBufferStructured;
}

/// @brief Kind of access to a resource
enum class Access : uint8t {
  kNone,
  kLoad,
  kStore,
  kAtomic,
  kDescriptor,
};

auto getAccess(OpCode opCode) -> Access {
  switch (opCode) {
    case OpCode::kLdsLoad:
    case OpCode::kBufferLoad:
    case OpCode::kScratchLoad:
    case OpCode::kConstantLoad  : return Access::kLoad;

    case OpCode::kLdsStore      :
    case OpCode::kBufferStore   :
    case OpCode::kScratchStore  : return Access::kStore;

    case OpCode::kLdsAtomic     :
    case OpCode::kBufferAtomic  : return Access::kAtomic;

    case OpCode::kDescriptorLoad: return Access::kDescriptor;

    default                     : return Access::kNone;
  }
}

} // namespace

auto PropagateResourceTypeRewriteInfo::getOldInnerType() const -> Type {
  return traverseType(oldType, oldOuterArrayDims);
}

auto PropagateResourceTypeRewriteInfo::getNewInnerType() const -> Type {
  return traverseType(newType, newOuterArrayDims);
}

void PropagateResourceTypeRewriteInfo::processLocalLayout(bool flatten,
                                                          bool allowSubDword,
                                                          bool removeTrivialArrays) {
  normalizeElementAccess();

  if (!allowSubDword) {
    normalizeTypesTo32Bit();
  }

  // Only mark everything as used if there is dynamic indexing going on
  if (isDynamicallyIndexed) {
    markUnusedElements();
  }

  if (isDynamicallyIndexed || !setupLocalType()) {
    setupArrayType();
  } else if (removeTrivialArrays) {
    flattenTrivialArrays();
  }

  if (flatten) {
    flattenStructureType();
  }

  normalizeFinalElementTypes();

  if (!flatten) {
    normalizeTrivialStructType();
  }
}

void PropagateResourceTypeRewriteInfo::processConstantBufferLayout(bool structured) {
  normalizeElementAccess();
  normalizeTypesTo32Bit();
  handleConstantBufferUnusedElements();

  if (!structured || isDynamicallyIndexed || !setupConstantBufferType()) {
    setupArrayType();
  }

  normalizeFinalElementTypes();

  assert(!isDynamicallyIndexed || newType.byteSize() == oldType.byteSize());
}

void PropagateResourceTypeRewriteInfo::processResourceBufferLayout(bool structured) {
  normalizeElementAccess();
  normalizeTypesTo32Bit();

  // Need to keep the layout intact, so include everything that's unused in the final structure.
  markUnusedElements();

  if (!structured || isDynamicallyIndexed || !setupResourceBufferType()) {
    setupArrayType();
  }

  normalizeFinalElementTypes();
}

void PropagateResourceTypeRewriteInfo::normalizeElementAccess() {
  resolveAccessedElements();
  clampAccessSizes();

  // Ignore overlapping vector access for now, we will demote those to array types.
  for (usize i = 0U; i < elements.size(); i++) {
    if (elements[i].accessSize > 1U) {
      unifyVectorTypes(i);
    }
  }
}

void PropagateResourceTypeRewriteInfo::resolveAccessedElements() {
  ScalarType vectorType = ScalarType::kVoid;
  uint32t    vectorSize = 0U;

  for (ElementInfo& element : elements) {
    if (vectorSize != 0U) {
      vectorSize--;
    }

    if (!element.isUsed()) {
      if (element.accessSize != 0U) {
        element.resolvedType = ScalarType::kUnknown;
      }

      if (vectorSize != 0U) {
        element.resolvedType = combineTypes(element.resolvedType, vectorType);
      }
    }

    if (element.accessSize > 1U) {
      vectorType = element.resolvedType;
      vectorSize = element.accessSize;
    }
  }
}

void PropagateResourceTypeRewriteInfo::clampAccessSizes() {
  // This can happen with raw buffers since those can load vectors from a scalar array.
  for (usize i = 1U; i <= dakt::min(kVec4Size, elements.size()); i++) {
    ElementInfo& element = elements[elements.size() - i];
    element.accessSize   = dakt::min(element.accessSize, static_cast<uint8t>(i));
  }
}

void PropagateResourceTypeRewriteInfo::unifyVectorTypes(usize first) {
  const auto Vector =
    dakt::span(elements.data(), elements.size()).subspan(first, elements[first].accessSize);

  ScalarType type = Vector.front().resolvedType;

  if (!Vector.front().isAtomicallyAccessed) {
    for (const ElementInfo& next : Vector.subspan(1U)) {
      if (next.isAtomicallyAccessed) {
        type = next.resolvedType;
        break;
      }

      type = combineTypes(type, next.resolvedType);
    }
  }

  for (ElementInfo& element : Vector) {
    element.resolvedType = type;
  }
}

void PropagateResourceTypeRewriteInfo::normalizeTypesTo32Bit() {
  for (ElementInfo& element : elements) {
    if (element.isUsed()) {
      element.resolvedType = promoteTo32BitType(element.resolvedType);
    }
  }

  if (fallbackType != ScalarType::kVoid) {
    fallbackType = promoteTo32BitType(fallbackType);
  }
}

void PropagateResourceTypeRewriteInfo::markUnusedElements() {
  for (ElementInfo& element : elements) {
    if (!element.isUsed()) {
      element.resolvedType = ScalarType::kUnknown;
    }
  }
}

void PropagateResourceTypeRewriteInfo::handleConstantBufferUnusedElements() {
  if (isDynamicallyIndexed) {
    return;
  }

  // Find the last used element and round up to a multiple of four in
  // order to respect vec4 boundaries.
  usize usedElementCount = 0U;

  for (usize i = 0U; i < elements.size(); i++) {
    if (elements[i].isUsed()) {
      usedElementCount = ((i / kVec4Size) + 1U) * kVec4Size;
    }
  }

  markUnusedElements();

  // Nuke all unused elements from the structure
  assert(usedElementCount <= elements.size());
  elements.resize(usedElementCount);
}

auto PropagateResourceTypeRewriteInfo::setupLocalType() -> bool {
  if (hasOverlappingVectorAccess()) {
    return false;
  }

  if (getOldInnerType().isVectorType()) {
    setupLocalVectorType();
    return true;
  }

  return setupLocalStructType();
}

void PropagateResourceTypeRewriteInfo::setupLocalVectorType() {
  // Keep incoming type as a scalar or vector, but remove any
  // unused components. Relevant for certain scratch arrays.
  const auto VectorSize =
    static_cast<uint32t>(dakt::ranges::count_if(elements, &ElementInfo::isUsed));

  // Assign component indices
  int8t componentIndex = 0;

  for (ElementInfo& element : elements) {
    if (element.isUsed()) {
      element.memberIndex    = -1;
      element.componentIndex = VectorSize > 1U ? componentIndex++ : int8t{-1};
    }
  }

  // Set up actual type. A variable that is never accessed has no type at this point.
  const ScalarType Common = determineCommonScalarType();

  newType = Type(Common == ScalarType::kUnknown ? ScalarType::kU32 : Common, VectorSize);
  copyOuterArrayDimensions();
}

auto PropagateResourceTypeRewriteInfo::setupLocalStructType() -> bool {
  // Keep things simple and add each accessed element as a dedicated member
  MemberTypes types;
  usize       index = 0U;

  while (index < elements.size()) {
    const ElementInfo& element = elements[index];
    const uint32t      Count   = dakt::max(uint32t{element.accessSize}, 1U);

    if (element.isUsed()) {
      addMember(index, BasicType(resolveUnknownType(element.resolvedType), Count), types);
    }

    index += Count;
  }

  if (!setupStructType(types)) {
    return false;
  }

  copyOuterArrayDimensions();
  return true;
}

auto PropagateResourceTypeRewriteInfo::setupConstantBufferType() -> bool {
  // Exit early if the buffer is too large
  if (elements.size() > kVec4Size * Type::kMaxStructMembers) {
    return false;
  }

  // For constant buffers, the incoming type is generally going to be
  // a vector array, so keep vectors together when assembling the type.
  // This way, we can even handle cases of overlapping vector access
  // since accesses will happen inside a vec4 at most.
  MemberTypes types;

  for (usize i = 0U; i < elements.size(); i += kVec4Size) {
    if (!setupConstantBufferVector(i, types)) {
      return false;
    }
  }

  return setupStructType(types);
}

auto PropagateResourceTypeRewriteInfo::setupConstantBufferVector(usize first, MemberTypes& types)
  -> bool {
  // Work out access properties within this vec4
  bool    hasOverlap = false;
  uint32t accessMask = 0U;

  for (usize i = 0U; i < kVec4Size; i++) {
    const uint32t AccessSize = elements[first + i].accessSize;

    if (AccessSize > 1U) {
      const uint32t Mask  = ((1U << AccessSize) - 1U) << i;
      hasOverlap          = hasOverlap || (accessMask & Mask) != 0U;
      accessMask         |= Mask;
    }
  }

  // Vector access straddles vec4 boundary somehow?
  if (accessMask >= (1U << kVec4Size)) {
    return false;
  }

  if (hasOverlap) {
    // If there is any vector overlap, emit a single
    // vec4 with a consistent scalar type
    ScalarType type = ScalarType::kVoid;

    for (usize i = 0U; i < kVec4Size; i++) {
      type = combineTypes(type, elements[first + i].resolvedType);
    }

    addMember(first, BasicType(resolveUnknownType(type), kVec4Size), types);
    return true;
  }

  // Otherwise, merge all scalars of the same type
  usize index = first;

  while (index < first + kVec4Size) {
    const BasicType Member = mergeElements(index, first + kVec4Size);
    addMember(index, Member, types);
    index += Member.getVectorSize();
  }

  return true;
}

auto PropagateResourceTypeRewriteInfo::setupResourceBufferType() -> bool {
  // Ignore raw buffers here and just promote the scalar type if possible
  if (hasOverlappingVectorAccess() || !getOldInnerType().isArrayType()) {
    return false;
  }

  // Assume a fully scalar block layout w.r.t. aligment and batch as many
  // elements that are only accessed in a scalar fashion together in order
  // to reduce the struct member count.
  MemberTypes types;
  usize       index = 0U;

  while (index < elements.size()) {
    const BasicType Member = mergeElements(index, dakt::min(index + kVec4Size, elements.size()));
    addMember(index, Member, types);
    index += Member.getVectorSize();
  }

  if (!setupStructType(types)) {
    return false;
  }

  copyOuterArrayDimensions();
  return true;
}

auto PropagateResourceTypeRewriteInfo::mergeElements(usize first, usize limit) const -> BasicType {
  const ElementInfo& element = elements[first];
  ScalarType         type    = element.accessSize != 0U ? element.resolvedType : ScalarType::kVoid;

  if (element.accessSize > 1U) {
    return BasicType(resolveUnknownType(type), element.accessSize);
  }

  uint32t count = 1U;

  while (first + count < limit) {
    const ElementInfo& next = elements[first + count];

    // Don't merge if the next element is used and has a
    // different type, or if it is accessed as a vector
    if (next.accessSize > 1U) {
      break;
    }

    if (next.accessSize != 0U) {
      if (type != ScalarType::kVoid && type != next.resolvedType) {
        break;
      }

      type = next.resolvedType;
    }

    count++;
  }

  return BasicType(resolveUnknownType(type), count);
}

void PropagateResourceTypeRewriteInfo::addMember(usize first, BasicType type, MemberTypes& types) {
  for (uint32t i = 0U; i < type.getVectorSize(); i++) {
    ElementInfo& element   = elements[first + i];
    element.memberIndex    = static_cast<int16t>(types.size());
    element.componentIndex = type.isVector() ? static_cast<int8t>(i) : int8t{-1};
  }

  types.push_back(type);
}

auto PropagateResourceTypeRewriteInfo::setupStructType(dakt::span<const BasicType> types) -> bool {
  // If we get a trivial struct, normalize the indices
  if (types.size() == 1U) {
    for (ElementInfo& element : elements) {
      element.memberIndex = -1;
    }
  }

  // Give up if there are too many unique elements
  if (types.size() > Type::kMaxStructMembers) {
    return false;
  }

  newType = Type();

  for (const BasicType Member : types) {
    newType.addStructMember(Member);
  }

  return true;
}

void PropagateResourceTypeRewriteInfo::setupArrayType() {
  // Iterate over structure members and map used vectors to
  // the destination type, while skipping unused ones.
  const uint32t VectorSize  = oldType.getBaseType(0U).getVectorSize();
  uint32t       vectorCount = 0U;

  for (usize i = 0U; i < elements.size(); i += VectorSize) {
    const auto Vector = dakt::span(elements.data(), elements.size()).subspan(i, VectorSize);

    if (!isDynamicallyIndexed && dakt::ranges::none_of(Vector, &ElementInfo::isUsed)) {
      continue;
    }

    int8t componentIndex = 0;

    for (ElementInfo& element : Vector) {
      element.componentIndex = VectorSize > 1U ? componentIndex++ : int8t{-1};
      element.memberIndex    = static_cast<int16t>(vectorCount);
    }

    vectorCount++;
  }

  const ScalarType Common = determineCommonScalarType();

  vectorCount             = dakt::max(vectorCount, 1U);
  newType = Type(Common == ScalarType::kUnknown ? ScalarType::kU32 : Common, VectorSize);

  if (getOldInnerType().isArrayType() || vectorCount > 1U) {
    // Set inner array dimension to the compacted vector count
    newType.addArrayDimension(vectorCount);
  } else {
    // If the base type is already not an array, ignore the array
    // dimension and get rid of the member indices.
    for (ElementInfo& element : elements) {
      element.memberIndex = -1;
    }
  }

  copyOuterArrayDimensions();
}

void PropagateResourceTypeRewriteInfo::copyOuterArrayDimensions() {
  const uint32t Dimensions = oldType.getArrayDimensions();

  for (uint32t i = Dimensions - oldOuterArrayDims; i < Dimensions; i++) {
    newType.addArrayDimension(oldType.getArraySize(i));
  }

  newOuterArrayDims = oldOuterArrayDims;
}

void PropagateResourceTypeRewriteInfo::flattenStructureType() {
  // No declaration has more than one outer dimension
  assert(oldOuterArrayDims == 1U && newOuterArrayDims == 1U);

  // Count the total number of scalars in the inner type
  const Type InnerType   = getNewInnerType();
  uint32t    scalarCount = 0U;

  for (uint32t i = 0U; i < InnerType.getStructMemberCount(); i++) {
    scalarCount += InnerType.getBaseType(i).getVectorSize();
  }

  for (uint32t i = 0U; i < InnerType.getArrayDimensions(); i++) {
    scalarCount *= InnerType.getArraySize(i);
  }

  // Build new type by folding the scalar count into the outer array dimension
  const ScalarType Common    = determineCommonScalarType();
  const uint32t    ArraySize = newType.getArraySize(newType.getArrayDimensions() - 1U);

  newType                    = Type(Common == ScalarType::kUnknown ? ScalarType::kU32 : Common);
  newType.addArrayDimension(scalarCount * ArraySize);

  // Assign the scalar offset as the member index for every
  // element that is actually being used
  uint32t scalarIndex = 0U;

  for (ElementInfo& element : elements) {
    if (element.isUsed()) {
      element.memberIndex = static_cast<int16t>(scalarIndex);
      scalarIndex++;
    }

    element.componentIndex = -1;
  }

  assert(scalarIndex == scalarCount);

  // Write back type metadata
  isFlattened          = true;
  flattenedScalarCount = scalarCount;
}

void PropagateResourceTypeRewriteInfo::flattenTrivialArrays() {
  while (newOuterArrayDims != 0U && newType.getArraySize(newOuterArrayDims - 1U) == 1U) {
    newType            = newType.getSubType(0U);
    newOuterArrayDims -= 1U;
  }
}

void PropagateResourceTypeRewriteInfo::normalizeFinalElementTypes() {
  const Type InnerType = getNewInnerType();

  for (ElementInfo& element : elements) {
    if (!element.isUsed()) {
      continue;
    }

    Type type = InnerType;

    if (element.memberIndex >= 0 && !isFlattened) {
      type = type.getSubType(static_cast<uint32t>(element.memberIndex));
    }

    if (element.componentIndex >= 0) {
      type = type.getSubType(static_cast<uint32t>(element.componentIndex));
    }

    element.resolvedType = type.getBaseType(0U).getBaseType();

    assert(element.isUsed() && element.resolvedType != ScalarType::kUnknown);
  }
}

void PropagateResourceTypeRewriteInfo::normalizeTrivialStructType() {
  // If possible rewrite a struct of scalars that all have the same type to
  // a simple vector. This is more concise and helps some drivers optimize
  // certain access patterns better.
  const uint32t   ComponentCount = newType.getStructMemberCount();
  const BasicType ComponentType  = newType.getBaseType(0U);

  if (ComponentCount < 2U || ComponentCount > kVec4Size) {
    return;
  }

  for (uint32t i = 1U; i < ComponentCount; i++) {
    if (newType.getBaseType(i).isVector() || newType.getBaseType(i) != ComponentType) {
      return;
    }
  }

  // Construct new type if we verified we can turn this into a vector
  Type vectorType(ComponentType.getBaseType(), ComponentCount);

  for (uint32t i = 0U; i < newType.getArrayDimensions(); i++) {
    vectorType.addArrayDimension(newType.getArraySize(i));
  }

  newType = dakt::move(vectorType);

  // Update element mapping accordingly
  for (ElementInfo& element : elements) {
    if (element.isUsed()) {
      assert(element.componentIndex < 0 && element.memberIndex >= 0);

      element.componentIndex = static_cast<int8t>(element.memberIndex);
      element.memberIndex    = -1;
    }
  }
}

auto PropagateResourceTypeRewriteInfo::hasOverlappingVectorAccess() const -> bool {
  uint32t vectorSize = 0U;

  for (const ElementInfo& element : elements) {
    // Also don't allow overlapping vector access with atomics
    // since things may get sketchy if we do.
    if (vectorSize != 0U && (element.accessSize > 1U || element.isAtomicallyAccessed)) {
      return true;
    }

    if (element.accessSize > 1U) {
      vectorSize = element.accessSize;
    }

    if (vectorSize != 0U) {
      vectorSize--;
    }
  }

  return false;
}

auto PropagateResourceTypeRewriteInfo::determineCommonScalarType() const -> ScalarType {
  ScalarType type = fallbackType;

  if (!isAtomicallyAccessed) {
    for (const ElementInfo& element : elements) {
      type = combineTypes(type, element.resolvedType);
    }
  }

  return type;
}

void PropagateResourceTypesPass::run() {
  // Ordered, so that declarations are rewritten in a stable order
  dakt::map<SsaDef, RewriteInfo> types;

  // Infer types for any unknown resource or scratch/lds declaration
  for (const Op& op : m_builder->getDeclarations()) {
    if (isUntypedDeclaration(op)) {
      determineDeclarationType(op, types[op.getDef()]);
    }
  }

  // Rewrite resource declarations and access operations
  for (const auto& [def, info] : types) {
    rewriteDeclaration(def, info);
  }

  // Legalize partial vector loads to load full vectors
  rewritePartialVectorLoads();

  // Clean up consume chains and composite ops that we created
  bool progress = true;

  while (progress) {
    progress  = ScalarizePass::runResolveRedundantCompositesPass(*m_builder);
    progress |= LowerConsumePass::runResolveCastChainsPass(*m_builder);
  }
}

void PropagateResourceTypesPass::rewritePartialVectorLoads() {
  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() != OpCode::kDclCbv && !isUntypedBuffer(op)) {
      continue;
    }

    DefList uses;
    m_builder->getUses(op.getDef(), uses);

    for (const SsaDef Use : uses) {
      if (m_builder->getOp(Use).getOpCode() == OpCode::kDescriptorLoad) {
        rewritePartialVectorLoadsForDescriptor(op.getType(), Use);
      }
    }
  }
}

void PropagateResourceTypesPass::runPass(Builder& builder, const Options& options) {
  PropagateResourceTypesPass(builder, options).run();
}

auto PropagateResourceTypesPass::isUntypedDeclaration(const Op& op) -> bool {
  const bool bUnknown = op.getType().getBaseType(0U).isUnknownType();

  switch (op.getOpCode()) {
    // If we're here, the constant must be dynamically indexed
    case OpCode::kConstant: return op.getType().isArrayType() && bUnknown;

    case OpCode::kDclSrv:
    case OpCode::kDclUav:
      if (!isUntypedBuffer(op)) {
        return false;
      }
      break;

    case OpCode::kDclCbv:
    case OpCode::kDclLds:
    case OpCode::kDclScratch: break;

    default                 : return false;
  }

  return bUnknown && op.getType().getStructMemberCount() == 1U;
}

void PropagateResourceTypesPass::determineDeclarationType(const Op& op, RewriteInfo& info) const {
  // Determine the number of outer array dimensions to ignore. For constant
  // buffers, treat the entire buffer as a single structure, otherwise assume
  // that the first array dimension, if any is present, can be ignored.
  info.oldType = op.getType();

  if (info.oldType.isArrayType() && op.getOpCode() != OpCode::kDclCbv) {
    info.oldOuterArrayDims = 1U;
  }

  info.elements.resize(info.getOldInnerType().byteSize() / kDwordSize);

  // Iterate over uses to work out accessed element types
  determineElementTypeForUses(op, info);

  switch (op.getOpCode()) {
    case OpCode::kDclLds:
      info.processLocalLayout(m_options.flattenLds,
                              m_options.allowSubDwordScratchAndLds,
                              !m_options.flattenLds && canRemoveTrivialArrays(op));
      break;

    case OpCode::kConstant: info.processLocalLayout(false, true, false); break;

    case OpCode::kDclScratch:
      info.processLocalLayout(
        m_options.flattenScratch, m_options.allowSubDwordScratchAndLds, false);
      break;

    case OpCode::kDclCbv: info.processConstantBufferLayout(m_options.structuredCbv); break;

    case OpCode::kDclSrv:
    case OpCode::kDclUav:
      info.processResourceBufferLayout(
        m_options.structuredSrvUav && getResourceKind(op) == ResourceKind::kBufferStructured);
      break;

    default: assert(false);
  }
}

void PropagateResourceTypesPass::determineElementTypeForUses(const Op&    op,
                                                             RewriteInfo& info) const {
  for (const Op& use : m_builder->getUses(op.getDef())) {
    switch (getAccess(use.getOpCode())) {
      case Access::kLoad:
        determineElementTypeForAccess(use, info, determineAccessTypeForLoad(use));
        break;

      case Access::kStore:
        determineElementTypeForAccess(use, info, determineAccessTypeForStore(use));
        break;

      case Access::kAtomic:
        determineElementTypeForAccess(use, info, determineAccessTypeForAtomic(use));
        break;

      case Access::kDescriptor: determineElementTypeForUses(use, info); break;
      case Access::kNone      : break;
    }
  }
}

void PropagateResourceTypesPass::determineElementTypeForAccess(const Op&    op,
                                                               RewriteInfo& info,
                                                               BasicType    accessType) const {
  const ScalarType Scalar = accessType.getBaseType();

  // Write back atomic type info so it does not get overwritten
  const bool bAtomic      = getAccess(op.getOpCode()) == Access::kAtomic;

  if (bAtomic) {
    info.isAtomicallyAccessed = true;
    info.fallbackType         = Scalar;
  }

  // All ops we care about have the address as operand 1
  const auto DwordIndex = computeDwordIndex(
    info.getOldInnerType(), op.getOperand(1U).as<SsaDef>(), info.oldOuterArrayDims);

  if (!DwordIndex || *DwordIndex >= info.elements.size()) {
    // Index is either out of bounds or dynamic
    info.isDynamicallyIndexed = true;

    if (!info.isAtomicallyAccessed) {
      info.fallbackType = combineTypes(info.fallbackType, Scalar);
    }

    return;
  }

  ElementInfo& element = info.elements[*DwordIndex];

  if (bAtomic) {
    // Force element type to be the atomic type
    element.resolvedType         = Scalar;
    element.isAtomicallyAccessed = true;
  } else if (!element.isAtomicallyAccessed) {
    // If we get an unknown type as the first type, discard it so
    // we can further resolve the type with more info. However,
    // this means we have to handle void with a non-zero access
    // size, and treat it as an unknown incoming type.
    if (element.isUsed()) {
      element.resolvedType = combineTypes(element.resolvedType, Scalar);
    } else if (!(accessType == ScalarType::kUnknown)) {
      element.resolvedType = element.accessSize != 0U ? promoteTo32BitType(Scalar) : Scalar;
    }
  }

  element.accessSize =
    dakt::max(element.accessSize, static_cast<uint8t>(accessType.getVectorSize()));
}

auto PropagateResourceTypesPass::determineAccessTypeForLoad(const Op& op) const -> BasicType {
  // For loads, we actually need to check consume instructions that use the loaded
  // value in order to determine types. If the load has sparse feedback, we need to
  // check the extracted data value instead.
  const bool      bSparseFeedback = op.getFlags().test(OpFlag::kSparseFeedback);
  const BasicType ProvidedType    = op.getType().getBaseType(bSparseFeedback ? 1U : 0U);

  BasicType       resolvedType;

  for (const Op& use : m_builder->getUses(op.getDef())) {
    if (use.getOpCode() == OpCode::kConsumeAs && !bSparseFeedback) {
      // Use the consumed type
      assert(use.getType().isBasicType());
      resolvedType = combineTypes(resolvedType, use.getType().getBaseType(0U));
    } else if (use.getOpCode() == OpCode::kCompositeExtract) {
      // Recursively check uses of the extract op
      const Op& componentOp = m_builder->getOpForOperand(use, 1U);

      if (!bSparseFeedback || componentOp.getOperand(0U).as<uint32t>() == 1U) {
        const BasicType Combined = combineTypes(resolvedType, determineAccessTypeForLoad(use));
        resolvedType             = BasicType(Combined.getBaseType(), ProvidedType.getVectorSize());
      }
    } else {
      // Something consumes the unknown value directly
      resolvedType = combineTypes(resolvedType, ProvidedType);
    }
  }

  return resolvedType.isVoidType() ? ProvidedType : resolvedType;
}

auto PropagateResourceTypesPass::determineAccessTypeForStore(const Op& op) const -> BasicType {
  // All store ops we care about here have their value type as the third operand.
  // If the value type is a consume op, use the type of the source operand.
  const Op* pValue = &m_builder->getOpForOperand(op, 2U);
  assert(pValue->getType().isBasicType());

  const BasicType ValueType = pValue->getType().getBaseType(0U);

  if (pValue->getOpCode() == OpCode::kCompositeConstruct) {
    pValue = &m_builder->getOpForOperand(*pValue, 0U);
  }

  if (pValue->getOpCode() == OpCode::kConsumeAs) {
    const Op& srcOp = m_builder->getOpForOperand(*pValue, 0U);
    return BasicType(srcOp.getType().getBaseType(0U).getBaseType(), ValueType.getVectorSize());
  }

  return ValueType;
}

auto PropagateResourceTypesPass::determineAccessTypeForAtomic(const Op& op) const -> BasicType {
  // For atomics, the return value may be null in which case we need to check
  // an operand type. All atomic ops we support here have two operands before
  // the atomic inputs.
  assert(!op.getType().isVoidType() || op.getFirstLiteralOperandIndex() > 2U);

  const Type& type =
    op.getType().isVoidType() ? m_builder->getOpForOperand(op, 2U).getType() : op.getType();
  assert(type.isBasicType());

  return type.getBaseType(0U);
}

auto PropagateResourceTypesPass::canRemoveTrivialArrays(const Op& op) const -> bool {
  // Check whether all indices into an array dimension with a size of
  // 1 are constant zero. In that case, we can remove the dimension.
  const uint32t Dimensions = op.getType().getArrayDimensions();
  uint32t       trivial    = 0U;

  while (trivial < Dimensions && op.getType().getArraySize(Dimensions - trivial - 1U) == 1U) {
    trivial++;
  }

  if (trivial == 0U) {
    return false;
  }

  return dakt::ranges::all_of(m_builder->getUses(op.getDef()), [&](const Op& use) -> bool {
    return getAccess(use.getOpCode())
           == Access::kNone
           || isZeroIndex(m_builder->getOpForOperand(use, 1U), trivial);
  });
}

auto PropagateResourceTypesPass::isZeroIndex(const Op& indexOp, uint32t components) const -> bool {
  if (!indexOp.isConstant() && indexOp.getOpCode() != OpCode::kCompositeConstruct) {
    return false;
  }

  for (uint32t i = 0U; i < components; i++) {
    // Reading past the end of a constant gives zero
    if (indexOp.isConstant() ? indexOp.getOperand(i).as<uint32t>() != 0U
                             : extractConstantFromAddress(indexOp.getDef(), i) != 0U) {
      return false;
    }
  }

  return true;
}

void PropagateResourceTypesPass::rewriteDeclaration(SsaDef def, const RewriteInfo& info) {
  rewriteAccessOps(def, info);

  const Op& op = m_builder->getOp(def);

  if (op.isConstant()) {
    rewriteConstant(op, info);
  } else {
    m_builder->setOpType(def, info.newType);
  }
}

void PropagateResourceTypesPass::rewriteConstant(const Op& op, const RewriteInfo& info) {
  // For constants, each incoming dword corresponds to one constant
  // operand. Simply copy or convert operands and replace the op.
  Op         constant(OpCode::kConstant, info.newType);

  const auto ScalarCount        = static_cast<uint32t>(info.elements.size());
  uint32t    flattenedArraySize = 1U;

  for (uint32t i = 0U; i < info.newOuterArrayDims; i++) {
    flattenedArraySize *= info.newType.getArraySize(i);
  }

  for (uint32t i = 0U; i < flattenedArraySize * ScalarCount; i++) {
    const ElementInfo& element = info.elements[i % ScalarCount];

    if (!element.isUsed()) {
      continue;
    }

    const ScalarType SrcType = op.getType().resolveFlattenedType(i);
    Operand          operand = op.getOperand(i);

    if (SrcType != element.resolvedType) {
      operand = consumeConstant(Op(OpCode::kConstant, Type(SrcType)).addOperand(operand),
                                BasicType(element.resolvedType))
                  .getOperand(0U);
    }

    constant.addOperand(operand);
  }

  const SsaDef Constant = m_builder->add(dakt::move(constant));
  m_builder->rewriteDef(op.getDef(), Constant);
}

void PropagateResourceTypesPass::rewriteAccessOps(SsaDef def, const RewriteInfo& info) {
  DefList uses;
  m_builder->getUses(def, uses);

  for (const SsaDef Use : uses) {
    switch (getAccess(m_builder->getOp(Use).getOpCode())) {
      case Access::kLoad      : rewriteLoad(Use, info); break;
      case Access::kStore     : rewriteStore(Use, info); break;
      case Access::kAtomic    : rewriteAtomic(Use, info); break;
      case Access::kDescriptor: rewriteAccessOps(Use, info); break;
      case Access::kNone      : break;
    }
  }
}

void PropagateResourceTypesPass::rewriteLoad(SsaDef def, const RewriteInfo& info) {
  m_builder->setCursor(def);

  Op         loadOp             = m_builder->getOp(def);
  const auto Address            = loadOp.getOperand(1U).as<SsaDef>();

  // Determine load type. For sparse feedback, we need to keep the
  // struct intact and only change the actual data element.
  const bool    bSparseFeedback = loadOp.getFlags().test(OpFlag::kSparseFeedback);
  const uint32t VectorSize =
    loadOp.getType().getBaseType(bSparseFeedback ? 1U : 0U).getVectorSize();

  Type remappedType;

  if (bSparseFeedback) {
    remappedType.addStructMember(loadOp.getType().getBaseType(0U));
  }

  remappedType.addStructMember(getMappedType(info, Address), VectorSize);

  // Rewrite load address and insert as a new load op
  loadOp.setType(dakt::move(remappedType));
  loadOp.setOperand(1U, rewriteAddress(info, Address, VectorSize));

  const SsaDef Load = m_builder->add(dakt::move(loadOp));

  // Insert scalarized conversion back to unknown since that is
  // what uses of this instruction are going to expect.
  m_builder->rewriteDef(def, rewriteValue(Load, ScalarType::kUnknown));
}

void PropagateResourceTypesPass::rewriteStore(SsaDef def, const RewriteInfo& info) {
  m_builder->setCursor(m_builder->getPrev(def));

  // Insert scalarized conversion from Unknown to the new type,
  // and rewrite store op with the address and value rewritten
  Op           storeOp = m_builder->getOp(def);
  const auto   Address = storeOp.getOperand(1U).as<SsaDef>();
  const SsaDef Value =
    rewriteValue(storeOp.getOperand(2U).as<SsaDef>(), getMappedType(info, Address));
  const uint32t VectorSize = m_builder->getOp(Value).getType().getBaseType(0U).getVectorSize();

  storeOp.setOperand(1U, rewriteAddress(info, Address, VectorSize));
  storeOp.setOperand(2U, Value);

  m_builder->rewriteOp(def, dakt::move(storeOp));
}

void PropagateResourceTypesPass::rewriteAtomic(SsaDef def, const RewriteInfo& info) {
  m_builder->setCursor(m_builder->getPrev(def));

  // We only need to rewrite the address here since the atomic type
  // must already match the scalar type at the given address.
  Op atomicOp = m_builder->getOp(def);
  atomicOp.setOperand(1U, rewriteAddress(info, atomicOp.getOperand(1U).as<SsaDef>(), 1U));

  m_builder->rewriteOp(def, dakt::move(atomicOp));
}

auto PropagateResourceTypesPass::rewriteAddress(const RewriteInfo& info,
                                                SsaDef             address,
                                                uint32t            accessVectorSize) -> SsaDef {
  // Addresses are compatible in the dynamically indexed case
  if (info.isDynamicallyIndexed && !info.isFlattened) {
    return address;
  }

  // Copy the innermost array indices still included in the destination type
  assert(info.newOuterArrayDims <= info.oldOuterArrayDims);
  Op newOp(OpCode::kCompositeConstruct);

  for (uint32t i = info.oldOuterArrayDims - info.newOuterArrayDims; i < info.oldOuterArrayDims;
       i++) {
    newOp.addOperand(extractIndexFromAddress(address, i));
  }

  addInnerIndices(info, address, accessVectorSize, newOp);

  // If there are no indices, the addressed object is scalar or at least a
  // basic type that can be used directly, and the null operand is returned.
  if (newOp.getOperandCount() <= 1U) {
    return newOp.getOperand(0U).as<SsaDef>();
  }

  newOp.setType(Type(ScalarType::kU32, newOp.getOperandCount()));
  return m_builder->add(dakt::move(newOp));
}

void PropagateResourceTypesPass::addInnerIndices(const RewriteInfo& info,
                                                 SsaDef             address,
                                                 uint32t            accessVectorSize,
                                                 Op&                op) {
  if (info.isFlattened) {
    // If flattened, scale and offset the innermost array index
    assert(op.getOperandCount() != 0U && info.flattenedScalarCount != 0U);

    const Type    IndexType(ScalarType::kU32);
    const uint32t Last = op.getOperandCount() - 1U;
    auto          base = op.getOperand(Last).as<SsaDef>();

    if (info.flattenedScalarCount > 1U) {
      base = m_builder->add(
        Op::makeIMul(IndexType, base, m_builder->makeConstant(info.flattenedScalarCount)));
    }

    const SsaDef Offset = computeFlattenedScalarIndex(info, address);
    op.setOperand(Last, m_builder->add(Op::makeIAdd(IndexType, base, Offset)));
    return;
  }

  Type              newType = info.getNewInnerType();
  const ElementInfo Element = lookupElement(info, address);

  if (Element.memberIndex >= 0) {
    const auto MemberIndex = static_cast<uint32t>(Element.memberIndex);
    op.addOperand(m_builder->makeConstant(MemberIndex));
    newType = newType.getSubType(MemberIndex);
  }

  const bool bFullVectorAccess = Element.componentIndex
                                 == 0
                                 && accessVectorSize
                                 > 1U
                                 && newType.isBasicType()
                                 && newType.getBaseType(0U).getVectorSize()
                                 == accessVectorSize;

  if (Element.componentIndex >= 0 && !bFullVectorAccess) {
    op.addOperand(m_builder->makeConstant(static_cast<uint32t>(Element.componentIndex)));
  }
}

auto PropagateResourceTypesPass::rewriteValue(SsaDef value, ScalarType type) -> SsaDef {
  const Op&   valueOp   = m_builder->getOp(value);
  const Type& valueType = valueOp.getType();

  if (valueOp.getFlags().test(OpFlag::kSparseFeedback)) {
    // Things get extra annoying if the source op is a sparse feedback load
    // since we need to extract the actual data value first, convert it, and
    // then put the sparse feedback struct back together.
    assert(valueType.isStructType());

    const SsaDef Feedback = m_builder->add(
      Op::makeCompositeExtract(valueType.getSubType(0U), value, m_builder->makeConstant(0U)));
    const SsaDef Data = m_builder->add(
      Op::makeCompositeExtract(valueType.getSubType(1U), value, m_builder->makeConstant(1U)));
    const SsaDef NewData = rewriteValue(Data, type);

    Type         resultType;
    resultType.addStructMember(m_builder->getOp(Feedback).getType().getBaseType(0U));
    resultType.addStructMember(m_builder->getOp(NewData).getType().getBaseType(0U));

    return m_builder->add(Op::makeCompositeConstruct(resultType, Feedback, NewData));
  }

  assert(valueType.isBasicType());

  // Convert scalar as-is
  if (!valueType.isVectorType()) {
    return m_builder->add(Op::makeConsumeAs(Type(type), value));
  }

  // Scalarize conversions manually to avoid having to run scalarization again
  const BasicType SrcType = valueType.getBaseType(0U);
  Op              composite(OpCode::kCompositeConstruct, Type(type, SrcType.getVectorSize()));

  for (uint32t i = 0U; i < SrcType.getVectorSize(); i++) {
    const SsaDef Scalar = m_builder->add(
      Op::makeCompositeExtract(Type(SrcType.getBaseType()), value, m_builder->makeConstant(i)));
    composite.addOperand(m_builder->add(Op::makeConsumeAs(Type(type), Scalar)));
  }

  return m_builder->add(dakt::move(composite));
}

auto PropagateResourceTypesPass::computeFlattenedScalarIndex(const RewriteInfo& info,
                                                             SsaDef             address) -> SsaDef {
  // Might have finished traversing the type already if it's a scalar
  // or vector that essentially has already been flattened
  const BasicType AddressType = m_builder->getOp(address).getType().getBaseType(0U);

  if (AddressType.getVectorSize() == info.oldOuterArrayDims) {
    return m_builder->makeConstant(0U);
  }

  if (info.isDynamicallyIndexed) {
    return computeDynamicScalarIndex(info, address);
  }

  // We know that the flattened index must be using a scalar array
  const ElementInfo Element = lookupElement(info, address);
  assert(Element.memberIndex >= 0 && Element.componentIndex < 0);

  const auto MemberIndex = static_cast<uint32t>(Element.memberIndex);
  assert(MemberIndex < info.flattenedScalarCount);

  return m_builder->makeConstant(MemberIndex);
}

auto PropagateResourceTypesPass::computeDynamicScalarIndex(const RewriteInfo& info, SsaDef address)
  -> SsaDef {
  const Type    IndexType(ScalarType::kU32);
  const uint32t AddressSize = m_builder->getOp(address).getType().getBaseType(0U).getVectorSize();

  uint32t       component   = info.oldOuterArrayDims;
  Type          oldType     = info.getOldInnerType();
  SsaDef        index;

  if (oldType.isArrayType() && component < AddressSize) {
    // Work out array index and scale by vector component count
    index   = extractIndexFromAddress(address, component++);

    oldType = oldType.getSubType(0U);
    assert(oldType.isBasicType());

    const uint32t ComponentCount = oldType.getBaseType(0U).getVectorSize();

    if (ComponentCount > 1U) {
      index =
        m_builder->add(Op::makeIMul(IndexType, index, m_builder->makeConstant(ComponentCount)));
    }
  }

  if (oldType.isVectorType() && component < AddressSize) {
    // Bias index by vector component index
    const SsaDef Component = extractIndexFromAddress(address, component++);
    index = index ? m_builder->add(Op::makeIAdd(IndexType, index, Component)) : Component;
  }

  // We must have fully traversed the address vector by now
  assert(index && AddressSize == component);
  return index;
}

void PropagateResourceTypesPass::rewritePartialVectorLoadsForDescriptor(const Type& type,
                                                                        SsaDef      def) {
  DefList uses;
  m_builder->getUses(def, uses);

  for (const SsaDef Use : uses) {
    if (m_builder->getOp(Use).getOpCode() == OpCode::kBufferLoad) {
      rewritePartialVectorLoad(type, Use);
    }
  }
}

void PropagateResourceTypesPass::rewritePartialVectorLoad(const Type& type, SsaDef def) {
  // Sparse feedback is being obnoxious *again* so figure out the
  // actual type of the load first.
  Op         loadOp          = m_builder->getOp(def);
  const Type OriginalType    = loadOp.getType();
  const bool bSparseFeedback = loadOp.getFlags().test(OpFlag::kSparseFeedback);
  const Type LoadType        = bSparseFeedback ? OriginalType.getSubType(1U) : OriginalType;
  assert(LoadType.isBasicType());

  const Op&       addressOp  = m_builder->getOpForOperand(loadOp, 1U);
  const BasicType VectorType = findPartiallyLoadedVector(type, LoadType, addressOp);

  if (VectorType.isVoidType()) {
    return;
  }

  const auto FirstComponent = extractConstantFromAddress(
    addressOp.getDef(), addressOp.getType().getBaseType(0U).getVectorSize() - 1U);

  if (!FirstComponent) {
    assert(false);
    return;
  }

  loadOp.setOperand(1U, removeLastIndex(def, addressOp.getDef()));

  // If necessary, wrap the whole thing in a sparse feedback struct
  const ScalarType Scalar = LoadType.getBaseType(0U).getBaseType();
  Type             newType;

  if (bSparseFeedback) {
    newType.addStructMember(ScalarType::kU32);
  }

  newType.addStructMember(Scalar, VectorType.getVectorSize());
  loadOp.setType(dakt::move(newType));
  loadOp.setOperand(loadOp.getFirstLiteralOperandIndex(), byteSize(Scalar));

  const SsaDef Load = m_builder->addBefore(def, dakt::move(loadOp));

  // Extract requested components only
  Op swizzleOp(OpCode::kCompositeConstruct, LoadType);

  for (uint32t i = 0U; i < LoadType.getBaseType(0U).getVectorSize(); i++) {
    const SsaDef Index = bSparseFeedback ? m_builder->makeConstant(1U, *FirstComponent + i)
                                         : m_builder->makeConstant(*FirstComponent + i);
    swizzleOp.addOperand(
      m_builder->addBefore(def, Op::makeCompositeExtract(Type(Scalar), Load, Index)));
  }

  // If we have sparse feedback, rebuild the feedback struct
  if (bSparseFeedback) {
    const SsaDef Feedback = m_builder->addBefore(
      def, Op::makeCompositeExtract(Type(ScalarType::kU32), Load, m_builder->makeConstant(0U)));
    const SsaDef Data = m_builder->addBefore(def, dakt::move(swizzleOp));

    swizzleOp         = Op::makeCompositeConstruct(OriginalType, Feedback, Data);
  }

  // Replace load op with the composite op
  m_builder->rewriteOp(def, dakt::move(swizzleOp));
}

auto PropagateResourceTypesPass::findPartiallyLoadedVector(const Type& type,
                                                           const Type& loadType,
                                                           const Op& addressOp) const -> BasicType {
  assert(addressOp.getType().isBasicType());

  const uint32t AddressSize     = addressOp.getType().getBaseType(0U).getVectorSize();
  const uint32t ArrayDimensions = type.getArrayDimensions();

  // Scalar loads are unconditionally fine. Explicitly allow
  // the case where we load a vector from a scalar array.
  if (loadType.isScalarType() || AddressSize <= ArrayDimensions) {
    return {};
  }

  // Traverse structure until the second to last level. If that is a
  // vector that's being indexed into, we need to rewrite the load.
  Type resourceType = traverseType(type, ArrayDimensions);
  assert(!resourceType.isScalarType());

  for (uint32t i = ArrayDimensions; i + 1U < AddressSize; i++) {
    const auto Index = extractConstantFromAddress(addressOp.getDef(), i);

    if (!Index) {
      assert(false);
      return {};
    }

    resourceType = resourceType.getSubType(*Index);
  }

  return resourceType.isVectorType() ? resourceType.getBaseType(0U) : BasicType();
}

auto PropagateResourceTypesPass::removeLastIndex(SsaDef ref, SsaDef address) -> SsaDef {
  const uint32t Count = m_builder->getOp(address).getType().getBaseType(0U).getVectorSize() - 1U;
  Op            newAddressOp(OpCode::kCompositeConstruct, Type(ScalarType::kU32, Count));

  for (uint32t i = 0U; i < Count; i++) {
    newAddressOp.addOperand(extractIndexFromAddress(address, i));
  }

  // The operand is null if there are no indices left
  return Count > 1U ? m_builder->addBefore(ref, dakt::move(newAddressOp))
                    : newAddressOp.getOperand(0U).as<SsaDef>();
}

auto PropagateResourceTypesPass::getMappedType(const RewriteInfo& info, SsaDef address) const
  -> ScalarType {
  if (info.isDynamicallyIndexed || info.isFlattened) {
    return info.newType.getBaseType(0U).getBaseType();
  }

  return lookupElement(info, address).resolvedType;
}

auto PropagateResourceTypesPass::lookupElement(const RewriteInfo& info, SsaDef address) const
  -> ElementInfo {
  const auto Index = computeDwordIndex(info.getOldInnerType(), address, info.oldOuterArrayDims);

  if (!Index || *Index >= info.elements.size()) {
    assert(false);
    return {};
  }

  return info.elements[*Index];
}

auto PropagateResourceTypesPass::computeDwordIndex(Type    type,
                                                   SsaDef  address,
                                                   uint32t firstComponent) const
  -> dakt::optional<uint32t> {
  const BasicType AddressType = m_builder->getOp(address).getType().getBaseType(0U);
  uint32t         byteOffset  = 0U;

  // Traverse address vector and nope out if we encounter a non-constant index
  for (uint32t i = firstComponent; i < AddressType.getVectorSize(); i++) {
    const auto Index = extractConstantFromAddress(address, i);

    if (!Index) {
      return dakt::nullopt;
    }

    byteOffset += type.byteOffset(*Index);
    type        = type.getSubType(*Index);
  }

  return byteOffset / kDwordSize;
}

auto PropagateResourceTypesPass::extractConstantFromAddress(SsaDef address, uint32t component) const
  -> dakt::optional<uint32t> {
  const Op& addressOp = m_builder->getOp(address);

  if (component >= addressOp.getOperandCount()) {
    return dakt::nullopt;
  }

  if (addressOp.isConstant()) {
    return addressOp.getOperand(component).as<uint32t>();
  }

  if (addressOp.getOpCode() == OpCode::kCompositeConstruct) {
    const Op& constant = m_builder->getOpForOperand(addressOp, component);

    if (constant.isConstant()) {
      return constant.getOperand(0U).as<uint32t>();
    }
  }

  return dakt::nullopt;
}

auto PropagateResourceTypesPass::extractIndexFromAddress(SsaDef address, uint32t component)
  -> SsaDef {
  const Op& addressOp = m_builder->getOp(address);

  assert(addressOp.getType().isBasicType()
         && component
         < addressOp.getType().getBaseType(0U).getVectorSize());

  if (addressOp.getType().isScalarType()) {
    return address;
  }

  if (addressOp.isConstant()) {
    return m_builder->makeConstant(addressOp.getOperand(component).as<uint32t>());
  }

  if (addressOp.getOpCode() == OpCode::kCompositeConstruct) {
    return addressOp.getOperand(component).as<SsaDef>();
  }

  const Type IndexType(addressOp.getType().getBaseType(0U).getBaseType());
  return m_builder->add(
    Op::makeCompositeExtract(IndexType, address, m_builder->makeConstant(component)));
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
