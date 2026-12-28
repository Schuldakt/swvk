/// @file shader.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Shader objects, their metadata and pipeline libraries
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <swtor-vk/compute.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_io.hxx>
#include <swtor-vk/shaders/dummy_frag.hxx>
#include <util/bit.hxx>
#include <util/env.hxx>
#include <util/error.hxx>
#include <util/small_vector.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for the error messages)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Largest number of vertices of a tessellation patch
constexpr uint32t kMaxPatchVertexCount = 32U;
/// Number of dynamic states handled without a heap allocation
constexpr usize kEmbeddedDynamicStates = 16U;
/// Name of the entry point of every shader
constexpr const char* kEntryPointName  = "main";

using DynamicStateList                 = SmallVector<VkDynamicState, kEmbeddedDynamicStates>;

/// @returns A new cookie for each call, starting at 1
auto nextShaderCookie() noexcept -> uint32t {
  static dakt::atomic<uint32t> lastCookie = {0U};
  return ++lastCookie;
}

/// @returns Whether two component mappings are written the same way
auto isSameMapping(const VkComponentMapping& a, const VkComponentMapping& b) noexcept -> bool {
  return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

/// @returns The create info for a list of dynamic states, which has to outlive it
auto makeDynamicStateInfo(const DynamicStateList& states) noexcept
  -> VkPipelineDynamicStateCreateInfo {
  auto info = vk::makeStruct<VkPipelineDynamicStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
  info.dynamicStateCount = static_cast<uint32t>(states.size());
  info.pDynamicStates    = states.data();
  return info;
}

} // namespace

auto SwvkShaderLinkage::eq(const SwvkShaderLinkage& other) const noexcept -> bool {
  bool equal = fsDualSrcBlend
               == other.fsDualSrcBlend
               && fsFlatShading
               == other.fsFlatShading
               && sampleLocations
               == other.sampleLocations
               && semanticIo
               == other.semanticIo
               && prevStageOutputs.getVarCount()
               == other.prevStageOutputs.getVarCount();

  for (uint32t i = 0U; equal && i < prevStageOutputs.getVarCount(); i++) {
    equal = prevStageOutputs.getVar(i).eq(other.prevStageOutputs.getVar(i));
  }

  return equal && dakt::ranges::equal(rtSwizzles, other.rtSwizzles, isSameMapping);
}

auto SwvkShaderLinkage::hash() const noexcept -> usize {
  SwvkHashState state;
  state.add(static_cast<usize>(fsDualSrcBlend));
  state.add(static_cast<usize>(fsFlatShading));
  state.add(static_cast<usize>(sampleLocations));
  state.add(static_cast<usize>(semanticIo));

  for (uint32t i = 0U; i < prevStageOutputs.getVarCount(); i++) {
    state.add(prevStageOutputs.getVar(i).hash());
  }

  for (const VkComponentMapping& mapping : rtSwizzles) {
    state.add(static_cast<usize>(mapping.r));
    state.add(static_cast<usize>(mapping.g));
    state.add(static_cast<usize>(mapping.b));
    state.add(static_cast<usize>(mapping.a));
  }

  return state.value();
}

SwvkShader::SwvkShader() noexcept
    : m_cookie(nextShaderCookie()) {
}

void SwvkShader::initMetadata() {
  // This may convert the shader. Not with the lock: a thread that waits for the lock could not
  // speed up the one that converts.
  SwvkShaderMetadata      metadata = getShaderMetadata();

  const dakt::scoped_lock Lock(m_metadata_mutex);

  if (!m_has_metadata.load(dakt::memory_order_relaxed)) {
    m_metadata = dakt::move(metadata);
    m_has_metadata.store(true, dakt::memory_order_release);
  }
}

auto SwvkShader::getShaderDumpPath() -> const dakt::string& {
  static const dakt::string kPath = env::getEnvVar("SWVK_SHADER_DUMP_PATH");
  return kPath;
}

SwvkShaderStageInfo::SwvkShaderStageInfo(const SwvkDevice*         device,
                                         const SwvkPipelineLayout* layout) {
  if (device->canUseDescriptorHeap()) {
    m_mapping = layout->getMappingInfo();
    m_next    = &m_mapping;
  }
}

