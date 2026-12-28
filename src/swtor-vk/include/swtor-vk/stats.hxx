/// @file stats.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Counters for rendering statistics
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_STATS_HXX
#define SWVK_SWTOR_VK_STATS_HXX

#include <core/config>

#include <array>
#include <span>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Named stat counters
///
/// Enumerates available stat counters. Used together with @ref SwvkStatCounters.
enum class SwvkStatCounter : uint8t {
  kCmdDrawCalls,            ///< Number of draw calls
  kCmdDrawsMerged,          ///< Number of unique draws, minus draw calls
  kCmdDispatchCalls,        ///< Number of compute calls
  kCmdRenderPassCount,      ///< Number of render passes
  kCmdBarrierCount,         ///< Number of pipeline barriers
  kPipeCountGraphics,       ///< Number of graphics pipelines
  kPipeCountLibrary,        ///< Number of graphics shader libraries
  kPipeCountCompute,        ///< Number of compute pipelines
  kPipeTasksDone,           ///< Number of finished compiler tasks
  kPipeTasksTotal,          ///< Number of compiler tasks
  kQueueSubmitCount,        ///< Number of command buffer submissions
  kQueuePresentCount,       ///< Number of present calls / frames
  kGpuSyncCount,            ///< Number of GPU synchronizations
  kGpuSyncTicks,            ///< Time spent waiting for GPU
  kGpuIdleTicks,            ///< GPU idle time in microseconds
  kCsSyncCount,             ///< CS thread synchronizations
  kCsSyncTicks,             ///< Time spent waiting on CS
  kCsIdleTicks,             ///< CS thread idle time in microseconds
  kCsChunkCount,            ///< Submitted CS chunks
  kDescriptorPoolCount,     ///< Descriptor pool count
  kDescriptorSetCount,      ///< Descriptor sets allocated
  kDescriptorHeapCount,     ///< Number of descriptor heaps created
  kDescriptorHeapSize,      ///< Amount of descriptor memory allocated
  kDescriptorHeapUsed,      ///< Amount of descriptor memory used
  kDescriptorCopyBusyTicks, ///< Descriptor copy busy time in microseconds
};

/// @brief Number of @ref SwvkStatCounter values
inline constexpr usize kStatCounterCount =
  static_cast<usize>(SwvkStatCounter::kDescriptorCopyBusyTicks) + 1U;

/// @brief Stat counters
///
/// Collects various statistics that may be useful to identify performance bottlenecks. All
/// counters start at zero.
class SwvkStatCounters {

  public:
    /// @returns The value of a counter
    [[nodiscard]] constexpr auto getCtr(SwvkStatCounter ctr) const noexcept -> uint64t {
      return dakt::span(m_counters)[static_cast<usize>(ctr)];
    }

    /// @brief Sets a counter value
    constexpr void setCtr(SwvkStatCounter ctr, uint64t val) noexcept { counter(ctr) = val; }

    /// @brief Adds @p val to a counter
    constexpr void addCtr(SwvkStatCounter ctr, uint64t val) noexcept { counter(ctr) += val; }

    /// @brief Resets a counter to zero
    constexpr void clrCtr(SwvkStatCounter ctr) noexcept { counter(ctr) = 0U; }

    /// @brief Computes difference
    /// @param other Counters to subtract
    /// @returns Difference between the counter sets, counter by counter
    [[nodiscard]] constexpr auto diff(const SwvkStatCounters& other) const noexcept
      -> SwvkStatCounters {
      SwvkStatCounters result;

      for (usize i = 0U; i < kStatCounterCount; i++) {
        dakt::span(result.m_counters)[i] =
          dakt::span(m_counters)[i] - dakt::span(other.m_counters)[i];
      }

      return result;
    }

    /// @brief Adds the counter values of another set to this one
    constexpr void merge(const SwvkStatCounters& other) noexcept {
      for (usize i = 0U; i < kStatCounterCount; i++) {
        dakt::span(m_counters)[i] += dakt::span(other.m_counters)[i];
      }
    }

    /// @brief Sets all counters to zero
    constexpr void reset() noexcept { m_counters.fill(0U); }

  private:
    dakt::array<uint64t, kStatCounterCount> m_counters = {};

    [[nodiscard]] constexpr auto            counter(SwvkStatCounter ctr) noexcept -> uint64t& {
      return dakt::span(m_counters)[static_cast<usize>(ctr)];
    }
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_STATS_HXX
