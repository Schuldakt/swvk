/// @file shader_builtin.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Builds the shaders of built-in operations from shader IR
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cassert>
#include <fstream>
#include <ios>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/disasm.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/cse.hxx>
#include <dxbc-spirv/ir/passes/remove_unused.hxx>
#include <dxbc-spirv/ir/passes/scalarize.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/spirv/builder.hxx>
#include <dxbc-spirv/spirv/mapping.hxx>
#include <log/log.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_builtin.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace ir    = dxbc_spv::ir;
namespace spirv = dxbc_spv::spirv;

namespace {

/// Largest number of components of a vector
constexpr uint32t kMaxVectorSize = 4U;

/// @returns The entry point, or a null definition if there is none
auto findEntryPoint(const ir::Builder& builder) -> ir::SsaDef {
  for (const ir::Op& op : builder.getDeclarations()) {
    if (op.getOpCode() == ir::OpCode::kEntryPoint) {
      return op.getDef();
    }
  }

  return {};
}

/// @returns Stage of an entry point
auto stageOf(const ir::Op& entryPoint) -> ir::ShaderStage {
  return entryPoint.getOperand(1U).as<ir::ShaderStage>();
}

/// @returns Type of a scalar or vector value
auto basicTypeOf(const ir::Builder& builder, ir::SsaDef def) -> ir::BasicType {
  return builder.getOp(def).getType().getBaseType(0U);
}

/// @brief Reads one component of a vector
auto extractComponent(ir::Builder& builder, ir::SsaDef vector, uint32t index) -> ir::SsaDef {
  const ir::ScalarType Type  = basicTypeOf(builder, vector).getBaseType();
  const ir::SsaDef     Index = builder.makeConstant(index);
  return builder.add(ir::Op::makeCompositeExtract(ir::Type(Type), vector, Index));
}

/// @brief Names a resource declaration and loads its only descriptor
auto loadDescriptor(ir::Builder&      builder,
                    ir::SsaDef        resource,
                    dakt::string_view name,
                    ir::ScalarType    descriptorType) -> ir::SsaDef {
  builder.add(ir::Op::makeDebugName(resource, name));

  const ir::SsaDef Index = builder.makeConstant(0U);
  return builder.add(ir::Op::makeDescriptorLoad(ir::Type(descriptorType), resource, Index));
}

auto declareSrv(ir::Builder&      builder,
                const ir::Type&   type,
                uint32t           binding,
                ir::ResourceKind  kind,
                dakt::string_view name) -> ir::SsaDef {
  const ir::SsaDef Entry = findEntryPoint(builder);
  assert(Entry);

  const ir::SsaDef Resource = builder.add(ir::Op::makeDclSrv(type, Entry, 0U, binding, 1U, kind));
  return loadDescriptor(builder, Resource, name, ir::ScalarType::kSrv);
}

auto declareUav(ir::Builder&      builder,
                const ir::Type&   type,
                uint32t           binding,
                ir::ResourceKind  kind,
                dakt::string_view name) -> ir::SsaDef {
  const ir::SsaDef Entry = findEntryPoint(builder);
  assert(Entry);

  const ir::SsaDef Resource =
    builder.add(ir::Op::makeDclUav(type, Entry, 0U, binding, 1U, kind, ir::UavFlag::kWriteOnly));
  return loadDescriptor(builder, Resource, name, ir::ScalarType::kUav);
}

/// @brief Loads a variable one component at a time
auto splitLoad(ir::Builder& builder, ir::OpCode opCode, ir::SsaDef def) -> ir::SsaDef {
  const ir::BasicType Type = basicTypeOf(builder, def);

  if (!Type.isVector()) {
    return builder.add(ir::Op(opCode, ir::Type(Type)).addOperands(def, ir::SsaDef()));
  }

  ir::Op compositeOp(ir::OpCode::kCompositeConstruct, ir::Type(Type));

  for (uint32t i = 0U; i < Type.getVectorSize(); i++) {
    const ir::SsaDef Index = builder.makeConstant(i);
    compositeOp.addOperand(
      builder.add(ir::Op(opCode, ir::Type(Type.getBaseType())).addOperands(def, Index)));
  }

  return builder.add(dakt::move(compositeOp));
}

/// @brief Stores to an output variable one component at a time
void splitStore(ir::Builder& builder, ir::SsaDef var, ir::SsaDef value) {
  const ir::BasicType Type = basicTypeOf(builder, var);
  assert(Type == basicTypeOf(builder, value));

  if (!Type.isVector()) {
    builder.add(ir::Op::makeOutputStore(var, ir::SsaDef(), value));
    return;
  }

  for (uint32t i = 0U; i < Type.getVectorSize(); i++) {
    const ir::SsaDef Index  = builder.makeConstant(i);
    const ir::SsaDef Scalar = extractComponent(builder, value, i);
    builder.add(ir::Op::makeOutputStore(var, Index, Scalar));
  }
}

/// @brief Creates a constant that has the same value in all components
auto makeConstantVector(ir::Builder& builder, float value, ir::BasicType type) -> ir::SsaDef {
  // The scalar remains in the shader until unused instructions are removed
  const ir::SsaDef Scalar = builder.makeConstant(value);
  assert(type.getBaseType() == ir::ScalarType::kF32);

  ir::Op            vector(ir::OpCode::kConstant, ir::Type(type));
  const ir::Operand Component = builder.getOp(Scalar).getOperand(0U);

  for (uint32t i = 0U; i < type.getVectorSize(); i++) {
    vector.addOperand(Component);
  }

  return builder.add(dakt::move(vector));
}

} // namespace

