/// @file fake_vulkan_pipeline.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Records everything that pipelines are created with on the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_PIPELINE_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_PIPELINE_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <support/fake_vulkan_shader.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <util/library.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// Usage: call install() once before the first device is created. It installs the shader fakes as
// well. Create devices with makeDevice(). Unlike those of the shader fakes, the functions here may
// be called from several threads.
namespace test::fake::pipeline {

using SpecConstants = dakt::map<uint32t, uint32t>;

/// @brief Everything that a pipeline was created with. The pointers in the structures are stale.
struct Record {
    VkPipelineBindPoint bindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    VkPipelineLayout    layout    = VK_NULL_HANDLE;
    int32t              baseIndex = 0;
    /// Types of the structures in the @c pNext chain, in order
    dakt::vector<VkStructureType>     chain;
    VkPipelineCreateFlags2            flags        = 0U;
    VkGraphicsPipelineLibraryFlagsEXT libraryFlags = 0U;
    /// Libraries that the pipeline is linked from
    dakt::vector<VkPipeline> libraries;

    /// Specialization constants of each stage
    dakt::vector<dakt::pair<VkShaderStageFlagBits, SpecConstants>> stages;

    // Empty if the pipeline was created without the state
    dakt::optional<VkPipelineRenderingCreateInfo>          rendering;
    dakt::vector<VkFormat>                                 colorFormats;
    dakt::optional<VkSampleCountFlagBits>                  depthSamples;
    dakt::vector<VkSampleCountFlagBits>                    colorSamples;

    dakt::optional<VkPipelineVertexInputStateCreateInfo>   vertexInput;
    dakt::vector<VkVertexInputBindingDescription>          bindings;
    dakt::vector<VkVertexInputAttributeDescription>        attributes;
    dakt::vector<VkVertexInputBindingDivisorDescription>   divisors;
    dakt::optional<VkPipelineInputAssemblyStateCreateInfo> inputAssembly;

    dakt::optional<VkPipelineRasterizationStateCreateInfo> rasterization;
    dakt::optional<VkBool32>                               depthClip;
    dakt::optional<VkConservativeRasterizationModeEXT>     conservative;
    dakt::optional<VkLineRasterizationMode>                lineMode;

    dakt::optional<VkPipelineMultisampleStateCreateInfo>   multisample;
    dakt::optional<VkSampleMask>                           sampleMask;
    dakt::optional<VkPipelineDepthStencilStateCreateInfo>  depthStencil;
    dakt::optional<VkPipelineColorBlendStateCreateInfo>    colorBlend;
    dakt::vector<VkPipelineColorBlendAttachmentState>      attachments;

    dakt::vector<VkDynamicState>                           dynamicStates;
    bool                                                   hasViewport     = false;
    bool                                                   hasTessellation = false;

    /// @returns Whether a state is dynamic
    [[nodiscard]] auto isDynamic(VkDynamicState state) const -> bool {
      return dakt::ranges::find(dynamicStates, state) != dynamicStates.end();
    }

    /// @returns The multisample state, with every field 0 if there is none
    [[nodiscard]] auto multisampleState() const noexcept -> VkPipelineMultisampleStateCreateInfo {
      return multisample.value_or(vk::makeStruct<VkPipelineMultisampleStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO));
    }

    /// @returns The rasterization state, with every field 0 if there is none
    [[nodiscard]] auto rasterizationState() const noexcept
      -> VkPipelineRasterizationStateCreateInfo {
      return rasterization.value_or(vk::makeStruct<VkPipelineRasterizationStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO));
    }

    /// @returns Whether the pipeline is linked from libraries
    [[nodiscard]] auto isLinked() const noexcept -> bool { return !libraries.empty(); }
};

/// @brief What the functions were asked to do, and how they behave
struct State {
    Mutex mutex;
    /// By handle. Destroyed pipelines stay.
    dakt::map<VkPipeline, Record> records;
    /// Handles in the order of creation
    dakt::vector<VkPipeline> order;
    /// Called before a pipeline is created, without a lock. May block. Empty does nothing.
    dakt::function<void(const Record&)> onCreate;
    /// Fails the creation of the pipelines for which it returns @c true. Empty fails none.
    dakt::function<bool(const Record&)> shouldFail;

    /// Content of the pipeline cache, which a new one gets from its create info
    dakt::vector<dakt::byte> cacheData;
    /// Called when that is fetched, without a lock. May block. Empty does nothing.
    dakt::function<void()> onFetchCache;
    uint32t                cachesCreated   = 0U;
    uint32t                cachesDestroyed = 0U;
    /// How many pipelines were created with the cache
    uint32t cacheUses                      = 0U;
};

