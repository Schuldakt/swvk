/// @file unbound.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Dummy resources to use in place of missing ones
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_UNBOUND_HXX
#define SWVK_SWTOR_VK_UNBOUND_HXX

#include <core/config>

#include <atomic>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/sampler.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Unbound resources
///
/// Creates dummy resources that will be used when the client API did not bind a compatible
/// resource to a slot. Each one is created when it is first asked for and lives as long as this
/// object, which the memory allocator and the sampler pool of the device have to outlive. Safe to
/// use from several threads.
class SwvkUnboundResources {

  public:
    /// @param device The device. Not used before a resource is asked for.
    explicit SwvkUnboundResources(SwvkDevice* device) noexcept
        : m_device(device) {}

    ~SwvkUnboundResources()                                              = default;

    SwvkUnboundResources(const SwvkUnboundResources&)                    = delete;
    SwvkUnboundResources(SwvkUnboundResources&&)                         = delete;
    auto operator=(const SwvkUnboundResources&) -> SwvkUnboundResources& = delete;
    auto operator=(SwvkUnboundResources&&) -> SwvkUnboundResources&      = delete;

    /// @brief Dummy buffer
    ///
    /// A mapped buffer of @ref kMaxUniformBufferSize bytes that is filled with zeroes.
    /// @returns The whole buffer
    /// @throws SwvkError if the buffer cannot be created. The next call tries again.
    [[nodiscard]] auto bufferInfo() -> SwvkResourceBufferInfo;

    /// @brief Dummy sampler
    ///
    /// Points to a sampler which was created with reasonable default values. Client APIs may
    /// still require different behaviour.
    /// @returns Descriptor of the sampler
    /// @throws SwvkError if the sampler cannot be created. The next call tries again.
    [[nodiscard]] auto samplerInfo() -> SwvkSamplerDescriptor;

  private:
    SwvkDevice*        m_device;

    dakt::atomic<bool> m_buffer_created  = {false};
    dakt::atomic<bool> m_sampler_created = {false};

    Mutex              m_mutex;
    Rc<SwvkSampler>    m_sampler;
    Rc<SwvkBuffer>     m_buffer;

    [[nodiscard]] auto createSampler() const -> Rc<SwvkSampler>;

    [[nodiscard]] auto createBuffer() const -> Rc<SwvkBuffer>;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_UNBOUND_HXX
