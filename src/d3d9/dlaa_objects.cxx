/// @file dlaa_objects.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Finds the objects of the scene again in the next frame, and those that have moved
/// @version 0.1
/// @date 2026-12-29

#include <core/config>

#include <algorithm>
#include <bit>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <d3d9/dlaa_objects.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/memory.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/vector.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Places in the table, a power of two. A heavy frame has about 1,300 objects.
constexpr uint32t kTableBits = 12U;
constexpr usize   kTableSize = usize{1U} << kTableBits;

auto              getPlace(const DlaaObjectKey& key) noexcept -> usize {
  // Fibonacci hashing: the upper bits depend on all bits of the numbers
  constexpr uint64t kFactor = 0x9E37'79B9'7F4A'7C15ULL;
  constexpr uint32t kShift  = (2U * bit::kBitsPerDword) - kTableBits;

  const auto        Join    = [](uint32t high, uint32t low) -> uint64t {
    return (uint64t{high} << bit::kBitsPerDword) | low;
  };

  auto hash = uint64t{dakt::bit_cast<uintptrt>(key.vertices)};
  hash      = (hash * kFactor) ^ Join(key.firstIndex, key.indexCount);
  hash      = (hash * kFactor) ^ Join(key.vertexOffset, key.shader);
  return static_cast<usize>((hash * kFactor) >> kShift);
}

/// @returns Whether all bits are the same
auto isSame(const DlaaRows& a, const DlaaRows& b) noexcept -> bool {
  return dakt::ranges::equal(dakt::as_bytes(dakt::span(a)), dakt::as_bytes(dakt::span(b)));
}

/// @returns Square of the distance of two places in the world
auto measureDistance(const DlaaRows& a, const DlaaRows& b) noexcept -> float {
  constexpr usize kAxes  = 3U;

  float           result = 0.0F;

  for (usize i = 0U; i < kAxes; i++) {
    const float fStep  = a[i].w() - b[i].w();
    result            += fStep * fStep;
  }

  return result;
}

} // namespace

auto DlaaObjectTracker::find(const DlaaObject& object) const noexcept -> Found {
  const dakt::vector<Entry>& entries = m_previous.objects;

  if (m_hint < entries.size()) [[likely]] {
    if (const Entry& entry = entries[m_hint];
        entry.object.key == object.key && isSame(entry.object.world, object.world)) [[likely]] {
      return {.match = m_hint, .hasKey = true};
    }
  }

  if (entries.empty()) {
    return {};
  }

  Found result;

  for (uint32t index = m_previous.table[getPlace(object.key)]; index != kNone;
       index         = entries[index].next) {
    const Entry& entry = entries[index];

    if (entry.object.key != object.key) {
      continue;
    }

    result.hasKey = true;

    // Rigid objects at the same place have the same motion, so it does not matter if one is used
    if (isSame(entry.object.world, object.world) && (!entry.isUsed || !object.bones)) {
      result.match = index;
      break;
    }
  }

  return result;
}

void DlaaObjectTracker::insert(const DlaaObject& object) {
  if (m_current.table.empty()) [[unlikely]] {
    m_current.table.assign(kTableSize, kNone);
    m_current.tails.assign(kTableSize, kNone);
  }

  const auto  Index = static_cast<uint32t>(m_current.objects.size());
  const usize Place = getPlace(object.key);

  m_current.objects.push_back({.object = object});

  // At the end, so that draws without a place in the world are matched in their order
  if (const uint32t Tail = dakt::exchange(m_current.tails[Place], Index); Tail != kNone) {
    m_current.objects[Tail].next = Index;
  } else {
    m_current.table[Place] = Index;
  }
}

auto DlaaObjectTracker::add(const DlaaObject& object) -> dakt::optional<uint32t> {
  const auto  Index  = static_cast<uint32t>(m_current.objects.size());
  const Found Before = find(object);

  insert(object);

  if (Before.match != kNone) [[likely]] {
    m_previous.objects[Before.match].isUsed = true;
    m_hint                                  = Before.match + 1U;

    // Nobody compares the bones, which nearly always move
    if (!object.bones) [[likely]] {
      return dakt::nullopt;
    }
  }

  m_current.objects[Index].match = Before.match;
  return Before.hasKey ? dakt::optional(Index) : dakt::nullopt;
}

auto DlaaObjectTracker::resolve(uint32t index) noexcept -> const DlaaObject* {
  const Entry&         current = m_current.objects[index];
  dakt::vector<Entry>& entries = m_previous.objects;

  if (current.match != kNone) {
    return &entries[current.match].object;
  }

  Entry* pResult  = nullptr;
  float  distance = kLongestWay * kLongestWay;

  for (uint32t i = m_previous.table[getPlace(current.object.key)]; i != kNone;
       i         = entries[i].next) {
    Entry& entry = entries[i];

    if (entry.isUsed || entry.object.key != current.object.key) {
      continue;
    }

    // Written so that a place that is not a number is too far away
    if (const float fDistance = measureDistance(entry.object.world, current.object.world);
        fDistance < distance) {
      pResult  = &entry;
      distance = fDistance;
    }
  }

  if (pResult == nullptr) {
    return nullptr;
  }

  pResult->isUsed = true;
  return &pResult->object;
}

void DlaaObjectTracker::endFrame(bool isUsable) {
  dakt::swap(m_current, m_previous);

  // Keeps the memory
  const auto Clear = [](Frame& frame) -> void {
    if (frame.objects.empty()) {
      return;
    }

    frame.objects.clear();
    dakt::ranges::fill(frame.table, kNone);
    dakt::ranges::fill(frame.tails, kNone);
  };

  Clear(m_current);

  if (!isUsable) {
    Clear(m_previous);
  }

  m_hint = 0U;
}

DlaaObjectRows::DlaaObjectRows(Rc<SwvkDevice> device) noexcept
    : m_device(dakt::move(device)) {
}

auto DlaaObjectRows::allocate() -> Rc<SwvkResourceAllocation> {
  constexpr VkMemoryPropertyFlags kMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                            | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                            | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

  try {
    for (Rc<SwvkBuffer>& buffer : m_buffers) {
      if (buffer == nullptr) [[unlikely]] {
        buffer = m_device->createBuffer(
          {
           .size      = VkDeviceSize{kCapacity} * sizeof(Vector4),
           .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
           .stages    = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
           .access    = VK_ACCESS_SHADER_READ_BIT,
           .debugName = "DLAA objects",
          },
          kMemory);
      }
    }
  } catch (const SwvkError& error) {
    Logger::error(error.msg());
    return nullptr;
  }

  Rc<SwvkResourceAllocation> result = m_buffers[m_index]->allocateStorage();

  if (result != nullptr) {
    m_rows = {static_cast<Vector4*>(result->mapPtr()), kCapacity};
    m_size = 0U;
  }

  return result;
}

auto DlaaObjectRows::add(dakt::span<const Vector4> rows) noexcept -> dakt::optional<uint32t> {
  if (rows.size() > m_rows.size() - m_size) {
    return dakt::nullopt;
  }

  const uint32t First = m_size;
  dakt::ranges::copy(rows, m_rows.subspan(First).begin());
  m_size += static_cast<uint32t>(rows.size());
  return First;
}

void DlaaObjectRows::endFrame() noexcept {
  m_index = 1U - m_index;
  m_rows  = {};
  m_size  = 0U;
}

DAKTLIB_END_NAMESPACE_SWVK
