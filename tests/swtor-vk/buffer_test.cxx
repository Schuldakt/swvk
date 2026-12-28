/// @file buffer_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks buffers, buffer views and buffer slices on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/paged_resource.hxx>
#include <util/error.hxx>
#include <util/library.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake                               = test::fake::memory;

constexpr VkMemoryPropertyFlags kDeviceLocal = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags kHostMemory =
  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

constexpr VkBufferUsageFlags kTexelUsage =
  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;

/// Any create flag makes the allocator create a buffer object of its own for the resource
constexpr VkBufferCreateFlags kOwnBuffer = VK_BUFFER_CREATE_PROTECTED_BIT;

constexpr VkDeviceSize        kSize      = 1'024U;
constexpr VkDeviceSize        kOffset    = 256U;
constexpr VkDeviceSize        kLength    = 512U;

// Upstream's layout: the size, four 32-bit masks and a pointer. The kind of memory comes on top.
constexpr usize kCreateInfoSize          = 40U;
static_assert(sizeof(SwvkBufferCreateInfo) == kCreateInfoSize);
static_assert(dakt::is_trivially_copyable_v<SwvkBufferCreateInfo>);

static_assert(dakt::is_base_of_v<SwvkPagedResource, SwvkBuffer>);
static_assert(!dakt::is_copy_constructible_v<SwvkBuffer>);
static_assert(!dakt::is_copy_constructible_v<SwvkBufferView>);
static_assert(dakt::is_nothrow_default_constructible_v<SwvkBufferSlice>);
static_assert(dakt::is_nothrow_move_constructible_v<SwvkBufferSlice>);
static_assert(dakt::is_nothrow_move_assignable_v<SwvkBufferSlice>);

// Only the whole-buffer and view constructors are explicit, as upstream
static_assert(!dakt::is_convertible_v<Rc<SwvkBuffer>, SwvkBufferSlice>);
static_assert(!dakt::is_convertible_v<Rc<SwvkBufferView>, SwvkBufferSlice>);

/// The create info of the last buffer with create flags, with the queue families it points to.
/// Those are the buffers of a resource; the global buffers of the allocator have no flags.
struct LastCreateInfo {
    VkBufferCreateInfo    info = {};
    dakt::vector<uint32t> queueFamilies;
};

auto lastCreateInfo() -> LastCreateInfo& {
  static LastCreateInfo instance;
  return instance;
}

/// @brief Records what a buffer is created with, then does what the memory fake does
VKAPI_ATTR auto VKAPI_CALL createBuffer(VkDevice                     device,
                                        const VkBufferCreateInfo*    info,
                                        const VkAllocationCallbacks* allocator,
                                        VkBuffer*                    out) -> VkResult {
  if (info->flags != 0U) {
    const dakt::span Families(info->pQueueFamilyIndices, info->queueFamilyIndexCount);

    lastCreateInfo().info = *info;
    lastCreateInfo().queueFamilies.assign(Families.begin(), Families.end());
  }

  return fake::detail::createBuffer(device, info, allocator, out);
}

/// @returns A fake device with heaps that are small enough to be mapped by a test
auto makeDevice() -> test::fake::Device {
  constexpr VkDeviceSize kLocalHeap = 256U * fake::kMib;
  constexpr VkDeviceSize kHostHeap  = 128U * fake::kMib;

  test::fake::Device     device;
  device.heaps = {
   {.size = kLocalHeap, .flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT},
   { .size = kHostHeap,                              .flags = 0U},
  };
  return device;
}

/// @brief A device on the fake driver and an allocator for it
class Setup {

  public:
    explicit Setup(const test::fake::Device& device = makeDevice(), const char* debug = "")
        : m_device(createDevice(device, debug))
        , m_allocator(m_device.ptr()) {}

    [[nodiscard]] auto allocator() noexcept -> SwvkMemoryAllocator& { return m_allocator; }

    [[nodiscard]] auto create(const SwvkBufferCreateInfo& info, VkMemoryPropertyFlags properties)
      -> Rc<SwvkBuffer> {
      return makeRc<SwvkBuffer>(m_device.ptr(), info, m_allocator, properties);
    }

  private:
    Rc<SwvkDevice>      m_device;
    SwvkMemoryAllocator m_allocator;

