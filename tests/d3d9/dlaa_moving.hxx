/// @file dlaa_moving.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief A scene with objects that move on their own, for tests of their motion vectors
/// @version 0.1
/// @date 2026-12-29

#ifndef SWVK_TESTS_D3D9_DLAA_MOVING_HXX
#define SWVK_TESTS_D3D9_DLAA_MOVING_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <span>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/dlaa_camera.hxx>
#include <d3d9/dlaa_object.hxx>
#include <d3d9/dlaa_scene.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test::dlaa {

/// Bones of a skinned object in the game
inline constexpr uint32t kBoneCount    = 100U;
/// Registers of a skinned object
inline constexpr uint32t kSkinnedClip  = 200U;
inline constexpr uint32t kSkinnedWorld = 204U;
/// The bones as one matrix, for the shader of these tests alone
inline constexpr uint32t kSkinnedPose  = 210U;

/// @brief A vertex as skinned objects of the game have it
struct SkinnedVertex {
    Position position = {};
    D3DCOLOR weights  = 0U;
    D3DCOLOR bones    = 0U;
};

/// @brief The turn of a bone as a quaternion, and its place
struct Bone {
    dakt::array<double, 4U> rotation = {0.0, 0.0, 0.0, 1.0};
    DlaaVector              place    = {};
};

using Bones                                            = dakt::array<Bone, 4U>;

/// The four bones of all vertices, in the order x, y, z, w of the shader
inline constexpr dakt::array<uint32t, 4U> kBoneNumbers = {3U, 99U, 0U, 42U};
/// Their weights out of 255
inline constexpr dakt::array<uint32t, 4U> kBoneWeights = {100U, 80U, 50U, 25U};

/// @returns A color with four numbers as red, green, blue and alpha
[[nodiscard]] constexpr auto packColor(const dakt::array<uint32t, 4U>& rgba) noexcept -> D3DCOLOR {
  return D3DCOLOR_RGBA(rgba[0U], rgba[1U], rgba[2U], rgba[3U]);
}

/// @returns A bone that is turned around an axis
/// @param axis Any length but 0
/// @param angle In radians
[[nodiscard]] inline auto makeBone(const DlaaVector& axis, double angle, const DlaaVector& place)
  -> Bone {
  constexpr double kHalfAngle = 0.5;
  const double dScale = dakt::sin(angle * kHalfAngle) / dakt::hypot(axis[0U], axis[1U], axis[2U]);

  return {
   .rotation = {axis[0U] * dScale,
                axis[1U] * dScale,
                axis[2U] * dScale,
                dakt::cos(angle * kHalfAngle)},
   .place    = place,
  };
}

/// @returns The matrix that the weighted bones come down to if all vertices have the same ones
[[nodiscard]] inline auto combineBones(const Bones& bones) -> DlaaMatrix {
  constexpr double kFull  = 255.0;

  DlaaMatrix       result = {};
  result[3U][3U]          = 1.0;

  for (usize i = 0U; i < bones.size(); i++) {
    const double dWeight                   = static_cast<double>(kBoneWeights[i]) / kFull;
    const auto& [x, y, z, w]               = bones[i].rotation;

    // The usual matrix of a unit quaternion
    const dakt::array<DlaaVector, 3U> Turn = {
     DlaaVector{
                1.0 - (2.0 * ((y * y) + (z * z))),         2.0 * ((x * y) - (w * z)),         2.0 * ((x * z) + (w * y))},
     DlaaVector{
                2.0 * ((x * y) + (w * z)), 1.0 - (2.0 * ((x * x) + (z * z))),         2.0 * ((y * z) - (w * x))        },
     DlaaVector{
                2.0 * ((x * z) - (w * y)),         2.0 * ((y * z) + (w * x)), 1.0 - (2.0 * ((x * x) + (y * y)))        },
    };

    for (usize row = 0U; row < Turn.size(); row++) {
      for (usize column = 0U; column < Turn.size(); column++) {
        result[row][column] += dWeight * Turn[row][column];
      }

      result[row][3U] += dWeight * bones[i].place[row];
    }
  }

  return result;
}

