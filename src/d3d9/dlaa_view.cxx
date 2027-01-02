/// @file dlaa_view.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Shows the depth and the cameras that DLAA works with
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <span>
#include <utility>

#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_view.hxx>
#include <d3d9/options.hxx>
#include <d3d9/shaders/dlaa_view_comp.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

auto makeDlaaViewArgs(const DlaaFrame& frame, D3D9DlaaDebug debug) noexcept -> DlaaViewArgs {
  DlaaViewArgs result;
  result.extent = {.width = frame.width, .height = frame.height};
  result.mode   = static_cast<uint32t>(debug);

  if (frame.world) {
    result.worldScale  = static_cast<float>(frame.world->camera.depth.scale);
    result.worldOffset = static_cast<float>(frame.world->camera.depth.offset);
  }

  if (frame.sky) {
    result.skyScale  = static_cast<float>(frame.sky->camera.depth.scale);
    result.skyOffset = static_cast<float>(frame.sky->camera.depth.offset);
  }

  return result;
}

DlaaView::DlaaView(Rc<SwvkDevice> device) noexcept
    : m_pass(dakt::move(device), shaders::kD3d9DlaaViewComp, 1U, sizeof(DlaaViewArgs)) {
}

void DlaaView::draw(SwvkContext&         context,
                    const Rc<SwvkImage>& color,
                    const Rc<SwvkImage>& depth,
                    const DlaaViewArgs&  args) const {
  m_pass.run(
    context, color, dakt::span(&depth, 1U), dakt::as_bytes(dakt::span(&args, 1U)));
}

DAKTLIB_END_NAMESPACE_SWVK
