/// @file dlaa.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the Direct3D 9 device tells the DLAA analysis, and the debug views
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/dlaa.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_jitter.hxx>
#include <d3d9/dlaa_log.hxx>
#include <d3d9/dlaa_motion.hxx>
#include <d3d9/dlaa_objects.hxx>
#include <d3d9/dlaa_pass.hxx>
#include <d3d9/dlaa_preset.hxx>
#include <d3d9/dlaa_renderer.hxx>
#include <d3d9/dlaa_view.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <d3d9/shader.hxx>
#include <d3d9/state.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/swapchain.hxx>
#include <d3d9/util.hxx>
#include <d3d9/vertex_declaration.hxx>
#include <intrin.h>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/motion_vectors.hxx>
#include <swtor-vk/object_motion.hxx>
#include <swtor-vk/options.hxx>
#include <util/bit.hxx>
#include <util/vector.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Frames for which the bar for a reset is shown
constexpr uint32t kResetFrames   = 30U;

/// More contrast than two pixels can have, so FXAA finds no edge and returns the pixel as it is
constexpr float kNoFxaaThreshold = 1000.0F;

auto            makeDlaaSurface(const D3D9Surface* surface) noexcept -> DlaaSurface {
  if (surface == nullptr) {
    return {};
  }

  const VkExtent2D Extent = surface->getSurfaceExtent();
  return {.id = surface->getCommonTexture(), .width = Extent.width, .height = Extent.height};
}

/// @brief Adds the time since its creation to a counter
class CycleTimer {

  public:
    explicit CycleTimer(uint64t& counter) noexcept
        : m_counter(&counter)
        , m_start(__rdtsc()) {}

    ~CycleTimer() { *m_counter += __rdtsc() - m_start; }

    CycleTimer(const CycleTimer&)                    = delete;
    CycleTimer(CycleTimer&&)                         = delete;
    auto operator=(const CycleTimer&) -> CycleTimer& = delete;
    auto operator=(CycleTimer&&) -> CycleTimer&      = delete;

  private:
    uint64t* m_counter;
    uint64t  m_start;
};

} // namespace

void D3D9DeviceEx::startDlaa() {
  D3D9Dlaa& dlaa = *m_dlaa;

  if (dlaa.renderer != nullptr) {
    bool bAvailable = false;

    emitCs([&bAvailable, &cRenderer = *dlaa.renderer](SwvkContext* /*context*/) -> void {
      bAvailable = cRenderer.start();
    });
    synchronizeCsThread(SwvkCsThread::kSynchronizeAll);

    if (bAvailable) {
      dlaa.setState(D3D9DlaaState::kActive);
      return;
    }
  }

  // Nothing remains to be done for a session without DLAA, unless somebody wants to see the
  // analysis
  dlaa.renderer = nullptr;

  if (!D3D9Dlaa::isObserved(m_options)) {
    m_dlaa = nullptr;
  }
}

void D3D9DeviceEx::decideDlaa(const D3DPRESENT_PARAMETERS& parameters) {
  D3D9Dlaa& dlaa = *m_dlaa;

  if (dlaa.renderer == nullptr) {
    return;
  }

  D3DPRESENT_PARAMETERS filled  = parameters;
  VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;

  if (filled.hDeviceWindow == nullptr) {
    filled.hDeviceWindow = m_window;
  }

  // The swap chain refuses what this does not know
  dakt::ignore =
    decodeMultiSampleType(parameters.MultiSampleType, parameters.MultiSampleQuality, &samples);

  dlaa.game.reset(static_cast<uint32t>(samples));
  dlaa.extent = D3D9SwapChainEx::getBackBufferExtent(filled, *m_adapter);

  if (!configureDlaa()) {
    Logger::warn("DLAA: The game's own anti-aliasing is used until it changes its settings");
  }

  dlaa.setState(dlaa.preset ? D3D9DlaaState::kActive : D3D9DlaaState::kOff);
}