auto SwvkBuiltInResourceMapping::mapDescriptor(ir::ScalarType type,
                                               uint32t /*regSpace*/,
                                               uint32t regIndex) -> spirv::DescriptorBinding {
  return {
   .set     = type == ir::ScalarType::kSampler ? 0U : m_set_index,
   .binding = regIndex,
  };
}

auto SwvkBuiltInResourceMapping::mapPushData(ir::ShaderStageMask /*stages*/) -> uint32t {
  return 0U;
}

auto SwvkBuiltInShader::buildComputeShader(ir::Builder& builder, VkExtent3D groupSize) const
  -> SwvkBuiltInComputeShader {
  constexpr ir::BasicType kScalar(ir::ScalarType::kU32);
  constexpr ir::BasicType kVector(ir::ScalarType::kU32, 3U);

  const ir::SsaDef        EntryPoint = declareEntryPoint(builder, ir::ShaderStage::kCompute);

  builder.add(
    ir::Op::makeSetCsWorkgroupSize(EntryPoint, groupSize.width, groupSize.height, groupSize.depth));

  // Evaluated in order, like everything in a braced initializer
  return {
   .globalId   = declareBuiltInInput(builder, kVector, ir::BuiltIn::kGlobalThreadId),
   .groupId    = declareBuiltInInput(builder, kVector, ir::BuiltIn::kWorkgroupId),
   .localId    = declareBuiltInInput(builder, kVector, ir::BuiltIn::kLocalThreadId),
   .localIndex = declareBuiltInInput(builder, kScalar, ir::BuiltIn::kLocalThreadIndex),
  };
}

auto SwvkBuiltInShader::buildPixelShader(ir::Builder& builder) const -> SwvkBuiltInPixelShader {
  declareEntryPoint(builder, ir::ShaderStage::kPixel);

  return {
   .sampleId =
     declareBuiltInInput(builder, ir::BasicType(ir::ScalarType::kU32), ir::BuiltIn::kSampleId),
  };
}