void SwvkShaderStageInfo::addStage(VkShaderStageFlagBits       stage,
                                   SpirvCodeBuffer&&           code,
                                   const VkSpecializationInfo* specInfo) {
  Module& module           = m_modules.at(m_stage_infos.size());

  // Take ownership of the SPIR-V code buffer
  module.code              = dakt::move(code);

  module.codeInfo.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  module.codeInfo.pNext    = m_next;
  module.codeInfo.codeSize = module.code.size();
  module.codeInfo.pCode    = module.code.data();

  addStageInfo(stage, &module.codeInfo, specInfo);
}

void SwvkShaderStageInfo::addStage(VkShaderStageFlagBits              stage,
                                   const VkShaderModuleIdentifierEXT& identifier,
                                   const VkSpecializationInfo*        specInfo) {
  Module& module    = m_modules.at(m_stage_infos.size());
  module.identifier = identifier;

  module.identifierInfo.sType =
    VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT;
  module.identifierInfo.pNext = m_next;
  module.identifierInfo.identifierSize =
    dakt::min(identifier.identifierSize, VK_MAX_SHADER_MODULE_IDENTIFIER_SIZE_EXT);
  module.identifierInfo.pIdentifier = dakt::span(module.identifier.identifier).data();

  addStageInfo(stage, &module.identifierInfo, specInfo);
}

void SwvkShaderStageInfo::addStageInfo(VkShaderStageFlagBits       stage,
                                       const void*                 next,
                                       const VkSpecializationInfo* specInfo) {
  auto info = vk::makeStruct<VkPipelineShaderStageCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
  info.pNext               = next;
  info.stage               = stage;
  info.pName               = kEntryPointName;
  info.pSpecializationInfo = specInfo;

  m_stage_infos.push_back(info);
}

auto SwvkShaderPipelineLibraryKey::findShader(VkShaderStageFlagBits stage) const -> SwvkShader* {
  for (const Rc<SwvkShader>& shader : m_shaders) {
    if (shader->metadata().stage == stage) {
      return shader.ptr();
    }
  }

  return nullptr;
}

auto SwvkShaderPipelineLibraryKey::findLastPreRasterShader() const -> SwvkShader* {
  SwvkShader* pResult = nullptr;

  for (const Rc<SwvkShader>& shader : m_shaders) {
    const VkShaderStageFlagBits Stage = shader->metadata().stage;

    if (Stage
        < VK_SHADER_STAGE_FRAGMENT_BIT
        && (pResult == nullptr || Stage > pResult->metadata().stage)) {
      pResult = shader.ptr();
    }
  }

  return pResult;
}

auto SwvkShaderPipelineLibraryKey::hasRasterizerDiscard() const -> bool {
  SwvkShader* pLast = findLastPreRasterShader();
  return pLast != nullptr && !pLast->metadata().flags.test(SwvkShaderFlag::kExportsPosition);
}

void SwvkShaderPipelineLibraryKey::addShader(Rc<SwvkShader> shader) {
  m_shaders.push_back(dakt::move(shader));
}

auto SwvkShaderPipelineLibraryKey::eq(const SwvkShaderPipelineLibraryKey& other) const noexcept
  -> bool {
  bool equal = m_shaders.size() == other.m_shaders.size() && m_constants == other.m_constants;

  for (usize i = 0U; equal && i < m_shaders.size(); i++) {
    equal = m_shaders[i] == other.m_shaders[i];
  }

  return equal;
}

auto SwvkShaderPipelineLibraryKey::hash() const noexcept -> usize {
  SwvkHashState state;

  for (const Rc<SwvkShader>& shader : m_shaders) {
    state.add(shader->getCookie());
  }

  if (m_constants) {
    for (const uint32t Value : *m_constants) {
      state.add(Value);
    }
  }

  return state.value();
}

SwvkShaderPipelineLibrary::SwvkShaderPipelineLibrary(SwvkDevice*                  device,
                                                     SwvkPipelineLayoutFactory*   factory,
                                                     SwvkPipelineStats*           stats,
                                                     SwvkShaderPipelineLibraryKey key)
    : m_device(device)
    , m_factory(factory)
    , m_stats(stats)
    , m_shaders(dakt::move(key)) {
}

SwvkShaderPipelineLibrary::~SwvkShaderPipelineLibrary() {
  destroyShaderPipelineLocked();
}

