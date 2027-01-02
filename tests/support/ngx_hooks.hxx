/// @file ngx_hooks.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Watches what NVIDIA's NGX does with Vulkan
/// @version 0.1
/// @date 2026-12-28

#ifndef SWVK_TESTS_SUPPORT_NGX_HOOKS_HXX
#define SWVK_TESTS_SUPPORT_NGX_HOOKS_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <swtor-vk/ngx_api.hxx>
#include <util/library.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// NGX gets its Vulkan functions from `vkGetInstanceProcAddr` and `vkGetDeviceProcAddr`, which the
/// backend hands to it. This hands it others, which return functions that note the call and then
/// do what they should.
namespace test::ngx {

/// @brief A barrier for an image that NGX has recorded
struct ImageBarrier {
    VkImage       image     = VK_NULL_HANDLE;
    VkImageLayout oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageLayout newLayout = VK_IMAGE_LAYOUT_UNDEFINED;
};

/// Number of functions that are watched
inline constexpr usize kWatchedCount = 36U;

/// @brief What NGX has done since the last call of @ref takeActivity
struct Activity {
    /// Calls of each function that is watched
    dakt::array<uint32t, kWatchedCount> calls = {};
    dakt::vector<ImageBarrier>          imageBarriers;
    /// Views that NGX has asked the handle of, to read or write them
    dakt::vector<VkImageView> views;
    /// Device memory in bytes
    VkDeviceSize allocated = 0U;
};

namespace detail {

struct State {
    Mutex    mutex;
    Activity activity;
    /// Names of all functions that NGX has asked for
    dakt::set<dakt::string>   requested;
    PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
    PFN_vkGetDeviceProcAddr   getDeviceProcAddr   = nullptr;
};

[[nodiscard]] inline auto state() -> State& {
  static State instance;
  return instance;
}

inline void observe(const VkMemoryAllocateInfo* info) {
  state().activity.allocated += info->allocationSize;
}

inline void observe(const VkImageViewHandleInfoNVX* info) {
  state().activity.views.push_back(info->imageView);
}

inline void observe(const VkDependencyInfo* info) {
  for (const VkImageMemoryBarrier2& barrier :
       dakt::span(info->pImageMemoryBarriers, info->imageMemoryBarrierCount)) {
    state().activity.imageBarriers.push_back(
      {.image = barrier.image, .oldLayout = barrier.oldLayout, .newLayout = barrier.newLayout});
  }
}

template <typename T> void observe(const T& /*argument*/) {
}

/// @brief The barriers of @c vkCmdPipelineBarrier, whose last two arguments are a list of them
inline void observeImages(uint32t count, const VkImageMemoryBarrier* barriers) {
  for (const VkImageMemoryBarrier& barrier : dakt::span(barriers, count)) {
    state().activity.imageBarriers.push_back(
      {.image = barrier.image, .oldLayout = barrier.oldLayout, .newLayout = barrier.newLayout});
  }
}

/// @brief A function that takes the place of one of the driver
/// @tparam Index Position in @ref kWatched, so that each has its own pointer to the original
template <usize Index, typename Fn> struct Hook;

/// @brief Name and replacement of a function
struct Watched {
    dakt::string_view name;
    /// Remembers the original and returns the replacement
    PFN_vkVoidFunction (*wrap)(PFN_vkVoidFunction original) = nullptr;
};

template <usize Index, typename R, typename... Args> struct Hook<Index, R(VKAPI_PTR*)(Args...)> {
    using Fn = R(VKAPI_PTR*)(Args...);

    [[nodiscard]] static auto original() noexcept -> Fn& {
      struct Slot {
          Fn function = nullptr;
      };

      static Slot slot;
      return slot.function;
    }

    static VKAPI_ATTR auto VKAPI_CALL call(Args... args) -> R {
      {
        const dakt::scoped_lock Lock(state().mutex);
        state().activity.calls[Index] += 1U;

        if constexpr (dakt::is_same_v<Fn, PFN_vkCmdPipelineBarrier>) {
          constexpr usize kLast = sizeof...(Args) - 1U;
          const auto      All   = dakt::tie(args...);
          observeImages(dakt::get<kLast - 1U>(All), dakt::get<kLast>(All));
        } else {
          (observe(args), ...);
        }
      }

      return original()(args...);
    }

    [[nodiscard]] static auto wrap(PFN_vkVoidFunction function) -> PFN_vkVoidFunction {
      original() = util::functionCast<Fn>(function);
      return util::functionCast<PFN_vkVoidFunction>(&call);
    }
};

template <usize Index, typename Fn>
[[nodiscard]] constexpr auto watch(dakt::string_view name) noexcept -> Watched {
  return {.name = name, .wrap = &Hook<Index, Fn>::wrap};
}

// clang-format off
/// Everything that changes the state of a command buffer, uses a queue or takes memory
inline constexpr auto kWatched = dakt::to_array<Watched>({
 watch<0U, PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier"),
 watch<1U, PFN_vkCmdPipelineBarrier2>("vkCmdPipelineBarrier2"),
 watch<2U, PFN_vkCmdPipelineBarrier2>("vkCmdPipelineBarrier2KHR"),
 watch<3U, PFN_vkCmdBindPipeline>("vkCmdBindPipeline"),
 watch<4U, PFN_vkCmdBindDescriptorSets>("vkCmdBindDescriptorSets"),
 watch<5U, PFN_vkCmdPushDescriptorSetKHR>("vkCmdPushDescriptorSetKHR"),
 watch<6U, PFN_vkCmdPushConstants>("vkCmdPushConstants"),
 watch<7U, PFN_vkCmdDispatch>("vkCmdDispatch"),
 watch<8U, PFN_vkCmdCuLaunchKernelNVX>("vkCmdCuLaunchKernelNVX"),
 watch<9U, PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer"),
 watch<10U, PFN_vkCmdCopyImage>("vkCmdCopyImage"),
 watch<11U, PFN_vkCmdCopyBufferToImage>("vkCmdCopyBufferToImage"),
 watch<12U, PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer"),
 watch<13U, PFN_vkCmdClearColorImage>("vkCmdClearColorImage"),
 watch<14U, PFN_vkCmdFillBuffer>("vkCmdFillBuffer"),
 watch<15U, PFN_vkCmdUpdateBuffer>("vkCmdUpdateBuffer"),
 watch<16U, PFN_vkCmdWriteTimestamp>("vkCmdWriteTimestamp"),
 watch<17U, PFN_vkCmdResetQueryPool>("vkCmdResetQueryPool"),
 watch<18U, PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass"),
 watch<19U, PFN_vkCmdDraw>("vkCmdDraw"),
 watch<20U, PFN_vkCmdSetViewport>("vkCmdSetViewport"),
 watch<21U, PFN_vkCmdSetScissor>("vkCmdSetScissor"),
 watch<22U, PFN_vkCmdBindDescriptorBuffersEXT>("vkCmdBindDescriptorBuffersEXT"),
 watch<23U, PFN_vkCmdBindResourceHeapEXT>("vkCmdBindResourceHeapEXT"),
 watch<24U, PFN_vkCmdBindSamplerHeapEXT>("vkCmdBindSamplerHeapEXT"),
 watch<25U, PFN_vkGetDeviceQueue>("vkGetDeviceQueue"),
 watch<26U, PFN_vkQueueSubmit>("vkQueueSubmit"),
 watch<27U, PFN_vkQueueSubmit2>("vkQueueSubmit2"),
 watch<28U, PFN_vkQueueWaitIdle>("vkQueueWaitIdle"),
 watch<29U, PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle"),
 watch<30U, PFN_vkAllocateMemory>("vkAllocateMemory"),
 watch<31U, PFN_vkCreateImage>("vkCreateImage"),
 watch<32U, PFN_vkCreateBuffer>("vkCreateBuffer"),
 watch<33U, PFN_vkCreateCuModuleNVX>("vkCreateCuModuleNVX"),
 watch<34U, PFN_vkGetImageViewHandleNVX>("vkGetImageViewHandleNVX"),
 watch<35U, PFN_vkCreateComputePipelines>("vkCreateComputePipelines"),
});
// clang-format on

static_assert(kWatched.size() == kWatchedCount);

[[nodiscard]] inline auto wrap(const char* name, PFN_vkVoidFunction original)
  -> PFN_vkVoidFunction {
  const auto Entry = dakt::ranges::find(kWatched, dakt::string_view(name), &Watched::name);

  {
    const dakt::scoped_lock Lock(state().mutex);
    state().requested.insert(name);
  }

  return original != nullptr && Entry != kWatched.end() ? Entry->wrap(original) : original;
}

VKAPI_ATTR inline auto VKAPI_CALL getDeviceProcAddr(VkDevice device, const char* name)
  -> PFN_vkVoidFunction {
  return wrap(name, state().getDeviceProcAddr(device, name));
}

VKAPI_ATTR inline auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  if (dakt::string_view(name) == "vkGetDeviceProcAddr") {
    return util::functionCast<PFN_vkVoidFunction>(&getDeviceProcAddr);
  }