auto SwvkBuiltInShader::buildFullscreenVertexShader(ir::Builder& builder) const
  -> SwvkBuiltInVertexShader {
  // Size of clip space, and of the triangle in units of the viewport
  constexpr float         kSize = 2.0F;
  constexpr ir::BasicType kU32(ir::ScalarType::kU32);

  const ir::Type          Uint(kU32);
  const ir::Type          Float(ir::ScalarType::kF32);

  declareEntryPoint(builder, ir::ShaderStage::kVertex);

  const ir::SsaDef VertexIndex   = declareBuiltInInput(builder, kU32, ir::BuiltIn::kVertexId);
  const ir::SsaDef InstanceIndex = declareBuiltInInput(builder, kU32, ir::BuiltIn::kInstanceId);

  // The coordinates of the three vertices are (0, 0), (0, 2) and (2, 0)
  ir::SsaDef coordX = builder.add(ir::Op::makeIAnd(Uint, VertexIndex, builder.makeConstant(2U)));
  ir::SsaDef coordY = builder.add(ir::Op::makeIAnd(Uint, VertexIndex, builder.makeConstant(1U)));

  coordX            = builder.add(ir::Op::makeConvertItoF(Float, coordX));
  coordY            = builder.add(ir::Op::makeConvertItoF(Float, coordY));
  coordY            = builder.add(ir::Op::makeFMul(Float, coordY, builder.makeConstant(kSize)));

  // Clip space goes from -1 to 1. Here and in the sRGB function, instructions are added in the
  // order in which upstream's nested calls are evaluated on Windows, which is the last argument
  // first.
  const auto ToClipSpace = [&builder, &Float](ir::SsaDef coord) -> ir::SsaDef {
    const ir::SsaDef Offset = builder.makeConstant(-1.0F);
    const ir::SsaDef Scale  = builder.makeConstant(kSize);
    return builder.add(ir::Op::makeFMad(Float, coord, Scale, Offset));
  };

  const ir::SsaDef PositionW = builder.makeConstant(1.0F);
  const ir::SsaDef PositionZ = builder.makeConstant(0.0F);
  const ir::SsaDef PositionY = ToClipSpace(coordY);
  const ir::SsaDef PositionX = ToClipSpace(coordX);

  exportBuiltIn(builder,
                ir::BuiltIn::kPosition,
                builder.add(ir::Op::makeCompositeConstruct(
                  ir::Type(ir::ScalarType::kF32, 4U), PositionX, PositionY, PositionZ, PositionW)));

  return {
   .vertexIndex   = VertexIndex,
   .instanceIndex = InstanceIndex,
   .coord         = builder.add(
     ir::Op::makeCompositeConstruct(ir::Type(ir::ScalarType::kF32, 2U), coordX, coordY)),
  };
}

auto SwvkBuiltInShader::declareImageSrv(ir::Builder&          builder,
                                        uint32t               binding,
                                        dakt::string_view     name,
                                        VkImageViewType       viewType,
                                        VkFormat              viewFormat,
                                        VkImageAspectFlagBits viewAspect,
                                        VkSampleCountFlagBits samples) -> ir::SsaDef {
  return declareSrv(builder,
                    ir::Type(determineSampledType(viewFormat, viewAspect)),
                    binding,
                    determineResourceKind(viewType, samples),
                    name);
}

auto SwvkBuiltInShader::declareTexelBufferSrv(ir::Builder&      builder,
                                              uint32t           binding,
                                              dakt::string_view name,
                                              VkFormat          viewFormat) -> ir::SsaDef {
  return declareSrv(builder,
                    ir::Type(determineSampledType(viewFormat, VK_IMAGE_ASPECT_COLOR_BIT)),
                    binding,
                    ir::ResourceKind::kBufferTyped,
                    name);
}

auto SwvkBuiltInShader::declareBufferSrv(ir::Builder&      builder,
                                         uint32t           binding,
                                         dakt::string_view name,
                                         ir::BasicType     elementType) -> ir::SsaDef {
  return declareSrv(builder,
                    ir::Type(elementType).addArrayDimension(0U),
                    binding,
                    ir::ResourceKind::kBufferStructured,
                    name);
}

auto SwvkBuiltInShader::declareImageUav(ir::Builder&      builder,
                                        uint32t           binding,
                                        dakt::string_view name,
                                        VkImageViewType   viewType,
                                        VkFormat          viewFormat) -> ir::SsaDef {
  return declareUav(builder,
                    ir::Type(determineSampledType(viewFormat, VK_IMAGE_ASPECT_COLOR_BIT)),
                    binding,
                    determineResourceKind(viewType, VK_SAMPLE_COUNT_1_BIT),
                    name);
}

