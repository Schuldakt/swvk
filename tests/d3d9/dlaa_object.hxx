/// @file dlaa_object.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Objects like those of the game, which the DLAA analysis takes for a part of the scene
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_TESTS_D3D9_DLAA_OBJECT_HXX
#define SWVK_TESTS_D3D9_DLAA_OBJECT_HXX

#include <core/config>

#include <array>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/dlaa_camera.hxx>
#include <d3d9/dlaa_scene.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test::dlaa {

/// @brief The only thing that a vertex has
using Position                        = dakt::array<float, 3U>;

/// Registers of the matrices in the shader below
inline constexpr uint32t kObjectClip  = 0U;
inline constexpr uint32t kObjectWorld = 4U;

/// @returns A vertex shader that multiplies the position with @c wvp, and names its constants
[[nodiscard]] inline auto makeObjectShader() -> dxbc_spv::sm3::test::Bytecode {
  using namespace dxbc_spv::sm3;
  using namespace dxbc_spv::sm3::test;

  constexpr uint32t                    kFloats = 2U;
  constexpr dakt::array<WriteMask, 4U> kMasks  = {
   ComponentBit::kX, ComponentBit::kY, ComponentBit::kZ, ComponentBit::kW};

  Bytecode code(ShaderType::kVertex, draw::kModel3, 0U);
  code
    .addComment(makeConstantTable({
     {  .name = "wvp", .registerSet = kFloats,  .index = kObjectClip, .count = 4U},
     {.name = "world", .registerSet = kFloats, .index = kObjectWorld, .count = 3U},
  }))
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kInput, 0U)})
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kOutput, 0U)});

  for (uint32t i = 0U; i < kMasks.size(); i++) {
    code.add(OpCode::kDp4,
             {makeDst(RegisterType::kOutput, 0U, kMasks[i]),
              makeSrc(RegisterType::kInput, 0U),
              makeSrc(RegisterType::kConst, kObjectClip + i)});
  }

  return code.end();
}

/// @returns The declaration for @ref Position
[[nodiscard]] inline auto createObjectDeclaration(const draw::Canvas& canvas)
  -> Com<IDirect3DVertexDeclaration9> {
  constexpr WORD kEnd      = 0xFFU;
  constexpr auto kElements = dakt::to_array<D3DVERTEXELEMENT9>({
   {  .Stream     = 0U,
    .Offset     = 0U,
    .Type       = D3DDECLTYPE_FLOAT3,
    .Method     = D3DDECLMETHOD_DEFAULT,
    .Usage      = D3DDECLUSAGE_POSITION,
    .UsageIndex = 0U},
   {.Stream     = kEnd,
    .Offset     = 0U,
    .Type       = D3DDECLTYPE_UNUSED,
    .Method     = 0U,
    .Usage      = 0U,
    .UsageIndex = 0U},
  });

  return canvas.createDeclaration(kElements);
}

/// @returns A camera at the origin that looks along -z
[[nodiscard]] inline auto makeFrontView() -> View {
  View result;
  result.position = {};
  result.yaw      = 0.0;
  result.pitch    = 0.0;
  return result;
}

/// @brief Sets the constants for objects that are where their vertices are
inline void setObjectCamera(D3D9DeviceEx& device, const View& view) {
  /// Up to the last register of the matrices
  constexpr uint32t    kRegisters = 8U;
  constexpr DlaaMatrix kIdentity  = {
   {{1.0, 0.0, 0.0, 0.0}, {0.0, 1.0, 0.0, 0.0}, {0.0, 0.0, 1.0, 0.0}, {0.0, 0.0, 0.0, 1.0}}
  };

  Registers registers;
  registers.set(kObjectClip, makeViewProj(view));
  registers.set(kObjectWorld, kIdentity, 3U);
  device.SetVertexShaderConstantF(
    0U, static_cast<const float*>(static_cast<const void*>(registers.values.data())), kRegisters);
}

/// @returns Where a point of the screen is in the world, for a view without a turn
/// @param x From -1 at the left to 1
/// @param y From -1 at the bottom to 1
[[nodiscard]] inline auto placeObject(const View& view, float x, float y, float distance)
  -> Position {
  return {(x * distance / static_cast<float>(view.scaleX)) + static_cast<float>(view.position[0U]),
          (y * distance / static_cast<float>(view.scaleY)) + static_cast<float>(view.position[1U]),
          static_cast<float>(view.position[2U]) - distance};
}

} // namespace test::dlaa

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_D3D9_DLAA_OBJECT_HXX
