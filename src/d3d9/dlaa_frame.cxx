/// @file dlaa_frame.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Finds the scene, its cameras and the place for DLAA in the calls of a frame
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <string_view>

#include <d3d9/dlaa_camera.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Between the largest depth of the world, 0.8, and the scale of the sky camera, 1
constexpr double kSkyScale      = 0.9;

/// Registers of a matrix that ends in clip space
constexpr uint16t kClipRows     = 4U;

/// The first draws of a camera are all looked at, later ones only once in a while
constexpr uint32t kFirstSamples = 12U;
constexpr uint32t kSampleStep   = 16U;

// Changes of the camera between two frames that are too large for a movement

/// In units of the game
constexpr double kLargestMove   = 10.0;
/// In degrees
constexpr double kLargestTurn   = 45.0;
/// Relative change of the scale of the projection. The game zooms by up to 0.27 in a frame.
constexpr double kLargestZoom   = 0.5;
/// Change of the depth mapping
constexpr double kDepthChange   = 0.001;

auto             toRegisters(const dxbc_spv::sm3::ConstantInfo& info) noexcept -> DlaaRegisters {
  return {.first = static_cast<uint16t>(info.index), .count = static_cast<uint16t>(info.count)};
}

void applyConstant(DlaaShaderInfo& result, const dxbc_spv::sm3::ConstantInfo& info) noexcept {
  const dakt::string_view Name = info.name;

  if (Name == "wvp") {
    result.worldViewProj = info.count == kClipRows ? toRegisters(info) : DlaaRegisters();
  } else if (Name == "world") {
    result.world = info.count >= 3U ? toRegisters(info) : DlaaRegisters();
  } else if (Name == "viewProj") {
    result.viewProj = info.count == kClipRows ? toRegisters(info) : DlaaRegisters();
  } else if (Name.starts_with("BoneMatrix")) {
    result.isSkinned = true;

    if (Name == "BoneMatrixRotations") {
      result.boneRotations = toRegisters(info);
    } else if (Name == "BoneMatrixTranslations") {
      result.boneTranslations = toRegisters(info);
    }
  } else if (Name.starts_with("WindMatrices")) {
    result.isWind = true;
  } else if (Name == "vfuniforms" || Name == "vfmuniforms" || Name == "mvp" || Name == "cxmul") {
    result.isInterface = true;
  }
}

/// @returns The matrix that ends in clip space
auto getClipRows(const DlaaDraw& draw) noexcept -> dakt::span<const Vector4> {
  if (draw.shader == nullptr) {
    return {};
  }

  return getRows(draw.constants,
                 draw.shader->worldViewProj.exists() ? draw.shader->worldViewProj
                                                     : draw.shader->viewProj);
}

/// @returns The matrix from the world to clip space, or nothing if a draw does not tell
auto recoverViewProj(const DlaaDraw& draw) noexcept -> dakt::optional<DlaaMatrix> {
  const auto Clip = getClipRows(draw);

  if (!draw.shader->worldViewProj.exists()) {
    return toDlaaMatrix(Clip);
  }

  const auto World = getRows(draw.constants, draw.shader->world);

  if (World.empty()) {
    return dakt::nullopt;
  }

  const auto Inverse = invert(toDlaaMatrix(World));
  return Inverse ? dakt::optional(multiply(toDlaaMatrix(Clip), *Inverse)) : dakt::nullopt;
}

auto isDifferent(double a, double b, double tolerance) noexcept -> bool {
  return !(dakt::abs(a - b) <= tolerance * dakt::abs(b));
}

/// @returns Whether objects of the scene can be of a class
auto isSceneClass(DlaaDrawClass drawClass) noexcept -> bool {
  return drawClass >= DlaaDrawClass::kPrepass;
}

auto classifySceneDraw(const DlaaDraw& draw, bool afterPrepass) noexcept -> DlaaDrawClass {
  if (draw.isBlended || !draw.writesDepth) {
    return draw.isBlended && draw.hasScissor ? DlaaDrawClass::kLight : DlaaDrawClass::kBlended;
  }

  if (!afterPrepass) {
    return DlaaDrawClass::kPrepass;
  }

  if (draw.shader->isSkinned) {
    return DlaaDrawClass::kSkinned;
  }

  return draw.shader->isWind ? DlaaDrawClass::kWind : DlaaDrawClass::kStatic;
}

} // namespace

auto getRows(dakt::span<const Vector4> constants, DlaaRegisters registers) noexcept
  -> dakt::span<const Vector4> {
  const usize End = usize{registers.first} + registers.count;
  return registers.exists() && End <= constants.size()
           ? constants.subspan(registers.first, registers.count)
           : dakt::span<const Vector4>();
}

