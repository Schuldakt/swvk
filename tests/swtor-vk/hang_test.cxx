/// @file hang_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks checkpoints and the hang report on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <source_location>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_hang.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/hang.hxx>
#include <util/env.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns The directory that the log and the fault dump are written to, next to the test
auto outputDirectory() -> dakt::filesystem::path {
  return str::toPath(env::getExePath()).parent_path() / "hang_test_output";
}

/// @brief Removes the output directory at the end of the program
///
/// The logger keeps its file open until it is destroyed. This object is defined before the
/// logger, so it is destroyed after it.
class OutputCleaner {

  public:
    constexpr OutputCleaner() noexcept                     = default;

    OutputCleaner(const OutputCleaner&)                    = delete;
    OutputCleaner(OutputCleaner&&)                         = delete;
    auto operator=(const OutputCleaner&) -> OutputCleaner& = delete;
    auto operator=(OutputCleaner&&) -> OutputCleaner&      = delete;

    ~OutputCleaner() {
      try {
        dakt::filesystem::remove_all(outputDirectory());
      } catch (...) {
        dakt::terminate();
      }
    }
};

const OutputCleaner kOutputCleaner;

} // namespace

Logger Logger::instance(dakt::string_view("test.log"));

namespace {

namespace fake                            = test::fake::memory;
namespace gpu                             = test::fake::hang;

constexpr VkPipelineStageFlagBits kTop    = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
constexpr VkPipelineStageFlagBits kBottom = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;

// Upstream's layout: two links and 120 characters
constexpr usize kCheckpointSize           = 128U;
constexpr usize kInfoOffset               = 8U;
static_assert(sizeof(SwvkCheckpoint) == kCheckpointSize);
static_assert(offsetof(SwvkCheckpoint, next) == sizeof(int32t));
static_assert(offsetof(SwvkCheckpoint, info) == kInfoOffset);
static_assert(dakt::is_trivially_copyable_v<SwvkCheckpoint>);
constexpr usize kUpstreamCheckpoints = 262'144U;
static_assert(SwvkCheckpointBuffer::kNumCheckpoints == kUpstreamCheckpoints);
static_assert(!dakt::is_copy_constructible_v<SwvkCheckpointBuffer>);

/// Which hang debugging extensions the fake device has
enum class Extension : uint8t {
  kNone,
  kNvidia,
  kAmd,
  kFault,
  kFaultBinary,
};

/// @brief Reads what was logged since the last call
auto takeLog() -> dakt::string {
  static dakt::streamoff position = 0;

  dakt::ifstream file(outputDirectory() / (env::getExeBaseName() + "_test.log"), dakt::ios::binary);
  file.seekg(position);

  dakt::ostringstream text;
  dakt::string        line;

  while (dakt::getline(file, line)) {
    position += static_cast<dakt::streamoff>(line.size() + 1U);

    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }

    text << line << '\n';
  }

  return text.str();
}

auto makeDevice(Extension extension) -> test::fake::Device {
  constexpr VkDeviceSize kLocalHeap = 256U * fake::kMib;
  constexpr VkDeviceSize kHostHeap  = 128U * fake::kMib;

  test::fake::Device     device;
  device.heaps = {
   {.size = kLocalHeap, .flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT},
   { .size = kHostHeap,                              .flags = 0U},
  };

  switch (extension) {
    case Extension::kNone: break;

    case Extension::kNvidia:
      device.extensions.emplace_back(VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME);
      break;

    case Extension::kAmd:
      device.extensions.emplace_back(VK_AMD_BUFFER_MARKER_EXTENSION_NAME);
      break;

    case Extension::kFault:
    case Extension::kFaultBinary:
      device.extensions.emplace_back(VK_KHR_DEVICE_FAULT_EXTENSION_NAME);
      device.adjustFeatures = [](VkPhysicalDeviceFeatures2& features) -> void {
        if (auto* pFault = test::fake::findStruct<VkPhysicalDeviceFaultFeaturesKHR>(
              features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_KHR);
            pFault != nullptr) {
          pFault->deviceFault             = VK_TRUE;
          pFault->deviceFaultVendorBinary = gpu::state().vendorBinary.empty() ? VK_FALSE : VK_TRUE;
        }
      };
      break;
  }

  return device;
}

/// @brief A device on the fake driver with a checkpoint buffer
class Setup {

