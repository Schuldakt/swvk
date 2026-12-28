/// @file context_transfer_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks buffer copies that the context moves ahead of other commands, with and without
///        memory for it
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <map>
#include <numeric>
#include <regex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/memory.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake                            = test::fake::cmd;

using Words                               = dakt::vector<uint32t>;

constexpr uint32t               kWordSize = sizeof(uint32t);
constexpr uint32t               kWords    = 1'024U;
constexpr VkDeviceSize          kSize     = VkDeviceSize{kWords} * kWordSize;

constexpr VkMemoryPropertyFlags kVidmem   = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags kSysmem   = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                            | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                            | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

/// @brief A command that the GPU executed
struct Executed {
    VkCommandBuffer buffer = VK_NULL_HANDLE;
    dakt::string    text;
};

/// @brief A GPU that only copies buffers
///
/// The fake driver records commands as text. This executes the copies among them, in the order of
/// the submission, on a memory of its own.
struct Gpu {
    /// Contents of the memory, for each Vulkan buffer and offset
    dakt::map<dakt::pair<dakt::string, VkDeviceSize>, uint32t> memory;
    dakt::vector<Executed>                                     executed;

    void execute(VkCommandBuffer buffer, const dakt::string& text) {
      static const dakt::regex kCopy(
        R"(CopyBuffer2\(\{(#[0-9a-f]+), (#[0-9a-f]+), \[\{(\d+), (\d+), (\d+)\}\]\}\))");

      executed.push_back({.buffer = buffer, .text = text});
      dakt::smatch match;

      if (!dakt::regex_match(text, match, kCopy)) {
        return;
      }

      constexpr usize kSrcOffset = 3U;
      constexpr usize kDstOffset = 4U;
      constexpr usize kLength    = 5U;

      const auto      Number     = [&match](usize index) -> VkDeviceSize {
        return dakt::stoull(match[index].str());
      };

      for (VkDeviceSize i = 0U; i < Number(kLength); i += kWordSize) {
        memory[{match[2U].str(), Number(kDstOffset) + i}] =
          memory[{match[1U].str(), Number(kSrcOffset) + i}];
      }
    }

    /// @returns The contents of a buffer
    [[nodiscard]] auto read(const SwvkBuffer& buffer) -> Words {
      const SwvkResourceBufferInfo Slice = buffer.getSliceInfo();
      Words                        words(kWords);

      for (uint32t i = 0U; i < kWords; i++) {
        words[i] = memory[{fake::name(Slice.buffer), Slice.offset + (VkDeviceSize{i} * kWordSize)}];
      }

      return words;
    }

    void write(const SwvkBuffer& buffer, const Words& words) {
      const SwvkResourceBufferInfo Slice = buffer.getSliceInfo();

      for (uint32t i = 0U; i < kWords; i++) {
        memory[{fake::name(Slice.buffer), Slice.offset + (VkDeviceSize{i} * kWordSize)}] = words[i];
      }
    }
};

auto gpu() -> Gpu& {
  static Gpu instance;
  return instance;
}

/// @brief Executes the commands before the fake driver reports that they are done
VKAPI_ATTR auto VKAPI_CALL queueSubmit(VkQueue              queue,
                                       uint32t              count,
                                       const VkSubmitInfo2* submits,
                                       VkFence              fence) -> VkResult {
  for (const VkSubmitInfo2& submit : dakt::span(submits, count)) {
    for (const VkCommandBufferSubmitInfo& info :
         dakt::span(submit.pCommandBufferInfos, submit.commandBufferInfoCount)) {
      for (const dakt::string& text : fake::commandsOf(info.commandBuffer)) {
        gpu().execute(info.commandBuffer, text);
      }
    }
  }

  return fake::detail::queueSubmit(queue, count, submits, fence);
}

auto createBuffer(SwvkDevice& device, VkMemoryPropertyFlags memory) -> Rc<SwvkBuffer> {
  return device.createBuffer(
    {
     .size   = kSize,
     .usage  = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
     .stages = VK_PIPELINE_STAGE_TRANSFER_BIT,
     .access = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
    },
    memory);
}

/// @returns Words that differ from those of any other seed
auto pattern(uint32t seed) -> Words {
  constexpr uint32t kStep = 0x0001'0000U;
  Words             words(kWords);
  dakt::ranges::iota(words, seed * kStep);
  return words;
}

/// @returns A buffer with contents that the GPU never writes to
auto createSource(SwvkDevice& device, VkMemoryPropertyFlags memory, uint32t seed)
  -> Rc<SwvkBuffer> {
  Rc<SwvkBuffer> buffer = device.createBuffer(
    {
     .size   = kSize,
     .usage  = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
     .stages = VK_PIPELINE_STAGE_TRANSFER_BIT,
     .access = VK_ACCESS_TRANSFER_READ_BIT,
    },
    memory);
  gpu().write(*buffer, pattern(seed));
  return buffer;
}

