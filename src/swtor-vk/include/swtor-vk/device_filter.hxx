/// @file device_filter.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Selects the Vulkan devices the backend may use
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_DEVICE_FILTER_HXX
#define SWVK_SWTOR_VK_DEVICE_FILTER_HXX

#include <core/config>
#include <core/flags>

#include <string>

#include <swtor-vk/adapter.hxx>
#include <swtor-vk/options.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Device filter flags
///
/// The device filter flags specify which device properties are considered when testing
/// adapters. If no flags are set, all devices pass the test.
enum class SwvkDeviceFilterFlag : uint8t {
  kMatchDeviceName = 1U << 0U,
  kSkipCpuDevices  = 1U << 1U,
  kMatchDeviceUuid = 1U << 3U,
};

using SwvkDeviceFilterFlags = dakt::Flags<SwvkDeviceFilterFlag>;

/// @brief Device filter
///
/// Used to select specific Vulkan devices. The device name comes from the environment variable
/// @c SWVK_FILTER_DEVICE_NAME or else from the @c deviceFilter option, the UUID from
/// @c SWVK_FILTER_DEVICE_UUID. Both match as substrings.
class SwvkDeviceFilter {

  public:
    SwvkDeviceFilter(SwvkDeviceFilterFlags flags, const SwvkOptions& options);

    /// @brief Tests an adapter, and logs it and the reason if it is skipped
    /// @returns @c true if the device can be used
    [[nodiscard]] auto testAdapter(SwvkAdapter& adapter) const -> bool;

  private:
    SwvkDeviceFilterFlags m_flags;

    dakt::string          m_match_device_name;
    dakt::string          m_match_device_uuid;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_DEVICE_FILTER_HXX
