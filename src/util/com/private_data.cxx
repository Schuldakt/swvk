/// @file private_data.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Application-defined data and interfaces attached to COM objects
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <span>
#include <utility>
#include <variant>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <com/private_data.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

ComPrivateDataEntry::ComPrivateDataEntry(REFGUID guid, dakt::span<const dakt::byte> data)
    : m_guid(guid)
    , m_value(dakt::in_place_type<Bytes>, data.begin(), data.end()) {
}

ComPrivateDataEntry::ComPrivateDataEntry(REFGUID guid, IUnknown* iface)
    : m_guid(guid)
    , m_value(dakt::in_place_type<Com<IUnknown>>, iface) {
}

auto ComPrivateDataEntry::get(UINT& size, void* data) const -> HRESULT {
  const auto* pBytes  = dakt::get_if<Bytes>(&m_value);
  const auto* pIface  = dakt::get_if<Com<IUnknown>>(&m_value);

  UINT        minSize = 0U;

  if (pIface != nullptr) {
    minSize = sizeof(IUnknown*);
  } else if (pBytes != nullptr) {
    minSize = static_cast<UINT>(pBytes->size());
  }

  if (data == nullptr) {
    size = minSize;
    return S_OK;
  }

  const HRESULT Result = size < minSize ? DXGI_ERROR_MORE_DATA : S_OK;

  if (size >= minSize) {
    if (pIface != nullptr) {
      // The caller receives the pointer itself, with a reference of its own
      IUnknown* pObject = pIface->ref();
      dakt::memcpy(data, static_cast<const void*>(&pObject), minSize);
    } else if (pBytes != nullptr) {
      dakt::memcpy(data, pBytes->data(), minSize);
    }
  }

  size = minSize;
  return Result;
}

auto ComPrivateData::setData(REFGUID guid, UINT size, const void* data) -> HRESULT {
  if (data == nullptr) {
    const auto Entry = dakt::ranges::find_if(
      m_entries, [&guid](const ComPrivateDataEntry& entry) -> bool { return entry.hasGuid(guid); });

    if (Entry == m_entries.end()) {
      return S_FALSE;
    }

    m_entries.erase(Entry);
    return S_OK;
  }

  insertEntry({guid, dakt::span(static_cast<const dakt::byte*>(data), size)});
  return S_OK;
}

auto ComPrivateData::setInterface(REFGUID guid, IUnknown* iface) -> HRESULT {
  insertEntry({guid, iface});
  return S_OK;
}

auto ComPrivateData::getData(REFGUID guid, UINT* size, void* data) const -> HRESULT {
  if (size == nullptr) {
    return E_INVALIDARG;
  }

  const auto Entry = dakt::ranges::find_if(
    m_entries, [&guid](const ComPrivateDataEntry& entry) -> bool { return entry.hasGuid(guid); });

  if (Entry == m_entries.end()) {
    *size = 0U;
    return DXGI_ERROR_NOT_FOUND;
  }

  return Entry->get(*size, data);
}

void ComPrivateData::insertEntry(ComPrivateDataEntry&& entry) {
  const auto Existing =
    dakt::ranges::find_if(m_entries, [&entry](const ComPrivateDataEntry& other) -> bool {
      return other.hasGuid(entry.guid());
    });

  if (Existing != m_entries.end()) {
    *Existing = dakt::move(entry);
  } else {
    m_entries.push_back(dakt::move(entry));
  }
}

DAKTLIB_END_NAMESPACE_SWVK
