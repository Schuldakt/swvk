/// @file flush.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief GPU flush heuristic
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>

#include <util/flush.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

GpuFlushTracker::GpuFlushTracker(GpuFlushType maxAllowed)
    : m_max_type(maxAllowed) {
}

auto GpuFlushTracker::considerFlush(GpuFlushType flushType,
                                    uint64t      chunkId,
                                    uint32t      lastCompleteSubmissionId,
                                    uint64t      estimatedCost) -> bool {
  constexpr uint32t kMinPendingSubmissions = 2U;

  constexpr uint32t kMinChunkCount         = 3U;
  constexpr uint32t kMaxChunkCount         = 20U;

  // Do not flush if there is nothing to flush
  const auto ChunkCount                    = static_cast<uint32t>(chunkId - m_last_flush_chunk_id);

  if (ChunkCount == 0U) {
    return false;
  }

  // Deliberately ignore cost heuristic if we're not categorically ignoring submission requests
  // anyway, since we should never submit enough to time out with the chunk-based heuristic.
  if (flushType > m_max_type) {
    return estimatedCost >= GpuCostEstimate::kMaxCostPerSubmission;
  }

  // The next hint that knows more about the commands decides about missed flushes, so this neither
  // looks at them nor adds one
  if (flushType == GpuFlushType::kImplicitCapacityHint) {
    return ChunkCount >= kMaxChunkCount;
  }

  // Take any earlier missed flush with a stronger hint into account, so that we still flush those
  // as soon as possible. Ignore synchronization commands since they will either perform a flush
  // or not need it at all.
  flushType = dakt::min(flushType, m_last_missed_type);

  if (flushType != GpuFlushType::kImplicitSynchronization) {
    m_last_missed_type = flushType;
  }

  // Heuristic shared by weak hints and synchronization commands
  const auto FlushForPendingSubmissions = [&] -> bool {
    // If the GPU is about to go idle, flush aggressively. This may be required if the application
    // is spinning on a query or resource.
    const auto PendingSubmissions =
      static_cast<uint32t>(m_last_flush_submission_id - lastCompleteSubmissionId);

    if (PendingSubmissions < kMinPendingSubmissions) {
      return true;
    }

    // Use the number of pending submissions to decide whether to flush. Other than ignoring the
    // minimum chunk count condition, we should treat this the same as weak hints to avoid
    // unnecessary synchronization.
    const uint32t Threshold = dakt::min(kMaxChunkCount, PendingSubmissions * kMinChunkCount);
    return ChunkCount >= Threshold;
  };

  switch (flushType) {
    case GpuFlushType::kExplicitFlush:
      // This shouldn't really be called for explicit flushes, but handle them anyway for the sake
      // of completeness
      return true;

    case GpuFlushType::kImplicitStrongHint:
      // Flush aggressively with a strong hint to reduce readback latency.
      return ChunkCount >= kMinChunkCount;

    case GpuFlushType::kImplicitWeakHint:
      // Aim for a higher number of chunks per submission with a weak hint in order to avoid
      // submitting too often.
      return ChunkCount >= 2U * kMinChunkCount && FlushForPendingSubmissions();

    case GpuFlushType::kImplicitSynchronization: return FlushForPendingSubmissions();

    case GpuFlushType::kImplicitCapacityHint   :
    case GpuFlushType::kNone                   : return false;
  }

  // Should be unreachable
  return false;
}

void GpuFlushTracker::notifyFlush(uint64t chunkId, uint64t submissionId) {
  m_last_missed_type         = GpuFlushType::kNone;

  m_last_flush_chunk_id      = chunkId;
  m_last_flush_submission_id = submissionId;
}

DAKTLIB_END_NAMESPACE_SWVK
