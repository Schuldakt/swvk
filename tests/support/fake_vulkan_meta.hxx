/// @file fake_vulkan_meta.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Devices and checks for the pipeline caches of meta operations on the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_META_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_META_HXX

#include <core/config>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <com/include.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/include.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <support/fake_vulkan_image.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <support/fake_vulkan_shader.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// Usage: call install() once, and nothing else's install(). Create devices with makeDevice().
namespace test::fake::meta {

/// @brief What the next device reports
struct State {
    /// Features of every format with optimal tiling
    VkFormatFeatureFlags2 formatFeatures = ~VkFormatFeatureFlags2{0U};
    bool                  shaderFloat16  = true;
    bool                  uniformControl = true;
    uint32t               sharedMemory   = 65'536U;
};

/// @returns The state of the one fake driver
inline auto state() -> State& {
  static State instance;
  return instance;
}

namespace detail {

VKAPI_ATTR inline void VKAPI_CALL getFormatProperties(VkPhysicalDevice /*device*/,
                                                      VkFormat /*format*/,
                                                      VkFormatProperties2* out) {
  if (auto* pProperties =
        findStruct<VkFormatProperties3>(out->pNext, VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3);
      pProperties != nullptr) {
    pProperties->optimalTilingFeatures = state().formatFeatures;
  }
}

VKAPI_ATTR inline auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  return dakt::string_view(name) == "vkGetPhysicalDeviceFormatProperties2"
           ? util::functionCast<PFN_vkVoidFunction>(&getFormatProperties)
           : descriptor_info::getInstanceProcAddr(instance, name);
}

inline void adjustFeatures(VkPhysicalDeviceFeatures2& features) {
  pipeline::detail::adjustFeatures(features);

  if (auto* pFeatures = findStruct<VkPhysicalDeviceVulkan12Features>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
      pFeatures != nullptr) {
    pFeatures->shaderFloat16 = state().shaderFloat16 ? VK_TRUE : VK_FALSE;
  }

  if (auto* pFeatures = findStruct<VkPhysicalDeviceShaderSubgroupUniformControlFlowFeaturesKHR>(
        features.pNext,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_UNIFORM_CONTROL_FLOW_FEATURES_KHR);
      pFeatures != nullptr) {
    pFeatures->shaderSubgroupUniformControlFlow = state().uniformControl ? VK_TRUE : VK_FALSE;
  }
}

inline void adjustProperties(VkPhysicalDeviceProperties2& properties) {
  shader::detail::adjustProperties(properties);
  properties.properties.limits.maxComputeSharedMemorySize = state().sharedMemory;
}

} // namespace detail

/// @brief Adds all functions to the fake driver. Call it once, before a device is created.
inline void install() {
  pipeline::install();
  image::install();
}

/// @brief A folder that the shaders of a test are written to, which shows their names
///
/// Create it before the first shader. Deletes the folder in the end.
class ShaderDump {

  public:
    /// @param name Name of the folder, which no other test uses
    explicit ShaderDump(dakt::string_view name)
        : m_path(dakt::filesystem::temp_directory_path() / name) {
      dakt::filesystem::create_directories(m_path);
      ::SetEnvironmentVariableW(L"SWVK_SHADER_DUMP_PATH", m_path.c_str());
    }

    ~ShaderDump() {
      try {
        // If this fails, the next run overwrites the files
        dakt::error_code error;
        dakt::filesystem::remove_all(m_path, error);
      } catch (...) {
        dakt::terminate();
      }
    }

    ShaderDump(const ShaderDump&)                    = delete;
    ShaderDump(ShaderDump&&)                         = delete;
    auto operator=(const ShaderDump&) -> ShaderDump& = delete;
    auto operator=(ShaderDump&&) -> ShaderDump&      = delete;

    /// @returns Whether there was a shader with a name
    [[nodiscard]] auto has(dakt::string_view name) const -> bool {
      return dakt::filesystem::exists((m_path / name).concat(".spv"));
    }

  private:
    dakt::filesystem::path m_path;
};

