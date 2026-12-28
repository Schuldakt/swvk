/// @file paged_resource_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks use counting, tracking, residency and relocation of memory-backed resources
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/paged_resource.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::memory;

using fake::kMib;

// The numbering is upstream's
constexpr uint32t kEvictedValue  = 4U;
constexpr uint32t kPromotedValue = 5U;

static_assert(dakt::to_underlying(SwvkResourceResidency::kResident) == 0U);
static_assert(dakt::to_underlying(SwvkResourceResidency::kResidentSuboptimal) == 1U);
static_assert(dakt::to_underlying(SwvkResourceResidency::kDemoted) == 2U);
static_assert(dakt::to_underlying(SwvkResourceResidency::kDemotedSuboptimal) == 3U);
static_assert(dakt::to_underlying(SwvkResourceResidency::kEvicted) == kEvictedValue);
static_assert(dakt::to_underlying(SwvkResourceResidency::kPromoted) == kPromotedValue);

static_assert(dakt::is_abstract_v<SwvkPagedResource>);
static_assert(dakt::has_virtual_destructor_v<SwvkPagedResource>);
static_assert(!dakt::is_copy_constructible_v<SwvkPagedResource>);
static_assert(!dakt::is_move_constructible_v<SwvkPagedResource>);

// One release function per access kind
static_assert(detail::kReleaseTrackedResource.size() == kAccessCount);

constexpr VkMemoryPropertyFlags kVidmem = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

/// Memory types of the default fake device
constexpr uint32t kVidmemType           = 0U;
constexpr uint32t kSysmemType           = 1U;

/// More entries, and more memory, than any test queues
constexpr uint32t      kAnyCount        = 1'024U;
constexpr VkDeviceSize kAnySize         = ~VkDeviceSize{0U};

/// @brief A buffer in video memory that can be relocated, reduced to what the allocator needs
class TestResource : public SwvkPagedResource {

  public:
    /// @param allocator The allocator
    /// @param size Buffer size. No storage is allocated for a size of 0.
    /// @param alive Counts the live objects
    TestResource(SwvkMemoryAllocator& allocator, VkDeviceSize size, uint32t& alive)
        : SwvkPagedResource(allocator)
        , m_size(size)
        , m_alive(&alive) {
      *m_alive += 1U;

      if (m_size != 0U) {
        m_storage = allocate({});
      }

      allocator.registerResource(this);
    }

    ~TestResource() override {
      // There is no reference left, so nobody can get hold of the resource anymore
      if (tryAcquire() != nullptr) {
        dakt::terminate();
      }

      allocator()->unregisterResource(this);
      *m_alive -= 1U;
    }

    TestResource(const TestResource&)                                  = delete;
    TestResource(TestResource&&)                                       = delete;
    auto               operator=(const TestResource&) -> TestResource& = delete;
    auto               operator=(TestResource&&) -> TestResource&      = delete;

    [[nodiscard]] auto relocateStorage(SwvkAllocationModes mode)
      -> Rc<SwvkResourceAllocation> override {
      return allocate(mode);
    }

    void               setDebugName(const char* name) override { m_name = name; }

    [[nodiscard]] auto getDebugName() const -> const char* override { return m_name.c_str(); }

    /// @brief Relocates the storage as a context does when it processes a relocation entry
    /// @returns Whether there was memory for it
    auto relocate(SwvkAllocationModes mode) -> bool {
      Rc<SwvkResourceAllocation> storage = relocateStorage(mode);

      if (storage == nullptr) {
        revertResidency();
        return false;
      }

      m_storage = dakt::move(storage);
      setResidency(typeIndex() == kVidmemType ? SwvkResourceResidency::kResident
                                              : SwvkResourceResidency::kEvicted);
      return true;
    }

    void setResidency(SwvkResourceResidency residency) noexcept {
      updateResidencyStatus(residency);
    }

    [[nodiscard]] auto storage() const noexcept -> const Rc<SwvkResourceAllocation>& {
      return m_storage;
    }

    /// @returns The memory object that the storage is in
    [[nodiscard]] auto memory() const noexcept -> VkDeviceMemory {
      return m_storage->getMemoryInfo().memory;
    }

