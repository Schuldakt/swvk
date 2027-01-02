/// @file meta_motion.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Pipelines for motion vectors
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <array>
#include <cstddef>

#include <swtor-vk/device.hxx>
#include <swtor-vk/meta_motion.hxx>
#include <swtor-vk/motion_vectors.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shaders/motion_vectors_comp.hxx>
#include <swtor-vk/shaders/object_motion_frag.hxx>
#include <swtor-vk/shaders/object_motion_vert.hxx>
#include <swtor-vk/util.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

// The push constants of motion_vectors.comp
constexpr usize kSkyOffset      = 48U;
constexpr usize kCenterOffset   = 96U;
constexpr usize kExtentOffset   = 112U;
constexpr usize kSkyDepthOffset = 120U;

static_assert(offsetof(SwvkMotionVectorInfo, sky) == kSkyOffset);
static_assert(offsetof(SwvkMotionVectorInfo, center) == kCenterOffset);
static_assert(offsetof(SwvkMotionVectorInfo, extent) == kExtentOffset);
static_assert(offsetof(SwvkMotionVectorInfo, skyDepth) == kSkyDepthOffset);

// Those of object_motion.frag
constexpr usize kObjectCenterOffset    = 16U;
constexpr usize kObjectToleranceOffset = 32U;

static_assert(offsetof(SwvkObjectMotionArgs, center) == kObjectCenterOffset);
static_assert(offsetof(SwvkObjectMotionArgs, tolerance) == kObjectToleranceOffset);

/// One vertex buffer binding for each attribute, so that their offsets are not in the pipeline
constexpr dakt::array<VkVertexInputBindingDescription, 3U> kVertexBindings = {
 VkVertexInputBindingDescription{
                                 .binding = 0U, .stride = 0U, .inputRate = VK_VERTEX_INPUT_RATE_VERTEX},
 VkVertexInputBindingDescription{
                                 .binding = 1U, .stride = 0U, .inputRate = VK_VERTEX_INPUT_RATE_VERTEX},
 VkVertexInputBindingDescription{
                                 .binding = 2U, .stride = 0U, .inputRate = VK_VERTEX_INPUT_RATE_VERTEX},
};

constexpr dakt::array<VkVertexInputAttributeDescription, 3U> kVertexAttributes = {
 VkVertexInputAttributeDescription{
                                   .location = 0U, .binding = 0U, .format = VK_FORMAT_R32G32B32_SFLOAT, .offset = 0U},
 VkVertexInputAttributeDescription{
                                   .location = 1U, .binding = 1U,   .format = VK_FORMAT_B8G8R8A8_UNORM, .offset = 0U},
 VkVertexInputAttributeDescription{
                                   .location = 2U, .binding = 2U,   .format = VK_FORMAT_B8G8R8A8_UNORM, .offset = 0U},
};

} // namespace

SwvkMetaMotionObjects::SwvkMetaMotionObjects(SwvkDevice* device)
    : m_device(device)
    , m_layout(device->createBuiltInPipelineLayout(
        {},
        VK_SHADER_STAGE_COMPUTE_BIT,
        sizeof(SwvkMotionVectorInfo),
        dakt::array{
         SwvkDescriptorSetLayoutBinding(
           VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT),
         SwvkDescriptorSetLayoutBinding(
           VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT),
        }))
    , m_pipeline(device->createBuiltInComputePipeline(
        m_layout, util::SwvkBuiltInShaderStage(shaders::kMotionVectorsComp, nullptr))) {
}

SwvkMetaMotionObjects::~SwvkMetaMotionObjects() {
  destroyPipelines();
}

void SwvkMetaMotionObjects::prepareObjects() {
  if (hasObjects()) {
    return;
  }

  m_object_layout = m_device->createBuiltInPipelineLayout(
    {},
    VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
    sizeof(SwvkObjectMotionArgs),
    dakt::array{
     SwvkDescriptorSetLayoutBinding(
       VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U, VK_SHADER_STAGE_VERTEX_BIT),
     SwvkDescriptorSetLayoutBinding(
       VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U, VK_SHADER_STAGE_VERTEX_BIT),
     SwvkDescriptorSetLayoutBinding(
       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT),
    });

  if (m_rigid_pipeline == VK_NULL_HANDLE) {
    m_rigid_pipeline = createObjectPipeline(false);
  }

  m_skinned_pipeline = createObjectPipeline(true);
}

void SwvkMetaMotionObjects::destroyPipelines() noexcept {
  const auto& vkd = m_device->vkd();

  for (const VkPipeline Pipeline : {m_pipeline, m_rigid_pipeline, m_skinned_pipeline}) {
    vkd->vkDestroyPipeline(vkd->device(), Pipeline, nullptr);
  }
}

auto SwvkMetaMotionObjects::createObjectPipeline(bool isSkinned) const -> VkPipeline {
  constexpr VkSpecializationMapEntry kEntry = {
   .constantID = 0U,
   .offset     = 0U,
   .size       = sizeof(VkBool32),
  };

  constexpr auto             kDynamicStates = dakt::to_array<VkDynamicState>({
   VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE,
   VK_DYNAMIC_STATE_CULL_MODE,
   VK_DYNAMIC_STATE_FRONT_FACE,
  });

  const VkBool32             Skinned        = isSkinned ? VK_TRUE : VK_FALSE;
  const VkSpecializationInfo SpecInfo       = {
   .mapEntryCount = 1U,
   .pMapEntries   = &kEntry,
   .dataSize      = sizeof(Skinned),
   .pData         = &Skinned,
  };

  auto viState = vk::makeStruct<VkPipelineVertexInputStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
  // Rigid objects have nothing but a position
  const uint32t Count                     = isSkinned ? kVertexBindings.size() : 1U;
  viState.vertexBindingDescriptionCount   = Count;
  viState.pVertexBindingDescriptions      = kVertexBindings.data();
  viState.vertexAttributeDescriptionCount = Count;
  viState.pVertexAttributeDescriptions    = kVertexAttributes.data();

  util::SwvkBuiltInGraphicsState state;
  state.vs               = util::SwvkBuiltInShaderStage(shaders::kObjectMotionVert, &SpecInfo);
  state.fs               = util::SwvkBuiltInShaderStage(shaders::kObjectMotionFrag, nullptr);
  state.colorFormats[0U] = kObjectFormat;
  state.viState          = &viState;
  state.dynamicStates    = kDynamicStates;
  return m_device->createBuiltInGraphicsPipeline(m_object_layout, state);
}

DAKTLIB_END_NAMESPACE_SWVK
