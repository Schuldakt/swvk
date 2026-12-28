/// @file device_filter.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Selects the Vulkan devices the backend may use
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>

#include <log/log.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device_filter.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/options.hxx>
#include <util/env.hxx>
#include <util/string.hxx>
#include <util/version.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns The UUID as 32 lower-case hexadecimal digits
auto convertUuid(dakt::span<const uint8t> uuid) -> dakt::string {
  dakt::string result;

  for (const uint8t Byte : uuid) {
    dakt::format_to(dakt::back_inserter(result), "{:02x}", Byte);
  }

  return result;
}

} // namespace

SwvkDeviceFilter::SwvkDeviceFilter(SwvkDeviceFilterFlags flags, const SwvkOptions& options)
    : m_flags(flags)
    , m_match_device_name(env::getEnvVar("SWVK_FILTER_DEVICE_NAME"))
    , m_match_device_uuid(env::getEnvVar("SWVK_FILTER_DEVICE_UUID")) {
  if (m_match_device_name.empty()) {
    m_match_device_name = options.deviceFilter;
  }

  if (!m_match_device_name.empty()) {
    m_flags.set(SwvkDeviceFilterFlag::kMatchDeviceName);
  }

  if (!m_match_device_uuid.empty()) {
    m_flags.set(SwvkDeviceFilterFlag::kMatchDeviceUuid);
  }

  if (m_flags.any(SwvkDeviceFilterFlag::kMatchDeviceName, SwvkDeviceFilterFlag::kMatchDeviceUuid)) {
    m_flags.clr(SwvkDeviceFilterFlag::kSkipCpuDevices);
  }
}

auto SwvkDeviceFilter::testAdapter(SwvkAdapter& adapter) const -> bool {
  const SwvkAdapterInfo& info = adapter.info();
  const Version          DriverVersion =
    SwvkDeviceCapabilities::decodeDriverVersion(info.driverId, info.driverVersion);

  Logger::info(str::format(
    "Found device: ", info.deviceName, " (", info.driverName, " ", DriverVersion.toString(), ")"));

  if (const auto Error = adapter.checkCompatibility()) {
    Logger::info(str::format("  Skipping: ", *Error));
    return false;
  }

  if (m_flags.test(SwvkDeviceFilterFlag::kMatchDeviceName)
      && !info.deviceName.contains(m_match_device_name)) {
    Logger::info("  Skipping: Device filter");
    return false;
  }

  if (m_flags.test(SwvkDeviceFilterFlag::kMatchDeviceUuid)
      && !convertUuid(info.deviceUuid).contains(m_match_device_uuid)) {
    Logger::info("  Skipping: UUID filter");
    return false;
  }

  if (m_flags.test(SwvkDeviceFilterFlag::kSkipCpuDevices)
      && info.deviceType
      == VK_PHYSICAL_DEVICE_TYPE_CPU) {
    Logger::info("  Skipping: Software driver");
    return false;
  }

  return true;
}

DAKTLIB_END_NAMESPACE_SWVK
