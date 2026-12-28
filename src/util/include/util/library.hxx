/// @file library.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Loads dynamic libraries and looks up their exported functions
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_UTIL_LIBRARY_HXX
#define SWVK_UTIL_LIBRARY_HXX

#include <core/config>

#include <type_traits>

#include <com/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace util {

/// @brief Pointer to a function
template <typename T>
concept FunctionPointer = dakt::is_pointer_v<T> && dakt::is_function_v<dakt::remove_pointer_t<T>>;

/// @brief Function pointer type that only stands for "some function"
using AnyFunction       = void (*)();

/// @brief Converts an untyped function pointer to the type of the function it points to
///
/// This is the one place that holds the @c reinterpret_cast the language requires for that. Used
/// for addresses that come from a symbol lookup: @c GetProcAddress and
/// @c vkGetInstanceProcAddr. The caller is responsible for @c Fn matching the real signature.
/// @tparam Fn Function pointer type of the symbol
/// @tparam From Function pointer type the lookup returned
/// @param function The function, may be @c nullptr
template <FunctionPointer Fn, FunctionPointer From>
[[nodiscard]] constexpr auto functionCast(From function) noexcept -> Fn {
  // GCC only accepts converting between unrelated function types by way of void (*)()
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
  return reinterpret_cast<Fn>(reinterpret_cast<AnyFunction>(function));
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
}

/// @brief Loads a dynamic library
/// @param name File name or path of the library
/// @returns Handle of the library, or @c nullptr if it could not be loaded
[[nodiscard]] inline auto loadLibrary(const char* name) noexcept -> HMODULE {
  return ::LoadLibraryA(name);
}

/// @brief Unloads a library returned by @ref loadLibrary
/// @param library Library handle. Must not be @c nullptr.
inline void freeLibrary(HMODULE library) noexcept {
  ::FreeLibrary(library);
}

/// @brief Looks up a function exported by a library
///
/// The caller is responsible for @c Fn matching the real signature of the symbol.
/// @tparam Fn Function pointer type of the symbol
/// @param library Library handle, may be @c nullptr
/// @param name Symbol name
/// @returns The function, or @c nullptr if the library is null or has no such symbol
template <FunctionPointer Fn>
[[nodiscard]] auto procAddress(HMODULE library, const char* name) noexcept -> Fn {
  if (library == nullptr) {
    return nullptr;
  }

  return functionCast<Fn>(::GetProcAddress(library, name));
}

} // namespace util

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_LIBRARY_HXX