  public:
    /// @param extension Extension that the device supports
    /// @param debug Value of the environment variable that enables hang debugging
    explicit Setup(Extension extension, const char* debug = "hang")
        : m_device(createDevice(extension, debug))
        , m_checkpoints(m_device.ptr()) {
      // Drop what the instance and the device log
      takeLog();
    }

    [[nodiscard]] auto device() const noexcept -> const SwvkDevice& { return *m_device; }

    [[nodiscard]] auto checkpoints() noexcept -> SwvkCheckpointBuffer& { return m_checkpoints; }

    /// @returns What the hang report adds to the log
    [[nodiscard]] auto report() -> dakt::string {
      m_checkpoints.printHangInfo();
      return takeLog();
    }

  private:
    Rc<SwvkDevice>       m_device;
    SwvkCheckpointBuffer m_checkpoints;

    static auto          createDevice(Extension extension, const char* debug) -> Rc<SwvkDevice> {
      ::SetEnvironmentVariableA("SWVK_DEBUG", debug);

      fake::state() = {};
      return fake::createDevice(makeDevice(extension));
    }
};

/// @brief Checks that a @ref Setup that is gone left nothing behind, and starts over
void finish(test::Checker& checker) {
  checker.check(fake::state().empty(), "every fake object is destroyed");
  checker.check(fake::state().errors == 0U, "Vulkan is used correctly");
  gpu::state() = {};
}

/// @brief Compares a report, and prints it if it is wrong
void checkText(test::Checker&               checker,
               const dakt::string&          actual,
               dakt::string_view            expected,
               const dakt::source_location& where = dakt::source_location::current()) {
  checker.check(actual == expected, "report:\n" + actual, where);
}

/// @returns A handle that stands for command buffer or queue number @p index
template <typename Handle> auto makeHandle(usize index) -> Handle {
  static dakt::array<int, 4> objects = {};
  return static_cast<Handle>(static_cast<void*>(&objects[index]));
}

auto makeQueue(usize index, uint32t family, uint32t queueIndex) -> SwvkDeviceQueue {
  SwvkDeviceQueue queue;
  queue.queueHandle = makeHandle<VkQueue>(index);
  queue.queueFamily = family;
  queue.queueIndex  = queueIndex;
  return queue;
}

auto isMarker(const gpu::Command&     command,
              VkCommandBuffer         cmd,
              VkPipelineStageFlagBits stage,
              int32t                  value) -> bool {
  return command.cmd == cmd && command.stage == stage && dakt::cmp_equal(command.value, value);
}