    /// @returns The memory type that the storage is in
    [[nodiscard]] auto typeIndex() const noexcept -> uint32t {
      return fake::fromHandle<fake::Memory>(memory()).typeIndex;
    }

  private:
    VkDeviceSize               m_size  = 0U;
    uint32t*                   m_alive = nullptr;
    Rc<SwvkResourceAllocation> m_storage;
    dakt::string               m_name;

    [[nodiscard]] auto         allocate(SwvkAllocationModes mode) -> Rc<SwvkResourceAllocation> {
      auto info  = vk::makeStruct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
      info.size  = m_size;
      info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;

      return allocator()->createBufferResource(
        info, {.resourceCookie = cookie(), .properties = kVidmem, .mode = mode}, nullptr);
    }
};

using ResourceList = dakt::vector<Rc<TestResource>>;

/// @brief A device on the fake driver, an allocator on that device, and the number of resources
struct Fixture {
    explicit Fixture(const char* config = "")
        : device(fake::createDevice({}, config))
        , allocator(device.ptr()) {}

    uint32t             alive = 0U;
    Rc<SwvkDevice>      device;
    SwvkMemoryAllocator allocator;

    [[nodiscard]] auto  create(VkDeviceSize size = 0U) -> Rc<TestResource> {
      return makeRc<TestResource>(allocator, size, alive);
    }

    [[nodiscard]] auto poll(uint32t count = kAnyCount, VkDeviceSize size = kAnySize)
      -> dakt::vector<SwvkRelocationEntry> {
      return allocator.pollRelocationList(count, size);
    }

    /// @brief Runs the periodic tasks after waiting long enough for them to be due again
    void runTimedTasks() {
      constexpr dakt::chrono::milliseconds kWait(510);

      dakt::this_thread::sleep_for(kWait);
      allocator.performTimedTasks();
    }
};

/// @brief Checks that the last test left nothing behind and did not misuse Vulkan
void checkLeaks(test::Checker& checker) {
  checker.check(fake::state().empty(), "every Vulkan object is destroyed");
  checker.check(fake::state().errors == 0U, "Vulkan is used correctly");
  fake::state() = {};
}

/// @brief Ends a use of a resource the way a command list does
void releaseUse(SwvkPagedResource* resource, SwvkAccess access) {
  SwvkObjectTracker tracker;
  tracker.track(resource, detail::kReleaseTrackedResource[static_cast<usize>(access)]);
  tracker.clear();
}

void checkCounting(test::Checker& checker) {
  {
    Fixture          fixture;
    Rc<TestResource> resource = fixture.create();

    checker.check(!resource->isInUse(SwvkAccess::kRead) && !resource->isInUse(SwvkAccess::kWrite),
                  "a reference alone is no use");

    resource->acquire(SwvkAccess::kRead);
    checker.check(resource->isInUse(SwvkAccess::kRead) && !resource->isInUse(SwvkAccess::kWrite),
                  "read access");

    resource->acquire(SwvkAccess::kWrite);
    releaseUse(resource.ptr(), SwvkAccess::kRead);
    checker.check(resource->isInUse(SwvkAccess::kRead) && resource->isInUse(SwvkAccess::kWrite),
                  "write access counts as read access");

    resource->convertRef(SwvkAccess::kWrite, SwvkAccess::kRead);
    checker.check(resource->isInUse(SwvkAccess::kRead) && !resource->isInUse(SwvkAccess::kWrite),
                  "converting to a lower access");

    resource->convertRef(SwvkAccess::kRead, SwvkAccess::kMove);
    checker.check(resource->isInUse(SwvkAccess::kMove), "converting to a higher access");

    // The use keeps the resource alive on its own
    TestResource* pResource = resource.ptr();
    resource                = nullptr;
    checker.check(fixture.alive == 1U, "a use is a reference");

    Rc<SwvkPagedResource> acquired = pResource->tryAcquire();
    releaseUse(pResource, SwvkAccess::kMove);
    checker.check(fixture.alive == 1U && acquired == pResource, "tryAcquire takes a reference");

    acquired = nullptr;
    checker.check(fixture.alive == 0U,
                  "the last reference destroys the resource, which cannot be acquired then");

    const Rc<TestResource> First  = fixture.create();
    const Rc<TestResource> Second = fixture.create();
    checker.check(First->cookie() != Second->cookie() && First->cookie() != 0U,
                  "cookies are unique and not zero");

    First->setDebugName("name");
    checker.check(dakt::string_view(First->getDebugName()) == "name", "debug name");
  }

  checkLeaks(checker);
}

