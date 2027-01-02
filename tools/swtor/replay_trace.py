#!/usr/bin/env python3
"""Replay the captured session of the game against our d3d9.dll and compare it with Microsoft's.

    python -I tools/swtor/replay_trace.py --dll build-b5-rel/src/d3d9/d3d9.dll --work build-b5/replay
    python -I tools/swtor/replay_trace.py ... --frames 560,1200,2450     # other frames
    python -I tools/swtor/replay_trace.py ... --reference-dll <d3d9.dll> # another DLL than Microsoft's
    python -I tools/swtor/replay_trace.py ... --time 3                   # time three runs of each
    python -I tools/swtor/replay_trace.py ... --validate                 # with the validation layer
    python -I tools/swtor/replay_trace.py ... --trace apitrace/swtor.1.trace   # the second session

The script copies d3dretrace.exe into <work>/ours, next to our DLL, and into <work>/reference, which
gets no d3d9.dll and therefore uses Microsoft's. Both replay the trace without a window and write the
chosen frames as PNG files, which are compared with a tolerance: two replays with Microsoft's own DLL are
not equal either. With --reference-dll, for example a build from before a change, every pixel has to be the
same. DXVK differs from ours at edges, because it averages samples in another way. The pictures of the reference are kept and used again; --fresh makes new ones.

Exit code: 0 if every call worked and every frame is within the tolerance, 1 if not, 77 if the trace or
d3dretrace is missing. d3dretrace is looked for in --apitrace, SWVK_APITRACE_BIN and PATH.

d3dretrace does not repeat calls that failed when the trace was recorded, and it warns about every
other call that fails. It does not notice a call that succeeds with another value.

d3dretrace tells the driver that it is swtor.exe, and Nvidia's driver has a profile for that name, which
acts on Microsoft's Direct3D 9: it turns on anisotropic filtering and leaves the resolved depth buffer empty, so
effects are missing. The pictures are made without that name, therefore. --profile keeps it.

The second session has 14 resets, two of them to exclusive full screen. d3dretrace makes every CreateDevice
and Reset windowed, unless it gets --fullscreen, and ours also gets SWVK_FORCE_WINDOWED. The script asks for the
display mode 50 times a second and ends the replay if it ever changes.

The header of the trace holds the command line of the game with a login token. This script never
prints or stores what the programs of apitrace write, except for the lines that match KEPT_OUTPUT.
The pictures can show names of people. --work must be a folder that git ignores.
"""

import argparse
import ctypes
import importlib.util
import os
import re
import shutil
import statistics
import subprocess
import sys
import threading
import time
from concurrent.futures import ProcessPoolExecutor
from ctypes import wintypes
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SKIPPED = 77

# From every part of the session: loading, depth of field, both loading screens, the world.
FRAMES = (2, 100, 300, 500, 515, 540, 560, 580, 650, 720, 760, 800, 1000, 1200, 1400, 1600, 1760, 1790,
          1850, 2100, 2258, 2450, 2700, 3000, 3198, 3500, 3950, 4300, 4600, 4800, 4932)
# The second session. Its resets are in these frames; the frames compared are 1, 12 and 150 after each (a
# loading screen covers the world for about 100 frames), then the ones where
# 2D textures are bound to 3D and cube samplers, bloom, no anti-aliasing, and the heaviest frames.
SECOND_RESETS = (2470, 2786, 3050, 3482, 3922, 4252, 4592, 4748, 5488, 5920, 6300, 6876, 7438, 8540)
SECOND_FRAMES = tuple(sorted(
    {frame + after for frame in SECOND_RESETS for after in (1, 12, 150)}
    | {2, 300, 560, 800, 1060, 1300, 1790, 2100, 2300, 2650, 4450, 4900, 5200, 5700, 6100, 6500, 6750, 7200, 7900,
       8300, 8900, 9200, 9489, 9800, 10300, 10900, 11100, 11600, 12200, 12790}))