auto SwvkBuiltInShader::declareTexelBufferUav(ir::Builder&      builder,
                                              uint32t           binding,
                                              dakt::string_view name,
                                              VkFormat          viewFormat) -> ir::SsaDef {
  return declareUav(builder,
                    ir::Type(determineSampledType(viewFormat, VK_IMAGE_ASPECT_COLOR_BIT)),
                    binding,
                    ir::ResourceKind::kBufferTyped,
                    name);
}

auto SwvkBuiltInShader::declareBufferUav(ir::Builder&      builder,
                                         uint32t           binding,
                                         dakt::string_view name,
                                         ir::BasicType     elementType) -> ir::SsaDef {
  return declareUav(builder,
                    ir::Type(elementType).addArrayDimension(0U),
                    binding,
                    ir::ResourceKind::kBufferStructured,
                    name);
}

auto SwvkBuiltInShader::declareSampler(ir::Builder&      builder,
                                       uint32t           pushDataOffset,
                                       dakt::string_view name) -> ir::SsaDef {
  // Declare sampler index as regular push data
  const ir::SsaDef Index =
    declarePushData(builder, ir::BasicType(ir::ScalarType::kU32), pushDataOffset, name);

  // Declare the actual sampler heap as an unsized descriptor array, if we don't have one already
  ir::SsaDef samplerHeap;

  for (const ir::Op& op : builder.getDeclarations()) {
    if (op.getOpCode() == ir::OpCode::kDclSampler) {
      samplerHeap = op.getDef();
      break;
    }
  }

  if (!samplerHeap) {
    samplerHeap = builder.add(ir::Op::makeDclSampler(findEntryPoint(builder), 0U, 0U, 0U));
  }

  // Emit descriptor load using the loaded index
  return builder.add(
    ir::Op::makeDescriptorLoad(ir::Type(ir::ScalarType::kSampler), samplerHeap, Index));
}

auto SwvkBuiltInShader::declareInputTarget(ir::Builder&          builder,
                                           uint32t               binding,
                                           dakt::string_view     name,
                                           uint32t               attachment,
                                           VkFormat              format,
                                           VkSampleCountFlagBits samples) -> ir::SsaDef {
  const ir::SsaDef Entry = findEntryPoint(builder);
  assert(Entry);

  const ir::Type         Type(determineSampledType(format, VK_IMAGE_ASPECT_COLOR_BIT));
  const ir::ResourceKind Kind =
    samples > VK_SAMPLE_COUNT_1_BIT ? ir::ResourceKind::kImage2DMS : ir::ResourceKind::kImage2D;

  const ir::SsaDef Resource = builder.add(ir::Op::makeDclInputTarget(
    Type, Entry, 0U, binding, 1U, Kind, static_cast<int32t>(attachment)));
  return loadDescriptor(builder, Resource, name, ir::ScalarType::kInputTarget);
}

auto SwvkBuiltInShader::declarePushData(ir::Builder&      builder,
                                        ir::BasicType     type,
                                        uint32t           pushDataOffset,
                                        dakt::string_view name) -> ir::SsaDef {
  const ir::SsaDef Entry = findEntryPoint(builder);
  assert(Entry);

  ir::ShaderStageMask stages = ir::ShaderStage::kCompute;

  if (stageOf(builder.getOp(Entry)) != ir::ShaderStage::kCompute) {
    stages = ir::ShaderStage::kVertex | ir::ShaderStage::kPixel;
  }

  const ir::SsaDef PushVar =
    builder.add(ir::Op::makeDclPushData(ir::Type(type), Entry, pushDataOffset, stages));
  builder.add(ir::Op::makeDebugName(PushVar, name));

  return splitLoad(builder, ir::OpCode::kPushDataLoad, PushVar);
}

