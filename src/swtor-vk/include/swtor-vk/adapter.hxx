/// @file adapter.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief A physical Vulkan device
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_ADAPTER_HXX
#define SWVK_SWTOR_VK_ADAPTER_HXX

#include <core/config>

#include <array>
#include <atomic>
#include <optional>
#include <string>

#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/format.hxx>
#include <util/thread.hxx>
#include <util/time.hxx>
#include <util/version.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;
class SwvkInstance;

/// @brief GPU vendors
/// @details Based on PCIID
enum class SwvkGpuVendor : uint16t {
  kAmd    = 0x1002,
  kNvidia = 0x10DE,
  kIntel  = 0x8086,
};

/// @brief Adapter memory heap info
///
/// Stores info about a heap, and the amount of memory allocated from it by the app.
struct SwvkAdapterMemoryHeapInfo {
    VkMemoryHeapFlags heapFlags       = 0U;
    VkDeviceSize      heapSize        = 0U;
    VkDeviceSize      memoryBudget    = 0U;
    VkDeviceSize      memoryAllocated = 0U;
};

/// @brief Adapter memory info
///
/// Stores properties and allocation info of each available heap.
struct SwvkAdapterMemoryInfo {
    uint32t                                                     heapCount = 0U;
    dakt::array<SwvkAdapterMemoryHeapInfo, VK_MAX_MEMORY_HEAPS> heaps     = {};
};

/// @brief Adapter info
struct SwvkAdapterInfo {
    /// Vendor ID. Should be a PCI ID.
    uint32t vendorId                = 0U;
    /// Device ID. Vendor-specific.
    uint32t deviceId                = 0U;
    /// Device type
    VkPhysicalDeviceType deviceType = VK_PHYSICAL_DEVICE_TYPE_OTHER;
    /// Device name
    dakt::string deviceName;
    /// Device UUID
    dakt::array<uint8t, VK_UUID_SIZE> deviceUuid  = {};
    /// Device LUID. Only meaningful when @c luidIsValid is set.
    dakt::array<uint8t, VK_LUID_SIZE> deviceLuid  = {};
    bool                              luidIsValid = false;
    /// Driver ID
    VkDriverId driverId                           = VK_DRIVER_ID_MAX_ENUM;
    /// Driver name and info string
    dakt::string driverName;
    dakt::string driverInfo;
    /// Encoded driver version, see @ref SwvkDeviceCapabilities::decodeDriverVersion
    uint32t driverVersion     = 0U;
    /// Size of the largest device-local memory heap
    VkDeviceSize deviceMemory = 0U;
    /// Total size of the heaps that are not device-local
    VkDeviceSize systemMemory = 0U;
};

/// @brief Adapter
///
/// Corresponds to a physical device in Vulkan. Provides methods to query its properties and to
/// create a device from it.
class SwvkAdapter : public RcObject {

  public:
    SwvkAdapter(SwvkInstance& instance, VkPhysicalDevice handle);

    /// @returns The instance functions of the instance the adapter belongs to
    [[nodiscard]] auto vki() const noexcept -> const Rc<vk::InstanceFn>&;

    [[nodiscard]] auto handle() const noexcept -> VkPhysicalDevice { return m_handle; }

    /// @returns Device and driver info. Queried once, when the adapter is created.
    [[nodiscard]] auto info() const noexcept -> const SwvkAdapterInfo& { return m_info; }

    [[nodiscard]] auto memoryProperties() const noexcept
      -> const VkPhysicalDeviceMemoryProperties& {
      return m_capabilities.getMemoryInfo().core.memoryProperties;
    }

    /// @brief Checks whether the adapter can be used with the backend
    /// @returns Nothing if it can, or the reason why it cannot
    [[nodiscard]] auto checkCompatibility() -> dakt::optional<dakt::string> {
      return m_capabilities.checkCompatibility();
    }

    /// @brief Retrieves memory heap info
    ///
    /// Returns properties of all available memory heaps, both device-local and non-local heaps,
    /// and the amount of memory allocated from those heaps by processes.
    [[nodiscard]] auto getMemoryHeapInfo() -> SwvkAdapterMemoryInfo;

    /// @brief Queries format feature support
    [[nodiscard]] auto getFormatFeatures(VkFormat format) const -> SwvkFormatFeatures;

    /// @brief Queries format limits
    /// @returns The limits, or nothing if the combination in @p query is not supported
    [[nodiscard]] auto getFormatLimits(const SwvkFormatQuery& query) const
      -> dakt::optional<SwvkFormatLimits>;

    /// @brief Creates a device
    ///
    /// Tries again in a safe mode that leaves out problematic extensions if the first attempt
    /// fails. Throws @ref SwvkError if that fails as well.
    [[nodiscard]] auto createDevice() -> Rc<SwvkDevice>;

    /// @brief Registers heap memory allocation
    ///
    /// Updates memory alloc info accordingly.
    /// @param heap Index of the heap
    /// @param allocated Allocated size delta
    /// @param used Used size delta
    void notifyMemoryStats(uint32t heap, int64t allocated, int64t used) noexcept;

    /// @brief Tests if the driver matches certain criteria
    /// @param driver Driver ID
    /// @param minVer Match versions starting with this one. An empty version matches all.
    /// @param maxVer Match versions lower than this one. An empty version matches all.
    [[nodiscard]] auto
    matchesDriver(VkDriverId driver, Version minVer, Version maxVer) const noexcept -> bool;

    /// @copybrief matchesDriver(VkDriverId, Version, Version) const
    [[nodiscard]] auto matchesDriver(VkDriverId driver) const noexcept -> bool;

    /// @brief Checks whether this is a UMA system
    ///
    /// Basically tries to determine whether this is an integrated GPU, and tries to be somewhat
    /// robust against all sorts of virtual GPUs: every memory heap has to be device-local.
    [[nodiscard]] auto isUnifiedMemoryArchitecture() const noexcept -> bool;

  private:
    /// @brief Memory stats of one heap, updated by the memory allocator
    struct MemoryStats {
        dakt::atomic<uint64t> allocated = {0U};
        dakt::atomic<uint64t> used      = {0U};
    };

    SwvkInstance*                                             m_instance = nullptr;
    VkPhysicalDevice                                          m_handle   = VK_NULL_HANDLE;

    SwvkDeviceCapabilities                                    m_capabilities;
    SwvkAdapterInfo                                           m_info;

    dakt::array<MemoryStats, VK_MAX_MEMORY_HEAPS>             m_memory_stats = {};

    Mutex                                                     m_mem_budget_lock;
    HighResolutionClock::time_point                           m_mem_budget_time;
    dakt::optional<VkPhysicalDeviceMemoryBudgetPropertiesEXT> m_mem_budget;

    [[nodiscard]] auto createDevice(bool safeMode) -> Rc<SwvkDevice>;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_ADAPTER_HXX
