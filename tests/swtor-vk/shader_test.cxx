/// @file shader_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks shader objects and their pipeline libraries on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <initializer_list>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <support/fake_vulkan_shader.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_io.hxx>
#include <swtor-vk/shaders/dummy_frag.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

// The bits of the last flags, which are upstream's bit indices
constexpr uint32t kLastCompileFlag = 1U << 13U;
constexpr uint32t kLastSpirvFlag   = 1U << 22U;
constexpr uint32t kLastShaderFlag  = 1U << 11U;

static_assert(SwvkShaderCompileFlags(SwvkShaderCompileFlag::kLowerInBoundsCbvToBda).raw()
              == kLastCompileFlag);
static_assert(SwvkShaderSpirvFlags(SwvkShaderSpirvFlag::kZeroScratchMemory).raw()
              == kLastSpirvFlag);
static_assert(SwvkShaderFlags(SwvkShaderFlag::kSemanticIo).raw() == kLastShaderFlag);

// Shaders are identified by their address, and the create infos point into the stage info
static_assert(!dakt::is_copy_constructible_v<SwvkShader>);
static_assert(dakt::has_virtual_destructor_v<SwvkShader>);
static_assert(!dakt::is_move_constructible_v<SwvkShaderStageInfo>);
static_assert(!dakt::is_move_constructible_v<SwvkShaderPipelineLibrary>);

namespace fake = test::fake::shader;

using test::fake::driver;
using test::fake::descriptor::Model;

constexpr uint32t kPatchVertices = 3U;

/// @brief A shader whose code is the binding that its only resource is mapped to
class TestShader final : public SwvkShader {

  public:
    /// @brief Numbers of calls
    struct Calls {
        int  metadata   = 0;
        int  compile    = 0;
        int  code       = 0;
        bool hadLinkage = false;
    };

    explicit TestShader(SwvkShaderMetadata metadata)
        : m_info(dakt::move(metadata)) {}

    [[nodiscard]] auto getLayout() -> SwvkPipelineLayoutBuilder override {
      SwvkBindingInfo binding;
      binding.binding        = kBinding;
      binding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
      binding.viewType       = VK_IMAGE_VIEW_TYPE_2D;
      binding.access         = VK_ACCESS_SHADER_READ_BIT;

      SwvkPipelineLayoutBuilder result(m_info.stage);
      result.addBindings(dakt::array{SwvkShaderDescriptor(binding, m_info.stage)});
      return result;
    }

    [[nodiscard]] auto getShaderMetadata() -> SwvkShaderMetadata override {
      m_calls.metadata += 1;
      return m_info;
    }

    void               compile() override { m_calls.compile += 1; }

    [[nodiscard]] auto getCode(const SwvkShaderBindingMap* bindings,
                               const SwvkShaderLinkage*    linkage) -> SpirvCodeBuffer override {
      m_calls.code       += 1;
      m_calls.hadLinkage  = m_calls.hadLinkage || linkage != nullptr;

      const SwvkShaderBinding* pBinding =
        bindings->mapBinding(SwvkShaderBinding(m_info.stage, 0U, kBinding));

      SpirvCodeBuffer code;
      code.putWord(m_info.stage);
      code.putWord(pBinding != nullptr ? pBinding->getSet() : ~0U);
      code.putWord(pBinding != nullptr ? pBinding->getBinding() : ~0U);
      return code;
    }

    void               dump(dakt::ostream& outputStream) override { outputStream << debugName(); }

    [[nodiscard]] auto debugName() -> dakt::string override { return "test"; }

    /// @returns Whether @p stage has the code of a shader mapped to @p set
    [[nodiscard]] static auto
    isCode(const fake::Stage& stage, VkShaderStageFlagBits bit, uint32t set) -> bool {
      return stage.stage
             == bit
             && stage.code
             == dakt::vector<uint32t>{static_cast<uint32t>(bit), set, 0U};
    }

    /// @returns What the shader was asked to do
    [[nodiscard]] auto calls() const noexcept -> const Calls& { return m_calls; }

  private:
    static constexpr uint32t kBinding = 9U;

    SwvkShaderMetadata       m_info;
    Calls                    m_calls;
};

auto makeMetadata(VkShaderStageFlagBits stage, SwvkShaderFlags flags = {}) -> SwvkShaderMetadata {
  SwvkShaderMetadata result;
  result.stage            = stage;
  result.flags            = flags;
  result.patchVertexCount = stage == VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT ? kPatchVertices : 0U;
  return result;
}

