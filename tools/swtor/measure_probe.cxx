/// @file measure_probe.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief A d3d9.dll that measures the frames, threads and memory of another d3d9.dll
/// @version 0.1
/// @date 2026-12-26
///
/// The DLL loads the one that SWVK_PROBE_DLL names and returns its objects. It replaces two entries
/// of their tables of methods, CreateDevice and Present. Environment:
///
///   SWVK_PROBE_DLL     the d3d9.dll to measure
///   SWVK_PROBE_OUT     path of the output, without extension
///   SWVK_PROBE_MARKS   frames, separated by commas, before which the processor time of every
///                      thread and the memory are written
///   SWVK_PROBE_MEMORY  write the memory every this many frames, too
///   SWVK_PROBE_STOP    end the process at this frame
///
/// <out>.bin has the time of every call of Present in nanoseconds, as 64-bit integers, without the
/// time that the marks take. <out>.marks is text:
///
///   mark <frame> <ns> <time stamp counter> <thread that presents>
///   thread <id> <cycles> <processor time in 100 ns> <name>
///   memory <frame> <video memory> <shared memory> <working set> <private bytes>
///   stats <frame> <text>    from the DLL, if it exports swvkMeasureStats
///
/// Not part of the CMake build. tools/swtor/measure_replay.py builds and uses it.

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <d3d9.h>
#include <dxgi1_4.h>
#include <intrin.h>
#include <windows.h>

// These need the types of windows.h
#include <psapi.h>
#include <tlhelp32.h>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Position of IDirect3D9::CreateDevice in the table of methods
constexpr usize kCreateDevice = 16U;
/// @brief Position of IDirect3DDevice9::Present in the table of methods
constexpr usize kPresent      = 17U;
/// @brief More frames than any trace has
constexpr usize kMaxFrames    = 1U << 20U;
/// @brief Space for the text of swvkMeasureStats
constexpr usize kStatsSize    = 1U << 20U;
/// @brief Bits of the lower half of a FILETIME
constexpr uint32t kHalfBits   = 32U;

