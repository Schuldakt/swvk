/// @file device_draw_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks what a draw hands to the backend for each part of the state that has changed, on a
///        fake driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/fixed_function.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/spec_data.hxx>
#include <d3d9/state.hxx>
#include <d3d9/texture.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_access.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_renderpass.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/pipeline_database.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/stats.hxx>
#include <util/library.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace test::d3d9 {

struct BoundTextures {
    using Type = dakt::array<D3D9CommonTexture*, kD3D9SamplerCount> D3D9DeviceEx::*;
    friend auto memberOf(BoundTextures tag) noexcept -> Type;
};

template struct Expose<BoundTextures, &D3D9DeviceEx::m_bound_textures>;

} // namespace test::d3d9

namespace test::context {

struct Resources {
    using Type = dakt::array<SwvkViewPair, kMaxNumResourceSlots> SwvkContext::*;
    friend auto memberOf(Resources tag) noexcept -> Type;
};

template struct Expose<Resources, &SwvkContext::m_resources>;

struct Samplers {
    using Type = dakt::array<Rc<SwvkSampler>, kMaxNumSamplerSlots> SwvkContext::*;
    friend auto memberOf(Samplers tag) noexcept -> Type;
};

template struct Expose<Samplers, &SwvkContext::m_samplers>;

} // namespace test::context

namespace {

using enum D3D9DeviceDirtyFlag;

using test::DeviceSetup;
using test::d3d9::Access;
using test::draw::Canvas;
using test::draw::Color;
using test::draw::kEverything;
using test::draw::kHalf;
using test::draw::kSize;
using Flags              = D3D9DeviceDirtyFlags;
using Index              = D3D9ConstantBufferIndex;

constexpr float kQuarter = 0.25F;
constexpr float kMiddle  = 0.5F;
constexpr float kLarge   = 2.0F;

// The driver

/// @brief The pipelines that were created. They are never looked at.
struct Pipelines {
    Mutex                                   mutex;
    dakt::vector<dakt::unique_ptr<uint32t>> objects;
};

auto pipelines() -> Pipelines& {
  static Pipelines instance;
  return instance;
}

VKAPI_ATTR auto VKAPI_CALL createGraphicsPipelines(VkDevice /*device*/,
                                                   VkPipelineCache /*cache*/,
                                                   uint32t /*count*/,
                                                   const VkGraphicsPipelineCreateInfo* /*info*/,
                                                   const VkAllocationCallbacks* /*allocator*/,
                                                   VkPipeline* pipeline) -> VkResult {
  const dakt::scoped_lock Lock(pipelines().mutex);
  pipelines().objects.push_back(dakt::make_unique<uint32t>(0U));
  void* pHandle = pipelines().objects.back().get();
  *pipeline     = static_cast<VkPipeline>(pHandle);
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroyPipeline(VkDevice /*device*/,
                                           VkPipeline /*pipeline*/,
                                           const VkAllocationCallbacks* /*allocator*/) {
}

VKAPI_ATTR void VKAPI_CALL updateDescriptorSets(VkDevice /*device*/,
                                                uint32t /*writeCount*/,
                                                const VkWriteDescriptorSet* /*writes*/,
                                                uint32t /*copyCount*/,
                                                const VkCopyDescriptorSet* /*copies*/) {
}

// The device

/// @brief A device with a render target, and with everything that one draw needs
class Setup {

  public:
    explicit Setup(const char* config = "")
        : m_setup(test::fake::renderpass::createDevice({.config = config}))
        , m_canvas(m_setup)
        , m_access(m_setup.device())
        , m_target(m_canvas.createTarget())
        , m_depth(m_canvas.createDepth()) {
      constexpr auto kIndices = dakt::to_array<uint16t>({0U, 1U, 2U});
      const auto     Vertices = test::draw::makeQuad(kEverything, Color::kWhite);

      m_vertices = m_canvas.createVertices(dakt::span<const test::draw::WindowVertex>(Vertices));
      m_indices  = m_canvas.createIndices(kIndices);

      m_setup->SetRenderTarget(0U, m_target.ptr());
      m_setup->SetDepthStencilSurface(m_depth.ptr());
      m_setup->SetStreamSource(0U, m_vertices.ptr(), 0U, sizeof(test::draw::WindowVertex));
      m_setup->SetIndices(m_indices.ptr());
    }

    [[nodiscard]] auto operator->() const noexcept -> D3D9DeviceEx* { return m_setup.device(); }

    [[nodiscard]] auto canvas() const noexcept -> const Canvas& { return m_canvas; }

    [[nodiscard]] auto access() const noexcept -> const Access& { return m_access; }

    [[nodiscard]] auto target() const noexcept -> IDirect3DSurface9* { return m_target.ptr(); }

    [[nodiscard]] auto depth() const noexcept -> IDirect3DSurface9* { return m_depth.ptr(); }

    void               draw() const { (void)m_setup->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0U, 2U); }

    void               drawIndexed() const {
      (void)m_setup->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0U, 3U, 0U, 1U);
    }

    /// @returns The textures that a draw takes instead of looking for them
    [[nodiscard]] auto boundTextures() const noexcept
      -> const dakt::array<D3D9CommonTexture*, kD3D9SamplerCount>& {
      return m_setup.device()->*memberOf(test::d3d9::BoundTextures{});
    }

    /// @brief Runs a function with the state of the context, after everything that was recorded
    template <typename Fn> void inspect(const Fn& fn) const {
      m_access.emit([&fn](SwvkContext* context) -> void {
        fn(*context, test::context::Access(*context).state());
      });
      synchronize();
    }

    void synchronize() const { m_setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll); }

  private:
    DeviceSetup                 m_setup;
    Canvas                      m_canvas;
    Access                      m_access;
    Com<IDirect3DSurface9>      m_target;
    Com<IDirect3DSurface9>      m_depth;
    Com<IDirect3DVertexBuffer9> m_vertices;
    Com<IDirect3DIndexBuffer9>  m_indices;
};