auto SwvkBuiltInShader::declareBuiltInInput(ir::Builder&           builder,
                                            ir::BasicType          type,
                                            ir::BuiltIn            builtIn,
                                            ir::InterpolationModes interpolation) -> ir::SsaDef {
  const ir::SsaDef Entry = findEntryPoint(builder);
  assert(Entry);

  ir::Op declaration = ir::Op::makeDclInputBuiltIn(ir::Type(type), Entry, builtIn);

  if (stageOf(builder.getOp(Entry)) == ir::ShaderStage::kPixel) {
    declaration.addOperand(type.isFloatType() ? interpolation : ir::InterpolationMode::kFlat);
  }

  const ir::SsaDef InputVar = builder.add(dakt::move(declaration));
  builder.add(ir::Op::makeDebugName(InputVar, str::format(builtIn)));

  return splitLoad(builder, ir::OpCode::kInputLoad, InputVar);
}

auto SwvkBuiltInShader::declareInput(ir::Builder&           builder,
                                     ir::BasicType          type,
                                     uint32t                location,
                                     dakt::string_view      name,
                                     ir::InterpolationModes interpolation) -> ir::SsaDef {
  const ir::SsaDef Entry = findEntryPoint(builder);
  assert(Entry);

  ir::Op declaration = ir::Op::makeDclInput(ir::Type(type), Entry, location, 0U);

  if (stageOf(builder.getOp(Entry)) == ir::ShaderStage::kPixel) {
    declaration.addOperand(type.isFloatType() ? interpolation : ir::InterpolationMode::kFlat);
  }

  const ir::SsaDef InputVar = builder.add(dakt::move(declaration));
  builder.add(ir::Op::makeDebugName(InputVar, name));

  return splitLoad(builder, ir::OpCode::kInputLoad, InputVar);
}

void SwvkBuiltInShader::exportBuiltIn(ir::Builder& builder, ir::BuiltIn builtIn, ir::SsaDef value) {
  const ir::SsaDef OutputVar = builder.add(
    ir::Op::makeDclOutputBuiltIn(builder.getOp(value).getType(), findEntryPoint(builder), builtIn));
  builder.add(ir::Op::makeDebugName(OutputVar, str::format(builtIn)));

  splitStore(builder, OutputVar, value);
}

void SwvkBuiltInShader::exportOutput(ir::Builder&      builder,
                                     uint32t           location,
                                     ir::SsaDef        value,
                                     dakt::string_view name) {
  const ir::SsaDef OutputVar = builder.add(
    ir::Op::makeDclOutput(builder.getOp(value).getType(), findEntryPoint(builder), location, 0U));
  builder.add(ir::Op::makeDebugName(OutputVar, name));

  splitStore(builder, OutputVar, value);
}

auto SwvkBuiltInShader::emitBoundCheck(ir::Builder& builder,
                                       ir::SsaDef   coord,
                                       ir::SsaDef   size,
                                       uint32t      dims) -> ir::SsaDef {
  const ir::Type      Bool(ir::ScalarType::kBool);

  const ir::BasicType CoordType = basicTypeOf(builder, coord);
  const ir::BasicType SizeType  = basicTypeOf(builder, size);

  assert(dims <= CoordType.getVectorSize());
  assert(dims <= SizeType.getVectorSize());

  ir::SsaDef cond;

  for (uint32t i = 0U; i < dims; i++) {
    const ir::SsaDef Coord    = CoordType.isVector() ? extractComponent(builder, coord, i) : coord;
    const ir::SsaDef Size     = SizeType.isVector() ? extractComponent(builder, size, i) : size;

    const ir::SsaDef InBounds = builder.add(ir::Op::makeULt(Bool, Coord, Size));
    cond = cond ? builder.add(ir::Op::makeBAnd(Bool, cond, InBounds)) : InBounds;
  }

  return cond;
}

