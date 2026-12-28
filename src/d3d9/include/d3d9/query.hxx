/// @file query.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Direct3D 9 queries
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_QUERY_HXX
#define SWVK_D3D9_QUERY_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>

#include <com/include.hxx>
#include <d3d9/device_child.hxx>
#include <d3d9/include.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/gpu_event.hxx>
#include <swtor-vk/gpu_query.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkContext;

/// @brief How far a query has come
enum class D3D9QueryState : uint8t {
  kInitial, ///< Never issued
  kBegun,   ///< Between begin and end
  kEnded,   ///< Waiting for the GPU
  kCached,  ///< The application has got the result once, it is stored
};

/// @brief Query
class D3D9Query final : public D3D9DeviceChild<IDirect3DQuery9> {

  public:
    /// @param device The device
    /// @param queryType Type of the query, one that @ref checkSupport accepts
    /// @throws SwvkError if there is no query of this type
    D3D9Query(D3D9DeviceEx* device, D3DQUERYTYPE queryType);

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override;

    auto STDMETHODCALLTYPE GetType() -> D3DQUERYTYPE override;

    auto STDMETHODCALLTYPE GetDataSize() -> DWORD override;

    auto STDMETHODCALLTYPE Issue(DWORD dwIssueFlags) -> HRESULT override;

    auto STDMETHODCALLTYPE GetData(void* pData, DWORD dwSize, DWORD dwGetDataFlags)
      -> HRESULT override;

    /// @brief Starts the query on the GPU. Called on the CS thread.
    void begin(SwvkContext& context);

    /// @brief Ends the query on the GPU. Called on the CS thread.
    void end(SwvkContext& context);

    /// @returns @c D3D_OK if the device can create queries of a type, otherwise
    ///          @c D3DERR_NOTAVAILABLE
    [[nodiscard]] static auto checkSupport(const D3D9DeviceEx& device,
                                           D3DQUERYTYPE        queryType) noexcept -> HRESULT;

    [[nodiscard]] auto        isEvent() const noexcept -> bool {
      return m_query_type == D3DQUERYTYPE_EVENT;
    }

    /// @returns Whether the application often waits for this query
    [[nodiscard]] auto isStalling() const noexcept -> bool { return m_stall_flag; }

    /// @brief Counts an end of the query for @ref isStalling
    void notifyEnd() noexcept { m_stall_mask <<= 1U; }

  private:
    static constexpr usize kMaxGpuQueries = 2U;

    D3DQUERYTYPE           m_query_type;

    D3D9QueryState         m_state = D3D9QueryState::kInitial;

    /// The second one is only used for the start of a disjoint query
    dakt::array<Rc<SwvkQuery>, kMaxGpuQueries> m_queries;
    Rc<SwvkEvent>                              m_event;

    /// One bit for each of the last 32 times the query was issued: whether there was a wait for it
    uint32t m_stall_mask                  = 0U;
    bool    m_stall_flag                  = false;

    /// Number of ends that the CS thread has not executed yet
    dakt::atomic<uint32t> m_reset_counter = {0U};

    /// Result of the query. Large enough for each supported type.
    dakt::array<dakt::byte, dakt::max(sizeof(D3DDEVINFO_VCACHE), sizeof(UINT64))> m_data_cache = {};

    /// @returns Whether the type has a begin
    [[nodiscard]] auto isBeginnable() const noexcept -> bool;

    /// @returns Whether the end of the type does anything on the GPU
    [[nodiscard]] auto isEndable() const noexcept -> bool;

    void               notifyStall() noexcept;

    /// @returns @c S_FALSE if the result is not there yet
    [[nodiscard]] auto getQueryData(void* data, DWORD size) -> HRESULT;

    [[nodiscard]] auto getEventData(void* data) -> HRESULT;

    /// @brief Copies the stored result to the application
    void copyCachedData(void* data, DWORD size) const noexcept;

    /// @brief Stores the result
    template <typename T> void cacheData(const T& value) noexcept;

    /// @returns Number of ticks of a timestamp per second
    [[nodiscard]] auto getTimestampFrequency() const noexcept -> UINT64;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_QUERY_HXX