auto SwvkShaderPipelineLibrary::getModuleIdentifier(VkShaderStageFlagBits stage)
  -> VkShaderModuleIdentifierEXT {
  const dakt::scoped_lock      Lock(m_identifier_mutex);
  VkShaderModuleIdentifierEXT& identifier = getShaderIdentifier(stage);

  if (identifier.identifierSize == 0U) {
    // Unfortunate, but we'll have to decode the shader code here to retrieve the identifier
    generateModuleIdentifierLocked(identifier, getShaderCode(stage));
  }

  return identifier;
}

auto SwvkShaderPipelineLibrary::acquirePipelineHandle() -> SwvkShaderPipelineLibraryHandle {
  const auto Lock = lockAndHurry(m_mutex, m_priority);

  if (m_device->mustTrackPipelineLifetime()) {
    m_use_count += 1U;
  }

  if (!m_pipeline) {
    const BackgroundWork Work(m_priority);
    m_is_started.store(true);

    try {
      m_pipeline = compileShaderPipelineLocked();
    } catch (...) {
      finish();
      throw;
    }

    finish();
  }

  return *m_pipeline;
}

void SwvkShaderPipelineLibrary::releasePipelineHandle() {
  if (m_device->mustTrackPipelineLifetime()) {
    const dakt::scoped_lock Lock(m_mutex);
    m_use_count -= 1U;

    if (m_use_count == 0U) {
      destroyShaderPipelineLocked();
    }
  }
}

void SwvkShaderPipelineLibrary::compilePipeline() {
  const dakt::scoped_lock Lock(m_mutex);

  // Skip if a pipeline has already been compiled
  if (m_compiled_once) {
    return;
  }

  const BackgroundWork Work(m_priority);
  m_is_started.store(true);

  // Compile the pipeline with default args
  SwvkShaderPipelineLibraryHandle pipeline;

  try {
    pipeline = compileShaderPipelineLocked();
  } catch (...) {
    // Whoever waits for the pipeline runs into the same problem, but must not wait forever
    finish();
    throw;
  }

  finish();

  if (pipeline.handle == VK_NULL_HANDLE) {
    return;
  }

  if (m_device->mustTrackPipelineLifetime() || !mustKeepPipeline()) {
    // Destroy the pipeline immediately in order to save memory. It comes back from the driver's
    // pipeline cache once something is drawn with it.
    const auto& vkd = m_device->vkd();
    vkd->vkDestroyPipeline(vkd->device(), pipeline.handle, nullptr);
  } else {
    // Write back pipeline handle for future use
    m_pipeline = pipeline;
  }
}

auto SwvkShaderPipelineLibrary::mustKeepPipeline() const noexcept -> bool {
  // Without a cache of our own, the driver may have to compile everything again. If somebody waits
  // for the library already, it is needed in a moment.
  return m_device->config().keepUnusedLibraries
         || m_factory->getDriverCache()
         == VK_NULL_HANDLE
         || m_priority.isUrgent();
}

void SwvkShaderPipelineLibrary::finish() noexcept {
  m_is_finished.store(true);
  m_stats->notifyProgress();
}

void SwvkShaderPipelineLibrary::destroyShaderPipelineLocked() noexcept {
  if (m_pipeline && m_pipeline->handle != VK_NULL_HANDLE) {
    const auto& vkd = m_device->vkd();
    vkd->vkDestroyPipeline(vkd->device(), m_pipeline->handle, nullptr);
  }

  m_pipeline.reset();
}

auto SwvkShaderPipelineLibrary::compileShaderPipelineLocked() -> SwvkShaderPipelineLibraryHandle {
  compileShaders();

  // Increment stat counter the first time this shader pipeline gets compiled successfully
  const bool bCompiledBefore = dakt::exchange(m_compiled_once, true);

  if (!bCompiledBefore) {
    if (m_shaders.findShader(VK_SHADER_STAGE_COMPUTE_BIT) != nullptr) {
      m_stats->numComputePipelines += 1U;
    } else {
      m_stats->numGraphicsLibraries += 1U;
    }
  }

  if (!canCreatePipelineLibrary()) {
    return {};
  }

  notifyLibraryCompile();

  // If this is not the first time we're compiling the pipeline, try to get a cache hit using the
  // shader module identifier so that we don't have to decompress our SPIR-V shader again.
  SwvkShaderPipelineLibraryHandle pipeline;

  if (bCompiledBefore && canUsePipelineCacheControl()) {
    pipeline = compileShaderPipeline(VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT);
  }

  if (pipeline.handle == VK_NULL_HANDLE) {
    pipeline = compileShaderPipeline(0U);
  }

  return pipeline;
}