auto SwvkBuiltInShader::emitConditionalBlock(ir::Builder& builder, ir::SsaDef cond) -> ir::SsaDef {
  // Build everything upside down since it's easier that way
  const ir::SsaDef MergeBlock  = builder.add(ir::Op::makeLabel());
  const ir::SsaDef MergeBranch = builder.addBefore(MergeBlock, ir::Op::makeBranch(MergeBlock));

  const ir::SsaDef CondBlock   = builder.addBefore(MergeBranch, ir::Op::makeLabel());
  const ir::SsaDef CondBranch =
    builder.addBefore(CondBlock, ir::Op::makeBranchConditional(cond, CondBlock, MergeBlock));

  // Find current label to rewrite it as a structured selection
  const ir::SsaDef CurrBlock = ir::findContainingBlock(builder, CondBranch);
  builder.rewriteOp(CurrBlock, ir::Op::makeLabelSelection(MergeBlock));

  builder.setCursor(CondBlock);
  return MergeBlock;
}

auto SwvkBuiltInShader::emitExtractVector(ir::Builder& builder,
                                          ir::SsaDef   vector,
                                          uint32t      first,
                                          uint32t      count) -> ir::SsaDef {
  const ir::BasicType VectorType = basicTypeOf(builder, vector);
  assert(first + count <= VectorType.getVectorSize());

  if (count == VectorType.getVectorSize()) {
    return vector;
  }

  if (count == 1U) {
    return extractComponent(builder, vector, first);
  }

  ir::Op compositeOp(ir::OpCode::kCompositeConstruct, ir::Type(VectorType.getBaseType(), count));

  for (uint32t i = first; i < first + count; i++) {
    compositeOp.addOperand(extractComponent(builder, vector, i));
  }

  return builder.add(dakt::move(compositeOp));
}

auto SwvkBuiltInShader::emitConcatVector(ir::Builder& builder, ir::SsaDef a, ir::SsaDef b)
  -> ir::SsaDef {
  const ir::BasicType TypeA = basicTypeOf(builder, a);
  const uint32t       Size  = TypeA.getVectorSize() + basicTypeOf(builder, b).getVectorSize();
  assert(Size <= kMaxVectorSize);

  ir::Op compositeOp(ir::OpCode::kCompositeConstruct, ir::Type(TypeA.getBaseType(), Size));

  for (const ir::SsaDef Def : dakt::array<ir::SsaDef, 2U>{a, b}) {
    const ir::BasicType Type = basicTypeOf(builder, Def);

    if (!Type.isVector()) {
      compositeOp.addOperand(Def);
      continue;
    }

    for (uint32t i = 0U; i < Type.getVectorSize(); i++) {
      compositeOp.addOperand(extractComponent(builder, Def, i));
    }
  }

  return builder.add(dakt::move(compositeOp));
}

auto SwvkBuiltInShader::emitReplicateScalar(ir::Builder&  builder,
                                            ir::BasicType type,
                                            ir::SsaDef    value) -> ir::SsaDef {
  if (type.isScalar()) {
    return value;
  }

  ir::Op compositeOp(ir::OpCode::kCompositeConstruct, ir::Type(type));

  for (uint32t i = 0U; i < type.getVectorSize(); i++) {
    compositeOp.addOperand(value);
  }

  return builder.add(dakt::move(compositeOp));
}

