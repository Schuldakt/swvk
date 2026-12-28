/// @file hud.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Performance and driver information on top of the image
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_HUD_HUD_HXX
#define SWVK_HUD_HUD_HXX

#include <core/config>

#include <concepts>
#include <string_view>
#include <utility>

#include <hud/hud_item.hxx>
#include <hud/hud_renderer.hxx>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/presenter.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

namespace hud {

/// @brief The HUD
///
/// Can be used by the presentation backend to display performance and driver information. The user
/// selects the items with the environment variable @c SWVK_HUD or the option @c swvk.hud, as a list
/// separated by commas:
///
/// | Name | Shows |
/// | ---- | ----- |
/// | @c version | Version of this library |
/// | @c devinfo | Name of the GPU, name and version of the driver |
/// | @c fps | Frame rate |
/// | @c frametimes | Graph of the frame times, with the lowest and the highest |
/// | @c submissions | Submissions per frame, and how long the application waited for the GPU |
/// | @c drawcalls | Draw calls, render passes and barriers per frame |
/// | @c pipelines | Number of pipelines and shaders |
/// | @c descriptors | Descriptor pools and sets, or heaps |
/// | @c memory | Allocated and used memory of each heap |
/// | @c allocations | All memory chunks |
/// | @c cs | Work of the thread that records commands, and how long it was waited for |
/// | @c gpuload | GPU load |
/// | @c compiler | Whether shaders are being compiled |
///
/// @c full shows all of them, and @c 1 the same as @c devinfo,fps. @c scale=x (0.25 to 4) and
/// @c opacity=x (0.1 to 1) are options. Client APIs add items of their own.
///
/// Used by one thread at a time. The GPU must be done with it before it is destroyed.
class Hud : public RcObject {

  public:
    /// @param device The device
    explicit Hud(const Rc<SwvkDevice>& device);

    /// @brief Updates the data to display. Should be called once per frame.
    /// @param presenter The presenter of the frame
    void update(Presenter& presenter) { m_items.update(presenter); }

    /// @brief Renders the HUD
    ///
    /// Must be called inside of a render pass with @p dstView as its only attachment. Changes the
    /// viewport and the scissor rectangle.
    /// @param cmd Command list
    /// @param dstView View to render to
    void render(const Rc<SwvkCommandList>& cmd, const Rc<SwvkImageView>& dstView);

    /// @brief Checks whether the HUD is empty
    /// @returns @c true if the HUD is empty
    [[nodiscard]] auto empty() const noexcept -> bool { return m_items.empty(); }

    /// @returns Size and opacity
    [[nodiscard]] auto options() const noexcept -> const HudOptions& { return m_options; }

    /// @brief Adds a HUD item if enabled
    /// @tparam T The HUD item type
    /// @param name HUD item name
    /// @param at Position at which to insert the item, or a negative number to add it at the end
    /// @param args Constructor arguments
    /// @returns The item, or null if it is not enabled
    template <dakt::derived_from<HudItem> T, typename... Args>
    auto addItem(dakt::string_view name, int32t at, Args&&... args) -> Rc<T> {
      return m_items.add<T>(name, at, dakt::forward<Args>(args)...);
    }

  private:
    HudRenderer m_renderer;
    HudItemSet  m_items;
    HudOptions  m_options;
};

} // namespace hud

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_HUD_HUD_HXX
