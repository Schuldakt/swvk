/// @file compute_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks compute pipelines on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <support/fake_vulkan_shader.hxx>
#include <swtor-vk/compute.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_spirv.hxx>
#include <swtor-vk/shaders/mipgen_comp.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

static_assert(!dakt::is_move_constructible_v<SwvkComputePipeline>);
constexpr uint32t kTwentyBits = 0xFFFFFU;
static_assert(kUserSpecConstantMask == kTwentyBits);

namespace fake = test::fake::pipeline;

using test::fake::descriptor::Model;

/// @brief Creates layouts and keeps them, as the pipeline manager does
class TestFactory final : public SwvkPipelineLayoutFactory {

  public:
    explicit TestFactory(SwvkDevice* device)
        : m_device(device) {}

    [[nodiscard]] auto createDescriptorSetLayout(const SwvkDescriptorSetLayoutKey& key)
      -> const SwvkDescriptorSetLayout* override {
      return &m_set_layouts.try_emplace(key, m_device, key).first->second;
    }

    [[nodiscard]] auto createPipelineLayout(const SwvkPipelineLayoutKey& key)
      -> const SwvkPipelineLayout* override {
      return &m_pipeline_layouts.try_emplace(key, m_device, key, SwvkPipelineLayoutGlobals{})
                .first->second;
    }

  private:
    SwvkDevice* m_device;

    // Pipeline layouts refer to set layouts, so they are destroyed first
    dakt::unordered_map<SwvkDescriptorSetLayoutKey, SwvkDescriptorSetLayout, SwvkHash, SwvkEq>
      m_set_layouts;
    dakt::unordered_map<SwvkPipelineLayoutKey, SwvkPipelineLayout, SwvkHash, SwvkEq>
      m_pipeline_layouts;
};

auto makeShader(uint32t specConstantMask, dakt::string name = "compute") -> Rc<fake::TestShader> {
  SwvkShaderMetadata metadata;
  metadata.stage            = VK_SHADER_STAGE_COMPUTE_BIT;
  metadata.specConstantMask = specConstantMask;
  return makeRc<fake::TestShader>(metadata, dakt::move(name));
}

/// @brief A device and a pipeline with its library
struct Setup {
    Setup(const fake::Options& options, const Rc<SwvkShader>& shader)
        : device(fake::makeDevice(options))
        , factory(device.ptr())
        , library(device.ptr(), &factory, &stats, makeKey(shader))
        , pipeline(device.ptr(), &factory, &stats, {.cs = shader}, &library) {}

    Rc<SwvkDevice>            device;
    TestFactory               factory;
    SwvkPipelineStats         stats;
    SwvkShaderPipelineLibrary library;
    SwvkComputePipeline       pipeline;

    [[nodiscard]] static auto makeKey(const Rc<SwvkShader>& shader)
      -> SwvkShaderPipelineLibraryKey {
      SwvkShaderPipelineLibraryKey key;
      key.addShader(shader);
      return key;
    }
};

/// A state with one constant that is set
auto makeState(uint32t id, uint32t value) -> SwvkComputePipelineStateInfo {
  SwvkComputePipelineStateInfo state;
  state.sc.specConstants[id] = value;
  return state;
}