void checkTracking(test::Checker& checker) {
  constexpr uint64t kId = 7U;

  {
    Fixture                fixture;
    const Rc<TestResource> Resource = fixture.create();

    checker.check(!Resource->isTracked(kId, SwvkAccess::kRead)
                    && !Resource->isTracked(kId, SwvkAccess::kWrite),
                  "not tracked at first");

    checker.check(Resource->trackId(kId, SwvkAccess::kRead)
                    && !Resource->trackId(kId, SwvkAccess::kRead)
                    && Resource->getTrackId()
                    == kId,
                  "a new ID is tracked once");
    checker.check(!Resource->isTracked(kId, SwvkAccess::kRead)
                    && Resource->isTracked(kId, SwvkAccess::kWrite),
                  "a read only gets in the way of writes");

    checker.check(Resource->trackId(kId, SwvkAccess::kWrite)
                    && Resource->isTracked(kId, SwvkAccess::kRead)
                    && !Resource->trackId(kId, SwvkAccess::kRead),
                  "a write gets in the way of everything");
    checker.check(!Resource->isTracked(kId + 1U, SwvkAccess::kWrite),
                  "it does not matter to the next command list");

    Resource->resetTracking();
    checker.check(Resource->getTrackId() == 0U && !Resource->isTracked(kId, SwvkAccess::kWrite),
                  "tracking can be reset");

    checker.check(!Resource->hasGfxStores()
                    && !Resource->trackGfxStores()
                    && Resource->trackGfxStores()
                    && Resource->hasGfxStores(),
                  "graphics stores are remembered");
  }

  checkLeaks(checker);
}

void checkTracker(test::Checker& checker) {
  {
    Fixture           fixture;
    SwvkObjectTracker tracker;

    Rc<TestResource>  resource = fixture.create();
    TestResource*     pTracked = resource.ptr();

    trackResource(tracker, pTracked, SwvkAccess::kRead);
    checker.check(resource->isInUse(SwvkAccess::kRead) && !resource->isInUse(SwvkAccess::kWrite),
                  "tracking a pointer takes a new reference");

    trackResource(tracker, dakt::move(resource), SwvkAccess::kWrite);
    checker.check(fixture.alive == 1U && pTracked->isInUse(SwvkAccess::kWrite),
                  "tracking a reference takes it over");

    // Being used makes a resource that is about to be evicted stay
    const Rc<TestResource> Demoted = fixture.create();
    trackResource(tracker, Demoted.ptr(), SwvkAccess::kRead);
    const bool bFirst = Demoted->requestEviction();

    tracker.clear();
    checker.check(fixture.alive == 1U && !Demoted->isInUse(SwvkAccess::kRead),
                  "clearing the tracker releases the resources");
    checker.check(!bFirst && !Demoted->requestEviction(), "a use renews the residency");

    // Being moved does not
    trackResource(tracker, Demoted.ptr(), SwvkAccess::kMove);
    tracker.clear();
    checker.check(Demoted->requestEviction(), "a relocation does not renew the residency");
  }

  checkLeaks(checker);
}

