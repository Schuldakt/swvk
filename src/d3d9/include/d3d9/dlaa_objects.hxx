/// @file dlaa_objects.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Finds the objects of the scene again in the next frame, and those that have moved
/// @version 0.1
/// @date 2026-12-29

#ifndef SWVK_D3D9_DLAA_OBJECTS_HXX
#define SWVK_D3D9_DLAA_OBJECTS_HXX

#include <core/config>

#include <array>
#include <optional>
#include <span>
#include <vector>

#include <d3d9/dlaa_frame.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/object_motion.hxx>
#include <util/vector.hxx>

// DlaaObjectTracker knows nothing of the device, like DlaaFrameTracker. docs/DLAA_HANDOFF.md,
// "Stage 4: object motion", has the measurements behind the rules.

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief What tells the draws of a frame apart. The same geometry can be there more than once.
struct DlaaObjectKey {
    /// Number of the vertex shader
    uint32t shader                                                                       = 0U;
    /// Tell buffers apart and are never followed
    const void* vertices                                                                 = nullptr;
    const void* indices                                                                  = nullptr;
    /// Where the vertices begin in their buffer
    uint32t                      vertexOffset                                            = 0U;
    int32t                       baseVertex                                              = 0;
    uint32t                      firstIndex                                              = 0U;
    uint32t                      indexCount                                              = 0U;

    [[nodiscard]] constexpr auto operator==(const DlaaObjectKey&) const noexcept -> bool = default;
};

/// Rows of a matrix, one register each
using DlaaRows = dakt::array<Vector4, kMotionMatrixRows>;

/// @brief A draw of an opaque object
struct DlaaObject {
    DlaaObjectKey key;
    /// From the object to clip space
    DlaaRows worldViewProj = {};
    /// From the object to the world. All zero if the shader does not have it.
    DlaaRows world         = {};
    /// Where its bones are in the rows of the frame, nothing for a rigid object
    dakt::optional<uint32t> bones;
};

/// @brief Remembers the opaque objects of two frames
///
/// Objects have to be added in the order of the game. What has moved can only be told when all are
/// there: the same geometry can be drawn many times, and a copy that comes into view must not be
/// taken for one that stands somewhere else.
class DlaaObjectTracker {

  public:
    /// Longest way of an object from one frame to the next, in units of the game. Everything that
    /// is farther away is another object. The camera itself moves by 0.5 at most.
    static constexpr float kLongestWay = 0.5F;

    /// @brief Adds a draw
    /// @returns Number of the object for @ref resolve if it may have moved. Nothing if it stands
    ///          still, or if nothing with its key was in the frame before.
    [[nodiscard]] auto add(const DlaaObject& object) -> dakt::optional<uint32t>;

    /// @brief Looks for an object in the frame before, after all were added
    ///
    /// Takes the closest one that nobody else was matched with, and of several the first.
    /// @param index From @ref add. Only once for each object.
    /// @returns The object in the frame before, or null if it is new. Valid until @ref endFrame.
    [[nodiscard]] auto resolve(uint32t index) noexcept -> const DlaaObject*;

    /// @brief Begins the next frame
    /// @param isUsable Whether the frame that ends is of use for the next one
    void endFrame(bool isUsable);

    /// @returns Number of objects in the frame so far
    [[nodiscard]] auto size() const noexcept -> usize { return m_current.objects.size(); }

  private:
    static constexpr uint32t kNone = ~0U;

    struct Entry {
        DlaaObject object;
        /// Next object with the same place in the table
        uint32t next   = kNone;
        /// The object at the same place in the frame before, if that is known
        uint32t match  = kNone;
        bool    isUsed = false;
    };

    struct Frame {
        dakt::vector<Entry> objects;
        /// First object for each place, chained in the order of the draws
        dakt::vector<uint32t> table;
        dakt::vector<uint32t> tails;
    };

    /// @brief What is known about an object before all others were added
    struct Found {
        /// The object at the same place in the frame before
        uint32t match = kNone;
        /// Whether anything had the same key
        bool hasKey   = false;
    };

    Frame m_current;
    Frame m_previous;
    /// The object after the last one that was found. The game rarely changes the order.
    uint32t            m_hint = 0U;

    [[nodiscard]] auto find(const DlaaObject& object) const noexcept -> Found;

    void               insert(const DlaaObject& object);
};

/// @brief The rows of the objects of two frames, in memory that the GPU reads
///
/// Belongs to the thread of the game. The two buffers take turns, and each gets new memory before
/// it is written to.
class DlaaObjectRows {

  public:
    /// Enough for 300 skinned objects
    static constexpr uint32t kCapacity = 1U << 16U;

    explicit DlaaObjectRows(Rc<SwvkDevice> device) noexcept;

    /// @brief Whether the buffer of this frame still has to get its memory
    [[nodiscard]] auto needsMemory() const noexcept -> bool { return m_rows.empty(); }

    /// @brief Allocates memory for this frame
    /// @returns The memory, which the context has to give to @ref current before it is read.
    ///          Null if there is none.
    [[nodiscard]] auto allocate() -> Rc<SwvkResourceAllocation>;

    /// @brief Copies rows to the memory of this frame
    /// @returns Number of the first row, or nothing if there is no room
    [[nodiscard]] auto add(dakt::span<const Vector4> rows) noexcept -> dakt::optional<uint32t>;

    [[nodiscard]] auto current() const noexcept -> const Rc<SwvkBuffer>& {
      return m_buffers[m_index];
    }

    [[nodiscard]] auto previous() const noexcept -> const Rc<SwvkBuffer>& {
      return m_buffers[1U - m_index];
    }

    void endFrame() noexcept;

  private:
    Rc<SwvkDevice>                  m_device;
    dakt::array<Rc<SwvkBuffer>, 2U> m_buffers;
    uint32t                         m_index = 0U;
    /// Mapped memory of this frame. Only to be written to.
    dakt::span<Vector4> m_rows;
    /// Rows that are in use
    uint32t m_size = 0U;
};

/// @returns Whether a draw with a class can be an object with motion of its own
[[nodiscard]] constexpr auto isDlaaObject(const DlaaDrawInfo& info) noexcept -> bool {
  return info.camera
         == DlaaCameraId::kWorld
         && (info.drawClass == DlaaDrawClass::kStatic || info.drawClass == DlaaDrawClass::kSkinned);
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DLAA_OBJECTS_HXX
