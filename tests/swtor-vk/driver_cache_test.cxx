/// @file driver_cache_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the file of the pipeline cache of the driver on a fake driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/driver_cache.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::pipeline;

using Bytes    = dakt::vector<dakt::byte>;

/// @brief What a driver puts in front of its data
struct Header {
    uint32t                           size    = sizeof(Header);
    uint32t                           version = VK_PIPELINE_CACHE_HEADER_VERSION_ONE;
    uint32t                           vendor  = 0U;
    uint32t                           device  = 0U;
    dakt::array<uint8t, VK_UUID_SIZE> uuid    = {};
};

/// @returns Data that the driver of @p device could have made
auto makeData(const SwvkDevice& device, usize size) -> Bytes {
  const VkPhysicalDeviceProperties& properties = device.properties().core.properties;

  Header                            header;
  header.vendor    = properties.vendorID;
  header.device    = properties.deviceID;
  header.uuid      = dakt::to_array(properties.pipelineCacheUUID);

  const auto Start = dakt::as_bytes(dakt::span(&header, 1U));
  Bytes      result(Start.begin(), Start.end());
  result.resize(Start.size() + size, dakt::byte{1U});
  return result;
}

void setData(const Bytes& data) {
  const dakt::scoped_lock Lock(fake::state().mutex);
  fake::state().cacheData = data;
}

auto readFile(const dakt::string& path) -> dakt::vector<char> {
  dakt::ifstream file(path, dakt::ios_base::binary);
  return {dakt::istreambuf_iterator<char>(file), dakt::istreambuf_iterator<char>()};
}

void writeFile(const dakt::string& path, dakt::span<const char> data) {
  dakt::ofstream file(path, dakt::ios_base::binary | dakt::ios_base::trunc);
  file.write(data.data(), static_cast<dakt::streamsize>(data.size()));
}

/// @returns What the driver gets when the file is opened
auto load(const Rc<SwvkDevice>& device, const dakt::string& path) -> Bytes {
  const SwvkDriverCache Cache(device.ptr(), path);
  return fake::state().cacheData;
}

void checkFile(test::Checker& checker, const Rc<SwvkDevice>& device, const dakt::string& path) {
  constexpr usize kSize = 100U;
  const Bytes     Data  = makeData(*device, kSize);

  {
    SwvkDriverCache cache(device.ptr(), path);
    checker.check(cache.handle() != VK_NULL_HANDLE && fake::state().cacheData.empty(),
                  "an empty cache without a file");
    checker.check(cache.save() && !dakt::filesystem::exists(path), "nothing to write");

    setData(Data);
    checker.check(cache.save() && dakt::filesystem::exists(path), "the file is written");

    // Nothing is new, so the file stays away
    dakt::filesystem::remove(path);
    checker.check(cache.save() && !dakt::filesystem::exists(path), "only written when it grows");

    setData(makeData(*device, kSize + 1U));
    checker.check(cache.save() && dakt::filesystem::exists(path), "written again");
  }

  checker.check(load(device, path) == makeData(*device, kSize + 1U), "the driver gets it back");
  checker.check(fake::state().cachesCreated == fake::state().cachesDestroyed, "nothing is left");

  const dakt::vector<char> Good     = readFile(path);
  bool                     rejected = true;

  for (usize i = 0U; i < Good.size(); i++) {
    constexpr char     kBits = 0x55;
    dakt::vector<char> data  = Good;
    data[i]                  = static_cast<char>(data[i] ^ kBits);
    writeFile(path, data);
    rejected = rejected && load(device, path).empty();

    writeFile(path, dakt::span(Good).first(i));
    rejected = rejected && load(device, path).empty();
  }

  checker.check(rejected, "the driver never gets damaged data");
}

/// The file is intact, but another driver has made it
void checkForeign(test::Checker& checker, const Rc<SwvkDevice>& device, const dakt::string& path) {
  // Offsets of the version, the vendor, the device and the end of the UUID
  for (const usize Offset : {offsetof(Header, version),
                             offsetof(Header, vendor),
                             offsetof(Header, device),
                             sizeof(Header) - 1U}) {
    dakt::filesystem::remove(path);
    SwvkDriverCache cache(device.ptr(), path);

    Bytes           data = makeData(*device, 1U);
    data[Offset]         = ~data[Offset];
    setData(data);
    checker.check(cache.save() && load(device, path).empty(), "data of another driver");
  }
}

/// The file has the version of the driver, since not every driver changes its UUID
void checkVersions(test::Checker& checker, const Rc<SwvkDevice>& device, const dakt::string& path) {
  constexpr usize kFormatOffset = 4U;
  constexpr usize kDriverOffset = 8U;

  dakt::filesystem::remove(path);

  {
    SwvkDriverCache cache(device.ptr(), path);
    setData(makeData(*device, 1U));
    checker.check(cache.save(), "save");
  }

  const dakt::vector<char> Good = readFile(path);
  checker.check(load(device, path) == makeData(*device, 1U), "the same driver");

  for (const usize Offset : {kFormatOffset, kDriverOffset}) {
    dakt::vector<char> data  = Good;
    data[Offset]            += 1;
    writeFile(path, data);

    SwvkDriverCache cache(device.ptr(), path);
    checker.check(cache.handle() != VK_NULL_HANDLE && fake::state().cacheData.empty(),
                  "another version starts with an empty cache");

    // Even if that is smaller than the old file
    setData(makeData(*device, 0U));
    checker.check(cache.save() && load(device, path) == makeData(*device, 0U), "and replaces it");
  }
}