auto SwvkShaderPipelineLibrary::compileShaderPipeline(VkPipelineCreateFlags2 flags)
  -> SwvkShaderPipelineLibraryHandle {
  SwvkShaderStageInfo      stageInfo(m_device, getPipelineLibraryLayout());
  const VkShaderStageFlags StageMask = getShaderStages();

  // Has to exist until the pipeline is created
  SwvkPipelineSpecConstantState constants;

  if (const auto& values = m_shaders.getSpecConstants(); values) {
    constants = SwvkPipelineSpecConstantState(m_shaders.getShader(0U)->metadata().specConstantMask,
                                              {*values});

    // They refer to the object that was copied
    constants.scInfo.pMapEntries = constants.scConstantMap.data();
    constants.scInfo.pData       = constants.scConstantData.data();
  }

  const VkSpecializationInfo* pConstants =
    constants.scInfo.mapEntryCount != 0U ? &constants.scInfo : nullptr;

  {
    const dakt::scoped_lock Lock(m_identifier_mutex);

    for (const uint32t Index : bit::BitMask(uint32t{StageMask})) {
      if (!addShaderStageLocked(
            stageInfo, static_cast<VkShaderStageFlagBits>(1U << Index), flags, pConstants)) {
        return {};
      }
    }
  }

  VkPipeline Pipeline = VK_NULL_HANDLE;

  if ((StageMask & VK_SHADER_STAGE_VERTEX_BIT) != 0U) {
    Pipeline = compileVertexShaderPipeline(stageInfo, flags);
  } else if ((StageMask & VK_SHADER_STAGE_FRAGMENT_BIT) != 0U) {
    Pipeline = compileFragmentShaderPipeline(stageInfo, flags);
  } else if ((StageMask & VK_SHADER_STAGE_COMPUTE_BIT) != 0U) {
    Pipeline = compileComputeShaderPipeline(stageInfo, flags);
  }

  if (Pipeline == VK_NULL_HANDLE) {
    return {};
  }

  return {.handle = Pipeline, .linkFlags = flags};
}

auto SwvkShaderPipelineLibrary::addShaderStageLocked(SwvkShaderStageInfo&        stageInfo,
                                                     VkShaderStageFlagBits       stage,
                                                     VkPipelineCreateFlags2      flags,
                                                     const VkSpecializationInfo* specInfo) -> bool {
  VkShaderModuleIdentifierEXT& identifier = getShaderIdentifier(stage);

  if ((flags & VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) != 0U) {
    // Fail if we have no identifier for whatever reason, caller should fall back to the slow path
    // if this happens
    if (identifier.identifierSize == 0U) {
      return false;
    }

    stageInfo.addStage(stage, identifier, specInfo);
    return true;
  }

  // Decompress code and generate identifier as needed
  SpirvCodeBuffer spirvCode = getShaderCode(stage);

  if (identifier.identifierSize == 0U) {
    generateModuleIdentifierLocked(identifier, spirvCode);
  }

  stageInfo.addStage(stage, dakt::move(spirvCode), specInfo);
  return true;
}

