/// @file access.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Resource access kinds and the tracker that keeps objects alive while the GPU uses them
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <memory>
#include <span>

#include <swtor-vk/access.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

SwvkObjectTracker::SwvkObjectTracker()
    : m_head(dakt::make_unique<Chunk>())
    , m_current(m_head.get()) {
}

SwvkObjectTracker::~SwvkObjectTracker() {
  // The tracker should be empty unless something bad has already happened
  clear();
}

void SwvkObjectTracker::clear() noexcept {
  usize remaining = m_size;

  for (Chunk* pChunk = m_head.get(); remaining != 0U; pChunk = pChunk->next.get()) {
    const usize Count = dakt::min(remaining, kChunkCapacity);

    for (const Entry& entry : dakt::span(pChunk->entries).first(Count)) {
      entry.release(entry.object);
    }

    remaining -= Count;
  }

  m_current = m_head.get();
  m_size    = 0U;
}

void SwvkObjectTracker::advanceChunk() {
  if (m_current->next == nullptr) {
    m_current->next = dakt::make_unique<Chunk>();
  }

  m_current = m_current->next.get();
}

DAKTLIB_END_NAMESPACE_SWVK
