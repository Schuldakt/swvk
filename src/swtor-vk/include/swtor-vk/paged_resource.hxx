/// @file paged_resource.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Base class of memory-backed resources, with use counting and residency tracking
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_PAGED_RESOURCE_HXX
#define SWVK_SWTOR_VK_PAGED_RESOURCE_HXX

#include <core/config>

#include <array>
#include <atomic>
#include <exception>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/memory.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Resource residency status
enum class SwvkResourceResidency : uint8t {
  kResident           = 0U, ///< Resource is resident in desired memory type
  kResidentSuboptimal = 1U, ///< Resource is in device-local memory, but not the desired type
  kDemoted            = 2U, ///< Resource is likely unused and may get evicted
  kDemotedSuboptimal  = 3U, ///< Resource is likely unused and may get evicted
  kEvicted            = 4U, ///< Resource got evicted to system memory
  kPromoted           = 5U, ///< Resource is enqueued to be moved to preferred memory
};

/// @brief Paged resource
///
/// Base class for memory-backed resources. Upstream declares it in @c dxvk_sparse.h, where it
/// also gives access to a sparse page table; sparse binding is not part of this port.
///
/// One 64-bit counter holds the reference count and, above it, one use count per kind of
/// access, so that a reference and the access it stands for are taken and dropped in one atomic
/// step.
class SwvkPagedResource {

  public:
    explicit SwvkPagedResource(SwvkMemoryAllocator& allocator) noexcept
        : m_allocator(&allocator)
        , m_cookie(++cookieCounter) {}

    virtual ~SwvkPagedResource()                                   = default;

    SwvkPagedResource(const SwvkPagedResource&)                    = delete;
    SwvkPagedResource(SwvkPagedResource&&)                         = delete;
    auto operator=(const SwvkPagedResource&) -> SwvkPagedResource& = delete;
    auto operator=(SwvkPagedResource&&) -> SwvkPagedResource&      = delete;

    /// @brief Queries resource cookie
    /// @returns Resource cookie
    [[nodiscard]] auto cookie() const noexcept -> uint64t { return m_cookie; }

    /// @brief Increments reference count
    DAKTLIB_ALWAYS_INLINE void incRef() noexcept { acquire(SwvkAccess::kNone); }

    /// @brief Decrements reference count
    DAKTLIB_ALWAYS_INLINE void decRef() { release(SwvkAccess::kNone); }

    /// @brief Acquires resource with given access
    ///
    /// Atomically increments both the reference count as well as the use count for the given
    /// access.
    DAKTLIB_ALWAYS_INLINE void acquire(SwvkAccess access) noexcept {
      m_use_count.fetch_add(getIncrement(access));
    }

    /// @brief Releases resource with given access
    ///
    /// Atomically decrements both the reference count as well as the use count for the given
    /// access. Destroys the resource with its last reference.
    DAKTLIB_ALWAYS_INLINE void release(SwvkAccess access) {
      const uint64t Increment = getIncrement(access);
      const uint64t Remaining = m_use_count.fetch_sub(Increment);

      if (Remaining == Increment) [[unlikely]] {
        delete this;
      }
    }

    /// @brief Converts reference type
    /// @param from Old access type
    /// @param to New access type
    DAKTLIB_ALWAYS_INLINE void convertRef(SwvkAccess from, SwvkAccess to) noexcept {
      // Wraps around for a conversion to a lower access, which subtracts
      const uint64t Increment = getIncrement(to) - getIncrement(from);

      if (Increment != 0U) {
        m_use_count.fetch_add(Increment);
      }
    }

    /// @brief Checks whether resource is in use
    ///
    /// Returns @c true if there are pending accesses to the resource by the GPU matching the
    /// given access type. Note that checking for reads will also return @c true if the resource
    /// is being written to.
    /// @param access Access type to check for
    /// @returns @c true if the resource is in use
    [[nodiscard]] DAKTLIB_ALWAYS_INLINE auto isInUse(SwvkAccess access) const noexcept -> bool {
      return m_use_count.load() >= getIncrement(access);
    }

    /// @brief Tries to acquire reference
    ///
    /// If the reference count is zero at the time this is called, the method will fail,
    /// otherwise the reference count will be incremented by one. This is useful to safely obtain
    /// a pointer from a look-up table that does not own references.
    /// @returns The resource, or null if it is being destroyed
    [[nodiscard]] auto tryAcquire() noexcept -> Rc<SwvkPagedResource> {
      const uint64t Increment = getIncrement(SwvkAccess::kNone);
      uint64t       refCount  = m_use_count.load();

      while (refCount != 0U) {
        if (m_use_count.compare_exchange_strong(refCount, refCount + Increment)) {
          return Rc<SwvkPagedResource>::unsafeCreate(this);
        }
      }

      return nullptr;
    }

