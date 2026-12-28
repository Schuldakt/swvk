/// @file time.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Monotonic clock that exposes the raw counter Vulkan can calibrate against
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_UTIL_TIME_HXX
#define SWVK_UTIL_TIME_HXX

#include <core/config>

#include <bit>
#include <chrono>
#include <ratio>

#include <vulkan/vulkan_core.h>

#include <com/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief High resolution clock
///
/// Meets the standard @c Clock requirements, and additionally converts between time points and
/// the counter of the underlying time source, which Vulkan timestamps can be calibrated to.
// NOLINTBEGIN(readability-identifier-naming): the Clock requirements fix these member names
struct HighResolutionClock {
    static constexpr bool is_steady = true;

    using rep                       = int64t;
    using period                    = dakt::nano;
    using duration                  = dakt::chrono::nanoseconds;
    using time_point                = dakt::chrono::time_point<HighResolutionClock>;

    [[nodiscard]] static auto now() noexcept -> time_point {
      return getTimeFromCounter(getCounter());
    }

    /// @brief Converts a performance counter value to a time point
    [[nodiscard]] static auto getTimeFromCounter(int64t counter) noexcept -> time_point {
      // Splitting off the whole seconds keeps the multiplication from overflowing
      const int64t Frequency = frequency();
      const int64t Whole     = (counter / Frequency) * period::den;
      const int64t Part      = (counter % Frequency) * period::den / Frequency;

      return time_point(duration(Whole + Part));
    }

    /// @returns Counter ticks per second
    [[nodiscard]] static auto getFrequency() noexcept -> int64t {
      LARGE_INTEGER freq = {};
      ::QueryPerformanceFrequency(&freq);
      return dakt::bit_cast<int64t>(freq);
    }

    /// @returns Current value of the performance counter
    [[nodiscard]] static auto getCounter() noexcept -> int64t {
      LARGE_INTEGER count = {};
      ::QueryPerformanceCounter(&count);
      return dakt::bit_cast<int64t>(count);
    }

    /// @brief Converts a duration to counter ticks
    template <typename T> [[nodiscard]] static auto getTicks(T dur) noexcept -> int64t {
      const int64t Frequency = frequency();
      const int64t Ns        = dakt::chrono::duration_cast<duration>(dur).count();

      const int64t Whole     = (Ns / period::den) * Frequency;
      const int64t Part      = (Ns % period::den) * Frequency / period::den;

      return Whole + Part;
    }

    /// @returns The Vulkan time domain of the counter
    [[nodiscard]] static constexpr auto getVkTimeDomain() noexcept -> VkTimeDomainKHR {
      return VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR;
    }

  private:
    /// @returns The counter frequency, queried once: it does not change while the system runs
    [[nodiscard]] static auto frequency() noexcept -> int64t {
      static const int64t kFrequency = getFrequency();
      return kFrequency;
    }
};
// NOLINTEND(readability-identifier-naming)

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_TIME_HXX
