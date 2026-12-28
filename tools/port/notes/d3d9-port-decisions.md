---
name: d3d9-port-decisions
description: "Design and lint decisions the user made during the DXVK D3D9 port (Rc ctors, fn-pointer cast helper, Vector4 layout, dropped files, tooling)"
metadata:
  node_type: memory
  type: project
  originSessionId: 8e9b86cc-0672-46f2-a8ff-79aeabfcb623
  modified: 2026-12-25T07:44:18.799Z
---

Decisions made by the user on 2026-12-24/25 while porting DXVK's D3D9 path. See
[[d3d9-port-scope]] for what is ported at all.

- **Rc<T>**: `Rc(T*)` is `explicit`; `nullptr_t` and Derived-to-Base converting ctors stay
  implicit with `// NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor)` (listed in CLAUDE.md
  lint exceptions). New objects: `makeRc<T>(args...)` or `Rc<T>(new T)`.
- **Function-pointer casts** (GetProcAddress/dlsym results): one template helper holds the only
  `reinterpret_cast` with `NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)`; callers stay
  cast-free. `dakt::bit_cast`/memcpy between pointers is rejected by
  bugprone-bitwise-pointer-cast, so they are not an alternative.
- **Vector4Base**: no union. Only member is `dakt::array<T,4> data`; components via `x()`…`w()`;
  r/g/b/a dropped; splat ctor explicit.
- **Dropped as unused by D3D9**: `util_enum.h` (ENUM_NAME macros; names are written as explicit
  `case X: return "X";`), `log_debug` (TRACE macro), `util_likely.h`, `util_flags.h`
  (dakt::Flags replaces it).
- **`.clang-format`**: `EnumTrailingComma` changed Remove → Insert because
  readability-trailing-comma requires the comma (I made this change and told the user).
- **Container indexing**: the user disabled
  `cppcoreguidelines-pro-bounds-avoid-unchecked-container-access` (2026-12-25) and then
  `cppcoreguidelines-pro-bounds-constant-array-index` (2026-12-25, before the device cluster) in
  `.clang-tidy` themselves. Plain `operator[]` is fine on vector, span, string and on
  `std::array` with a runtime index. Existing `dakt::span(arr)[i]` workarounds may stay; do not
  write new ones. C arrays are still forbidden, and Vulkan struct array members are still read
  through a span or range functions (no pointer arithmetic, no array-to-pointer decay).
- **Template lint**: clang-tidy only checks template bodies once instantiated, so every header
  with templates needs a test TU inside the repo (a scratch file outside the repo does not pick
  up `.clang-tidy`) and the header must be linted through that test.
- Logger keeps the user's renames: `Logger::error`, env vars `SWVK_LOG_PATH` / `SWVK_LOG_LEVEL`.

**Why:** each one was a point where upstream behavior, the lint config and the style rules
conflicted; the user chose these resolutions.

**How to apply:** follow them in every later file; do not re-ask. Anything new that cannot pass
lint still has to be raised with the user before adding a NOLINT.

Tooling that works on this Mac:
- Windows branches compile with `cmake --build --preset windows-mingw`.
- Windows branches lint with
  `clang-tidy -p build-windows-mingw <file> --extra-arg-before=--target=x86_64-w64-mingw32
  --extra-arg=-nostdinc++ --extra-arg=-isystem$I/c++/16.2.0
  --extra-arg=-isystem$I/c++/16.2.0/x86_64-w64-mingw32 --extra-arg=-isystem$I` with
  `I=$(x86_64-w64-mingw32-g++ -print-sysroot)/x86_64-w64-mingw32/include`. Ignore
  misc-include-cleaner there for Win32 API symbols (real SDK headers are nested; unfixable).
- include-cleaner follows `// IWYU pragma: export` one level only; `com/include.hxx` exports
  `windows_base.h` by name for that reason.
- zsh does not word-split variables: use `${=FLAGS}`.

Naming detail found with the Windows lint: clang-tidy's Hungarian table knows the Win32 type
names, so a `const` local or pointer declared with one takes its prefix: `const DWORD dwSize`,
(`HANDLE h…`, `BOOL b…`, `WORD w…`, `ULONG ul…`). Check with the Windows lint when unsure.

Working habit that saves time: check.sh runs clang-format, which re-aligns declarations, so a
later exact-text patch of the same file often no longer matches. Patch by anchors (index of a
start marker and an end marker) or rewrite the whole file. Float literals other than 0 and 1
count as magic numbers (integers 0–4 are exempt), also in tests.
Function-pointer locals take the Hungarian prefix `pfn` (`auto* pfnSetTimerResolution = ...`);
`const auto X` / `const PFN_x pX` both fail. Unions from Win32 (`LARGE_INTEGER`) are read and
written whole with `dakt::bit_cast<int64t>(value)` to avoid union member access.
Vulkan: include `<vulkan/loader.hxx>` (exports vulkan_core.h, vulkan_win32.h, vk_platform.h);
never define VK_USE_PLATFORM_* or include `<vulkan/vulkan.h>`.
- **Flag bits**: the user disabled `bugprone-signed-bitwise` in `.clang-tidy` (2026-12-25), so
  Vulkan/D3D9/Win32 flags use the normal C idiom (`A | B`, `flags & BIT`). Still avoid shifting
  by signed counts.
- **Vulkan struct init**: partial designated initializers warn (-Wmissing-field-initializers,
  -Werror in CI). Write `VkFoo info = {}; info.sType = ...; info.x = ...;` or initialize every
  field. Small structs (VkExtent2D, VkImageSubresource...) can use full designated init.
Vulkan handle locals (`VkSurfaceKHR`, `VkImage`, ...) are pointer types on 64-bit, so the naming
rule for local pointers applies: CamelCase without prefix (`VkSurfaceKHR Surface`). Win32
`const LONG` locals take `l` (`lStatus`). Win32 structs with unions (`DEVMODEW`): read the
union members by offset with memcpy (see `readField` in src/wsi), never by member access.

Differential testing against the real upstream code works and should be used for algorithmic
files: in the scratchpad, compile the unmodified upstream .cpp with upstream's include paths
(`-I$UP/src -I$UP/include/native/windows -I$UP/include/native/directx
-I$UP/include/vulkan/include`), expose it through a small `extern "C"` wrapper TU, compile the
port and a randomized driver with this repo's include paths, link all four objects and compare
every result (the two header sets cannot share a TU). The in-repo test then checks invariants
only, since the repo must not depend on the upstream clone.