auto D3D9DeviceEx::configureDlaa() -> bool {
  D3D9Dlaa&              dlaa    = *m_dlaa;
  const DlaaGameSetting& setting = dlaa.game.setting();
  const auto Wanted = selectDlaaPreset(setting, m_device->instance()->options().dlaaPreset);

  const SwvkFrameEventTimer Timer(
    m_device->diagnostics(), SwvkFrameEvent::kDlaaModel, Wanted ? presetName(*Wanted) : "none");

  dlaa.wanted = Wanted;
  dlaa.preset.reset();

  emitCs(
    [&cResult = dlaa.preset, &cRenderer = *dlaa.renderer, cExtent = dlaa.extent, cWanted = Wanted](
      SwvkContext* context) -> void {
      if (cWanted) {
        cResult = cRenderer.configure(*context, cExtent, *cWanted);
      } else {
        cRenderer.release(*context);
      }
    });
  synchronizeCsThread(SwvkCsThread::kSynchronizeAll);

  if (Wanted && !dlaa.preset) {
    dlaa.description.clear();
    return false;
  }

  logDlaaSetting();
  return true;
}

void D3D9DeviceEx::logDlaaSetting() {
  D3D9Dlaa&              dlaa    = *m_dlaa;
  const DlaaGameSetting& setting = dlaa.game.setting();

  dakt::string text = dlaa.preset
                        ? dakt::format("DLAA: On, {}x{}, preset {} (game setting: {})",
                                       dlaa.extent.width,
                                       dlaa.extent.height,
                                       m_options.dlaaEvaluate ? presetName(*dlaa.preset) : "none",
                                       describe(setting))
                        : dakt::format("DLAA: Off (game setting: {})", describe(setting));

  // Most resets change nothing here
  if (text != dlaa.description) {
    Logger::info(text);
    dlaa.description = dakt::move(text);
  }
}

void D3D9DeviceEx::changeDlaaSetting() {
  D3D9Dlaa& dlaa = *m_dlaa;

  // After a failure, everything stays as it is until the next reset
  if (dlaa.state == D3D9DlaaState::kStopped) {
    return;
  }

  // "High" and "Very High" have the same model. Its history stays, and if another one is used in
  // its place, it is not tried again. With several samples it is always like this, so the images of
  // the application never have to change here.
  if (selectDlaaPreset(dlaa.game.setting(), m_device->instance()->options().dlaaPreset)
      == dlaa.wanted) {
    if (dlaa.isActive()) {
      logDlaaSetting();
    }

    return;
  }

  const auto Before = dlaa.preset;

  if (!configureDlaa()) {
    dlaa.setState(D3D9DlaaState::kStopped);
    Logger::warn("DLAA: There is no anti-aliasing until the game changes its settings");
    return;
  }

  if (dlaa.preset != Before) {
    dlaa.setState(dlaa.preset ? D3D9DlaaState::kActive : D3D9DlaaState::kOff);
    // Another model knows nothing of the frames before
    dlaa.tracker.reset();
    applyDlaaActivity(dlaa.isActive());
  }
}

void D3D9DeviceEx::stopDlaa() {
  if (m_dlaa->renderer != nullptr) {
    emitCs(
      [&cRenderer = *m_dlaa->renderer](SwvkContext* /*context*/) -> void { cRenderer.stop(); });
    synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  }
}

auto DlaaShaderTable::get(D3D9VertexShader& shader) -> const DlaaShaderInfo& {
  const uint32t Id = shader.getObjectId();

  if (Id == m_last_id) {
    return *m_last_info;
  }

  auto entry = m_shaders.find(Id);

  if (entry == m_shaders.end()) [[unlikely]] {
    UINT size = 0U;
    shader.GetFunction(nullptr, &size);

    dakt::vector<uint8t> bytecode(size);
    shader.GetFunction(bytecode.data(), &size);
    entry = m_shaders.emplace(Id, readDlaaShaderInfo(bytecode)).first;
  }

  // The map never moves its elements
  m_last_id   = Id;
  m_last_info = &entry->second;
  return *m_last_info;
}