auto SwvkBuiltInShader::emitFormatVector(ir::Builder& builder, VkFormat format, ir::SsaDef vector)
  -> ir::SsaDef {
  const SwvkFormatInfo* pFormatInfo = lookupFormatInfo(format);
  assert(pFormatInfo != nullptr);

  if ((pFormatInfo->aspectMask & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0U) {
    return emitExtractVector(builder, vector, 0U, 1U);
  }

  const ir::BasicType Type = basicTypeOf(builder, vector);

  ir::Op compositeOp(ir::OpCode::kCompositeConstruct, ir::Type(Type.getBaseType(), kMaxVectorSize));

  for (uint32t i = 0U; i < kMaxVectorSize; i++) {
    if (i < Type.getVectorSize() && (pFormatInfo->componentMask & (1U << i)) != 0U) {
      compositeOp.addOperand(emitExtractVector(builder, vector, i, 1U));
    } else {
      compositeOp.addOperand(builder.makeConstantZero(ir::Type(Type.getBaseType())));
    }
  }

  return builder.add(dakt::move(compositeOp));
}

auto SwvkBuiltInShader::buildLinearToSrgbFn(ir::Builder& builder, const ir::Type& type)
  -> ir::SsaDef {
  // The two parts of the sRGB transfer function
  constexpr float kLinearLimit = 0.0031308F;
  constexpr float kLinearScale = 12.92F;
  constexpr float kPowExponent = 5.0F / 12.0F;
  constexpr float kPowScale    = 1.055F;
  constexpr float kPowOffset   = -0.055F;

  assert(type.isBasicType());
  const ir::BasicType VectorType = type.getBaseType(0U);

  // Declare input parameter and the actual function
  const ir::SsaDef Param         = builder.add(ir::Op::makeDclParam(type));
  builder.add(ir::Op::makeDebugName(Param, "lin"));

  const auto Code = builder.getCode();
  assert(Code.begin() != Code.end());

  const ir::SsaDef Function =
    builder.addBefore(Code.begin()->getDef(), ir::Op::makeFunction(type).addOperand(Param));
  builder.add(ir::Op::makeDebugName(Function, str::format("linear_to_srgb_", VectorType)));

  const ir::SsaDef Cursor = builder.setCursor(Function);
  builder.add(ir::Op::makeLabel());

  // Extract color and alpha from given parameters
  ir::SsaDef color = builder.add(ir::Op::makeParamLoad(type, Function, Param));
  ir::SsaDef alpha;

  if (VectorType.getVectorSize() > 3U) {
    alpha = emitExtractVector(builder, color, 3U, 1U);
    color = emitExtractVector(builder, color, 0U, 3U);
  }

  const ir::BasicType Basic = basicTypeOf(builder, color);
  const ir::Type      ColorType(Basic);
  const ir::Type      CondType(ir::ScalarType::kBool, Basic.getVectorSize());

  const ir::SsaDef    Limit    = makeConstantVector(builder, kLinearLimit, Basic);
  const ir::SsaDef    IsLow    = builder.add(ir::Op::makeFLe(CondType, color, Limit));

  const ir::SsaDef    Factor   = makeConstantVector(builder, kLinearScale, Basic);
  const ir::SsaDef    Low      = builder.add(ir::Op::makeFMul(ColorType, color, Factor));

  const ir::SsaDef    Offset   = makeConstantVector(builder, kPowOffset, Basic);
  const ir::SsaDef    Scale    = makeConstantVector(builder, kPowScale, Basic);
  const ir::SsaDef    Exponent = makeConstantVector(builder, kPowExponent, Basic);
  const ir::SsaDef    Power    = builder.add(ir::Op::makeFPow(ColorType, color, Exponent));
  const ir::SsaDef    High     = builder.add(ir::Op::makeFMad(ColorType, Power, Scale, Offset));

  ir::SsaDef          value    = builder.add(ir::Op::makeSelect(ColorType, IsLow, Low, High));

  if (alpha) {
    value = emitConcatVector(builder, value, alpha);
  }

  builder.add(ir::Op::makeReturn(type, value));
  builder.add(ir::Op::makeFunctionEnd());

  builder.setCursor(Cursor);
  return Function;
}

void SwvkBuiltInShader::printShader(LogLevel level, const ir::Builder& builder) {
  if (level < Logger::logLevel()) {
    return;
  }

  ir::Disassembler::Options options;
  options.resolveConstants = true;
  options.showConstants    = false;
  options.showDebugNames   = false;
  options.showDivergence   = true;

  const ir::Disassembler Disasm(builder, options);

  for (const ir::Op& op : builder) {
    Logger::log(level, Disasm.disassembleOp(op));
  }
}

auto SwvkBuiltInShader::buildShader(ir::Builder& builder) -> dakt::vector<uint32t> {
  // Run minimal set of passes to clean up vectors and unused I/O
  ir::ScalarizePass::runPass(builder, {});

  ir::CsePass::Options cseOptions;
  cseOptions.relocateDescriptorLoad = true;

  ir::RemoveUnusedPass::runPass(builder);

  while (ir::CsePass::runPass(builder, cseOptions)) {
    ir::RemoveUnusedPass::runPass(builder);
  }

  ir::RemoveUnusedPass::runRemoveUnusedFloatModePass(builder);

  // Ignore float control stuff for built-in shaders, these should generally not be necessary.
  // The default options include debug names.
  spirv::SpirvBuilder spirvBuilder(builder, m_resource_mapping, {});
  spirvBuilder.buildSpirvBinary();

  dakt::vector<uint32t> code = spirvBuilder.getSpirvBinary();

  dumpShader(code);
  printShader(LogLevel::kDebug, builder);
  return code;
}

auto SwvkBuiltInShader::determineSampledType(VkFormat format, VkImageAspectFlagBits aspect)
  -> ir::ScalarType {
  const SwvkFormatInfo* pFormatInfo = lookupFormatInfo(format);
  assert(pFormatInfo != nullptr);

  if (aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
    return ir::ScalarType::kF32;
  }

  if (aspect == VK_IMAGE_ASPECT_STENCIL_BIT) {
    return ir::ScalarType::kU32;
  }

  if (pFormatInfo->flags.test(SwvkFormatFlag::kSampledSInt)) {
    return ir::ScalarType::kI32;
  }

  if (pFormatInfo->flags.test(SwvkFormatFlag::kSampledUInt)) {
    return ir::ScalarType::kU32;
  }

  return ir::ScalarType::kF32;
}

auto SwvkBuiltInShader::determineResourceKind(VkImageViewType       viewType,
                                              VkSampleCountFlagBits samples) -> ir::ResourceKind {
  const bool bMultisampled = samples > VK_SAMPLE_COUNT_1_BIT;

  switch (viewType) {
    case VK_IMAGE_VIEW_TYPE_1D      : return ir::ResourceKind::kImage1D;
    case VK_IMAGE_VIEW_TYPE_1D_ARRAY: return ir::ResourceKind::kImage1DArray;
    case VK_IMAGE_VIEW_TYPE_2D:
      return bMultisampled ? ir::ResourceKind::kImage2DMS : ir::ResourceKind::kImage2D;
    case VK_IMAGE_VIEW_TYPE_2D_ARRAY:
      return bMultisampled ? ir::ResourceKind::kImage2DMSArray : ir::ResourceKind::kImage2DArray;
    case VK_IMAGE_VIEW_TYPE_CUBE      : return ir::ResourceKind::kImageCube;
    case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY: return ir::ResourceKind::kImageCubeArray;
    case VK_IMAGE_VIEW_TYPE_3D        : return ir::ResourceKind::kImage3D;
    default                           : assert(false); return {};
  }
}

auto SwvkBuiltInShader::declareEntryPoint(ir::Builder& builder, ir::ShaderStage stage) const
  -> ir::SsaDef {
  const ir::SsaDef Function = builder.add(ir::Op::makeFunction(ir::Type()));
  builder.add(ir::Op::makeDebugName(Function, "main"));

  const ir::SsaDef Label = builder.add(ir::Op::makeLabel());
  builder.add(ir::Op::makeReturn());
  builder.add(ir::Op::makeFunctionEnd());

  const ir::SsaDef EntryPoint = builder.add(ir::Op::makeEntryPoint(Function, stage));
  builder.add(ir::Op::makeDebugName(EntryPoint, m_name));
  builder.add(ir::Op::makeSetFpMode(
    EntryPoint, ir::ScalarType::kF32, {}, ir::RoundMode::kNearestEven, ir::DenormMode::kFlush));

  builder.setCursor(Label);
  return EntryPoint;
}

void SwvkBuiltInShader::dumpShader(dakt::span<const uint32t> code) const {
  const dakt::string& path = SwvkShader::getShaderDumpPath();

  if (m_name.empty() || path.empty()) {
    return;
  }

  dakt::ofstream file(str::toPath(str::format(path, "/", m_name, ".spv")),
                      dakt::ios_base::trunc | dakt::ios_base::binary);
  const void*    pBytes = code.data();
  file.write(static_cast<const char*>(pBytes), static_cast<dakt::streamsize>(code.size_bytes()));
}

DAKTLIB_END_NAMESPACE_SWVK
