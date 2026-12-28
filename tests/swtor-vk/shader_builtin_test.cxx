/// @file shader_builtin_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the shaders that are built for built-in operations
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <com/include.hxx>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/spirv_module_test.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/include.hxx>
#include <spirv/instruction.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader_builtin.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace ir = dxbc_spv::ir;

using Shader = SwvkBuiltInShader;
using Module = test::SpirvModule;
using ir::BasicType;
using ir::Op;
using ir::OpCode;
using ir::ScalarType;
using ir::SsaDef;
using ir::Type;

constexpr VkExtent3D kGroupSize = {.width = 8U, .height = 4U, .depth = 2U};

/// @brief Layouts of built-in pipelines, with and without samplers
struct Layouts {
    explicit Layouts(SwvkDevice* device)
        : plain(device, SwvkPipelineLayoutKey(SwvkPipelineLayoutType::kBuiltIn, {}), {})
        , sampler(device,
                  SwvkPipelineLayoutKey(SwvkPipelineLayoutType::kBuiltIn,
                                        SwvkPipelineLayoutFlag::kUsesSamplerHeap),
                  {}) {}

    SwvkPipelineLayout plain;
    SwvkPipelineLayout sampler;
};

auto createDevice() -> Rc<SwvkDevice> {
  test::fake::descriptor::install();

  test::fake::Device physical;
  test::fake::descriptor::useModel(physical, test::fake::descriptor::Model::kLegacy, false);
  test::fake::driver().devices    = {physical};

  const Rc<SwvkInstance> Instance = makeRc<SwvkInstance>(
    SwvkInstanceFlag::kClientApiIsD3D9, &test::fake::descriptor_info::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @returns Directory that the shaders of this test are dumped to
auto dumpPath() -> dakt::filesystem::path {
  return dakt::filesystem::temp_directory_path() / "swvk_shader_builtin_test";
}

/// @brief Builds the shader, and the same module again to look at
///
/// The passes have changed the shader in place, so that both have to be equal.
class Built {

  public:
    Built(test::Checker&            checker,
          Shader&                   shader,
          const SwvkPipelineLayout& layout,
          ir::Builder&              builder,
          spv::ExecutionModel       model)
        : m_code(shader.buildShader(builder))
        , m_mapping(&layout)
        , m_module(builder, m_mapping) {
      checker.check(m_code == m_module.words(), "the code is that of the shader");
      checker.check(m_module.isWellFormed(), "the module is well formed");
      checker.check(m_module.has(spv::OpEntryPoint, 1U, {static_cast<uint32t>(model)}),
                    "shader stage");
    }

    [[nodiscard]] auto code() const noexcept -> const dakt::vector<uint32t>& { return m_code; }

    [[nodiscard]] auto operator->() const noexcept -> const Module* { return &m_module; }

    /// @returns ID of the variable with a name, or 0
    [[nodiscard]] auto idOf(dakt::string_view name) const -> uint32t {
      for (const SpirvInstruction& instruction : m_module.findAll(spv::OpName)) {
        if (instruction.chr(2U) == name) {
          return instruction.arg(1U);
        }
      }

      return 0U;
    }

    /// @returns Whether a named object has a decoration with this value
    [[nodiscard]] auto
    hasDecoration(dakt::string_view name, spv::Decoration decoration, uint32t value) const -> bool {
      const uint32t Id = idOf(name);
      return Id
             != 0U
             && m_module.has(spv::OpDecorate, 1U, {Id, static_cast<uint32t>(decoration), value});
    }

    [[nodiscard]] auto hasBuiltIn(dakt::string_view name, spv::BuiltIn builtIn) const -> bool {
      return hasDecoration(name, spv::DecorationBuiltIn, static_cast<uint32t>(builtIn));
    }

    [[nodiscard]] auto isBoundTo(dakt::string_view name, uint32t set, uint32t binding) const
      -> bool {
      return hasDecoration(name, spv::DecorationDescriptorSet, set)
             && hasDecoration(name, spv::DecorationBinding, binding);
    }

  private:
    dakt::vector<uint32t>      m_code;
    SwvkBuiltInResourceMapping m_mapping;
    Module                     m_module;
};

/// @returns Number of instructions with an opcode
auto countOps(const ir::Builder& builder, OpCode opCode) -> usize {
  return static_cast<usize>(dakt::ranges::count_if(
    builder, [opCode](const Op& op) -> bool { return op.getOpCode() == opCode; }));
}

auto typeOf(const ir::Builder& builder, SsaDef def) -> BasicType {
  return builder.getOp(def).getType().getBaseType(0U);
}

void checkMapping(test::Checker& checker, const Layouts& layouts) {
  constexpr uint32t          kBinding = 7U;

  SwvkBuiltInResourceMapping plain(&layouts.plain);
  SwvkBuiltInResourceMapping sampler(&layouts.sampler);

  const auto                 Resource = plain.mapDescriptor(ScalarType::kSrv, 0U, kBinding);
  checker.check(Resource.set == 0U && Resource.binding == kBinding, "resources are in set 0");

  const auto Moved = sampler.mapDescriptor(ScalarType::kUav, 0U, kBinding);
  checker.check(Moved.set == 1U && Moved.binding == kBinding, "resources are behind the samplers");

  const auto Sampler = sampler.mapDescriptor(ScalarType::kSampler, 0U, 0U);
  checker.check(Sampler.set == 0U && Sampler.binding == 0U, "samplers are in set 0");
  checker.check(plain.mapPushData(ir::ShaderStage::kPixel) == 0U, "push data starts at 0");
}

void checkTypes(test::Checker& checker) {
  using enum ir::ResourceKind;

  const auto CheckType =
    [&checker](VkFormat format, VkImageAspectFlagBits aspect, ScalarType expected) -> void {
    checker.check(Shader::determineSampledType(format, aspect) == expected,
                  "sampled type of a format");
  };

  CheckType(VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, ScalarType::kF32);
  CheckType(VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_ASPECT_COLOR_BIT, ScalarType::kF32);
  CheckType(VK_FORMAT_R16G16_UINT, VK_IMAGE_ASPECT_COLOR_BIT, ScalarType::kU32);
  CheckType(VK_FORMAT_R32_SINT, VK_IMAGE_ASPECT_COLOR_BIT, ScalarType::kI32);
  CheckType(VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_ASPECT_DEPTH_BIT, ScalarType::kF32);
  CheckType(VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_ASPECT_STENCIL_BIT, ScalarType::kU32);

  const auto CheckKind = [&checker](VkImageViewType  type,
                                    ir::ResourceKind expected,
                                    ir::ResourceKind multisampled) -> void {
    checker.check(Shader::determineResourceKind(type, VK_SAMPLE_COUNT_1_BIT) == expected,
                  "resource kind of a view type");
    checker.check(Shader::determineResourceKind(type, VK_SAMPLE_COUNT_4_BIT) == multisampled,
                  "resource kind of a view type with samples");
  };

  CheckKind(VK_IMAGE_VIEW_TYPE_1D, kImage1D, kImage1D);
  CheckKind(VK_IMAGE_VIEW_TYPE_1D_ARRAY, kImage1DArray, kImage1DArray);
  CheckKind(VK_IMAGE_VIEW_TYPE_2D, kImage2D, kImage2DMS);
  CheckKind(VK_IMAGE_VIEW_TYPE_2D_ARRAY, kImage2DArray, kImage2DMSArray);
  CheckKind(VK_IMAGE_VIEW_TYPE_CUBE, kImageCube, kImageCube);
  CheckKind(VK_IMAGE_VIEW_TYPE_CUBE_ARRAY, kImageCubeArray, kImageCubeArray);
  CheckKind(VK_IMAGE_VIEW_TYPE_3D, kImage3D, kImage3D);
}

void checkVertexShader(test::Checker& checker, const Layouts& layouts) {
  {
    ir::Builder builder;
    Shader      helper(&layouts.plain, "vertex_layer");
    const auto  Vertex = helper.buildFullscreenVertexShader(builder);

    checker.check(typeOf(builder, Vertex.vertexIndex)
                    == ScalarType::kU32
                    && typeOf(builder, Vertex.instanceIndex)
                    == ScalarType::kU32
                    && typeOf(builder, Vertex.coord)
                    == BasicType(ScalarType::kF32, 2U),
                  "types of the vertex shader inputs");

    Shader::exportBuiltIn(builder, ir::BuiltIn::kLayerIndex, Vertex.instanceIndex);
    Shader::exportOutput(builder, 0U, Vertex.coord, "coord");

    const Built Code(checker, helper, layouts.plain, builder, spv::ExecutionModelVertex);
    checker.check(Code.hasBuiltIn("Position", spv::BuiltInPosition), "position output");
    checker.check(Code.hasBuiltIn("LayerIndex", spv::BuiltInLayer), "layer output");
    checker.check(Code.hasBuiltIn("InstanceId", spv::BuiltInInstanceIndex), "instance input");
    checker.check(Code.hasDecoration("coord", spv::DecorationLocation, 0U), "coordinate output");
  }

  {
    ir::Builder builder;
    Shader      helper(&layouts.plain, "vertex");
    helper.buildFullscreenVertexShader(builder);

    const Built Code(checker, helper, layouts.plain, builder, spv::ExecutionModelVertex);
    checker.check(Code.idOf("VertexId") != 0U && Code.idOf("InstanceId") == 0U,
                  "inputs that nothing uses are removed");
  }
}

/// @brief A shader that blits an image, or resolves a multisampled one
void checkPixelShader(test::Checker&        checker,
                      const Layouts&        layouts,
                      VkFormat              format,
                      VkImageAspectFlagBits aspect,
                      VkSampleCountFlagBits samples) {
  constexpr uint32t kLayerOffset  = 24U;
  const bool        bMultisampled = samples != VK_SAMPLE_COUNT_1_BIT;

  ir::Builder       builder;
  Shader            helper(&layouts.sampler, "pixel");
  const auto        Pixel = helper.buildPixelShader(builder);

  const SsaDef      Srv   = Shader::declareImageSrv(
    builder, 1U, "image", VK_IMAGE_VIEW_TYPE_2D_ARRAY, format, aspect, samples);
  const SsaDef Sampler = Shader::declareSampler(builder, 0U, "filter");
  Shader::declareSampler(builder, 4U, "unused");
  checker.check(countOps(builder, OpCode::kDclSampler) == 1U, "there is one sampler heap");

  const SsaDef Layer =
    Shader::declarePushData(builder, BasicType(ScalarType::kU32), kLayerOffset, "layer");
  const SsaDef Coord = Shader::declareInput(
    builder, BasicType(ScalarType::kF32, 2U), 0U, "coord", ir::InterpolationMode::kSample);

  const Type PixelType(Shader::determineSampledType(format, aspect), 4U);
  SsaDef     value;

  if (bMultisampled) {
    const SsaDef Texel = builder.add(Op::makeConvertFtoI(Type(ScalarType::kI32, 2U), Coord));
    value              = builder.add(
      Op::makeImageLoad(PixelType, Srv, SsaDef(), Layer, Texel, Pixel.sampleId, SsaDef()));
  } else {
    const SsaDef FloatLayer = builder.add(Op::makeConvertItoF(Type(ScalarType::kF32), Layer));
    value                   = builder.add(Op::makeImageSample(PixelType,
                                                              Srv,
                                                              Sampler,
                                                              FloatLayer,
                                                              Coord,
                                                              SsaDef(),
                                                              builder.makeConstant(0.0F),
                                                              SsaDef(),
                                                              SsaDef(),
                                                              SsaDef(),
                                                              SsaDef(),
                                                              SsaDef()));
  }

  value = Shader::emitFormatVector(builder, format, value);

  if (aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
    checker.check(typeOf(builder, value).isScalar(), "depth is a scalar");
    Shader::exportBuiltIn(builder, ir::BuiltIn::kDepth, value);
  } else {
    checker.check(typeOf(builder, value).getVectorSize() == 4U, "colors have four components");
    Shader::exportOutput(builder, 0U, value, "color");
  }

  const Built Code(checker, helper, layouts.sampler, builder, spv::ExecutionModelFragment);
  checker.check(Code.isBoundTo("image", 1U, 1U), "the image is in the second set");
  checker.check(Code->isDecorated(Code.idOf("coord"), spv::DecorationSample), "interpolation");
  checker.check((Code.idOf("SampleId") != 0U) == bMultisampled, "sample index");
  checker.check((Code->count(spv::OpImageSampleExplicitLod) != 0U) == !bMultisampled, "sample");
  checker.check((Code->count(spv::OpImageFetch) != 0U) == bMultisampled, "load");
  checker.check((Code.hasBuiltIn("Depth", spv::BuiltInFragDepth)
                 && Code->hasMode(spv::ExecutionModeDepthReplacing))
                  == (aspect == VK_IMAGE_ASPECT_DEPTH_BIT),
                "depth output");
}

/// @brief A shader that clears an image or a typed buffer
void checkComputeShader(test::Checker& checker, const Layouts& layouts, bool isBuffer) {
  constexpr VkFormat kFormat       = VK_FORMAT_R16G16_UINT;
  constexpr uint32t  kExtentOffset = 16U;

  const uint32t      Dims          = isBuffer ? 1U : 2U;

  ir::Builder        builder;
  Shader             helper(&layouts.plain, "compute");
  const auto         Compute = helper.buildComputeShader(builder, kGroupSize);

  const SsaDef       Uav =
    isBuffer ? Shader::declareTexelBufferUav(builder, 3U, "dst", kFormat)
             : Shader::declareImageUav(builder, 3U, "dst", VK_IMAGE_VIEW_TYPE_2D_ARRAY, kFormat);

  const SsaDef Value =
    Shader::declarePushData(builder, BasicType(ScalarType::kU32, 4U), 0U, "value");
  const SsaDef Extent =
    Shader::declarePushData(builder, BasicType(ScalarType::kU32, 3U), kExtentOffset, "extent");

  const SsaDef Merge = Shader::emitConditionalBlock(
    builder, Shader::emitBoundCheck(builder, Compute.globalId, Extent, Dims));
  checker.check(builder.getOp(Merge).getOpCode() == OpCode::kLabel, "merge block");

  const SsaDef Coord = Shader::emitExtractVector(builder, Compute.globalId, 0U, Dims);
  const SsaDef Color = Shader::emitFormatVector(builder, kFormat, Value);

  if (isBuffer) {
    builder.add(Op::makeBufferStore(Uav, Coord, Color, 0U));
  } else {
    const SsaDef Layer = Shader::emitExtractVector(builder, Compute.globalId, 2U, 1U);
    builder.add(Op::makeImageStore(Uav, Layer, Coord, Color));
  }

  const Built Code(checker, helper, layouts.plain, builder, spv::ExecutionModelGLCompute);
  checker.check(Code->has(spv::OpExecutionModeId,
                          2U,
                          {spv::ExecutionModeLocalSizeId,
                           Code->constantId(kGroupSize.width),
                           Code->constantId(kGroupSize.height),
                           Code->constantId(kGroupSize.depth)}),
                "workgroup size");
  checker.check(Code.isBoundTo("dst", 0U, 3U), "the resource is in the first set");
  checker.check(Code->isDecorated(Code.idOf("dst"), spv::DecorationNonReadable), "write-only");
  checker.check(Code->count(spv::OpULessThan) == Dims, "one comparison per dimension");
  checker.check(
    Code->count(spv::OpSelectionMerge) == 1U && Code->count(spv::OpBranchConditional) == 1U,
    "the store is in a conditional block");
  checker.check(Code->count(spv::OpImageWrite) == 1U, "there is one store");
  checker.check(Code.idOf("WorkgroupId") == 0U && Code.idOf("LocalThreadIndex") == 0U,
                "inputs that nothing uses are removed");
}

/// @brief A shader that copies between buffers
void checkBuffers(test::Checker& checker, const Layouts& layouts) {
  const BasicType Element(ScalarType::kF32, 2U);

  ir::Builder     builder;
  Shader          helper(&layouts.plain, "buffers");
  const auto      Compute = helper.buildComputeShader(builder, kGroupSize);

  const SsaDef Typed = Shader::declareTexelBufferSrv(builder, 0U, "typed", VK_FORMAT_R32G32_SFLOAT);
  const SsaDef Source = Shader::declareBufferSrv(builder, 1U, "source", Element);
  const SsaDef Target = Shader::declareBufferUav(builder, 2U, "target", Element);

  const SsaDef Texel =
    builder.add(Op::makeBufferLoad(Type(ScalarType::kF32, 4U), Typed, Compute.localIndex, 0U));
  const SsaDef Value =
    builder.add(Op::makeBufferLoad(Type(Element), Source, Compute.localIndex, sizeof(float)));
  const SsaDef Sum = builder.add(
    Op::makeFAdd(Type(Element), Shader::emitExtractVector(builder, Texel, 0U, 2U), Value));
  builder.add(Op::makeBufferStore(Target, Compute.localIndex, Sum, sizeof(float)));

  const Built Code(checker, helper, layouts.plain, builder, spv::ExecutionModelGLCompute);
  checker.check(Code.isBoundTo("typed", 0U, 0U)
                  && Code.isBoundTo("source", 0U, 1U)
                  && Code.isBoundTo("target", 0U, 2U),
                "bindings of the buffers");
  checker.check(Code->count(spv::OpImageFetch) == 1U, "typed buffers are images");
}

void checkInputTarget(test::Checker&        checker,
                      const Layouts&        layouts,
                      VkSampleCountFlagBits samples) {
  constexpr uint32t kAttachment = 5U;

  ir::Builder       builder;
  Shader            helper(&layouts.plain, "input_target");
  const auto        Pixel  = helper.buildPixelShader(builder);

  const SsaDef      Target = Shader::declareInputTarget(
    builder, 2U, "attachment", kAttachment, VK_FORMAT_R8G8B8A8_UNORM, samples);
  const SsaDef Value = builder.add(
    Op::makeInputTargetLoad(Type(ScalarType::kF32, 4U),
                            Target,
                            samples != VK_SAMPLE_COUNT_1_BIT ? Pixel.sampleId : SsaDef()));
  Shader::exportOutput(builder, 0U, Value, "color");

  const Built Code(checker, helper, layouts.plain, builder, spv::ExecutionModelFragment);
  checker.check(Code.isBoundTo("attachment", 0U, 2U), "binding of the attachment");
  checker.check(Code.hasDecoration("attachment", spv::DecorationInputAttachmentIndex, kAttachment),
                "index of the attachment");
}

/// @brief Functions that only work on vectors
void checkVectors(test::Checker& checker, const Layouts& layouts) {
  ir::Builder  builder;
  const Shader Helper(&layouts.plain, "vectors");
  Helper.buildPixelShader(builder);

  const BasicType Vector(ScalarType::kF32, 4U);
  const SsaDef    Value  = Shader::declarePushData(builder, Vector, 0U, "value");
  const SsaDef    Scalar = Shader::emitExtractVector(builder, Value, 3U, 1U);
  const SsaDef    Pair   = Shader::emitExtractVector(builder, Value, 1U, 2U);

  checker.check(Shader::emitExtractVector(builder, Value, 0U, 4U) == Value, "extract everything");
  checker.check(builder.getOp(Scalar).getOpCode() == OpCode::kCompositeExtract, "extract a scalar");
  checker.check(typeOf(builder, Pair) == BasicType(ScalarType::kF32, 2U), "extract a vector");

  const SsaDef Joined = Shader::emitConcatVector(builder, Pair, Scalar);
  checker.check(typeOf(builder, Joined)
                  == BasicType(ScalarType::kF32, 3U)
                  && builder.getOp(Joined).getOperand(2U).as<SsaDef>()
                  == Scalar,
                "concatenate a vector and a scalar");

  checker.check(Shader::emitReplicateScalar(builder, BasicType(ScalarType::kF32), Scalar) == Scalar,
                "a scalar is not replicated");
  const SsaDef Replicated = Shader::emitReplicateScalar(builder, Vector, Scalar);
  checker.check(typeOf(builder, Replicated)
                  == Vector
                  && builder.getOp(Replicated).getOperand(3U).as<SsaDef>()
                  == Scalar,
                "replicate a scalar");

  // The format has a red and a green component, and the vector no green one
  const SsaDef Zero = builder.makeConstant(0.0F);
  const Op Masked = builder.getOp(Shader::emitFormatVector(builder, VK_FORMAT_R8G8_UNORM, Scalar));
  checker.check(Masked.getOperand(0U).as<SsaDef>()
                  == Scalar
                  && Masked.getOperand(1U).as<SsaDef>()
                  == Zero
                  && Masked.getOperand(3U).as<SsaDef>()
                  == Zero,
                "components that the format or the vector do not have are zero");
  checker.check(
    typeOf(builder, Shader::emitFormatVector(builder, VK_FORMAT_D32_SFLOAT, Value)).isScalar(),
    "depth formats have one component");
}

void checkLinearToSrgb(test::Checker& checker, const Layouts& layouts, uint32t components) {
  const Type  VectorType(ScalarType::kF32, components);

  ir::Builder builder;
  Shader      helper(&layouts.plain, "srgb");
  helper.buildPixelShader(builder);

  const SsaDef Value =
    Shader::declarePushData(builder, BasicType(ScalarType::kF32, components), 0U, "value");
  const SsaDef Function = Shader::buildLinearToSrgbFn(builder, VectorType);
  const SsaDef Result   = builder.add(Op::makeFunctionCall(VectorType, Function).addOperand(Value));
  Shader::exportOutput(builder, 0U, Result, "color");

  const Built Code(checker, helper, layouts.plain, builder, spv::ExecutionModelFragment);
  checker.check(Code->count(spv::OpFunction) == 2U && Code->count(spv::OpFunctionCall) == 1U,
                "the conversion is a function");
  checker.check(Code->count(spv::OpSelect) == dakt::min(components, 3U), "alpha is not converted");
}

/// @brief Logs a shader, and compares the file that a shader was dumped to
void checkDebugOutput(test::Checker& checker, const Layouts& layouts) {
  ir::Builder builder;
  Shader      helper(&layouts.plain, "dumped");
  helper.buildFullscreenVertexShader(builder);
  Shader::printShader(LogLevel::kError, builder);

  const dakt::vector<uint32t> Code = helper.buildShader(builder);

  dakt::ifstream              file(dumpPath() / "dumped.spv", dakt::ios_base::binary);
  const dakt::string          Text((dakt::istreambuf_iterator<char>(file)),
                                   dakt::istreambuf_iterator<char>());

  checker.check(
    dakt::ranges::equal(dakt::as_bytes(dakt::span(Text)), dakt::as_bytes(dakt::span(Code))),
    "the dumped file is the shader");

  ir::Builder unnamedBuilder;
  Shader      unnamed(&layouts.plain, {});
  unnamed.buildFullscreenVertexShader(unnamedBuilder);
  checker.check(!unnamed.buildShader(unnamedBuilder).empty()
                  && !dakt::filesystem::exists(dumpPath() / ".spv"),
                "shaders without a name are not dumped");
}

void run(test::Checker& checker) {
  dakt::filesystem::create_directories(dumpPath());
  ::SetEnvironmentVariableA("SWVK_SHADER_DUMP_PATH", dumpPath().string().c_str());

  const Rc<SwvkDevice> Device = createDevice();
  const Layouts        Pipelines(Device.ptr());

  checkMapping(checker, Pipelines);
  checkTypes(checker);
  checkVertexShader(checker, Pipelines);

  for (const VkSampleCountFlagBits Samples : {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_4_BIT}) {
    checkPixelShader(
      checker, Pipelines, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, Samples);
    checkPixelShader(
      checker, Pipelines, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_IMAGE_ASPECT_DEPTH_BIT, Samples);
    checkInputTarget(checker, Pipelines, Samples);
  }

  checkComputeShader(checker, Pipelines, false);
  checkComputeShader(checker, Pipelines, true);
  checkBuffers(checker, Pipelines);
  checkVectors(checker, Pipelines);

  for (uint32t components = 1U; components <= 4U; components++) {
    checkLinearToSrgb(checker, Pipelines, components);
  }

  checkDebugOutput(checker, Pipelines);

  dakt::error_code ignored;
  dakt::filesystem::remove_all(dumpPath(), ignored);
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runSpirvTest(dakt::swvk::run);
}