void D3D9DeviceEx::observeDlaaDraw() {
  D3D9Dlaa&               dlaa = *m_dlaa;
  const CycleTimer        Timer(dlaa.cycles);
  const D3D9RenderStates& states = *m_state.renderStates;

  if (m_state.vertexDecl->testFlag(D3D9VertexDeclFlag::kHasPositionT)) [[unlikely]] {
    observeDlaaPass();
  }

  dlaa.isObject = false;

  if (!dlaa.isAnalyzing()) {
    moveDlaaViewport({});
    return;
  }

  DlaaDraw draw;
  draw.shader    = useProgrammableVs() ? &dlaa.shaders.get(*m_state.vertexShader.ptr()) : nullptr;
  draw.constants = m_state.vsConsts->fConsts;
  draw.target    = makeDlaaSurface(m_state.renderTargets[0U].ptr());
  draw.depth     = makeDlaaSurface(m_state.depthStencil.ptr());
  draw.isTransformed      = m_state.vertexDecl->testFlag(D3D9VertexDeclFlag::kHasPositionT);
  draw.isBlended          = states[D3DRS_ALPHABLENDENABLE] != 0U;
  draw.hasScissor         = states[D3DRS_SCISSORTESTENABLE] != 0U;
  draw.writesDepth        = isZTestEnabled() && states[D3DRS_ZWRITEENABLE] != 0U;
  draw.writesColor        = states[D3DRS_COLORWRITEENABLE] != 0U;

  const DlaaDrawInfo Info = dlaa.tracker.draw(draw);

  dlaa.isObject           = Info.isJittered && isDlaaObject(Info) && dlaa.isActive();

  moveDlaaViewport(Info.isJittered ? dlaa.tracker.current().jitter : DlaaOffset());

  // Without copies, the scene is in what it was drawn to
  if (Info.isJittered && !dlaa.hasCopies && draw.target.id != dlaa.sceneTarget) {
    const D3D9Surface* pDepth = m_state.depthStencil.ptr();
    dlaa.sceneTarget          = draw.target.id;
    dlaa.colorImage           = m_state.renderTargets[0U]->getCommonTexture()->getImage();
    dlaa.depthImage = pDepth != nullptr ? pDepth->getCommonTexture()->getImage() : nullptr;
  }

  if (dlaa.log.hasFile()) [[unlikely]] {
    logDlaaDraw(draw, Info);
  }

  if (Info.isPoint) [[unlikely]] {
    drawDlaa();
  }

  if (Info.isPoint && (dlaa.debug == D3D9DlaaDebug::kDepth || dlaa.debug == D3D9DlaaDebug::kCamera))
    [[unlikely]] {
    drawDlaaView();
  }
}

auto D3D9DeviceEx::makeDlaaMotionDraw(const D3D9DrawRange& range, bool isSkinned) const
  -> dakt::optional<SwvkObjectMotionDraw> {
  constexpr UINT                 kWeights = 1U;
  constexpr UINT                 kBones   = 2U;

  const D3D9VertexElements&      elements = m_state.vertexDecl->getElements();
  const D3D9VertexBufferBinding& stream   = m_state.vertexBuffers[0U];

  const auto Find = [&elements](D3DDECLUSAGE usage, UINT index, D3DDECLTYPE type) -> const auto* {
    const auto Element =
      dakt::ranges::find_if(elements, [&](const D3DVERTEXELEMENT9& element) -> bool {
        return element.Usage
               == usage
               && element.UsageIndex
               == index
               && element.Type
               == type
               && element.Stream
               == 0U;
      });
    return Element != elements.end() ? &*Element : nullptr;
  };

  const auto* pPosition = Find(D3DDECLUSAGE_POSITION, 0U, D3DDECLTYPE_FLOAT3);
  const auto* pWeights  = Find(D3DDECLUSAGE_COLOR, kWeights, D3DDECLTYPE_D3DCOLOR);
  const auto* pBones    = Find(D3DDECLUSAGE_COLOR, kBones, D3DDECLTYPE_D3DCOLOR);

  // All objects of the game are like this
  if (pPosition
      == nullptr
      || pPosition->Offset
      != 0U
      || (isSkinned && (pWeights == nullptr || pBones == nullptr))) [[unlikely]] {
    return dakt::nullopt;
  }

  SwvkObjectMotionDraw result;
  result.vertices = stream.vertexBuffer->getCommonBuffer().getBuffer(D3D9CommonBufferType::kReal);
  result.indices  = m_state.indices->getCommonBuffer().getBuffer(D3D9CommonBufferType::kReal);
  result.vertexOffset = stream.offset;
  result.vertexStride = stream.stride;
  result.weightOffset = isSkinned ? pWeights->Offset : 0U;
  result.boneOffset   = isSkinned ? pBones->Offset : 0U;
  result.firstIndex   = range.firstIndex;
  result.indexCount   = range.indexCount;
  result.baseVertex   = range.baseVertex;
  result.cullMode  = decodeCullMode(dakt::bit_cast<D3DCULL>(m_state.renderStates[D3DRS_CULLMODE]));
  result.isSkinned = isSkinned;
  return result;
}