void checkSpecConstants(test::Checker& checker) {
  constexpr uint32t kMask  = 0b1011U;
  constexpr uint32t kValue = 77U;

  SwvkScInfo        info;
  info.specConstants[0U] = 1U;
  info.specConstants[2U] = 2U;
  info.specConstants[3U] = kValue;

  const SwvkPipelineSpecConstantState State(kMask, info);
  checker.check(State.scInfo.mapEntryCount
                  == 2U
                  && State.scInfo.pMapEntries
                  == State.scConstantMap.data()
                  && State.scInfo.pData
                  == State.scConstantData.data()
                  && State.scInfo.dataSize
                  == 2U
                  * sizeof(uint32t),
                "constants that are used and not zero");
  checker.check(State.scConstantMap[1U].constantID
                  == 3U
                  && State.scConstantMap[1U].offset
                  == sizeof(uint32t)
                  && State.scConstantMap[1U].size
                  == sizeof(uint32t)
                  && State.scConstantData[1U]
                  == kValue,
                "constants are packed");

  // Every bit, also those that do not belong to the client API
  info.specConstants[kMaxNumSpecConstants - 1U] = kValue;
  const SwvkPipelineSpecConstantState All(~0U, info);
  checker.check(All.scInfo.mapEntryCount == 4U, "only user constants are read");

  const SwvkPipelineSpecConstantState None(0U, info);
  checker.check(None.scInfo.mapEntryCount == 0U && None.scInfo.pData == nullptr, "no constants");

  // The constant that is not used makes no difference
  info.specConstants[2U] = 0U;
  const SwvkPipelineSpecConstantState Same(kMask, info);
  checker.check(State.eq(Same) && State.hash() == Same.hash(), "equal constants");

  info.specConstants[3U] = 1U;
  const SwvkPipelineSpecConstantState Value(kMask, info);
  checker.check(!State.eq(Value) && State.hash() != Value.hash(), "another value");

  info.specConstants[3U] = 0U;
  info.specConstants[1U] = kValue;
  const SwvkPipelineSpecConstantState Id(kMask, info);
  checker.check(!State.eq(Id) && State.hash() != Id.hash(), "another constant");
  checker.check(!State.eq(None) && !None.eq(State), "another number of constants");

  checker.check(SwvkPipelineSpecConstantState::describe({}).empty()
                  && SwvkPipelineSpecConstantState::describe(makeState(4U, kValue).sc)
                  == "Specialization constants:\n  4: 0x0000004d\n",
                "text for the log");
}

void checkShaders(test::Checker& checker) {
  const Rc<fake::TestShader>       First = makeShader(0U);
  const Rc<fake::TestShader>       Other = makeShader(0U);

  const SwvkComputePipelineShaders A{.cs = First};
  const SwvkComputePipelineShaders B{.cs = Other};

  checker.check(A.eq(A) && !A.eq(B) && A.hash() != B.hash(), "shaders are compared by identity");
  checker.check(SwvkComputePipelineShaders{}.hash() == 0U, "no shader");
}

/// A shader without specialization constants uses the pipeline of its library
void checkLibraryPath(test::Checker& checker) {
  {
    Setup setup({}, makeShader(0U, "a_rather_long_name"));

    checker.check(fake::createdCount() == 0U, "nothing is compiled early");

    VkPipeline Handle = setup.pipeline.getPipelineHandle({});
    checker.check(Handle
                    != VK_NULL_HANDLE
                    && setup.pipeline.getPipelineHandle(makeState(0U, 1U))
                    == Handle
                    && fake::createdCount()
                    == 1U,
                  "one pipeline for every state");
    checker.check(setup.stats.numComputePipelines == 1U, "counted by the library");
    checker.check(dakt::string_view(setup.pipeline.debugName()) == "[a_rather_l]",
                  "the name is shortened");
    checker.check(setup.pipeline.getSpecConstantMask() == 0U, "no constants");
    checker.check(
      setup.pipeline.getLayout()->getLayout(SwvkPipelineLayoutType::kMerged)->getPipelineLayout()
        == fake::last().layout,
      "library and pipeline have the same layout");
  }

  checker.check(fake::liveCount() == 0U && !fake::wasDestroyedTwice(), "destroyed once");
}