  return wrap(name, state().getInstanceProcAddr(instance, name));
}

} // namespace detail

/// @returns The name of a function that is watched
[[nodiscard]] inline auto nameOf(usize index) noexcept -> dakt::string_view {
  return detail::kWatched[index].name;
}

/// @returns What NGX has done since the last call
[[nodiscard]] inline auto takeActivity() -> Activity {
  const dakt::scoped_lock Lock(detail::state().mutex);
  return dakt::exchange(detail::state().activity, {});
}

/// @returns The names of all Vulkan functions that NGX has asked for so far
[[nodiscard]] inline auto getRequested() -> dakt::set<dakt::string> {
  const dakt::scoped_lock Lock(detail::state().mutex);
  return detail::state().requested;
}

/// @brief NGX, with functions of the driver that are watched
class WatchedApi final : public SwvkNgxApi {

  public:
    /// Called before and after each call of NGX, the second time with @c true
    using Callback = dakt::function<void(dakt::string_view call, bool isAfter)>;

    WatchedApi(dakt::unique_ptr<SwvkNgxApi> api, Callback callback)
        : m_api(dakt::move(api))
        , m_callback(dakt::move(callback)) {}

    [[nodiscard]] auto init(const SwvkNgxInitInfo& info) -> SwvkNgxResult<void> override {
      detail::State& state        = detail::state();
      state.getInstanceProcAddr   = info.getInstanceProcAddr;
      state.getDeviceProcAddr     = info.getDeviceProcAddr;

      SwvkNgxInitInfo watched     = info;
      watched.getInstanceProcAddr = &detail::getInstanceProcAddr;
      watched.getDeviceProcAddr   = &detail::getDeviceProcAddr;
      return around("init", [&]() -> SwvkNgxResult<void> { return m_api->init(watched); });
    }