# "High" and "Very High" anti-aliasing: the login screen, the loading screen and the world
TRACE_FRAMES = {"swtor.AA.High.trace": (100, 600, 900, 1100, 1300),
                "swtor.AA.Very.High.trace": (100, 600, 3300, 3700, 4100, 5000, 5800),
                "swtor.trace": FRAMES, "swtor.1.trace": SECOND_FRAMES,
                # The two captures for benchmarks, frames of the world: a fight, and a place with many characters
                "swtor.Korriban.Fight.trace": (1100, 1800, 2600, 3400, 4200, 5000, 5800, 6600),
                "swtor.Fleet.trace": (1000, 1400, 1800, 2200, 2600, 3000, 3300, 3600)}
# Frames that may have more wrong pixels, in percent. The limit for solid pixels stays for all of them.
# Fleet 3000: two blended lights cover many edges, where Microsoft's Direct3D 9 on Nvidia's driver replaces
# the samples of a pixel with their average (docs/D3D9_HANDOFF.md, "Picture differences traced").
FRAME_TOLERANCE = {("swtor.Fleet.trace", 3000): 0.15}
# Our default filters more than the game asks for, which Microsoft's picture does not have.
APPLICATION_FILTERS = "d3d9.samplerAnisotropy = 0"

KEPT_OUTPUT = re.compile(r"^(\d+: warning: .*|Rendered \d+ frames in .*)$")
# The game's shaders write to a second target that is not bound. Vulkan allows that.
KNOWN_MESSAGE = "Undefined-Value-ShaderOutputNotConsumed-DynamicRendering"
VUID = re.compile(r"\b(VUID-[\w-]+|[A-Z][\w]*-[\w]+-[\w-]+)\b")


def compare_module():
    """Load compare_frames.py by path: "python -I" does not search the folder of the script."""
    spec = importlib.util.spec_from_file_location("compare_frames",
                                                  Path(__file__).with_name("compare_frames.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def compare(names):
    return compare_module().measure(*names)


def find_tools(folder):
    candidates = [folder, os.environ.get("SWVK_APITRACE_BIN")]
    found = shutil.which("d3dretrace")
    candidates.append(Path(found).parent if found else None)
    for candidate in candidates:
        if candidate and (Path(candidate) / "d3dretrace.exe").is_file():
            return Path(candidate)
    return None


class DisplayMode(ctypes.Structure):
    """DEVMODEW, with the first union as bytes."""
    _fields_ = [("dmDeviceName", wintypes.WCHAR * 32), ("dmSpecVersion", wintypes.WORD),
                ("dmDriverVersion", wintypes.WORD), ("dmSize", wintypes.WORD), ("dmDriverExtra", wintypes.WORD),
                ("dmFields", wintypes.DWORD), ("position", ctypes.c_byte * 16), ("dmColor", wintypes.SHORT),
                ("dmDuplex", wintypes.SHORT), ("dmYResolution", wintypes.SHORT), ("dmTTOption", wintypes.SHORT),
                ("dmCollate", wintypes.SHORT), ("dmFormName", wintypes.WCHAR * 32), ("dmLogPixels", wintypes.WORD),
                ("dmBitsPerPel", wintypes.DWORD), ("dmPelsWidth", wintypes.DWORD), ("dmPelsHeight", wintypes.DWORD),
                ("dmDisplayFlags", wintypes.DWORD), ("dmDisplayFrequency", wintypes.DWORD),
                ("rest", wintypes.DWORD * 8)]


def display_mode():
    """Return width, height and refresh rate of the primary monitor, or None if there is no answer."""
    mode = DisplayMode(dmSize=ctypes.sizeof(DisplayMode))
    current = 0xFFFFFFFF  # ENUM_CURRENT_SETTINGS
    if not ctypes.windll.user32.EnumDisplaySettingsW(None, current, ctypes.byref(mode)):
        return None
    return mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency


def frame_calls(tools, trace, work):
    """Return the number of the Present call of each frame. The list is kept for the next run."""
    cache = work / f"presents_{trace.stem}.txt"
    if not cache.is_file():
        # The range leaves out the start of the trace, and only call numbers are kept.
        command = [tools / "apitrace.exe", "dump", "--color=never", "--calls=1000-4000000000/frame", trace]
        pattern = re.compile(rb"^(\d+) IDirect3DDevice9::Present\(")
        numbers = []
        with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL) as process:
            for line in process.stdout:
                if match := pattern.match(line):
                    numbers.append(match[1].decode())
        cache.write_text("\n".join(numbers) + "\n", encoding="ascii")
    return [int(line) for line in cache.read_text(encoding="ascii").split()]


def prepare(tools, folder, dll, profile):
    folder.mkdir(parents=True, exist_ok=True)
    if (folder / "nvngx_dlss.dll").exists():
        # Next to the program, it turns DLAA on. Whoever wants that sets swvk.ngxPath.
        sys.exit(f"{folder} has a nvngx_dlss.dll, so every replay there would have DLAA. Remove it.")
    shutil.copy2(tools / "D3Dcompiler_47.dll", folder / "D3Dcompiler_47.dll")
    program = (tools / "d3dretrace.exe").read_bytes()
    # The names of properties in the header of the trace. The copy does not find them any more, so it
    # neither takes the name of the game nor its command line, which holds the login token.
    hidden = [b"process.commandLine\0"] + ([] if profile else [b"process.name\0"])
    for name in hidden:
        if program.count(name) != 1:
            sys.exit("this version of d3dretrace.exe is not known: it has no " + name[:-1].decode())
        program = program.replace(name, b"-" * (len(name) - 1) + b"\0")
    (folder / "d3dretrace.exe").write_bytes(program)
    if dll:
        shutil.copy2(dll, folder / "d3d9.dll")
    else:
        (folder / "d3d9.dll").unlink(missing_ok=True)


def own_environment():
    """Return the environment without the recordings of game sessions, which a replay would overwrite."""
    return {name: value for name, value in os.environ.items() if name.upper() not in ("SWVK_FRAME_LOG", "SWVK_HITCH_LOG")}


def replay(folder, trace, arguments, environment):
    """Run d3dretrace in the folder and return its exit code, the kept output and the seconds."""
    for log in folder.glob("*.log"):
        log.unlink()
    start = time.perf_counter()
    (folder / "cache").mkdir(exist_ok=True)
    before, changed = display_mode(), []
    # Our DLL writes a log only where SWVK_LOG_PATH says. The dumps of DXVK go to the working directory.
    with subprocess.Popen([folder / "d3dretrace.exe", "--headless", *arguments, trace], cwd=folder,
                          env=own_environment() | {"VK_LOADER_LAYERS_DISABLE": "~implicit~",
                                            "SWVK_FORCE_WINDOWED": "1",
                                            "SWVK_LOG_PATH": str(folder),
                                            "SWVK_CONFIG": APPLICATION_FILTERS,
                                            "SWVK_SHADER_CACHE_PATH": str(folder / "cache"),
                                            "DXVK_SHADER_CACHE_PATH": str(folder / "cache")} | environment,
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as process:
        def watch():
            while process.poll() is None:
                if (mode := display_mode()) != before:
                    changed.append(mode)
                    process.kill()
                time.sleep(0.02)

        watcher = threading.Thread(target=watch, daemon=True)
        watcher.start()
        try:
            text = process.stdout.read().decode("utf-8", "replace")
        finally:
            if sys.exc_info()[0]:
                process.kill()
        process.wait()
    watcher.join()
    if changed:
        sys.exit(f"the display mode changed from {before} to {changed[0]}: replay ended")
    seconds = time.perf_counter() - start
    return process.returncode, [t for t in text.splitlines() if KEPT_OUTPUT.match(t)], seconds


def check_log(folder):
    """Return the lines of our DLL's log that report problems, or None if it was not the one loaded."""
    logs = list(folder.glob("*_d3d9.log"))
    if not logs:
        return None
    text = logs[0].read_text(encoding="utf-8", errors="replace")
    return [line for line in text.splitlines() if line.startswith(("err", "warn"))]


def report_run(name, code, output):
    warnings = [line for line in output if "warning" in line]
    print(f"{name}: exit code {code}, {len(warnings)} calls with warnings")
    for line in warnings[:20]:
        print(f"  {line}")
    return code == 0 and not warnings


def validate(folder, trace, synchronization):
    """Replay with the validation layer, whose messages go to a file, and count them by VUID.

    The program ends without destroying the device, and the layer (1.4.350) then crashes in its own
    exit handler. The replay is complete if the line about the rendered frames is there.
    """
    messages = folder / "validation.txt"
    messages.unlink(missing_ok=True)
    settings = folder / "vk_layer_settings.txt"
    settings.write_text("khronos_validation.debug_action = VK_DBG_LAYER_ACTION_LOG_MSG\n"
                        "khronos_validation.report_flags = error,warn\n"
                        "khronos_validation.enable_message_limit = false\n"
                        f"khronos_validation.validate_sync = {str(synchronization).lower()}\n"
                        f"khronos_validation.log_filename = {messages.as_posix()}\n", encoding="utf-8")
    code, output, seconds = replay(folder, trace, [], {
        "VK_INSTANCE_LAYERS": "VK_LAYER_KHRONOS_validation",
        "VK_LAYER_SETTINGS_PATH": str(settings)})
    report_run(f"validated replay, {seconds:.0f} s", code, output)
    print("\n".join(f"  {line}" for line in output if line.startswith("Rendered")))
    good = any(line.startswith("Rendered") for line in output) and not any("warning" in t for t in output)
    if not messages.is_file():
        print("  no file from the validation layer: nothing was validated")
        return False
    counts = {}
    for line in messages.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith(("Validation", "VUID")) and (match := VUID.search(line)):
            counts[match[1]] = counts.get(match[1], 0) + 1
    print(f"  {sum(counts.values())} validation messages")
    for name, count in sorted(counts.items(), key=lambda item: -item[1]):
        print(f"  {count:8} {name}{' (known)' if name == KNOWN_MESSAGE else ''}")
    return good and not counts.keys() - {KNOWN_MESSAGE}


def measure_times(folders, trace, runs):
    for name, folder in folders:
        seconds = []
        for run in range(runs):
            code, output, _ = replay(folder, trace, ["-b"], {})
            match = re.search(r"in ([\d.]+) secs, average of ([\d.]+) fps", " ".join(output))
            if code or not match:
                sys.exit(f"{name}: the replay failed with exit code {code}")
            seconds.append(float(match[1]))
            print(f"{name}, run {run + 1}: {match[1]} s, {match[2]} frames per second", flush=True)
        print(f"{name}: median {statistics.median(seconds):.1f} s")


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dll", type=Path, required=True, help="the d3d9.dll to test")
    parser.add_argument("--work", type=Path, required=True, help="a folder that git ignores")
    parser.add_argument("--trace", type=Path, default=ROOT / "apitrace" / "swtor.trace")
    parser.add_argument("--apitrace", type=Path, help="the folder of d3dretrace.exe")
    parser.add_argument("--frames", help="frames to compare; every trace has its own list")
    parser.add_argument("--threshold", type=int, default=8,
                        help="a pixel is wrong if a channel differs by more than this")
    parser.add_argument("--tolerance", type=float, default=0.06,
                        help="percentage of wrong pixels that a frame may have")
    parser.add_argument("--solid", type=int, default=50,
                        help="number of wrong pixels surrounded by wrong ones that a frame may have")
    parser.add_argument("--reference-dll", type=Path, help="compare with this d3d9.dll, exactly")
    parser.add_argument("--fresh", action="store_true", help="replay the reference again")
    parser.add_argument("--profile", action="store_true", help="replay under the name of the game")
    parser.add_argument("--validate", action="store_true", help="only a replay with validation")
    parser.add_argument("--sync", action="store_true", help="also validate the synchronization")
    parser.add_argument("--time", type=int, default=0, metavar="RUNS", help="only measure the time")
    options = parser.parse_args()

    tools = find_tools(options.apitrace)
    if not options.trace.is_file() or tools is None:
        print(f"skipped: no {'d3dretrace' if options.trace.is_file() else 'trace'}")
        return SKIPPED
    if not options.dll.is_file():
        sys.exit(f"{options.dll} does not exist")

    trace, work = options.trace.resolve(), options.work.resolve()
    ours, reference = work / "ours", work / "reference"
    other = options.reference_dll.resolve() if options.reference_dll else None
    if other:
        options.tolerance = options.solid = options.threshold = 0
    name = "reference" if other else "Microsoft"
    prepare(tools, ours, options.dll.resolve(), options.profile)
    prepare(tools, reference, other, options.profile)
    if options.time:
        measure_times((("ours", ours), (name, reference)), trace, options.time)
        return 0
    if options.validate:
        return 0 if validate(ours, trace, options.sync) else 1

    pictures = work / (f"reference_frames_{trace.stem}" + ("_dll" if other else "")
                       + ("_profile" if options.profile else ""))
    calls = frame_calls(tools, trace, work)
    frames = ([int(frame) for frame in options.frames.split(",")] if options.frames
              else TRACE_FRAMES.get(trace.name, FRAMES))
    wanted = {frame: pictures / f"f{calls[frame]:010}.png" for frame in frames}
    snapshots = ["--call-nos", "-S", ",".join(str(calls[frame]) for frame in frames)]

    if options.fresh or other or not all(path.is_file() for path in wanted.values()):
        shutil.rmtree(pictures, ignore_errors=True)
        (pictures).mkdir()
        code, output, _ = replay(reference, trace, ["-s", pictures / "f", *snapshots], {})
        if not report_run(name, code, output):
            # For example D3DERR_DEVICELOST, when another program changed the display.
            shutil.rmtree(pictures)
            return 1
    shutil.rmtree(work / "our_frames", ignore_errors=True)
    (work / "our_frames").mkdir()
    code, output, _ = replay(ours, trace, ["-s", work / "our_frames" / "f", *snapshots], {})
    good = report_run("ours", code, output)
    problems = check_log(ours)
    if problems is None:
        print("our DLL wrote no log: it was not the one that was loaded")
        return 1
    print(f"ours: {len(problems)} errors and warnings in the log")
    for line in sorted(set(problems))[:20]:
        print(f"  {line[:200]}")

    print(f"{'frame':>6} {'differ':>9} {'> ' + str(options.threshold):>9} {'solid':>7} {'largest':>8}  verdict")
    pairs = [(wanted[f], work / "our_frames" / wanted[f].name, options.threshold) for f in frames]
    missing = [f for f, pair in zip(frames, pairs, strict=True) if not (pair[0].is_file() and pair[1].is_file())]
    if missing:
        print(f"no picture of the frames {missing}")
        return 1
    with ProcessPoolExecutor(max_workers=min(8, os.cpu_count() or 1)) as pool:
        for frame, result in zip(frames, pool.map(compare, pairs), strict=True):
            if isinstance(result, str):
                print(f"{frame:6} {result}")
                good = False
                continue
            differing, above, largest, total, box, solid = result
            tolerance = options.tolerance if other else max(
                options.tolerance, FRAME_TOLERANCE.get((trace.name, frame), 0.0))
            fine = 100 * above / total <= tolerance and solid <= options.solid
            good = good and fine
            print(f"{frame:6} {100 * differing / total:8.3f}% {100 * above / total:8.3f}% {solid:7} {largest:8}  "
                  f"{'ok' if fine else 'DIFFERENT, box {},{} to {},{}'.format(*box)}", flush=True)
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