/// @brief Allocates memory of the kind that a buffer needs until there is none left
auto exhaustMemory(SwvkBuffer& buffer) -> dakt::vector<Rc<SwvkResourceAllocation>> {
  // More than any function is called, so that the device cannot get further memory
  constexpr uint32t                        kAlwaysFails = 1'000'000U;
  dakt::vector<Rc<SwvkResourceAllocation>> allocations;

  test::fake::memory::state().allocateFailures = kAlwaysFails;

  while (Rc<SwvkResourceAllocation> allocation = buffer.allocateStorage()) {
    allocations.push_back(dakt::move(allocation));
  }

  return allocations;
}

/// @brief Overwrites a buffer that earlier commands of the same list have written and read
/// @param sourceMemory Where the new data comes from. Copies from system memory are moved to the
///        transfer queue, others to the start of the command list.
/// @param hasMemory Whether the buffer can get new storage instead
void checkOverwrite(test::Checker&        checker,
                    bool                  transferQueue,
                    VkMemoryPropertyFlags sourceMemory,
                    bool                  hasMemory) {
  fake::reset();
  gpu()                         = {};

  const Rc<SwvkDevice>  Device  = fake::createDevice({.transferQueue = transferQueue});
  const Rc<SwvkContext> Context = Device->createContext();
  const Rc<SwvkBuffer>  First   = createSource(*Device, kSysmem, 1U);
  const Rc<SwvkBuffer>  Second  = createSource(*Device, sourceMemory, 2U);
  const Rc<SwvkBuffer>  Target  = createBuffer(*Device, kVidmem);
  const Rc<SwvkBuffer>  Before  = createBuffer(*Device, kVidmem);
  const Rc<SwvkBuffer>  After   = createBuffer(*Device, kVidmem);
  const Rc<SwvkBuffer>  Marked  = createBuffer(*Device, kVidmem);

  Context->beginRecording(Device->createCommandList());
  Context->copyBuffer(Target, 0U, First, 0U, kSize);
  Context->copyBuffer(Before, 0U, Target, 0U, kSize);

  // Goes to the ordered command buffer
  const SwvkResourceBufferInfo Mark = Marked->getSliceInfo();
  Context->beginExternalRendering()->cmdFillBuffer(
    SwvkCmdBuffer::kExecBuffer, Mark.buffer, Mark.offset, kSize, 0U);

  dakt::vector<Rc<SwvkResourceAllocation>> hoard;

  if (!hasMemory) {
    hoard = exhaustMemory(*Target);
    checker.check(!hoard.empty() && Target->allocateStorage() == nullptr, "no memory is left");
  }

  const Rc<SwvkResourceAllocation> Storage = Target->storage();
  Context->copyBuffer(Target, 0U, Second, 0U, kSize);
  checker.check((Target->storage() == Storage) != hasMemory,
                "only new storage if there is memory for it");

  const SwvkResourceBufferInfo Source = Second->getSliceInfo();
  const SwvkResourceBufferInfo Slice  = Target->getSliceInfo();
  Context->copyBuffer(After, 0U, Target, 0U, kSize);

  test::fake::memory::state().allocateFailures = 0U;
  Context->flushCommandList(nullptr, 0U);
  Device->waitForIdle();

  // The commands that the GPU executed
  const dakt::string Text     = dakt::format("CopyBuffer2({{{}, {}, [{{{}, {}, {}}}]}})",
                                             fake::name(Source.buffer),
                                             fake::name(Slice.buffer),
                                             Source.offset,
                                             Slice.offset,
                                             kSize);
  const auto&        commands = gpu().executed;
  const auto         Marker = dakt::ranges::find_if(commands, [](const Executed& command) -> bool {
    return command.text.starts_with("FillBuffer");
  });
  const auto         Copy   = dakt::ranges::find_if(
    commands, [&Text](const Executed& command) -> bool { return command.text == Text; });

  checker.check(Marker != commands.end() && Copy != commands.end(), "both commands are executed");

  if (Marker != commands.end() && Copy != commands.end()) {
    checker.check((Marker->buffer == Copy->buffer) != hasMemory,
                  "in order without memory, ahead of the other commands with it");
    checker.check((Marker < Copy) != hasMemory, "after or before what was recorded earlier");
  }

  checker.check(gpu().read(*Before) == pattern(1U), "the earlier copy gets the old data");
  checker.check(gpu().read(*Target) == pattern(2U), "the buffer has the new data");
  checker.check(gpu().read(*After) == pattern(2U), "the later copy gets the new data");
}

auto run() -> int {
  test::Checker checker;

  // The first of two functions with the same name is used
  test::fake::addDeviceFunctions(dakt::to_array<test::fake::FunctionEntry>({
   {"vkQueueSubmit2", util::functionCast<PFN_vkVoidFunction>(&queueSubmit)},
  }));
  fake::install();

  for (const bool bTransferQueue : {false, true}) {
    for (const VkMemoryPropertyFlags Memory : {kSysmem, kVidmem}) {
      for (const bool bHasMemory : {false, true}) {
        checkOverwrite(checker, bTransferQueue, Memory, bHasMemory);
        checker.check(fake::isClean(), "nothing is left behind");
      }
    }
  }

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