/// A shader with specialization constants gets one pipeline for each set of values
void checkVariants(test::Checker& checker, Model model, VkPipelineCreateFlags2 flags) {
  constexpr uint32t kValue    = 5U;
  // The last bit is not a constant of the client API
  constexpr uint32t kUserMask = 0b101U;
  constexpr uint32t kMask     = kUserMask | (1U << kMaxNumSpecConstants);

  {
    Setup setup({.model = model}, makeShader(kMask));
    checker.check(setup.pipeline.getSpecConstantMask() == kUserMask, "constants of the client API");

    VkPipeline          First  = setup.pipeline.getPipelineHandle(makeState(2U, kValue));
    const fake::Record& record = fake::recordOf(First);

    checker.check(record.bindPoint == VK_PIPELINE_BIND_POINT_COMPUTE && record.baseIndex == -1,
                  "compute pipeline");
    checker.check(record.flags == flags && record.chain.size() == (flags != 0U ? 1U : 0U),
                  "flags of the descriptor model");
    checker.check(record.stages.size()
                    == 1U
                    && record.stages.front().first
                    == VK_SHADER_STAGE_COMPUTE_BIT
                    && record.stages.front().second
                    == fake::SpecConstants{{2U, kValue}},
                  "specialization constants");
    checker.check(record.layout
                    == setup.pipeline.getLayout()
                         ->getLayout(SwvkPipelineLayoutType::kMerged)
                         ->getPipelineLayout(),
                  "pipeline layout");

    checker.check(setup.pipeline.getPipelineHandle(makeState(2U, kValue)) == First,
                  "the same state gives the same pipeline");
    checker.check(setup.pipeline.getPipelineHandle(makeState(2U, 1U))
                    != First
                    && setup.pipeline.getPipelineHandle({})
                    != First
                    && fake::createdCount()
                    == 3U,
                  "other states");
    checker.check(setup.stats.numComputePipelines == 4U,
                  "the library is counted although it has no pipeline, as upstream");
  }

  checker.check(fake::liveCount() == 0U && !fake::wasDestroyedTwice(), "variants are destroyed");
}

void checkFailure(test::Checker& checker) {
  Setup setup({}, makeShader(1U));

  test::fake::shader::state().createFailures = 1;
  checker.check(setup.pipeline.getPipelineHandle({}) == VK_NULL_HANDLE, "a failure gives null");
  checker.check(
    setup.pipeline.getPipelineHandle({}) == VK_NULL_HANDLE && fake::createdCount() == 0U,
    "a failed pipeline is not tried again, as upstream");
  checker.check(setup.pipeline.getPipelineHandle(makeState(0U, 1U)) != VK_NULL_HANDLE,
                "other states still work");
}

/// Without pipeline libraries, no pipeline is compiled in advance
void checkWithoutLibraries(test::Checker& checker) {
  Setup      setup({.pipelineLibraries = false}, makeShader(0U));
  VkPipeline Handle = setup.pipeline.getPipelineHandle({});

  checker.check(Handle != VK_NULL_HANDLE && setup.pipeline.getPipelineHandle({}) == Handle,
                "a pipeline without the library");
}

/// With tracking, the library counts its users
void checkTracking(test::Checker& checker) {
  constexpr const char*      kTrack = "swvk.trackPipelineLifetime = True";

  const Rc<fake::TestShader> Shader = makeShader(0U);
  const Rc<SwvkDevice>       Device = fake::makeDevice({.config = kTrack});
  TestFactory                factory(Device.ptr());
  SwvkPipelineStats          stats;
  SwvkShaderPipelineLibrary  library(Device.ptr(), &factory, &stats, Setup::makeKey(Shader));

  {
    const SwvkComputePipeline Unused(Device.ptr(), &factory, &stats, {.cs = Shader}, &library);
  }

  {
    SwvkComputePipeline pipeline(Device.ptr(), &factory, &stats, {.cs = Shader}, &library);
    checker.check(pipeline.getPipelineHandle({}) != VK_NULL_HANDLE && fake::liveCount() == 1U,
                  "a pipeline in use");
  }

  checker.check(fake::liveCount() == 0U,
                "the last user destroys it, whatever unused pipelines did before");
}

/// The built-in shader for mip maps, which is real code
void checkBuiltIn(test::Checker& checker) {
  const Rc<SwvkShader> Shader =
    makeRc<SwvkSpirvShader>(SwvkSpirvShaderCreateInfo{}, SpirvCodeBuffer(shaders::kMipgenComp));

  Setup      setup({.model = Model::kBuffer}, Shader);
  VkPipeline Handle = setup.pipeline.getPipelineHandle({});

  checker.check(Handle
                  != VK_NULL_HANDLE
                  && test::fake::shader::pipelineOf(Handle).stages.front().code.size()
                  == shaders::kMipgenComp.size(),
                "pipeline of a real module");
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  checkSpecConstants(checker);
  checkShaders(checker);
  checkLibraryPath(checker);
  checkVariants(checker, Model::kLegacy, 0U);
  checkVariants(checker, Model::kHeap, VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT);
  checkFailure(checker);
  checkWithoutLibraries(checker);
  checkTracking(checker);
  checkBuiltIn(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