auto readDlaaShaderInfo(dakt::span<const uint8t> bytecode) -> DlaaShaderInfo {
  constexpr uint32t          kOpcodeMask  = 0xFFFFU;
  constexpr uint32t          kComment     = 0xFFFEU;
  constexpr uint32t          kLengthShift = 16U;
  constexpr uint32t          kLengthMask  = 0x7FFFU;

  DlaaShaderInfo             result;
  dxbc_spv::util::ByteReader reader(bytecode);
  uint32t                    token  = 0U;
  usize                      offset = sizeof(token);

  // The version comes first, then the comments of the compiler
  while (offset < bytecode.size()) {
    reader = dxbc_spv::util::ByteReader(bytecode.subspan(offset));

    if (!reader.read(token) || (token & kOpcodeMask) != kComment) {
      break;
    }

    const usize Size  = usize{(token >> kLengthShift) & kLengthMask} * sizeof(token);
    offset           += sizeof(token);

    if (Size > bytecode.size() - offset) {
      break;
    }

    const dxbc_spv::sm3::ConstantTable Table(
      dxbc_spv::util::ByteReader(bytecode.subspan(offset, Size)));

    for (const dxbc_spv::sm3::ConstantInfo& info : Table.entries()) {
      if (info.registerSet == dxbc_spv::sm3::ConstantType::kFloat4) {
        applyConstant(result, info);
      }
    }

    offset += Size;
  }

  return result;
}

void DlaaFrameTracker::clear(const DlaaSurface& target, bool colorOnly) noexcept {
  // Between the two passes over the opaque objects, the game clears color and keeps depth
  m_after_prepass = m_after_prepass || (colorOnly && isScreenSized(target));
}

void DlaaFrameTracker::copy(const DlaaSurface& source,
                            const DlaaSurface& destination,
                            bool               isDepth) noexcept {
  if (m_found || !isScreenSized(source) || !isScreenSized(destination)) {
    return;
  }

  if (isDepth) {
    m_depth_copy = destination;
    m_color_copy = {};
  } else if (m_depth_copy.id != nullptr) {
    // The copies before belong to the prepass, which has packed depth in its color
    m_color_copy = destination;
  }
}

auto DlaaFrameTracker::draw(const DlaaDraw& draw) noexcept -> DlaaDrawInfo {
  DlaaDrawInfo result                                  = classify(draw);

  m_frame.draws[static_cast<usize>(result.drawClass)] += 1U;

  if (isSceneClass(result.drawClass)) {
    if (m_found) {
      m_frame.lateDraws += 1U;
    } else {
      result.isJittered = true;
      addSceneDraw(draw, result);
    }

    return result;
  }

  if (m_found) {
    return result;
  }

  if (isSceneComplete(draw, result.drawClass)) {
    result.isPoint = true;
    finishScene();
  } else if (result.drawClass == DlaaDrawClass::kInterface && isScreenSized(draw.target)) {
    m_frame.earlyInterface += 1U;
  }

  return result;
}

auto DlaaFrameTracker::classify(const DlaaDraw& draw) const noexcept -> DlaaDrawInfo {
  if (draw.isTransformed) {
    return {.drawClass = DlaaDrawClass::kFullScreen};
  }

  if (draw.shader == nullptr) {
    return {.drawClass = DlaaDrawClass::kOther};
  }

  if (draw.shader->isInterface) {
    return {.drawClass = DlaaDrawClass::kInterface};
  }

  if (!isScreenSized(draw.target)) {
    return {.drawClass = draw.writesColor ? DlaaDrawClass::kOffScreen : DlaaDrawClass::kShadow};
  }

  const auto Rows    = getClipRows(draw);
  const auto Mapping = Rows.empty() ? dakt::nullopt : getDepthMapping(Rows[2U], Rows[3U]);

  if (!Mapping) {
    return {.drawClass = DlaaDrawClass::kOther};
  }

  return {
   .drawClass  = classifySceneDraw(draw, m_after_prepass),
   .camera     = Mapping->scale < kSkyScale ? DlaaCameraId::kWorld : DlaaCameraId::kSky,
   .depthScale = Mapping->scale,
  };
}

auto DlaaFrameTracker::isSceneComplete(const DlaaDraw& draw, DlaaDrawClass drawClass) const noexcept
  -> bool {
  const bool bBackBuffer = draw.target.id == m_back_buffer.id;

  if (drawClass == DlaaDrawClass::kInterface) {
    // It also draws to small textures of its own, at any time
    if (!bBackBuffer) {
      return false;
    }
  } else if (drawClass != DlaaDrawClass::kFullScreen) {
    return false;
  }

  // Bloom starts with a copy of the scene to a texture of the same size, which transparent objects
  // then draw to along with the scene
  if (isScreenSized(draw.target) && !bBackBuffer) {
    return false;
  }

  // With multisampling, the game copies depth when the opaque objects are done, and nothing but
  // the scene follows until the passes over the whole picture
  if (m_depth_copy.id != nullptr) {
    return true;
  }

  // Without, there is no copy. Ambient occlusion comes before the color is cleared.
  return m_after_prepass && hasScene();
}