auto SwvkShaderPipelineLibrary::compileVertexShaderPipeline(const SwvkShaderStageInfo& stageInfo,
                                                            VkPipelineCreateFlags2     flags) const
  -> VkPipeline {
  const auto& vkd = m_device->vkd();

  const bool  bDynamicDepthClip =
    m_device->features().extExtendedDynamicState3.extendedDynamicState3DepthClipEnable != VK_FALSE;

  // Check whether the shader configuration supports rasterization. Behaviour must be consistent
  // with monolithic pipelines.
  const bool bRasterizerDiscard = m_shaders.hasRasterizerDiscard();

  // Set up dynamic state. We do not know any pipeline state at this time, so make as much state
  // dynamic as we can.
  DynamicStateList dynamicStates;

  if (!bRasterizerDiscard) {
    dynamicStates = {
     VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
     VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
     VK_DYNAMIC_STATE_DEPTH_BIAS,
     VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
     VK_DYNAMIC_STATE_CULL_MODE,
     VK_DYNAMIC_STATE_FRONT_FACE,
    };

    if (bDynamicDepthClip) {
      dynamicStates.push_back(VK_DYNAMIC_STATE_DEPTH_CLIP_ENABLE_EXT);
    }
  }

  const VkPipelineDynamicStateCreateInfo DyInfo = makeDynamicStateInfo(dynamicStates);

  // If a tessellation control shader is present, grab the patch vertex count
  auto tsInfo = vk::makeStruct<VkPipelineTessellationStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO);

  SwvkShader* pTcs = m_shaders.findShader(VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT);

  if (pTcs != nullptr) {
    tsInfo.patchControlPoints = pTcs->metadata().patchVertexCount;
  }

  // All viewport state is dynamic, so we do not need to initialize this.
  const auto VpInfo = vk::makeStruct<VkPipelineViewportStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);

  // Set up rasterizer state. Depth bias, cull mode and front face are all dynamic. Do not support
  // any polygon modes other than FILL.
  auto rsDepthClipInfo = vk::makeStruct<VkPipelineRasterizationDepthClipStateCreateInfoEXT>(
    VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT);
  rsDepthClipInfo.depthClipEnable = VK_TRUE;

  auto rsInfo                     = vk::makeStruct<VkPipelineRasterizationStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
  rsInfo.depthClampEnable        = VK_TRUE;
  rsInfo.rasterizerDiscardEnable = bRasterizerDiscard ? VK_TRUE : VK_FALSE;
  rsInfo.polygonMode             = VK_POLYGON_MODE_FILL;
  rsInfo.lineWidth               = 1.0F;

  // Only use the fixed depth clip state if we can't make it dynamic
  if (!bDynamicDepthClip) {
    rsInfo.pNext = &rsDepthClipInfo;
  }

  // Only the view mask is used as input, and since we do not use MultiView, it is always 0
  const auto RtInfo =
    vk::makeStruct<VkPipelineRenderingCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);

  auto flagsInfo = vk::makeStruct<VkPipelineCreateFlags2CreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO);
  flagsInfo.pNext = &RtInfo;
  flagsInfo.flags = VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR | getBindingModelFlags() | flags;

  auto libInfo    = vk::makeStruct<VkGraphicsPipelineLibraryCreateInfoEXT>(
    VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT);
  libInfo.pNext = &flagsInfo;
  libInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT;

  auto info =
    vk::makeStruct<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
  info.pNext               = &libInfo;
  info.stageCount          = static_cast<uint32t>(stageInfo.getStageInfos().size());
  info.pStages             = stageInfo.getStageInfos().data();
  info.pTessellationState  = pTcs != nullptr ? &tsInfo : nullptr;
  info.pViewportState      = &VpInfo;
  info.pRasterizationState = &rsInfo;
  info.pDynamicState       = &DyInfo;
  info.layout              = getPipelineLibraryLayout()->getPipelineLayout();
  info.basePipelineIndex   = -1;

  const LowPriorityScope Low;

  VkPipeline             Pipeline = VK_NULL_HANDLE;
  const VkResult         Result   = vkd->vkCreateGraphicsPipelines(
    vkd->device(), m_factory->getDriverCache(), 1U, &info, nullptr, &Pipeline);

  if (Result != VK_SUCCESS && Result != VK_PIPELINE_COMPILE_REQUIRED) {
    Logger::error(
      str::format("SwvkShaderPipelineLibrary: Failed to create vertex shader pipeline: ", Result));
  }

  return Result == VK_SUCCESS ? Pipeline : VK_NULL_HANDLE;
}

