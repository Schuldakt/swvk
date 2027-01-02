/// @file objects.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The subsystems that exist once per device
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_OBJECTS_HXX
#define SWVK_SWTOR_VK_OBJECTS_HXX

#include <core/config>

#include <swtor-vk/descriptor_info.hxx>
#include <swtor-vk/gpu_event.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/meta_blit.hxx>
#include <swtor-vk/meta_clear.hxx>
#include <swtor-vk/meta_copy.hxx>
#include <swtor-vk/meta_mipgen.hxx>
#include <swtor-vk/meta_motion.hxx>
#include <swtor-vk/meta_resolve.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/unbound.hxx>
#include <util/lazy.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Device-wide subsystems
///
/// Held by value by @ref SwvkDevice, which outlives every subsystem in here. A subsystem is
/// created with the device pointer while the device itself is still being constructed: it may use
/// the Vulkan functions, options, features, properties, queues and performance hints of the
/// device, but not its other subsystems, except those that are declared before it here.
class SwvkObjects {

  public:
    explicit SwvkObjects(SwvkDevice* device)
        : m_memory_manager(device)
        , m_device(device)
        , m_descriptor_info(device)
        , m_sampler_pool(device, m_memory_manager)
        , m_pipeline_manager(device)
        , m_event_pool(device)
        , m_query_pool(device)
        , m_dummy_resources(device) {}

    ~SwvkObjects()                                     = default;

    SwvkObjects(const SwvkObjects&)                    = delete;
    SwvkObjects(SwvkObjects&&)                         = delete;
    auto operator=(const SwvkObjects&) -> SwvkObjects& = delete;
    auto operator=(SwvkObjects&&) -> SwvkObjects&      = delete;

    /// @returns The device the subsystems belong to
    [[nodiscard]] auto device() const noexcept -> SwvkDevice* { return m_device; }

    /// @returns Descriptor sizes and null descriptors
    [[nodiscard]] auto descriptors() const noexcept -> const SwvkDescriptorProperties& {
      return m_descriptor_info;
    }

    /// @returns The memory allocator
    [[nodiscard]] auto memoryManager() noexcept -> SwvkMemoryAllocator& { return m_memory_manager; }

    /// @returns The pool that samplers are created from
    [[nodiscard]] auto samplerPool() noexcept -> SwvkSamplerPool& { return m_sampler_pool; }

    /// @returns The owner of all pipelines and pipeline layouts, and of the compiler threads
    [[nodiscard]] auto pipelineManager() noexcept -> SwvkPipelineManager& {
      return m_pipeline_manager;
    }

    /// @returns The pool that Vulkan events are allocated from
    [[nodiscard]] auto eventPool() noexcept -> SwvkGpuEventPool& { return m_event_pool; }

    /// @returns The pool that Vulkan queries are allocated from
    [[nodiscard]] auto queryPool() noexcept -> SwvkGpuQueryPool& { return m_query_pool; }

    /// @returns The dummy buffer and sampler that stand in for unbound resources
    [[nodiscard]] auto dummyResources() noexcept -> SwvkUnboundResources& {
      return m_dummy_resources;
    }

    /// @returns The pipelines for blits, created on first use
    [[nodiscard]] auto metaBlit() -> SwvkMetaBlitObjects& { return m_meta_blit.get(m_device); }

    /// @returns The pipelines for mip map generation, created on first use
    [[nodiscard]] auto metaMipGen() -> SwvkMetaMipGenObjects& {
      return m_meta_mip_gen.get(m_device);
    }

    /// @returns The pipelines for clears, created on first use
    [[nodiscard]] auto metaClear() -> SwvkMetaClearObjects& { return m_meta_clear.get(m_device); }

    /// @returns The pipelines for copies, created on first use
    [[nodiscard]] auto metaCopy() -> SwvkMetaCopyObjects& { return m_meta_copy.get(m_device); }

    /// @returns The pipelines for resolves, created on first use
    [[nodiscard]] auto metaResolve() -> SwvkMetaResolveObjects& {
      return m_meta_resolve.get(m_device);
    }

    /// @returns The pipeline for motion vectors, created on first use
    [[nodiscard]] auto metaMotion() -> SwvkMetaMotionObjects& {
      return m_meta_motion.get(m_device);
    }

  private:
    // The allocator is aligned to a cache line, so it comes first: anywhere else it would be
    // preceded by padding. Upstream creates the descriptor properties before it; its
    // constructor does not use them.
    SwvkMemoryAllocator      m_memory_manager;

    SwvkDevice*              m_device;

    SwvkDescriptorProperties m_descriptor_info;
    // Gets the allocator passed in, since it cannot ask the device for it yet
    SwvkSamplerPool m_sampler_pool;
    // Only uses the sampler pool, through the device, once the first layout is created
    SwvkPipelineManager m_pipeline_manager;
    SwvkGpuEventPool    m_event_pool;
    SwvkGpuQueryPool    m_query_pool;
    // The last member that is created with the device: it releases into the allocator and the
    // sampler pool.
    SwvkUnboundResources m_dummy_resources;

    // Created on first use, so they may use every subsystem above. Destroyed first.
    Lazy<SwvkMetaBlitObjects>    m_meta_blit;
    Lazy<SwvkMetaMipGenObjects>  m_meta_mip_gen;
    Lazy<SwvkMetaClearObjects>   m_meta_clear;
    Lazy<SwvkMetaCopyObjects>    m_meta_copy;
    Lazy<SwvkMetaResolveObjects> m_meta_resolve;
    Lazy<SwvkMetaMotionObjects>  m_meta_motion;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_OBJECTS_HXX
