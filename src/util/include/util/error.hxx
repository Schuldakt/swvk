/// @file error.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Generic exception type
/// @version 0.1
/// @date 2026-12-21

#ifndef SWVK_UTIL_ERROR_HXX
#define SWVK_UTIL_ERROR_HXX

#include <core/config>

#include <exception>
#include <string>
#include <utility>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief SWVK Error
///
/// A generic exception class that stores a message. Exceptions should be logged. Unlike the
/// DXVK error it is a standard exception, so that a catch-all handler can report it.
class SwvkError : public dakt::exception {

  public:
    SwvkError() = default;
    explicit SwvkError(dakt::string&& msg)
        : m_msg(dakt::move(msg)) {}

    [[nodiscard]] auto msg() const noexcept -> const dakt::string& { return m_msg; }

    [[nodiscard]] auto what() const noexcept -> const char* override { return m_msg.c_str(); }

  private:
    dakt::string m_msg;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_ERROR_HXX