    [[nodiscard]] auto getCapabilities() -> SwvkNgxResult<SwvkNgxCapabilities> override {
      return around("capabilities", [&]() -> SwvkNgxResult<SwvkNgxCapabilities> {
        return m_api->getCapabilities();
      });
    }

    [[nodiscard]] auto
    createFeature(VkDevice device, VkCommandBuffer commands, const SwvkNgxFeatureInfo& info)
      -> SwvkNgxResult<void> override {
      return around("create", [&]() -> SwvkNgxResult<void> {
        return m_api->createFeature(device, commands, info);
      });
    }

    [[nodiscard]] auto evaluate(VkCommandBuffer commands, const SwvkNgxFrame& frame)
      -> SwvkNgxResult<void> override {
      return around("evaluate",
                    [&]() -> SwvkNgxResult<void> { return m_api->evaluate(commands, frame); });
    }

    [[nodiscard]] auto releaseFeature() -> SwvkNgxResult<void> override {
      return around("release", [&]() -> SwvkNgxResult<void> { return m_api->releaseFeature(); });
    }

    [[nodiscard]] auto shutdown(VkDevice device) -> SwvkNgxResult<void> override {
      return around("shutdown", [&]() -> SwvkNgxResult<void> { return m_api->shutdown(device); });
    }

  private:
    dakt::unique_ptr<SwvkNgxApi> m_api;
    Callback                     m_callback;

    template <typename Fn>
    [[nodiscard]] auto around(dakt::string_view call, const Fn& fn) -> decltype(fn()) {
      m_callback(call, false);
      auto result = fn();
      m_callback(call, true);
      return result;
    }
};

} // namespace test::ngx

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_NGX_HOOKS_HXX