/// What the driver has not taken of the file must not keep new pipelines from being stored
void checkDropped(test::Checker& checker, const Rc<SwvkDevice>& device, const dakt::string& path) {
  constexpr usize kSize = 100U;
  dakt::filesystem::remove(path);

  {
    SwvkDriverCache cache(device.ptr(), path);
    setData(makeData(*device, kSize));
    checker.check(cache.save(), "save");
  }

  SwvkDriverCache cache(device.ptr(), path);
  setData(makeData(*device, 1U));
  checker.check(cache.save() && load(device, path) == makeData(*device, 1U),
                "a smaller cache is stored as well");
}

/// Data of pipelines that are not used anymore does not add up without end
void checkSizeLimit(test::Checker&        checker,
                    const Rc<SwvkDevice>& device,
                    const dakt::string&   path) {
  constexpr usize kSize = 100U;
  dakt::filesystem::remove(path);

  SwvkDriverCache cache(device.ptr(), path, sizeof(Header) + kSize);
  setData(makeData(*device, kSize));
  checker.check(cache.save() && dakt::filesystem::exists(path), "as large as allowed");

  {
    const SwvkDriverCache Next(device.ptr(), path, sizeof(Header) + kSize);
    checker.check(fake::state().cacheData == makeData(*device, kSize), "and read again");
  }

  setData(makeData(*device, kSize + 1U));
  checker.check(cache.save() && !dakt::filesystem::exists(path), "the next session starts again");
  checker.check(cache.save() && !dakt::filesystem::exists(path), "this one stores nothing more");
}

/// A process that ended while it wrote leaves a file behind
void checkLeftovers(test::Checker&        checker,
                    const Rc<SwvkDevice>& device,
                    const dakt::string&   path) {
  const dakt::string Leftover = path + ".1-0.tmp";
  writeFile(Leftover, dakt::array{'x'});
  dakt::filesystem::last_write_time(
    Leftover, dakt::filesystem::file_time_type::clock::now() - dakt::chrono::hours(2));
  static_cast<void>(load(device, path));
  checker.check(!dakt::filesystem::exists(Leftover), "it is deleted");
}

/// When the file is written, without a clock
void checkSchedule(test::Checker& checker) {
  using Schedule = SwvkDriverCacheSchedule;
  using dakt::chrono::seconds;

  constexpr Schedule::Time kStart  = Schedule::Time(seconds(1000));
  constexpr Schedule::Time kSlow   = kStart + seconds(100);
  constexpr Schedule::Time kFailed = kStart + seconds(200);
  constexpr auto           kBatch  = Schedule::kBatchSize;

  Schedule                 schedule;
  checker.check(!schedule.nextWrite(), "nothing to write");

  // A few pipelines
  checker.check(schedule.add(kStart) && !schedule.add(kStart + seconds(1)), "the first one counts");
  checker.check(schedule.nextWrite() == kStart + Schedule::kMaxDelay, "a few can wait");

  // Many
  bool changed = false;

  for (uint32t i = 2U; i < kBatch; i++) {
    checker.check(!changed, "only the last one of a batch changes the time");
    changed = schedule.add(kStart + seconds(2));
  }

  checker.check(changed && *schedule.nextWrite() <= kStart + seconds(2), "a batch is written now");

  // What comes during a write belongs to the next one
  schedule.begin(kStart + seconds(3));
  checker.check(!schedule.nextWrite(), "everything is being written");
  static_cast<void>(schedule.add(kStart + seconds(3)));
  schedule.end(kStart + seconds(3), true);
  checker.check(schedule.nextWrite() == kStart + seconds(3) + Schedule::kMaxDelay, "one is left");

  for (uint32t i = 1U; i < kBatch; i++) {
    static_cast<void>(schedule.add(kStart + seconds(4)));
  }

  checker.check(schedule.nextWrite() == kStart + seconds(3) + Schedule::kMinInterval,
                "not too soon after the last one");

  // A slow disk, or no processor time
  schedule.begin(kSlow);
  schedule.end(kSlow + seconds(2), true);

  for (uint32t i = 0U; i < kBatch; i++) {
    static_cast<void>(schedule.add(kSlow + seconds(3)));
  }

  checker.check(schedule.nextWrite() == kSlow + seconds(2) + (Schedule::kMinRatio * seconds(2)),
                "writing never takes more than a small part of the time");

  // Try again, but not all the time
  schedule.begin(kFailed);
  schedule.end(kFailed + seconds(1), false);
  checker.check(schedule.nextWrite() == kFailed + seconds(1) + Schedule::kMaxDelay,
                "a write that failed is repeated");
}

void checkErrors(test::Checker& checker, const Rc<SwvkDevice>& device, const dakt::string& path) {
  const uint32t   Before = fake::state().cachesCreated;
  SwvkDriverCache none(device.ptr(), {});
  checker.check(
    none.handle() == VK_NULL_HANDLE && none.save() && fake::state().cachesCreated == Before,
    "no cache without a path");

  SwvkDriverCache missing(device.ptr(), path + "/missing/file");
  setData(makeData(*device, 1U));
  checker.check(!missing.save(), "the folder does not exist");
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  const dakt::filesystem::path Folder =
    dakt::filesystem::current_path() / str::format("driver_cache_test_", ::GetCurrentProcessId());
  dakt::filesystem::create_directories(Folder);

  const Rc<SwvkDevice> Device = fake::makeDevice();
  const dakt::string   Path   = (Folder / "cache").string();

  checkFile(checker, Device, Path);
  checkForeign(checker, Device, Path);
  checkVersions(checker, Device, Path);
  checkDropped(checker, Device, Path);
  checkSizeLimit(checker, Device, Path);
  checkLeftovers(checker, Device, Path);
  checkSchedule(checker);
  checkErrors(checker, Device, Path);

  dakt::error_code error;
  dakt::filesystem::remove_all(Folder, error);
  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