auto makeShader(VkShaderStageFlagBits stage, SwvkShaderFlags flags = {}) -> Rc<TestShader> {
  return makeRc<TestShader>(makeMetadata(stage, flags));
}

auto makeVertexShader() -> Rc<TestShader> {
  return makeShader(VK_SHADER_STAGE_VERTEX_BIT, SwvkShaderFlag::kExportsPosition);
}

auto makeKey(dakt::initializer_list<Rc<TestShader>> shaders) -> SwvkShaderPipelineLibraryKey {
  SwvkShaderPipelineLibraryKey key;

  for (const Rc<TestShader>& shader : shaders) {
    key.addShader(shader);
  }

  return key;
}

/// @returns An I/O set with one variable of four components
auto makeIo(uint8t location) -> SwvkShaderIo {
  SwvkShaderIoVar var;
  var.location       = location;
  var.componentCount = 4U;

  SwvkShaderIo result;
  result.add(var);
  return result;
}

/// @brief Creates layouts and keeps them, as the pipeline manager does
class TestFactory final : public SwvkPipelineLayoutFactory {

  public:
    explicit TestFactory(SwvkDevice* device)
        : m_device(device)
        , m_spec_data_set(device, SwvkDescriptorSetLayoutKey()) {}

    [[nodiscard]] auto createDescriptorSetLayout(const SwvkDescriptorSetLayoutKey& key)
      -> const SwvkDescriptorSetLayout* override {
      return &m_set_layouts.try_emplace(key, m_device, key).first->second;
    }

    [[nodiscard]] auto createPipelineLayout(const SwvkPipelineLayoutKey& key)
      -> const SwvkPipelineLayout* override {
      return &m_pipeline_layouts.try_emplace(key, m_device, key, getGlobals()).first->second;
    }

  private:
    SwvkDevice*             m_device;
    SwvkDescriptorSetLayout m_spec_data_set;

    // Pipeline layouts refer to set layouts, so they are destroyed first
    dakt::unordered_map<SwvkDescriptorSetLayoutKey, SwvkDescriptorSetLayout, SwvkHash, SwvkEq>
      m_set_layouts;
    dakt::unordered_map<SwvkPipelineLayoutKey, SwvkPipelineLayout, SwvkHash, SwvkEq>
      m_pipeline_layouts;

    /// The size of the specialization data buffer is computed from its set layout
    [[nodiscard]] auto getGlobals() const noexcept -> SwvkPipelineLayoutGlobals {
      return {.specDataSetLayout = m_spec_data_set.getSetLayout()};
    }
};

/// @brief Optional features of a fake device
struct Options {
    Model       model             = Model::kLegacy;
    bool        pipelineLibraries = true;
    bool        dynamicState3     = false;
    bool        sampleLocations   = false;
    bool        identifiers       = false;
    const char* config            = nullptr;
};

