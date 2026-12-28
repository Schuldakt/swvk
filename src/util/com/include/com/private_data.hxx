/// @file private_data.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Application-defined data and interfaces attached to COM objects
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_COM_PRIVATE_DATA_HXX
#define SWVK_COM_PRIVATE_DATA_HXX

#include <core/config>

#include <cstddef>
#include <span>
#include <variant>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Data entry for private storage
///
/// Stores a single private storage item: nothing, a copy of a byte buffer, or a reference to a
/// COM interface.
class ComPrivateDataEntry {

  public:
    ComPrivateDataEntry() = default;

    /// @brief Creates an entry that holds a copy of @p data
    ComPrivateDataEntry(REFGUID guid, dakt::span<const dakt::byte> data);

    /// @brief Creates an entry that holds a reference to @p iface, which may be @c nullptr
    ComPrivateDataEntry(REFGUID guid, IUnknown* iface);

    /// @returns The GUID that identifies the entry
    [[nodiscard]] auto guid() const noexcept -> REFGUID { return m_guid; }

    /// @brief Checks whether the GUID matches another one
    /// @param guid The GUID to compare to
    /// @returns @c true if this entry holds the same GUID
    [[nodiscard]] auto hasGuid(REFGUID guid) const noexcept -> bool { return m_guid == guid; }

    /// @brief Retrieves stored data
    ///
    /// An interface is returned as a pointer with an added reference, which the caller owns.
    /// @param [in,out] size Destination buffer size on entry, size of the stored data on return
    /// @param data Application-provided buffer, or @c nullptr to only query the size
    /// @returns @c S_OK on success, or @c DXGI_ERROR_MORE_DATA if the destination buffer is too
    ///          small
    [[nodiscard]] auto get(UINT& size, void* data) const -> HRESULT;

  private:
    using Bytes                                                 = dakt::vector<dakt::byte>;

    GUID                                                 m_guid = __uuidof(IUnknown);
    dakt::variant<dakt::monostate, Bytes, Com<IUnknown>> m_value;
};

/// @brief Private storage for COM objects
///
/// Provides storage for application-defined byte arrays or COM interfaces that can be retrieved
/// using GUIDs.
class ComPrivateData {

  public:
    /// @brief Stores a copy of a byte buffer, or removes an entry
    /// @param guid GUID that identifies the entry
    /// @param size Size of @p data in bytes
    /// @param data The buffer. If @c nullptr, the entry is removed.
    /// @returns @c S_OK, or @c S_FALSE if there was no entry to remove
    auto setData(REFGUID guid, UINT size, const void* data) -> HRESULT;

    /// @brief Stores a reference to an interface
    /// @param guid GUID that identifies the entry
    /// @param iface The interface, may be @c nullptr
    /// @returns @c S_OK
    auto setInterface(REFGUID guid, IUnknown* iface) -> HRESULT;

    /// @brief Retrieves an entry
    /// @param guid GUID that identifies the entry
    /// @param [in,out] size Destination buffer size on entry, size of the stored data on return
    /// @param data Application-provided buffer, or @c nullptr to only query the size
    /// @returns @c S_OK, @c E_INVALIDARG if @p size is @c nullptr, @c DXGI_ERROR_NOT_FOUND if
    ///          there is no such entry, or @c DXGI_ERROR_MORE_DATA if the buffer is too small
    [[nodiscard]] auto getData(REFGUID guid, UINT* size, void* data) const -> HRESULT;

  private:
    dakt::vector<ComPrivateDataEntry> m_entries;

    void                              insertEntry(ComPrivateDataEntry&& entry);
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_COM_PRIVATE_DATA_HXX