void DlaaFrameTracker::addSceneDraw(const DlaaDraw& draw, const DlaaDrawInfo& info) noexcept {
  m_scene_target        = draw.target;
  m_scene_depth         = draw.depth;

  Collector& collector  = info.camera == DlaaCameraId::kWorld ? m_world : m_sky;
  const bool bFirst     = collector.draws == 0U;
  collector.draws      += 1U;
  collector.lowestScale =
    bFirst ? info.depthScale : dakt::min(collector.lowestScale, info.depthScale);
  collector.highestScale =
    bFirst ? info.depthScale : dakt::max(collector.highestScale, info.depthScale);

  if (collector.samples
      == kMaxSamples
      || (collector.draws > kFirstSamples && collector.draws % kSampleStep != 0U)) {
    return;
  }

  if (const auto Matrix = recoverViewProj(draw); Matrix) {
    collector.matrices[collector.samples]  = *Matrix;
    collector.samples                     += 1U;
  }
}

auto DlaaFrameTracker::makeSceneCamera(const Collector& collector) const noexcept
  -> dakt::optional<DlaaSceneCamera> {
  if (collector.samples == 0U) {
    return dakt::nullopt;
  }

  const auto Matrices = dakt::span(collector.matrices).first(collector.samples);
  const auto Camera   = makeDlaaCamera(combineMatrices(Matrices));

  if (!Camera) {
    return dakt::nullopt;
  }

  dakt::array<double, kMaxSamples> storage = {};
  const auto                       Errors  = dakt::span(storage).first(Matrices.size());

  dakt::ranges::transform(Matrices, Errors.begin(), [&](const DlaaMatrix& matrix) -> double {
    return measureDifference(*Camera, matrix, m_back_buffer.width, m_back_buffer.height);
  });
  dakt::ranges::sort(Errors);

  return DlaaSceneCamera{
   .camera       = *Camera,
   .draws        = collector.draws,
   .samples      = collector.samples,
   .medianError  = Errors[Errors.size() / 2U],
   .largestError = Errors.back(),
   .lowestScale  = collector.lowestScale,
   .highestScale = collector.highestScale,
  };
}

void DlaaFrameTracker::finishScene() noexcept {
  m_found          = true;
  m_frame.width    = m_back_buffer.width;
  m_frame.height   = m_back_buffer.height;
  m_frame.isCopied = m_depth_copy.id != nullptr && m_color_copy.id != nullptr;
  m_frame.color    = m_frame.isCopied ? m_color_copy : m_scene_target;
  m_frame.depth    = m_frame.isCopied ? m_depth_copy : m_scene_depth;

  if (!hasScene()) {
    return;
  }

  m_frame.world = makeSceneCamera(m_world);
  m_frame.sky   = makeSceneCamera(m_sky);
  m_frame.state = m_frame.world ? DlaaFrameState::kReady : DlaaFrameState::kNoCamera;

  if (m_frame.state == DlaaFrameState::kReady) {
    compareFrames();
  }
}

void DlaaFrameTracker::compareFrames() noexcept {
  if (m_was_reset) {
    m_frame.reset.set(DlaaReset::kDevice);
  }

  if (!m_previous || !m_previous->world || !m_frame.world) {
    m_frame.reset.set(DlaaReset::kNoHistory);
    return;
  }

  const DlaaCamera& now    = m_frame.world->camera;
  const DlaaCamera& before = m_previous->world->camera;

  m_frame.move             = measureMove(now, before);
  m_frame.turn             = measureTurn(now, before);

  if (m_frame.width != m_previous->width || m_frame.height != m_previous->height) {
    m_frame.reset.set(DlaaReset::kSize);
  }

  if (isDifferent(now.scaleX, before.scaleX, kLargestZoom)
      || isDifferent(now.scaleY, before.scaleY, kLargestZoom)
      || dakt::abs(now.depth.scale - before.depth.scale)
      > kDepthChange) {
    m_frame.reset.set(DlaaReset::kProjection);
  }

  // Written so that a value that is not a number is too large
  if (!(m_frame.move <= kLargestMove)) {
    m_frame.reset.set(DlaaReset::kMove);
  }

  if (!(m_frame.turn <= kLargestTurn)) {
    m_frame.reset.set(DlaaReset::kTurn);
  }
}

void DlaaFrameTracker::startFrame() noexcept {
  m_frame         = {};
  m_frame.jitter  = m_jitter.offset();
  m_world.draws   = 0U;
  m_world.samples = 0U;
  m_sky.draws     = 0U;
  m_sky.samples   = 0U;
  m_found         = false;
  m_after_prepass = false;
  m_scene_target  = {};
  m_scene_depth   = {};
  m_color_copy    = {};
  m_depth_copy    = {};
}

void DlaaFrameTracker::reset() noexcept {
  m_previous.reset();
  m_was_reset = true;
  m_jitter.stop();
  startFrame();
}

auto DlaaFrameTracker::endFrame() noexcept -> const DlaaFrame& {
  if (!m_found && hasScene()) {
    // For whoever wants to know why
    finishScene();
    m_frame.state = DlaaFrameState::kNoPoint;
  }

  m_last = m_frame;

  if (m_last.state == DlaaFrameState::kReady) {
    m_previous  = m_last;
    m_was_reset = false;

    if (m_last.reset.isClear()) {
      m_jitter.advance();
    } else {
      m_jitter.restart();
    }
  } else {
    m_previous.reset();
    m_jitter.stop();
  }

  startFrame();
  return m_last;
}

DAKTLIB_END_NAMESPACE_SWVK
