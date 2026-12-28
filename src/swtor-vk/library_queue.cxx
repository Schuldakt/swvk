/// @file library_queue.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Order in which the libraries of shaders are compiled that nothing has asked for yet
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>

#include <swtor-vk/library_queue.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Distance as long as nothing was drawn with any shader
constexpr uint32t kFarAway = 0x7FFFFFFFU;

} // namespace

auto SwvkLibraryQueue::add(SwvkShaderPipelineLibrary* library, bool isUsed) -> bool {
  const auto Index = static_cast<uint32t>(m_entries.size());

  if (!m_indices.try_emplace(library, Index).second) {
    return false;
  }

  const uint32t Distance =
    m_entries.empty() ? kFarAway : dakt::min(m_entries.back().distance + 1U, kFarAway);

  m_entries.push_back({.library = library, .distance = Distance});
  m_order.emplace(Distance, Index);

  if (isUsed) {
    markUsed(library);
  }

  return true;
}

void SwvkLibraryQueue::markUsed(const SwvkShaderPipelineLibrary* library) {
  const auto Entry = m_indices.find(library);

  if (Entry == m_indices.end()) {
    return;
  }

  const uint32t Index = Entry->second;

  if (!shortenDistance(Index, 0U)) {
    return;
  }

  // Up to where another shader is closer, which is not far on average
  for (uint32t i = 1U; i <= Index && shortenDistance(Index - i, i); i++) {
  }

  for (uint32t i = 1U; Index + i < m_entries.size() && shortenDistance(Index + i, i); i++) {
  }
}

auto SwvkLibraryQueue::remove(const SwvkShaderPipelineLibrary* library) -> bool {
  const auto Entry = m_indices.find(library);

  return Entry
         != m_indices.end()
         && m_order.erase({m_entries[Entry->second].distance, Entry->second})
         != 0U;
}

auto SwvkLibraryQueue::take() -> SwvkShaderPipelineLibrary* {
  if (m_order.empty()) {
    return nullptr;
  }

  const uint32t Index = m_order.begin()->second;
  m_order.erase(m_order.begin());
  return m_entries[Index].library;
}

auto SwvkLibraryQueue::shortenDistance(uint32t index, uint32t distance) -> bool {
  Entry& entry = m_entries[index];

  if (entry.distance <= distance) {
    return false;
  }

  if (m_order.erase({entry.distance, index}) != 0U) {
    m_order.emplace(distance, index);
  }

  entry.distance = distance;
  return true;
}

DAKTLIB_END_NAMESPACE_SWVK