void checkAmd(test::Checker& checker) {
  auto* const pCmd     = makeHandle<VkCommandBuffer>(0U);
  auto* const pOther   = makeHandle<VkCommandBuffer>(1U);
  const auto  Graphics = makeQueue(0U, 0U, 0U);
  const auto  Transfer = makeQueue(1U, 2U, 1U);

  {
    Setup setup(Extension::kAmd);
    auto& checkpoints = setup.checkpoints();
    checker.check(setup.device().features().amdBufferMarker == VK_TRUE, "AMD markers are used");

    const auto&  Commands = gpu::state().commands;

    const int32t First    = checkpoints.addCheckpoint(Graphics, pCmd, -1, "vkCmdDraw(3)");
    checker.check(First == 0 && Commands.size() == 1U, "the first command has no predecessor");
    checker.check(isMarker(Commands[0], pCmd, kTop, 0), "start of the first command");

    const int32t Copy = checkpoints.addCheckpoint(Transfer, pOther, -1, "vkCmdCopyBuffer");
    checker.check(Copy == 1 && isMarker(Commands[1], pOther, kTop, 1), "start of a copy");

    const int32t Second =
      checkpoints.addCheckpoint(Graphics, pCmd, First, "vkCmdDispatch(1, 1, 1)");
    checker.check(Second == 2 && Commands.size() == 4U, "both markers are written");
    checker.check(isMarker(Commands[2], pCmd, kBottom, First), "end of the previous command");
    checker.check(isMarker(Commands[3], pCmd, kTop, Second), "start of the next command");

    const int32t Third = checkpoints.addCheckpoint(Graphics, pCmd, Second, "vkCmdDraw(6)");
    const usize  Count = Commands.size();
    checkpoints.endCommandBuffer(Graphics, pCmd, Third);
    checker.check(Commands.size() == Count + 1U && isMarker(Commands.back(), pCmd, kBottom, Third),
                  "end of the last command");

    checkpoints.endCommandBuffer(Graphics, pCmd, -1);
    checker.check(Commands.size() == Count + 1U, "an empty command buffer writes nothing");

    // Two markers of four bytes per queue, all in one buffer
    const VkDeviceSize Base = Commands[0].offset;
    checker.check(Commands[1].offset
                    == Base
                    + sizeof(uint64t)
                    && Commands[2].offset
                    == Base
                    + sizeof(uint32t)
                    && Commands[3].offset
                    == Base,
                  "marker offsets");
    checker.check(Commands[1].buffer == Commands[0].buffer, "queues share the buffer");

    // The rest of the 32 queues is initialized as well
    constexpr usize               kMarkers = 64U;
    dakt::array<int32t, kMarkers> markers  = {};
    const void*                   pMarkers = gpu::markerAddress(Commands[0]);
    checker.check(pMarkers != nullptr, "the marker buffer is mapped");
    dakt::memcpy(markers.data(), pMarkers, sizeof(markers));
    bool cleared = true;
    for (const int32t Marker : markers) {
      cleared &= Marker == -1;
    }
    checker.check(cleared, "markers start out as -1");

    // The first command finishes, and the second and third one start
    gpu::execute(Commands[0]);
    gpu::execute(Commands[2]);
    gpu::execute(Commands[3]);
    gpu::execute(Commands[Count - 1U]);
    // The copy is done, and its queue is idle
    checkpoints.endCommandBuffer(Transfer, pOther, Copy);
    gpu::execute(Commands[1]);
    gpu::execute(Commands.back());

    checkText(checker,
              setup.report(),
              "error: SWVK: Hang detected:\n"
              "error: Queue family 0, index 0\n"
              "error: Last command completed: 0\n"
              "error: Last command started:   3\n"
              "error:      0: vkCmdDraw(3)\n"
              "error: !!! Potential hang region BEGIN !!!\n"
              "error:      2: vkCmdDispatch(1, 1, 1)\n"
              "error:      3: vkCmdDraw(6)\n"
              "error: !!! Potential hang region END !!!\n");

    checkText(checker, setup.report(), "");
  }

  finish(checker);

  {
    // The hang is in the second command buffer of another queue than the first
    Setup        setup(Extension::kAmd);
    auto&        checkpoints = setup.checkpoints();

    const int32t First       = checkpoints.addCheckpoint(Transfer, pCmd, -1, "a");
    const int32t Second      = checkpoints.addCheckpoint(Transfer, pCmd, First, "b");
    checkpoints.endCommandBuffer(Transfer, pCmd, Second);
    const int32t Third  = checkpoints.addCheckpoint(Transfer, pOther, -1, "c");
    const int32t Fourth = checkpoints.addCheckpoint(Transfer, pOther, Third, "d");

    // Everything up to the start of the third command
    for (const gpu::Command& command : gpu::state().commands) {
      gpu::execute(command);

      if (command.stage == kTop && dakt::cmp_equal(command.value, Third)) {
        break;
      }
    }

    checker.check(Fourth == 3, "the last command is not started");
    checkText(checker,
              setup.report(),
              "error: SWVK: Hang detected:\n"
              "error: Queue family 2, index 1\n"
              "error: Last command completed: 1\n"
              "error: Last command started:   2\n"
              "error:      0: a\n"
              "error:      1: b\n"
              "error: !!! Potential hang region BEGIN !!!\n"
              "error: ...\n"
              "error:      2: c\n"
              "error: !!! Potential hang region END !!!\n"
              "error:      3: d\n");
  }

  finish(checker);
}

