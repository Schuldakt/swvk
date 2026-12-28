/// @file config.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Configuration options read from a file and the environment
/// @version 0.1
/// @date 2026-12-21

#ifndef SWVK_CONFIG_CONFIG_HXX
#define SWVK_CONFIG_CONFIG_HXX

#include <core/config>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Tri-state
///
/// Used to conditionally override booleans if desired.
enum class Tristate : int8t {
  kAuto  = -1,
  kFalse = 0,
  kTrue  = 1,
};

/// @brief Applies tristate option
///
/// Overrides the given value if @p state is @c kTrue or @c kFalse, and leaves it intact otherwise.
/// @param option The value to override
/// @param state Tristate to apply
constexpr void applyTristate(bool& option, Tristate state) noexcept {
  option = (option && state != Tristate::kFalse) || state == Tristate::kTrue;
}

/// @brief Config option set
///
/// Stores configuration options as a set of key-value pairs.
class Config {

  public:
    /// @brief An option name and its value
    using Option = dakt::pair<dakt::string, dakt::string>;

    /// @brief Merges two configuration sets
    ///
    /// Options specified in this config object will not be overridden if they are specified in
    /// the second config object.
    /// @param other Config set to merge
    void merge(const Config& other);

    /// @brief Sets an option, replacing any earlier value
    /// @param key Option name
    /// @param value Option value
    void setOption(const dakt::string& key, const dakt::string& value);

    /// @brief Parses an option value
    ///
    /// Retrieves the option value as a string, and then tries to convert that string to the given
    /// type. If the option is not defined, or its value cannot be parsed, this method returns the
    /// fallback value. A string option that is defined with an empty value is an empty string.
    ///
    /// Supports @c bool, @c int32t, @c float, @c Tristate and @c dakt::string.
    /// @tparam T Return value type
    /// @param option Option name
    /// @param fallback Fallback value
    /// @returns Parsed option value
    template <typename T>
    [[nodiscard]] auto getOption(const dakt::string& option, T fallback = T()) const -> T {
      // The parsers only assign on success
      if (const dakt::string* pValue = findOption(option); pValue != nullptr) {
        parseOptionValue(*pValue, fallback);
      }

      return fallback;
    }

    /// @brief Logs option values
    ///
    /// Prints the effective configuration to the log for debugging purposes.
    void logOptions() const;

    /// @brief Parses one line of a configuration file
    ///
    /// A line is either <tt>key = value</tt> or a <tt>[name.exe]</tt> section header. Options
    /// after a section header only apply if the header names @p exeName. Anything else, such as
    /// a comment, is ignored.
    /// @param line The line
    /// @param exeName Name of the running executable
    /// @param active Whether options are currently applied. Updated by section headers.
    void parseLine(dakt::string_view line, dakt::string_view exeName, bool& active);

    /// @brief Retrieves user configuration
    ///
    /// Reads options from the file named by @c SWVK_CONFIG_FILE, or @c swvk.conf in the working
    /// directory, and then from the semicolon-separated @c SWVK_CONFIG environment variable.
    /// @returns User-defined configuration options, empty if there are none
    [[nodiscard]] static auto getUserConfig() -> Config;

  private:
    /// The options, sorted by name. A sorted vector and not a hash map, because moving a hash
    /// map can throw with some standard libraries, which would make this class throw on a move.
    dakt::vector<Option> m_options;

    /// @returns Index of the first option whose name is not less than @p key
    [[nodiscard]] auto lowerBound(dakt::string_view key) const -> usize;

    /// @returns The value of an option, or @c nullptr if it is not defined
    [[nodiscard]] auto findOption(const dakt::string& option) const -> const dakt::string*;

    static auto        parseOptionValue(const dakt::string& value, dakt::string& result) -> bool;
    static auto        parseOptionValue(const dakt::string& value, bool& result) -> bool;
    static auto        parseOptionValue(const dakt::string& value, int32t& result) -> bool;
    static auto        parseOptionValue(const dakt::string& value, float& result) -> bool;
    static auto        parseOptionValue(const dakt::string& value, Tristate& result) -> bool;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_CONFIG_CONFIG_HXX