auto D3D9DeviceEx::addDlaaRows(dakt::span<const Vector4> rows) -> dakt::optional<uint32t> {
  DlaaObjectRows& target = m_dlaa->objectRows;

  if (target.needsMemory()) [[unlikely]] {
    Rc<SwvkResourceAllocation> memory = target.allocate();

    if (memory == nullptr) {
      return dakt::nullopt;
    }

    emitCs([cBuffer = target.current(),
            cMemory = dakt::move(memory)](SwvkContext* context) mutable -> void {
      context->invalidateBuffer(cBuffer, dakt::move(cMemory));
    });
  }

  return target.add(rows);
}

void D3D9DeviceEx::observeDlaaObject(D3DPRIMITIVETYPE primitiveType, const D3D9DrawRange& range) {
  D3D9Dlaa&                       dlaa = *m_dlaa;
  const CycleTimer                Timer(dlaa.cycles);

  const D3D9VertexShader*         pShader   = m_state.vertexShader.ptr();
  const DlaaShaderInfo&           shader    = dlaa.shaders.get(*m_state.vertexShader.ptr());
  const D3D9VertexBufferBinding&  stream    = m_state.vertexBuffers[0U];
  const dakt::span<const Vector4> Constants = m_state.vsConsts->fConsts;

  const auto                      Clip      = getRows(Constants, shader.worldViewProj);
  const auto                      World     = getRows(Constants, shader.world);

  if (primitiveType
      != D3DPT_TRIANGLELIST
      || m_vb_slot_tracking.instanced
      != 0U
      || Clip.size()
      != kMotionMatrixRows
      || World.size()
      > kMotionMatrixRows
      || (World.empty() && !shader.isSkinned)
      || stream.vertexBuffer
      == nullptr
      || m_state.indices
      == nullptr) {
    return;
  }

  const D3D9BufferDesc& vertices = stream.vertexBuffer->getCommonBuffer().desc();
  const D3D9BufferDesc& indices  = m_state.indices->getCommonBuffer().desc();

  // What the processor changes has no previous position in the buffer
  if (((vertices.usage | indices.usage) & D3DUSAGE_DYNAMIC)
      != 0U
      || indices.format
      != D3D9Format::kIndex16) {
    return;
  }

  DlaaObject object;
  object.key = {
   .shader       = pShader->getObjectId(),
   .vertices     = stream.vertexBuffer.ptr(),
   .indices      = m_state.indices.ptr(),
   .vertexOffset = stream.offset,
   .baseVertex   = range.baseVertex,
   .firstIndex   = range.firstIndex,
   .indexCount   = range.indexCount,
  };
  dakt::ranges::copy(Clip, object.worldViewProj.begin());
  dakt::ranges::copy(World, object.world.begin());

  if (shader.isSkinned) {
    const DlaaRegisters& rotations = shader.boneRotations;

    if (rotations.count
        != kMotionBoneCount
        || shader.boneTranslations.count
        != kMotionBoneCount
        || shader.boneTranslations.first
        != rotations.first
        + kMotionBoneCount) {
      return;
    }

    object.bones = addDlaaRows(Constants.subspan(rotations.first, kMotionBoneRows));

    if (!object.bones) {
      return;
    }
  }

  const auto Index = dlaa.objects.add(object);

  if (!Index) [[likely]] {
    return;
  }

  if (auto draw = makeDlaaMotionDraw(range, shader.isSkinned); draw) [[likely]] {
    draw->rows.currentBones = object.bones.value_or(0U);
    dlaa.candidates.push_back(
      {.draw = dakt::move(*draw), .index = *Index, .now = object.worldViewProj});
  }
}