void checkNvidia(test::Checker& checker) {
  auto* const pCmd     = makeHandle<VkCommandBuffer>(0U);
  const auto  Graphics = makeQueue(0U, 0U, 0U);
  const auto  Transfer = makeQueue(1U, 1U, 0U);

  {
    Setup        setup(Extension::kNvidia);
    auto&        checkpoints = setup.checkpoints();
    const auto&  Commands    = gpu::state().commands;

    const int32t First       = checkpoints.addCheckpoint(Graphics, pCmd, -1, "a");
    const int32t Second      = checkpoints.addCheckpoint(Graphics, pCmd, First, "b");
    checkpoints.endCommandBuffer(Graphics, pCmd, Second);
    checkpoints.endCommandBuffer(Transfer, pCmd, -1);

    checker.check(Commands.size()
                    == 3U
                    && Commands[0].checkpoint
                    == ~uintptrt{0U}
                    && Commands[1].checkpoint
                    == 0U
                    && Commands[2].checkpoint
                    == 1U,
                  "each checkpoint marks the end of the previous command");
    checker.check(fake::state().buffers.empty(), "no marker buffer is needed");

    // Stages other than the two ends of the pipe do not count
    constexpr int32t kIgnored = 7;

    // The transfer queue only ended an empty command buffer, so it is not known
    gpu::state().checkpoints  = {
     {.queue = Graphics.queueHandle,                           .stage = kTop,        .marker = 0},
     {.queue = Graphics.queueHandle, .stage = VK_PIPELINE_STAGE_TRANSFER_BIT, .marker = kIgnored},
     {.queue = Graphics.queueHandle,                        .stage = kBottom,       .marker = -1},
     {.queue = Transfer.queueHandle,                           .stage = kTop,        .marker = 1},
    };

    checkText(checker,
              setup.report(),
              "error: SWVK: Hang detected:\n"
              "error: Queue family 0, index 0\n"
              "error: Last command completed: -1\n"
              "error: Last command started:   0\n"
              "error: ...\n"
              "error:      0: a\n"
              "error: !!! Potential hang region END !!!\n"
              "error:      1: b\n");
  }

  finish(checker);

  {
    Setup        setup(Extension::kNvidia);
    const int32t Only = setup.checkpoints().addCheckpoint(Graphics, pCmd, -1, "a");
    setup.checkpoints().endCommandBuffer(Graphics, pCmd, Only);

    gpu::state().checkpoints = {
     {.queue = Graphics.queueHandle,    .stage = kTop, .marker = 0},
     {.queue = Graphics.queueHandle, .stage = kBottom, .marker = 0},
    };
    checkText(checker, setup.report(), "error: SWVK: Hang detected:\n");
  }

  finish(checker);
}

/// @brief Checks what happens when the ring buffer wraps around, and long texts
void checkRing(test::Checker& checker) {
  constexpr int32t kLast     = static_cast<int32t>(SwvkCheckpointBuffer::kNumCheckpoints) - 1;
  constexpr usize  kLongText = 200U;
  constexpr usize  kKeptText = 119U;

  auto* const      pCmd      = makeHandle<VkCommandBuffer>(0U);
  auto* const      pOther    = makeHandle<VkCommandBuffer>(1U);
  const auto       Graphics  = makeQueue(0U, 0U, 0U);

  {
    Setup  setup(Extension::kNvidia);
    auto&  checkpoints = setup.checkpoints();

    int32t oldest      = -1;
    for (const char* szText : {"a", "b", "c", "d"}) {
      oldest = checkpoints.addCheckpoint(Graphics, pCmd, oldest, szText);
    }

    bool ordered = true;
    for (int32t i = oldest + 1; i < kLast; i++) {
      ordered &= checkpoints.addCheckpoint(Graphics, pOther, -1, "filler") == i;
    }
    checker.check(ordered, "indices count up");

    // This command buffer continues at the start of the ring, over the first two commands
    const int32t Before = checkpoints.addCheckpoint(Graphics, pOther, -1, "before");
    const int32t After =
      checkpoints.addCheckpoint(Graphics, pOther, Before, dakt::string(kLongText, 'x'));
    const int32t End = checkpoints.addCheckpoint(Graphics, pOther, After, "end");
    checker.check(Before == kLast && After == 0 && End == 1, "the ring wraps around");
    checkpoints.endCommandBuffer(Graphics, pOther, End);

    gpu::state().checkpoints = {
     {.queue = Graphics.queueHandle,    .stage = kTop, .marker = End},
     {.queue = Graphics.queueHandle, .stage = kBottom,   .marker = 3},
    };

    checkText(checker,
              setup.report(),
              "error: SWVK: Hang detected:\n"
              "error: Queue family 0, index 0\n"
              "error: Last command completed: 3\n"
              "error: Last command started:   1\n"
              "error:      2: c\n"
              "error:      3: d\n"
              "error: !!! Potential hang region BEGIN !!!\n"
              "error: ...\n"
              "error: 262143: before\n"
              "error:      0: "
                + dakt::string(kKeptText, 'x')
                + "\n"
                  "error:      1: end\n"
                  "error: !!! Potential hang region END !!!\n");
  }

  finish(checker);
}