/// @returns Specialization constants as the context has them
auto specOf(const SwvkContextState& state) -> D3D9SpecData {
  return dakt::bit_cast<D3D9SpecData>(state.gp.constants.data);
}

/// @returns Push data as the context has it
template <typename Block> auto pushOf(const SwvkContextState& state) -> Block {
  dakt::array<dakt::byte, sizeof(Block)> bytes = {};
  const uint32t                          Offset =
    SwvkPushDataBlock::computeBlockOffsetForStage(Block::kStages) + Block::kOffset;
  dakt::ranges::copy(dakt::span(state.pc.constantData).subspan(Offset, sizeof(Block)),
                     bytes.begin());
  return dakt::bit_cast<Block>(bytes);
}

auto fromFloat(float value) -> DWORD {
  return dakt::bit_cast<DWORD>(value);
}

/// @brief A change of the state, and what the backend has after the next draw
struct Case {
    dakt::string_view name;
    /// What the change makes dirty, and the draw has to clean
    Flags flags;
    void  (*change)(const Setup&);
    bool  (*check)(const SwvkContextState&);
};

constexpr DWORD kFactor      = 0x1234'5678U;
constexpr DWORD kReference   = 0x42U;
constexpr LONG  kScissorSize = 10;

/// @returns One case for each flag that a setter of the interface can set
auto makeCases() -> dakt::vector<Case> {
  return {
   {                  .name   = "blend state",
    .flags  = kBlendState,
    .change = [](const Setup& setup) -> void {
    setup->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    setup->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    setup->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    },.check = [](const SwvkContextState& state) -> bool {
const auto& blend = state.gp.state.omBlend[0U];
return blend.blendEnable()
!= VK_FALSE
&& blend.srcColorBlendFactor()
== VK_BLEND_FACTOR_SRC_ALPHA
&& blend.dstAlphaBlendFactor()
== VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
}      },
   {            .name   = "depth and stencil",
    .flags  = kDepthStencilState,
    .change = [](const Setup& setup) -> void {
    setup->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
    setup->SetRenderState(D3DRS_STENCILENABLE, TRUE);
    setup->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_LESS);
    setup->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_INCR);
    }, .check = [](const SwvkContextState& state) -> bool {
 const SwvkDepthStencilState& bound = state.dyn.depthStencilState;
 return bound.depthTest()
 && bound.depthWrite()
 && bound.depthCompareOp()
 == VK_COMPARE_OP_LESS_OR_EQUAL
 && bound.stencilTest()
 && bound.stencilOpBack().passOp()
 == VK_STENCIL_OP_INCREMENT_AND_WRAP;
 }},
   {                   .name   = "rasterizer",
    .flags  = kRasterizerState,
    .change = [](const Setup& setup) -> void {
    setup->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    setup->SetRenderState(D3DRS_SHADEMODE, D3DSHADE_FLAT);
    }, .check = [](const SwvkContextState& state) -> bool {
 return state.dyn.cullMode == VK_CULL_MODE_NONE && state.gp.state.rs.flatShading() != VK_FALSE;
 }},
   {                   .name   = "depth bias",
    .flags  = kDepthBias,
    .change = [](const Setup& setup) -> void {
    setup->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, fromFloat(kMiddle));
    }, .check = [](const SwvkContextState& state) -> bool {
 return state.dyn.depthBias.depthBiasSlope == kMiddle;
 }},
   {                   .name   = "alpha test",
    .flags  = {kAlphaTestState, kPushDataShared},
    .change = [](const Setup& setup) -> void {
    setup->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
    setup->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
    setup->SetRenderState(D3DRS_ALPHAREF, kReference);
    }, .check = [](const SwvkContextState& state) -> bool {
 return specOf(state).alphaTest
 == VK_COMPARE_OP_GREATER_OR_EQUAL
 && pushOf<D3D9SharedPushData>(state).alphaRef
 == kReference;
 }},
   {         .name   = "viewport and scissor",
    .flags  = {kViewportScissor, kFfViewport},
    .change = [](const Setup& setup) -> void {
    constexpr D3DVIEWPORT9 kViewport = {
    .X = 0U, .Y = 0U, .Width = kHalf, .Height = kSize, .MinZ = 0.0F, .MaxZ = 1.0F};
    constexpr RECT kScissor = {
    .left = 2, .top = 1, .right = 2 + kScissorSize, .bottom = 1 + kScissorSize};
    setup->SetViewport(&kViewport);
    setup->SetScissorRect(&kScissor);
    setup->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
    }, .check = [](const SwvkContextState& state) -> bool {
 const VkViewport& viewport = state.vp.viewports[0U];
 const VkRect2D&   scissor  = state.vp.scissorRects[0U];
 return viewport.width
 == static_cast<float>(kHalf)
 && viewport.height
 == -static_cast<float>(kSize)
 && viewport.x
 == kMiddle
 && scissor.offset.x
 == 2
 && scissor.extent.width
 == static_cast<uint32t>(kScissorSize);
 }},
   { .name   = "scissor next to the viewport",
    .flags  = kViewportScissor,
    .change = [](const Setup& setup) -> void {
    constexpr RECT kScissor = {.left = kHalf + 1, .top = 0, .right = kSize, .bottom = kSize};
    setup->SetScissorRect(&kScissor);
    }, .check = [](const SwvkContextState& state) -> bool {
 return state.vp.scissorRects[0U].extent.width == 0U;
 }},
   {                  .name   = "clip planes",
    .flags  = kClipPlanes,
    .change = [](const Setup& setup) -> void {
    constexpr dakt::array<float, 4> kPlane = {1.0F, 0.0F, 0.0F, 0.0F};
    setup->SetClipPlane(1U, kPlane.data());
    setup->SetRenderState(D3DRS_CLIPPLANEENABLE, 2U);
    }, .check = [](const SwvkContextState& state) -> bool {
 return specOf(state).clipPlaneCount == 1U;
 }},
   {                          .name   = "fog",
    .flags  = kFog,
    .change = [](const Setup& setup) -> void {
    setup->SetRenderState(D3DRS_FOGENABLE, TRUE);
    setup->SetRenderState(D3DRS_FOGTABLEMODE, D3DFOG_LINEAR);
    setup->SetRenderState(D3DRS_FOGEND, fromFloat(kQuarter));
    }, .check = [](const SwvkContextState& state) -> bool {
 return specOf(state).fogEnable
 && specOf(state).fogModePixel
 == D3DFOG_LINEAR
 && pushOf<D3D9SharedPushData>(state).fogDistanceEnd
 == kQuarter;
 }},
   {.name   = "texture factor and point size",
    .flags  = {kPushDataFfps, kPushDataVs},
    .change = [](const Setup& setup) -> void {
    setup->SetRenderState(D3DRS_TEXTUREFACTOR, kFactor);
    setup->SetRenderState(D3DRS_POINTSIZE, fromFloat(kLarge));
    }, .check = [](const SwvkContextState& state) -> bool {
 constexpr uint32t kEncoded = 16U;
 return pushOf<D3D9FfpsPushData>(state).textureFactor
 == kFactor
 && pushOf<D3D9VsPushData>(state).pointSize
 == kEncoded;
 }},
   {               .name   = "texture stages",
    .flags  = {kFfPixelShader, kSharedPixelShaderData},
    .change = [](const Setup& setup) -> void {
    setup->SetTextureStageState(0U, D3DTSS_COLORARG2, D3DTA_TFACTOR);
    setup->SetTextureStageState(0U, D3DTSS_CONSTANT, kFactor);
    }, .check = [](const SwvkContextState& state) -> bool {
 constexpr uint32t kSecond = 10U;
 constexpr uint32t kMask   = 0x7U;
 return ((specOf(state).stageArgs[0U] >> kSecond) & kMask) == D3DTA_TFACTOR;
 }},
   {                 .name   = "input layout",
    .flags  = kInputLayout,
    .change = [](const Setup& setup) -> void {
    setup->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR);
    }, .check = [](const SwvkContextState& state) -> bool {
 // Attributes that the vertices do not have come from a binding of their own
 const auto& bindings = state.gp.state.ilBindings;
 return state.gp.state.il.attributeCount()
 == kFixedFunctionInputSignature.size()
 && state.gp.state.il.bindingCount()
 == 2U
 && bindings[0U].binding()
 == 0U
 && bindings[1U].binding()
 == caps::kMaxStreams;
 }},
   {               .name   = "render targets",
    .flags  = kFramebuffer,
    .change = [](const Setup& setup) -> void { setup->SetDepthStencilSurface(nullptr); },
    .check  = [](const SwvkContextState& state) -> bool {
    return state.om.renderTargets.depth.view
    == nullptr
    && state.om.renderTargets.color[0U].view
    != nullptr;
    }   },
  };
}

