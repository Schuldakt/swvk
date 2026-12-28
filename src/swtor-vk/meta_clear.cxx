/// @file meta_clear.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compute pipelines that clear storage images
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <log/log.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/meta_clear.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader_builtin.hxx>
#include <swtor-vk/util.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operators for the shader name)

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace ir = dxbc_spv::ir;

namespace {

using Shader = SwvkBuiltInShader;

auto determineWorkgroupSize(VkImageViewType viewType) -> VkExtent3D {
  // Pick workgroup size in such a way that we get reasonably efficient access patterns while
  // keeping workgroups small
  constexpr VkExtent3D kLinear = {.width = 64U, .height = 1U, .depth = 1U};
  constexpr VkExtent3D kPlane  = {.width = 8U, .height = 8U, .depth = 1U};
  constexpr VkExtent3D kVolume = {.width = 4U, .height = 4U, .depth = 4U};

  switch (viewType) {
    case VK_IMAGE_VIEW_TYPE_1D:
    case VK_IMAGE_VIEW_TYPE_1D_ARRAY: return kLinear;
    case VK_IMAGE_VIEW_TYPE_2D      :
    case VK_IMAGE_VIEW_TYPE_2D_ARRAY: return kPlane;
    case VK_IMAGE_VIEW_TYPE_3D      : return kVolume;

    default:
      Logger::error(str::format("SwvkMetaClearObjects: Unhandled view type: ", viewType));
      return kLinear;
  }
}

auto getName(const SwvkMetaClear::Key& key) -> dakt::string {
  constexpr dakt::string_view kViewPrefix   = "VK_IMAGE_VIEW_TYPE_";
  constexpr dakt::string_view kFormatPrefix = "VK_FORMAT_";

  return str::toLower(str::format("meta_cs_clear_image_",
                                  str::format(key.viewType).substr(kViewPrefix.size()),
                                  "_",
                                  str::format(key.format).substr(kFormatPrefix.size())));
}

auto createShader(const SwvkMetaClear::Key& key, const SwvkPipelineLayout* layout)
  -> dakt::vector<uint32t> {
  using Args = SwvkMetaClear::Args;

  ir::Builder                    builder;

  Shader                         helper(layout, getName(key));
  const SwvkBuiltInComputeShader Compute =
    helper.buildComputeShader(builder, determineWorkgroupSize(key.viewType));

  const ir::ResourceKind Kind = Shader::determineResourceKind(key.viewType, VK_SAMPLE_COUNT_1_BIT);
  const ir::SsaDef Uav = Shader::declareImageUav(builder, 0U, "resource", key.viewType, key.format);

  // Declare and load shader arguments
  const ir::BasicType ValueType(Shader::determineSampledType(key.format, VK_IMAGE_ASPECT_COLOR_BIT),
                                4U);
  constexpr ir::BasicType kCoordType(ir::ScalarType::kU32, 3U);

  const ir::SsaDef        ClearValue =
    Shader::declarePushData(builder, ValueType, offsetof(Args, clearValue), "value");
  const ir::SsaDef Offset =
    Shader::declarePushData(builder, kCoordType, offsetof(Args, offset), "offset");
  const ir::SsaDef Extent =
    Shader::declarePushData(builder, kCoordType, offsetof(Args, extent), "extent");

  // Coordinate dimension, ignoring array layer. We know that the array layer will always be in
  // bounds, and corresponds to the .z coordinate of the thread ID.
  const uint32t CoordDims = ir::resourceCoordComponentCount(Kind);

  // Bound-check against provided image extent
  const ir::SsaDef Cond   = Shader::emitBoundCheck(builder, Compute.globalId, Extent, CoordDims);
  Shader::emitConditionalBlock(builder, Cond);

  // Compute actual coordinates based on the thread index and offset. Upstream nests the two
  // extractions in one argument list, which is evaluated from the last to the first.
  const ir::SsaDef Thread = Shader::emitExtractVector(builder, Compute.globalId, 0U, CoordDims);
  const ir::SsaDef Base   = Shader::emitExtractVector(builder, Offset, 0U, CoordDims);
  const ir::SsaDef Coord =
    builder.add(ir::Op::makeIAdd(ir::Type(ir::ScalarType::kU32, CoordDims), Base, Thread));

  const ir::SsaDef Layer = ir::resourceIsLayered(Kind)
                             ? Shader::emitExtractVector(builder, Compute.globalId, 2U, 1U)
                             : ir::SsaDef();

  // Only write out color components that are actually part of the format
  const ir::SsaDef Value = Shader::emitFormatVector(builder, key.format, ClearValue);
  builder.add(ir::Op::makeImageStore(Uav, Layer, Coord, Value));

  return helper.buildShader(builder);
}

} // namespace

SwvkMetaClearObjects::SwvkMetaClearObjects(SwvkDevice* device)
    : m_device(device) {
}

SwvkMetaClearObjects::~SwvkMetaClearObjects() {
  const auto& vkd = m_device->vkd();

  for (const auto& [key, meta] : m_pipelines) {
    vkd->vkDestroyPipeline(vkd->device(), meta.pipeline, nullptr);
  }
}

auto SwvkMetaClearObjects::getPipeline(const SwvkMetaClear::Key& key) -> SwvkMetaClear {
  const dakt::scoped_lock Lock(m_mutex);

  if (const auto Entry = m_pipelines.find(key); Entry != m_pipelines.end()) {
    return Entry->second;
  }

  return m_pipelines.try_emplace(key, createPipeline(key)).first->second;
}

auto SwvkMetaClearObjects::createPipeline(const SwvkMetaClear::Key& key) const -> SwvkMetaClear {
  constexpr dakt::array kBindings = {
   SwvkDescriptorSetLayoutBinding(
     VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT),
  };

  SwvkMetaClear result;
  result.layout = m_device->createBuiltInPipelineLayout(
    {}, VK_SHADER_STAGE_COMPUTE_BIT, sizeof(SwvkMetaClear::Args), kBindings);

  const dakt::vector<uint32t> Code = createShader(key, result.layout);

  result.pipeline =
    m_device->createBuiltInComputePipeline(result.layout, util::SwvkBuiltInShaderStage(Code));
  result.workgroupSize = determineWorkgroupSize(key.viewType);
  return result;
}

DAKTLIB_END_NAMESPACE_SWVK
