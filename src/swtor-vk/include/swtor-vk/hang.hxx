/// @file hang.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checkpoints that tell which commands the GPU was working on when it hung
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_HANG_HXX
#define SWVK_SWTOR_VK_HANG_HXX

#include <core/config>

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/memory.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;
struct SwvkDeviceQueue;

/// @brief Checkpoint for hang debugging
///
/// Checkpoints of the same command buffer form a doubly linked list. An index of -1 is no entry.
struct SwvkCheckpoint {
    /// Size of the text, including the null character
    static constexpr usize kInfoSize  = 120U;

    int32t                 prev       = -1;
    int32t                 next       = -1;

    /// Text that describes the command, null-terminated
    dakt::array<char, kInfoSize> info = {};
};

/// @brief Checkpoint buffer
///
/// Records which commands went into each command buffer, and has the GPU note which of them it
/// started and finished. After a hang, this narrows down the commands that may have caused it.
///
/// Only usable if @c SwvkDebugFlag::kHang is set on the device: there are no entries otherwise.
class SwvkCheckpointBuffer {

  public:
    /// @brief Number of entries in the ring buffer. 256k should suffice.
    static constexpr usize kNumCheckpoints = usize{1U} << 18U;

    /// @param device The device. Has to outlive this object.
    explicit SwvkCheckpointBuffer(SwvkDevice* device);
    ~SwvkCheckpointBuffer();

    SwvkCheckpointBuffer(const SwvkCheckpointBuffer&)                    = delete;
    SwvkCheckpointBuffer(SwvkCheckpointBuffer&&)                         = delete;
    auto operator=(const SwvkCheckpointBuffer&) -> SwvkCheckpointBuffer& = delete;
    auto operator=(SwvkCheckpointBuffer&&) -> SwvkCheckpointBuffer&      = delete;

    /// @brief Adds checkpoint
    /// @param queue Target queue for command buffer
    /// @param cmd Command buffer
    /// @param prev Last checkpoint on the same command buffer, or -1 if this is the first
    /// @param text String representation of checkpoint data. Cut off if it is too long.
    /// @returns Checkpoint ID
    [[nodiscard]] auto addCheckpoint(const SwvkDeviceQueue& queue,
                                     VkCommandBuffer        cmd,
                                     int32t                 prev,
                                     dakt::string_view      text) -> int32t;

    /// @brief Ends command list
    ///
    /// If necessary, records the last checkpoint associated with the command buffer.
    /// @param queue Target queue for command buffer
    /// @param cmd Command buffer
    /// @param prev Last checkpoint, or -1 if there is none
    void endCommandBuffer(const SwvkDeviceQueue& queue, VkCommandBuffer cmd, int32t prev);

    /// @brief Prints commands associated with a hang
    ///
    /// Must only be called when @c VK_ERROR_DEVICE_LOST was detected. Only the first call prints.
    void printHangInfo();

  private:
    /// What the GPU writes for each queue
    struct Marker {
        /// Last checkpoint that was started
        int32t top;
        /// Last checkpoint that was completed
        int32t bottom;
    };

    /// First and last checkpoint of a command buffer
    struct CommandRange {
        int32t first = -1;
        int32t last  = -1;
    };

    SwvkDevice*                   m_device = nullptr;

    Mutex                         m_mutex;
    int32t                        m_next = 0;
    bool                          m_hung = false;

    Rc<SwvkBuffer>                m_marker_buffer;

    dakt::vector<SwvkDeviceQueue> m_marker_queues;
    dakt::vector<SwvkCheckpoint>  m_checkpoints;

    [[nodiscard]] auto            entryAt(int32t index) -> SwvkCheckpoint&;
    [[nodiscard]] auto            entryAt(int32t index) const -> const SwvkCheckpoint&;

    [[nodiscard]] auto            getNextCheckpoint() -> int32t;

    /// @returns Index of the queue. Adds it if it is not known yet.
    auto               getQueueIndex(const SwvkDeviceQueue& queue) -> usize;

    [[nodiscard]] auto getMarkerBuffer(const SwvkDeviceQueue& queue, VkPipelineStageFlagBits stage)
      -> SwvkResourceBufferInfo;

    [[nodiscard]] auto createMarkerBuffer() -> Rc<SwvkBuffer>;

    /// @brief Reads back a marker that the GPU wrote
    [[nodiscard]] auto readMarker(const SwvkDeviceQueue& queue, VkPipelineStageFlagBits stage)
      -> int32t;

    void logQueueCheckpoints(const SwvkDeviceQueue& queue);

    void logHangCommands(const SwvkDeviceQueue& queue, int32t lastBegun, int32t lastComplete);

    void logHangCommandSequence(const CommandRange& list, int32t lastBegun, int32t lastComplete);

    void logDeviceFaults();

    void dumpDeviceFaultInfo();

    [[nodiscard]] auto        getCommandList(int32t command) const -> CommandRange;

    [[nodiscard]] static auto faultAddressToString(const VkDeviceFaultAddressInfoKHR& address)
      -> dakt::string;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_HANG_HXX