auto D3D9DeviceEx::takeDlaaMovingObjects() -> dakt::vector<SwvkObjectMotionDraw> {
  D3D9Dlaa&                          dlaa = *m_dlaa;
  dakt::vector<SwvkObjectMotionDraw> result;
  result.reserve(dlaa.candidates.size());

  for (D3D9DlaaCandidate& candidate : dlaa.candidates) {
    const DlaaObject* pBefore  = dlaa.objects.resolve(candidate.index);
    const auto        Now      = pBefore != nullptr ? addDlaaRows(candidate.now) : dakt::nullopt;
    const auto        Previous = Now ? addDlaaRows(pBefore->worldViewProj) : dakt::nullopt;

    if (Previous) {
      candidate.draw.rows.currentMatrix  = *Now;
      candidate.draw.rows.previousMatrix = *Previous;
      candidate.draw.rows.previousBones  = pBefore->bones.value_or(0U);
      result.push_back(dakt::move(candidate.draw));
    }
  }

  dlaa.candidates.clear();
  dlaa.movingObjectCount = static_cast<uint32t>(result.size());
  return result;
}

void D3D9DeviceEx::observeDlaaPass() {
  D3D9Dlaa& dlaa = *m_dlaa;

  if (!useProgrammablePs()
      || makeDlaaSurface(m_state.renderTargets[0U].ptr()).id
      != dlaa.tracker.backBuffer().id) {
    return;
  }

  const bool bFxaa = m_state.pixelShader->getCommonShader().getFxaaThreshold().has_value();
  dlaa.game.addPass(bFxaa);

  if (bFxaa) {
    // Whether FXAA is removed can be different in each draw
    getConstantSet(D3D9ShaderType::kPixelShader).dirty = true;
  }
}

void D3D9DeviceEx::updatePixelShaderConstants() {
  const auto& Threshold = m_state.pixelShader->getCommonShader().getFxaaThreshold();

  if (m_dlaa == nullptr || !m_dlaa->hasPicture || !Threshold) [[likely]] {
    updateShaderConstants(D3D9ShaderType::kPixelShader);
    return;
  }

  // The rest of the shader is the color grading of the game, so the draw itself has to stay
  Vector4&      value = m_state.psConsts->fConsts[*Threshold];
  const Vector4 Game  = dakt::exchange(value, Vector4(kNoFxaaThreshold));
  updateShaderConstants(D3D9ShaderType::kPixelShader);
  value                                              = Game;
  getConstantSet(D3D9ShaderType::kPixelShader).dirty = true;
}

void D3D9DeviceEx::moveDlaaViewport(const DlaaOffset& offset) {
  D3D9Dlaa& dlaa = *m_dlaa;

  if (offset == dlaa.viewportOffset) {
    return;
  }

  dlaa.viewportOffset = offset;

  if (!m_dirty.test(D3D9DeviceDirtyFlag::kViewportScissor)) {
    m_dirty.set(D3D9DeviceDirtyFlag::kViewportScissor);
    dlaa.viewportUpdates++;
  }
}

void D3D9DeviceEx::logDlaaDraw(const DlaaDraw& draw, const DlaaDrawInfo& info) {
  dakt::array<DlaaSurface, kD3D9SamplerCount> surfaces = {};
  usize                                       count    = 0U;
  const uint32t                               Slots =
    m_texture_slot_tracking.bound & m_texture_slot_tracking.rtUsage & psShaderMasks().samplerMask;

  for (const uint32t Slot : bit::BitMask(Slots)) {
    const D3D9CommonTexture* pTexture = m_bound_textures[Slot];
    const VkExtent3D         Extent   = pTexture->getExtentMip(0U);
    surfaces[count] = {.id = pTexture, .width = Extent.width, .height = Extent.height};
    count++;
  }

  m_dlaa->log.addDraw(draw, info, dakt::span(surfaces).first(count));
}

void D3D9DeviceEx::observeDlaaClear(DWORD flags) {
  D3D9Dlaa& dlaa = *m_dlaa;

  if (!dlaa.isAnalyzing()) {
    return;
  }

  const DlaaSurface Target = makeDlaaSurface(m_state.renderTargets[0U].ptr());
  dlaa.tracker.clear(Target, flags == D3DCLEAR_TARGET);

  if (dlaa.log.hasFile()) [[unlikely]] {
    dlaa.log.addClear(Target, flags);
  }
}