/// @brief Creates a fake device and forgets everything about the previous one
/// @param model Descriptor model
/// @param driverId The driver, on which the performance hints depend
[[nodiscard]] inline auto makeDevice(descriptor::Model model    = descriptor::Model::kLegacy,
                                     VkDriverId        driverId = VK_DRIVER_ID_NVIDIA_PROPRIETARY)
  -> Rc<SwvkDevice> {
  constexpr VkDeviceSize kHeapSize = 1ULL << 28U;

  pipeline::reset();
  descriptor::state() = {};
  image::state()      = {};

  Device physical;
  shader::useModel(physical, model, false);
  physical.driverId         = driverId;
  physical.adjustFeatures   = &detail::adjustFeatures;
  physical.adjustProperties = &detail::adjustProperties;
  physical.extensions.emplace_back(VK_KHR_SHADER_SUBGROUP_UNIFORM_CONTROL_FLOW_EXTENSION_NAME);

  for (VkMemoryHeap& heap : physical.heaps) {
    heap.size = kHeapSize;
  }

  driver().devices = {physical};
  ::SetEnvironmentVariableA("SWVK_CONFIG", nullptr);

  const Rc<SwvkInstance> Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &detail::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @returns The code of a shader stage of a pipeline, empty if there is no such stage
[[nodiscard]] inline auto codeOf(VkPipeline pipeline, VkShaderStageFlagBits stage)
  -> dakt::span<const uint32t> {
  const auto& stages = shader::pipelineOf(pipeline).stages;
  const auto  Entry  = dakt::ranges::find(stages, stage, &shader::Stage::stage);
  return Entry != stages.end() ? dakt::span<const uint32t>(Entry->code)
                               : dakt::span<const uint32t>();
}

/// @brief Calls a function with the opcode and the operands of every instruction of a module
template <typename Fn> void forEachInstruction(dakt::span<const uint32t> code, const Fn& fn) {
  constexpr usize kHeaderSize = 5U;

  for (usize i = kHeaderSize; i < code.size();) {
    const usize Size = code[i] >> bit::kBitsPerWord;
    fn(static_cast<spv::Op>(code[i] & spv::OpCodeMask), code.subspan(i + 1U, Size - 1U));
    i += Size;
  }
}

/// @returns Number of instructions with an opcode
[[nodiscard]] inline auto countOps(dakt::span<const uint32t> code, spv::Op op) -> usize {
  usize count = 0U;
  forEachInstruction(code, [&](spv::Op found, dakt::span<const uint32t> /*args*/) -> void {
    count += found == op ? 1U : 0U;
  });
  return count;
}

/// @returns Whether anything in a module has a debug name
[[nodiscard]] inline auto hasName(dakt::span<const uint32t> code, dakt::string_view name) -> bool {
  bool found = false;
  forEachInstruction(code, [&](spv::Op op, dakt::span<const uint32t> args) -> void {
    if (op == spv::OpName) {
      // The string ends with a null character
      const void* pText = args.subspan(1U).data();
      found             = found || dakt::string_view(static_cast<const char*>(pText)) == name;
    }
  });
  return found;
}

/// @returns Whether anything in a module is decorated with a built-in
[[nodiscard]] inline auto hasBuiltIn(dakt::span<const uint32t> code, spv::BuiltIn builtIn) -> bool {
  bool found = false;
  forEachInstruction(code, [&](spv::Op op, dakt::span<const uint32t> args) -> void {
    found = found
            || (op
                == spv::OpDecorate
                && args[1U]
                == static_cast<uint32t>(spv::DecorationBuiltIn)
                && args[2U]
                == static_cast<uint32t>(builtIn));
  });
  return found;
}

/// @returns The workgroup size of a compute shader
[[nodiscard]] inline auto workgroupSizeOf(dakt::span<const uint32t> code) -> VkExtent3D {
  // The size is made of constants, which come after the execution mode
  dakt::vector<uint32t> ids;
  VkExtent3D            size = {};

  forEachInstruction(code, [&](spv::Op op, dakt::span<const uint32t> args) -> void {
    if (op == spv::OpExecutionModeId && args[1U] == spv::ExecutionModeLocalSizeId) {
      ids.assign(args.begin() + 2, args.end());
    } else if (op == spv::OpConstant && ids.size() == 3U) {
      size.width  = args[1U] == ids[0U] ? args[2U] : size.width;
      size.height = args[1U] == ids[1U] ? args[2U] : size.height;
      size.depth  = args[1U] == ids[2U] ? args[2U] : size.depth;
    }
  });

  return size;
}

/// @brief Checks the Vulkan objects of a layout in the legacy model
/// @param checker Counts the checks
/// @param layout The layout
/// @param hasSampler Whether the set with all samplers comes first
/// @param pushSize Size of the push data
/// @param stages Stages of the push data
/// @param bindings The bindings that are expected
inline void checkLayout(Checker&                                         checker,
                        const SwvkPipelineLayout*                        layout,
                        bool                                             hasSampler,
                        uint32t                                          pushSize,
                        VkShaderStageFlags                               stages,
                        dakt::span<const SwvkDescriptorSetLayoutBinding> bindings) {
  const auto& vulkan =
    descriptor::detail::objectOf<descriptor::PipelineLayout>(layout->getPipelineLayout());

  checker.check(layout->usesSamplerHeap() == hasSampler, "use of samplers");
  checker.check(vulkan.setLayouts.size() == (hasSampler ? 2U : 1U), "number of sets");
  checker.check(vulkan.pushConstants.size()
                  == 1U
                  && vulkan.pushConstants[0U].offset
                  == 0U
                  && vulkan.pushConstants[0U].size
                  == pushSize
                  && vulkan.pushConstants[0U].stageFlags
                  == stages,
                "push constants");

  const auto& set = descriptor::detail::objectOf<descriptor::SetLayout>(vulkan.setLayouts.back());
  checker.check(set.bindings.size() == bindings.size(), "number of bindings");

  for (usize i = 0U; i < bindings.size(); i++) {
    checker.check(set.bindings[i].binding
                    == i
                    && set.bindings[i].descriptorType
                    == bindings[i].getDescriptorType()
                    && set.bindings[i].descriptorCount
                    == bindings[i].getDescriptorCount()
                    && set.bindings[i].stageFlags
                    == bindings[i].getStageMask(),
                  "a binding");
  }
}

inline constexpr uint32t kAllStencilBits = 0xFFU;

/// @brief What a graphics pipeline has to be created with
struct ExpectedPipeline {
    dakt::vector<VkFormat> colorFormats;
    VkFormat               depthFormat   = VK_FORMAT_UNDEFINED;
    VkFormat               stencilFormat = VK_FORMAT_UNDEFINED;
    VkSampleCountFlagBits  samples       = VK_SAMPLE_COUNT_1_BIT;
    bool                   writesColor   = true;
    bool                   writesDepth   = false;
    bool                   writesStencil = false;
    /// Whether the write mask is dynamic. Otherwise all bits are written.
    bool dynamicStencil                  = false;
    /// Compare mask, write mask and reference
    uint32t compareMask                  = 0U;
    uint32t writeMask                    = kAllStencilBits;
    uint32t reference                    = kAllStencilBits;
};

[[nodiscard]] inline auto isStencilReplaced(const VkStencilOpState& stencil,
                                            const ExpectedPipeline& expected) noexcept -> bool {
  return stencil.failOp
         == VK_STENCIL_OP_REPLACE
         && stencil.passOp
         == VK_STENCIL_OP_REPLACE
         && stencil.depthFailOp
         == VK_STENCIL_OP_REPLACE
         && stencil.compareOp
         == VK_COMPARE_OP_ALWAYS
         && stencil.compareMask
         == expected.compareMask
         && stencil.writeMask
         == expected.writeMask
         && stencil.reference
         == expected.reference;
}

/// @brief Checks every field of the create info of a pipeline that draws a full-screen triangle
inline void checkGraphics(Checker& checker, VkPipeline handle, const ExpectedPipeline& expected) {
  constexpr VkColorComponentFlags kAllComponents = VK_COLOR_COMPONENT_R_BIT
                                                   | VK_COLOR_COMPONENT_G_BIT
                                                   | VK_COLOR_COMPONENT_B_BIT
                                                   | VK_COLOR_COMPONENT_A_BIT;

  const pipeline::Record&         record         = pipeline::recordOf(handle);

  checker.check(record.bindPoint == VK_PIPELINE_BIND_POINT_GRAPHICS && record.baseIndex == -1,
                "a graphics pipeline");
  checker.check(record.stages.size()
                  == 2U
                  && record.stages[0U].first
                  == VK_SHADER_STAGE_VERTEX_BIT
                  && record.stages[1U].first
                  == VK_SHADER_STAGE_FRAGMENT_BIT
                  && record.stages[0U].second.empty()
                  && record.stages[1U].second.empty(),
                "a vertex and a pixel shader");
  checker.check(record.colorFormats == expected.colorFormats, "color formats");
  checker.check(record.rendering.has_value()
                  && record.rendering->depthAttachmentFormat
                  == expected.depthFormat
                  && record.rendering->stencilAttachmentFormat
                  == expected.stencilFormat
                  && record.rendering->viewMask
                  == 0U,
                "depth and stencil format");

  const bool bAttachment =
    expected.depthFormat != VK_FORMAT_UNDEFINED || expected.stencilFormat != VK_FORMAT_UNDEFINED;

  checker.check(record.vertexInput.has_value()
                  && record.bindings.empty()
                  && record.attributes.empty()
                  && record.inputAssembly.has_value()
                  && record.inputAssembly->topology
                  == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                "no vertex buffers");

  const auto Raster = record.rasterizationState();
  checker.check(Raster.cullMode
                  == VK_CULL_MODE_NONE
                  && Raster.polygonMode
                  == VK_POLYGON_MODE_FILL
                  && (Raster.depthClampEnable != VK_FALSE)
                  == bAttachment
                  && Raster.rasterizerDiscardEnable
                  == VK_FALSE,
                "rasterization state");

  const auto Multisample = record.multisampleState();
  checker.check(Multisample.rasterizationSamples
                  == expected.samples
                  && Multisample.sampleShadingEnable
                  == VK_FALSE
                  && record.sampleMask
                  == (1U << static_cast<uint32t>(expected.samples))
                  - 1U,
                "multisample state");

  checker.check(
    record.attachments.size()
      == expected.colorFormats.size()
      && dakt::ranges::all_of(record.attachments,
                              [&](const VkPipelineColorBlendAttachmentState& attachment) -> bool {
                                return attachment.blendEnable
                                       == VK_FALSE
                                       && attachment.colorWriteMask
                                       == (expected.writesColor ? kAllComponents : 0U);
                              }),
    "color writes");

  checker.check(record.depthStencil.has_value() == bAttachment, "presence of depth-stencil state");

  if (record.depthStencil.has_value()) {
    const VkPipelineDepthStencilStateCreateInfo& state = *record.depthStencil;
    checker.check((state.depthTestEnable != VK_FALSE)
                    == expected.writesDepth
                    && (state.depthWriteEnable != VK_FALSE)
                    == expected.writesDepth
                    && (!expected.writesDepth || state.depthCompareOp == VK_COMPARE_OP_ALWAYS)
                    && state.depthBoundsTestEnable
                    == VK_FALSE,
                  "depth writes");
    checker.check((state.stencilTestEnable != VK_FALSE)
                    == expected.writesStencil
                    && (!expected.writesStencil
                        || (isStencilReplaced(state.front, expected)
                            && isStencilReplaced(state.back, expected))),
                  "stencil writes");
  }

  checker.check(record.isDynamic(VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT)
                  && record.isDynamic(VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT)
                  && record.isDynamic(VK_DYNAMIC_STATE_STENCIL_WRITE_MASK)
                  == expected.dynamicStencil
                  && record.dynamicStates.size()
                  == (expected.dynamicStencil ? 3U : 2U),
                "dynamic state");
}

/// @brief Checks that there is one pipeline per key, however often and from wherever it is asked
/// for
/// @tparam Objects The cache
/// @param checker Counts the checks
/// @param keys Different keys
template <typename Objects, typename Key>
void checkCache(Checker& checker, dakt::span<const Key> keys) {
  constexpr usize         kThreads = 8U;

  const Rc<SwvkDevice>    Used     = makeDevice();
  dakt::optional<Objects> objects;
  objects.emplace(Used.ptr());

  const usize Before           = pipeline::createdCount();

  // Fails once and leaves nothing behind
  pipeline::state().shouldFail = [](const pipeline::Record& /*record*/) -> bool { return true; };
  bool isThrown                = false;

  try {
    static_cast<void>(objects->getPipeline(keys.front()));
  } catch (const SwvkError&) {
    isThrown = true;
  }

  pipeline::state().shouldFail = {};
  checker.check(isThrown, "a pipeline that cannot be created throws");

  // Every thread asks for every pipeline, in the same order so that they collide
  dakt::vector<dakt::vector<VkPipeline>> results(kThreads);

  {
    dakt::vector<dakt::jthread> threads;
    threads.reserve(kThreads);

    for (auto& result : results) {
      threads.emplace_back([&objects, &result, keys]() -> void {
        for (const Key& key : keys) {
          result.push_back(objects->getPipeline(key).pipeline);
        }
      });
    }
  }

  checker.check(pipeline::createdCount() - Before == keys.size(), "one pipeline per key");
  checker.check(dakt::ranges::all_of(
                  results, [&](const auto& result) -> bool { return result == results.front(); }),
                "equal keys give the same pipeline");

  dakt::vector<VkPipeline> handles = results.front();
  dakt::ranges::sort(handles);
  checker.check(dakt::ranges::adjacent_find(handles) == handles.end(),
                "different keys give different pipelines");

  const usize Live = pipeline::liveCount();
  objects.reset();
  checker.check(Live - pipeline::liveCount() == keys.size() && !pipeline::wasDestroyedTwice(),
                "the pipelines are destroyed once");
}

} // namespace test::fake::meta

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_META_HXX