    static auto         createDevice(const test::fake::Device& device, const char* debug)
      -> Rc<SwvkDevice> {
      ::SetEnvironmentVariableA("SWVK_DEBUG", debug);

      fake::state()                = {};
      lastCreateInfo()             = {};
      test::fake::driver().devices = {device};

      const auto Instance =
        makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &fake::getInstanceProcAddr);
      return Instance->enumAdapters(0U)->createDevice();
    }
};

/// @brief Checks that a @ref Setup that is gone left nothing behind
void checkCleanedUp(test::Checker& checker) {
  checker.check(fake::state().empty(), "every fake object is destroyed");
  checker.check(fake::state().errors == 0U, "Vulkan is used correctly");
}

/// @returns Create info of a buffer with the given usage
auto makeInfo(VkBufferUsageFlags usage, VkBufferCreateFlags flags = 0U) -> SwvkBufferCreateInfo {
  return SwvkBufferCreateInfo{
   .size      = kSize,
   .usage     = usage,
   .stages    = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
   .access    = VK_ACCESS_SHADER_READ_BIT,
   .flags     = flags,
   .debugName = "Test",
  };
}

/// @returns Key of a formatted view of the middle of a buffer
auto makeKey(VkFormat format, VkBufferUsageFlags usage = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT)
  -> SwvkBufferViewKey {
  return SwvkBufferViewKey{.format = format, .usage = usage, .offset = kOffset, .size = kLength};
}

/// @returns The address @p offset bytes after @p base, as a number
auto addressOf(const void* base, VkDeviceSize offset = 0U) -> uintptrt {
  return dakt::bit_cast<uintptrt>(base) + offset;
}

auto isSame(const VkDescriptorBufferInfo& a, const SwvkResourceBufferInfo& b) -> bool {
  return a.buffer == b.buffer && a.offset == b.offset && a.range == b.size;
}

auto isSame(const SwvkResourceBufferInfo& a, const SwvkResourceBufferInfo& b) -> bool {
  return a.buffer
         == b.buffer
         && a.offset
         == b.offset
         && a.size
         == b.size
         && a.mapPtr
         == b.mapPtr
         && a.gpuAddress
         == b.gpuAddress;
}

void checkPure(test::Checker& checker) {
  const SwvkBufferCreateInfo Info;
  checker.check(Info.size
                  == 0U
                  && Info.usage
                  == 0U
                  && Info.stages
                  == 0U
                  && Info.access
                  == 0U
                  && Info.flags
                  == 0U
                  && Info.debugName
                  == nullptr,
                "create info starts out empty");

  const SwvkRelocateBufferInfo Relocation;
  checker.check(Relocation.buffer == nullptr && Relocation.storage == nullptr,
                "relocation info starts out empty");

  SwvkBufferSlice slice;
  checker.check(!slice.defined() && slice.buffer() == nullptr, "a default slice is undefined");
  checker.check(slice.offset() == 0U && slice.length() == 0U, "a default slice is empty");
  checker.check(isSame(slice.getSliceInfo(), {})
                  && isSame(slice.getSliceInfo(kOffset, kLength), {}),
                "an undefined slice has empty slice info");
  checker.check(slice.mapPtr(kOffset) == nullptr, "an undefined slice is not mapped");

  slice.setRange(kOffset, kLength);
  checker.check(slice.offset() == kOffset && slice.length() == kLength, "a range can be set");
  checker.check(!slice.matches({}) && slice.matchesBuffer({}) && !slice.matchesRange({}),
                "slices with different ranges only match in the buffer");

  const SwvkBufferSlice Sub = slice.subSlice(kOffset, kSize);
  checker.check(!Sub.defined() && Sub.offset() == kOffset + kOffset && Sub.length() == kSize,
                "a sub slice adds the offsets and does not clamp the length");

  // Keys tell apart every member
  const SwvkBufferViewKey Key    = makeKey(VK_FORMAT_R32_SFLOAT);
  auto                    others = dakt::array<SwvkBufferViewKey, 4>{Key, Key, Key, Key};
  others[0].format               = VK_FORMAT_R32_UINT;
  others[1].usage                = VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;
  others[2].offset               = 0U;
  others[3].size                 = kSize;

  for (const SwvkBufferViewKey& other : others) {
    checker.check(!Key.eq(other) && Key.hash() != other.hash(), "view keys differ");
  }
}