    /// @brief Queries tracking ID
    ///
    /// Used to determine when a resource has last been used.
    /// @returns Tracking ID
    [[nodiscard]] auto getTrackId() const noexcept -> uint64t { return m_track_id >> 1U; }

    /// @brief Sets tracked command list ID
    ///
    /// Used to work out if a resource has been used in the current command list and optimize
    /// certain transfer operations.
    /// @param trackingId Tracking ID
    /// @param access Tracked access
    /// @returns @c true if the tracking ID was updated, or @c false if the resource was already
    ///          tracked with the same ID.
    auto trackId(uint64t trackingId, SwvkAccess access) noexcept -> bool {
      // Encode write access in the least significant bit
      const uint64t TrackId = (trackingId << 1U) + (access >= SwvkAccess::kWrite ? 1U : 0U);

      if (TrackId <= m_track_id) {
        return false;
      }

      m_track_id = TrackId;
      return true;
    }

    /// @brief Checks whether a resource has been tracked
    /// @param trackingId Current tracking ID
    /// @param access Destination access
    /// @returns @c true if the resource has been used in a way that prevents reordering commands
    ///          with the given resource access.
    [[nodiscard]] auto isTracked(uint64t trackingId, SwvkAccess access) const noexcept -> bool {
      // We actually want to check for read access here so that this check only fails if the
      // resource hasn't been used or if both accesses are read-only.
      return m_track_id >= (trackingId << 1U) + (access != SwvkAccess::kWrite ? 1U : 0U);
    }

    /// @brief Resets tracking
    ///
    /// Marks the resource as unused in the current command list. Should be done when assigning
    /// new backing storage.
    void resetTracking() noexcept { m_track_id = 0U; }

    /// @brief Checks whether the buffer has been used for gfx stores
    /// @returns @c true if any graphics pipeline has written this resource via transform
    ///          feedback or a storage descriptor.
    [[nodiscard]] auto hasGfxStores() const noexcept -> bool { return m_has_gfx_stores; }

    /// @brief Tracks graphics pipeline side effects
    ///
    /// Must be called whenever the resource is written via graphics pipeline storage descriptors
    /// or transform feedback.
    /// @returns @c true if side effects were already tracked.
    auto trackGfxStores() noexcept -> bool { return dakt::exchange(m_has_gfx_stores, true); }

    /// @brief Requests eviction
    ///
    /// If the resource is currently resident, this will update its status to @c kDemoted and
    /// return @c false. If the status is already @c kDemoted, then this will return @c true,
    /// indicating that the resource has not been used since the last call.
    /// @returns @c true if the resource can be evicted
    auto requestEviction() noexcept -> bool {
      SwvkResourceResidency status = m_residency.load();

      if (status
          == SwvkResourceResidency::kResident
          || status
          == SwvkResourceResidency::kResidentSuboptimal) {
        const SwvkResourceResidency NewStatus = status == SwvkResourceResidency::kResident
                                                  ? SwvkResourceResidency::kDemoted
                                                  : SwvkResourceResidency::kDemotedSuboptimal;

        if (m_residency.compare_exchange_strong(status, NewStatus)) {
          return false;
        }
      }

      return status
             == SwvkResourceResidency::kDemoted
             || status
             == SwvkResourceResidency::kDemotedSuboptimal;
    }

    /// @brief Requests the resource to be made resident
    ///
    /// If the resource has been demoted, its status will be changed back to @c kResident so that
    /// it will not be evicted. Otherwise, if the resource has already been evicted, it will be
    /// queued up to be streamed back into video memory.
    void requestResidency() {
      SwvkResourceResidency status = m_residency.load();

      if (status == SwvkResourceResidency::kResident) [[likely]] {
        return;
      }

      // A failed exchange loads the current status, which is then looked at again
      while (true) {
        switch (status) {
          case SwvkResourceResidency::kDemoted:
          case SwvkResourceResidency::kDemotedSuboptimal:
            {
              const SwvkResourceResidency NewStatus =
                status == SwvkResourceResidency::kDemoted
                  ? SwvkResourceResidency::kResident
                  : SwvkResourceResidency::kResidentSuboptimal;

              if (m_residency.compare_exchange_strong(status, NewStatus)) {
                return;
              }
            }
            break;

          case SwvkResourceResidency::kResidentSuboptimal:
          case SwvkResourceResidency::kEvicted:
            {
              SwvkAllocationModes mode(SwvkAllocationMode::kNoFallback);

              if (status == SwvkResourceResidency::kResidentSuboptimal) {
                mode.set(SwvkAllocationMode::kNoSuballocation);
              }

              if (m_residency.compare_exchange_strong(status, SwvkResourceResidency::kPromoted)) {
                m_allocator->requestMakeResident(this, mode);
                return;
              }
            }
            break;

          case SwvkResourceResidency::kResident:
          case SwvkResourceResidency::kPromoted: return;
        }
      }
    }

