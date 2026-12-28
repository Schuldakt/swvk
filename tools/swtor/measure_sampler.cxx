/// @file measure_sampler.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Samples the stacks of the threads of one process
/// @version 0.1
/// @date 2026-12-26
///
/// usage: measure_sampler <pid> <output> <interval in microseconds, 0: no stacks> [folder of
/// symbols]
///
/// Not part of the CMake build. tools/swtor/measure_replay.py builds and uses it.

#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

// These need the types of windows.h
#include <dbghelp.h>
#include <tlhelp32.h>

struct T {
    HANDLE      h    = nullptr;
    ULONG64     last = 0, first = 0;
    std::string name;
    FILETIME    k{}, u{};
    ULONG64     cyc = 0;
};
struct S {
    DWORD   tid;
    ULONG64 w;
    int64_t t;
    int     n;
    ULONG64 pc[24];
};
int main(int c, char** v) {
  DWORD pid = atoi(v[1]);
  int   us  = atoi(v[3]);
  timeBeginPeriod(1);
  SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
  HANDLE p = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
  if (!p) {
    printf("open failed\n");
    return 1;
  }
  LARGE_INTEGER f, q;
  QueryPerformanceFrequency(&f);
  std::map<DWORD, T> th;
  std::vector<S>     s;
  s.reserve(1 << 20);
  int           tick = 0;
  bool          sym  = false;
  LARGE_INTEGER start;
  QueryPerformanceCounter(&start);
  HANDLE tm = CreateWaitableTimerExW(
    nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  while (WaitForSingleObject(p, 0) == WAIT_TIMEOUT) {
    int period = us ? us : 100000;
    if (tick++ % (us ? 200000 / us : 1) == 0) {
      HANDLE        sn = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      THREADENTRY32 e{sizeof e};
      if (Thread32First(sn, &e)) {
        do {
          if (e.th32OwnerProcessID == pid) {
            auto& t = th[e.th32ThreadID];
            if (!t.h) {
              t.h = OpenThread(THREAD_ALL_ACCESS, FALSE, e.th32ThreadID);
            }
            if (t.h) {
              PWSTR n = nullptr;
              if (SUCCEEDED(GetThreadDescription(t.h, &n)) && n) {
                char b[64] = {};
                WideCharToMultiByte(CP_UTF8, 0, n, -1, b, 63, nullptr, nullptr);
                t.name = b;
                LocalFree(n);
              }
              FILETIME a, x, k, u;
              if (GetThreadTimes(t.h, &a, &x, &k, &u)) {
                t.k = k;
                t.u = u;
              }
            }
          }
        } while (Thread32Next(sn, &e));
      }
      CloseHandle(sn);
      if (us) {
        if (!sym && tick > 400000 / us) {
          SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
          SymInitialize(p, v[4], TRUE);
          sym = true;
        } else if (sym && tick % (5000000 / us) < 200000 / us) {
          SymRefreshModuleList(p);
        }
      }
    }
    ULONG64 mc     = 0;
    DWORD   mainId = 0;
    for (auto& [id, t] : th) {
      if (t.cyc > mc) {
        mc     = t.cyc;
        mainId = id;
      }
    }
    for (auto& [id, t] : th) {
      if (!t.h) {
        continue;
      }
      ULONG64 cy = 0;
      if (!QueryThreadCycleTime(t.h, &cy)) {
        continue;
      }
      t.cyc      = cy;
      // While the main thread is suspended, the threads that get their work from it run dry. So it has
      // every second tick for itself, and the others are never looked at right after it.
      if (us && (id == mainId) != ((tick & 1) != 0)) {
        continue;
      }
      ULONG64 d  = cy - t.last;
      bool    f0 = t.last == 0;
      t.last     = cy;
      if (!us || !sym || f0 || (d < 20000 && id != mainId)) {
        continue;
      }
      if (SuspendThread(t.h) == (DWORD)-1) {
        continue;
      }
      CONTEXT x{};
      x.ContextFlags = CONTEXT_FULL;
      S r{id, d, 0, 0, {}};
      if (GetThreadContext(t.h, &x)) {
        QueryPerformanceCounter(&q);
        r.t = q.QuadPart * (1000000000LL / f.QuadPart);
        STACKFRAME64 a{};
        a.AddrPC    = {x.Rip, 0, AddrModeFlat};
        a.AddrFrame = {x.Rbp, 0, AddrModeFlat};
        a.AddrStack = {x.Rsp, 0, AddrModeFlat};
        r.pc[r.n++] = x.Rip;
        StackWalk64(IMAGE_FILE_MACHINE_AMD64,
                    p,
                    t.h,
                    &a,
                    &x,
                    nullptr,
                    SymFunctionTableAccess64,
                    SymGetModuleBase64,
                    nullptr);
        while (r.n
               < 24
               && StackWalk64(IMAGE_FILE_MACHINE_AMD64,
                              p,
                              t.h,
                              &a,
                              &x,
                              nullptr,
                              SymFunctionTableAccess64,
                              SymGetModuleBase64,
                              nullptr)
               && a.AddrPC.Offset) {
          r.pc[r.n++] = a.AddrPC.Offset;
        }
      }
      ResumeThread(t.h);
      if (r.n) {
        s.push_back(r);
      }
    }
    LARGE_INTEGER due;
    due.QuadPart = -period * 10LL;
    SetWaitableTimer(tm, &due, 0, nullptr, nullptr, FALSE);
    WaitForSingleObject(tm, INFINITE);
  }
  QueryPerformanceCounter(&q);
  FILE* o = fopen(v[2], "wb");
  fprintf(o, "wall %.3f\n", double(q.QuadPart - start.QuadPart) / f.QuadPart);
  for (auto& [id, t] : th) {
    auto z = [](FILETIME a) { return ((ULONG64(a.dwHighDateTime) << 32) | a.dwLowDateTime) / 1e7; };
    fprintf(o, "thread %lu %.3f %.3f %llu %s\n", id, z(t.u), z(t.k), t.cyc, t.name.c_str());
  }
  if (us) {
    std::unordered_map<ULONG64, std::string> nm;
    auto                                     name = [&](ULONG64 a) -> std::string& {
      auto& n = nm[a];
      if (n.empty()) {
        IMAGEHLP_MODULE64 m{sizeof m};
        const char*       mo = "?";
        if (SymGetModuleInfo64(p, a, &m)) {
          mo = m.ModuleName;
        }
        alignas(SYMBOL_INFO) char b[sizeof(SYMBOL_INFO) + 1024] = {};
        auto*                     y                             = (SYMBOL_INFO*)b;
        y->SizeOfStruct                                         = sizeof(SYMBOL_INFO);
        y->MaxNameLen                                           = 1000;
        DWORD64 di                                              = 0;
        char    w[1400];
        if (SymFromAddr(p, a, &di, y) && di < 0x20000) {
          snprintf(w, 1400, "%s!%s", mo, y->Name);
        } else {
          snprintf(w, 1400, "%s!+%llx", mo, m.BaseOfImage ? (a - m.BaseOfImage) & ~0xfffULL : 0);
        }
        n = w;
      }
      return n;
    };
    for (auto& r : s) {
      fprintf(o, "s\t%lu\t%llu\t%lld", r.tid, r.w, r.t);
      for (int i = 0; i < r.n; i++) {
        fprintf(o, "\t%s", name(r.pc[i] - (i ? 1 : 0)).c_str());
      }
      fputc('\n', o);
    }
  }
  fclose(o);
  return 0;
}