using PfnCreate               = IDirect3D9*(WINAPI*)(UINT);
using PfnCreateDevice         = HRESULT(WINAPI*)(
  IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
using PfnPresent =
  HRESULT(WINAPI*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
/// @brief Writes a text without line breaks and returns its length
using PfnStats = usize (*)(IDirect3DDevice9*, char*, usize);

struct State {
    PfnCreateDevice      createDevice = nullptr;
    PfnPresent           present      = nullptr;
    PfnStats             stats        = nullptr;
    IDXGIAdapter3*       adapter      = nullptr;
    dakt::vector<int64t> times;
    dakt::vector<usize>  marks;
    dakt::string         text;
    int64t               overhead    = 0;
    usize                memoryEvery = 0U;
    usize                stop        = 0U;
};

auto state() -> State& {
  static State instance;
  return instance;
}

auto now() -> int64t {
  const auto Now = dakt::chrono::steady_clock::now().time_since_epoch();
  return dakt::chrono::duration_cast<dakt::chrono::nanoseconds>(Now).count();
}

auto environment(const char* name) -> dakt::string {
  dakt::array<char, MAX_PATH> value = {};
  const DWORD                 dwLength =
    GetEnvironmentVariableA(name, value.data(), static_cast<DWORD>(value.size()));
  return dwLength < value.size() ? dakt::string(value.data(), dwLength) : dakt::string();
}

auto toNumber(dakt::string_view text) -> usize {
  usize value = 0U;
  dakt::from_chars(text.data(), dakt::to_address(text.end()), value);
  return value;
}

void append(dakt::string_view word) {
  state().text += word;
  state().text += ' ';
}

void append(uint64t value) {
  append(dakt::to_string(value));
}

/// @brief Replaces a method of an object and returns the old one
template <typename Fn> auto replaceMethod(IUnknown* object, usize index, Fn method) -> Fn {
  Fn* const            pTable = *dakt::bit_cast<Fn**>(object);
  const dakt::span<Fn> Methods(pTable, index + 1U);

  if (Methods[index] == method) {
    return nullptr;
  }
  const Fn Old       = Methods[index];
  DWORD    dwProtect = 0U;
  VirtualProtect(&Methods[index], sizeof(Fn), PAGE_READWRITE, &dwProtect);
  Methods[index] = method;
  VirtualProtect(&Methods[index], sizeof(Fn), dwProtect, &dwProtect);
  return Old;
}

auto toInteger(FILETIME time) -> uint64t {
  return (static_cast<uint64t>(time.dwHighDateTime) << kHalfBits) | time.dwLowDateTime;
}

void writeThread(DWORD id) {
  HANDLE Thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);

  if (Thread == nullptr) {
    return;
  }
  ULONG64  cycles  = 0U;
  FILETIME created = {};
  FILETIME ended   = {};
  FILETIME kernel  = {};
  FILETIME user    = {};
  QueryThreadCycleTime(Thread, &cycles);
  GetThreadTimes(Thread, &created, &ended, &kernel, &user);

  dakt::string name;
  PWSTR        szWide = nullptr;

  if (SUCCEEDED(GetThreadDescription(Thread, &szWide)) && szWide != nullptr) {
    for (const wchar_t Letter : dakt::wstring_view(szWide)) {
      name += static_cast<char>(Letter);
    }
    LocalFree(szWide);
  }
  CloseHandle(Thread);

  append("thread");
  append(id);
  append(cycles);
  append(toInteger(kernel) + toInteger(user));
  state().text += name + '\n';
}

void writeThreads(usize frame) {
  append("mark");
  append(frame);
  append(static_cast<uint64t>(now()));
  append(__rdtsc());
  append(GetCurrentThreadId());
  state().text           += '\n';

  HANDLE        Snapshot  = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0U);
  THREADENTRY32 entry     = {};
  entry.dwSize            = sizeof(entry);

  for (BOOL more = Thread32First(Snapshot, &entry); more != FALSE;
       more      = Thread32Next(Snapshot, &entry)) {
    if (entry.th32OwnerProcessID == GetCurrentProcessId()) {
      writeThread(entry.th32ThreadID);
    }
  }
  CloseHandle(Snapshot);
}

void writeMemory(IDirect3DDevice9* device, usize frame) {
  DXGI_QUERY_VIDEO_MEMORY_INFO local  = {};
  DXGI_QUERY_VIDEO_MEMORY_INFO shared = {};
  PROCESS_MEMORY_COUNTERS_EX   memory = {};

  if (state().adapter != nullptr) {
    state().adapter->QueryVideoMemoryInfo(0U, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local);
    state().adapter->QueryVideoMemoryInfo(0U, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &shared);
  }
  GetProcessMemoryInfo(GetCurrentProcess(),
                       static_cast<PROCESS_MEMORY_COUNTERS*>(static_cast<void*>(&memory)),
                       sizeof(memory));
  append("memory");
  append(frame);
  append(local.CurrentUsage);
  append(shared.CurrentUsage);
  append(memory.WorkingSetSize);
  append(memory.PrivateUsage);
  state().text += '\n';

  if (state().stats != nullptr) {
    dakt::string stats(kStatsSize, '\0');
    stats.resize(state().stats(device, stats.data(), stats.size()));
    append("stats");
    append(frame);
    state().text += stats + '\n';
  }
}

