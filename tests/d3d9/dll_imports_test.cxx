/// @file dll_imports_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks that the built d3d9.dll needs no Visual C++ run-time library
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief A DLL or a program as it is in the file
class PeFile {

  public:
    explicit PeFile(const dakt::filesystem::path& path) {
      dakt::ifstream file(path, dakt::ios::binary);
      m_data.assign(dakt::istreambuf_iterator<char>(file), dakt::istreambuf_iterator<char>());

      const auto  Dos     = read<IMAGE_DOS_HEADER>(0U);
      const auto  Headers = static_cast<usize>(Dos.e_lfanew);
      m_headers           = read<IMAGE_NT_HEADERS64>(Headers);

      if (Dos.e_magic != IMAGE_DOS_SIGNATURE || m_headers.Signature != IMAGE_NT_SIGNATURE) {
        throw dakt::runtime_error("this is no DLL");
      }

      for (usize i = 0U; i < m_headers.FileHeader.NumberOfSections; i++) {
        m_sections.push_back(read<IMAGE_SECTION_HEADER>(
          Headers + sizeof(IMAGE_NT_HEADERS64) + (i * sizeof(IMAGE_SECTION_HEADER))));
      }
    }

    /// @returns Names of the DLLs that are loaded with this one, or on first use, in lower case
    [[nodiscard]] auto imports() const -> dakt::vector<dakt::string> {
      dakt::vector<dakt::string> names;

      forEach<IMAGE_IMPORT_DESCRIPTOR>(
        IMAGE_DIRECTORY_ENTRY_IMPORT,
        [&](const IMAGE_IMPORT_DESCRIPTOR& entry) -> bool { return add(names, entry.Name); });
      forEach<IMAGE_DELAYLOAD_DESCRIPTOR>(
        IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT,
        [&](const IMAGE_DELAYLOAD_DESCRIPTOR& entry) -> bool {
          return add(names, entry.DllNameRVA);
        });
      return names;
    }

  private:
    dakt::vector<char>                 m_data;
    IMAGE_NT_HEADERS64                 m_headers = {};
    dakt::vector<IMAGE_SECTION_HEADER> m_sections;

    template <typename T> [[nodiscard]] auto read(usize offset) const -> T {
      if (offset > m_data.size() || m_data.size() - offset < sizeof(T)) {
        throw dakt::runtime_error("the file is too short");
      }

      T value = {};
      dakt::memcpy(&value, dakt::span(m_data).subspan(offset).data(), sizeof(T));
      return value;
    }

    /// @param address Address relative to the start of the loaded DLL
    /// @returns Offset in the file
    [[nodiscard]] auto offsetOf(DWORD address) const -> usize {
      for (const IMAGE_SECTION_HEADER& section : m_sections) {
        if (address
            >= section.VirtualAddress
            && address
            - section.VirtualAddress
            < section.SizeOfRawData) {
          return usize{address} - section.VirtualAddress + section.PointerToRawData;
        }
      }

      throw dakt::runtime_error("an address is in no section");
    }

    /// @brief Calls a function with the entries of a table until it returns @c false
    template <typename T, typename Fn> void forEach(usize directory, const Fn& fn) const {
      const DWORD dwAddress =
        dakt::span(m_headers.OptionalHeader.DataDirectory)[directory].VirtualAddress;

      if (dwAddress != 0U) {
        for (usize offset = offsetOf(dwAddress); fn(read<T>(offset)); offset += sizeof(T)) {
        }
      }
    }

    /// @returns Whether there was a name
    auto add(dakt::vector<dakt::string>& names, DWORD address) const -> bool {
      if (address == 0U) {
        return false;
      }

      dakt::string name;

      for (const char cLetter : dakt::span(m_data).subspan(offsetOf(address))) {
        if (cLetter == '\0') {
          break;
        }

        const bool bUpper = cLetter >= 'A' && cLetter <= 'Z';
        name.push_back(bUpper ? static_cast<char>(cLetter - 'A' + 'a') : cLetter);
      }

      names.push_back(name);
      return true;
    }
};

auto run() -> int {
  constexpr auto kForbidden = dakt::to_array<dakt::string_view>(
    {"msvcp", "vcruntime", "ucrtbase", "api-ms-win-crt-", "concrt", "msvcr"});

  test::Checker                    checker;
  const dakt::vector<dakt::string> Names = PeFile(SWVK_TESTS_D3D9_DLL).imports();

  // Shows that the table was found
  checker.check(dakt::ranges::find(Names, "kernel32.dll") != Names.end(), "it needs Windows");

  for (const dakt::string& name : Names) {
    const bool bForbidden =
      dakt::ranges::any_of(kForbidden, [&name](dakt::string_view prefix) -> bool {
        return name.starts_with(prefix);
      });
    checker.check(!bForbidden, name);
    dakt::cout << "  " << name << '\n';
  }

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
