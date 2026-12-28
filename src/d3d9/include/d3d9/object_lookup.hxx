/// @file object_lookup.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Finds the object of this library behind an interface pointer of the application
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_OBJECT_LOOKUP_HXX
#define SWVK_D3D9_OBJECT_LOOKUP_HXX

#include <core/config>

#include <com/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Checks whether a query asks for the private interface ID of a class
///
/// @ref findObject passes the constant itself, so comparing the addresses answers nearly every
/// query of the device without a look at the 16 bytes.
/// @param riid The interface that is asked for
/// @param objectId @c kObjectId of the class
/// @returns Whether both are the same ID
[[nodiscard]] inline auto isObjectQuery(REFIID riid, const GUID& objectId) noexcept -> bool {
  return &riid == &objectId || riid == objectId;
}

/// @brief Finds the object behind an interface
///
/// Asks for the private interface ID @c T::kObjectId, which only the classes of this library know.
/// This costs one virtual call, where @c dynamic_cast compares the names of classes. Unlike other
/// queries it takes no reference, so @c QueryInterface has to answer with exactly a @c T*.
/// @tparam T The class
/// @param object The interface, or @c nullptr
/// @returns The object, @c nullptr if there is none or if somebody else implements the interface
template <typename T> [[nodiscard]] auto findObject(IUnknown* object) -> T* {
  void* pObject = nullptr;

  if (object == nullptr || FAILED(object->QueryInterface(T::kObjectId, &pObject))) {
    return nullptr;
  }

  return static_cast<T*>(pObject);
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_OBJECT_LOOKUP_HXX
