/// @file lru.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief List of values ordered from least to most recently used
/// @version 0.1
/// @date 2026-12-23

#ifndef SWVK_UTIL_LRU_HXX
#define SWVK_UTIL_LRU_HXX

#include <core/config>

#include <list>
#include <unordered_map>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Least-recently-used list
///
/// Keeps unique values in the order they were last inserted or touched, oldest first. Every
/// operation takes constant time.
/// @tparam T Value type. Has to be hashable.
template <typename T> class LruList {

  public:
    using ConstIterator = dakt::list<T>::const_iterator;

    /// @brief Adds a value as the most recently used one, or moves it there if it is present
    void insert(T value) {
      const auto CacheIter = m_cache.find(value);

      if (CacheIter != m_cache.end()) {
        // Moves the node to the end; iterators to it stay valid
        m_list.splice(m_list.cend(), m_list, CacheIter->second);
        return;
      }

      m_list.push_back(value);
      m_cache.emplace(value, dakt::prev(m_list.cend()));
    }

    /// @brief Removes a value, if it is present
    void remove(const T& value) {
      const auto CacheIter = m_cache.find(value);

      if (CacheIter == m_cache.end()) {
        return;
      }

      m_list.erase(CacheIter->second);
      m_cache.erase(CacheIter);
    }

    /// @brief Removes the value an iterator points at
    /// @param iter Iterator from @ref leastRecentlyUsedIter, not the end iterator
    /// @returns Iterator to the next value
    auto remove(const ConstIterator& iter) -> ConstIterator {
      m_cache.erase(*iter);
      return m_list.erase(iter);
    }

    /// @brief Marks a value as the most recently used one, if it is present
    void touch(const T& value) {
      const auto CacheIter = m_cache.find(value);

      if (CacheIter != m_cache.end()) {
        m_list.splice(m_list.cend(), m_list, CacheIter->second);
      }
    }

    /// @returns Iterator to the least recently used value
    [[nodiscard]] auto leastRecentlyUsedIter() const noexcept -> ConstIterator {
      return m_list.cbegin();
    }

    [[nodiscard]] auto leastRecentlyUsedEndIter() const noexcept -> ConstIterator {
      return m_list.cend();
    }

    [[nodiscard]] auto size() const noexcept -> uint32t {
      return static_cast<uint32t>(m_list.size());
    }

  private:
    dakt::list<T>                         m_list;
    dakt::unordered_map<T, ConstIterator> m_cache;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_LRU_HXX
