/// @file state_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws with shader constants of Direct3D 9 on the driver of the machine, and counts the
///        pixels with queries
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/constant_buffer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/include.hxx>
#include <d3d9/spec_data.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/limits.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace sm3 = dxbc_spv::sm3;

using sm3::OpCode;
using sm3::RegisterType;
using sm3::SemanticUsage;
using sm3::test::Bytecode;
using sm3::test::makeDst;
using sm3::test::makeSemantic;
using sm3::test::makeSrc;
using test::DeviceSetup;
using test::d3d9::Access;
using test::real::RealDevice;
using Vector                  = dakt::array<float, 4>;

constexpr uint32t kModel3     = 3U;

/// One pixel for each draw. Each draw takes at least 256 bytes for the constants of a stage, so
/// this fills a buffer of 1 MiB more than twice.
constexpr uint32t kWidth      = 128U;
constexpr uint32t kHeight     = 72U;
constexpr uint32t kDraws      = kWidth * kHeight;

/// Constant that the vertex shaders pass on. The indexed one adds c0.x.
constexpr uint32t kVertexSlot = 5U;

/// @brief The shaders of the test: the color is the sum of a constant of each stage
struct Shaders {
    Com<IDirect3DVertexShader9> fixed;
    Com<IDirect3DVertexShader9> indexed;
    Com<IDirect3DPixelShader9>  pixel;
};

auto functionOf(const Bytecode& code) -> const DWORD* {
  return static_cast<const DWORD*>(static_cast<const void*>(code.reader().getData().data()));
}

auto makeVertexShader(bool indexed) -> Bytecode {
  constexpr uint32t kRelative = sm3::token::kRelativeAddressing.set(0U, 1U);
  const auto        X         = dxbc_spv::util::Swizzle(dxbc_spv::util::Component::kX);

  Bytecode          code(sm3::ShaderType::kVertex, kModel3, 0U);
  code
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kInput, 0U)})
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kOutput, 0U)})
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kTexCoord, 0U), makeDst(RegisterType::kOutput, 1U)})
    .add(OpCode::kMov, {makeDst(RegisterType::kOutput, 0U), makeSrc(RegisterType::kInput, 0U)});

  if (indexed) {
    code
      .add(OpCode::kMova,
           {makeDst(RegisterType::kAddr, 0U, sm3::test::ComponentBit::kX),
            makeSrc(RegisterType::kConst, 0U, X)})
      .add(OpCode::kMov,
           {makeDst(RegisterType::kOutput, 1U),
            makeSrc(RegisterType::kConst, kVertexSlot) | kRelative,
            makeSrc(RegisterType::kAddr, 0U, X)});
  } else {
    code.add(OpCode::kMov,
             {makeDst(RegisterType::kOutput, 1U), makeSrc(RegisterType::kConst, kVertexSlot)});
  }

  return code.end();
}

auto makePixelShader() -> Bytecode {
  Bytecode code(sm3::ShaderType::kPixel, kModel3, 0U);
  code
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kTexCoord, 0U), makeDst(RegisterType::kInput, 0U)})
    .add(OpCode::kAdd,
         {makeDst(RegisterType::kColorOut, 0U),
          makeSrc(RegisterType::kInput, 0U),
          makeSrc(RegisterType::kConst, 0U)});
  return code.end();
}

/// @returns A rectangle at a position, in pixels
auto makeRect(uint32t x, uint32t y, uint32t width, uint32t height) -> VkRect2D {
  return {
   .offset = {.x = static_cast<int32t>(x), .y = static_cast<int32t>(y)},
   .extent = {             .width = width,            .height = height},
  };
}

/// @brief A render target and all state for draws that cover it
///
/// The state that only a draw of the frontend would bind is set directly on the context.
class Scene {

  public:
    /// @param setup The device
    /// @param samples Number of samples of the render target
    Scene(const DeviceSetup& setup, D3DMULTISAMPLE_TYPE samples)
        : m_setup(&setup)
        , m_access(setup.device()) {
      setup->CreateVertexShader(functionOf(makeVertexShader(false)), &m_shaders.fixed);
      setup->CreateVertexShader(functionOf(makeVertexShader(true)), &m_shaders.indexed);
      setup->CreatePixelShader(functionOf(makePixelShader()), &m_shaders.pixel);

      setup->CreateRenderTarget(
        kWidth, kHeight, D3DFMT_A32B32G32R32F, samples, 0U, FALSE, &m_target, nullptr);

      createVertices();
      bindState();
    }

    [[nodiscard]] auto isComplete() const -> bool {
      return m_shaders.fixed
             != nullptr
             && m_shaders.indexed
             != nullptr
             && m_shaders.pixel
             != nullptr
             && m_target
             != nullptr
             && m_vertices
             != nullptr;
    }

