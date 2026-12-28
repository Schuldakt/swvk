/// @file initializer.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Gives new buffers and textures defined contents
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_INITIALIZER_HXX
#define SWVK_D3D9_INITIALIZER_HXX

#include <core/config>

#include <mutex>

#include <d3d9/common_buffer.hxx>
#include <d3d9/common_texture.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/image.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class D3D9DeviceEx;

/// @brief Resource initialization
///
/// Fills new buffers and images with zeroes. It records its commands into a chunk of its own, which
/// the device injects in front of the chunk that uses the resources for the first time. It can be
/// used by any thread.
class D3D9Initializer {

  public:
    /// @param device The device. Must be able to allocate chunks already.
    explicit D3D9Initializer(D3D9DeviceEx& device);

    ~D3D9Initializer()                                         = default;

    D3D9Initializer(const D3D9Initializer&)                    = delete;
    D3D9Initializer(D3D9Initializer&&)                         = delete;
    auto operator=(const D3D9Initializer&) -> D3D9Initializer& = delete;
    auto operator=(D3D9Initializer&&) -> D3D9Initializer&      = delete;

    /// @brief Hands the commands to the CS thread, which runs them before anything that it has not
    ///        started yet
    void flushCsChunk();

    /// @brief Tells the initializer that everything it recorded was submitted
    void notifyContextFlush();

    /// @brief Fills a new buffer, and its staging buffer, with zeroes
    void initBuffer(const D3D9CommonBuffer& buffer);

    /// @brief Fills a new texture and its mapping buffer with zeroes
    ///
    /// Memory that the application has provided keeps its contents.
    /// @throws SwvkError if the mapping buffer has no memory
    void initTexture(D3D9CommonTexture& texture);

  private:
    /// Number of cleared buffers after which the commands are submitted
    static constexpr uint32t kMaxTransferCommands = 512U;

    Mutex                    m_mutex;

    D3D9DeviceEx*            m_parent;

    uint32t                  m_transfer_commands = 0U;

    Mutex                    m_cs_mutex;
    SwvkCsChunkRef           m_cs_chunk;

    void                     initDeviceLocalBuffer(const Rc<SwvkBuffer>& buffer);

    void                     initDeviceLocalTexture(const Rc<SwvkImage>& image);

    void                     throttleAllocationLocked();

    void                     flushCsChunkLocked();

    /// @brief Records a command
    /// @param command Function object that takes a @c SwvkContext*
    template <typename Cmd> void emitCs(Cmd command) {
      const dakt::scoped_lock Lock(m_cs_mutex);

      // An empty chunk has room for every command
      while (!m_cs_chunk->push(command)) [[unlikely]] {
        flushCsChunkLocked();
      }
    }
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_INITIALIZER_HXX