auto SwvkShaderPipelineLibrary::compileFragmentShaderPipeline(const SwvkShaderStageInfo& stageInfo,
                                                              VkPipelineCreateFlags2 flags) const
  -> VkPipeline {
  const auto&               vkd           = m_device->vkd();
  const SwvkDeviceFeatures& features      = m_device->features();
  const auto&               dynamicState3 = features.extExtendedDynamicState3;

  // Set up dynamic state. We do not know any pipeline state at this time, so make as much state
  // dynamic as we can.
  DynamicStateList dynamicStates          = {
   VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
   VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
   VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
   VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
   VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
   VK_DYNAMIC_STATE_STENCIL_REFERENCE,
   VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
   VK_DYNAMIC_STATE_STENCIL_OP,
  };

  if (features.core.features.depthBounds != VK_FALSE) {
    dynamicStates.push_back(VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE);
    dynamicStates.push_back(VK_DYNAMIC_STATE_DEPTH_BOUNDS);
  }

  SwvkShader*           pFs     = m_shaders.findShader(VK_SHADER_STAGE_FRAGMENT_BIT);
  const SwvkShaderFlags FsFlags = pFs != nullptr ? pFs->metadata().flags : SwvkShaderFlags();

  const bool            bHasSampleRateShading = FsFlags.test(SwvkShaderFlag::kHasSampleRateShading);
  const bool            bHasDynamicMultisampleState =
    bHasSampleRateShading
    && dynamicState3.extendedDynamicState3RasterizationSamples
    != VK_FALSE
    && dynamicState3.extendedDynamicState3SampleMask
    != VK_FALSE;

  if (bHasDynamicMultisampleState) {
    dynamicStates.push_back(VK_DYNAMIC_STATE_RASTERIZATION_SAMPLES_EXT);
    dynamicStates.push_back(VK_DYNAMIC_STATE_SAMPLE_MASK_EXT);

    if (!FsFlags.test(SwvkShaderFlag::kExportsSampleMask)
        && dynamicState3.extendedDynamicState3AlphaToCoverageEnable
        != VK_FALSE) {
      dynamicStates.push_back(VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT);
    }
  }

  if (m_device->canUseSampleLocations(0U)) {
    dynamicStates.push_back(VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_ENABLE_EXT);
    dynamicStates.push_back(VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_EXT);
  }

  const VkPipelineDynamicStateCreateInfo DyInfo = makeDynamicStateInfo(dynamicStates);

  // Set up multisample state. If sample shading is enabled, assume that we only have one sample
  // enabled, with a non-zero sample mask and no alpha-to-coverage.
  const VkSampleMask MsSampleMask               = 1U;

  auto               msInfo = vk::makeStruct<VkPipelineMultisampleStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
  msInfo.sampleShadingEnable = VK_TRUE;
  msInfo.minSampleShading    = 1.0F;

  if (!bHasDynamicMultisampleState) {
    msInfo.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    msInfo.pSampleMask          = &MsSampleMask;
  }

  // All depth-stencil state is dynamic, so no need to initialize this. Depth bounds testing is
  // disabled on devices which don't support it.
  const auto DsInfo = vk::makeStruct<VkPipelineDepthStencilStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);

  // Only the view mask is used as input, and since we do not use MultiView, it is always 0
  const auto RtInfo =
    vk::makeStruct<VkPipelineRenderingCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);

  auto flagsInfo = vk::makeStruct<VkPipelineCreateFlags2CreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO);
  flagsInfo.pNext = &RtInfo;
  flagsInfo.flags = VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR | getBindingModelFlags() | flags;

  auto libInfo    = vk::makeStruct<VkGraphicsPipelineLibraryCreateInfoEXT>(
    VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT);
  libInfo.pNext = &flagsInfo;
  libInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;

  auto info =
    vk::makeStruct<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
  info.pNext              = &libInfo;
  info.stageCount         = static_cast<uint32t>(stageInfo.getStageInfos().size());
  info.pStages            = stageInfo.getStageInfos().data();
  info.pMultisampleState  = bHasSampleRateShading ? &msInfo : nullptr;
  info.pDepthStencilState = &DsInfo;
  info.pDynamicState      = &DyInfo;
  info.layout             = getPipelineLibraryLayout()->getPipelineLayout();
  info.basePipelineIndex  = -1;

  const LowPriorityScope Low;

  VkPipeline             Pipeline = VK_NULL_HANDLE;
  const VkResult         Result   = vkd->vkCreateGraphicsPipelines(
    vkd->device(), m_factory->getDriverCache(), 1U, &info, nullptr, &Pipeline);

  if (Result
      != VK_SUCCESS
      && (flags & VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT)
      == 0U) {
    Logger::error(str::format(
      "SwvkShaderPipelineLibrary: Failed to create fragment shader pipeline: ", Result));
  }

  return Result == VK_SUCCESS ? Pipeline : VK_NULL_HANDLE;
}