    [[nodiscard]] auto shaders() const noexcept -> const Shaders& { return m_shaders; }

    /// @brief Draws a rectangle with the current constants
    void draw(const VkRect2D& rect) const {
      m_access.updateConstants(D3D9ShaderType::kVertexShader);
      m_access.updateConstants(D3D9ShaderType::kPixelShader);

      m_access.emit([cRect = rect, cData = m_access.pushData().vs](SwvkContext* context) -> void {
        SwvkViewport viewport;
        viewport.viewport = {.x        = 0.0F,
                             .y        = 0.0F,
                             .width    = static_cast<float>(kWidth),
                             .height   = static_cast<float>(kHeight),
                             .minDepth = 0.0F,
                             .maxDepth = 1.0F};
        viewport.scissor  = cRect;
        context->setViewports(dakt::span(&viewport, 1U));
        context->pushData(
          D3D9VsPushData::kStages, D3D9VsPushData::kOffset, dakt::as_bytes(dakt::span(&cData, 1U)));

        constexpr VkDrawIndirectCommand kQuad = {
         .vertexCount = 4U, .instanceCount = 1U, .firstVertex = 0U, .firstInstance = 0U};
        context->draw(dakt::span(&kQuad, 1U));
      });
    }

    /// @returns The pixels of the render target, which must not be multisampled
    [[nodiscard]] auto readPixels() const -> dakt::vector<Vector> {
      const Rc<SwvkImage>& image  = getSurface(m_target.ptr())->getCommonTexture()->getImage();
      const auto           Result = (*m_setup)->getSwvkDevice()->createBuffer(
        {
         .size   = kDraws * sizeof(Vector),
         .usage  = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
         .stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
         .access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT,
        },
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
          | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
          | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);

      m_access.emit([cResult = Result, cImage = image](SwvkContext* context) -> void {
        context->copyImageToBuffer(cResult,
                                   0U,
                                   0U,
                                   0U,
                                   VK_FORMAT_UNDEFINED,
                                   cImage,
                                   {.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                                    .mipLevel       = 0U,
                                    .baseArrayLayer = 0U,
                                    .layerCount     = 1U},
                                   VkOffset3D{},
                                   cImage->info().extent);
      });

      (*m_setup)->flush();
      (*m_setup)->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
      (*m_setup)->getSwvkDevice()->waitForIdle();

      dakt::vector<Vector> pixels(kDraws);
      dakt::memcpy(pixels.data(), Result->mapPtr(0U), kDraws * sizeof(Vector));
      return pixels;
    }

  private:
    const DeviceSetup*               m_setup;
    Access                           m_access;
    Shaders                          m_shaders;
    Com<IDirect3DSurface9>           m_target;
    Com<IDirect3DVertexBuffer9>      m_vertices;
    Com<IDirect3DVertexDeclaration9> m_declaration;

    void                             createVertices() {
      // Two triangles that cover everything
      constexpr dakt::array<Vector, 4> kVertices = {
       {
        {-1.0F, -1.0F, 0.0F, 1.0F},
        {-1.0F, 1.0F, 0.0F, 1.0F},
        {1.0F, -1.0F, 0.0F, 1.0F},
        {1.0F, 1.0F, 0.0F, 1.0F},
        }
      };

      constexpr dakt::array<D3DVERTEXELEMENT9, 2> kElements = {
       {
        {.Stream     = 0U,
         .Offset     = 0U,
         .Type       = D3DDECLTYPE_FLOAT4,
         .Method     = 0U,
         .Usage      = D3DDECLUSAGE_POSITION,
         .UsageIndex = 0U},
        D3DDECL_END(),
        }
      };

      const DeviceSetup& setup = *m_setup;
      setup->CreateVertexBuffer(
        sizeof(kVertices), D3DUSAGE_WRITEONLY, 0U, D3DPOOL_DEFAULT, &m_vertices, nullptr);
      setup->CreateVertexDeclaration(kElements.data(), &m_declaration);

      void* pData = nullptr;

      if (m_vertices->Lock(0U, 0U, &pData, 0U) == D3D_OK) {
        dakt::memcpy(pData, kVertices.data(), sizeof(kVertices));
        m_vertices->Unlock();
      }
    }