    /// @brief Reverts residency status to evicted on relocation failure
    ///
    /// Only has an effect if the current residency status is @c kPromoted.
    void revertResidency() noexcept {
      SwvkResourceResidency status = m_residency.load();

      if (status == SwvkResourceResidency::kPromoted) {
        m_residency.compare_exchange_strong(status, SwvkResourceResidency::kEvicted);
      }
    }

    /// @brief Allocates new backing storage with constraints
    /// @param mode Allocation mode flags to control behaviour. When relocating the resource to a
    ///             preferred memory type, @c kNoFallback should be set, when defragmenting device
    ///             memory then @c kNoAllocation should also be set.
    /// @returns The new allocation, or null if none was created
    [[nodiscard]] virtual auto relocateStorage(SwvkAllocationModes mode)
      -> Rc<SwvkResourceAllocation>                                = 0;

    /// @brief Sets debug name for the backing resource
    ///
    /// The caller @e must ensure that the backing resource is not being swapped out at the same
    /// time. This may also be ignored for certain types of resources for performance reasons,
    /// and has no effect if the device does not have debug layers enabled.
    /// @param name New debug name
    virtual void setDebugName(const char* name)                    = 0;

    /// @brief Retrieves debug name
    ///
    /// May return an empty string if debug support is disabled.
    /// @returns The resource debug name
    [[nodiscard]] virtual auto getDebugName() const -> const char* = 0;

  protected:
    /// @returns The allocator that backs this resource
    [[nodiscard]] auto allocator() const noexcept -> SwvkMemoryAllocator* { return m_allocator; }

    /// @brief Updates residency status
    ///
    /// Must be called whenever the backing storage for a residency-tracked resource changes.
    /// @param residency New residency status
    void updateResidencyStatus(SwvkResourceResidency residency) noexcept {
      m_residency.store(residency);
    }

  private:
    /// Bits of the use counter that each access kind gets
    static constexpr uint32t            kAccessBits      = 20U;

    SwvkMemoryAllocator*                m_allocator      = nullptr;

    dakt::atomic<uint64t>               m_use_count      = {0U};
    uint64t                             m_track_id       = 0U;
    uint64t                             m_cookie         = 0U;

    dakt::atomic<SwvkResourceResidency> m_residency      = {SwvkResourceResidency::kResident};

    bool                                m_has_gfx_stores = false;

    [[nodiscard]] static constexpr auto getIncrement(SwvkAccess access) noexcept -> uint64t {
      return uint64t{1U} << (static_cast<uint32t>(access) * kAccessBits);
    }

    /// Source of the cookies, which are unique among all resources of the process
    static inline dakt::atomic<uint64t> cookieCounter = {0U};
};

namespace detail {

/// @brief Gives up a tracked reference that was taken with @p Access
/// @tparam Access The access the reference stands for
template <SwvkAccess Access> void releaseTrackedResource(void* object) noexcept {
  auto* pResource = static_cast<SwvkPagedResource*>(object);

  try {
    if (Access != SwvkAccess::kMove) {
      pResource->requestResidency();
    }

    pResource->release(Access);
  } catch (...) {
    // Nothing above can fail short of running out of memory while queueing a relocation
    dakt::terminate();
  }
}

/// @brief The release function for each access kind, indexed by its value
inline constexpr dakt::array<SwvkObjectTracker::ReleaseFn, kAccessCount> kReleaseTrackedResource = {
 &releaseTrackedResource<SwvkAccess::kNone>,
 &releaseTrackedResource<SwvkAccess::kRead>,
 &releaseTrackedResource<SwvkAccess::kWrite>,
 &releaseTrackedResource<SwvkAccess::kMove>,
};

} // namespace detail

/// @brief Keeps a resource alive, and marked as in use for an access, until a tracker is cleared
///
/// Takes a new reference to the resource. Replaces upstream's @c DxvkResourceRef.
/// @param tracker The tracker, usually that of a command list
/// @param resource The resource
/// @param access How the GPU accesses the resource
inline void
trackResource(SwvkObjectTracker& tracker, SwvkPagedResource* resource, SwvkAccess access) {
  resource->acquire(access);
  tracker.track(resource, detail::kReleaseTrackedResource[static_cast<usize>(access)]);
}

/// @brief Hands a reference to a resource over to a tracker, marked as in use for an access
/// @tparam T Resource type derived from @ref SwvkPagedResource
/// @param tracker The tracker, usually that of a command list
/// @param resource The reference. It is null afterwards.
/// @param access How the GPU accesses the resource
template <typename T>
void trackResource(SwvkObjectTracker& tracker, Rc<T>&& resource, SwvkAccess access) {
  // The release function gets the address of the base class back
  SwvkPagedResource* pResource = dakt::move(resource).unsafeExtract();

  pResource->convertRef(SwvkAccess::kNone, access);
  tracker.track(pResource, detail::kReleaseTrackedResource[static_cast<usize>(access)]);
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_PAGED_RESOURCE_HXX
