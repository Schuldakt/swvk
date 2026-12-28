/// @file driver_cache.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The pipeline cache of the driver, stored in a file of our own
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <cstddef>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <swtor-vk/cache_file.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/driver_cache.hxx>
#include <util/file.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

using cache_file::CacheReader;
using cache_file::CacheWriter;
using cache_file::computeChecksum;

constexpr dakt::array<char, 4> kMagic = {'S', 'W', 'D', 'C'};

/// Has to change with the layout of the header
constexpr uint32t kFormatVersion      = 2U;

/// Magic number, version of the format, version of the driver and checksum
constexpr usize kHeaderSize           = kMagic.size() + (2U * sizeof(uint32t)) + sizeof(uint64t);

} // namespace

auto SwvkDriverCacheSchedule::add(Time now) noexcept -> bool {
  m_count += 1U;

  if (m_count == 1U) {
    m_first = now;
  }

  return m_count == 1U || m_count == kBatchSize;
}

auto SwvkDriverCacheSchedule::nextWrite() const noexcept -> dakt::optional<Time> {
  if (m_count == 0U) {
    return dakt::nullopt;
  }

  return dakt::max(m_count >= kBatchSize ? m_first : m_first + kMaxDelay, m_earliest);
}

void SwvkDriverCacheSchedule::begin(Time now) noexcept {
  m_count    = 0U;
  m_begin    = now;
  m_earliest = now + kMinInterval;
}

void SwvkDriverCacheSchedule::end(Time now, bool isWritten) noexcept {
  if (isWritten) {
    m_earliest = now + dakt::max(kMinInterval, kMinRatio * (now - m_begin));
  } else {
    static_cast<void>(add(now));
    m_earliest = now + kMaxDelay;
  }
}

SwvkDriverCache::SwvkDriverCache(SwvkDevice* device, dakt::string path, usize maxSize)
    : m_device(device)
    , m_path(dakt::move(path))
    , m_max_size(maxSize) {
  if (m_path.empty()) {
    return;
  }

  util::removeTemporaryFiles(m_path);

  if (const dakt::vector<dakt::byte> File = readFile(); !File.empty()) {
    const auto Data = dakt::span(File).subspan(kHeaderSize);
    m_cache         = createCache(Data);
    m_stored_size   = m_cache != VK_NULL_HANDLE ? Data.size() : 0U;
  }

  if (m_cache == VK_NULL_HANDLE) {
    m_cache = createCache({});
  }
}

SwvkDriverCache::~SwvkDriverCache() {
  if (m_cache != VK_NULL_HANDLE) {
    const auto& vkd = m_device->vkd();
    vkd->vkDestroyPipelineCache(vkd->device(), m_cache, nullptr);
  }
}

auto SwvkDriverCache::save() -> bool {
  constexpr uint32t       kKibShift = 10U;

  const dakt::scoped_lock Lock(m_mutex);

  if (m_cache == VK_NULL_HANDLE || m_is_too_large) {
    return true;
  }

  const auto& vkd  = m_device->vkd();
  usize       size = 0U;

  if (vkd->vkGetPipelineCacheData(vkd->device(), m_cache, &size, nullptr) != VK_SUCCESS) {
    return false;
  }

  // The driver only ever adds to the cache. It can be smaller than the file if the driver did not
  // take all of that.
  if (size == m_stored_size) {
    return true;
  }

  if (size > m_max_size) {
    Logger::info("Driver pipeline cache is too large. The next session starts with an empty one.");
    m_is_too_large = true;
    return util::removeFile(m_path);
  }

  dakt::vector<dakt::byte> file(kHeaderSize + size);

  // Other threads may add something in between. The data is valid without it, but incomplete.
  const VkResult Result = vkd->vkGetPipelineCacheData(
    vkd->device(), m_cache, &size, dakt::span(file).subspan(kHeaderSize).data());

  if (Result != VK_SUCCESS && Result != VK_INCOMPLETE) {
    return false;
  }

  file.resize(kHeaderSize + size);

  // Not before this: the driver may lock the cache, which a thread that draws uses as well
  const LowPriorityScope Low;

  CacheWriter            header;
  header.write(kMagic);
  header.write(kFormatVersion);
  header.write(uint32t{m_device->properties().core.properties.driverVersion});
  header.write(computeChecksum(dakt::span(file).subspan(kHeaderSize)));
  dakt::ranges::copy(header.data(), file.begin());

  if (!util::replaceFile(m_path, file)) {
    return false;
  }

  m_stored_size = size;
  Logger::info(str::format("Driver pipeline cache: ", file.size() >> kKibShift, " kB"));
  return true;
}

auto SwvkDriverCache::readFile() const -> dakt::vector<dakt::byte> {
  auto file = util::readFile(m_path, m_max_size + kHeaderSize);

  if (!file) {
    return {};
  }

  CacheReader reader(*file);
  const bool  bMagic        = reader.read<dakt::array<char, kMagic.size()>>() == kMagic;
  const auto  Version       = reader.read<uint32t>();
  const auto  DriverVersion = reader.read<uint32t>();
  const auto  Checksum      = reader.read<uint64t>();
  const auto  Data          = reader.remaining();

  if (!reader.isValid() || !bMagic || Version != kFormatVersion) {
    Logger::info("Driver pipeline cache has another format. Starting with an empty one.");
    return {};
  }

  // Drivers may crash on damaged data
  if (computeChecksum(Data) != Checksum) {
    Logger::warn("Driver pipeline cache is damaged. Starting with an empty one.");
    return {};
  }

  // The UUID in the data should be enough, but not every driver changes it with each version
  if (DriverVersion
      != m_device->properties().core.properties.driverVersion
      || !isCompatible(Data)) {
    Logger::info("Driver pipeline cache is from another driver. Starting with an empty one.");
    return {};
  }

  return dakt::move(*file);
}

auto SwvkDriverCache::createCache(dakt::span<const dakt::byte> data) const -> VkPipelineCache {
  auto info =
    vk::makeStruct<VkPipelineCacheCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO);
  info.initialDataSize   = data.size();
  info.pInitialData      = data.data();

  const auto&     vkd    = m_device->vkd();
  VkPipelineCache Cache  = VK_NULL_HANDLE;
  const VkResult  Result = vkd->vkCreatePipelineCache(vkd->device(), &info, nullptr, &Cache);

  if (Result != VK_SUCCESS) {
    Logger::warn("Failed to create driver pipeline cache");
    return VK_NULL_HANDLE;
  }

  return Cache;
}

auto SwvkDriverCache::isCompatible(dakt::span<const dakt::byte> data) const -> bool {
  const VkPhysicalDeviceProperties& properties = m_device->properties().core.properties;

  // The members of VkPipelineCacheHeaderVersionOne
  CacheReader reader(data);
  static_cast<void>(reader.read<uint32t>());
  const auto Version  = reader.read<uint32t>();
  const auto VendorId = reader.read<uint32t>();
  const auto DeviceId = reader.read<uint32t>();
  const auto Uuid     = reader.read<dakt::array<uint8t, VK_UUID_SIZE>>();

  return reader.isValid()
         && Version
         == VK_PIPELINE_CACHE_HEADER_VERSION_ONE
         && VendorId
         == properties.vendorID
         && DeviceId
         == properties.deviceID
         && dakt::to_array(properties.pipelineCacheUUID)
         == Uuid;
}

DAKTLIB_END_NAMESPACE_SWVK
