/// @file compute.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compute pipelines and their variants
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <format>
#include <mutex>
#include <string>
#include <utility>

#include <log/log.hxx>
#include <swtor-vk/compute.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <util/bit.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for the error messages)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Number of characters of the shader name that the name of a pipeline contains
constexpr usize kDebugNameLength = 10U;

} // namespace

SwvkPipelineSpecConstantState::SwvkPipelineSpecConstantState(uint32t           mask,
                                                             const SwvkScInfo& state) {
  for (const uint32t Id : bit::BitMask(mask & kUserSpecConstantMask)) {
    const uint32t Value = state.specConstants[Id];

    if (Value != 0U) {
      const uint32t Index   = scInfo.mapEntryCount++;

      scConstantMap[Index]  = {.constantID = Id,
                               .offset     = Index * static_cast<uint32t>(sizeof(uint32t)),
                               .size       = sizeof(uint32t)};
      scConstantData[Index] = Value;
    }
  }

  if (scInfo.mapEntryCount != 0U) {
    scInfo.pMapEntries = scConstantMap.data();
    scInfo.dataSize    = scInfo.mapEntryCount * sizeof(uint32t);
    scInfo.pData       = scConstantData.data();
  }
}

auto SwvkPipelineSpecConstantState::eq(const SwvkPipelineSpecConstantState& other) const noexcept
  -> bool {
  bool equal = scInfo.mapEntryCount == other.scInfo.mapEntryCount;

  for (uint32t i = 0U; equal && i < scInfo.mapEntryCount; i++) {
    equal = scConstantMap[i].constantID
            == other.scConstantMap[i].constantID
            && scConstantData[i]
            == other.scConstantData[i];
  }

  return equal;
}

auto SwvkPipelineSpecConstantState::hash() const noexcept -> usize {
  SwvkHashState state;
  state.add(scInfo.mapEntryCount);

  for (uint32t i = 0U; i < scInfo.mapEntryCount; i++) {
    state.add(scConstantMap[i].constantID);
    state.add(scConstantData[i]);
  }

  return state.value();
}

auto SwvkPipelineSpecConstantState::describe(const SwvkScInfo& state) -> dakt::string {
  dakt::string result;

  for (uint32t i = 0U; i < kMaxNumSpecConstants; i++) {
    if (state.specConstants[i] != 0U) {
      if (result.empty()) {
        result = "Specialization constants:\n";
      }

      result += dakt::format("  {}: 0x{:08x}\n", i, state.specConstants[i]);
    }
  }

  return result;
}

SwvkComputePipeline::SwvkComputePipeline(SwvkDevice*                device,
                                         SwvkPipelineLayoutFactory* factory,
                                         SwvkPipelineStats*         stats,
                                         SwvkComputePipelineShaders shaders,
                                         SwvkShaderPipelineLibrary* library)
    : m_device(device)
    , m_stats(stats)
    , m_library(library)
    , m_shaders(dakt::move(shaders))
    , m_layout(device, factory, m_shaders.cs->getLayout())
    , m_debug_name(createDebugName()) {
}

SwvkComputePipeline::~SwvkComputePipeline() {
  // Only give back what was acquired
  if (m_library_handle) {
    m_library->releasePipelineHandle();
  }

  const auto& vkd = m_device->vkd();

  m_pipelines.forEach([&vkd](const SwvkComputePipelineInstance& instance) -> void {
    vkd->vkDestroyPipeline(vkd->device(), instance.handle, nullptr);
  });
}

auto SwvkComputePipeline::getPipelineHandle(const SwvkComputePipelineStateInfo& state)
  -> VkPipeline {
  if (!m_library_handle) {
    // Retrieve actual pipeline handle on first use. This may wait for an ongoing compile job to
    // finish, or compile the pipeline immediately on the calling thread.
    m_library_handle = m_library->acquirePipelineHandle().handle;
  }

  if (*m_library_handle != VK_NULL_HANDLE) {
    // Compute pipelines without spec constants are always pre-compiled, so we'll almost always
    // hit this path
    return *m_library_handle;
  }

  // Slow path for compute shaders that do use spec constants
  SwvkComputePipelineInstance* pInstance = m_pipelines.find(state);

  if (pInstance == nullptr) [[unlikely]] {
    const dakt::scoped_lock Lock(m_mutex);
    pInstance = m_pipelines.find(state);

    if (pInstance == nullptr) {
      pInstance = createInstance(state);
    }
  }

  return pInstance->handle;
}

auto SwvkComputePipeline::createInstance(const SwvkComputePipelineStateInfo& state)
  -> SwvkComputePipelineInstance* {
  VkPipeline Handle             = createPipeline(state);

  m_stats->numComputePipelines += 1U;
  return m_pipelines.add(state, Handle);
}

auto SwvkComputePipeline::createPipeline(const SwvkComputePipelineStateInfo& state) const
  -> VkPipeline {
  const auto&                         vkd     = m_device->vkd();
  const SwvkPipelineLayout*           pLayout = m_layout.getLayout(SwvkPipelineLayoutType::kMerged);

  const SwvkPipelineSpecConstantState SpecState(m_shaders.cs->metadata().specConstantMask,
                                                state.sc);

  SwvkShaderStageInfo                 stageInfo(m_device, pLayout);
  stageInfo.addStage(
    m_shaders.cs->metadata().stage,
    m_shaders.cs->getCode(m_layout.getBindingMap(SwvkPipelineLayoutType::kMerged), nullptr),
    &SpecState.scInfo);

  auto flags = vk::makeStruct<VkPipelineCreateFlags2CreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO);

  if (m_device->canUseDescriptorHeap()) {
    flags.flags |= VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT;
  }

  if (m_device->canUseDescriptorBuffer()) {
    flags.flags |= VK_PIPELINE_CREATE_2_DESCRIPTOR_BUFFER_BIT_EXT;
  }

  auto info =
    vk::makeStruct<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
  info.stage             = stageInfo.getStageInfos().front();
  info.layout            = pLayout->getPipelineLayout();
  info.basePipelineIndex = -1;

  if (flags.flags != 0U) {
    info.pNext = &flags;
  }

  VkPipeline     Pipeline = VK_NULL_HANDLE;
  const VkResult Result =
    vkd->vkCreateComputePipelines(vkd->device(), VK_NULL_HANDLE, 1U, &info, nullptr, &Pipeline);

  if (Result != VK_SUCCESS) {
    Logger::error(str::format("SwvkComputePipeline: Failed to compile pipeline: ", Result));
    logPipelineState(LogLevel::kError, state);
    return VK_NULL_HANDLE;
  }

  return Pipeline;
}

void SwvkComputePipeline::logPipelineState(LogLevel                            level,
                                           const SwvkComputePipelineStateInfo& state) const {
  Logger::log(level,
              str::format("  cs  : ",
                          m_shaders.cs->debugName(),
                          "\n",
                          SwvkPipelineSpecConstantState::describe(state.sc)));
}

auto SwvkComputePipeline::createDebugName() const -> dakt::string {
  return str::format("[", m_shaders.cs->debugName().substr(0U, kDebugNameLength), "]");
}

DAKTLIB_END_NAMESPACE_SWVK