/// @returns The state of the one fake driver
inline auto state() -> State& {
  static State instance;
  return instance;
}

/// @brief Forgets everything. No pipeline may be left.
inline void reset() {
  state().records.clear();
  state().order.clear();
  state().cacheData.clear();
  state().cachesCreated   = 0U;
  state().cachesDestroyed = 0U;
  state().cacheUses       = 0U;
  state().onCreate        = {};
  state().onFetchCache    = {};
  state().shouldFail      = {};
  shader::state()         = {};
}

/// @returns What a pipeline was created with
[[nodiscard]] inline auto recordOf(VkPipeline handle) -> const Record& {
  const dakt::scoped_lock Lock(state().mutex);
  return state().records.at(handle);
}

/// @returns The last pipeline that was created
[[nodiscard]] inline auto last() -> const Record& {
  const dakt::scoped_lock Lock(state().mutex);
  return state().records.at(state().order.back());
}

/// @returns How many pipelines were created
[[nodiscard]] inline auto createdCount() -> usize {
  const dakt::scoped_lock Lock(state().mutex);
  return state().order.size();
}

/// @returns How many of the created pipelines exist
[[nodiscard]] inline auto liveCount() -> usize {
  const dakt::scoped_lock Lock(state().mutex);
  return static_cast<usize>(dakt::ranges::count_if(state().order, [](VkPipeline handle) -> bool {
    return shader::pipelineOf(handle).destroyCalls == 0;
  }));
}

/// @returns Whether a pipeline was destroyed twice
[[nodiscard]] inline auto wasDestroyedTwice() -> bool {
  const dakt::scoped_lock Lock(state().mutex);
  return dakt::ranges::any_of(state().order, [](VkPipeline handle) -> bool {
    return shader::pipelineOf(handle).destroyCalls > 1;
  });
}

