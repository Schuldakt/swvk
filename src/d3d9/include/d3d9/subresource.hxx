/// @file subresource.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Base class of surfaces and volumes
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_SUBRESOURCE_HXX
#define SWVK_D3D9_SUBRESOURCE_HXX

#include <core/config>

#include <memory>
#include <utility>

#include <com/include.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/include.hxx>
#include <d3d9/resource.hxx>
#include <d3d9/texture_object.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/image.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief One mip level of one face of a texture, or an image of its own
///
/// @c PreLoad is left to the surface: a volume has no such method. Both have to replace
/// @c addRefPrivate and @c releasePrivate, so that private references to a part of a texture
/// are references to the texture, too.
/// @tparam Base COM interface the object implements
template <typename Base> class D3D9Subresource : public D3D9Resource<Base> {

  public:
    /// @brief Creates a subresource of a texture, which keeps both alive
    ///
    /// It has no reference count of its own: references to it are references to the texture.
    /// @param device The device
    /// @param isExtended Whether the interface is a D3D9Ex one
    /// @param texture The common part of @p baseTexture
    /// @param face Face of a cube texture, otherwise 0
    /// @param mipLevel Mip level
    /// @param baseTexture The texture, which is the container as well
    D3D9Subresource(D3D9DeviceEx*          device,
                    bool                   isExtended,
                    D3D9CommonTexture&     texture,
                    UINT                   face,
                    UINT                   mipLevel,
                    D3D9TextureObject& baseTexture)
        : D3D9Resource<Base>(device, texture.getPool(), isExtended)
        , m_container(baseTexture.getInterface())
        , m_base_object(&baseTexture)
        , m_base_texture(baseTexture.getInterface())
        , m_texture(&texture)
        , m_face(face)
        , m_mip_level(mipLevel)
        , m_is_srgb_compatible(texture.isSrgbCompatible())
        , m_is_null(texture.isNull()) {}

    /// @brief Creates a subresource that owns its image
    /// @param device The device
    /// @param isExtended Whether the interface is a D3D9Ex one
    /// @param texture The image, not null
    /// @param container The swap chain of a back buffer, or @c nullptr if the device is the
    ///                  container
    D3D9Subresource(D3D9DeviceEx*                       device,
                    bool                                isExtended,
                    dakt::unique_ptr<D3D9CommonTexture> texture,
                    IUnknown*                           container)
        : D3D9Resource<Base>(device, texture->getPool(), isExtended)
        , m_container(container)
        , m_texture(texture.get())
        , m_is_srgb_compatible(texture->isSrgbCompatible())
        , m_is_null(texture->isNull())
        , m_owned_texture(dakt::move(texture)) {}

    auto STDMETHODCALLTYPE AddRef() -> ULONG override {
      if (m_base_texture != nullptr) {
        return m_base_texture->AddRef();
      }

      return D3D9Resource<Base>::AddRef();
    }

    auto STDMETHODCALLTYPE Release() -> ULONG override {
      if (m_base_texture != nullptr) {
        return m_base_texture->Release();
      }

      return D3D9Resource<Base>::Release();
    }

    auto STDMETHODCALLTYPE GetContainer(REFIID riid, void** ppContainer) -> HRESULT override {
      if (m_container != nullptr) {
        return m_container->QueryInterface(riid, ppContainer);
      }

      return this->device()->QueryInterface(riid, ppContainer);
    }

    /// @returns The texture this is a part of, or the image that belongs to this object
    [[nodiscard]] auto getCommonTexture() const noexcept -> D3D9CommonTexture* { return m_texture; }

    [[nodiscard]] auto getFace() const noexcept -> UINT { return m_face; }

    [[nodiscard]] auto getMipLevel() const noexcept -> UINT { return m_mip_level; }

    /// @returns The subresource index in the common texture
    [[nodiscard]] auto getSubresource() const noexcept -> UINT {
      return m_texture->calcSubresource(m_face, m_mip_level);
    }

    /// @brief Gets the view for rendering to the subresource, and creates it on first use
    /// @param isSrgb Whether to convert to sRGB on writes, if the format can
    /// @returns The view, @c nullptr for the format NULL
    [[nodiscard]] auto getRenderTargetView(bool isSrgb) -> const Rc<SwvkImageView>& {
      Rc<SwvkImageView>& view = m_render_target_view.pick(isSrgb);

      if (view == nullptr && !m_is_null) [[unlikely]] {
        // The backend will sort out feedback loop layout and usage on its own
        view = m_texture->createView(m_face,
                                     m_mip_level,
                                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                     isSrgb && m_is_srgb_compatible);
      }

      return view;
    }

    /// @brief Gets the view for using the subresource as depth-stencil buffer, and creates it on
    ///        first use
    /// @param isWritable Whether depth is written
    [[nodiscard]] auto getDepthStencilView(bool isWritable) -> const Rc<SwvkImageView>& {
      Rc<SwvkImageView>& view = isWritable ? m_dsv_read_write : m_dsv_read_only;

      if (view == nullptr) [[unlikely]] {
        // The backend will ignore the view layout anyway for images that have GENERAL (or
        // FEEDBACK_LOOP) as their layout. Because of that, we don't need to pay special attention
        // here to whether the image was transitioned because of a feedback loop.
        view = m_texture->createView(m_face,
                                     m_mip_level,
                                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                     isWritable
                                       ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                                       : VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL,
                                     false);
      }

      return view;
    }

    /// @returns Whether the format is NULL, which has no contents
    [[nodiscard]] auto isNull() const noexcept -> bool { return m_is_null; }

    /// @returns The texture this is a part of, @c nullptr if it is an image of its own
    [[nodiscard]] auto getBaseTexture() const noexcept -> IDirect3DBaseTexture9* {
      return m_base_texture;
    }

    /// @returns The same texture as an object
    [[nodiscard]] auto getBaseObject() const noexcept -> D3D9TextureObject* {
      return m_base_object;
    }

    /// @brief Swaps the images of two subresources
    ///
    /// Only used for swap chain back buffers, which own their images and all have identical
    /// properties.
    void swap(D3D9Subresource& other) noexcept {
      dakt::swap(m_texture, other.m_texture);
      dakt::swap(m_owned_texture, other.m_owned_texture);
      dakt::swap(m_render_target_view, other.m_render_target_view);
    }

    /// @brief Makes the device the container, when the swap chain goes away
    void clearContainer() noexcept { m_container = nullptr; }

  private:
    IUnknown*              m_container;
    D3D9TextureObject*     m_base_object  = nullptr;
    IDirect3DBaseTexture9* m_base_texture = nullptr;
    D3D9CommonTexture*     m_texture;

    UINT                   m_face      = 0U;
    UINT                   m_mip_level = 0U;
    bool                   m_is_srgb_compatible;
    bool                   m_is_null;

    D3D9ColorView          m_render_target_view;
    Rc<SwvkImageView>      m_dsv_read_write;
    Rc<SwvkImageView>      m_dsv_read_only;

    /// Empty for a part of a texture. Declared last, so that it is destroyed before the views.
    dakt::unique_ptr<D3D9CommonTexture> m_owned_texture;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_SUBRESOURCE_HXX