auto makeFault(uint64t group, VkDeviceFaultFlagsKHR flags, dakt::string_view text)
  -> VkDeviceFaultInfoKHR {
  auto fault    = vk::makeStruct<VkDeviceFaultInfoKHR>(VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_KHR);
  fault.groupId = group;
  fault.flags   = flags;
  str::strlcpy(dakt::span(fault.description), text);
  return fault;
}

void checkFaults(test::Checker& checker) {
  constexpr dakt::string_view kNoLocation = "error: Cannot determine hang location.\n";
  constexpr VkDeviceAddress   kAddress    = 0x1'2345'6789U;
  constexpr VkDeviceSize      kPageSize   = 0x1000U;
  constexpr uint64t           kFaultCode  = 0xABCU;
  constexpr uint64t           kFaultData  = 0x1FU;
  constexpr uint64t           kGroup      = 12U;

  {
    auto address             = makeFault(kGroup,
                                         VK_DEVICE_FAULT_FLAG_MEMORY_ADDRESS_KHR
                                           | VK_DEVICE_FAULT_FLAG_INSTRUCTION_ADDRESS_KHR,
                                         "Page fault");
    address.faultAddressInfo = {
     .addressType      = VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_KHR,
     .reportedAddress  = kAddress,
     .addressPrecision = kPageSize,
    };
    address.instructionAddressInfo = {
     .addressType      = VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_KHR,
     .reportedAddress  = kAddress,
     .addressPrecision = 1U,
    };

    auto vendor = makeFault(kGroup, VK_DEVICE_FAULT_FLAG_VENDOR_KHR, "Vendor fault");
    vendor.vendorInfo.vendorFaultCode = kFaultCode;
    vendor.vendorInfo.vendorFaultData = kFaultData;
    str::strlcpy(dakt::span(vendor.vendorInfo.description), "Shader engine");

    gpu::state().faults = {
     address, vendor, makeFault(0U, VK_DEVICE_FAULT_FLAG_DEVICE_LOST_KHR, "Lost")};

    Setup setup(Extension::kFault);
    checkText(checker,
              setup.report(),
              "error: SWVK: Hang detected:\n"
              "error: Device fault 12:\n"
              "error: Page fault\n"
              "error: - Memory address: 0x123456000 - 0x123456fff (type 2)\n"
              "error:   Not in a chunk of memory\n"
              "error: - Instruction address: 0x123456789 (type 6)\n"
              "error: Vendor fault\n"
              "error: - Error code: 0xabc (0x1f)\n"
              "error: - Error info: Shader engine\n"
              "error: Device fault 0:\n"
              "error: Lost\n"
                + dakt::string(kNoLocation));
  }

  finish(checker);

  {
    Setup setup(Extension::kFault);
    checkText(checker,
              setup.report(),
              "error: SWVK: Hang detected:\n"
              "error: The driver reports no fault.\n"
                + dakt::string(kNoLocation));
  }

  finish(checker);

  for (const bool bFailCount : {true, false}) {
    gpu::state().faults = {makeFault(0U, 0U, "Lost")};
    (bFailCount ? gpu::state().faultCountResult : gpu::state().faultDataResult) =
      VK_ERROR_DEVICE_LOST;

    Setup setup(Extension::kFault);
    checkText(checker,
              setup.report(),
              "error: SWVK: Hang detected:\n"
              "error: Failed to get device faults: VK_ERROR_DEVICE_LOST\n"
                + dakt::string(kNoLocation));
    gpu::state() = {};
  }

  finish(checker);
}

/// @returns The contents of a file
auto readFile(const dakt::filesystem::path& path) -> dakt::string {
  dakt::ifstream file(path, dakt::ios::binary);
  return {dakt::istreambuf_iterator<char>(file), dakt::istreambuf_iterator<char>()};
}