void D3D9DeviceEx::observeDlaaCopy(const D3D9Surface& source, const D3D9Surface& destination) {
  D3D9Dlaa& dlaa = *m_dlaa;

  if (!dlaa.isAnalyzing()) {
    return;
  }

  D3D9CommonTexture& texture     = *destination.getCommonTexture();
  const bool         bDepth      = isDepthStencilFormat(texture.desc().format);
  const DlaaSurface  Source      = makeDlaaSurface(&source);
  const DlaaSurface  Destination = makeDlaaSurface(&destination);

  dlaa.tracker.copy(Source, Destination, bDepth);

  if (bDepth) {
    dlaa.hasCopies  = true;
    dlaa.depthImage = texture.getImage();
  } else if (dlaa.hasCopies) {
    dlaa.colorImage = texture.getImage();
  }

  if (dlaa.log.hasFile()) [[unlikely]] {
    dlaa.log.addCopy(Source, Destination, bDepth);
  }
}

void D3D9DeviceEx::observeDlaaReset() {
  // The images belong to surfaces that the application has released
  m_dlaa->tracker.reset();
  m_dlaa->forgetImages();
  m_dlaa->endObjects(false);
}

void D3D9DeviceEx::updateDlaaBackBuffer() {
  m_dlaa->tracker.setBackBuffer(makeDlaaSurface(m_implicit_swapchain->getBackBuffer(0U)));
}

void D3D9DeviceEx::endDlaaFrame() {
  D3D9Dlaa& dlaa = *m_dlaa;

  if (dlaa.isActive() && dlaa.renderer->hasFailed()) [[unlikely]] {
    dlaa.setState(D3D9DlaaState::kStopped);
    Logger::warn("DLAA: There is no anti-aliasing until the game changes its settings");
  }

  const DlaaFrame& frame = dlaa.tracker.endFrame();

  dlaa.log.endFrame(frame,
                    {.cycles          = dlaa.cycles,
                     .viewportUpdates = dlaa.viewportUpdates,
                     .movingObjects   = dlaa.movingObjectCount});
  dlaa.cycles          = 0U;
  dlaa.viewportUpdates = 0U;

  if (dlaa.debug != D3D9DlaaDebug::kNone) [[unlikely]] {
    drawDlaaState(*m_implicit_swapchain->getBackBuffer(0U), frame);
  }

  dlaa.forgetImages();
  dlaa.endObjects(frame.state == DlaaFrameState::kReady);

  if (dlaa.renderer != nullptr && dlaa.game.endFrame()) [[unlikely]] {
    changeDlaaSetting();
  }
}

void D3D9DeviceEx::drawDlaa() {
  const auto IsUsable = [](const Rc<SwvkImage>& image) -> bool {
    return image != nullptr && image->info().sampleCount == VK_SAMPLE_COUNT_1_BIT;
  };

  D3D9Dlaa&        dlaa   = *m_dlaa;
  const DlaaFrame& frame  = dlaa.tracker.current();
  const uint64t    Number = dlaa.log.totals().frames;
  const bool       bDump  = dlaa.dump.wants(Number);

  if ((!dlaa.isActive() && !bDump)
      || frame.state
      != DlaaFrameState::kReady
      || !IsUsable(dlaa.colorImage)
      || !IsUsable(dlaa.depthImage)) {
    return;
  }

  const SwvkMotionCameras Cameras = makeMotionCameras(frame, dlaa.tracker.previous());
  const bool              bReset  = !frame.reset.isClear();
  DlaaRenderArgs          args;
  args.jitter = frame.jitter;
  args.reset  = bReset;

  if (bDump) [[unlikely]] {
    args.dumpPath = dlaa.dump.pathOf(Number);
    dlaa.dump.addFrame(Number, Cameras, bReset);
  }

  if (!dlaa.isActive()) {
    // Only the pictures of the game, to compare with
    emitCs([cColor = dlaa.colorImage, cDepth = dlaa.depthImage, cPath = dakt::move(args.dumpPath)](
             SwvkContext* context) -> void {
      if (prepareDlaaImage(*context, cColor, VK_IMAGE_USAGE_SAMPLED_BIT)
          && prepareDlaaImage(*context, cDepth, VK_IMAGE_USAGE_SAMPLED_BIT)) {
        context->dumpImage(createDlaaImageView(*cColor, VK_IMAGE_USAGE_SAMPLED_BIT),
                           cPath + "color.img");
        context->dumpImage(createDlaaImageView(*cDepth, VK_IMAGE_USAGE_SAMPLED_BIT),
                           cPath + "depth.img");
      }
    });
    return;
  }

  if (SwvkFrameDiagnostics* pDiagnostics = m_device->diagnostics();
      bReset && pDiagnostics != nullptr) [[unlikely]] {
    pDiagnostics->addEvent(
      SwvkFrameEvent::kDlaaHistory, SwvkFrameLog::now(), 0U, describeResets(frame.reset));
  }

  args.motion = makeMotionVectorInfo(Cameras);

  if (auto moving = takeDlaaMovingObjects(); !moving.empty()) {
    args.objects = {
     .draws    = dakt::move(moving),
     .current  = dlaa.objectRows.current(),
     .previous = dlaa.objectRows.previous(),
     .jitter   = {      frame.jitter.x,         frame.jitter.y},
     .extent   = {.width = frame.width, .height = frame.height},
    };
  }

  emitCs([&cRenderer = *dlaa.renderer,
          cColor     = dlaa.colorImage,
          cDepth     = dlaa.depthImage,
          cArgs      = dakt::move(args)](SwvkContext* context) -> void {
    cRenderer.draw(*context, cColor, cDepth, cArgs);
  });

  dlaa.hasPicture = true;
}