    void bindState() {
      const DeviceSetup& setup = *m_setup;
      setup->SetVertexDeclaration(m_declaration.ptr());
      setup->SetStreamSource(0U, m_vertices.ptr(), 0U, sizeof(Vector));
      setup->SetVertexShader(m_shaders.fixed.ptr());
      setup->SetPixelShader(m_shaders.pixel.ptr());
      setup->SetRenderTarget(0U, m_target.ptr());

      D3D9SpecData spec = m_access.specData();
      spec.setAlphaCompareOp(VK_COMPARE_OP_ALWAYS);

      m_access.emit([cView = getSurface(m_target.ptr())->getRenderTargetView(false),
                     cSpec = dakt::bit_cast<dakt::array<uint32t, kMaxNumSpecConstants>>(spec)](
                      SwvkContext* context) -> void {
        SwvkRenderTargets targets;
        targets.color[0U].view = cView;
        context->bindRenderTargets(dakt::move(targets), 0U);

        context->setInputAssemblyState(
          SwvkInputAssemblyState(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false));

        const SwvkVertexInput Attribute(SwvkVertexAttribute{
         .location = 0U, .binding = 0U, .format = VK_FORMAT_R32G32B32A32_SFLOAT, .offset = 0U});
        const SwvkVertexInput Binding(SwvkVertexBinding{.binding = 0U, .extent = sizeof(Vector)});
        context->setInputLayout(dakt::span(&Attribute, 1U), dakt::span(&Binding, 1U));

        SwvkRasterizerState rasterizer;
        rasterizer.setDepthClip(true);
        context->setRasterizerState(rasterizer);

        constexpr uint16t    kAllSamples = 0xFFFFU;
        SwvkMultisampleState multisample;
        multisample.setSampleMask(kAllSamples);
        context->setMultisampleState(multisample);

        SwvkBlendMode blend;
        blend.setWriteMask(VK_COLOR_COMPONENT_R_BIT
                           | VK_COLOR_COMPONENT_G_BIT
                           | VK_COLOR_COMPONENT_B_BIT
                           | VK_COLOR_COMPONENT_A_BIT);
        context->setBlendMode(0U, blend);
        context->setSpecConstants(0U, cSpec);
      });
    }
};

/// @brief Draws one pixel after the other, each with other constants
void checkConstants(test::Checker& checker, const DeviceSetup& setup, bool indexed) {
  // Submits now and then, so that the GPU still uses the buffers when they start again
  constexpr uint32t kDrawsPerFlush = 700U;
  constexpr uint32t kSlots         = 20U;
  constexpr float   kVertexScale   = 16.0F;

  const Scene       Target(setup, D3DMULTISAMPLE_NONE);
  checker.check(Target.isComplete(), "shaders and render target");

  if (!Target.isComplete()) {
    return;
  }

  setup->SetVertexShader(indexed ? Target.shaders().indexed.ptr() : Target.shaders().fixed.ptr());

  dakt::vector<Vector> expected(kDraws);

  for (uint32t i = 0U; i < kDraws; i++) {
    // Whole numbers, which a float has exactly
    const auto   Number = static_cast<float>(i);
    const Vector Vertex = {Number * kVertexScale, 1.0F, Number, -Number};
    const Vector Pixel  = {Number, Number, 2.0F, 1.0F};
    const auto   Slot   = indexed ? i % kSlots : 0U;
    const Vector Index  = {static_cast<float>(Slot), 0.0F, 0.0F, 0.0F};

    setup->SetVertexShaderConstantF(0U, Index.data(), 1U);
    setup->SetVertexShaderConstantF(kVertexSlot + Slot, Vertex.data(), 1U);
    setup->SetPixelShaderConstantF(0U, Pixel.data(), 1U);
    Target.draw(makeRect(i % kWidth, i / kWidth, 1U, 1U));

    dakt::ranges::transform(Vertex, Pixel, expected[i].begin(), dakt::plus<>());

    if (i % kDrawsPerFlush == kDrawsPerFlush - 1U) {
      setup->flush();
    }
  }

  const dakt::vector<Vector> Pixels  = Target.readPixels();
  uint32t                    correct = 0U;

  for (uint32t i = 0U; i < kDraws; i++) {
    correct += Pixels[i] == expected[i] ? 1U : 0U;
  }

  checker.check(correct == kDraws, "every draw has its own constants");
}

/// @brief Polls a query as applications do
/// @returns Whether there was a result in time
auto waitForData(IDirect3DQuery9& query, void* data, DWORD size, DWORD flags) -> bool {
  const auto Deadline = dakt::chrono::steady_clock::now() + dakt::chrono::seconds(10);

  while (dakt::chrono::steady_clock::now() < Deadline) {
    const HRESULT Result = query.GetData(data, size, flags);

    if (Result != S_FALSE) {
      return Result == D3D_OK;
    }

    this_thread::yield();
  }

  return false;
}

