/// @file format_helpers.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Converts texture data that no Vulkan format can hold with compute shaders
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_FORMAT_HELPERS_HXX
#define SWVK_D3D9_FORMAT_HELPERS_HXX

#include <core/config>

#include <array>

#include <d3d9/format.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Compute pipelines for the formats of @ref D3D9ConversionFormat
///
/// Upstream creates all of them with the device. Here each one is created when the first texture
/// needs it, because this game never does.
class D3D9FormatHelper {

  public:
    explicit D3D9FormatHelper(Rc<SwvkDevice> device) noexcept;

    /// @brief Destroys the pipelines. The GPU must not use them any more.
    ~D3D9FormatHelper();

    D3D9FormatHelper(const D3D9FormatHelper&)                    = delete;
    D3D9FormatHelper(D3D9FormatHelper&&)                         = delete;
    auto operator=(const D3D9FormatHelper&) -> D3D9FormatHelper& = delete;
    auto operator=(D3D9FormatHelper&&) -> D3D9FormatHelper&      = delete;

    /// @brief Creates the pipeline for a format if there is none yet
    ///
    /// Has to be called before a command with @ref convertFormat is recorded, by the thread that
    /// records it. An error on the CS thread would end that thread.
    /// @returns @c false if there is no such conversion, or if the driver fails
    [[nodiscard]] auto prepare(D3D9ConversionFormat format) -> bool;

    /// @brief Records the conversion of one mip level
    /// @param cmdList Command list, outside of a render pass
    /// @param conversionFormat The conversion, for which @ref prepare was called
    /// @param dstImage Destination image, in the layout @c GENERAL and with storage usage
    /// @param dstSubresource Destination subresource
    /// @param srcSlice The data, tightly packed
    void convertFormat(SwvkCommandList&                cmdList,
                       const D3D9ConversionFormatInfo& conversionFormat,
                       const Rc<SwvkImage>&            dstImage,
                       const VkImageSubresourceLayers& dstSubresource,
                       const SwvkBufferSlice&          srcSlice) const;

  private:
    Rc<SwvkDevice>            m_device;

    const SwvkPipelineLayout* m_layout                              = nullptr;

    /// Indexed with @ref D3D9ConversionFormat
    dakt::array<VkPipeline, kD3D9ConversionFormatCount> m_pipelines = {};
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_FORMAT_HELPERS_HXX