void checkResidency(test::Checker& checker) {
  {
    Fixture                fixture;
    const Rc<TestResource> Resource = fixture.create();

    checker.check(!Resource->requestEviction() && Resource->requestEviction(),
                  "a resource is demoted first and can be evicted after that");

    Resource->requestResidency();
    checker.check(!Resource->requestEviction() && fixture.poll().empty(),
                  "a demoted resource becomes resident again without being moved");

    // Demoted from suboptimal memory, it goes back to suboptimal
    Resource->setResidency(SwvkResourceResidency::kResidentSuboptimal);
    checker.check(!Resource->requestEviction() && Resource->requestEviction(),
                  "suboptimal resources can be evicted");

    Resource->requestResidency();
    checker.check(fixture.poll().empty(), "the first use only takes back the demotion");

    Resource->requestResidency();
    auto entries = fixture.poll();
    checker.check(entries.size()
                    == 1U
                    && entries.front().resource
                    == Resource
                    && entries.front().changesResidency
                    && entries.front().mode
                    == SwvkAllocationModes(SwvkAllocationMode::kNoFallback,
                                           SwvkAllocationMode::kNoSuballocation),
                  "the second one asks for better memory");

    Resource->requestResidency();
    checker.check(fixture.poll().empty() && !Resource->requestEviction(),
                  "a promoted resource is neither queued again nor evicted");

    // The relocation failed. The next use tries again.
    Resource->revertResidency();
    checker.check(!Resource->requestEviction(), "an evicted resource cannot be evicted again");

    Resource->requestResidency();
    entries = fixture.poll();
    checker.check(entries.size()
                    == 1U
                    && entries.front().mode
                    == SwvkAllocationModes(SwvkAllocationMode::kNoFallback),
                  "an evicted resource is moved back when it is used");

    Resource->setResidency(SwvkResourceResidency::kResident);
    Resource->revertResidency();
    checker.check(!Resource->requestEviction() && Resource->requestEviction(),
                  "only a promotion can be reverted");
  }

  checkLeaks(checker);
}

void checkRelocationList(test::Checker& checker) {
  constexpr VkDeviceSize        kSize = VkDeviceSize{64U} * 1'024U;

  constexpr SwvkAllocationModes kDefragMode(SwvkAllocationMode::kNoAllocation);
  constexpr SwvkAllocationModes kEvictMode(SwvkAllocationMode::kNoDeviceMemory);

  {
    Fixture            fixture;
    SwvkRelocationList list;
    ResourceList       resources;

    for (uint32t i = 0U; i < 4U; i++) {
      resources.push_back(fixture.create(kSize));
    }

    const auto Add = [&list](const Rc<TestResource>& resource,
                             SwvkAllocationModes     mode,
                             bool                    changesResidency) -> bool {
      return list.addResource(
        Rc<SwvkPagedResource>(resource), resource->storage().ptr(), mode, changesResidency);
    };

    checker.check(list.empty() && list.poll(kAnyCount, kAnySize).empty(), "starts out empty");

    for (const auto& resource : resources) {
      checker.check(Add(resource, kDefragMode, false), "a new resource is added");
    }

    // The resources were allocated at ascending offsets of one chunk
    const auto First = list.poll(2U, kAnySize);
    checker.check(
      First.size() == 2U && First[0].resource == resources[3] && First[1].resource == resources[2],
      "the highest offset of a chunk comes first, up to the given count");

    // Now the highest offset again, which has to wait until the others had their turn
    Add(resources[3], kDefragMode, false);
    const auto Second = list.poll(kAnyCount, 2U * kSize);
    checker.check(Second.size()
                    == 2U
                    && Second[0].resource
                    == resources[1]
                    && Second[1].resource
                    == resources[0],
                  "polling goes on where it stopped, up to the given size");
    checker.check(list.poll(kAnyCount, 0U).size() == 1U && list.empty(),
                  "one resource is returned no matter how large it is");

    // An eviction counts for 16 times its size, so there is no room for a second one
    Add(resources[0], kEvictMode, true);
    Add(resources[1], kEvictMode, true);
    checker.check(list.poll(kAnyCount, 4U * kSize).size() == 1U, "evictions weigh more");
    list.clear();
    checker.check(list.empty(), "the list can be cleared");

    // One entry per resource
    Add(resources[0], kDefragMode, false);
    checker.check(Add(resources[0], kEvictMode, true), "an eviction replaces a defragmentation");
    checker.check(!Add(resources[0], kDefragMode, false),
                  "a defragmentation does not replace an eviction");

    const auto Last = list.poll(kAnyCount, kAnySize);
    checker.check(Last.size() == 1U && Last[0].mode == kEvictMode && Last[0].changesResidency,
                  "the stronger request is kept");
  }

  checkLeaks(checker);
}

