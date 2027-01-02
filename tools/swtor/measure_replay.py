#!/usr/bin/env python3
"""Measure the replay of a captured session with several d3d9.dll, one process at a time.

    python -I tools/swtor/measure_replay.py run --work <folder> --dll <our d3d9.dll> --dxvk <d3d9.dll of DXVK> \\
        --configs heap,microsoft,dxvk,buffer,legacy --runs 5 [--trace apitrace/swtor.1.trace --stop 3201]
    python -I tools/swtor/measure_replay.py run ... --cold        # with empty caches, ours and the driver's
    python -I tools/swtor/measure_replay.py run ... --no-cache    # without our caches and known pipelines
    python -I tools/swtor/measure_replay.py run ... --sample 1000 # stacks, for the share of the DLL
    python -I tools/swtor/measure_replay.py run ... --memory 10   # memory every 10 frames
    python -I tools/swtor/measure_replay.py report --work <folder> [--set <label>] [--range 1200-2399]
    python -I tools/swtor/measure_replay.py check                 # only the conditions

"run" makes the runs in turn (A B C A B C ...), after one run of each that is not counted ("--warm-up 0" leaves it
out). Before and after each run it looks at the conditions and writes them next to the result:

    - no session of the GPU's encoder (a remote desktop that streams the screen changes the times). It waits
      up to --patience minutes for one to end, and asks again every two seconds during the run
    - the GPU is idle, swtor.exe, compilers, tests and other replays do not run, other programs use less than one core
    - the monitor is on: an active path with a refresh rate, a current mode, and a rate in the log of our DLL
    - the replay runs with the quality of service "high" (see below), and the power plan is that of the first run
    - the busiest processor runs above its base clock, the GPU is not throttled by heat or its power supply, and no
      other program uses half a core or more for a tenth of the run

Windows gives a process a quality of service by the focus of the window it descends from. A replay started from a
terminal has "high" while the terminal has the focus, and less when nobody is at the machine. With less, Windows
puts the busy threads on the two hardware threads of one core. That costs Microsoft's DLL 15 to 20 %, ours 5 %, and a
start with empty caches 50 %. The game has the focus, so the replay asks for "high" itself ("--qos default" does not).

Compare numbers of two series only relative to Microsoft's DLL in the same series ("report" prints that), and only
if Microsoft's own numbers are within 5 % of REFERENCE. The state of the machine in every second of a run is in
<label>.machine: use and clock of each processor, the GPU, and the programs that used the processor.

A run that does not meet them is made nevertheless and has the reason in "marks". Nothing is ever ended but the
programs that this script started. While it runs, the display is kept from going to sleep.

Every DLL gets the filters that the game asks for: ours with d3d9.samplerAnisotropy = 0, Microsoft's without the
name of the game, for which the driver has a profile (see replay_trace.py). Times are from Present to Present, in
the DLL measure_probe.cxx, which also writes the processor time of every thread at the frames in --marks. The
frames of a range are those whose time ends with their number. "1 % low" is 1000 divided by the mean time of the
slowest 1 % of the frames.

The security rules of replay_trace.py apply: nothing that d3dretrace writes is kept but the line with the result.
"""

import argparse
import ctypes
import importlib.util
import json
import os
import re
import shutil
import statistics
import struct
import subprocess
import sys
import threading
import time
import uuid
from ctypes import wintypes
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
# Programs whose work would be in the results
BUSY = ("ninja", "clang", "ctest", "d3dretrace", "apitrace", "swvk_", "_test.exe", "real_", "lld-link", "cl.exe", "link.exe")
GAME = "swtor.exe"
IDLE_GPU = 10  # percent
IDLE_CORES = 1.0
HIDDEN = 0x08000000  # CREATE_NO_WINDOW
KEEP_AWAKE = 0x80000003  # ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED
MIB = 1 << 20

MODELS = {"heap": "", "buffer": "; swvk.enableDescriptorHeap = False",
          "legacy": "; swvk.enableDescriptorHeap = False; swvk.enableDescriptorBuffer = False",
          "dlaa": "; d3d9.dlaa = True"}
# Parts of the captures. The first has a loading screen at 1700 to 1849. The second has 3,400 to 4,900 draws per frame
# from 1200 on, three times as many as the first, and its first three Resets are in 2470, 2786 and 3050.
RANGES = {"swtor": {"world": ((1000, 1699), (1850, 4933)), "loading": ((1, 999), (1700, 1849))},
          "swtor.1": {"heavy": ((1200, 2399),), "resets": ((2400, 3199),), "start": ((1, 1199),)},
          # The standard pair for benchmarks: a fight, and a place with many characters
          "swtor.Korriban.Fight": {"world": ((800, 6889),), "appearing": ((772, 799),), "loading": ((1, 771),)},
          "swtor.Fleet": {"world": ((960, 3703),), "appearing": ((858, 959),), "loading": ((1, 857),)}}