void checkFlags(test::Checker& checker) {
  const Setup   Drawing;
  const Access& access = Drawing.access();

  // The first draw sets up everything
  Drawing.draw();
  Drawing.drawIndexed();
  // These wait until something uses them
  constexpr Flags kWaiting = {kFfVertexBlend, kPointScale};
  checker.check((access.dirty() & ~kWaiting).isClear(), "the first draw cleans everything");

  Drawing.inspect([&checker](SwvkContext& /*context*/, const SwvkContextState& state) -> void {
    checker.check(state.om.renderTargets.color[0U].view
                    != nullptr
                    && state.om.renderTargets.depth.view
                    != nullptr
                    && state.gp.state.ia.primitiveTopology()
                    == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
                    && state.vi.vertexStrides[0U]
                    == sizeof(test::draw::WindowVertex)
                    && state.vi.indexType
                    == VK_INDEX_TYPE_UINT16,
                  "the state of the first draws");
  });

  for (const Case& entry : makeCases()) {
    (void)access.takeDirty();
    entry.change(Drawing);
    checker.check((access.dirty() & entry.flags) == entry.flags, entry.name);
    Drawing.draw();
    checker.check((access.dirty() & ~kWaiting).isClear(), entry.name);

    Drawing.inspect([&](SwvkContext& /*context*/, const SwvkContextState& state) -> void {
      checker.check(entry.check(state), entry.name);
    });
  }

  // Flags that only the draws set themselves
  Drawing->DrawPrimitiveUP(D3DPT_TRIANGLELIST,
                           1U,
                           test::draw::makeQuad(kEverything, Color::kRed).data(),
                           sizeof(test::draw::WindowVertex));
  Drawing.inspect([&checker](SwvkContext& /*context*/, const SwvkContextState& state) -> void {
    checker.check(state.vi.vertexBuffers[0U].buffer() == nullptr, "the stream is unbound");
  });

  Com<IDirect3DVertexBuffer9> buffer;
  UINT                        offset = 1U;
  UINT                        stride = 1U;
  Drawing->GetStreamSource(0U, &buffer, &offset, &stride);
  checker.check(buffer == nullptr && offset == 0U && stride == 0U, "and forgotten");
}

