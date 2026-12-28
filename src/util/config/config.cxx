/// @file config.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Configuration options read from a file and the environment
/// @version 0.1
/// @date 2026-12-21

#include <core/config>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <config/config.hxx>
#include <log/log.hxx>
#include <util/env.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr auto isWhitespace(char ch) noexcept -> bool {
  return ch == ' ' || ch == '\t' || ch == '\r';
}

constexpr auto isDigit(char ch) noexcept -> bool {
  return ch >= '0' && ch <= '9';
}

constexpr auto isValidKeyChar(char ch) noexcept -> bool {
  return isDigit(ch)
         || (ch >= 'A' && ch <= 'Z')
         || (ch >= 'a' && ch <= 'z')
         || ch
         == '.'
         || ch
         == '_';
}

/// @returns @p text without its leading whitespace
constexpr auto skipWhitespace(dakt::string_view text) noexcept -> dakt::string_view {
  const auto Count =
    dakt::ranges::distance(text.begin(), dakt::ranges::find_if_not(text, isWhitespace));
  return text.substr(static_cast<usize>(Count));
}

/// @brief Parses a whole string as a number
/// @returns Whether all of @p text was a number that fits into @p result
template <typename T> auto parseNumber(dakt::string_view text, T& result) -> bool {
  T          value = {};
  const auto Parsed =
    dakt::from_chars(dakt::to_address(text.begin()), dakt::to_address(text.end()), value);

  if (Parsed.ec != dakt::errc() || Parsed.ptr != dakt::to_address(text.end())) {
    return false;
  }

  result = value;
  return true;
}

/// @brief Looks up a case-insensitive keyword
template <typename V, usize N>
auto parseKeyword(const dakt::string&                                     text,
                  const dakt::array<dakt::pair<dakt::string_view, V>, N>& keywords,
                  V&                                                      result) -> bool {
  const dakt::string Lower = str::toLower(text);
  for (const auto& [name, value] : keywords) {
    if (name == Lower) {
      result = value;
      return true;
    }
  }

  return false;
}

} // namespace

void Config::merge(const Config& other) {
  // Options that are already set are kept
  for (const Option& option : other.m_options) {
    const usize Index = lowerBound(option.first);

    if (Index == m_options.size() || m_options[Index].first != option.first) {
      m_options.insert(dakt::next(m_options.begin(), static_cast<ptrdifft>(Index)), option);
    }
  }
}

void Config::setOption(const dakt::string& key, const dakt::string& value) {
  const usize Index = lowerBound(key);

  if (Index < m_options.size() && m_options[Index].first == key) {
    m_options[Index].second = value;
  } else {
    m_options.emplace(dakt::next(m_options.begin(), static_cast<ptrdifft>(Index)), key, value);
  }
}

auto Config::findOption(const dakt::string& option) const -> const dakt::string* {
  const usize Index = lowerBound(option);
  return Index < m_options.size() && m_options[Index].first == option ? &m_options[Index].second
                                                                      : nullptr;
}

auto Config::lowerBound(dakt::string_view key) const -> usize {
  return static_cast<usize>(dakt::ranges::distance(
    m_options.begin(), dakt::ranges::lower_bound(m_options, key, {}, &Option::first)));
}

auto Config::parseOptionValue(const dakt::string& value, dakt::string& result) -> bool {
  result = value;
  return true;
}

auto Config::parseOptionValue(const dakt::string& value, bool& result) -> bool {
  static constexpr auto kLookup = dakt::to_array<dakt::pair<dakt::string_view, bool>>({
   { "true",  true},
   {"false", false},
  });

  return parseKeyword(value, kLookup, result);
}

auto Config::parseOptionValue(const dakt::string& value, int32t& result) -> bool {
  // Digits with an optional minus sign; '+' is not allowed, and from_chars does not accept it
  return parseNumber(value, result);
}

auto Config::parseOptionValue(const dakt::string& value, float& result) -> bool {
  // Digits with an optional minus sign and an optional fraction. There has to be a digit on
  // both sides of the decimal point, and exponents, "inf" and "nan" are not allowed.
  const dakt::string_view Text   = value;
  const dakt::string_view Digits = Text.starts_with('-') ? Text.substr(1U) : Text;
  const usize             Point  = Digits.find('.');

  const dakt::string_view Whole  = Digits.substr(0U, Point);
  const dakt::string_view Fraction =
    Point == dakt::string_view::npos ? dakt::string_view("0") : Digits.substr(Point + 1U);

  if (Whole.empty()
      || Fraction.empty()
      || !dakt::ranges::all_of(Whole, isDigit)
      || !dakt::ranges::all_of(Fraction, isDigit)) {
    return false;
  }

  float fParsed = 0.0F;

  if (!parseNumber(Text, fParsed) || !dakt::isfinite(fParsed)) {
    return false;
  }

  result = fParsed;
  return true;
}

auto Config::parseOptionValue(const dakt::string& value, Tristate& result) -> bool {
  static constexpr auto kLookup = dakt::to_array<dakt::pair<dakt::string_view, Tristate>>({
   { "true",  Tristate::kTrue},
   {"false", Tristate::kFalse},
   { "auto",  Tristate::kAuto},
  });

  return parseKeyword(value, kLookup, result);
}

void Config::parseLine(dakt::string_view line, dakt::string_view exeName, bool& active) {
  dakt::string_view rest = skipWhitespace(line);

  if (rest.starts_with('[')) {
    // A section header: everything up to the last closing bracket names an executable. Without a
    // closing bracket the name is empty.
    rest.remove_prefix(1U);
    const usize Close = rest.rfind(']');
    active            = (Close != dakt::string_view::npos ? rest.substr(0U, Close) : "") == exeName;
    return;
  }

  const auto KeyLength = static_cast<usize>(
    dakt::ranges::distance(rest.begin(), dakt::ranges::find_if_not(rest, isValidKeyChar)));
  const dakt::string Key(rest.substr(0U, KeyLength));

  // The key has to be followed by a '='
  rest = skipWhitespace(rest.substr(KeyLength));

  if (!rest.starts_with('=')) {
    return;
  }

  // The value ends at the first whitespace outside of double quotes; the quotes are dropped
  dakt::string value;
  bool         insideString = false;

  for (const char cUnit : skipWhitespace(rest.substr(1U))) {
    if (!insideString && isWhitespace(cUnit)) {
      break;
    }

    if (cUnit == '"') {
      insideString = !insideString;
    } else {
      value += cUnit;
    }
  }

  if (active) {
    setOption(Key, value);
  }
}

auto Config::getUserConfig() -> Config {
  Config config;

  // Load either $SWVK_CONFIG_FILE or $PWD/swvk.conf
  dakt::string       filePath = env::getEnvVar("SWVK_CONFIG_FILE");
  const dakt::string ConfLine = env::getEnvVar("SWVK_CONFIG");

  if (filePath.empty()) {
    filePath = "swvk.conf";
  }

  // Open the file if it exists
  dakt::ifstream stream(str::toPath(filePath));

  if (!stream && ConfLine.empty()) {
    return config;
  }

  const dakt::string ExeName = env::getExeName();

  if (stream) {
    // Inform the user that we loaded a file, might help when debugging configuration issues
    Logger::info(str::format("Found config file: ", filePath));

    // Parse the file line by line
    bool         active = true;
    dakt::string line;

    while (dakt::getline(stream, line)) {
      config.parseLine(line, ExeName, active);
    }
  }

  if (!ConfLine.empty()) {
    // Inform the user that we are parsing config from the environment, might help when
    // debugging configuration issues
    Logger::info(str::format("Found config env: ", ConfLine));

    bool active = true;

    for (const dakt::string_view Line : str::split(ConfLine, ";")) {
      config.parseLine(Line, ExeName, active);
    }
  }

  return config;
}

void Config::logOptions() const {
  if (m_options.empty()) {
    return;
  }

  Logger::info("Effective configuration:");

  for (const auto& [Key, Value] : m_options) {
    Logger::info(str::format("  ", Key, " = ", Value));
  }
}

DAKTLIB_END_NAMESPACE_SWVK
