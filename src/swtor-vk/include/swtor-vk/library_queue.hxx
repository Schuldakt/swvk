/// @file library_queue.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Order in which the libraries of shaders are compiled that nothing has asked for yet
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_SWTOR_VK_LIBRARY_QUEUE_HXX
#define SWVK_SWTOR_VK_LIBRARY_QUEUE_HXX

#include <core/config>

#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkShaderPipelineLibrary;

/// @brief Libraries of shaders, the ones first that are most likely to be drawn with
///
/// The game creates all of its shaders at once, and draws with one out of eight. Shaders that are
/// created next to each other belong together, so one that is close to a shader that something was
/// drawn with is more likely to be needed than one that is far from all of them. The order is the
/// distance to the closest such shader, counted in created shaders, and then the order of creation.
///
/// Not synchronized. Does not use the libraries, which only have to be different.
class SwvkLibraryQueue {

  public:
    /// @brief Adds the library of the shader that was created last
    ///
    /// Does nothing if it was added before.
    /// @param library The library
    /// @param isUsed Whether something was drawn with the shader, now or in an earlier session
    /// @returns Whether it was added
    auto add(SwvkShaderPipelineLibrary* library, bool isUsed) -> bool;

    /// @brief Notes that something is drawn with a shader, which moves its neighbors forward
    /// @param library Library of the shader. Does nothing if it was not added.
    void markUsed(const SwvkShaderPipelineLibrary* library);

    /// @brief Removes a certain library, because it has to be compiled at once
    /// @returns @c false if it is not in the queue
    auto remove(const SwvkShaderPipelineLibrary* library) -> bool;

    /// @brief Removes the library that is most likely to be needed
    /// @returns The library, null if the queue is empty
    [[nodiscard]] auto take() -> SwvkShaderPipelineLibrary*;

    /// @returns Whether something was drawn with the shader of the library that @ref take returns.
    ///          @c false if the queue is empty.
    [[nodiscard]] auto isNextUsed() const noexcept -> bool {
      return !m_order.empty() && m_order.begin()->first == 0U;
    }

    [[nodiscard]] auto empty() const noexcept -> bool { return m_order.empty(); }

    /// @brief Removes everything, but does not forget which shaders there are
    void clear() noexcept { m_order.clear(); }

  private:
    struct Entry {
        SwvkShaderPipelineLibrary* library  = nullptr;
        uint32t                    distance = 0U;
    };

    /// All libraries in the order of creation, including the ones that are not queued anymore
    dakt::vector<Entry>                                            m_entries;
    dakt::unordered_map<const SwvkShaderPipelineLibrary*, uint32t> m_indices;
    /// Distance and index of the queued ones
    dakt::set<dakt::pair<uint32t, uint32t>> m_order;

    /// @returns Whether the new distance is shorter than the old one
    auto shortenDistance(uint32t index, uint32t distance) -> bool;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_LIBRARY_QUEUE_HXX
