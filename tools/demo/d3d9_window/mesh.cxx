/// @file mesh.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Geometry of the demo
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <cmath>
#include <cstring>
#include <numbers>
#include <vector>

#include <com/include.hxx>
#include <d3d9/include.hxx>
#include <d3d9_window/mesh.hxx>
#include <d3d9_window/report.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

namespace {

[[nodiscard]] constexpr auto cross(const Vector4& a, const Vector4& b) noexcept -> Vector4 {
  return {(a.y() * b.z()) - (a.z() * b.y()),
          (a.z() * b.x()) - (a.x() * b.z()),
          (a.x() * b.y()) - (a.y() * b.x()),
          0.0F};
}

/// @brief Fills a whole vertex or index buffer
template <typename Buffer, typename T>
void upload(Report& report, Buffer& buffer, const dakt::vector<T>& elements) {
  const usize Size  = elements.size() * sizeof(T);
  void*       pData = nullptr;

  if (report.check(buffer.Lock(0U, static_cast<UINT>(Size), &pData, 0U), "Lock (buffer)")) {
    dakt::memcpy(pData, elements.data(), Size);
    report.check(buffer.Unlock(), "Unlock (buffer)");
  }
}

} // namespace

void MeshBuilder::addVertex(const Vector4& position, const Vector4& normal, float u, float v) {
  m_vertices.push_back({
   .position = {position.x(), position.y(), position.z()},
   .normal   = {normal.x(), normal.y(), normal.z()},
   .uv       = {u, v},
  });
}

void MeshBuilder::addFace(usize topLeft, usize topRight, usize bottomLeft, usize bottomRight) {
  for (const usize Index : {topLeft, topRight, bottomLeft, bottomLeft, topRight, bottomRight}) {
    m_indices.push_back(static_cast<uint16t>(Index));
  }
}

void MeshBuilder::addQuad(const Quad& quad) {
  // Direct3D's coordinates are left-handed: up x forward is right, and forward is against the
  // normal
  const Vector4 Right = cross(quad.normal, quad.up) * quad.halfWidth;
  const Vector4 Up    = quad.up * quad.halfHeight;
  const usize   First = m_vertices.size();

  addVertex(quad.center - Right + Up, quad.normal, quad.uvMin[0], quad.uvMin[1]);
  addVertex(quad.center + Right + Up, quad.normal, quad.uvMax[0], quad.uvMin[1]);
  addVertex(quad.center - Right - Up, quad.normal, quad.uvMin[0], quad.uvMax[1]);
  addVertex(quad.center + Right - Up, quad.normal, quad.uvMax[0], quad.uvMax[1]);
  addFace(First, First + 1U, First + 2U, First + 3U);
}

void MeshBuilder::addCube(float halfSize) {
  constexpr Vector4 kX(1.0F, 0.0F, 0.0F, 0.0F);
  constexpr Vector4 kY(0.0F, 1.0F, 0.0F, 0.0F);
  constexpr Vector4 kZ(0.0F, 0.0F, 1.0F, 0.0F);

  struct Side {
      Vector4 normal;
      Vector4 up;
  };

  for (const Side& side : dakt::to_array<Side>({
        { .normal = kX, .up = kY},
        {.normal = -kX, .up = kY},
        { .normal = kY, .up = kZ},
        {.normal = -kY, .up = kZ},
        { .normal = kZ, .up = kY},
        {.normal = -kZ, .up = kY},
  })) {
    addQuad({.center     = side.normal * halfSize,
             .normal     = side.normal,
             .up         = side.up,
             .halfWidth  = halfSize,
             .halfHeight = halfSize});
  }
}

void MeshBuilder::addTorus(float radius, float tubeRadius) {
  constexpr usize kSegments       = 64U;
  constexpr usize kSides          = 24U;
  constexpr float kTurn           = 2.0F * dakt::numbers::pi_v<float>;
  constexpr float kRepetition     = 8.0F;
  constexpr float kSideRepetition = 2.0F;

  const usize     First           = m_vertices.size();

  for (usize i = 0U; i <= kSegments; i++) {
    const float   fAround = static_cast<float>(i) / static_cast<float>(kSegments);
    const Vector4 Outward(dakt::cos(fAround * kTurn), 0.0F, dakt::sin(fAround * kTurn), 0.0F);

    for (usize j = 0U; j <= kSides; j++) {
      const float   fSide = static_cast<float>(j) / static_cast<float>(kSides);
      const Vector4 Normal =
        (Outward * dakt::cos(fSide * kTurn)) + Vector4(0.0F, dakt::sin(fSide * kTurn), 0.0F, 0.0F);

      addVertex((Outward * radius) + (Normal * tubeRadius),
                Normal,
                fAround * kRepetition,
                fSide * kSideRepetition);
    }
  }

  for (usize i = 0U; i < kSegments; i++) {
    for (usize j = 0U; j < kSides; j++) {
      const usize Left  = First + (i * (kSides + 1U)) + j;
      const usize Right = Left + kSides + 1U;
      addFace(Left + 1U, Right + 1U, Left, Right);
    }
  }
}

Mesh::Mesh(Report& report, IDirect3DDevice9& device, const MeshBuilder& builder)
    : m_vertex_count(static_cast<UINT>(builder.vertices().size()))
    , m_face_count(static_cast<UINT>(builder.indices().size()) / 3U) {
  if (report.check(device.CreateVertexBuffer(static_cast<UINT>(m_vertex_count * sizeof(MeshVertex)),
                                             D3DUSAGE_WRITEONLY,
                                             0U,
                                             D3DPOOL_MANAGED,
                                             &m_vertices,
                                             nullptr),
                   "CreateVertexBuffer")) {
    upload(report, *m_vertices.ptr(), builder.vertices());
  }

  if (report.check(
        device.CreateIndexBuffer(static_cast<UINT>(builder.indices().size() * sizeof(uint16t)),
                                 D3DUSAGE_WRITEONLY,
                                 D3DFMT_INDEX16,
                                 D3DPOOL_MANAGED,
                                 &m_indices,
                                 nullptr),
        "CreateIndexBuffer")) {
    upload(report, *m_indices.ptr(), builder.indices());
  }
}

void Mesh::draw(Report& report, IDirect3DDevice9& device) const {
  report.check(device.SetStreamSource(0U, m_vertices.ptr(), 0U, sizeof(MeshVertex)),
               "SetStreamSource");
  report.check(device.SetIndices(m_indices.ptr()), "SetIndices");
  report.check(
    device.DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0U, m_vertex_count, 0U, m_face_count),
    "DrawIndexedPrimitive");
}

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK
