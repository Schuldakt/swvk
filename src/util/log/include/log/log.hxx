/// @file log.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Logger that writes to a text file and to the Wine console
/// @version 0.1
/// @date 2026-12-23

#ifndef SWVK_LOG_LOG_HXX
#define SWVK_LOG_LOG_HXX

#include <core/config>

#include <fstream>
#include <optional>
#include <string>
#include <string_view>

#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

enum class LogLevel : uint8t {
  kTrace = 0,
  kDebug = 1,
  kInfo  = 2,
  kWarn  = 3,
  kError = 4,
  kNone  = 5,
};

/// @brief Signature of ntdll's @c __wine_dbg_output
using WineLogOutputFn = int(__cdecl*)(const char*);

/// @brief Logger
///
/// Logger for one DLL. Creates a text file and writes all log messages to that file. The minimum
/// level comes from @c SWVK_LOG_LEVEL and the directory from @c SWVK_LOG_PATH.
class Logger {

  public:
    /// @param fileName Name of the log file, appended to the executable name. If empty, no file
    ///                 is written.
    explicit Logger(dakt::string_view fileName) noexcept;
    ~Logger()                                       = default;

    Logger(const Logger&)                           = delete;
    Logger(Logger&&)                                = delete;
    auto        operator=(const Logger&) -> Logger& = delete;
    auto        operator=(Logger&&) -> Logger&      = delete;

    static void trace(const dakt::string& msg);
    static void debug(const dakt::string& msg);
    static void info(const dakt::string& msg);
    static void warn(const dakt::string& msg);
    static void error(const dakt::string& msg);
    static void log(LogLevel level, const dakt::string& msg);

    /// @returns The lowest level that gets logged
    [[nodiscard]] static auto logLevel() noexcept -> LogLevel { return instance.m_min_level; }

  private:
    /// The logger of this module. Defined once by the module's entry point file.
    static Logger instance;

    LogLevel      m_min_level = LogLevel::kInfo;
    dakt::string  m_file_name;

    Mutex         m_mutex;
    /// Empty until the first message: a stream cannot be created without the risk of an
    /// exception, and the logger is created during static initialization
    dakt::optional<dakt::ofstream> m_file_stream;

    bool                           m_initialized     = false;

    WineLogOutputFn                m_wine_log_output = nullptr;

    void                           emitMsg(LogLevel level, const dakt::string& msg);

    /// @param base Name of the log file
    /// @param wineConsole Whether messages already go to Wine's console output
    /// @returns Path of the log file, or an empty string if no file should be written
    [[nodiscard]] static auto getFileName(const dakt::string& base, bool wineConsole)
      -> dakt::string;

    [[nodiscard]] static auto getMinLogLevel() -> LogLevel;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_LOG_LOG_HXX
