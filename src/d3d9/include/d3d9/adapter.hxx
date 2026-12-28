/// @file adapter.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the frontend reports about a graphics card and its display
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_ADAPTER_HXX
#define SWVK_D3D9_ADAPTER_HXX

#include <core/config>

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/instance.hxx>
#include <vulkan/loader.hxx>
#include <wsi/monitor.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief IDs and names of an adapter, as reported to the application
struct D3D9AdapterIdentity {
    GUID         deviceGuid = {};
    uint32t      vendorId   = 0U;
    uint32t      deviceId   = 0U;
    dakt::string description;
    /// Name of the vendor's driver library
    dakt::string driver;
};

/// @brief Adapter
///
/// Implements the methods of @c IDirect3D9Ex that are about a single adapter. The interface
/// creates one per display, or one per graphics card.
class D3D9Adapter : public RcObject {

  public:
    /// @param instance Instance of the backend
    /// @param adapter Adapter of the backend
    /// @param options Options of the interface. Must outlive the object.
    /// @param isExtended Whether the interface is a D3D9Ex one
    /// @param ordinal Index of the adapter in the interface
    /// @param displayName Device name of the display, empty for the primary one
    D3D9Adapter(const SwvkInstance&        instance,
                Rc<SwvkAdapter>            adapter,
                const D3D9Options& options DAKTLIB_LIFETIMEBOUND,
                bool                       isExtended,
                UINT                       ordinal,
                dakt::string               displayName = {});

    [[nodiscard]] auto getAdapterIdentifier(D3DADAPTER_IDENTIFIER9* identifier) const -> HRESULT;

    [[nodiscard]] static auto checkDeviceType(D3D9Format adapterFormat,
                                              D3D9Format backBufferFormat,
                                              bool       windowed) noexcept -> HRESULT;

    [[nodiscard]] auto        checkDeviceFormat(D3D9Format      adapterFormat,
                                                DWORD           usage,
                                                D3DRESOURCETYPE resourceType,
                                                D3D9Format      checkFormat) const -> HRESULT;

    [[nodiscard]] auto        checkDeviceMultiSampleType(D3D9Format          surfaceFormat,
                                                         D3DMULTISAMPLE_TYPE multiSampleType,
                                                         DWORD* qualityLevels) const -> HRESULT;

    [[nodiscard]] auto checkDepthStencilMatch(D3D9Format renderTargetFormat,
                                              D3D9Format depthStencilFormat) const -> HRESULT;

    [[nodiscard]] static auto checkDeviceFormatConversion(D3D9Format sourceFormat,
                                                          D3D9Format targetFormat) noexcept
      -> HRESULT;

    [[nodiscard]] auto getDeviceCaps(D3DDEVTYPE deviceType, D3DCAPS9* caps) const -> HRESULT;

    /// @returns The monitor of the adapter. If it is not connected anymore, the primary one.
    [[nodiscard]] auto getMonitor() const -> HMONITOR;

    [[nodiscard]] auto getAdapterModeCountEx(const D3DDISPLAYMODEFILTER* filter) -> UINT;

    [[nodiscard]] auto enumAdapterModesEx(const D3DDISPLAYMODEFILTER* filter,
                                          UINT                        index,
                                          D3DDISPLAYMODEEX*           mode) -> HRESULT;

    [[nodiscard]] auto getAdapterDisplayModeEx(D3DDISPLAYMODEEX*   mode,
                                               D3DDISPLAYROTATION* rotation) const -> HRESULT;

    [[nodiscard]] auto getAdapterLuid(LUID* luid) const -> HRESULT;

    /// @returns Adapters with the same graphics card, in the order of their ordinals. Empty
    ///          without adapter groups.
    [[nodiscard]] auto getAdapterGroup() const noexcept -> const dakt::vector<D3D9Adapter*>& {
      return m_adapter_group;
    }

    void setAdapterGroup(dakt::vector<D3D9Adapter*>&& group) noexcept {
      m_adapter_group = dakt::move(group);
    }

    [[nodiscard]] auto getOrdinal() const noexcept -> UINT { return m_ordinal; }

    /// @returns The adapter of the backend
    [[nodiscard]] auto getSwvkAdapter() const noexcept -> const Rc<SwvkAdapter>& {
      return m_adapter;
    }

    /// @returns Vendor ID that is reported to the application
    [[nodiscard]] auto getVendorId() const noexcept -> uint32t { return m_identity.vendorId; }

    [[nodiscard]] auto isExtended() const noexcept -> bool { return m_is_extended; }

    [[nodiscard]] auto getFormatMapping(D3D9Format format) const -> D3D9VkFormatMapping {
      return m_formats.getFormatMapping(format);
    }

    [[nodiscard]] auto getUnsupportedFormatInfo(D3D9Format format) const noexcept
      -> const SwvkFormatInfo* {
      return m_formats.getUnsupportedFormatInfo(format);
    }

  private:
    Rc<SwvkAdapter>        m_adapter;
    const D3D9Options*     m_options;
    SwvkDeviceCapabilities m_capabilities;

    bool                   m_is_extended;
    UINT                   m_ordinal;
    dakt::string           m_display_name;

    // The format table depends on the vendor in the identity
    D3D9AdapterIdentity        m_identity;
    D3D9VkFormatTable          m_formats;

    dakt::vector<D3D9Adapter*> m_adapter_group;

    /// Modes for @c m_mode_cache_format
    dakt::vector<D3DDISPLAYMODEEX> m_modes;
    D3D9Format                     m_mode_cache_format = D3D9Format::kUnknown;

    /// @brief Checks formats that stand for a driver feature and not for a layout in memory
    /// @returns Whether the feature is supported, or nothing if the format is an ordinary one
    [[nodiscard]] auto checkFeatureFormat(DWORD           usage,
                                          D3DRESOURCETYPE resourceType,
                                          D3D9Format      format) const -> dakt::optional<HRESULT>;

    [[nodiscard]] auto checkDeviceVkFormat(VkFormat        format,
                                           DWORD           usage,
                                           D3DRESOURCETYPE resourceType) const -> HRESULT;

    /// @returns Sample counts for render targets and depth buffers of a format
    [[nodiscard]] auto getSampleCounts(D3D9Format format, VkSampleCountFlagBits requested) const
      -> VkSampleCountFlags;

    [[nodiscard]] auto isVendor(SwvkGpuVendor vendor) const noexcept -> bool {
      return m_identity.vendorId == static_cast<uint32t>(vendor);
    }

    /// @brief Lists the display modes for a format, if the list is not the current one
    void cacheModes(D3D9Format format);

    /// @brief Appends the display modes for a format to the list
    /// @param format Format of the display mode
    /// @param applyOptions Whether to leave out modes that the options exclude
    void filterModesByFormat(D3D9Format format, bool applyOptions);
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_ADAPTER_HXX
