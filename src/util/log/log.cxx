/// @file log.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Logger that writes to a text file and to the Wine console
/// @version 0.1
/// @date 2026-12-23

#include <core/config>

#include <array>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <com/include.hxx>
#include <log/log.hxx>
#include <util/env.hxx>
#include <util/library.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger::Logger(dakt::string_view fileName) noexcept {
  // A logger is created during static initialization, where nothing can catch an exception
  try {
    m_file_name = fileName;
    m_min_level = getMinLogLevel();
  } catch (...) {
    m_min_level = LogLevel::kInfo;
  }
}

void Logger::trace(const dakt::string& msg) {
  instance.emitMsg(LogLevel::kTrace, msg);
}

void Logger::debug(const dakt::string& msg) {
  instance.emitMsg(LogLevel::kDebug, msg);
}

void Logger::info(const dakt::string& msg) {
  instance.emitMsg(LogLevel::kInfo, msg);
}

void Logger::warn(const dakt::string& msg) {
  instance.emitMsg(LogLevel::kWarn, msg);
}

void Logger::error(const dakt::string& msg) {
  instance.emitMsg(LogLevel::kError, msg);
}

void Logger::log(LogLevel level, const dakt::string& msg) {
  instance.emitMsg(level, msg);
}

void Logger::emitMsg(LogLevel level, const dakt::string& msg) {
  static constexpr auto kPrefixes = dakt::to_array<dakt::string_view>({
   "trace: ",
   "debug: ",
   "info:  ",
   "warn:  ",
   "error: ",
  });

  if (level < m_min_level) {
    return;
  }

  const dakt::scoped_lock Lock(m_mutex);

  const dakt::string_view Prefix = kPrefixes.at(static_cast<usize>(level));

  if (!dakt::exchange(m_initialized, true)) {
    m_wine_log_output =
      util::procAddress<WineLogOutputFn>(::GetModuleHandleA("ntdll.dll"), "__wine_dbg_output");

    const bool         bWineConsole = m_wine_log_output != nullptr;

    const dakt::string Path         = getFileName(m_file_name, bWineConsole);

    if (!Path.empty()) {
      // Keep the log of the session before this one: a first launch is often the one of interest
      dakt::error_code ignored;
      dakt::filesystem::rename(str::toPath(Path), str::toPath(Path + ".1"), ignored);
      m_file_stream.emplace(str::toPath(Path));
    }
  }

  dakt::istringstream stream(msg);
  dakt::string        line;

  while (dakt::getline(stream, line, '\n')) {
    dakt::string adjusted(Prefix);
    adjusted += line;
    adjusted += '\n';

    if (m_wine_log_output != nullptr) {
      // __wine_dbg_output tries to buffer lines up to 1020 characters including null terminator,
      // and will cause a hang if we submit anything longer than that even in consecutive calls.
      // Work around this by splitting long lines into multiple lines.
      constexpr usize kMaxDebugBufferLength = 1018U;

      for (usize i = 0; i < adjusted.size(); i += kMaxDebugBufferLength) {
        dakt::string chunk = adjusted.substr(i, kMaxDebugBufferLength);

        if (chunk.back() != '\n') {
          chunk += '\n';
        }

        m_wine_log_output(chunk.c_str());
      }
    }

    // Don't log anything to stderr if we're not on wine. Usually games are compiled as gui apps
    // anyway, and emitting anything to the standard output streams can crash certain games.

    if (m_file_stream.has_value() && m_file_stream->good()) {
      *m_file_stream << adjusted;
      m_file_stream->flush();
    }
  }
}

auto Logger::getFileName(const dakt::string& base, bool wineConsole) -> dakt::string {
  dakt::string path = env::getEnvVar("SWVK_LOG_PATH");

  if (path == "none" || base.empty()) {
    return {};
  }

  // Don't create a log file if we're writing to wine's console output
  if (path.empty() && wineConsole) {
    return {};
  }

  if (!path.empty() && path.back() != '/') {
    path += '/';
  }

  path += env::getExeBaseName();
  path += '_';
  path += base;
  return path;
}

auto Logger::getMinLogLevel() -> LogLevel {
  struct NamedLevel {
      dakt::string_view name;
      LogLevel          level;
  };

  static constexpr auto kLevels   = dakt::to_array<NamedLevel>({
   {.name = "trace", .level = LogLevel::kTrace},
   {.name = "debug", .level = LogLevel::kDebug},
   { .name = "info",  .level = LogLevel::kInfo},
   { .name = "warn",  .level = LogLevel::kWarn},
   {.name = "error", .level = LogLevel::kError},
   { .name = "none",  .level = LogLevel::kNone},
  });

  const dakt::string    LevelName = env::getEnvVar("SWVK_LOG_LEVEL");
  // No iterator is named here: it is a pointer with some standard libraries and a class with
  // others, and the two need different declarations to pass lint
  for (const NamedLevel& named : kLevels) {
    if (named.name == LevelName) {
      return named.level;
    }
  }

  return LogLevel::kInfo;
}

DAKTLIB_END_NAMESPACE_SWVK
