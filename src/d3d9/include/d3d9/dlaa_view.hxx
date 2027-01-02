/// @file dlaa_view.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Shows the depth and the cameras that DLAA works with
/// @version 0.1
/// @date 2026-12-28

#ifndef SWVK_D3D9_DLAA_VIEW_HXX
#define SWVK_D3D9_DLAA_VIEW_HXX

#include <core/config>

#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_pass.hxx>
#include <d3d9/options.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief What the shader dlaa_view.comp needs to know
struct DlaaViewArgs {
    VkExtent2D extent      = {};
    float      worldScale  = 1.0F;
    float      worldOffset = 0.0F;
    float      skyScale    = 1.0F;
    float      skyOffset   = 0.0F;
    uint32t    mode        = 0U;
};

/// @returns The arguments for a frame that is ready
[[nodiscard]] auto makeDlaaViewArgs(const DlaaFrame& frame, D3D9DlaaDebug debug) noexcept
  -> DlaaViewArgs;

/// @brief The compute pipeline of the debug views, created when the first one is drawn
class DlaaView {

  public:
    explicit DlaaView(Rc<SwvkDevice> device) noexcept;

    /// @brief Creates the pipeline if there is none yet, on the thread of the game
    /// @returns @c false if the driver fails
    [[nodiscard]] auto prepare() -> bool { return m_pass.prepare(); }

    /// @brief Replaces a picture, on the CS thread
    /// @param color The picture. Gets storage usage if it has none.
    /// @param depth The depth buffer, with one sample and the same size
    void draw(SwvkContext&         context,
              const Rc<SwvkImage>& color,
              const Rc<SwvkImage>& depth,
              const DlaaViewArgs&  args) const;

  private:
    DlaaPass m_pass;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DLAA_VIEW_HXX