/// @returns A vertex shader that gets the bones as one matrix, and names its constants like the
/// game
[[nodiscard]] inline auto makeSkinnedShader() -> dxbc_spv::sm3::test::Bytecode {
  using namespace dxbc_spv::sm3;
  using namespace dxbc_spv::sm3::test;

  constexpr uint32t                    kFloats = 2U;
  constexpr dakt::array<WriteMask, 4U> kMasks  = {
   ComponentBit::kX, ComponentBit::kY, ComponentBit::kZ, ComponentBit::kW};

  Bytecode code(ShaderType::kVertex, draw::kModel3, 0U);
  code
    .addComment(makeConstantTable({
     {          .name = "BoneMatrixRotations",.registerSet = kFloats,.index = 0U,.count = kBoneCount                                                                                              },
     {.name        = "BoneMatrixTranslations",
      .registerSet = kFloats,
      .index       = kBoneCount,
      .count       = kBoneCount                                                                                   },
     {                          .name = "wvp", .registerSet = kFloats,  .index = kSkinnedClip,         .count = 4U},
     {                        .name = "world", .registerSet = kFloats, .index = kSkinnedWorld,         .count = 3U},
  }))
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kInput, 0U)})
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kOutput, 0U)});

  for (uint32t i = 0U; i < kMasks.size(); i++) {
    code.add(OpCode::kDp4,
             {makeDst(RegisterType::kTemp, 0U, kMasks[i]),
              makeSrc(RegisterType::kInput, 0U),
              makeSrc(RegisterType::kConst, kSkinnedPose + i)});
  }

  for (uint32t i = 0U; i < kMasks.size(); i++) {
    code.add(OpCode::kDp4,
             {makeDst(RegisterType::kOutput, 0U, kMasks[i]),
              makeSrc(RegisterType::kTemp, 0U),
              makeSrc(RegisterType::kConst, kSkinnedClip + i)});
  }

  return code.end();
}

/// @brief Where everything in a frame is
struct Moment {
    View camera      = makeFrontView();
    /// From the object to the world, for the rigid one
    DlaaMatrix rigid = {};
    /// The skinned one. Its vertices are where the bones put them.
    Bones bones      = {};
};

/// @brief What is different from the usual scene
struct SceneOptions {
    bool hasRigid    = true;
    bool hasSkinned  = true;
    /// Something that stands still in front of a part of both
    bool hasOccluder = false;
    /// The game cuts the middle out of the rigid one
    bool hasHole     = false;
    /// Two rigid objects with the same geometry, the second one stands still
    bool hasTwin     = false;
};

/// @brief A wall, and objects in front of it, drawn like the base pass of the game
class MovingScene {

  public:
    /// Distance of the objects and of the wall behind them
    static constexpr float kObjectDistance   = 10.0F;
    static constexpr float kWallDistance     = 60.0F;
    static constexpr float kOccluderDistance = 5.0F;

    /// @param skinnedShader The shader for the skinned object, or null for that of the tests
    /// @param usage Usage of the vertex buffers
    explicit MovingScene(const draw::Canvas&                canvas,
                         const Com<IDirect3DVertexShader9>& skinnedShader = nullptr,
                         DWORD                              usage         = D3DUSAGE_WRITEONLY)
        : m_canvas(&canvas)
        , m_rigid_shader(canvas.createVertexShader(makeObjectShader()))
        , m_skinned_shader(skinnedShader != nullptr
                             ? skinnedShader
                             : canvas.createVertexShader(makeSkinnedShader()))
        , m_color_shader(canvas.createPixelShader(draw::makeConstantShader()))
        , m_rigid_declaration(createObjectDeclaration(canvas))
        , m_skinned_declaration(createSkinnedDeclaration(canvas))
        , m_target(canvas.createTarget())
        , m_depth(canvas.createDepth())
        , m_color_copy(canvas.createTarget())
        , m_depth_copy(canvas.createDepth())
        , m_indices(canvas.createIndices(dakt::to_array<uint16t>({0U, 1U, 2U, 2U, 1U, 3U})))
        , m_wall(createRect(kWallDistance, kWallRect, D3DUSAGE_WRITEONLY))
        , m_occluder(createRect(kOccluderDistance, kOccluderRect, D3DUSAGE_WRITEONLY))
        , m_object(createRect(kObjectDistance, kObjectRect, usage))
        , m_skinned(createSkinned(usage)) {}

    [[nodiscard]] auto target() const noexcept -> IDirect3DSurface9* { return m_target.ptr(); }