void D3D9DeviceEx::drawDlaaView() {
  D3D9Dlaa&        dlaa  = *m_dlaa;
  const DlaaFrame& frame = dlaa.tracker.current();

  if (frame.state
      != DlaaFrameState::kReady
      || dlaa.colorImage
      == nullptr
      || dlaa.depthImage
      == nullptr
      || dlaa.colorImage->info().sampleCount
      != VK_SAMPLE_COUNT_1_BIT
      || dlaa.depthImage->info().sampleCount
      != VK_SAMPLE_COUNT_1_BIT
      || !dlaa.view.prepare()) {
    return;
  }

  emitCs([&cView = dlaa.view,
          cColor = dlaa.colorImage,
          cDepth = dlaa.depthImage,
          cArgs  = makeDlaaViewArgs(frame, dlaa.debug)](SwvkContext* context) -> void {
    cView.draw(*context, cColor, cDepth, cArgs);
  });
}

void D3D9DeviceEx::drawDlaaState(D3D9Surface& backBuffer, const DlaaFrame& frame) {
  constexpr LONG kSize                 = 24;
  constexpr LONG kGap                  = 8;
  /// Brightness of colors that are not full
  constexpr float kMiddle              = 0.5F;
  /// Length of the bar for an error of one pixel
  constexpr LONG           kErrorScale = 400;

  D3D9Dlaa&                dlaa        = *m_dlaa;
  const Rc<SwvkImageView>& view        = backBuffer.getRenderTargetView(false);

  if (view == nullptr) {
    return;
  }

  LONG       left = kGap;
  const auto Bar  = [&](LONG width, const dakt::array<float, 4U>& color) -> void {
    clearView(view,
              {.left = left, .top = kGap, .right = left + width, .bottom = kGap + kSize},
              VK_IMAGE_ASPECT_COLOR_BIT,
              dakt::bit_cast<VkClearValue>(color));
    left += width + kGap;
  };

  // Green: ready, gray: no scene, red: a scene that DLAA cannot have
  if (frame.state == DlaaFrameState::kReady) {
    Bar(kSize, {0.0F, 1.0F, 0.0F, 1.0F});
  } else if (frame.state == DlaaFrameState::kNoScene) {
    Bar(kSize, {kMiddle, kMiddle, kMiddle, 1.0F});
  } else {
    Bar(kSize, {1.0F, 0.0F, 0.0F, 1.0F});
  }

  // Blue: this frame has the sky camera
  if (frame.sky) {
    Bar(kSize, {0.0F, kMiddle, 1.0F, 1.0F});
  }

  // White, for a while: the history was dropped
  dlaa.resetFrames =
    frame.reset.isClear() ? dlaa.resetFrames - dakt::min(dlaa.resetFrames, 1U) : kResetFrames;

  if (dlaa.resetFrames != 0U) {
    Bar(kSize, {1.0F, 1.0F, 1.0F, 1.0F});
  }

  // Yellow, its length is the largest error of the camera
  if (frame.world) {
    const auto Length = static_cast<LONG>(dakt::min(frame.world->largestError, 1.0) * kErrorScale);
    Bar(dakt::max(Length, 1L), {1.0F, 1.0F, 0.0F, 1.0F});
  }
}

DAKTLIB_END_NAMESPACE_SWVK
