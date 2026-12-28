/// @file scene.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The animated picture of the demo
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TOOLS_DEMO_D3D9_WINDOW_SCENE_HXX
#define SWVK_TOOLS_DEMO_D3D9_WINDOW_SCENE_HXX

#include <core/config>

#include <array>
#include <span>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9_window/mesh.hxx>
#include <d3d9_window/options.hxx>
#include <d3d9_window/report.hxx>
#include <d3d9_window/shaders.hxx>
#include <util/matrix.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

/// @brief A transformed vertex, as the interface of the game uses
struct OverlayVertex {
    static constexpr DWORD kFormat = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;

    float                  x       = 0.0F;
    float                  y       = 0.0F;
    float                  z       = 0.0F;
    float                  rhw     = 1.0F;
    D3DCOLOR               color   = 0U;
    float                  u       = 0.0F;
    float                  v       = 0.0F;
};

/// @brief A rectangle on the screen with a color for its left and one for its right side
struct Bar {
    float    left       = 0.0F;
    float    top        = 0.0F;
    float    width      = 0.0F;
    float    height     = 0.0F;
    D3DCOLOR leftColor  = 0U;
    D3DCOLOR rightColor = 0U;
};

/// @brief Everything that the demo draws
///
/// - a small picture in a render target of its own, which the scene then uses as a texture
/// - a floor, whose left half has trilinear and whose right half has anisotropic filtering
/// - a cube and a ring that go through each other, with light
/// - a plate with holes, whose shader drops pixels
/// - two translucent panes
/// - thin triangles and an interface of transformed vertices for the fixed-function pipeline
class Scene {

  public:
    Scene(Report& report, IDirect3DDevice9& device);

    /// @brief Creates what a reset of the device destroys
    void createTargets();

    /// @brief Releases it. Has to be called before a reset.
    void releaseTargets();

    /// @brief Draws into the back buffer
    /// @param time Position in the animation in seconds
    /// @param extent Size of the back buffer
    void render(float time, Extent extent) const;

  private:
    Report*                m_report;
    IDirect3DDevice9*      m_device;
    Shaders                m_shaders;

    Com<IDirect3DTexture9> m_white;
    Com<IDirect3DTexture9> m_checker;
    Com<IDirect3DTexture9> m_grid;
    Com<IDirect3DTexture9> m_tiles;
    Com<IDirect3DTexture9> m_picture;
    Com<IDirect3DSurface9> m_picture_depth;

    Mesh                   m_floor_left;
    Mesh                   m_floor_right;
    Mesh                   m_cube;
    Mesh                   m_torus;
    Mesh                   m_screen;
    Mesh                   m_plate;
    Mesh                   m_far_pane;
    Mesh                   m_near_pane;

    void                   setRenderState(D3DRENDERSTATETYPE state, DWORD value) const;
    void                   setSampler(DWORD maxAnisotropy) const;
    void                   setTexture(IDirect3DTexture9* texture) const;
    void                   setShaders(IDirect3DPixelShader9* pixelShader) const;
    void                   setMatrix(UINT firstRegister, const Matrix4& matrix) const;
    void                   setFixedFunction() const;
    void                   setCamera(const Matrix4& viewProjection) const;
    void                   setTint(const dakt::array<float, 4U>& tint) const;
    void                   setBlending(bool enabled) const;

    void                   drawMesh(const Mesh& mesh, const Matrix4& world) const;
    void                   drawOverlay(D3DPRIMITIVETYPE                type,
                                       UINT                            primitives,
                                       dakt::span<const OverlayVertex> vertices) const;
    void                   drawBars(dakt::span<const Bar> bars) const;

    void                   renderPicture(float time) const;
    void                   renderWorld(float time, Extent extent) const;
    void                   renderTriangles(float time, Extent extent) const;
    void                   renderInterface(float time, Extent extent) const;
};

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TOOLS_DEMO_D3D9_WINDOW_SCENE_HXX