    /// Colors of the four, so that a picture tells which one a pixel shows
    static constexpr D3DCOLOR kWallColor     = 0xFF00'00FFU;
    static constexpr D3DCOLOR kRigidColor    = 0xFFFF'0000U;
    static constexpr D3DCOLOR kSkinnedColor  = 0xFF00'FF00U;
    static constexpr D3DCOLOR kOccluderColor = 0xFFFF'FFFFU;

    /// @brief Draws everything up to the point where DLAA begins
    void drawScene(const Moment& now, const SceneOptions& options) const {
      constexpr DWORD     kEveryPart = D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL;
      const draw::Canvas& canvas     = *m_canvas;

      canvas.reset();
      canvas->SetRenderTarget(0U, m_target.ptr());
      canvas->SetDepthStencilSurface(m_depth.ptr());
      canvas->Clear(0U, nullptr, kEveryPart, draw::Color::kBlack, 1.0F, 0U);
      // As after the depth prepass
      canvas->Clear(0U, nullptr, D3DCLEAR_TARGET, draw::Color::kBlack, 1.0F, 0U);
      canvas->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
      canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
      canvas->SetPixelShader(m_color_shader.ptr());
      canvas->SetIndices(m_indices.ptr());

      drawRigid(m_wall, kWallColor, now.camera, kIdentity);

      if (options.hasOccluder) {
        drawRigid(m_occluder, kOccluderColor, now.camera, kIdentity);
      }

      if (options.hasTwin) {
        drawRigid(m_object, kWallColor, now.camera, kTwinPlace);
      }

      if (options.hasRigid) {
        drawHoledRigid(now, options.hasHole);
      }

      if (options.hasSkinned) {
        drawSkinned(now);
      }

      canvas->StretchRect(m_depth.ptr(), nullptr, m_depth_copy.ptr(), nullptr, D3DTEXF_NONE);
      canvas->StretchRect(m_target.ptr(), nullptr, m_color_copy.ptr(), nullptr, D3DTEXF_NONE);
    }

    /// @brief Draws the first pass after the scene
    void drawPoint() const {
      m_canvas->reset();
      (*m_canvas)->SetRenderTarget(0U, m_target.ptr());
      m_canvas->drawQuad(draw::kEverything, draw::Color::kWhite);
    }

    /// @returns The matrix from the skinned object to clip space, with its bones
    [[nodiscard]] static auto skinnedClip(const Moment& moment) -> DlaaMatrix {
      return multiply(makeViewProj(moment.camera), combineBones(moment.bones));
    }

    [[nodiscard]] static auto rigidClip(const Moment& moment) -> DlaaMatrix {
      return multiply(makeViewProj(moment.camera), moment.rigid);
    }

    static constexpr DlaaMatrix kIdentity = {
     {{1.0, 0.0, 0.0, 0.0}, {0.0, 1.0, 0.0, 0.0}, {0.0, 0.0, 1.0, 0.0}, {0.0, 0.0, 0.0, 1.0}}
    };
    /// Behind the others, but in front of the wall
    static constexpr DlaaMatrix kTwinPlace = {
     {{1.0, 0.0, 0.0, 9.0}, {0.0, 1.0, 0.0, 0.0}, {0.0, 0.0, 1.0, -9.0}, {0.0, 0.0, 0.0, 1.0}}
    };

  private:
    /// Left, bottom, right and top on the screen of a camera at the origin, from -1 to 1
    using ScreenRect                               = dakt::array<float, 4U>;

    static constexpr ScreenRect      kWallRect     = {-2.0F, -2.0F, 2.0F, 2.0F};
    static constexpr ScreenRect      kOccluderRect = {-0.4F, -1.0F, 0.2F, -0.2F};
    static constexpr ScreenRect      kObjectRect   = {-0.8F, -0.6F, -0.1F, 0.6F};

