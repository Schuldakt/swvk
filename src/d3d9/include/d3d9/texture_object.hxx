/// @file texture_object.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the device needs of a texture, whatever its type
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_TEXTURE_OBJECT_HXX
#define SWVK_D3D9_TEXTURE_OBJECT_HXX

#include <core/config>

#include <com/include.hxx>
#include <d3d9/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class D3D9CommonTexture;

/// @brief Common base of the three texture classes, which have no other one
///
/// @ref findObject leads from the interface of a texture to this.
class D3D9TextureObject {

  public:
    /// ID for @ref findObject
    static constexpr GUID kObjectId = {
     .Data1 = 0x5B0E'71D4U,
     .Data2 = 0x3C62U,
     .Data3 = 0x4F18U,
     .Data4 = {0xA9U, 0x07U, 0x2EU, 0xD1U, 0x64U, 0x8BU, 0xF3U, 0x01U},
    };

    /// @param texture The interface of the same object
    /// @param common The common part of the texture. Only its address is taken.
    D3D9TextureObject(IDirect3DBaseTexture9& texture, D3D9CommonTexture& common) noexcept
        : m_interface(&texture)
        , m_common(&common) {}

    D3D9TextureObject(const D3D9TextureObject&)                    = delete;
    D3D9TextureObject(D3D9TextureObject&&)                         = delete;
    auto operator=(const D3D9TextureObject&) -> D3D9TextureObject& = delete;
    auto operator=(D3D9TextureObject&&) -> D3D9TextureObject&      = delete;

    [[nodiscard]] auto getInterface() const noexcept -> IDirect3DBaseTexture9* {
      return m_interface;
    }

    [[nodiscard]] auto getCommonTexture() const noexcept -> D3D9CommonTexture* { return m_common; }

    /// @brief Takes a private reference to the texture
    virtual void addTextureRef() noexcept = 0;

    /// @brief Releases a private reference to the texture. May destroy it.
    virtual void releaseTextureRef()      = 0;

  protected:
    ~D3D9TextureObject() = default;

  private:
    IDirect3DBaseTexture9* m_interface;
    D3D9CommonTexture*     m_common;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_TEXTURE_OBJECT_HXX