/// @brief Fills several chunks with resources
/// @param size Size of each resource
/// @param chunks Number of chunks to fill, the last one partially
auto fillChunks(Fixture& fixture, VkDeviceSize size, usize chunks) -> ResourceList {
  ResourceList resources;

  while (fake::state().memories.size() < chunks) {
    resources.push_back(fixture.create(size));
  }

  return resources;
}

/// @brief Keeps only the first @p count resources of every chunk
void keepPerChunk(ResourceList& resources, usize count) {
  VkDeviceMemory Current = VK_NULL_HANDLE;
  usize          kept    = 0U;

  dakt::erase_if(resources, [&](const Rc<TestResource>& resource) -> bool {
    if (resource->memory() != Current) {
      Current = resource->memory();
      kept    = 0U;
    }

    kept += 1U;
    return kept > count;
  });
}

void checkDefragmentation(test::Checker& checker, bool locked) {
  constexpr VkDeviceSize kSize   = 16U * kMib;
  constexpr usize        kChunks = 9U;

  {
    Fixture      fixture;
    ResourceList resources = fillChunks(fixture, kSize, kChunks);

    // Mostly free chunks, whose contents fit into one
    keepPerChunk(resources, 1U);
    checker.check(resources.size() == kChunks, "one resource is left in each chunk");

    if (locked) {
      for (const auto& resource : resources) {
        fixture.allocator.lockResourceGpuAddress(resource->storage());
      }
    }

    // The first pass picks a chunk, the second one queues its resources
    fixture.allocator.performTimedTasks();
    checker.check(fixture.poll().empty(), "nothing moves until the next pass");

    fixture.runTimedTasks();
    auto entries = fixture.poll();

    if (locked) {
      checker.check(entries.empty()
                      && dakt::ranges::none_of(resources,
                                               [](const auto& resource) -> bool {
                                                 return resource->storage()->flags().test(
                                                   SwvkAllocationFlag::kCanMove);
                                               }),
                    "resources with a locked address are not moved");
    } else {
      checker.check(entries.size()
                      == 1U
                      && !entries.front().changesResidency
                      && entries.front().mode
                      == SwvkAllocationModes(SwvkAllocationMode::kNoAllocation,
                                             SwvkAllocationMode::kNoFallback),
                    "the resource of one chunk is queued");

      const auto Moved = dakt::ranges::find_if(resources, [&entries](const auto& resource) -> bool {
        return entries.front().resource == resource;
      });

      TestResource&        resource  = **Moved;
      const VkDeviceMemory OldMemory = resource.memory();

      checker.check(resource.relocate(entries.front().mode)
                      && resource.memory()
                      != OldMemory
                      && resource.typeIndex()
                      == kVidmemType,
                    "it moves to another chunk");

      checker.check(dakt::ranges::none_of(resources,
                                          [OldMemory](const auto& other) -> bool {
                                            return other->memory() == OldMemory;
                                          }),
                    "which leaves the chunk empty");
    }
  }

  checkLeaks(checker);
}

void checkDefragOption(test::Checker& checker) {
  constexpr VkDeviceSize kSize   = 16U * kMib;
  constexpr usize        kChunks = 9U;

  {
    Fixture      fixture("swvk.enableMemoryDefrag = False");
    ResourceList resources = fillChunks(fixture, kSize, kChunks);
    keepPerChunk(resources, 1U);

    fixture.allocator.performTimedTasks();
    fixture.runTimedTasks();
    checker.check(fixture.poll().empty(), "defragmentation can be disabled");
  }

  checkLeaks(checker);
}