    const draw::Canvas*              m_canvas;
    Com<IDirect3DVertexShader9>      m_rigid_shader;
    Com<IDirect3DVertexShader9>      m_skinned_shader;
    Com<IDirect3DPixelShader9>       m_color_shader;
    Com<IDirect3DVertexDeclaration9> m_rigid_declaration;
    Com<IDirect3DVertexDeclaration9> m_skinned_declaration;
    Com<IDirect3DSurface9>           m_target;
    Com<IDirect3DSurface9>           m_depth;
    Com<IDirect3DSurface9>           m_color_copy;
    Com<IDirect3DSurface9>           m_depth_copy;
    Com<IDirect3DIndexBuffer9>       m_indices;
    Com<IDirect3DVertexBuffer9>      m_wall;
    Com<IDirect3DVertexBuffer9>      m_occluder;
    Com<IDirect3DVertexBuffer9>      m_object;
    Com<IDirect3DVertexBuffer9>      m_skinned;

    [[nodiscard]] static auto        placeRect(float distance, const ScreenRect& rect)
      -> dakt::array<Position, 4U> {
      const auto [Left, Bottom, Right, Top] = rect;
      const View Front                      = makeFrontView();
      return {placeObject(Front, Left, Bottom, distance),
              placeObject(Front, Right, Bottom, distance),
              placeObject(Front, Left, Top, distance),
              placeObject(Front, Right, Top, distance)};
    }

    [[nodiscard]] auto createRect(float distance, const ScreenRect& rect, DWORD usage) const
      -> Com<IDirect3DVertexBuffer9> {
      const auto Vertices = placeRect(distance, rect);
      return m_canvas->createVertices(dakt::span<const Position>(Vertices), usage);
    }

    [[nodiscard]] auto createSkinned(DWORD usage) const -> Com<IDirect3DVertexBuffer9> {
      constexpr ScreenRect           kRect     = {0.1F, -0.6F, 0.8F, 0.6F};

      const auto                     Positions = placeRect(kObjectDistance, kRect);
      dakt::array<SkinnedVertex, 4U> vertices  = {};

      for (usize i = 0U; i < vertices.size(); i++) {
        vertices[i] = {.position = Positions[i],
                       .weights  = packColor(kBoneWeights),
                       .bones    = packColor(kBoneNumbers)};
      }

      return m_canvas->createVertices(dakt::span<const SkinnedVertex>(vertices), usage);
    }

    [[nodiscard]] static auto createSkinnedDeclaration(const draw::Canvas& canvas)
      -> Com<IDirect3DVertexDeclaration9> {
      constexpr WORD kEnd = 0xFFU;
      constexpr auto kMakeElement =
        [](WORD offset, BYTE type, BYTE usage, BYTE index) constexpr -> D3DVERTEXELEMENT9 {
        return {.Stream     = 0U,
                .Offset     = offset,
                .Type       = type,
                .Method     = D3DDECLMETHOD_DEFAULT,
                .Usage      = usage,
                .UsageIndex = index};
      };

      constexpr dakt::array<D3DVERTEXELEMENT9, 4U> kElements = {
       kMakeElement(0U, D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION, 0U),
       kMakeElement(offsetof(SkinnedVertex, weights), D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 1U),
       kMakeElement(offsetof(SkinnedVertex, bones), D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 2U),
       D3DVERTEXELEMENT9{.Stream     = kEnd,
                         .Offset     = 0U,
                         .Type       = D3DDECLTYPE_UNUSED,
                         .Method     = 0U,
                         .Usage      = 0U,
                         .UsageIndex = 0U},
      };

      return canvas.createDeclaration(kElements);
    }

    void setColor(D3DCOLOR color) const {
      constexpr float              kFull    = 255.0F;
      const dakt::array<float, 4U> Channels = {static_cast<float>((color >> 16U) & 0xFFU) / kFull,
                                               static_cast<float>((color >> 8U) & 0xFFU) / kFull,
                                               static_cast<float>(color & 0xFFU) / kFull,
                                               1.0F};
      (*m_canvas)->SetPixelShaderConstantF(0U, Channels.data(), 1U);
    }

