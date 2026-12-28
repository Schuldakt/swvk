/// @file mesh.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Geometry of the demo
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TOOLS_DEMO_D3D9_WINDOW_MESH_HXX
#define SWVK_TOOLS_DEMO_D3D9_WINDOW_MESH_HXX

#include <core/config>

#include <array>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9_window/report.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

/// @brief A vertex as it is in the vertex buffer
struct MeshVertex {
    dakt::array<float, 3U> position = {};
    dakt::array<float, 3U> normal   = {};
    dakt::array<float, 2U> uv       = {};
};

/// @brief A rectangle in space, seen from the side that its normal points to
struct Quad {
    Vector4                center = Vector4(0.0F, 0.0F, 0.0F, 1.0F);
    Vector4                normal;
    Vector4                up;
    float                  halfWidth  = 1.0F;
    float                  halfHeight = 1.0F;
    dakt::array<float, 2U> uvMin      = {0.0F, 0.0F}; ///< At the upper left corner
    dakt::array<float, 2U> uvMax      = {1.0F, 1.0F}; ///< At the lower right corner
};

/// @brief Triangles in system memory. Their front sides are clockwise.
class MeshBuilder {

  public:
    void addQuad(const Quad& quad);

    /// @brief Adds a cube around the origin
    void addCube(float halfSize);

    /// @brief Adds a ring around the vertical axis
    void               addTorus(float radius, float tubeRadius);

    [[nodiscard]] auto vertices() const noexcept -> const dakt::vector<MeshVertex>& {
      return m_vertices;
    }

    [[nodiscard]] auto indices() const noexcept -> const dakt::vector<uint16t>& {
      return m_indices;
    }

  private:
    dakt::vector<MeshVertex> m_vertices;
    dakt::vector<uint16t>    m_indices;

    void addVertex(const Vector4& position, const Vector4& normal, float u, float v);
    void addFace(usize topLeft, usize topRight, usize bottomLeft, usize bottomRight);
};

/// @brief Triangles in buffers that survive a reset of the device
class Mesh {

  public:
    Mesh(Report& report, IDirect3DDevice9& device, const MeshBuilder& builder);

    /// @brief Draws with the shaders and states that are set
    void draw(Report& report, IDirect3DDevice9& device) const;

  private:
    Com<IDirect3DVertexBuffer9> m_vertices;
    Com<IDirect3DIndexBuffer9>  m_indices;
    UINT                        m_vertex_count = 0U;
    UINT                        m_face_count   = 0U;
};

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TOOLS_DEMO_D3D9_WINDOW_MESH_HXX
