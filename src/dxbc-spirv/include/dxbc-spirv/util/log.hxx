/// @file log.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Log messages of the shader translator
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_UTIL_LOG_HXX
#define SWVK_DXBC_SPIRV_UTIL_LOG_HXX

#include <core/config>

#include <string_view>

#include <log/log.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::util {

/// @brief Names the shader that the current thread is working on
///
/// While an object of this class exists, the messages of its thread start with the name of the
/// shader. Objects can be nested; the innermost one applies.
class LogContext {
  public:
    /// @param shaderName Name of the shader. Must outlive the object.
    explicit LogContext(dakt::string_view shaderName DAKTLIB_LIFETIMEBOUND) noexcept
        : m_previous(current()) {
      current() = shaderName;
    }

    ~LogContext() { current() = m_previous; }

    LogContext(const LogContext&)                    = delete;
    LogContext(LogContext&&)                         = delete;
    auto operator=(const LogContext&) -> LogContext& = delete;
    auto operator=(LogContext&&) -> LogContext&      = delete;

    /// @returns Name of the shader the current thread is working on, or an empty string
    [[nodiscard]] static auto current() noexcept -> dakt::string_view&;

  private:
    dakt::string_view m_previous;
};

/// @brief Logs a message that is made by printing the arguments one after another
///
/// Nothing is printed if @p level is below the level of the project's logger.
template <typename... Args> void logMessage(LogLevel level, const Args&... args) {
  if (level < Logger::logLevel()) {
    return;
  }

  const dakt::string_view Shader = LogContext::current();
  Logger::log(level, str::format(Shader, Shader.empty() ? "" : ": ", args...));
}

template <typename... Args> void logError(const Args&... args) {
  logMessage(LogLevel::kError, args...);
}

template <typename... Args> void logWarn(const Args&... args) {
  logMessage(LogLevel::kWarn, args...);
}

template <typename... Args> void logDebug(const Args&... args) {
  logMessage(LogLevel::kDebug, args...);
}

} // namespace dxbc_spv::util

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_UTIL_LOG_HXX
