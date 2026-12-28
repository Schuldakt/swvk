/// @file flush.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief GPU flush heuristic
/// @version 0.1
/// @date 2026-12-23

#ifndef SWVK_UTIL_FLUSH_HXX
#define SWVK_UTIL_FLUSH_HXX

#include <core/config>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief GPU cost estimate for various operations
///
/// These provide only a very rough estimate for GPU execution times, which can be useful to avoid
/// GPU time-outs in some situations.
struct GpuCostEstimate {
    /// Assume that compute dispatches are much more expensive than draws regardless of workgroup
    /// counts. This is not always true, but may help account for immediate synchronization or
    /// complex shaders that we do not generally have any up-front knowledge about.
    static constexpr uint64t kDispatch             = 4U;
    static constexpr uint64t kDispatchIndirect     = 5U;

    /// Assume a high base cost per render pass. We're not counting draws in order to avoid
    /// splitting passes on tiling GPUs, and draw costs can vary wildly anyway.
    static constexpr uint64t kRenderPass           = 10U;

    /// Transfer cost can vary wildly, but so do uses cases. Just assume a low cost, especially
    /// since synchronization on back-to-back transfers is unlikely to be necessary.
    static constexpr uint64t kTransfer             = 2U;

    /// Cost threshold at which submissions are always preferred
    static constexpr uint64t kMaxCostPerSubmission = 1'500U;
};

/// @brief GPU context flush type
enum class GpuFlushType : uint32t {
  /// Flush or Present called by application
  kExplicitFlush           = 0,

  /// Function that requires GPU synchronization and may require a flush called by application
  kImplicitSynchronization = 1,

  /// GPU command that applications are likely to synchronize with soon has been recorded into the
  /// command list
  kImplicitStrongHint      = 2,

  /// GPU commands have been recorded and a flush should be performed if the current command list is
  /// large enough
  kImplicitWeakHint        = 3,

  /// The command stream has grown at a place that says nothing about the commands, most likely
  /// between two draws of a render pass. A flush ends that pass and begins another one, so it is
  /// only worth it for a long command list. Upstream has a weak hint here.
  kImplicitCapacityHint    = 4,

  /// No flush. Must be the highest enum value
  kNone                    = ~0U,
};

/// @brief GPU flush tracker
///
/// Helper class that implements a context flush heuristic for various scenarios.
class GpuFlushTracker {

  public:
    explicit GpuFlushTracker(GpuFlushType maxAllowed);

    /// @brief Queries type of last missed submission request
    ///
    /// If @c considerFlush has returned @c false, the strongest request type will be tracked so
    /// that a submission can be performed as soon as the corresponding heuristic allows it.
    /// @returns Missed submission request type, or @c GpuFlushType::kNone if no submission request
    ///          has been missed.
    [[nodiscard]] auto getPendingType() const -> GpuFlushType { return m_last_missed_type; }

    /// @brief Checks whether a context flush should be performed
    ///
    /// Note that this modifies internal state, and depending on the flush type, this may influence
    /// the decision for future flushes.
    /// @param [in] flushType Flush type
    /// @param [in] chunkId GPU command sequence number
    /// @param [in] lastCompleteSubmissionId Last completed command submission ID
    /// @param [in] estimatedCost Estimated submission cost
    /// @returns @c true if a flush should be performed
    auto considerFlush(GpuFlushType flushType,
                       uint64t      chunkId,
                       uint32t      lastCompleteSubmissionId,
                       uint64t      estimatedCost) -> bool;

    /// @brief Notifies tracker about a context flush
    ///
    /// @param [in] chunkId GPU command sequence number
    /// @param [in] submissionId Command submission ID
    void notifyFlush(uint64t chunkId, uint64t submissionId);

  private:
    GpuFlushType m_max_type                 = GpuFlushType::kImplicitWeakHint;
    GpuFlushType m_last_missed_type         = GpuFlushType::kNone;

    uint64t      m_last_flush_chunk_id      = 0ULL;
    uint64t      m_last_flush_submission_id = 0ULL;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_FLUSH_HXX