auto SwvkShaderPipelineLibrary::compileComputeShaderPipeline(const SwvkShaderStageInfo& stageInfo,
                                                             VkPipelineCreateFlags2     flags) const
  -> VkPipeline {
  const auto& vkd = m_device->vkd();

  // Compile the compute pipeline as normal
  auto flagsInfo  = vk::makeStruct<VkPipelineCreateFlags2CreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO);
  flagsInfo.flags = getBindingModelFlags() | flags;

  auto info =
    vk::makeStruct<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
  info.stage             = stageInfo.getStageInfos().front();
  info.layout            = getPipelineLibraryLayout()->getPipelineLayout();
  info.basePipelineIndex = -1;

  if (flagsInfo.flags != 0U) {
    info.pNext = &flagsInfo;
  }

  const LowPriorityScope Low;

  VkPipeline             Pipeline = VK_NULL_HANDLE;
  const VkResult         Result   = vkd->vkCreateComputePipelines(
    vkd->device(), m_factory->getDriverCache(), 1U, &info, nullptr, &Pipeline);

  if (Result != VK_SUCCESS && Result != VK_PIPELINE_COMPILE_REQUIRED) {
    Logger::error(
      str::format("SwvkShaderPipelineLibrary: Failed to create compute shader pipeline: ", Result));
  }

  return Result == VK_SUCCESS ? Pipeline : VK_NULL_HANDLE;
}

auto SwvkShaderPipelineLibrary::getShaderCode(VkShaderStageFlagBits stage) const
  -> SpirvCodeBuffer {
  // As a special case, it is possible that we have to deal with a null shader, but the pipeline
  // library extension requires us to always specify a fragment shader for fragment stages, so we
  // need to return a dummy shader in that case.
  SwvkShader* pShader = m_shaders.findShader(stage);

  if (pShader == nullptr) {
    return SpirvCodeBuffer(shaders::kDummyFrag);
  }

  const LowPriorityScope      Low;
  const SwvkShaderBindingMap* pBindings = m_layout->getBindingMap(getLayoutType());

  if (!m_shaders.getSpecConstants()) {
    return pShader->getCode(pBindings, nullptr);
  }

  // Without a linkage, the code would read the constants from a buffer. This is the one that
  // changes nothing: the library is only linked with a vertex shader that writes all inputs.
  SwvkShaderLinkage linkage;
  linkage.prevStage        = VK_SHADER_STAGE_VERTEX_BIT;
  linkage.prevStageOutputs = pShader->metadata().inputs;
  return pShader->getCode(pBindings, &linkage);
}

void SwvkShaderPipelineLibrary::generateModuleIdentifierLocked(
  VkShaderModuleIdentifierEXT& identifier, const SpirvCodeBuffer& spirvCode) const {
  if (!canUsePipelineCacheControl()) {
    return;
  }

  auto info = vk::makeStruct<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
  info.codeSize   = spirvCode.size();
  info.pCode      = spirvCode.data();

  const auto& vkd = m_device->vkd();
  vkd->vkGetShaderModuleCreateInfoIdentifierEXT(vkd->device(), &info, &identifier);
}

auto SwvkShaderPipelineLibrary::getShaderStages() const -> VkShaderStageFlags {
  VkShaderStageFlags result = 0U;

  for (uint32t i = 0U; i < m_shaders.getShaderCount(); i++) {
    result |= m_shaders.getShader(i)->metadata().stage;
  }

  // Must be a fragment shader even if there is none in the key
  return result != 0U ? result : VkShaderStageFlags{VK_SHADER_STAGE_FRAGMENT_BIT};
}

auto SwvkShaderPipelineLibrary::getShaderIdentifier(VkShaderStageFlagBits stage)
  -> VkShaderModuleIdentifierEXT& {
  switch (stage) {
    case VK_SHADER_STAGE_VERTEX_BIT                 : return m_identifiers.vs;
    case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT   : return m_identifiers.tcs;
    case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT: return m_identifiers.tes;
    case VK_SHADER_STAGE_GEOMETRY_BIT               : return m_identifiers.gs;
    case VK_SHADER_STAGE_FRAGMENT_BIT               : return m_identifiers.fs;
    case VK_SHADER_STAGE_COMPUTE_BIT                : return m_identifiers.cs;

    default:
      throw SwvkError(str::format("SwvkShaderPipelineLibrary: Invalid shader stage: ", stage));
  }
}