/// @brief Counts the pixels of real draws
/// @param samples Number of samples of the render target
/// @param samplesPerPixel The same as a number
void checkOcclusion(test::Checker&      checker,
                    const DeviceSetup&  setup,
                    D3DMULTISAMPLE_TYPE samples,
                    uint32t             samplesPerPixel) {
  constexpr uint32t kQueries = 24U;
  constexpr uint32t kRects   = 5U;
  // To get other sizes for each
  constexpr uint32t kStepX   = 7U;
  constexpr uint32t kStepY   = 5U;

  const Scene       Target(setup, samples);
  checker.check(Target.isComplete(), "shaders and render target");

  if (!Target.isComplete()) {
    return;
  }

  for (const DWORD dwFlags : {DWORD{0U}, DWORD{D3DGETDATA_FLUSH}}) {
    dakt::vector<Com<IDirect3DQuery9>> queries(kQueries);
    dakt::vector<uint32t>              expected(kQueries);

    for (uint32t i = 0U; i < kQueries; i++) {
      setup->CreateQuery(D3DQUERYTYPE_OCCLUSION, &queries[i]);
      queries[i]->Issue(D3DISSUE_BEGIN);

      // The first one is empty, and some of the others are spread over two submissions
      for (uint32t rect = 0U; rect < (i != 0U ? kRects : 0U); rect++) {
        const uint32t Width  = 1U + (((i * kStepX) + (rect * 3U)) % (kWidth / 2U));
        const uint32t Height = 1U + (((i * kStepY) + rect) % (kHeight / 2U));
        Target.draw(makeRect(i, rect, Width, Height));
        expected[i] += Width * Height * samplesPerPixel;

        if (i % 4U == 3U && rect == 2U) {
          setup->flush();
        }
      }

      queries[i]->Issue(D3DISSUE_END);
      // Not part of any query
      Target.draw(makeRect(0U, 0U, kWidth, kHeight));
    }

    // Without the flag, polling does not submit anything
    if (dwFlags == 0U) {
      setup->flush();
    }

    uint32t correct = 0U;

    for (uint32t i = 0U; i < kQueries; i++) {
      DWORD result = 0U;
      correct +=
        waitForData(*queries[i].ptr(), &result, sizeof(result), dwFlags) && result == expected[i]
          ? 1U
          : 0U;
    }

    checker.check(correct == kQueries, "the exact number of samples");
  }
}

void checkEvents(test::Checker& checker, const DeviceSetup& setup) {
  constexpr uint32t    kRounds = 40U;

  const Scene          Target(setup, D3DMULTISAMPLE_NONE);
  Com<IDirect3DQuery9> event;
  Com<IDirect3DQuery9> time;
  setup->CreateQuery(D3DQUERYTYPE_EVENT, &event);
  setup->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &time);
  UINT64  last    = 0U;
  uint32t correct = 0U;

  // Often enough that the end of the query submits by itself
  for (uint32t i = 0U; i < kRounds; i++) {
    Target.draw(makeRect(0U, 0U, kWidth, kHeight));
    time->Issue(D3DISSUE_END);
    event->Issue(D3DISSUE_END);

    BOOL       signaled  = FALSE;
    UINT64     current   = 0U;
    const bool bEvent    = waitForData(*event.ptr(), &signaled, sizeof(signaled), D3DGETDATA_FLUSH);
    // Written before the event, so it has to be there as well
    const bool bTime     = waitForData(*time.ptr(), &current, sizeof(current), D3DGETDATA_FLUSH);

    correct             += bEvent && signaled == TRUE && bTime && current > last ? 1U : 0U;
    last                 = current;
  }

  checker.check(correct == kRounds, "events are signaled, and time goes on");

  // As the game does it
  Com<IDirect3DQuery9> frequency;
  setup->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &frequency);
  UINT64 result = 0U;
  checker.check(
    frequency->GetData(&result, sizeof(result), D3DGETDATA_FLUSH) == D3D_OK && result != 0U,
    "the frequency is there at once");

  Com<IDirect3DQuery9> disjoint;
  setup->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, &disjoint);
  disjoint->Issue(D3DISSUE_BEGIN);
  Target.draw(makeRect(0U, 0U, kWidth, kHeight));
  disjoint->Issue(D3DISSUE_END);
  BOOL value = TRUE;
  checker.check(
    waitForData(*disjoint.ptr(), &value, sizeof(value), D3DGETDATA_FLUSH) && value == FALSE,
    "not disjoint");
}

void checkDevice(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t kSamples = 4U;
  const DeviceSetup Setup(real.device());

  for (const bool bIndexed : {false, true}) {
    checkConstants(checker, Setup, bIndexed);
  }

  checkOcclusion(checker, Setup, D3DMULTISAMPLE_NONE, 1U);
  checkOcclusion(checker, Setup, D3DMULTISAMPLE_4_SAMPLES, kSamples);
  checkEvents(checker, Setup);

  // The state still holds the last objects
  Setup->flush();
}

void run(test::Checker& checker) {
  for (const char* szConfig :
       {"d3d9.deviceLocalConstantBuffers = True", "d3d9.deviceLocalConstantBuffers = False"}) {
    test::real::forEachModel(
      checker,
      [&checker](const RealDevice& real) -> void { checkDevice(checker, real); },
      {.model = test::real::Model::kDefault, .config = szConfig});
  }
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