void checkEviction(test::Checker& checker) {
  // Less than eviction keeps free is left of the budget, so resources get evicted
  constexpr VkDeviceSize kBudget = 300U * kMib;
  constexpr VkDeviceSize kSize   = 16U * kMib;

  {
    fake::state().heapBudgets = {kBudget};

    Fixture                fixture;
    const Rc<TestResource> Used   = fixture.create(kSize);
    const Rc<TestResource> Unused = fixture.create(kSize);

    checker.check(Used->memory() == Unused->memory(), "both resources are in one chunk");

    fixture.allocator.performTimedTasks();
    checker.check(fixture.poll().empty(), "the first pass only demotes");

    Used->requestResidency();
    fixture.runTimedTasks();

    // The chunk is emptied as a whole, but only one of the resources is evicted
    const auto Entries = fixture.poll();
    const auto Find    = [&Entries](const Rc<TestResource>& resource) -> SwvkRelocationEntry {
      const auto Iter = dakt::ranges::find_if(
        Entries, [&resource](const auto& entry) -> bool { return entry.resource == resource; });
      return Iter != Entries.end() ? *Iter : SwvkRelocationEntry{.resource = nullptr, .mode = {}};
    };

    const SwvkRelocationEntry Evicted = Find(Unused);
    const SwvkRelocationEntry Moved   = Find(Used);

    checker.check(Entries.size()
                    == 2U
                    && Evicted.changesResidency
                    && Evicted.mode
                    == SwvkAllocationModes(SwvkAllocationMode::kNoDeviceMemory),
                  "a resource that was not used since is evicted");
    checker.check(
      Moved.resource
        == Used
        && !Moved.changesResidency
        && Moved.mode
        == SwvkAllocationModes(SwvkAllocationMode::kNoAllocation, SwvkAllocationMode::kNoFallback),
      "one that was used is only moved out of the chunk");

    checker.check(!Used->relocate(Moved.mode) && Used->typeIndex() == kVidmemType,
                  "it stays where it is if there is no other chunk");
    checker.check(Unused->relocate(Evicted.mode) && Unused->typeIndex() == kSysmemType,
                  "the evicted resource moves to system memory");

    // Using it brings it back
    Unused->requestResidency();
    const auto Back = fixture.poll();
    checker.check(Back.size()
                    == 1U
                    && Back.front().resource
                    == Unused
                    && Unused->relocate(Back.front().mode)
                    && Unused->typeIndex()
                    == kVidmemType,
                  "it moves back to video memory when it is used");
  }

  checkLeaks(checker);

  {
    // Resources with memory of their own are looked at as well
    constexpr VkDeviceSize kLarge = 100U * kMib;
    fake::state().heapBudgets     = {kBudget};

    Fixture                fixture;
    const Rc<TestResource> InChunk = fixture.create(kSize);
    const Rc<TestResource> Large   = fixture.create(kLarge);
    checker.check(Large->storage()->flags().test(SwvkAllocationFlag::kOwnsMemory),
                  "the large resource has memory of its own");

    // Passes look at: dedicated and chunk, chunk and dedicated
    fixture.allocator.performTimedTasks();
    InChunk->requestResidency();
    fixture.runTimedTasks();

    const auto Entries = fixture.poll();
    checker.check(
      Entries.size() == 1U && Entries.front().resource == Large && Entries.front().changesResidency,
      "a resource with memory of its own is evicted");
  }

  checkLeaks(checker);
}

void checkPendingRelocation(test::Checker& checker) {
  uint32t alive = 0U;

  {
    const Rc<SwvkDevice> Device = fake::createDevice({});

    {
      SwvkMemoryAllocator allocator(Device.ptr());

      {
        const auto Resource = makeRc<TestResource>(allocator, kMib, alive);
        Resource->setResidency(SwvkResourceResidency::kEvicted);
        Resource->requestResidency();
      }

      checker.check(alive == 1U, "a queued resource is kept alive");
    }

    checker.check(alive == 0U && fake::state().empty(),
                  "the allocator lets go of queued resources when it is destroyed");
  }

  checkLeaks(checker);
}

auto run() -> int {
  test::Checker checker;

  fake::install();

  checkCounting(checker);
  checkTracking(checker);
  checkTracker(checker);
  checkResidency(checker);
  checkRelocationList(checker);
  checkDefragmentation(checker, false);
  checkDefragmentation(checker, true);
  checkDefragOption(checker);
  checkEviction(checker);
  checkPendingRelocation(checker);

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
