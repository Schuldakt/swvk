/// @file flush_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares GpuFlushTracker with the DXVK original over many call sequences
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <span>

#include <support/check.hxx>
#include <util/flush.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief The upstream tracker, kept in its original control flow as the reference
class UpstreamTracker {
  public:
    explicit UpstreamTracker(GpuFlushType maxType)
        : m_max_type(maxType) {}

    [[nodiscard]] auto getPendingType() const -> GpuFlushType { return m_last_missed_type; }

    auto               considerFlush(GpuFlushType flushType,
                                     uint64t      chunkId,
                                     uint32t      lastCompleteSubmissionId,
                                     uint64t      estimatedCost) -> bool {
      constexpr uint32t kMinPendingSubmissions = 2U;
      constexpr uint32t kMinChunkCount         = 3U;
      constexpr uint32t kMaxChunkCount         = 20U;

      const auto        ChunkCount = static_cast<uint32t>(chunkId - m_last_flush_chunk_id);

      if (ChunkCount == 0U) {
        return false;
      }

      if (flushType > m_max_type) {
        return estimatedCost >= GpuCostEstimate::kMaxCostPerSubmission;
      }

      flushType = dakt::min(flushType, m_last_missed_type);

      if (flushType != GpuFlushType::kImplicitSynchronization) {
        m_last_missed_type = flushType;
      }

      switch (flushType) {
        case GpuFlushType::kExplicitFlush     : return true;

        case GpuFlushType::kImplicitStrongHint: return ChunkCount >= kMinChunkCount;

        case GpuFlushType::kImplicitWeakHint:
          if (ChunkCount < 2U * kMinChunkCount) {
            return false;
          }
          [[fallthrough]];

        case GpuFlushType::kImplicitSynchronization:
          {
            const auto PendingSubmissions =
              static_cast<uint32t>(m_last_flush_submission_id - lastCompleteSubmissionId);

            if (PendingSubmissions < kMinPendingSubmissions) {
              return true;
            }

            const uint32t Threshold =
              dakt::min(kMaxChunkCount, PendingSubmissions * kMinChunkCount);
            return ChunkCount >= Threshold;
          }

        // Upstream does not have the first one, see checkCapacityHint
        case GpuFlushType::kImplicitCapacityHint:
        case GpuFlushType::kNone                : return false;
      }

      return false;
    }

    void notifyFlush(uint64t chunkId, uint64t submissionId) {
      m_last_missed_type         = GpuFlushType::kNone;
      m_last_flush_chunk_id      = chunkId;
      m_last_flush_submission_id = submissionId;
    }

  private:
    GpuFlushType m_max_type;
    GpuFlushType m_last_missed_type         = GpuFlushType::kNone;
    uint64t      m_last_flush_chunk_id      = 0U;
    uint64t      m_last_flush_submission_id = 0U;
};

constexpr auto kTypes = dakt::to_array<GpuFlushType>({
 GpuFlushType::kExplicitFlush,
 GpuFlushType::kImplicitSynchronization,
 GpuFlushType::kImplicitStrongHint,
 GpuFlushType::kImplicitWeakHint,
 GpuFlushType::kNone,
});

/// @brief Deterministic pseudo-random sequence
class Lcg {
  public:
    [[nodiscard]] constexpr auto next(uint32t bound) noexcept -> uint32t {
      constexpr uint32t kMultiplier = 1'664'525U;
      constexpr uint32t kIncrement  = 1'013'904'223U;
      constexpr uint32t kShift      = 8U;

      m_state                       = (m_state * kMultiplier) + kIncrement;
      return (m_state >> kShift) % bound;
    }

  private:
    uint32t m_state = 1U;
};

/// @brief A full piece of the command stream only counts if the command list is long
void checkCapacityHint(test::Checker& checker) {
  constexpr uint64t kStrongLimit = 3U;
  constexpr uint64t kLimit       = 20U;

  GpuFlushTracker   tracker(GpuFlushType::kImplicitCapacityHint);

  // Upstream would submit at the next occasion after this
  checker.check(!tracker.considerFlush(GpuFlushType::kImplicitStrongHint, 1U, 0U, 0U),
                "too early for a strong hint");

  for (uint64t chunk = 2U; chunk < kLimit; chunk++) {
    checker.check(!tracker.considerFlush(GpuFlushType::kImplicitCapacityHint, chunk, 0U, 0U),
                  "not in the middle of a render pass");
  }

  checker.check(tracker.getPendingType() == GpuFlushType::kImplicitStrongHint,
                "the missed hint is still there");
  checker.check(tracker.considerFlush(GpuFlushType::kImplicitWeakHint, kStrongLimit, 0U, 0U),
                "a hint at a better place makes up for it");
  checker.check(tracker.considerFlush(GpuFlushType::kImplicitCapacityHint, kLimit, 0U, 0U),
                "a long command list");

  GpuFlushTracker tiled(GpuFlushType::kImplicitStrongHint);
  checker.check(!tiled.considerFlush(GpuFlushType::kImplicitCapacityHint, kLimit, 0U, 0U),
                "never where render passes must not be split");
}

auto run() -> int {
  constexpr uint32t kSequences    = 400U;
  constexpr uint32t kSteps        = 250U;
  constexpr uint32t kMaxChunkStep = 4U;
  constexpr uint32t kCostChoices  = 3U;
  constexpr uint64t kHalfCost     = GpuCostEstimate::kMaxCostPerSubmission / 2U;

  test::Checker     checker;
  Lcg               lcg;

  checkCapacityHint(checker);

  for (uint32t sequence = 0U; sequence < kSequences; sequence++) {
    const GpuFlushType MaxType = dakt::span(kTypes)[lcg.next(static_cast<uint32t>(kTypes.size()))];

    GpuFlushTracker    ported(MaxType);
    UpstreamTracker    upstream(MaxType);

    uint64t            chunkId     = 0U;
    uint64t            submissions = 0U;
    uint32t            completed   = 0U;

    for (uint32t step = 0U; step < kSteps; step++) {
      const GpuFlushType Type  = dakt::span(kTypes)[lcg.next(static_cast<uint32t>(kTypes.size()))];
      const uint64t      Cost  = kHalfCost * lcg.next(kCostChoices);

      chunkId                 += lcg.next(kMaxChunkStep);

      // The GPU finishes submissions at its own pace, never ahead of what was submitted
      if (completed < submissions && lcg.next(2U) == 0U) {
        completed += 1U;
      }

      const bool bPorted   = ported.considerFlush(Type, chunkId, completed, Cost);
      const bool bUpstream = upstream.considerFlush(Type, chunkId, completed, Cost);

      checker.check(bPorted == bUpstream, "considerFlush");
      checker.check(ported.getPendingType() == upstream.getPendingType(), "getPendingType");

      if (bPorted) {
        submissions += 1U;
        ported.notifyFlush(chunkId, submissions);
        upstream.notifyFlush(chunkId, submissions);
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