namespace detail {

using descriptor::detail::copyArray;

template <typename T>
[[nodiscard]] auto findInChain(const void* next, VkStructureType type) noexcept -> const T* {
  return static_cast<const T*>(vk::scanChain(next, type));
}

inline void copyChain(Record& record, const void* next) {
  vk::iterChain(next, [&record](const VkBaseInStructure* item) -> void {
    record.chain.push_back(item->sType);
  });

  record.flags = shader::detail::getFlags(next);

  if (const auto* pInfo = findInChain<VkGraphicsPipelineLibraryCreateInfoEXT>(
        next, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT);
      pInfo != nullptr) {
    record.libraryFlags = pInfo->flags;
  }

  if (const auto* pInfo = findInChain<VkPipelineLibraryCreateInfoKHR>(
        next, VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR);
      pInfo != nullptr) {
    record.libraries = copyArray(pInfo->pLibraries, pInfo->libraryCount);
  }

  if (const auto* pInfo = findInChain<VkPipelineRenderingCreateInfo>(
        next, VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
      pInfo != nullptr) {
    record.rendering    = *pInfo;
    record.colorFormats = copyArray(pInfo->pColorAttachmentFormats, pInfo->colorAttachmentCount);
  }

  if (const auto* pInfo = findInChain<VkAttachmentSampleCountInfoAMD>(
        next, VK_STRUCTURE_TYPE_ATTACHMENT_SAMPLE_COUNT_INFO_AMD);
      pInfo != nullptr) {
    record.depthSamples = pInfo->depthStencilAttachmentSamples;
    record.colorSamples = copyArray(pInfo->pColorAttachmentSamples, pInfo->colorAttachmentCount);
  }
}

inline void copyStage(Record& record, const VkPipelineShaderStageCreateInfo& stage) {
  SpecConstants constants;

  if (const VkSpecializationInfo* pInfo = stage.pSpecializationInfo; pInfo != nullptr) {
    // Constants are 32 bits wide, one after another
    const dakt::span Data(static_cast<const uint32t*>(pInfo->pData),
                          pInfo->dataSize / sizeof(uint32t));

    for (const VkSpecializationMapEntry& entry :
         dakt::span(pInfo->pMapEntries, pInfo->mapEntryCount)) {
      constants[entry.constantID] = Data[entry.offset / entry.size];
    }
  }

  record.stages.emplace_back(stage.stage, dakt::move(constants));
}

inline void copyVertexInput(Record& record, const VkGraphicsPipelineCreateInfo& info) {
  if (info.pInputAssemblyState != nullptr) {
    record.inputAssembly = *info.pInputAssemblyState;
  }

  if (const auto* pInput = info.pVertexInputState; pInput != nullptr) {
    record.vertexInput = *pInput;
    record.bindings =
      copyArray(pInput->pVertexBindingDescriptions, pInput->vertexBindingDescriptionCount);
    record.attributes =
      copyArray(pInput->pVertexAttributeDescriptions, pInput->vertexAttributeDescriptionCount);

    if (const auto* pDivisors = findInChain<VkPipelineVertexInputDivisorStateCreateInfo>(
          pInput->pNext, VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO);
        pDivisors != nullptr) {
      record.divisors =
        copyArray(pDivisors->pVertexBindingDivisors, pDivisors->vertexBindingDivisorCount);
    }
  }
}

inline void copyRasterization(Record& record, const VkGraphicsPipelineCreateInfo& info) {
  const auto* pState = info.pRasterizationState;

  if (pState == nullptr) {
    return;
  }

  record.rasterization = *pState;

  if (const auto* pClip = findInChain<VkPipelineRasterizationDepthClipStateCreateInfoEXT>(
        pState->pNext, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT);
      pClip != nullptr) {
    record.depthClip = pClip->depthClipEnable;
  }

  if (const auto* pMode = findInChain<VkPipelineRasterizationConservativeStateCreateInfoEXT>(
        pState->pNext, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT);
      pMode != nullptr) {
    record.conservative = pMode->conservativeRasterizationMode;
  }

  if (const auto* pLine = findInChain<VkPipelineRasterizationLineStateCreateInfo>(
        pState->pNext, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO);
      pLine != nullptr) {
    record.lineMode = pLine->lineRasterizationMode;
  }
}

inline void copyOutput(Record& record, const VkGraphicsPipelineCreateInfo& info) {
  if (info.pMultisampleState != nullptr) {
    record.multisample = *info.pMultisampleState;

    if (info.pMultisampleState->pSampleMask != nullptr) {
      record.sampleMask = *info.pMultisampleState->pSampleMask;
    }
  }

  if (info.pDepthStencilState != nullptr) {
    record.depthStencil = *info.pDepthStencilState;
  }

  if (info.pColorBlendState != nullptr) {
    record.colorBlend = *info.pColorBlendState;
    record.attachments =
      copyArray(info.pColorBlendState->pAttachments, info.pColorBlendState->attachmentCount);
  }
}

/// @returns The only pipeline cache
[[nodiscard]] inline auto cacheHandle() -> VkPipelineCache {
  return static_cast<VkPipelineCache>(static_cast<void*>(&state().cacheData));
}

/// @brief Calls the function of the shader fakes and stores the record of a new pipeline
template <typename Info, typename Fn>
[[nodiscard]] auto create(Record record, const Info* info, VkPipeline* out, const Fn& fn)
  -> VkResult {
  if (state().onCreate) {
    state().onCreate(record);
  }

  const dakt::scoped_lock Lock(state().mutex);

  if (state().shouldFail && state().shouldFail(record)) {
    *out = VK_NULL_HANDLE;
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }

  const VkResult Result = fn(nullptr, VK_NULL_HANDLE, 1U, info, nullptr, out);

  if (Result == VK_SUCCESS) {
    state().records.insert_or_assign(*out, dakt::move(record));
    state().order.push_back(*out);
  }

  return Result;
}

VKAPI_ATTR inline auto VKAPI_CALL
createGraphicsPipelines(VkDevice /*device*/,
                        VkPipelineCache cache,
                        uint32t /*count*/,
                        const VkGraphicsPipelineCreateInfo* info,
                        const VkAllocationCallbacks* /*allocator*/,
                        VkPipeline* out) -> VkResult {
  if (cache == cacheHandle()) {
    const dakt::scoped_lock Lock(state().mutex);
    state().cacheUses += 1U;
  }

  Record record;
  record.layout          = info->layout;
  record.baseIndex       = info->basePipelineIndex;
  record.hasViewport     = info->pViewportState != nullptr;
  record.hasTessellation = info->pTessellationState != nullptr;

  copyChain(record, info->pNext);
  copyVertexInput(record, *info);
  copyRasterization(record, *info);
  copyOutput(record, *info);

  for (const VkPipelineShaderStageCreateInfo& stage : dakt::span(info->pStages, info->stageCount)) {
    copyStage(record, stage);
  }

  if (info->pDynamicState != nullptr) {
    record.dynamicStates =
      copyArray(info->pDynamicState->pDynamicStates, info->pDynamicState->dynamicStateCount);
  }

  return create(dakt::move(record), info, out, &shader::detail::createGraphicsPipelines);
}

VKAPI_ATTR inline auto VKAPI_CALL createComputePipelines(VkDevice /*device*/,
                                                         VkPipelineCache /*cache*/,
                                                         uint32t /*count*/,
                                                         const VkComputePipelineCreateInfo* info,
                                                         const VkAllocationCallbacks* /*allocator*/,
                                                         VkPipeline* out) -> VkResult {
  Record record;
  record.bindPoint = VK_PIPELINE_BIND_POINT_COMPUTE;
  record.layout    = info->layout;
  record.baseIndex = info->basePipelineIndex;

  copyChain(record, info->pNext);
  copyStage(record, info->stage);

  return create(dakt::move(record), info, out, &shader::detail::createComputePipelines);
}

VKAPI_ATTR inline auto VKAPI_CALL createPipelineCache(VkDevice /*device*/,
                                                      const VkPipelineCacheCreateInfo* info,
                                                      const VkAllocationCallbacks* /*allocator*/,
                                                      VkPipelineCache* out) -> VkResult {
  const dakt::scoped_lock Lock(state().mutex);
  state().cacheData      = copyArray(static_cast<const dakt::byte*>(info->pInitialData),
                                     static_cast<uint32t>(info->initialDataSize));
  state().cachesCreated += 1U;
  *out                   = cacheHandle();
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyPipelineCache(VkDevice /*device*/,
                                                       VkPipelineCache cache,
                                                       const VkAllocationCallbacks* /*allocator*/) {
  const dakt::scoped_lock Lock(state().mutex);
  state().cachesDestroyed += cache != VK_NULL_HANDLE ? 1U : 0U;
}

VKAPI_ATTR inline auto VKAPI_CALL getPipelineCacheData(VkDevice /*device*/,
                                                       VkPipelineCache /*cache*/,
                                                       size_t* size,
                                                       void*   data) -> VkResult {
  if (data != nullptr && state().onFetchCache) {
    state().onFetchCache();
  }

  const dakt::scoped_lock Lock(state().mutex);

  if (data == nullptr) {
    *size = state().cacheData.size();
    return VK_SUCCESS;
  }

  const usize Count = dakt::min(*size, state().cacheData.size());
  dakt::ranges::copy(dakt::span(state().cacheData).first(Count),
                     dakt::span(static_cast<dakt::byte*>(data), Count).begin());
  *size = Count;
  return Count < state().cacheData.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyPipeline(VkDevice                     device,
                                                  VkPipeline                   pipeline,
                                                  const VkAllocationCallbacks* allocator) {
  const dakt::scoped_lock Lock(state().mutex);
  shader::detail::destroyPipeline(device, pipeline, allocator);
}

inline void adjustFeatures(VkPhysicalDeviceFeatures2& features) {
  shader::detail::adjustFeatures(features);

  if (auto* pDivisor = findStruct<VkPhysicalDeviceVertexAttributeDivisorFeatures>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES);
      pDivisor != nullptr) {
    pDivisor->vertexAttributeInstanceRateDivisor = VK_TRUE;
  }
}

/// Every format can be a render target or a depth buffer
VKAPI_ATTR inline void VKAPI_CALL getTargetFormatProperties(VkPhysicalDevice     device,
                                                            VkFormat             format,
                                                            VkFormatProperties2* out) {
  fake::detail::getPhysicalDeviceFormatProperties2(device, format, out);

  if (auto* pProperties =
        findStruct<VkFormatProperties3>(out->pNext, VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3);
      pProperties != nullptr) {
    pProperties->optimalTilingFeatures |=
      VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT;
  }
}

VKAPI_ATTR inline auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  return dakt::string_view(name) == "vkGetPhysicalDeviceFormatProperties2"
           ? util::functionCast<PFN_vkVoidFunction>(&getTargetFormatProperties)
           : descriptor_info::getInstanceProcAddr(instance, name);
}

} // namespace detail

/// @brief Adds the functions to the fake driver, including those of @ref shader. Call it once,
///        before a device is created.
inline void install() {
  using util::functionCast;

  // The first function of a name wins, so these hide those of the shader fakes
  // clang-format off
  addDeviceFunctions(dakt::to_array<FunctionEntry>({
    {"vkCreateGraphicsPipelines", functionCast<PFN_vkVoidFunction>(&detail::createGraphicsPipelines)},
    {"vkCreateComputePipelines", functionCast<PFN_vkVoidFunction>(&detail::createComputePipelines)},
    {"vkDestroyPipeline", functionCast<PFN_vkVoidFunction>(&detail::destroyPipeline)},
    {"vkCreatePipelineCache", functionCast<PFN_vkVoidFunction>(&detail::createPipelineCache)},
    {"vkDestroyPipelineCache", functionCast<PFN_vkVoidFunction>(&detail::destroyPipelineCache)},
    {"vkGetPipelineCacheData", functionCast<PFN_vkVoidFunction>(&detail::getPipelineCacheData)},
  }));
  // clang-format on

  shader::install();
}

/// @brief Optional features of a fake device
struct Options {
    descriptor::Model model             = descriptor::Model::kLegacy;
    bool              pipelineLibraries = true;
    bool              dynamicState3     = false;
    bool              sampleLocations   = false;
    bool              divisor           = false;
    bool              mixedSamples      = false;
    /// Whether formats can be render targets, which known pipelines are checked for
    bool        targetFormats           = false;
    const char* config                  = nullptr;
};

/// @brief Creates a fake device and forgets everything about the previous one
[[nodiscard]] inline auto makeDevice(const Options& options = {}) -> Rc<SwvkDevice> {
  reset();
  shader::state().dynamicState3   = options.dynamicState3;
  shader::state().sampleLocations = options.sampleLocations;

  Device physical;
  shader::useModel(physical, options.model, options.pipelineLibraries);

  physical.adjustFeatures = &detail::adjustFeatures;

  if (options.divisor) {
    physical.extensions.emplace_back(VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
  }

  if (options.mixedSamples) {
    physical.extensions.emplace_back(VK_NV_FRAMEBUFFER_MIXED_SAMPLES_EXTENSION_NAME);
  }

  driver().devices = {physical};

  ::SetEnvironmentVariableA("SWVK_CONFIG", options.config);

  const Rc<SwvkInstance> Instance = makeRc<SwvkInstance>(
    SwvkInstanceFlag::kClientApiIsD3D9,
    options.targetFormats ? &detail::getInstanceProcAddr : &descriptor_info::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @brief A shader with any metadata. Its code is its stage.
class TestShader final : public SwvkShader {

  public:
    /// @param metadata The metadata
    /// @param name Debug name
    /// @param storage Whether the shader writes a storage buffer
    explicit TestShader(SwvkShaderMetadata metadata,
                        dakt::string       name    = "shader",
                        bool               storage = false)
        : m_info(dakt::move(metadata))
        , m_name(dakt::move(name))
        , m_storage(storage) {}

    [[nodiscard]] auto getLayout() -> SwvkPipelineLayoutBuilder override {
      SwvkBindingInfo binding;
      binding.descriptorType =
        m_storage ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
      binding.viewType = m_storage ? VK_IMAGE_VIEW_TYPE_MAX_ENUM : VK_IMAGE_VIEW_TYPE_2D;
      binding.access   = m_storage ? VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
                                   : VkAccessFlags{VK_ACCESS_SHADER_READ_BIT};

      SwvkPipelineLayoutBuilder result(m_info.stage);
      result.addBindings(dakt::array{SwvkShaderDescriptor(binding, m_info.stage)});
      return result;
    }

    [[nodiscard]] auto getShaderMetadata() -> SwvkShaderMetadata override { return m_info; }

    void               compile() override {}

    [[nodiscard]] auto getCode(const SwvkShaderBindingMap* /*bindings*/,
                               const SwvkShaderLinkage* linkage) -> SpirvCodeBuffer override {
      if (linkage != nullptr) {
        const dakt::scoped_lock Lock(m_mutex);
        m_linkage = *linkage;
      }

      SpirvCodeBuffer code;
      code.putWord(m_info.stage);
      return code;
    }

    void               dump(dakt::ostream& outputStream) override { outputStream << m_name; }

    [[nodiscard]] auto debugName() -> dakt::string override { return m_name; }

    /// @returns The state that the code was last created for, or nothing
    [[nodiscard]] auto linkage() -> dakt::optional<SwvkShaderLinkage> {
      const dakt::scoped_lock Lock(m_mutex);
      return m_linkage;
    }

  private:
    SwvkShaderMetadata                m_info;
    dakt::string                      m_name;
    bool                              m_storage = false;

    Mutex                             m_mutex;
    dakt::optional<SwvkShaderLinkage> m_linkage;
};

} // namespace test::fake::pipeline

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_PIPELINE_HXX