void writeFile(const dakt::string& path, dakt::span<const dakt::byte> data) {
  HANDLE File = CreateFileA(
    path.c_str(), GENERIC_WRITE, 0U, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  DWORD dwWritten = 0U;
  WriteFile(File, data.data(), static_cast<DWORD>(data.size()), &dwWritten, nullptr);
  CloseHandle(File);
}

void writeResults() {
  if (!state().times.empty()) {
    const dakt::string Path = environment("SWVK_PROBE_OUT");
    writeFile(Path + ".bin", dakt::as_bytes(dakt::span(state().times)));
    writeFile(Path + ".marks", dakt::as_bytes(dakt::span(state().text)));
    state().times.clear();
  }
}

auto WINAPI timedPresent(IDirect3DDevice9* device,
                         const RECT*       source,
                         const RECT*       target,
                         HWND              window,
                         const RGNDATA*    dirty) -> HRESULT {
  State&       data  = state();
  const usize  Frame = data.times.size();
  const int64t Start = now();

  if (Frame < kMaxFrames) {
    data.times.push_back(Start - data.overhead);
    const bool bMark   = dakt::ranges::contains(data.marks, Frame);
    const bool bMemory = data.memoryEvery != 0U && Frame % data.memoryEvery == 0U;

    if (bMark) {
      writeThreads(Frame);
    }
    if (bMark || bMemory) {
      writeMemory(device, Frame);
      data.overhead += now() - Start;
    }
    if (data.stop != 0U && Frame == data.stop) {
      writeResults();
      TerminateProcess(GetCurrentProcess(), 0U);
    }
  }
  return data.present(device, source, target, window, dirty);
}

auto WINAPI timedCreateDevice(IDirect3D9*            parent,
                              UINT                   adapter,
                              D3DDEVTYPE             type,
                              HWND                   window,
                              DWORD                  flags,
                              D3DPRESENT_PARAMETERS* parameters,
                              IDirect3DDevice9**     device) -> HRESULT {
  const HRESULT hr = state().createDevice(parent, adapter, type, window, flags, parameters, device);
  if (SUCCEEDED(hr)) {
    state().times.reserve(kMaxFrames);
    if (const PfnPresent pfnOld = replaceMethod(*device, kPresent, &timedPresent);
        pfnOld != nullptr) {
      state().present = pfnOld;
    }
  }
  return hr;
}

/// @brief Finds the adapter whose memory is measured: the first one, which has the monitor
void openAdapter() {
  IDXGIFactory1* pFactory = nullptr;
  IDXGIAdapter*  pAdapter = nullptr;

  if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&pFactory)))) {
    if (SUCCEEDED(pFactory->EnumAdapters(0U, &pAdapter))) {
      pAdapter->QueryInterface(IID_PPV_ARGS(&state().adapter));
      pAdapter->Release();
    }
    pFactory->Release();
  }
}

void readOptions() {
  const dakt::string Marks = environment("SWVK_PROBE_MARKS");

  for (const auto Part : dakt::views::split(dakt::string_view(Marks), ',')) {
    state().marks.push_back(toNumber(dakt::string_view(Part)));
  }
  state().memoryEvery = toNumber(environment("SWVK_PROBE_MEMORY"));
  state().stop        = toNumber(environment("SWVK_PROBE_STOP"));
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

// The linker exports these under the names of the real DLL

extern "C" auto WINAPI swvkProbeCreate(UINT version) -> IDirect3D9* {
  using namespace dakt::swvk;
  HMODULE    Library   = LoadLibraryA(environment("SWVK_PROBE_DLL").c_str());
  const auto pfnCreate = dakt::bit_cast<PfnCreate>(GetProcAddress(Library, "Direct3DCreate9"));

  if (state().createDevice == nullptr) {
    readOptions();
    openAdapter();
    state().stats = dakt::bit_cast<PfnStats>(GetProcAddress(Library, "swvkMeasureStats"));
  }
  IDirect3D9* pParent = pfnCreate(version);

  if (pParent != nullptr) {
    if (const PfnCreateDevice pfnOld = replaceMethod(pParent, kCreateDevice, &timedCreateDevice);
        pfnOld != nullptr) {
      state().createDevice = pfnOld;
    }
  }
  return pParent;
}

extern "C" void WINAPI swvkProbeSetOptions(DWORD /*options*/) {
}

extern "C" auto WINAPI DllMain(HINSTANCE /*instance*/, DWORD reason, LPVOID /*reserved*/) -> BOOL {
  if (reason == DLL_PROCESS_DETACH) {
    dakt::swvk::writeResults();
  }
  return TRUE;
}