auto makeDevice(const Options& options) -> Rc<SwvkDevice> {
  fake::state()                 = {};
  fake::state().dynamicState3   = options.dynamicState3;
  fake::state().sampleLocations = options.sampleLocations;
  fake::state().identifiers     = options.identifiers;

  test::fake::Device physical;
  fake::useModel(physical, options.model, options.pipelineLibraries);
  driver().devices = {physical};

  ::SetEnvironmentVariableA("SWVK_CONFIG", options.config);

  const Rc<SwvkInstance> Instance = makeRc<SwvkInstance>(
    SwvkInstanceFlag::kClientApiIsD3D9, &test::fake::descriptor_info::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @brief A device with everything that a pipeline library needs
///
/// Creating one forgets the fake pipelines, so a check must not use two that have any.
struct Setup {
    explicit Setup(const Options& options = {})
        : device(makeDevice(options))
        , factory(device.ptr()) {}

    Rc<SwvkDevice>    device;
    TestFactory       factory;
    SwvkPipelineStats stats;
};

/// @returns The last pipeline that was created
auto lastPipeline() -> const fake::Pipeline& {
  return *fake::state().pipelines.back();
}

auto hasState(const fake::Pipeline& pipeline, VkDynamicState state) -> bool {
  return dakt::ranges::find(pipeline.dynamicStates, state) != pipeline.dynamicStates.end();
}

void checkShader(test::Checker& checker) {
  const Rc<TestShader> First  = makeVertexShader();
  const Rc<TestShader> Second = makeVertexShader();

  checker.check(First->getCookie() != 0U && Second->getCookie() == First->getCookie() + 1U,
                "cookies are unique");
  checker.check(
    SwvkShader::getCookie(First) == First->getCookie() && SwvkShader::getCookie(nullptr) == 0U,
    "the cookie of a shader that may be null");

  checker.check(First->calls().metadata == 0, "metadata is not queried early");
  checker.check(First->metadata().stage
                  == VK_SHADER_STAGE_VERTEX_BIT
                  && &First->metadata()
                  == &First->metadata()
                  && First->calls().metadata
                  == 1,
                "metadata is queried once");

  checker.check(First->needsCompile() && First->notifyCompile(), "a new shader needs compilation");
  checker.check(!First->needsCompile() && !First->notifyCompile(),
                "compilation is reported only once");

  checker.check(SwvkShader::getShaderDumpPath() == "dump/path", "path for shader dumps");
}

void checkLinkage(test::Checker& checker) {
  using Change                 = void (*)(SwvkShaderLinkage&);
  constexpr auto      kChanges = dakt::to_array<Change>({
   [](SwvkShaderLinkage& linkage) -> void { linkage.fsDualSrcBlend = true; },
   [](SwvkShaderLinkage& linkage) -> void { linkage.fsFlatShading = true; },
   [](SwvkShaderLinkage& linkage) -> void { linkage.sampleLocations = true; },
   [](SwvkShaderLinkage& linkage) -> void { linkage.semanticIo = true; },
   [](SwvkShaderLinkage& linkage) -> void { linkage.prevStageOutputs = {}; },
   [](SwvkShaderLinkage& linkage) -> void { linkage.prevStageOutputs = makeIo(2U); },
   [](SwvkShaderLinkage& linkage) -> void { linkage.prevStageOutputs.add({}); },
   [](SwvkShaderLinkage& linkage) -> void {
     linkage.rtSwizzles.front().r = VK_COMPONENT_SWIZZLE_B;
   },
   [](SwvkShaderLinkage& linkage) -> void {
     linkage.rtSwizzles.front().g = VK_COMPONENT_SWIZZLE_B;
   },
   [](SwvkShaderLinkage& linkage) -> void {
     linkage.rtSwizzles.back().b = VK_COMPONENT_SWIZZLE_ONE;
   },
   [](SwvkShaderLinkage& linkage) -> void {
     linkage.rtSwizzles.back().a = VK_COMPONENT_SWIZZLE_ONE;
   },
  });

  SwvkShaderLinkage   base;
  base.prevStageOutputs  = makeIo(1U);

  SwvkShaderLinkage same = base;
  checker.check(base.eq(same) && base.hash() == same.hash(), "equal pipeline state");

  same.inputTopology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
  same.prevStage     = VK_SHADER_STAGE_VERTEX_BIT;
  checker.check(base.eq(same) && base.hash() == same.hash(),
                "the topology and the previous stage are not compared, as upstream");

  for (const auto& modify : kChanges) {
    SwvkShaderLinkage other = base;
    modify(other);
    checker.check(!base.eq(other) && !other.eq(base) && base.hash() != other.hash(),
                  "every other member matters");
  }
}

void checkKey(test::Checker& checker) {
  const Rc<TestShader>               Vs    = makeVertexShader();
  const Rc<TestShader>               Gs    = makeShader(VK_SHADER_STAGE_GEOMETRY_BIT);
  const Rc<TestShader>               Fs    = makeShader(VK_SHADER_STAGE_FRAGMENT_BIT);

  const SwvkShaderPipelineLibraryKey Empty = makeKey({});
  const SwvkShaderPipelineLibraryKey VsKey = makeKey({Vs});
  const SwvkShaderPipelineLibraryKey All   = makeKey({Vs, Gs, Fs});

  checker.check(Empty.getShaderCount() == 0U && All.getShaderCount() == 3U, "number of shaders");
  checker.check(All.getShader(1U)
                  == Gs.ptr()
                  && All.findShader(VK_SHADER_STAGE_FRAGMENT_BIT)
                  == Fs.ptr()
                  && All.findShader(VK_SHADER_STAGE_COMPUTE_BIT)
                  == nullptr,
                "shaders by index and by stage");
  checker.check(Empty.findLastPreRasterShader()
                  == nullptr
                  && makeKey({Fs}).findLastPreRasterShader()
                  == nullptr
                  && VsKey.findLastPreRasterShader()
                  == Vs.ptr()
                  && All.findLastPreRasterShader()
                  == Gs.ptr(),
                "last shader before the rasterizer");
  checker.check(!Empty.hasRasterizerDiscard()
                  && !makeKey({Fs}).hasRasterizerDiscard()
                  && !VsKey.hasRasterizerDiscard()
                  && All.hasRasterizerDiscard(),
                "nothing is rasterized if the last shader writes no position");

  checker.check(VsKey.eq(makeKey({Vs})) && VsKey.hash() == makeKey({Vs}).hash(), "equal keys");
  checker.check(!VsKey.eq(makeKey({makeVertexShader()}))
                  && !VsKey.eq(Empty)
                  && !VsKey.eq(All)
                  && VsKey.hash()
                  != Empty.hash()
                  && VsKey.hash()
                  != All.hash(),
                "keys of other shaders");
}

void checkStageInfo(test::Checker& checker) {
  const Setup               Legacy;
  const SwvkShaderStageInfo Empty(Legacy.device.ptr(), nullptr);
  checker.check(Empty.getStageInfos().empty(), "no stages at first");

  SwvkShaderStageInfo        stages(Legacy.device.ptr(), nullptr);
  const VkSpecializationInfo SpecInfo = {};

  SpirvCodeBuffer            code(shaders::kDummyFrag);
  const uint32t*             pWords = code.data();
  stages.addStage(VK_SHADER_STAGE_VERTEX_BIT, dakt::move(code), &SpecInfo);

  auto identifier =
    vk::makeStruct<VkShaderModuleIdentifierEXT>(VK_STRUCTURE_TYPE_SHADER_MODULE_IDENTIFIER_EXT);
  identifier.identifierSize = ~0U;
  dakt::ranges::fill(identifier.identifier, uint8t{4U});
  stages.addStage(VK_SHADER_STAGE_FRAGMENT_BIT, identifier, nullptr);

  // The identifier is copied
  dakt::ranges::fill(identifier.identifier, uint8t{0U});

  const auto        Infos  = stages.getStageInfos();
  const fake::Stage First  = fake::detail::copyStage(Infos[0U]);
  const fake::Stage Second = fake::detail::copyStage(Infos[1U]);

  checker.check(Infos.size()
                  == 2U
                  && static_cast<const VkShaderModuleCreateInfo*>(Infos[0U].pNext)->pCode
                  == pWords
                  && dakt::ranges::equal(First.code, shaders::kDummyFrag),
                "code is taken over");
  checker.check(First.stage
                  == VK_SHADER_STAGE_VERTEX_BIT
                  && First.entryPoint
                  == "main"
                  && Infos[0U].pSpecializationInfo
                  == &SpecInfo
                  && !First.hasMapping,
                "stage with code");
  checker.check(Second.stage
                  == VK_SHADER_STAGE_FRAGMENT_BIT
                  && Second.entryPoint
                  == "main"
                  && !Second.hasSpecInfo
                  && Second.code.empty()
                  && Second.identifier
                  == dakt::vector<uint8t>(VK_MAX_SHADER_MODULE_IDENTIFIER_SIZE_EXT, uint8t{4U}),
                "stage with an identifier, whose size is limited");
}

void checkVertexLibrary(test::Checker& checker) {
  Setup                           setup;
  const Rc<TestShader>            Vs = makeVertexShader();
  SwvkShaderPipelineLibraryHandle first;

  {
    SwvkShaderPipelineLibrary library(
      setup.device.ptr(), &setup.factory, &setup.stats, makeKey({Vs}));
    checker.check(Vs->calls().compile == 0 && Vs->needsCompile(), "nothing is compiled early");

    first                          = library.acquirePipelineHandle();
    const fake::Pipeline& pipeline = lastPipeline();

    checker.check(&fake::pipelineOf(first.handle) == &pipeline && first.linkFlags == 0U,
                  "handle of the pipeline");
    checker.check(pipeline.libraryFlags
                    == VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT
                    && pipeline.flags
                    == VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR,
                  "flags of a vertex shader library");
    checker.check(pipeline.stages.size()
                    == 1U
                    && TestShader::isCode(pipeline.stages.front(),
                                          VK_SHADER_STAGE_VERTEX_BIT,
                                          1U + SwvkDescriptorSets::kGpIndependentVsResources),
                  "code uses the bindings of independent sets");
    checker.check(!Vs->calls().hadLinkage, "no pipeline state is known");
    checker.check(pipeline.dynamicStates
                    == dakt::vector<VkDynamicState>{VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
                                                    VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
                                                    VK_DYNAMIC_STATE_DEPTH_BIAS,
                                                    VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
                                                    VK_DYNAMIC_STATE_CULL_MODE,
                                                    VK_DYNAMIC_STATE_FRONT_FACE}
                    && pipeline.rasterizerDiscard
                    == false
                    && pipeline.depthClip
                    == true
                    && pipeline.hasViewport
                    && !pipeline.patchControlPoints.has_value()
                    && !pipeline.multisample.has_value(),
                  "state of a vertex shader library");
    checker.check(setup.stats.numGraphicsLibraries
                    == 1U
                    && setup.stats.numComputePipelines
                    == 0U
                    && !Vs->needsCompile()
                    && Vs->calls().compile
                    == 1,
                  "compilation is reported");

    checker.check(library.acquirePipelineHandle().handle == first.handle, "pipeline is kept");
    library.releasePipelineHandle();
    library.releasePipelineHandle();
    library.compilePipeline();
    checker.check(fake::state().createCalls == 1 && pipeline.destroyCalls == 0,
                  "pipelines are not tracked by default");
  }

  checker.check(fake::pipelineOf(first.handle).destroyCalls == 1, "destroyed with the library");
}

void checkVertexVariants(test::Checker& checker) {
  Setup setup({.model = Model::kHeap, .dynamicState3 = true});

  {
    SwvkShaderPipelineLibrary library(
      setup.device.ptr(), &setup.factory, &setup.stats, makeKey({makeVertexShader()}));
    library.compilePipeline();

    checker.check((lastPipeline().flags & VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT)
                    != 0U
                    && lastPipeline().stages.front().hasMapping,
                  "descriptor heaps need a flag and a mapping");
    checker.check(hasState(lastPipeline(), VK_DYNAMIC_STATE_DEPTH_CLIP_ENABLE_EXT)
                    && !lastPipeline().depthClip.has_value(),
                  "dynamic depth clip");
    checker.check(library.acquirePipelineHandle().handle
                    == fake::detail::handleOf<VkPipeline>(*fake::state().pipelines.back())
                    && fake::state().createCalls
                    == 1,
                  "a pipeline compiled in advance is used");
  }

  // Without a position, there is no dynamic state
  SwvkShaderPipelineLibrary discard(setup.device.ptr(),
                                    &setup.factory,
                                    &setup.stats,
                                    makeKey({makeShader(VK_SHADER_STAGE_VERTEX_BIT)}));
  discard.compilePipeline();
  checker.check(lastPipeline().rasterizerDiscard == true && lastPipeline().dynamicStates.empty(),
                "library without rasterization");

  const Rc<TestShader>      Vs = makeVertexShader();
  SwvkShaderPipelineLibrary tessellation(
    setup.device.ptr(),
    &setup.factory,
    &setup.stats,
    makeKey(
      {Vs,
       makeShader(VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT),
       makeShader(VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, SwvkShaderFlag::kExportsPosition)}));
  tessellation.compilePipeline();
  checker.check(lastPipeline().stages.size()
                  == 3U
                  && lastPipeline().patchControlPoints
                  == kPatchVertices
                  && lastPipeline().rasterizerDiscard
                  == false,
                "library with tessellation");
  checker.check(Vs->needsCompile(), "only the library of a single shader counts for it");
}

void checkFragmentLibrary(test::Checker& checker) {
  constexpr usize kBaseStates = 8U;

  Setup           plain({.model = Model::kBuffer});

  // A pipeline library without a fragment shader needs one nevertheless
  SwvkShaderPipelineLibrary empty(
    plain.device.ptr(), &plain.factory, &plain.stats, SwvkShaderPipelineLibraryKey());
  empty.compilePipeline();

  checker.check(lastPipeline().stages.front().stage
                  == VK_SHADER_STAGE_FRAGMENT_BIT
                  && dakt::ranges::equal(lastPipeline().stages.front().code, shaders::kDummyFrag),
                "dummy fragment shader");
  checker.check(
    lastPipeline().libraryFlags
      == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT
      && lastPipeline().flags
      == (VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_2_DESCRIPTOR_BUFFER_BIT_EXT),
    "flags of a fragment shader library");
  checker.check(hasState(lastPipeline(), VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE)
                  && hasState(lastPipeline(), VK_DYNAMIC_STATE_STENCIL_OP)
                  && !hasState(lastPipeline(), VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_EXT)
                  && lastPipeline().hasDepthStencil
                  && !lastPipeline().multisample.has_value()
                  && !lastPipeline().rasterizerDiscard.has_value(),
                "state of a fragment shader library");

  // Depth bounds are the only other state that every fake device supports
  checker.check(
    lastPipeline().dynamicStates.size()
      == (hasState(lastPipeline(), VK_DYNAMIC_STATE_DEPTH_BOUNDS) ? kBaseStates + 2U : kBaseStates),
    "number of dynamic states");

  SwvkShaderPipelineLibrary sampleRate(
    plain.device.ptr(),
    &plain.factory,
    &plain.stats,
    makeKey({makeShader(VK_SHADER_STAGE_FRAGMENT_BIT, SwvkShaderFlag::kHasSampleRateShading)}));
  sampleRate.compilePipeline();
  const fake::Multisample Multisample = lastPipeline().multisample.value_or(fake::Multisample{});
  checker.check(Multisample.samples
                  == VK_SAMPLE_COUNT_1_BIT
                  && Multisample.sampleShading
                  && Multisample.hasSampleMask
                  && !hasState(lastPipeline(), VK_DYNAMIC_STATE_SAMPLE_MASK_EXT),
                "sample rate shading with one sample");
}

void checkFragmentDynamicState(test::Checker& checker) {
  Setup      setup({.dynamicState3 = true, .sampleLocations = true});

  const auto Compile = [&setup](SwvkShaderFlags flags) -> const fake::Pipeline& {
    SwvkShaderPipelineLibrary library(setup.device.ptr(),
                                      &setup.factory,
                                      &setup.stats,
                                      makeKey({makeShader(VK_SHADER_STAGE_FRAGMENT_BIT, flags)}));
    library.compilePipeline();
    return lastPipeline();
  };

  const fake::Pipeline& plain = Compile({});
  checker.check(hasState(plain, VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_ENABLE_EXT)
                  && hasState(plain, VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_EXT)
                  && !hasState(plain, VK_DYNAMIC_STATE_RASTERIZATION_SAMPLES_EXT),
                "dynamic sample locations");

  const fake::Pipeline& sampleRate = Compile(SwvkShaderFlag::kHasSampleRateShading);
  checker.check(
    hasState(sampleRate, VK_DYNAMIC_STATE_RASTERIZATION_SAMPLES_EXT)
      && hasState(sampleRate, VK_DYNAMIC_STATE_SAMPLE_MASK_EXT)
      && hasState(sampleRate, VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT)
      && !sampleRate.multisample.value_or(fake::Multisample{.hasSampleMask = true}).hasSampleMask,
    "dynamic sample count");

  const fake::Pipeline& sampleMask =
    Compile(SwvkShaderFlag::kHasSampleRateShading | SwvkShaderFlag::kExportsSampleMask);
  checker.check(hasState(sampleMask, VK_DYNAMIC_STATE_SAMPLE_MASK_EXT)
                  && !hasState(sampleMask, VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT),
                "no alpha to coverage if the shader writes the sample mask");
}

void checkComputePipeline(test::Checker& checker) {
  Setup                     setup;
  SwvkShaderPipelineLibrary library(setup.device.ptr(),
                                    &setup.factory,
                                    &setup.stats,
                                    makeKey({makeShader(VK_SHADER_STAGE_COMPUTE_BIT)}));

  checker.check(library.acquirePipelineHandle().handle != VK_NULL_HANDLE, "compute pipeline");
  checker.check(
    lastPipeline().bindPoint
      == VK_PIPELINE_BIND_POINT_COMPUTE
      && lastPipeline().flags
      == 0U
      && TestShader::isCode(lastPipeline().stages.front(), VK_SHADER_STAGE_COMPUTE_BIT, 0U),
    "compute pipelines are complete and use merged bindings");
  checker.check(setup.stats.numComputePipelines == 1U && setup.stats.numGraphicsLibraries == 0U,
                "compute pipelines are counted");
}

void checkComputeHeap(test::Checker& checker) {
  Setup                     heap({.model = Model::kHeap});
  SwvkShaderPipelineLibrary heapLibrary(heap.device.ptr(),
                                        &heap.factory,
                                        &heap.stats,
                                        makeKey({makeShader(VK_SHADER_STAGE_COMPUTE_BIT)}));
  heapLibrary.compilePipeline();
  checker.check(lastPipeline().flags == VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT,
                "compute pipeline with descriptor heaps");
}

void checkUnsupported(test::Checker& checker) {
  Setup      setup;

  const auto CanCreate = [&setup](SwvkShaderPipelineLibraryKey key) -> bool {
    SwvkShaderPipelineLibrary library(
      setup.device.ptr(), &setup.factory, &setup.stats, dakt::move(key));
    return library.acquirePipelineHandle().handle != VK_NULL_HANDLE;
  };

  const Rc<TestShader> Tes = makeShader(VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT);
  const Rc<TestShader> Gs  = makeShader(VK_SHADER_STAGE_GEOMETRY_BIT);
  checker.check(!CanCreate(makeKey({Gs}))
                  && !CanCreate(makeKey({Tes}))
                  && !CanCreate(makeKey({makeShader(VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT)})),
                "a vertex shader is needed");
  checker.check(CanCreate(makeKey({makeVertexShader(), Gs})), "vertex and geometry shader");
  checker.check(setup.stats.numGraphicsLibraries == 4U && Gs->needsCompile(),
                "libraries are counted even if they cannot be created");

  const auto WithPatch = [](uint32t vertexCount) -> SwvkShaderPipelineLibraryKey {
    SwvkShaderMetadata metadata = makeMetadata(VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT);
    metadata.patchVertexCount   = vertexCount;
    return makeKey({makeVertexShader(), makeRc<TestShader>(metadata)});
  };

  constexpr uint32t kMaxPatch = 32U;
  checker.check(!CanCreate(WithPatch(0U))
                  && CanCreate(WithPatch(1U))
                  && CanCreate(WithPatch(kMaxPatch))
                  && !CanCreate(WithPatch(kMaxPatch + 1U)),
                "size of a patch");

  const auto WithSpecConstant = [](VkShaderStageFlagBits stage) -> SwvkShaderPipelineLibraryKey {
    SwvkShaderMetadata metadata = makeMetadata(stage);
    metadata.specConstantMask   = 1U;
    return makeKey({makeRc<TestShader>(metadata)});
  };

  checker.check(CanCreate(WithSpecConstant(VK_SHADER_STAGE_VERTEX_BIT))
                  && !CanCreate(WithSpecConstant(VK_SHADER_STAGE_COMPUTE_BIT)),
                "specialization constants of compute shaders");

  const auto WithIo = [](uint8t output, uint8t input) -> SwvkShaderPipelineLibraryKey {
    SwvkShaderMetadata vs = makeMetadata(VK_SHADER_STAGE_VERTEX_BIT);
    vs.outputs            = makeIo(output);
    SwvkShaderMetadata gs = makeMetadata(VK_SHADER_STAGE_GEOMETRY_BIT);
    gs.inputs             = makeIo(input);
    return makeKey({makeRc<TestShader>(vs), makeRc<TestShader>(gs)});
  };

  checker.check(CanCreate(WithIo(1U, 1U)) && !CanCreate(WithIo(1U, 2U)),
                "inputs have to match the outputs of the previous stage");

  Setup                     basic({.pipelineLibraries = false});
  const Rc<TestShader>      Vs = makeVertexShader();
  SwvkShaderPipelineLibrary library(
    basic.device.ptr(), &basic.factory, &basic.stats, makeKey({Vs}));
  checker.check(library.acquirePipelineHandle().handle
                  == VK_NULL_HANDLE
                  && fake::state().createCalls
                  == 0
                  && Vs->calls().compile
                  == 1
                  && Vs->needsCompile(),
                "device without pipeline libraries");
}

void checkIdentifiers(test::Checker& checker) {
  constexpr uint8t          kCodeSize = 3U;

  Setup                     setup({.identifiers = true});
  const Rc<TestShader>      Vs = makeVertexShader();
  SwvkShaderPipelineLibrary library(
    setup.device.ptr(), &setup.factory, &setup.stats, makeKey({Vs}));

  library.compilePipeline();
  const VkShaderModuleIdentifierEXT Identifier =
    library.getModuleIdentifier(VK_SHADER_STAGE_VERTEX_BIT);
  checker.check(Identifier.identifierSize
                  == fake::kIdentifierSize
                  && Identifier.identifier[0U]
                  == kCodeSize
                  && fake::state().identifierCalls
                  == 1
                  && Vs->calls().code
                  == 1,
                "the identifier is queried when the code is created");

  bool thrown = false;

  try {
    static_cast<void>(library.getModuleIdentifier(VK_SHADER_STAGE_ALL));
  } catch (const SwvkError&) {
    thrown = true;
  }

  checker.check(thrown, "identifier of an invalid stage");
}

void checkNoIdentifiers(test::Checker& checker) {
  // Without support, the size stays 0
  Setup                     basic;
  SwvkShaderPipelineLibrary basicLibrary(
    basic.device.ptr(), &basic.factory, &basic.stats, makeKey({makeVertexShader()}));
  basicLibrary.compilePipeline();
  checker.check(basicLibrary.getModuleIdentifier(VK_SHADER_STAGE_VERTEX_BIT).identifierSize
                  == 0U
                  && fake::state().identifierCalls
                  == 0,
                "module identifiers are optional");
}

void checkLifetime(test::Checker& checker) {
  Setup                setup({.identifiers = true, .config = "swvk.trackPipelineLifetime = True"});
  const Rc<TestShader> Vs = makeVertexShader();
  SwvkShaderPipelineLibrary library(
    setup.device.ptr(), &setup.factory, &setup.stats, makeKey({Vs}));

  library.compilePipeline();
  checker.check(fake::state().pipelines.size() == 1U && lastPipeline().destroyCalls == 1,
                "a pipeline compiled in advance only fills the cache");
  library.compilePipeline();
  checker.check(fake::state().createCalls == 1, "and is compiled once");

  const SwvkShaderPipelineLibraryHandle Handle = library.acquirePipelineHandle();
  checker.check(Handle.linkFlags
                  == VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT
                  && lastPipeline().stages.front().code.empty()
                  && lastPipeline().stages.front().identifier.size()
                  == fake::kIdentifierSize
                  && Vs->calls().code
                  == 1,
                "a pipeline that was compiled before is created from its identifier");

  static_cast<void>(library.acquirePipelineHandle());
  library.releasePipelineHandle();
  checker.check(lastPipeline().destroyCalls == 0, "a pipeline in use");
  library.releasePipelineHandle();
  checker.check(lastPipeline().destroyCalls == 1, "a pipeline that is no longer used");

  fake::state().cached = false;
  checker.check(library.acquirePipelineHandle().linkFlags
                  == 0U
                  && !lastPipeline().stages.front().code.empty()
                  && fake::state().createCalls
                  == 4
                  && fake::state().pipelines.size()
                  == 3U
                  && Vs->calls().code
                  == 2,
                "a pipeline that is not in the cache of the driver");
  library.releasePipelineHandle();

  checker.check(setup.stats.numGraphicsLibraries == 1U, "libraries are counted once");
}

void checkFailures(test::Checker& checker) {
  Setup setup;

  for (const VkShaderStageFlagBits Stage :
       {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT}) {
    SwvkShaderPipelineLibrary library(
      setup.device.ptr(), &setup.factory, &setup.stats, makeKey({makeShader(Stage)}));

    fake::state().createFailures = 1;
    library.compilePipeline();
    checker.check(library.acquirePipelineHandle().handle != VK_NULL_HANDLE,
                  "a pipeline that failed in advance is tried again");
  }

  SwvkShaderPipelineLibrary library(
    setup.device.ptr(), &setup.factory, &setup.stats, makeKey({makeVertexShader()}));
  fake::state().createFailures = 1;
  checker.check(library.acquirePipelineHandle().handle
                  == VK_NULL_HANDLE
                  && library.acquirePipelineHandle().handle
                  == VK_NULL_HANDLE,
                "a pipeline that failed when it was needed stays null, as upstream");
}

auto run() -> int {
  test::Checker checker;

  ::SetEnvironmentVariableA("SWVK_SHADER_DUMP_PATH", "dump/path");
  fake::install();

  checkShader(checker);
  checkLinkage(checker);
  checkKey(checker);
  checkStageInfo(checker);
  checkVertexLibrary(checker);
  checkVertexVariants(checker);
  checkFragmentLibrary(checker);
  checkFragmentDynamicState(checker);
  checkComputePipeline(checker);
  checkComputeHeap(checker);
  checkUnsupported(checker);
  checkIdentifiers(checker);
  checkNoIdentifiers(checker);
  checkLifetime(checker);
  checkFailures(checker);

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