void checkDeviceLocal(test::Checker& checker) {
  {
    Setup      setup;
    const auto Info   = makeInfo(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    const auto Buffer = setup.create(Info, kDeviceLocal);

    checker.check(Buffer->info().size
                    == Info.size
                    && Buffer->info().stages
                    == Info.stages
                    && Buffer->info().access
                    == Info.access
                    && Buffer->info().flags
                    == Info.flags,
                  "the buffer keeps its create info");
    checker.check(
      Buffer->info().usage
        == (VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT),
      "device addresses are always enabled");
    checker.check(
      Buffer->info().debugName == nullptr && dakt::string_view(Buffer->getDebugName()).empty(),
      "there is no debug name without debug utils");
    checker.check(Buffer->getShaderStages()
                    == (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT),
                  "shader stages follow from the pipeline stages");
    checker.check(Buffer->memFlags() == kDeviceLocal, "the memory flags are the requested ones");
    checker.check(Buffer->mapPtr(0U) == nullptr && Buffer->mapPtr(kOffset) == nullptr,
                  "video memory is not mapped");

    const SwvkResourceBufferInfo Storage = Buffer->storage()->getBufferInfo();
    const SwvkResourceBufferInfo Whole   = Buffer->getSliceInfo();
    checker.check(Whole.buffer
                    != VK_NULL_HANDLE
                    && Whole.buffer
                    == Storage.buffer
                    && Whole.offset
                    == Storage.offset
                    && Whole.size
                    == kSize
                    && Whole.gpuAddress
                    == Storage.gpuAddress
                    && Whole.gpuAddress
                    != 0U,
                  "the slice of the whole buffer is its storage");

    const SwvkResourceBufferInfo Part = Buffer->getSliceInfo(kOffset, kLength);
    checker.check(Part.buffer
                    == Storage.buffer
                    && Part.offset
                    == Storage.offset
                    + kOffset
                    && Part.size
                    == kLength
                    && Part.mapPtr
                    == nullptr
                    && Part.gpuAddress
                    == Storage.gpuAddress
                    + kOffset,
                  "a slice is relative to the storage");
    checker.check(isSame(Buffer->getDescriptor(kOffset, kLength).buffer(), Part),
                  "a descriptor describes the same range as the slice");

    checker.check(static_cast<uint64t>(Buffer->getResourceId())
                    == addressOf(Buffer->storage().ptr())
                    / alignof(SwvkResourceAllocation),
                  "the resource ID is the address of the storage without its zero bits");

    checker.check(Buffer->getXfbVertexStride() == 0U, "there is no stride at first");
    Buffer->setXfbVertexStride(4U);
    checker.check(Buffer->getXfbVertexStride() == 4U, "the stride can be set");

    const auto Second = setup.create(Info, kDeviceLocal);
    checker.check(Second->cookie() != Buffer->cookie(), "every buffer has its own cookie");
    checker.check(Second->getSliceInfo().gpuAddress != Whole.gpuAddress,
                  "every buffer has its own memory");
  }

  checkCleanedUp(checker);
}

void checkMapped(test::Checker& checker) {
  constexpr dakt::string_view kText = "swvk";

  {
    Setup      setup;
    const auto Buffer = setup.create(makeInfo(VK_BUFFER_USAGE_INDEX_BUFFER_BIT), kHostMemory);

    void*      pBase  = Buffer->mapPtr(0U);
    checker.check(pBase != nullptr && pBase == Buffer->storage()->mapPtr(),
                  "system memory is mapped");
    checker.check(addressOf(Buffer->mapPtr(kOffset))
                    == addressOf(pBase, kOffset)
                    && addressOf(Buffer->mapPtr(kSize))
                    == addressOf(pBase, kSize),
                  "map pointers are offset, up to the end of the buffer");
    checker.check(Buffer->getSliceInfo(kOffset, kLength).mapPtr == Buffer->mapPtr(kOffset),
                  "slice info has the map pointer of the slice");

    const SwvkBufferSlice Slice(Buffer, kOffset, kLength);
    dakt::memcpy(Slice.mapPtr(4U), kText.data(), kText.size());
    checker.check(dakt::memcmp(Buffer->mapPtr(kOffset + 4U), kText.data(), kText.size()) == 0,
                  "a slice maps the memory of its buffer");

    checker.check(!Buffer->canRelocate(), "a mapped buffer cannot be relocated");
    checker.check(Buffer->relocateStorage({}) == nullptr, "and gets no storage for it");

    // Discarding a mapped buffer gives it other memory
    SwvkLocalAllocationCache cache =
      setup.allocator().createAllocationCache(Buffer->info().usage, kHostMemory);
    Rc<SwvkResourceAllocation> storage = Buffer->allocateStorage(&cache);
    checker.check(storage != nullptr && storage->mapPtr() != nullptr && storage->mapPtr() != pBase,
                  "storage can come from an allocation cache");
    checker.check(storage->flags().test(SwvkAllocationFlag::kCanCache),
                  "and is marked as cacheable");

    void* pNew = storage->mapPtr();
    Buffer->assignStorage(dakt::move(storage));
    checker.check(Buffer->mapPtr(0U) == pNew, "assigning storage changes the map pointer");
  }

  checkCleanedUp(checker);
}

void checkDedicated(test::Checker& checker) {
  constexpr VkBufferUsageFlags kUsage =
    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

  {
    Setup                     setup;
    const auto                Buffer  = setup.create(makeInfo(kUsage, kOwnBuffer), kDeviceLocal);
    const VkBufferCreateInfo& Created = lastCreateInfo().info;

    checker.check(Buffer->storage()->flags().test(SwvkAllocationFlag::kOwnsBuffer),
                  "a buffer with create flags has a buffer object of its own");
    checker.check(Created.sType
                    == VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO
                    && Created.pNext
                    == nullptr
                    && Created.flags
                    == kOwnBuffer
                    && Created.size
                    == kSize
                    && Created.usage
                    == (kUsage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT),
                  "the storage is created with the properties of the buffer");
    checker.check(
      Created.sharingMode == VK_SHARING_MODE_EXCLUSIVE && lastCreateInfo().queueFamilies.empty(),
      "one queue family has exclusive access");
    checker.check(fake::fromHandle<fake::Buffer>(Buffer->getSliceInfo().buffer).name.empty(),
                  "the object is not named without debug utils");

    // An error leaves the allocator usable
    fake::state().createBufferFailures = 1U;

    bool bThrown                       = false;
    try {
      const auto Failed = setup.create(makeInfo(kUsage, kOwnBuffer), kDeviceLocal);
    } catch (const SwvkError&) {
      bThrown = true;
    }

    checker.check(bThrown, "failing to create the storage throws");
    checker.check(setup.create(makeInfo(kUsage, kOwnBuffer), kDeviceLocal) != nullptr,
                  "the next buffer can be created");
  }

  checkCleanedUp(checker);

  test::fake::Device      device   = makeDevice();
  VkQueueFamilyProperties transfer = device.queues.front();
  transfer.queueFlags              = VK_QUEUE_TRANSFER_BIT;
  device.queues.push_back(transfer);

  {
    Setup      setup(device);
    const auto Buffer = setup.create(makeInfo(kUsage, kOwnBuffer), kDeviceLocal);

    checker.check(lastCreateInfo().info.sharingMode
                    == VK_SHARING_MODE_CONCURRENT
                    && lastCreateInfo().queueFamilies
                    == dakt::vector<uint32t>{0U, 1U},
                  "a buffer is shared with the transfer queue");
  }

  checkCleanedUp(checker);
}

void checkAssignment(test::Checker& checker) {
  {
    Setup                      setup;
    const auto                 Buffer  = setup.create(makeInfo(kTexelUsage), kDeviceLocal);

    const auto                 First   = Buffer->storage();
    const auto                 FirstId = static_cast<uint64t>(Buffer->getResourceId());

    Rc<SwvkResourceAllocation> storage = Buffer->allocateStorage();
    SwvkResourceAllocation*    pSecond = storage.ptr();
    checker.check(pSecond != nullptr && pSecond != First.ptr() && Buffer->storage() == First,
                  "allocating storage does not assign it");

    const auto Old = Buffer->assignStorage(dakt::move(storage));
    checker.check(Old == First && Buffer->storage() == pSecond,
                  "assigning storage returns the previous one");
    checker.check(static_cast<uint64t>(Buffer->getResourceId()) != FirstId,
                  "the resource ID changes with the storage");
    checker.check(Buffer->getSliceInfo().gpuAddress == pSecond->getBufferInfo().gpuAddress,
                  "slices use the new storage");

    // Assigning the current storage again is allowed
    const auto Same = Buffer->assignStorage(Buffer->storage());
    checker.check(Same == pSecond && Buffer->storage() == pSecond, "storage can be kept");
  }

  checkCleanedUp(checker);
}

void checkViews(test::Checker& checker) {
  {
    Setup      setup;
    const auto Buffer = setup.create(makeInfo(kTexelUsage), kDeviceLocal);
    const auto Key    = makeKey(VK_FORMAT_R32G32_SFLOAT);
    const auto View   = Buffer->createView(Key);

    checker.check(View->buffer() == Buffer.ptr() && View->info().eq(Key),
                  "a view knows its buffer and its properties");
    checker.check(View->formatInfo() == lookupFormatInfo(Key.format), "a view knows its format");
    checker.check(View->elementCount() == kLength / sizeof(uint64t),
                  "elements have the size of the format");
    checker.check(isSame(View->getSliceInfo(), Buffer->getSliceInfo(kOffset, kLength)),
                  "a view is a slice of the buffer");
    checker.check(Buffer->createView(Key) == View, "the same properties give the same view");

    // Vulkan objects are created on demand
    checker.check(fake::state().bufferViews.empty(), "no Vulkan view exists at first");

    const SwvkDescriptor* pFormatted = View->getDescriptor(false);
    const SwvkDescriptor* pRaw       = View->getDescriptor(true);
    checker.check(fake::state().bufferViews.size() == 1U, "only the formatted view is an object");
    checker.check(pFormatted
                    != nullptr
                    && pRaw
                    != nullptr
                    && View->getDescriptor(false)
                    == pFormatted
                    && View->getDescriptor(true)
                    == pRaw,
                  "descriptors are kept");
    checker.check(isSame(pRaw->legacy.buffer(), View->getSliceInfo()),
                  "the raw descriptor is the slice");

    const auto& created = fake::fromHandle<fake::BufferView>(pFormatted->legacy.bufferView());
    checker.check(created.buffer
                    == Buffer->getSliceInfo().buffer
                    && created.format
                    == Key.format
                    && created.offset
                    == View->getSliceInfo().offset
                    && created.range
                    == kLength
                    && created.usage
                    == Key.usage,
                  "the formatted view is created from the key");

    // The raw descriptor does not depend on format or usage
    const auto Other =
      Buffer->createView(makeKey(VK_FORMAT_R32_UINT, VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT));
    checker.check(Other != View && Other->getDescriptor(false) != pFormatted,
                  "another format gives another view");
    checker.check(Other->getDescriptor(true) == pRaw,
                  "views of one range share the raw descriptor");

    // New storage: both descriptors have to be created again, but not before they are needed
    const usize Before = fake::state().bufferViews.size();
    auto        old    = Buffer->assignStorage(Buffer->allocateStorage());
    checker.check(fake::state().bufferViews.size() == Before, "invalidation creates no views");

    const SwvkDescriptor* pNewFormatted = View->getDescriptor(false);
    checker.check(pNewFormatted != pFormatted && View->getDescriptor(true) != pRaw,
                  "invalidation replaces the descriptors");
    checker.check(
      isSame(View->getDescriptor(true)->legacy.buffer(), Buffer->getSliceInfo(kOffset, kLength)),
      "the raw descriptor points to the new storage");
    checker.check(fake::fromHandle<fake::BufferView>(pNewFormatted->legacy.bufferView()).offset
                    == Buffer->getSliceInfo().offset
                    + kOffset,
                  "so does the formatted view");
    checker.check(fake::state().bufferViews.size() == Before + 1U,
                  "the old views live as long as the old storage");

    // Going back to storage that was used before finds its views again
    const auto Current = Buffer->assignStorage(dakt::move(old));
    checker.check(View->getDescriptor(false) == pFormatted && View->getDescriptor(true) == pRaw,
                  "storage keeps its descriptors");
  }

  checkCleanedUp(checker);
}

void checkPartialViews(test::Checker& checker) {
  {
    Setup      setup;
    const auto Storage = setup.create(makeInfo(kTexelUsage), kDeviceLocal);
    const auto Texel =
      setup.create(makeInfo(VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT), kDeviceLocal);

    const auto RawOnly =
      Storage->createView(makeKey(VK_FORMAT_UNDEFINED, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT));
    checker.check(
      RawOnly->getDescriptor(false) == nullptr && RawOnly->getDescriptor(true) != nullptr,
      "a view without a format has no formatted descriptor");

    const auto FormattedOnly = Texel->createView(makeKey(VK_FORMAT_R32_SFLOAT));
    checker.check(FormattedOnly->getDescriptor(false)
                    != nullptr
                    && FormattedOnly->getDescriptor(true)
                    == nullptr,
                  "a view of a buffer without storage usage has no raw descriptor");

    // A view that could not be created is not remembered
    const auto Failing               = Texel->createView(makeKey(VK_FORMAT_R32_UINT));
    fake::state().createViewFailures = 1U;
    bool bThrown                     = false;

    try {
      const SwvkDescriptor* pDescriptor = Failing->getDescriptor(false);
      checker.check(pDescriptor == nullptr, "a failed view has no descriptor");
    } catch (const SwvkError&) {
      bThrown = true;
    }

    checker.check(bThrown && Failing->getDescriptor(false) != nullptr,
                  "creating a view is tried again after an error");
  }

  checkCleanedUp(checker);
}

void checkHeapViews(test::Checker& checker) {
  namespace descriptors     = test::fake::descriptor_info;

  test::fake::Device device = makeDevice();
  descriptors::enableHeap(device);

  {
    Setup      setup(device);
    const auto Buffer = setup.create(makeInfo(kTexelUsage), kDeviceLocal);
    const auto View   = Buffer->createView(makeKey(VK_FORMAT_R32_SFLOAT));

    descriptors::state().written.clear();

    const SwvkDescriptor* pFormatted = View->getDescriptor(false);
    const SwvkDescriptor* pRaw       = View->getDescriptor(true);

    const auto            FirstByte  = [](const SwvkDescriptor* descriptor) -> uint8t {
      return static_cast<uint8t>(descriptor->descriptor.front());
    };

    checker.check(FirstByte(pFormatted)
                    == descriptors::descriptorByte(VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER)
                    && FirstByte(pRaw)
                    == descriptors::descriptorByte(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
                  "views have descriptor heap data of their type");
    checker.check(descriptors::state().written.size() == 2U && fake::state().bufferViews.empty(),
                  "descriptor heaps need no Vulkan views");
  }

  checkCleanedUp(checker);
}

void checkLifetime(test::Checker& checker) {
  {
    Setup       setup;
    const usize Before  = fake::state().buffers.size();

    auto        buffer  = setup.create(makeInfo(kTexelUsage, kOwnBuffer), kDeviceLocal);
    // The storage may have come with a new chunk, which has a global buffer
    const usize Created = fake::state().buffers.size();
    checker.check(Created > Before, "the buffer has a Vulkan object");

    auto view = buffer->createView(makeKey(VK_FORMAT_R32_SFLOAT));
    checker.check(view->getDescriptor(false) != nullptr, "the view has a descriptor");

    buffer = nullptr;
    checker.check(fake::state().buffers.size() == Created && view->buffer()->info().size == kSize,
                  "a view keeps its buffer alive");

    view = nullptr;
    checker.check(fake::state().buffers.size() == Created - 1U && fake::state().bufferViews.empty(),
                  "the last reference destroys the buffer and its views");

    // Tracking keeps a buffer alive and in use
    SwvkObjectTracker tracker;
    buffer              = setup.create(makeInfo(kTexelUsage, kOwnBuffer), kDeviceLocal);
    const usize Tracked = fake::state().buffers.size();
    SwvkBuffer* pBuffer = buffer.ptr();
    checker.check(!pBuffer->isInUse(SwvkAccess::kRead), "a new buffer is not in use");

    trackResource(tracker, pBuffer, SwvkAccess::kRead);
    trackResource(tracker, dakt::move(buffer), SwvkAccess::kWrite);
    checker.check(pBuffer->isInUse(SwvkAccess::kRead) && pBuffer->isInUse(SwvkAccess::kWrite),
                  "a tracked buffer is in use");

    tracker.clear();
    checker.check(fake::state().buffers.size() == Tracked - 1U,
                  "clearing the tracker destroys the buffer");
  }

  checkCleanedUp(checker);
}

void checkRelocation(test::Checker& checker) {
  {
    Setup      setup;
    const auto Buffer = setup.create(makeInfo(kTexelUsage), kDeviceLocal);
    checker.check(Buffer->canRelocate(), "a buffer in video memory can be relocated");

    const auto Moved =
      Buffer->relocateStorage(SwvkAllocationModes(SwvkAllocationMode::kNoFallback));
    checker.check(Moved
                    != nullptr
                    && Moved
                    != Buffer->storage()
                    && Moved->getMemoryProperties()
                    == kDeviceLocal,
                  "relocation allocates storage without assigning it");

    const auto Evicted =
      Buffer->relocateStorage(SwvkAllocationModes(SwvkAllocationMode::kNoDeviceMemory));
    checker.check(Evicted != nullptr && Evicted->getMemoryProperties() == kHostMemory,
                  "the mode is passed to the allocator");

    Buffer->enableStableAddress();
    checker.check(!Buffer->canRelocate() && Buffer->relocateStorage({}) == nullptr,
                  "a stable address prevents relocation");
  }

  checkCleanedUp(checker);
}

void checkResidency(test::Checker& checker) {
  constexpr SwvkAllocationModes kNoFallback(SwvkAllocationMode::kNoFallback);
  constexpr VkDeviceSize        kNoLimit   = dakt::numeric_limits<VkDeviceSize>::max();
  constexpr VkDeviceSize        kLargeSize = 32U * fake::kMib;

  {
    Setup      setup;
    const auto Info     = makeInfo(kTexelUsage);

    // Resident at first, demoted by the first request
    const auto Resident = setup.create(Info, kDeviceLocal);
    checker.check(!Resident->requestEviction() && Resident->requestEviction(),
                  "a buffer in video memory is resident");

    Resident->assignStorage(Resident->allocateStorage());
    checker.check(!Resident->requestEviction(), "new storage makes the buffer resident again");

    // With no room in video memory for a chunk, a large buffer goes to system memory
    fake::state().heapLimits   = {1U};
    SwvkBufferCreateInfo large = Info;
    large.size                 = kLargeSize;

    const auto Fallback        = setup.create(large, kDeviceLocal);
    checker.check(Fallback->storage()->flags().test(SwvkAllocationFlag::kFallback)
                    && Fallback->storage()->getMemoryProperties()
                    == kHostMemory,
                  "a buffer falls back to system memory");
    checker.check(!Fallback->requestEviction() && !Fallback->requestEviction(),
                  "which makes it evicted");
    checker.check(Fallback->relocateStorage(kNoFallback) == nullptr,
                  "it cannot move while there is no room");

    // Using it asks for it to be moved
    Fallback->requestResidency();

    auto entries = setup.allocator().pollRelocationList(4U, kNoLimit);
    checker.check(entries.size()
                    == 1U
                    && entries.front().resource
                    == Fallback.ptr()
                    && entries.front().mode.raw()
                    == kNoFallback.raw(),
                  "a use of an evicted buffer requests its relocation");

    fake::state().heapLimits.clear();
    Fallback->assignStorage(entries.front().resource->relocateStorage(entries.front().mode));
    checker.check(Fallback->storage()->getMemoryProperties() == kDeviceLocal,
                  "the buffer moves to video memory");
    checker.check(!Fallback->requestEviction() && Fallback->requestEviction(),
                  "and is resident afterwards");
  }

  checkCleanedUp(checker);
}

void checkDebugNames(test::Checker& checker) {
  {
    Setup      setup(makeDevice(), "capture");
    const auto Buffer =
      setup.create(makeInfo(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, kOwnBuffer), kDeviceLocal);
    const dakt::string Suffix = str::format(" (", Buffer->cookie(), ")");

    const auto         NameOf = [](const Rc<SwvkBuffer>& buffer) -> dakt::string {
      return fake::fromHandle<fake::Buffer>(buffer->getSliceInfo().buffer).name;
    };

    checker.check(Buffer->getDebugName()
                    == "Test"
                    + Suffix
                    && dakt::string_view(Buffer->info().debugName)
                    == Buffer->getDebugName(),
                  "the debug name has the cookie added");
    checker.check(NameOf(Buffer) == Buffer->getDebugName(), "the Vulkan object has the name");

    Buffer->setDebugName("Other");
    checker.check(NameOf(Buffer) == "Other" + Suffix, "the name can be changed");

    const auto Old = Buffer->assignStorage(Buffer->allocateStorage());
    checker.check(NameOf(Buffer) == "Other" + Suffix, "new storage gets the name");

    Buffer->setDebugName(nullptr);
    checker.check(Buffer->getDebugName() == "Buffer" + Suffix, "there is a default name");
    Buffer->setDebugName("");
    checker.check(Buffer->getDebugName() == "Buffer" + Suffix, "which replaces an empty name too");

    // The global buffer of a chunk belongs to all buffers in it
    const auto Shared = setup.create(makeInfo(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT), kDeviceLocal);
    checker.check(!Shared->storage()->flags().test(SwvkAllocationFlag::kOwnsBuffer)
                    && NameOf(Shared)
                    != Shared->getDebugName(),
                  "a global buffer is not renamed");
  }

  checkCleanedUp(checker);

  {
    Setup      setup;
    const auto Buffer =
      setup.create(makeInfo(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, kOwnBuffer), kDeviceLocal);
    Buffer->setDebugName("Other");
    checker.check(
      Buffer->info().debugName == nullptr && dakt::string_view(Buffer->getDebugName()).empty(),
      "names are ignored without debug utils");
  }

  checkCleanedUp(checker);
}

void checkSlices(test::Checker& checker) {
  {
    Setup                 setup;
    const auto            Buffer = setup.create(makeInfo(kTexelUsage), kHostMemory);
    const auto            Other  = setup.create(makeInfo(kTexelUsage), kHostMemory);

    const SwvkBufferSlice Whole(Buffer);
    checker.check(Whole.defined()
                    && Whole.buffer()
                    == Buffer
                    && Whole.offset()
                    == 0U
                    && Whole.length()
                    == kSize,
                  "a slice covers the whole buffer by default");
    checker.check(&Whole.bufferInfo() == &Buffer->info(), "a slice has the info of its buffer");
    checker.check(isSame(Whole.getSliceInfo(), Buffer->getSliceInfo()),
                  "its slice info is that of the buffer");

    const SwvkBufferSlice Part = Whole.subSlice(kOffset, kLength);
    checker.check(isSame(Part.getSliceInfo(), Buffer->getSliceInfo(kOffset, kLength)),
                  "a sub slice covers a part");
    checker.check(isSame(Part.getSliceInfo(4U, 4U), Buffer->getSliceInfo(kOffset + 4U, 4U)),
                  "slice info can be relative to a slice");
    checker.check(isSame(Part.getDescriptor().buffer(), Part.getSliceInfo()),
                  "a slice has a descriptor");
    checker.check(Part.mapPtr(4U) == Buffer->mapPtr(kOffset + 4U), "a slice is mapped");

    const SwvkBufferSlice Nested = Part.subSlice(kOffset, 4U);
    checker.check(Nested.offset() == kOffset + kOffset && Nested.length() == 4U,
                  "sub slices can be nested");

    const SwvkBufferSlice FromView(Buffer->createView(makeKey(VK_FORMAT_R32_SFLOAT)));
    checker.check(FromView.matches(Part), "a slice can be made from a view");

    const SwvkBufferSlice Elsewhere(Other, kOffset, kLength);
    checker.check(
      !Elsewhere.matches(Part) && Elsewhere.matchesRange(Part) && !Elsewhere.matchesBuffer(Part),
      "the same range of another buffer is another slice");
    checker.check(!Whole.matches(Part) && Whole.matchesBuffer(Part) && !Whole.matchesRange(Part),
                  "another range of the same buffer is another slice");

    SwvkBufferSlice slice = Whole;
    slice                 = Part;
    checker.check(slice.matches(Part), "assigning within a buffer takes the range");
    slice = Elsewhere;
    checker.check(slice.matches(Elsewhere), "assigning takes the buffer");

    const SwvkBufferSlice Taken = dakt::move(slice);
    checker.check(Taken.matches(Elsewhere), "moving takes the buffer and the range");

    slice = SwvkBufferSlice();
    checker.check(!slice.defined(), "a slice can be cleared");
  }

  checkCleanedUp(checker);
}

auto run() -> int {
  test::Checker checker;

  // The first function of a name is the one that is found
  test::fake::addDeviceFunctions(dakt::to_array<test::fake::FunctionEntry>({
   {"vkCreateBuffer", util::functionCast<PFN_vkVoidFunction>(&createBuffer)},
  }));
  fake::install();

  checkPure(checker);
  checkDeviceLocal(checker);
  checkMapped(checker);
  checkDedicated(checker);
  checkAssignment(checker);
  checkViews(checker);
  checkPartialViews(checker);
  checkHeapViews(checker);
  checkLifetime(checker);
  checkRelocation(checker);
  checkResidency(checker);
  checkDebugNames(checker);
  checkSlices(checker);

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