void checkFaultBinary(test::Checker& checker) {
  constexpr dakt::string_view kHeader   = "error: SWVK: Hang detected:\n"
                                          "error: The driver reports no fault.\n"
                                          "error: Cannot determine hang location.\n";
  constexpr usize             kLarge    = 1'000U;
  constexpr usize             kSmall    = 10U;

  const dakt::string          Directory = env::getEnvVar("SWVK_LOG_PATH");
  const dakt::string          File      = env::getExeBaseName() + "_device_fault.bin";

  // The second dump is smaller and replaces the first one
  for (const usize Size : {kLarge, kSmall}) {
    gpu::state().vendorBinary.assign(Size, static_cast<dakt::byte>('B'));

    Setup setup(Extension::kFaultBinary);
    checkText(checker,
              setup.report(),
              str::format(
                kHeader, "error: Dumped device fault debug info to ", Directory, "/", File, "\n"));
    checker.check(readFile(outputDirectory() / File) == dakt::string(Size, 'B'),
                  "contents of the dump");
  }

  finish(checker);

  {
    gpu::state().vendorBinary.resize(kSmall);
    const dakt::string Missing = Directory + "/missing/";
    ::SetEnvironmentVariableA("SWVK_LOG_PATH", Missing.c_str());

    Setup setup(Extension::kFaultBinary);
    checkText(
      checker, setup.report(), str::format(kHeader, "error: Failed to open ", Missing, File, "\n"));
    ::SetEnvironmentVariableA("SWVK_LOG_PATH", Directory.c_str());
  }

  finish(checker);

  // Without a directory from the user, nothing is written
  for (const char* const szValue : {"", "none"}) {
    dakt::filesystem::remove(outputDirectory() / File);
    gpu::state().vendorBinary.resize(kSmall);
    ::SetEnvironmentVariableA("SWVK_LOG_PATH", szValue);

    Setup setup(Extension::kFaultBinary);
    checkText(
      checker,
      setup.report(),
      str::format(kHeader,
                  "error: Device fault debug info is not written: SWVK_LOG_PATH is not set\n"));
    checker.check(!dakt::filesystem::exists(outputDirectory() / File)
                    && !dakt::filesystem::exists(dakt::filesystem::path(File)),
                  "no dump without a directory");
    ::SetEnvironmentVariableA("SWVK_LOG_PATH", Directory.c_str());
  }

  finish(checker);

  for (const bool bFailSize : {true, false}) {
    gpu::state().vendorBinary.resize(kSmall);
    (bFailSize ? gpu::state().debugSizeResult : gpu::state().debugDataResult) = VK_INCOMPLETE;

    Setup setup(Extension::kFaultBinary);
    checkText(
      checker,
      setup.report(),
      str::format(kHeader, "error: Failed to get device fault debug info: VK_INCOMPLETE\n"));
    gpu::state() = {};
  }

  finish(checker);

  {
    // The feature is there, but the driver has no data
    gpu::state().vendorBinary.resize(kSmall);
    Setup setup(Extension::kFaultBinary);
    gpu::state().vendorBinary.clear();
    checkText(checker, setup.report(), str::format(kHeader, "error: No vendor binary present.\n"));
  }

  finish(checker);
}

/// @brief Checks a device that has no extension for this, and one without hang debugging
void checkUnsupported(test::Checker& checker) {
  auto* const pCmd     = makeHandle<VkCommandBuffer>(0U);
  const auto  Graphics = makeQueue(0U, 0U, 0U);

  {
    Setup        setup(Extension::kNone);
    const int32t First = setup.checkpoints().addCheckpoint(Graphics, pCmd, -1, "a");
    setup.checkpoints().endCommandBuffer(Graphics, pCmd, First);

    checker.check(First == 0 && gpu::state().commands.empty(), "nothing is recorded");
    checkText(checker,
              setup.report(),
              "error: SWVK: Hang detected:\n"
              "error: Cannot determine hang location.\n");
  }

  finish(checker);

  {
    Setup setup(Extension::kAmd, "");
    checker.check(setup.device().features().amdBufferMarker == VK_FALSE,
                  "the extensions are only used for hang debugging");

    bool thrown = false;
    try {
      static_cast<void>(setup.checkpoints().addCheckpoint(Graphics, pCmd, -1, "a"));
    } catch (const dakt::exception&) {
      thrown = true;
    }
    checker.check(thrown, "there are no entries without hang debugging");
  }

  finish(checker);
}

auto run() -> int {
  test::Checker      checker;

  const dakt::string Directory = str::fromWs(outputDirectory().generic_wstring());
  dakt::filesystem::remove_all(outputDirectory());
  checker.check(env::createDirectory(Directory), "the output directory is created");
  ::SetEnvironmentVariableA("SWVK_LOG_PATH", Directory.c_str());

  fake::install();
  gpu::install();

  checkAmd(checker);
  checkNvidia(checker);
  checkRing(checker);
  checkFaults(checker);
  checkFaultBinary(checker);
  checkUnsupported(checker);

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