/// @brief Textures are bound when a shader uses them, and samplers with them
void checkTextures(test::Checker& checker) {
  constexpr uint32t  kUnused = 5U;

  const Setup        Drawing;
  const Access&      access  = Drawing.access();
  const auto         Texture = Drawing.canvas().createTexture(D3DUSAGE_DYNAMIC);
  D3D9CommonTexture* pCommon = getCommonTexture(Texture.ptr());

  Drawing.canvas().showTexture(Texture.ptr());
  Drawing->SetTexture(kUnused, Texture.ptr());
  Drawing->SetSamplerState(0U, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
  checker.check(Drawing.boundTextures()[0U] == pCommon && Drawing.boundTextures()[1U] == nullptr,
                "the device knows the common part of a bound texture");
  Drawing.draw();

  checker.check(access.textures().textureDirty == 1U << kUnused, "only used textures are bound");
  checker.check((access.textures().samplerStateDirty & 1U) == 0U, "and their samplers");

  Drawing->SetTexture(kUnused, nullptr);
  Drawing->SetTexture(0U, nullptr);
  Drawing->SetTextureStageState(0U, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
  Drawing.draw();
  checker.check(Drawing.boundTextures()[0U] == nullptr, "and that there is none");
  checker.check(access.specData().psSamplerTypes != 0U, "a slot without a texture is marked");

  // With a shader that reads the slot
  const auto Ps      = Drawing.canvas().createPixelShader(test::draw::makeTextureShader());
  const auto HasView = [&Drawing]() -> bool {
    bool result = false;
    Drawing.inspect([&result](SwvkContext& context, const SwvkContextState& /*state*/) -> void {
      result = (context.*memberOf(test::context::Resources{}))[0U].imageView != nullptr;
    });
    return result;
  };

  Drawing->SetPixelShader(Ps.ptr());
  Drawing->SetTexture(0U, Texture.ptr());
  Drawing.draw();
  checker.check(HasView(), "the view of the texture");
  Drawing->SetTexture(0U, nullptr);
  Drawing.draw();
  checker.check(!HasView(), "is unbound with the texture");
}

/// @brief The anisotropy and the bias of samplers, from the application and from the options
void checkAnisotropy(test::Checker& checker) {
  constexpr DWORD   kFour = 4U;
  constexpr uint32t kMost = 16U;
  constexpr float   kBias = -0.75F;

  /// @brief States of a sampler, and the anisotropy for them
  struct Row {
      const char*          config     = "d3d9.samplerAnisotropy = 16";
      D3DTEXTUREFILTERTYPE minFilter  = D3DTEXF_LINEAR;
      D3DTEXTUREFILTERTYPE mipFilter  = D3DTEXF_LINEAR;
      DWORD                requested  = 1U;
      float                bias       = 0.0F;
      bool                 hasMips    = true;
      D3DFORMAT            target     = D3DFMT_A8R8G8B8;
      uint32t              anisotropy = 0U;
      D3DRESOURCETYPE      type       = D3DRTYPE_TEXTURE;
      float                lodBias    = 0.0F;
      bool                 isDlaa     = false;
  };

  constexpr auto kAnisotropic  = D3DTEXF_ANISOTROPIC;
  constexpr auto kNone         = "d3d9.samplerAnisotropy = 0";
  constexpr auto kUpstream     = "d3d9.samplerAnisotropy = -1";
  constexpr auto kTwo          = "d3d9.samplerAnisotropy = 2";
  constexpr auto kBiased       = "d3d9.anisotropyLodBias = -0.25; d3d9.samplerAnisotropy = 16";
  constexpr auto kBiasedLinear = "d3d9.anisotropyLodBias = -0.25; d3d9.samplerAnisotropy = 0";
  constexpr auto kBiasedLimited =
    "d3d9.anisotropyLodBias = -0.25; d3d9.clampNegativeLodBias = True; d3d9.samplerAnisotropy = 16";
  constexpr auto kDlaaOther =
    "d3d9.dlaaLodBias = -1.0; d3d9.anisotropyLodBias = -0.25; d3d9.samplerAnisotropy = 16";
  constexpr auto  kDlaaLimit = "d3d9.dlaaLodBias = -5.0; d3d9.samplerAnisotropy = 16";
  constexpr auto  kDlaaClamp = "d3d9.clampNegativeLodBias = True; d3d9.samplerAnisotropy = 16";
  constexpr float kExtra     = -0.25F;
  constexpr float kDlaa      = -0.5F;
  constexpr float kLowest    = -2.0F;

  constexpr auto  kRows      = dakt::to_array<Row>({
   {.anisotropy = kMost},
   {.minFilter = kAnisotropic, .requested = kFour, .anisotropy = kMost},
   {.minFilter = D3DTEXF_POINT},
   {.mipFilter = D3DTEXF_NONE},
   {.minFilter = kAnisotropic, .mipFilter = D3DTEXF_NONE, .requested = kFour, .anisotropy = kFour},
   {.hasMips = false},
   {.minFilter = kAnisotropic, .requested = kFour, .hasMips = false, .anisotropy = kFour},
   {.minFilter = kAnisotropic, .requested = kFour, .hasMips = false, .type = D3DRTYPE_CUBETEXTURE},
   {.minFilter  = kAnisotropic,
    .requested  = kFour,
    .hasMips    = false,
    .anisotropy = kFour,
    .type       = D3DRTYPE_VOLUMETEXTURE},
   {.bias = kBias, .lodBias = kBias},
   {.bias = -kBias, .anisotropy = kMost, .lodBias = -kBias},
   {.minFilter  = kAnisotropic,
    .requested  = kFour,
    .bias       = kBias,
    .anisotropy = kFour,
    .lodBias    = kBias},
   {.target = D3DFMT_R32F},
   {.minFilter = kAnisotropic, .requested = kFour, .target = D3DFMT_R32F, .anisotropy = kFour},
   // Without the option, the application chooses
   {.config = ""},
   {.config = "", .minFilter = kAnisotropic, .requested = kFour, .anisotropy = kFour},
   {.config = "", .minFilter = kAnisotropic, .requested = kMost, .anisotropy = kMost},
   {.config = kNone},
   {.config = kNone, .minFilter = kAnisotropic, .requested = kFour, .anisotropy = kFour},
   {.config = kUpstream},
   {.config = kUpstream, .minFilter = kAnisotropic, .requested = kFour, .anisotropy = kFour},
   {.config = kTwo, .anisotropy = 2U},
   {.config = kTwo, .minFilter = kAnisotropic, .requested = kFour, .anisotropy = kFour},
   // The bias for Nvidia's driver, from an anisotropy of 8 on, on top of that of the application
   {.config = kBiased, .anisotropy = kMost, .lodBias = kExtra},
   {.config = kBiased, .bias = -kBias, .anisotropy = kMost, .lodBias = kExtra - kBias},
   {.config = kBiased, .bias = kBias, .lodBias = kBias},
   {.config     = kBiased,
    .minFilter  = kAnisotropic,
    .requested  = kMost,
    .bias       = kBias,
    .anisotropy = kMost,
    .lodBias    = kBias + kExtra},
   {.config = kBiasedLinear},
   {.config = kBiasedLinear, .minFilter = kAnisotropic, .requested = 7U, .anisotropy = 7U},
   {.config     = kBiasedLinear,
    .minFilter  = kAnisotropic,
    .requested  = 8U,
    .anisotropy = 8U,
    .lodBias    = kExtra},
   {.config = kBiased, .target = D3DFMT_R32F},
   {.config = kBiased, .hasMips = false},
   {.config = kBiased, .anisotropy = kMost, .type = D3DRTYPE_CUBETEXTURE, .lodBias = kExtra},
   {.config = kBiased, .type = D3DRTYPE_VOLUMETEXTURE},
   {.config     = kBiased,
    .minFilter  = kAnisotropic,
    .requested  = kMost,
    .anisotropy = kMost,
    .type       = D3DRTYPE_VOLUMETEXTURE,
    .lodBias    = kExtra},
   {.config     = kNone,
    .minFilter  = kAnisotropic,
    .requested  = kFour,
    .anisotropy = kFour,
    .type       = D3DRTYPE_CUBETEXTURE},
   // The limit is for what applications ask for
   {.config     = kBiasedLimited,
    .minFilter  = kAnisotropic,
    .requested  = kMost,
    .bias       = kBias,
    .anisotropy = kMost,
    .lodBias    = kExtra},
   // The bias for DLAA is on top of all others
   {.anisotropy = kMost, .lodBias = kDlaa, .isDlaa = true},
   {.config = kBiased, .anisotropy = kMost, .lodBias = kDlaa + kExtra, .isDlaa = true},
   {.config = kBiasedLinear, .lodBias = kDlaa, .isDlaa = true},
   {.config = kDlaaOther, .anisotropy = kMost, .lodBias = kExtra},
   {.config = kDlaaOther, .anisotropy = kMost, .lodBias = -1.0F + kExtra, .isDlaa = true},
   {.config = kDlaaLimit, .anisotropy = kMost, .lodBias = kLowest, .isDlaa = true},
   {.config = kDlaaClamp, .anisotropy = kMost, .lodBias = kDlaa, .isDlaa = true},
   {.bias = -kBias, .anisotropy = kMost, .lodBias = kDlaa - kBias, .isDlaa = true},
   // Not for the interface, the shadow map, and textures with one level
   {.bias = kBias, .lodBias = kBias, .isDlaa = true},
   {.target = D3DFMT_R32F, .isDlaa = true},
   {.hasMips = false, .isDlaa = true},
  });

  const auto      CreateTexture =
    [](const Setup& drawing, D3DRESOURCETYPE type, bool hasMips) -> Com<IDirect3DBaseTexture9> {
    const uint32t                Levels = hasMips ? 0U : 1U;
    Com<IDirect3DTexture9>       plane;
    Com<IDirect3DCubeTexture9>   cube;
    Com<IDirect3DVolumeTexture9> volume;

    switch (type) {
      case D3DRTYPE_CUBETEXTURE:
        drawing->CreateCubeTexture(
          kSize, Levels, 0U, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &cube, nullptr);
        return Com<IDirect3DBaseTexture9>(cube.ptr());

      case D3DRTYPE_VOLUMETEXTURE:
        // The fake driver has no images with more slices
        drawing->CreateVolumeTexture(
          kSize, kSize, 1U, Levels, 0U, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &volume, nullptr);
        return Com<IDirect3DBaseTexture9>(volume.ptr());

      default:
        plane = drawing.canvas().createTexture(0U, D3DPOOL_DEFAULT, D3DFMT_A8R8G8B8, kSize, Levels);
        return Com<IDirect3DBaseTexture9>(plane.ptr());
    }
  };

  const auto KeyOf = [](const Setup& drawing) -> SwvkSamplerKey {
    SwvkSamplerKey result;
    drawing.inspect([&result](SwvkContext& context, const SwvkContextState& /*state*/) -> void {
      result = (context.*memberOf(test::context::Samplers{}))[0U]->key();
    });
    return result;
  };

  const auto AnisotropyOf = [&KeyOf](const Setup& drawing) -> uint32t {
    return KeyOf(drawing).properties.anisotropy;
  };

  for (const Row& row : kRows) {
    const Setup Drawing(row.config);
    Drawing.access().applyDlaaActivity(row.isDlaa);
    const auto Texture = CreateTexture(Drawing, row.type, row.hasMips);
    const auto Target  = Drawing.canvas().createTarget(D3DMULTISAMPLE_NONE, row.target);

    Drawing->SetRenderTarget(0U, Target.ptr());
    Drawing.canvas().showTexture(Texture.ptr());
    checker.check(Texture != nullptr, "the texture is created");
    Drawing->SetSamplerState(0U, D3DSAMP_MINFILTER, row.minFilter);
    Drawing->SetSamplerState(0U, D3DSAMP_MIPFILTER, row.mipFilter);
    Drawing->SetSamplerState(0U, D3DSAMP_MAXANISOTROPY, row.requested);
    Drawing->SetSamplerState(0U, D3DSAMP_MIPMAPLODBIAS, fromFloat(row.bias));
    Drawing.draw();
    checker.check(AnisotropyOf(Drawing) == row.anisotropy, "anisotropy of a sampler");

    SwvkSamplerKey expected;
    expected.setLodRange(0.0F, 0.0F, row.lodBias);
    checker.check(KeyOf(Drawing).properties.lodBias == expected.properties.lodBias,
                  "bias of a sampler");
  }

  // Cut-outs have to be the same in the depth prepass, which writes the depth and no color, and in
  // the pass after it, whatever the target
  {
    const Setup Drawing(kBiased);
    const auto  Texture = CreateTexture(Drawing, D3DRTYPE_TEXTURE, true);
    const auto  Samples = Drawing.canvas().createTarget(D3DMULTISAMPLE_4_SAMPLES);
    Drawing->SetDepthStencilSurface(nullptr);
    Drawing.canvas().showTexture(Texture.ptr());
    Drawing->SetSamplerState(0U, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    Drawing->SetSamplerState(0U, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
    Drawing->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
    Drawing.draw();
    const auto Prepass = KeyOf(Drawing).propertyWords();
    Drawing->SetRenderTarget(0U, Samples.ptr());
    Drawing->SetRenderState(D3DRS_COLORWRITEENABLE, 0U);
    Drawing->SetRenderState(D3DRS_ZFUNC, D3DCMP_EQUAL);
    Drawing.draw();
    checker.check(KeyOf(Drawing).propertyWords() == Prepass, "the same sampler in both passes");
  }

  // Nothing but the type of the texture changes
  {
    const Setup Drawing(kBiased);
    const auto  Plane  = CreateTexture(Drawing, D3DRTYPE_TEXTURE, true);
    const auto  Volume = CreateTexture(Drawing, D3DRTYPE_VOLUMETEXTURE, true);
    Drawing->SetSamplerState(0U, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    Drawing->SetSamplerState(0U, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);

    for (uint32t i = 0U; i < 2U; i++) {
      Drawing.canvas().showTexture(Plane.ptr());
      Drawing.draw();
      checker.check(KeyOf(Drawing).properties.lodBias != 0U, "a 2D texture has the bias");
      Drawing.canvas().showTexture(Volume.ptr());
      Drawing.draw();
      checker.check(KeyOf(Drawing).properties.lodBias == 0U, "a volume texture has none");
    }
  }

  // Nothing but DLAA changes, and then the target. The option for anisotropy does not help here.
  {
    const Setup    Drawing(kBiasedLinear);
    const auto     Texture = CreateTexture(Drawing, D3DRTYPE_TEXTURE, true);
    const auto     Shadow  = Drawing.canvas().createTarget(D3DMULTISAMPLE_NONE, D3DFMT_R32F);
    SwvkSamplerKey expected;
    expected.setLodRange(0.0F, 0.0F, kDlaa);
    Drawing.canvas().showTexture(Texture.ptr());
    Drawing->SetSamplerState(0U, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    Drawing->SetSamplerState(0U, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);

    for (uint32t i = 0U; i < 2U; i++) {
      Drawing.access().applyDlaaActivity(false);
      Drawing.draw();
      checker.check(KeyOf(Drawing).properties.lodBias == 0U, "no bias without DLAA");
      Drawing.access().applyDlaaActivity(true);
      Drawing.draw();
      checker.check(KeyOf(Drawing).properties.lodBias == expected.properties.lodBias,
                    "the bias comes with DLAA");
      Drawing->SetRenderTarget(0U, Shadow.ptr());
      Drawing.draw();
      checker.check(KeyOf(Drawing).properties.lodBias == 0U, "not next to the shadow map");
      Drawing->SetRenderTarget(0U, Drawing.target());
      Drawing.draw();
      checker.check(KeyOf(Drawing).properties.lodBias == expected.properties.lodBias, "again");

      Drawing.access().applyDlaaActivity(true);
      checker.check(Drawing.access().textures().samplerStateDirty
                      == (Drawing.access().textures().samplerStateDirty & ~1U),
                    "nothing is bound again without a change");
    }
  }

  // Nothing but the pixel shader changes. The bias of the application stays in any case.
  {
    const Setup Drawing(kBiasedLinear);
    const auto  Plane    = CreateTexture(Drawing, D3DRTYPE_TEXTURE, true);
    const auto  Other    = CreateTexture(Drawing, D3DRTYPE_TEXTURE, true);
    const auto  Implicit = Drawing.canvas().createPixelShader(test::draw::makeTextureShader());
    const auto  Explicit = Drawing.canvas().createPixelShader(test::draw::makeTextureShader(true));
    const auto  Plain    = Drawing.canvas().createPixelShader(test::draw::makeConstantShader());
    const D3D9TextureSlotTracking& tracking = Drawing.access().textures();
    Drawing.canvas().showTexture(Plane.ptr());
    Drawing->SetSamplerState(0U, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    Drawing->SetSamplerState(0U, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
    Drawing->SetSamplerState(0U, D3DSAMP_MIPMAPLODBIAS, fromFloat(kMiddle));

    const auto Check =
      [&](IDirect3DPixelShader9* shader, float bias, dakt::string_view what) -> void {
      Drawing->SetPixelShader(shader);
      Drawing.draw();
      SwvkSamplerKey expected;
      expected.setLodRange(0.0F, 0.0F, bias);
      checker.check(KeyOf(Drawing).properties.lodBias == expected.properties.lodBias, what);
      checker.check((tracking.samplerStateDirty & 1U) == 0U, what);
    };

    Drawing.access().applyDlaaActivity(false);
    Check(Implicit.ptr(), kMiddle, "without DLAA");
    Check(Explicit.ptr(), kMiddle, "and without DLAA");
    checker.check(tracking.explicitLod == 0U, "nothing is tracked without DLAA");

    for (uint32t i = 0U; i < 2U; i++) {
      Drawing.access().applyDlaaActivity(true);
      Check(Explicit.ptr(), kMiddle, "no bias for DLAA with a level from the shader");
      Check(Implicit.ptr(), kMiddle + kDlaa, "but with one from the hardware");
      Check(Explicit.ptr(), kMiddle, "and none again");

      // A shader that does not read the texture changes nothing, and neither does another texture
      const uint32t Tracked = tracking.explicitLod;
      Drawing->SetPixelShader(Plain.ptr());
      Drawing.draw();
      checker.check(tracking.explicitLod == Tracked, "a slot that is not read stays as it is");
      Drawing->SetPixelShader(Explicit.ptr());
      Drawing->SetTexture(0U, Other.ptr());
      checker.check((tracking.samplerStateDirty & 1U) == 0U, "no sampler is bound twice");
      Check(Explicit.ptr(), kMiddle, "the same with another texture");
      Drawing->SetTexture(0U, Plane.ptr());

      Drawing.access().applyDlaaActivity(false);
      Check(Explicit.ptr(), kMiddle, "DLAA is off again");
      Check(Implicit.ptr(), kMiddle, "for all shaders");
    }
  }

  // Nothing but the target changes
  const Setup Drawing("d3d9.samplerAnisotropy = 16");
  const auto  Texture =
    Drawing.canvas().createTexture(0U, D3DPOOL_DEFAULT, D3DFMT_A8R8G8B8, kSize, 0U);
  const auto Shadow = Drawing.canvas().createTarget(D3DMULTISAMPLE_NONE, D3DFMT_R32F);
  Drawing.canvas().showTexture(Texture.ptr());
  Drawing->SetSamplerState(0U, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
  Drawing->SetSamplerState(0U, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);

  for (uint32t i = 0U; i < 2U; i++) {
    Drawing->SetRenderTarget(0U, Drawing.target());
    Drawing.draw();
    checker.check(AnisotropyOf(Drawing) == kMost, "a picture");
    Drawing->SetRenderTarget(0U, Shadow.ptr());
    Drawing.draw();
    checker.check(AnisotropyOf(Drawing) == 0U, "the target next to the shadow map");
  }
}

/// @brief A pipeline that was drawn with multisampling becomes the one that the same draw has if
///        its targets really have one sample
void checkSingleSampled(test::Checker& checker) {
  constexpr DWORD kTwoSamples = 0b101U;
  // Works without the runtime
  constexpr auto kSingle      = "d3d9.dlaa = True; d3d9.dlaaEvaluate = False";

  /// @brief Render states that differ from the default ones
  struct Row {
      dakt::array<dakt::pair<D3DRENDERSTATETYPE, DWORD>, 4> states;
      /// Whether the state with one sample can be known
      bool isKnown = true;
  };

  constexpr dakt::pair<D3DRENDERSTATETYPE, DWORD> kNothing = {D3DRS_ZENABLE, D3DZB_TRUE};

  constexpr auto                                  kRows    = dakt::to_array<Row>({
   {.states = {{kNothing, kNothing, kNothing, kNothing}}},
   {.states =
      {{{D3DRS_ALPHATESTENABLE, TRUE}, {D3DRS_ALPHAFUNC, D3DCMP_GREATER}, kNothing, kNothing}}},
   {.states =
      {{{D3DRS_ALPHABLENDENABLE, TRUE}, {D3DRS_SRCBLEND, D3DBLEND_SRCALPHA}, kNothing, kNothing}}},
   {.states = {{{D3DRS_COLORWRITEENABLE, 0U}, kNothing, kNothing, kNothing}}},
   {.states = {{{D3DRS_MULTISAMPLEMASK, kTwoSamples}, kNothing, kNothing, kNothing}}},
   {.states = {{{D3DRS_MULTISAMPLEANTIALIAS, FALSE}, kNothing, kNothing, kNothing}}},
   // Nvidia and AMD ask for alpha to coverage in different ways
   {.states  = {{{D3DRS_ALPHATESTENABLE, TRUE},
                 {D3DRS_ALPHAFUNC, D3DCMP_GREATER},
                 {D3DRS_ADAPTIVETESS_Y, MAKEFOURCC('A', 'T', 'O', 'C')},
                 {D3DRS_POINTSIZE, MAKEFOURCC('A', '2', 'M', '1')}}},
    .isKnown = false},
  });

  const auto StateOf = [](const char*         config,
                          D3DMULTISAMPLE_TYPE samples,
                          const Row&          row) -> SwvkGraphicsPipelineStateInfo {
    const Setup Drawing(config);
    const auto  Target = Drawing.canvas().createTarget(samples);
    const auto  Depth  = Drawing.canvas().createDepth(kSize, samples);
    Drawing->SetRenderTarget(0U, Target.ptr());
    Drawing->SetDepthStencilSurface(Depth.ptr());

    for (const auto& [State, Value] : row.states) {
      Drawing->SetRenderState(State, Value);
    }

    Drawing.draw();

    SwvkGraphicsPipelineStateInfo result;
    Drawing.inspect([&result](SwvkContext& /*context*/, const SwvkContextState& state) -> void {
      result = state.gp.state;
    });
    return result;
  };

  for (const Row& row : kRows) {
    const auto Multisampled = StateOf("", D3DMULTISAMPLE_4_SAMPLES, row);
    const auto Single       = StateOf(kSingle, D3DMULTISAMPLE_4_SAMPLES, row);
    const auto Converted    = toSingleSampled(Multisampled);

    checker.check(Multisampled.ms.sampleCount()
                    == VK_SAMPLE_COUNT_4_BIT
                    && Single.ms.sampleCount()
                    == VK_SAMPLE_COUNT_1_BIT,
                  "samples of the targets");
    checker.check(Converted.has_value() == row.isKnown, "whether it can be converted");
    checker.check(!Converted || Converted->eq(Single), "the state of the same draw");
    checker.check(StateOf("", D3DMULTISAMPLE_NONE, row).eq(Single), "as without multisampling");

    const auto Unchanged = toSingleSampled(Single);
    checker.check(Unchanged && Unchanged->eq(Single), "one sample stays");
  }
}

/// @brief A texture that is the render target as well gets another layout once
void checkFeedbackLoop(test::Checker& checker) {
  const Setup            Drawing;
  const auto             Texture = Drawing.canvas().createTexture(D3DUSAGE_RENDERTARGET);
  Com<IDirect3DSurface9> surface;
  Texture->GetSurfaceLevel(0U, &surface);
  const D3D9CommonTexture& common = *getCommonTexture(Texture.ptr());

  Drawing->SetRenderTarget(0U, surface.ptr());
  Drawing.canvas().showTexture(Texture.ptr());
  checker.check(!common.hasBeenTransitionedToHazardLayout(), "not yet");
  Drawing.draw();
  checker.check(Drawing.access().textures().unresolvableHazardRt == 1U, "a feedback loop");
  checker.check(common.hasBeenTransitionedToHazardLayout(), "the image is changed for it");
  Drawing.synchronize();
  checker.check(common.getImage()->info().layout == VK_IMAGE_LAYOUT_GENERAL,
                "without the extension it is the general layout");
}

/// @brief A depth buffer that is only tested can be read by the shader at the same time
void checkReadOnlyDepth(test::Checker& checker) {
  const Setup Drawing;
  const auto  Texture =
    Drawing.canvas().createTexture(D3DUSAGE_DEPTHSTENCIL, D3DPOOL_DEFAULT, D3DFMT_D24S8);
  Com<IDirect3DSurface9> surface;
  Texture->GetSurfaceLevel(0U, &surface);

  Drawing->SetDepthStencilSurface(surface.ptr());
  Drawing->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  Drawing->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
  Drawing.canvas().showTexture(Texture.ptr());
  Drawing.draw();

  Drawing.inspect([&checker](SwvkContext& /*context*/, const SwvkContextState& state) -> void {
    const Rc<SwvkImageView>& view = state.om.renderTargets.depth.view;
    checker.check(view
                    != nullptr
                    && view->info().layout
                    == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL,
                  "a view that does not write depth");
  });
}

/// @brief Without memory for the data of the application, draws wait for the GPU
void checkMissingMemory(test::Checker& checker) {
  // Each draw needs more than half of the buffer, so every one starts with new memory. All of them
  // together need more than the driver has.
  constexpr uint32t kVertices = 24'000U;
  constexpr uint32t kDraws    = 600U;
  constexpr uint32t kFailures = 1'000'000U;

  // Nothing is submitted, so the memory does not return either
  const Setup                                  Drawing("d3d9.reproducibleCommandStream = True");
  const dakt::vector<test::draw::WindowVertex> Vertices(kVertices);
  const auto                                   Draw = [&]() -> HRESULT {
    return Drawing->DrawPrimitiveUP(
      D3DPT_TRIANGLELIST, kVertices / 3U, Vertices.data(), sizeof(test::draw::WindowVertex));
  };

  checker.check(Draw() == D3D_OK, "the buffer is created");
  Drawing.synchronize();
  const uint64t Before =
    Drawing->getSwvkDevice()->getStatCounters().getCtr(SwvkStatCounter::kQueueSubmitCount);

  test::fake::memory::state().allocateFailures = kFailures;
  bool isDrawn                                 = true;

  for (uint32t i = 0U; i < kDraws; i++) {
    isDrawn = Draw() == D3D_OK && isDrawn;
  }

  Drawing.synchronize();
  test::fake::memory::state().allocateFailures = 0U;
  checker.check(isDrawn, "every draw succeeds");
  checker.check(
    Drawing->getSwvkDevice()->getStatCounters().getCtr(SwvkStatCounter::kQueueSubmitCount) > Before,
    "the device submits in order to wait");
}

/// @brief More samplers than the pool has, one after the other
void checkSamplerLimit(test::Checker& checker) {
  constexpr uint32t kDraws = 3U * SwvkSamplerPool::kMaxSamplerCount;

  // Nothing is submitted, so all samplers stay in use
  const Setup Drawing("d3d9.reproducibleCommandStream = True");
  const auto  Texture = Drawing.canvas().createTexture(D3DUSAGE_DYNAMIC);
  Drawing.canvas().showTexture(Texture.ptr());
  Drawing->SetSamplerState(0U, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
  uint32t largest = 0U;

  for (uint32t i = 0U; i < kDraws; i++) {
    constexpr uint32t kInterval = 100U;
    Drawing->SetSamplerState(0U, D3DSAMP_BORDERCOLOR, i);
    Drawing.draw();

    if (i % kInterval == 0U) {
      Drawing.synchronize();
      largest = dakt::max(largest, Drawing->getSwvkDevice()->getSamplerStats().liveCount);
    }
  }

  checker.check(largest > SwvkSamplerPool::kMaxSamplerCount / 2U, "samplers pile up");
  checker.check(largest < SwvkSamplerPool::kMaxSamplerCount, "but the pool never runs out");
}

void checkErrors(test::Checker& checker) {
  const Setup                 Drawing;
  Com<IDirect3DVertexBuffer9> buffer;
  Drawing->CreateVertexBuffer(1U, 0U, 0U, D3DPOOL_DEFAULT, &buffer, nullptr);

  checker.check(Drawing->ProcessVertices(0U, 0U, 1U, nullptr, nullptr, 0U)
                  == D3DERR_INVALIDCALL
                  && Drawing->ProcessVertices(0U, 0U, 1U, buffer.ptr(), nullptr, 0U)
                  == D3D_OK,
                "software vertex processing does nothing");
  checker.check(Drawing->DrawPrimitive(D3DPT_TRIANGLELIST, 0U, 0U)
                  == D3D_OK
                  && Drawing->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0U, 0U, 0U, 1U)
                  == D3D_OK,
                "nothing to draw");

  Drawing->SetVertexDeclaration(nullptr);
  checker.check(Drawing->DrawPrimitive(D3DPT_TRIANGLELIST, 0U, 1U)
                  == D3DERR_INVALIDCALL
                  && Drawing->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0U, 3U, 0U, 1U)
                  == D3DERR_INVALIDCALL,
                "draws without a declaration");
}

auto run() -> int {
  using util::functionCast;

  test::Checker checker;

  // The first of two functions with the same name is used
  test::fake::addDeviceFunctions(dakt::to_array<test::fake::FunctionEntry>({
   {"vkCreateGraphicsPipelines", functionCast<PFN_vkVoidFunction>(&createGraphicsPipelines)},
   {        "vkDestroyPipeline",         functionCast<PFN_vkVoidFunction>(&destroyPipeline)},
   {   "vkUpdateDescriptorSets",    functionCast<PFN_vkVoidFunction>(&updateDescriptorSets)},
  }));
  test::fake::renderpass::install();

  checkFlags(checker);
  checkTextures(checker);
  checkAnisotropy(checker);
  checkSingleSampled(checker);
  checkFeedbackLoop(checker);
  checkReadOnlyDepth(checker);
  checkMissingMemory(checker);
  checkSamplerLimit(checker);
  checkErrors(checker);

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
