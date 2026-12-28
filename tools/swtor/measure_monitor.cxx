/// @file measure_monitor.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Writes the processor use of every process of the machine, five times a second
/// @version 0.1
/// @date 2026-12-26
///
/// usage: measure_monitor <output> <seconds> [pid, end with this process]
///
/// Not part of the CMake build. tools/swtor/measure_replay.py builds and uses it.

#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include <windows.h>

// These need the types of windows.h
#include <winternl.h>

struct PI {
    ULONG          Next, Threads;
    LARGE_INTEGER  WsPriv;
    ULONG          HardFault, HW;
    ULONGLONG      Cycle;
    LARGE_INTEGER  Create, User, Kernel;
    UNICODE_STRING Name;
    LONG           Prio;
    HANDLE         Pid, Parent;
    ULONG          Handles, Session;
    ULONG_PTR      Key;
    SIZE_T         a[4];
    ULONG          pf;
    SIZE_T         b[9];
    LARGE_INTEGER  io[6];
};
int main(int c, char** v) {
  FILE*  o   = fopen(v[1], "w");
  double lim = atof(v[2]);
  DWORD  tp  = c > 3 ? atoi(v[3]) : 0;
  HANDLE h   = tp ? OpenProcess(PROCESS_QUERY_INFORMATION | SYNCHRONIZE, FALSE, tp) : nullptr;
  std::vector<char>                                  b(8 << 20);
  std::map<ULONG_PTR, std::pair<LONGLONG, LONGLONG>> last;
  std::map<ULONG_PTR, ULONG>                         hf;
  LARGE_INTEGER                                      f, q, s;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&s);
  long long pt = 0;
  for (;;) {
    ULONG n;
    NtQuerySystemInformation((SYSTEM_INFORMATION_CLASS)5, b.data(), (ULONG)b.size(), &n);
    QueryPerformanceCounter(&q);
    long long   t  = q.QuadPart * (1000000000LL / f.QuadPart);
    double      dt = pt ? (t - pt) / 1e9 : 0;
    std::string l;
    char        x[300];
    auto*       p = (PI*)b.data();
    for (;;) {
      auto     id  = (ULONG_PTR)p->Pid;
      LONGLONG cpu = p->User.QuadPart + p->Kernel.QuadPart,
               io  = p->io[3].QuadPart + p->io[4].QuadPart;
      auto     it  = last.find(id);
      if (id && dt > 0) {
        LONGLONG d  = it == last.end() ? cpu : cpu - it->second.first,
                 di = it == last.end() ? 0 : io - it->second.second;
        ULONG    dh = p->HardFault - hf[id];
        double   k  = d / 1e7 / dt;
        if (k > 0.08 || di > 20e6 || dh > 200) {
          snprintf(x,
                   300,
                   "\t%ls:%llu:%.2f:%.0f:%lu:%ld",
                   p->Name.Buffer ? p->Name.Buffer : L"?",
                   (unsigned long long)id,
                   k,
                   di / 1e6,
                   dh,
                   p->Prio);
          l += x;
        }
      }
      last[id] = {cpu, io};
      hf[id]   = p->HardFault;
      if (!p->Next) {
        break;
      }
      p = (PI*)((char*)p + p->Next);
    }
    DWORD_PTR a = 0, sa = 0;
    DWORD     pr = 0;
    if (h) {
      GetProcessAffinityMask(h, &a, &sa);
      pr = GetPriorityClass(h);
    }
    MEMORYSTATUSEX m{sizeof m};
    GlobalMemoryStatusEx(&m);
    if (pt) {
      fprintf(o,
              "%lld\tfree=%lluMB aff=%llx prio=%lx%s\n",
              t,
              m.ullAvailPhys >> 20,
              (unsigned long long)a,
              pr,
              l.c_str());
    }
    pt = t;
    if ((q.QuadPart - s.QuadPart)
        / (double)f.QuadPart
        > lim
        || (h && WaitForSingleObject(h, 0) == 0)) {
      break;
    }
    Sleep(200);
  }
  fclose(o);
}