void SwvkShaderPipelineLibrary::compileShaders() {
  if (m_layout != nullptr) {
    return;
  }

  for (uint32t i = 0U; i < m_shaders.getShaderCount(); i++) {
    m_shaders.getShader(i)->compile();
  }

  SwvkPipelineLayoutBuilder layoutBuilder(getShaderStages());

  for (uint32t i = 0U; i < m_shaders.getShaderCount(); i++) {
    layoutBuilder.addLayout(m_shaders.getShader(i)->getLayout());
  }

  m_layout = dakt::make_unique<SwvkPipelineBindings>(m_device, m_factory, layoutBuilder);
}

auto SwvkShaderPipelineLibrary::canCreatePipelineLibrary() const -> bool {
  // Check whether device supports GPL at all
  if (!m_device->canUseGraphicsPipelineLibrary()) {
    return false;
  }

  // Can only create pre-raster pipelines if all shaders are present
  constexpr VkShaderStageFlags kNeedVertexMask = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT
                                                 | VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT
                                                 | VK_SHADER_STAGE_GEOMETRY_BIT;

  const VkShaderStageFlags     Stages          = getShaderStages();

  if ((Stages & kNeedVertexMask) != 0U && (Stages & VK_SHADER_STAGE_VERTEX_BIT) == 0U) {
    return false;
  }

  for (uint32t i = 0U; i < m_shaders.getShaderCount(); i++) {
    SwvkShader* pShader = m_shaders.getShader(i);

    if (!canCreatePipelineLibraryForShader(*pShader)) {
      return false;
    }

    if (i != 0U) {
      // Ensure that stage I/O is compatible between stages
      const SwvkShaderMetadata& current     = pShader->metadata();
      const SwvkShaderMetadata& previous    = m_shaders.getShader(i - 1U)->metadata();

      const bool                bSemanticIo = current.flags.test(SwvkShaderFlag::kSemanticIo)
                                              && previous.flags.test(SwvkShaderFlag::kSemanticIo);

      if (!SwvkShaderIo::checkStageCompatibility(
            current.stage, current.inputs, previous.stage, previous.outputs, bSemanticIo)) {
        return false;
      }
    }
  }

  return true;
}

auto SwvkShaderPipelineLibrary::canCreatePipelineLibraryForShader(SwvkShader& shader) -> bool {
  const SwvkShaderMetadata& metadata = shader.metadata();

  // Tessellation control shaders must define a valid vertex count
  if (metadata.stage
      == VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT
      && (metadata.patchVertexCount < 1U || metadata.patchVertexCount > kMaxPatchVertexCount)) {
    return false;
  }

  // Dynamic spec constants are only supported in graphics
  return metadata.specConstantMask == 0U || metadata.stage != VK_SHADER_STAGE_COMPUTE_BIT;
}

void SwvkShaderPipelineLibrary::notifyLibraryCompile() const noexcept {
  // Only notify the shader itself if we're actually building the shader's standalone pipeline
  // library
  if (m_shaders.getShaderCount() == 1U) {
    m_shaders.getShader(0U)->notifyCompile();
  }
}

auto SwvkShaderPipelineLibrary::canUsePipelineCacheControl() const noexcept -> bool {
  const SwvkDeviceFeatures& features = m_device->features();

  return features.vk13.pipelineCreationCacheControl
         != VK_FALSE
         && features.extShaderModuleIdentifier.shaderModuleIdentifier
         != VK_FALSE;
}

auto SwvkShaderPipelineLibrary::getBindingModelFlags() const noexcept -> VkPipelineCreateFlags2 {
  if (m_device->canUseDescriptorHeap()) {
    return VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT;
  }

  if (m_device->canUseDescriptorBuffer()) {
    return VK_PIPELINE_CREATE_2_DESCRIPTOR_BUFFER_BIT_EXT;
  }

  return 0U;
}

auto SwvkShaderPipelineLibrary::getLayoutType() const -> SwvkPipelineLayoutType {
  return m_shaders.findShader(VK_SHADER_STAGE_COMPUTE_BIT) != nullptr
           ? SwvkPipelineLayoutType::kMerged
           : SwvkPipelineLayoutType::kIndependent;
}

auto SwvkShaderPipelineLibrary::getPipelineLibraryLayout() const -> const SwvkPipelineLayout* {
  return m_layout->getLayout(getLayoutType());
}

DAKTLIB_END_NAMESPACE_SWVK