    void drawIndexed() const {
      (*m_canvas)->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0U, 4U, 0U, 2U);
    }

    void setRegisters(const Registers& registers, uint32t first, uint32t count) const {
      (*m_canvas)->SetVertexShaderConstantF(first, registers.values[first].data.data(), count);
    }

    void drawRigid(const Com<IDirect3DVertexBuffer9>& vertices,
                   D3DCOLOR                           color,
                   const View&                        camera,
                   const DlaaMatrix&                  world) const {
      constexpr uint32t kRows = 8U;

      Registers         registers;
      registers.set(kObjectClip, multiply(makeViewProj(camera), world));
      registers.set(kObjectWorld, world, 3U);

      setColor(color);
      (*m_canvas)->SetVertexDeclaration(m_rigid_declaration.ptr());
      (*m_canvas)->SetVertexShader(m_rigid_shader.ptr());
      (*m_canvas)->SetStreamSource(0U, vertices.ptr(), 0U, sizeof(Position));
      setRegisters(registers, 0U, kRows);
      drawIndexed();
    }

    void drawHoledRigid(const Moment& now, bool hasHole) const {
      if (!hasHole) {
        drawRigid(m_object, kRigidColor, now.camera, now.rigid);
        return;
      }

      // The upper half is not there, although its triangles are
      constexpr RECT kLowerHalf = {
       .left = 0, .top = draw::kHalf, .right = draw::kSize, .bottom = draw::kSize};
      (*m_canvas)->SetScissorRect(&kLowerHalf);
      (*m_canvas)->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
      drawRigid(m_object, kRigidColor, now.camera, now.rigid);
      (*m_canvas)->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    }

    void drawSkinned(const Moment& now) const {
      Registers registers;
      registers.set(kSkinnedClip, makeViewProj(now.camera));
      registers.set(kSkinnedWorld, kIdentity, 3U);
      registers.set(kSkinnedPose, combineBones(now.bones));

      for (usize i = 0U; i < now.bones.size(); i++) {
        const Bone&   bone       = now.bones[i];
        const uint32t Number     = kBoneNumbers[i];
        const auto    Narrow     = [](double value) -> float { return static_cast<float>(value); };
        registers.values[Number] = Vector4(Narrow(bone.rotation[0U]),
                                           Narrow(bone.rotation[1U]),
                                           Narrow(bone.rotation[2U]),
                                           Narrow(bone.rotation[3U]));
        registers.values[Number + kBoneCount] =
          Vector4(Narrow(bone.place[0U]), Narrow(bone.place[1U]), Narrow(bone.place[2U]), 0.0F);
      }

      setColor(kSkinnedColor);
      (*m_canvas)->SetVertexDeclaration(m_skinned_declaration.ptr());
      (*m_canvas)->SetVertexShader(m_skinned_shader.ptr());
      (*m_canvas)->SetStreamSource(0U, m_skinned.ptr(), 0U, sizeof(SkinnedVertex));
      setRegisters(registers, 0U, kSkinnedPose + 4U);
      drawIndexed();
    }
};

/// @returns A frame in which everything is somewhere else than in the one before
/// @param step Number of the frame
/// @param movesCamera Whether the camera moves as well
[[nodiscard]] inline auto makeMoment(uint32t step, bool movesCamera) -> Moment {
  constexpr double     kSlide      = 0.13;
  constexpr double     kAngle      = 0.04;
  constexpr double     kCameraMove = 0.05;
  constexpr double     kCameraTurn = 0.01;
  constexpr DlaaVector kSkewAxis   = {1.0, 2.0, 3.0};

  const auto           Time        = static_cast<double>(step);
  const double         dAngle      = kAngle * Time;

  Moment               result;

  if (movesCamera) {
    result.camera.position[0U] = kCameraMove * Time;
    result.camera.yaw          = kCameraTurn * Time;
  }

  // Turned around the axis of view, and moved
  result.rigid = {
   {{dakt::cos(dAngle), -dakt::sin(dAngle), 0.0, kSlide * Time},
    {dakt::sin(dAngle), dakt::cos(dAngle), 0.0, -kSlide * Time},
    {0.0, 0.0, 1.0, kSlide * Time},
    {0.0, 0.0, 0.0, 1.0}}
  };

  result.bones = {makeBone({0.0, 0.0, 1.0}, dAngle, {kSlide * Time, 0.0, 0.0}),
                  makeBone({0.0, 0.0, 1.0}, -dAngle, {0.0, kSlide * Time, 0.0}),
                  makeBone(kSkewAxis, kSlide * dAngle, {0.0, 0.0, -kSlide * Time}),
                  makeBone({0.0, 1.0, 0.0}, kSlide * dAngle, {0.0, 0.0, 0.0})};
  return result;
}

} // namespace test::dlaa

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_D3D9_DLAA_MOVING_HXX