# Frames per second of the world with Microsoft's DLL on this machine (Ryzen 7 9800X3D, RTX 4080, driver 621.47)
REFERENCE = {"swtor.Fleet": 43.1, "swtor.Korriban.Fight": 63.5}
REFERENCE_LIMIT = 0.05
LOWEST_CLOCK = 105  # percent of the base clock; 111 is normal here
THROTTLED = 0x8 | 0x20 | 0x40 | 0x80  # NVML: hardware slowdown, software and hardware thermal, power brake
LOUD_CORES, LOUD_SHARE = 0.5, 0.1
MARKS = {"swtor": "1000,1699,1850,4932", "swtor.1": "1200,2399,3199",
         "swtor.Korriban.Fight": "800,6888", "swtor.Fleet": "960,3702"}


def load(name):
    spec = importlib.util.spec_from_file_location(name, HERE / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


replay = load("replay_trace")


# ----- conditions -------------------------------------------------------------------------------

def smi():
    """Return encoder sessions, use of GPU and encoder in percent, and used memory in MiB."""
    query = "--query-gpu=encoder.stats.sessionCount,utilization.gpu,utilization.encoder,memory.used"
    text = subprocess.run(["nvidia-smi", query, "--format=csv,noheader,nounits"], capture_output=True, text=True,
                          check=True, creationflags=HIDDEN).stdout
    return [int(word) for word in text.strip().split(",")]


def power_plan():
    """Return the identifier of the active power plan."""
    pointer = ctypes.POINTER(ctypes.c_ubyte * 16)()
    if ctypes.windll.powrprof.PowerGetActiveScheme(None, ctypes.byref(pointer)):
        return None
    text = str(uuid.UUID(bytes_le=bytes(pointer.contents)))
    ctypes.windll.kernel32.LocalFree(pointer)
    return text


def presence():
    """Return the program whose window has the focus and the minutes since the last input."""
    class LastInput(ctypes.Structure):
        _fields_ = [("size", ctypes.c_uint), ("time", ctypes.c_uint)]

    user32, kernel32 = ctypes.windll.user32, ctypes.windll.kernel32
    last, process = LastInput(8, 0), ctypes.c_uint()
    user32.GetLastInputInfo(ctypes.byref(last))
    minutes = ((kernel32.GetTickCount() - last.time) & 0xFFFFFFFF) / 60000
    user32.GetForegroundWindow.restype = ctypes.c_void_p
    user32.GetWindowThreadProcessId(ctypes.c_void_p(user32.GetForegroundWindow()), ctypes.byref(process))
    return process_times().get(process.value, (None, 0))[0], round(minutes, 1)


def ask_for_high_quality(process):
    """Ask for the quality of service that a program with the focus has. Return whether Windows accepted."""
    # PROCESS_POWER_THROTTLING_STATE: version 1, control of the execution speed, not throttled
    state = (ctypes.c_uint * 3)(1, 1, 0)
    handle = ctypes.c_void_p(int(process._handle))  # noqa: SLF001
    return bool(ctypes.windll.kernel32.SetProcessInformation(handle, 4, state, ctypes.sizeof(state)))


class Nvml:
    """The same numbers without starting a program, for the time during a run."""

    class Utilization(ctypes.Structure):
        _fields_ = [("gpu", ctypes.c_uint), ("memory", ctypes.c_uint)]

    def __init__(self):
        self.dll = ctypes.WinDLL("nvml.dll")
        self.device = ctypes.c_void_p()
        if self.dll.nvmlInit_v2() or self.dll.nvmlDeviceGetHandleByIndex_v2(0, ctypes.byref(self.device)):
            sys.exit("NVML does not work")

    def sample(self):
        sessions, rate, latency, clock = (ctypes.c_uint() for _ in range(4))
        use = self.Utilization()
        failed = self.dll.nvmlDeviceGetEncoderStats(self.device, ctypes.byref(sessions), ctypes.byref(rate),
                                                    ctypes.byref(latency))
        self.dll.nvmlDeviceGetUtilizationRates(self.device, ctypes.byref(use))
        self.dll.nvmlDeviceGetClockInfo(self.device, 0, ctypes.byref(clock))
        return (-1 if failed else sessions.value), use.gpu, clock.value


    def state(self):
        """Return clocks of the GPU and its memory in MHz, power state, temperature, watts, use and reasons for a lower clock."""
        words = [ctypes.c_uint() for _ in range(5)]
        use, reasons = self.Utilization(), ctypes.c_ulonglong()
        self.dll.nvmlDeviceGetClockInfo(self.device, 0, ctypes.byref(words[0]))
        self.dll.nvmlDeviceGetClockInfo(self.device, 2, ctypes.byref(words[1]))
        self.dll.nvmlDeviceGetPerformanceState(self.device, ctypes.byref(words[2]))
        self.dll.nvmlDeviceGetTemperature(self.device, 0, ctypes.byref(words[3]))
        self.dll.nvmlDeviceGetPowerUsage(self.device, ctypes.byref(words[4]))
        self.dll.nvmlDeviceGetUtilizationRates(self.device, ctypes.byref(use))
        self.dll.nvmlDeviceGetCurrentClocksThrottleReasons(self.device, ctypes.byref(reasons))
        core, memory, state, heat, power = (word.value for word in words)
        return [core, memory, state, heat, power // 1000, use.gpu, reasons.value]


def processes():
    text = subprocess.run(["tasklist", "/fo", "csv", "/nh"], capture_output=True, text=True, errors="replace",
                          check=False, creationflags=HIDDEN).stdout.lower()
    return [line.split('"')[1] for line in text.splitlines() if line.count('"') > 1]


class Counters:
    """The clock of every logical processor in percent of its base clock, from the performance counters of Windows."""

    class Item(ctypes.Structure):
        _fields_ = [("name", ctypes.c_wchar_p), ("status", ctypes.c_uint), ("value", ctypes.c_double)]

    PATH = r"\Processor Information(*)\% Processor Performance"
    DOUBLE = 0x200 | 0x8000  # PDH_FMT_DOUBLE | PDH_FMT_NOCAP100
    MORE = 0x800007D2  # PDH_MORE_DATA

    def __init__(self):
        self.pdh, self.query, self.counter = ctypes.WinDLL("pdh.dll"), ctypes.c_void_p(), ctypes.c_void_p()
        self.pdh.PdhOpenQueryW(None, None, ctypes.byref(self.query))
        if self.pdh.PdhAddEnglishCounterW(self.query, self.PATH, None, ctypes.byref(self.counter)):
            sys.exit("the performance counters of Windows do not work")
        self.pdh.PdhCollectQueryData(self.query)

    def sample(self):
        self.pdh.PdhCollectQueryData(self.query)
        size, count = ctypes.c_uint(), ctypes.c_uint()
        read = self.pdh.PdhGetFormattedCounterArrayW
        if read(self.counter, self.DOUBLE, ctypes.byref(size), ctypes.byref(count), None) & 0xFFFFFFFF != self.MORE:
            return []
        data = ctypes.create_string_buffer(size.value)
        if read(self.counter, self.DOUBLE, ctypes.byref(size), ctypes.byref(count), data):
            return []
        items = ctypes.cast(data, ctypes.POINTER(self.Item))
        found = [(items[i].name, items[i].value) for i in range(count.value) if "_Total" not in items[i].name]
        return [round(value) for _, value in sorted(found, key=lambda item: [int(n) for n in item[0].split(",")])]

    def close(self):
        self.pdh.PdhCloseQuery(self.query)


def processor_times():
    """Return the busy time of every logical processor in seconds."""
    count, entry = os.cpu_count(), 48  # SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION: idle, kernel with idle, user, ...
    data = ctypes.create_string_buffer(entry * count)
    ctypes.windll.ntdll.NtQuerySystemInformation(8, data, len(data), None)
    rows = (struct.unpack_from("<3q", data.raw, entry * index) for index in range(count))
    return [(kernel + user - idle) / 1e7 for idle, kernel, user in rows]


def process_times():
    """Return {process id: (name, processor time in seconds)}. Never the command line: it may be private."""
    size = ctypes.c_uint(1 << 20)
    while True:
        data = ctypes.create_string_buffer(size.value)
        status = ctypes.windll.ntdll.NtQuerySystemInformation(5, data, size, ctypes.byref(size))
        if status & 0xFFFFFFFF != 0xC0000004:  # STATUS_INFO_LENGTH_MISMATCH
            break
        size.value += 1 << 16
    found, offset, base = {}, 0, ctypes.addressof(data)
    while True:
        # SYSTEM_PROCESS_INFORMATION: user and kernel time at 40 and 48, length and address of the name at 56 and 64, id at 80
        user, kernel = struct.unpack_from("<2q", data, offset + 40)
        length, = struct.unpack_from("<H", data, offset + 56)
        address, _, process = struct.unpack_from("<QqQ", data, offset + 64)
        name = data[address - base:address - base + length].decode("utf-16-le", "replace") if address else "idle"
        found[process] = (name, (user + kernel) / 1e7)
        following, = struct.unpack_from("<I", data, offset)
        if not following:
            return found
        offset += following


def transfers():
    """Return the MiB that all programs have read and written, that the system has written from memory, and that are available."""
    data = ctypes.create_string_buffer(1024)
    ctypes.windll.ntdll.NtQuerySystemInformation(2, data, len(data), None)
    # SYSTEM_PERFORMANCE_INFORMATION: bytes read and written at 8 and 16, available pages at 44, written pages at 96 and 104
    read, written = struct.unpack_from("<2q", data.raw, 8)
    available, = struct.unpack_from("<I", data.raw, 44)
    dirty, _, mapped = struct.unpack_from("<3I", data.raw, 96)
    return [read / MIB, written / MIB, (dirty + mapped) * 4096 / MIB], available * 4096 // MIB


class Recorder(threading.Thread):
    """Writes the state of the machine every second of a run, one JSON object in a line. The time is that of the frames."""

    def __init__(self, path, nvml, own):
        super().__init__(daemon=True)
        self.path, self.nvml, self.own, self.done, self.rows = path, nvml, own, threading.Event(), []

    def run(self):
        counters, cores, programs, then = Counters(), processor_times(), process_times(), time.perf_counter_ns()
        moved = transfers()[0]
        while not self.done.wait(1):
            now, now_cores, now_programs = time.perf_counter_ns(), processor_times(), process_times()
            seconds, use = (now - then) / 1e9, {}
            for process, (name, value) in now_programs.items():
                before = programs.get(process, (name, 0))
                if process and before[0] == name and process not in self.own and (value - before[1]) / seconds >= 0.02:
                    use[name] = round(use.get(name, 0) + (value - before[1]) / seconds, 2)
            now_moved, available = transfers()
            self.rows.append({"ns": now, "busy": [round(100 * (b - a) / seconds) for a, b in zip(cores, now_cores, strict=True)],
                              "clock": counters.sample(), "gpu": self.nvml.state(), "available MiB": available,
                              "read, written, paged MiB": [round(b - a, 1) for a, b in zip(moved, now_moved, strict=True)],
                              "others": dict(sorted(use.items(), key=lambda item: -item[1])[:8])})
            cores, programs, moved, then = now_cores, now_programs, now_moved, now
        counters.close()
        self.path.write_text("".join(json.dumps(row) + "\n" for row in self.rows), encoding="utf-8")

    def stop(self):
        self.done.set()
        self.join()


def busy_seconds():
    """Return the processor time that the whole machine has used."""
    idle, kernel, user = (ctypes.c_ulonglong() for _ in range(3))
    ctypes.windll.kernel32.GetSystemTimes(*map(ctypes.byref, (idle, kernel, user)))
    return (kernel.value + user.value - idle.value) / 1e7


def process_seconds(handle):
    times = [ctypes.c_ulonglong() for _ in range(4)]
    ctypes.windll.kernel32.GetProcessTimes(ctypes.c_void_p(handle), *map(ctypes.byref, times))
    return (times[2].value + times[3].value) / 1e7


def active_displays():
    """Return the refresh rates of the active paths of QueryDisplayConfig whose target is available."""
    only_active, path_size, mode_size = 2, 72, 64
    paths, modes = ctypes.c_uint(), ctypes.c_uint()
    user32 = ctypes.windll.user32
    if user32.GetDisplayConfigBufferSizes(only_active, ctypes.byref(paths), ctypes.byref(modes)):
        return []
    path_data = ctypes.create_string_buffer(path_size * max(1, paths.value))
    mode_data = ctypes.create_string_buffer(mode_size * max(1, modes.value))
    if user32.QueryDisplayConfig(only_active, ctypes.byref(paths), path_data, ctypes.byref(modes), mode_data, None):
        return []
    rates = []
    for index in range(paths.value):
        # DISPLAYCONFIG_PATH_INFO: refreshRate at 48 and 52, targetAvailable at 60
        above, below = struct.unpack_from("<II", path_data.raw, path_size * index + 48)
        available, = struct.unpack_from("<I", path_data.raw, path_size * index + 60)
        if available and above and below:
            rates.append(round(above / below, 1))
    return rates


def display_problems():
    problems = [] if active_displays() else ["no active display with a refresh rate"]
    mode = replay.display_mode()
    if mode is None or mode[2] <= 1:
        problems.append(f"display mode {mode}")
    return problems


def look():
    """Look at the machine for three seconds. Return the numbers and what is wrong."""
    before, start = busy_seconds(), time.perf_counter()
    time.sleep(3)
    cores = (busy_seconds() - before) / (time.perf_counter() - start)
    sessions, gpu, encoder, memory = smi()
    names = processes()
    found = sorted({name for name in names if any(part in name for part in BUSY)})
    facts = {"clock": time.strftime("%H:%M:%S"), "encoder sessions": sessions, "gpu %": gpu, "encoder %": encoder,
             "gpu MiB": memory, "outside cores": round(cores, 2), "display": replay.display_mode(),
             "active displays": active_displays(), "power plan": power_plan()}
    facts["focus"], facts["minutes since input"] = presence()
    problems = display_problems()
    if sessions or encoder:
        problems.append("streaming active")
    if gpu >= IDLE_GPU:
        problems.append(f"GPU busy {gpu} %")
    if cores >= IDLE_CORES:
        problems.append(f"outside load {cores:.1f} cores")
    if found:
        problems.append("running: " + " ".join(found))
    if GAME in names:
        problems.append("game running")
    return facts, problems


class Gate:
    def __init__(self, patience):
        self.stream_patience, self.other_patience = patience * 60, 180

    def wait(self):
        """Wait until the machine is quiet, but not longer than the patience."""
        while True:
            facts, problems = look()
            streaming = "streaming active" in problems
            if not problems or (self.stream_patience <= 0 if streaming else self.other_patience <= 0):
                return facts, problems
            print(f"{facts['clock']} waiting: {', '.join(problems)}", flush=True)
            pause = 60 if streaming else 10
            time.sleep(pause)
            if streaming:
                self.stream_patience -= pause
            else:
                self.other_patience -= pause


# ----- runs -------------------------------------------------------------------------------------

def build_tools(work):
    """Compile the probe, the sampler and the monitor, unless they are newer than their sources."""
    folder = work / "tools"
    folder.mkdir(parents=True, exist_ok=True)
    exports = folder / "probe.def"
    exports.write_text("LIBRARY d3d9\nEXPORTS\n Direct3DCreate9=swvkProbeCreate\n"
                       " D3DPERF_SetOptions=swvkProbeSetOptions\n", encoding="ascii")
    common = ["clang++", "-std=c++23", "-O2", "-D_CRT_SECURE_NO_WARNINGS", "-fuse-ld=lld", f"-I{ROOT / 'include'}"]
    for source, target, arguments in (
            ("measure_probe.cxx", "d3d9.dll", ["-shared", "-Xlinker", f"/DEF:{exports}", "-ldxgi", "-luser32", "-luuid"]),
            ("measure_sampler.cxx", "sampler.exe", ["-ldbghelp", "-lwinmm", "-lole32"]),
            ("measure_monitor.cxx", "monitor.exe", ["-lntdll"])):
        output = folder / target
        if not output.is_file() or output.stat().st_mtime < (HERE / source).stat().st_mtime:
            subprocess.run([*common, HERE / source, "-o", output, *arguments], check=True)
    return folder


def read_marks(path):
    """Return {frame: mark} and the memory samples of a .marks file."""
    marks, memory, current = {}, [], None
    for line in path.read_text(encoding="utf-8").splitlines():
        kind, _, rest = line.partition(" ")
        words = rest.split()
        if kind == "mark":
            current = marks[int(words[0])] = {"ns": int(words[1]), "tsc": int(words[2]), "main": words[3], "threads": {}}
        elif kind == "thread":
            name = rest.split(" ", 3)[3].strip() if rest.count(" ") >= 3 else ""
            current["threads"][words[0]] = (int(words[1]), int(words[2]) / 1e7, name)
        elif kind == "memory":
            memory.append([int(word) for word in words])
        elif kind == "stats":
            memory[-1].append(json.loads(rest.split(" ", 1)[1]))
    return marks, memory


def machine_summary(rows):
    """Return what the rows of the recorder say about a run, and what is wrong."""
    # The counters of the clock fail now and then for one second
    full = [row for row in rows if len(row["clock"]) == len(row["busy"])]
    if len(full) < max(5, 0.9 * len(rows)):
        return {}, ["no record of the machine"]
    rows = full
    top = [max(range(len(row["busy"])), key=row["busy"].__getitem__) for row in rows]
    clocks = [row["clock"][index] for row, index in zip(rows, top, strict=True)]
    # Hardware threads of one core are neighbours: 0 and 1, 2 and 3, ...
    shared = [row["busy"][index ^ 1] for row, index in zip(rows, top, strict=True)]
    core, memory, state, heat, power, _, reasons = zip(*(row["gpu"] for row in rows), strict=True)
    names = {name for row in rows for name in row["others"]}
    use = {name: [row["others"].get(name, 0) for row in rows] for name in names}
    facts = {"cpu clock %": statistics.median(clocks), "lowest cpu clock %": min(clocks),
             "other thread of the busiest core %": round(statistics.mean(shared)), "gpu MHz": statistics.median(core),
             "gpu memory MHz": statistics.median(memory), "gpu power state": statistics.median(state),
             "gpu C": max(heat), "gpu W": round(statistics.mean(power)),
             "others": {name: round(statistics.mean(use[name]), 2)
                        for name in sorted(use, key=lambda name: -sum(use[name]))[:5]}}
    problems = []
    if facts["cpu clock %"] < LOWEST_CLOCK:
        problems.append(f"processor at {facts['cpu clock %']} % of its base clock")
    if any(reason & THROTTLED for reason in reasons):
        problems.append("GPU throttled")
    problems += [f"{name} busy" for name, cores in sorted(use.items())
                 if sum(value >= LOUD_CORES for value in cores) > LOUD_SHARE * len(rows)]
    return facts, problems


def first_plan(work):
    """Return the power plan of the first run in this folder that has one."""
    path = work / "results.jsonl"
    lines = path.read_text(encoding="utf-8").splitlines() if path.is_file() else []
    return next((plan for line in lines if (plan := json.loads(line)["before"].get("power plan"))), None)


def run_once(options, tools, name, label, gate, nvml):
    trace = options.trace
    folder = options.work / "run"
    facts, marks = gate.wait()
    output = options.work / "out" / label
    kind = "_cold" if options.cold else "_none" if options.no_cache else ""
    cache, driver = folder / f"cache_{name}{kind}", folder / f"driver_{name}{kind}"
    if options.cold:
        shutil.rmtree(cache, ignore_errors=True)
        shutil.rmtree(driver, ignore_errors=True)
    cache.mkdir(exist_ok=True)
    driver.mkdir(exist_ok=True)
    for log in folder.glob("*.log"):
        log.unlink()
    for old in options.work.glob(f"out/{label}.*"):
        old.unlink()
    dll = {"microsoft": Path(os.environ["SystemRoot"]) / "System32" / "d3d9.dll", "dxvk": options.dxvk}.get(name, options.dll)
    environment = replay.own_environment() | {
        "VK_LOADER_LAYERS_DISABLE": "~implicit~", "SWVK_FORCE_WINDOWED": "1", "SWVK_NO_DIALOGS": "1",
        "SWVK_LOG_PATH": str(folder),
        "SWVK_CONFIG": replay.APPLICATION_FILTERS + MODELS.get(name, ""),
        "SWVK_SHADER_CACHE_PATH": str(cache), "DXVK_SHADER_CACHE_PATH": str(cache),
        "__GL_SHADER_DISK_CACHE_PATH": str(driver),
        "SWVK_PROBE_DLL": str(dll), "SWVK_PROBE_OUT": str(output), "SWVK_PROBE_MARKS": options.marks,
        "SWVK_PROBE_MEMORY": str(options.memory), "SWVK_PROBE_STOP": str(options.stop)}
    if options.no_cache:
        environment["SWVK_SHADER_CACHE"] = "0"
    for item in options.env:
        environment.update([item.replace("{output}", str(output)).split("=", 1)])

    mode, changed, seen = replay.display_mode(), [], []
    before, start = busy_seconds(), time.perf_counter()
    process = subprocess.Popen([folder / "d3dretrace.exe", "--headless", "-b", trace], cwd=folder, env=environment,
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, creationflags=HIDDEN)
    quality = getattr(options, "qos", "high")
    if quality == "high" and not ask_for_high_quality(process):
        marks.append("quality of service not set")
    helpers = [subprocess.Popen([tools / "monitor.exe", f"{output}.monitor", "3600", str(process.pid)], creationflags=HIDDEN)]
    if options.sample:
        helpers.append(subprocess.Popen([tools / "sampler.exe", str(process.pid), f"{output}.samples", str(options.sample),
                                         str(dll.parent) if name != "microsoft" else ""],
                                        stdout=subprocess.DEVNULL, creationflags=HIDDEN))

    def watch():
        count = 0
        while process.poll() is None:
            if (now := replay.display_mode()) != mode:
                changed.append(now)
                process.kill()
            if count % 20 == 0:
                seen.append(nvml.sample())
            count += 1
            time.sleep(0.1)

    watcher = threading.Thread(target=watch, daemon=True)
    watcher.start()
    recorder = Recorder(Path(f"{output}.machine"), nvml, {process.pid, os.getpid(), *(helper.pid for helper in helpers)})
    recorder.start()
    try:
        # The output stays in memory: the header of the trace is private
        text = process.communicate()[0]
    finally:
        if process.poll() is None:
            process.kill()
    wall = time.perf_counter() - start
    outside = (busy_seconds() - before - process_seconds(int(process._handle))) / wall  # noqa: SLF001
    watcher.join()
    recorder.stop()
    for helper in helpers:
        helper.wait()
    if changed:
        sys.exit(f"the display mode changed from {mode} to {changed[0]}: replay ended")
    rendered = re.search(rb"Rendered (\d+) frames in ([\d.]+) secs, average of ([\d.]+)", text)
    if process.returncode or (not options.stop and not rendered) or not Path(f"{output}.bin").is_file():
        print(f"{label}: failed, exit code {process.returncode}", flush=True)
        return None

    after, late = look()
    marks = marks + [f"after: {problem}" for problem in late]
    machine, wrong = machine_summary(recorder.rows)
    marks += wrong
    if (plan := first_plan(options.work)) not in (None, facts["power plan"]) or facts["power plan"] != after["power plan"]:
        marks.append("another power plan")
    logs = [log for log in folder.glob("*.log")]
    rate = None
    if logs:
        shutil.copy2(logs[0], f"{output}.log")
        found = re.search(r"Reported refresh rate: +(\S+)", logs[0].read_text(encoding="utf-8", errors="replace"))
        rate = found[1] if found else None
        if name != "microsoft" and not (rate and re.fullmatch(r"[\d.]+", rate)):
            marks.append(f"refresh rate in the log: {rate}")
    elif name != "microsoft":
        marks.append("no log: another DLL was loaded")
    sessions = [item[0] for item in seen]
    if any(sessions):
        marks.append(f"encoder active in {sum(map(bool, sessions))} of {len(sessions)} samples")
    result = {"label": label, "set": options.set, "config": name, "trace": trace.stem, "before": facts, "after": after,
              "marks": marks, "refresh rate in log": rate, "outside cores in run": round(outside, 2), "wall": round(wall, 1),
              "gpu % in run": round(statistics.mean(item[1] for item in seen), 1),
              "gpu MHz in run": round(statistics.median(item[2] for item in seen)), "samples": len(seen),
              "encoder samples": sum(map(bool, sessions)), "qos": quality, "machine": machine,
              "seconds": float(rendered[2]) if rendered else None, "fps": float(rendered[3]) if rendered else None}
    with (options.work / "results.jsonl").open("a", encoding="utf-8") as stream:
        stream.write(json.dumps(result) + "\n")
    frames = frame_times(f"{output}.bin")
    print(f"{facts['clock']} {label}: {sum(frames) / 1e3:.1f} s, {len(frames)} frames, outside {outside:.2f} cores, "
          f"GPU {result['gpu % in run']} % at {result['gpu MHz in run']} MHz, {'; '.join(marks) or 'conditions met'}", flush=True)
    return result


def run(options):
    options.trace, options.work = options.trace.resolve(), options.work.resolve()
    options.dll = options.dll.resolve()
    options.dxvk = options.dxvk.resolve() if options.dxvk else None
    options.marks = options.marks or MARKS.get(options.trace.stem, "0")
    programs = replay.find_tools(options.apitrace)
    if programs is None or not options.trace.is_file():
        sys.exit("no d3dretrace or no trace")
    tools = build_tools(options.work)
    (options.work / "out").mkdir(exist_ok=True)
    replay.prepare(programs, options.work / "run", tools / "d3d9.dll", False)
    nvml, gate = Nvml(), Gate(options.patience)
    names = options.configs.split(",")
    ctypes.windll.kernel32.SetThreadExecutionState(ctypes.c_uint(KEEP_AWAKE))
    try:
        final = options.set
        for number in range(1 - options.warm_up, options.runs + 1):
            options.set = final if number > 0 else f"{final} warm-up"
            for name in names:
                run_once(options, tools, name, f"{final}_{name}_{number}", gate, nvml)
    finally:
        ctypes.windll.kernel32.SetThreadExecutionState(ctypes.c_uint(0x80000000))
    return 0


# ----- evaluation -------------------------------------------------------------------------------

def frame_times(path):
    data = Path(path).read_bytes()
    times = struct.unpack(f"<{len(data) // 8}q", data)
    return [(after - before) / 1e6 for before, after in zip(times, times[1:], strict=False)]


def share(values, part):
    return sorted(values)[min(len(values) - 1, int(part * len(values)))]


def low(values, part):
    """Frames per second of the slowest part of the frames, from their mean time."""
    count = max(1, round(part * len(values)))
    return 1000 / statistics.mean(sorted(values)[-count:])


def summary(frames):
    median = statistics.median(frames)
    return {"s": sum(frames) / 1e3, "fps": 1000 / statistics.mean(frames), "median": median, "95 %": share(frames, 0.95),
            "99 %": share(frames, 0.99), "99.9 %": share(frames, 0.999), "worst": max(frames),
            "1 % low": low(frames, 0.01), "0.1 % low": low(frames, 0.001),
            "> 2x median": sum(value > 2 * median for value in frames), "> 33 ms": sum(value > 33 for value in frames),
            "jitter": statistics.mean(abs(a - b) for a, b in zip(frames, frames[1:], strict=False))}


def select(frames, ranges):
    """Frame n is the time from Present n - 1 to Present n."""
    return [value for first, last in ranges for value in frames[first - 1:last]]


def processor(marks, first, last):
    """Return ms of processor time of each thread between two marks, and the id of the thread that presents."""
    a, b = marks[first], marks[last]
    rate = (b["tsc"] - a["tsc"]) / (b["ns"] - a["ns"])  # cycles in a nanosecond
    return {thread: ((cycles - a["threads"].get(thread, (0, 0, ""))[0]) / rate / 1e6, name)
            for thread, (cycles, _, name) in b["threads"].items()}, b["main"]


def spread(values, digits=2):
    values = sorted(values)
    return f"{values[0]:.{digits}f} / {statistics.median(values):.{digits}f} / {values[-1]:.{digits}f}"


def report(options):
    lines = (options.work / "results.jsonl").read_text(encoding="utf-8").splitlines()
    results = [json.loads(line) for line in lines]
    results = [item for item in results if options.set in (None, item["set"])]
    groups = {}
    for item in results:
        groups.setdefault((item["set"], item["trace"], item["config"]), []).append(item)
    for (kind, trace, name), items in groups.items():
        print(f"\n## {kind}, {trace}, {name}: {len(items)} runs, {sum(bool(i['marks']) for i in items)} with a condition not met")
        runs = [frame_times(options.work / "out" / f"{i['label']}.bin") for i in items]
        ranges = dict(RANGES.get(trace, {}), all=((1, min(map(len, runs))),))
        if options.range:
            first, last = map(int, options.range.split("-"))
            ranges = {options.range: ((first, last),)}
        for part, where in ranges.items():
            table = [summary(select(frames, where)) for frames in runs]
            print(f"  {part}: " + "; ".join(f"{key} {spread([row[key] for row in table])}" for key in table[0]))
            best = [min(values) for values in zip(*(select(frames, where) for frames in runs), strict=False)]
            print(f"    lowest time of each frame: sum {sum(best) / 1e3:.1f} s, worst {max(best):.1f} ms")
            numbers = [n for first, last in where for n in range(first, last + 1)]
            for item, frames in zip(items, runs, strict=True):
                top = sorted((n for n in numbers if n <= len(frames)), key=lambda n: -frames[n - 1])[:10]
                print(f"    {item['label']} slowest: " + ", ".join(f"{n}: {frames[n - 1]:.1f}" for n in top))
        for first, last in options.cpu or ():
            report_processor(options, items, first, last)
    report_reference(options, groups)
    return 0


def report_reference(options, groups):
    """Compare every DLL with Microsoft's in the same series, and that one with REFERENCE."""
    for (kind, trace, _), items in groups.items():
        if items[0]["config"] != "microsoft" or trace not in RANGES:
            continue
        where = next(iter(RANGES[trace].values()))

        def middle(runs):
            good = [run for run in runs if not run["marks"]] or runs
            rows = [summary(select(frame_times(options.work / "out" / f"{run['label']}.bin"), where)) for run in good]
            return {key: statistics.median(row[key] for row in rows) for key in rows[0]}

        base = middle(items)
        print(f"\n## {kind}, {trace}, relative to Microsoft's (runs that met the conditions, if there are any)")
        expected = REFERENCE.get(trace)
        if expected and abs(base["fps"] / expected - 1) > REFERENCE_LIMIT:
            print(f"  REJECT THE SERIES: Microsoft's has {base['fps']:.1f} frames per second instead of {expected}")
        for (other, stem, name), runs in groups.items():
            if (other, stem) == (kind, trace) and name != "microsoft":
                values = middle(runs)
                print(f"  {name}: " + ", ".join(f"{key} {values[key] / base[key]:.3f}" for key in
                                                ("fps", "median", "99 %", "worst", "1 % low", "0.1 % low", "jitter")))
        if any(run.get("qos") != "high" for (other, stem, _), runs in groups.items() if (other, stem) == (kind, trace)
               for run in runs):
            print("  Some runs did not ask for the quality of service that the game has")


def report_processor(options, items, first, last):
    totals = []
    for item in items:
        marks, _ = read_marks(options.work / "out" / f"{item['label']}.marks")
        if first in marks and last in marks:
            threads, main = processor(marks, first, last)
            names = {}
            for thread, (ms, name) in threads.items():
                key = "main" if thread == main else re.sub(r"[-#]?\d+$", "", name) or "(no name)"
                names[key] = names.get(key, 0) + ms * 1e3 / (last - first)
            totals.append(names)
    print(f"  processor time from {first} to {last}, us per frame, lowest / median / highest:")
    for key in sorted({key for names in totals for key in names}, key=lambda key: -max(n.get(key, 0) for n in totals)):
        print(f"    {key:24} {spread([names.get(key, 0) for names in totals], 1)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    item = commands.add_parser("run")
    item.add_argument("--work", type=Path, required=True, help="a folder that git ignores")
    item.add_argument("--dll", type=Path, required=True)
    item.add_argument("--dxvk", type=Path)
    item.add_argument("--configs", default="heap,microsoft")
    item.add_argument("--runs", type=int, default=5)
    item.add_argument("--warm-up", type=int, default=1)
    item.add_argument("--set", default="warm", help="name of the series")
    item.add_argument("--trace", type=Path, default=ROOT / "apitrace" / "swtor.trace")
    item.add_argument("--apitrace", type=Path)
    item.add_argument("--stop", type=int, default=0, help="end at this frame")
    item.add_argument("--marks", default="")
    item.add_argument("--memory", type=int, default=0)
    item.add_argument("--sample", type=int, default=0, metavar="MICROSECONDS")
    item.add_argument("--cold", action="store_true")
    item.add_argument("--no-cache", action="store_true")
    item.add_argument("--patience", type=float, default=30, help="minutes to wait for a stream to end")
    item.add_argument("--env", action="append", default=[], metavar="NAME=VALUE",
                      help="{output} in the value is the path of the results of the run, without extension")
    item.add_argument("--qos", choices=("high", "default"), default="high",
                      help="quality of service of the replay: as with the focus, or what Windows decides")
    item = commands.add_parser("report")
    item.add_argument("--work", type=Path, required=True)
    item.add_argument("--set")
    item.add_argument("--range")
    item.add_argument("--cpu", action="append", type=lambda text: tuple(map(int, text.split("-"))), metavar="FIRST-LAST",
                      help="processor time between two marks")
    commands.add_parser("check")
    options = parser.parse_args()
    if options.command == "check":
        facts, problems = look()
        print(json.dumps(facts), "\n", "; ".join(problems) or "conditions met")
        return 0
    return run(options) if options.command == "run" else report(options)


if __name__ == "__main__":
    sys.exit(main())
