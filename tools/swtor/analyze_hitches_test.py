#!/usr/bin/env python3
"""Tests of analyze_hitches.py with sessions made here. No game, capture or DLL is needed.

    python -I tools/swtor/analyze_hitches_test.py
"""

import importlib.util
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
KINDS = {"Present": "present", "DrawIndexedPrimitive": "draw", "SetTexture": "state", "CreateTexture": "create",
         "LockBuffer": "buffer"}
failed = []


def load(name):
    spec = importlib.util.spec_from_file_location(name, HERE / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


tool = load("analyze_hitches")


def check(good, text):
    print(f"{'ok  ' if good else 'FAIL'} {text}")
    if not good:
        failed.append(text)


def start(**more):
    return {"type": "start", "version": 1, "clock": "2026-01-01 20:00:00", "device": "GPU", "driver": "1.0",
            "minimum_ms": 20, "factor": 2.5, "median_frames": 120, "kinds": KINDS} | more


def frame(number, t, **more):
    """A calm frame of 6 ms: 2 in the DLL, 4 in the game."""
    return {"type": "frame", "frame": number, "t": t, "ms": 6.0, "median": 6.0, "dll": 2.0, "game": 4.0, "running": 6.0,
            "calls": {"DrawIndexedPrimitive": [1000, 1.5], "Present": [1, 0.5]}, "waits": {},
            "gaps": [{"ms": 2.0, "at": 0.5, "after": "Present", "before": "SetTexture"}],
            "longest_call": {"name": "Present", "ms": 0.5, "at": 0.0}, "upload_buffer": 1000, "upload_texture": 0,
            "sums": {}, "events": [], "page_faults": 10, "other_thread_calls": 0, "processor": 1, "backlog": 0} | more


def scene(late, count=10):
    """Frames with one late one in the middle."""
    frames = [frame(i, i * 0.006) for i in range(1, 2 * count + 2)]
    frames[count] = frame(count + 1, (count + 1) * 0.006, hitch=True, **late)
    return frames


def explain(late):
    return tool.explain(scene(late), 10, KINDS)


def check_classes():
    wait = explain({"ms": 40.0, "dll": 36.0, "running": 6.0, "calls": {"DrawIndexedPrimitive": [1000, 1.5], "Present": [1, 34.5]},
                    "waits": {"image": [1, 34.0]}})
    check(wait["who"] == "dll" and wait.get("wait") == "image" and wait["blocked"], "a wait for the image is ours")

    create = explain({"ms": 40.0, "dll": 36.0, "running": 40.0,
                      "calls": {"DrawIndexedPrimitive": [1000, 1.5], "Present": [1, 0.5], "CreateTexture": [3, 34.0]},
                      "longest_call": {"name": "CreateTexture", "ms": 30.0, "at": 3.0}})
    check(create["what"] == "calls: creation of objects" and not create["blocked"] and "CreateTexture with 30.0" in create["detail"],
          "a slow creation is ours, and has a name")

    logic = explain({"ms": 40.0, "game": 38.0, "running": 6.0,
                     "gaps": [{"ms": 36.0, "at": 0.5, "after": "Present", "before": "SetTexture"}]})
    check(logic["who"] == "game" and logic["what"] == "one gap right after Present" and logic["blocked"],
          "a gap after Present is the game, which waited")

    middle = explain({"ms": 40.0, "game": 38.0, "running": 40.0,
                      "gaps": [{"ms": 36.0, "at": 3.0, "after": "DrawIndexedPrimitive", "before": "LockBuffer"}]})
    check(middle["what"] == "one gap in the middle of the frame" and not middle["blocked"], "a gap between draws, busy")
    last = explain({"ms": 40.0, "game": 38.0, "gaps": [{"ms": 36.0, "at": 3.0, "after": "SetTexture", "before": "Present"}]})
    check(last["what"] == "one gap right before Present", "a gap before Present")

    slow = explain({"ms": 40.0, "game": 38.0, "running": 40.0})
    check(slow["who"] == "game" and slow["what"] == "all over the frame", "a frame that is slow everywhere")

    # The game loads: all frames are late, the median is still that of the loading screen
    loading = [frame(i, i * 0.002, ms=2.0, median=2.0, dll=0.5, game=1.5, running=2.0) for i in range(1, 12)]
    loading += [frame(i, 0.02 + i * 0.03, hitch=i % 2 == 0, ms=30.0, median=2.0, dll=5.0, game=25.0, running=30.0)
                for i in range(12, 40)]
    check(tool.is_stretch(loading, 25, 2.5) and not tool.is_stretch(scene({"ms": 40.0}), 10, 2.5), "slow stretches")
    check(abs(tool.explain(loading, 25, KINDS)["share"] - 23.5) < 0.01, "a slow frame is compared with calm ones, not its neighbors")

    alone = tool.explain([frame(1, 0.0, hitch=True, ms=40.0, game=38.0, gaps=[])], 0, KINDS)
    check(alone["who"] == "game", "a hitch without neighbors")


def check_report():
    session = tool.Session(start())
    event = {"what": "texture", "at": 1.0, "ms": 30.0, "bytes": 2 * 1048576, "thread": "game", "text": "1024x1024 DXT5"}
    late = {"ms": 40.0, "dll": 36.0, "calls": {"CreateTexture": [1, 34.0]}, "events": [event],
            "sums": {"texture": [1, 2 * 1048576, 30.0]}}
    session.frames = scene(late)
    session.frames += [frame(200 + i, 30 + i * 0.1, hitch=True, ms=60.0, game=58.0) for i in range(3)]
    session.summaries = [{"type": "summary", "t": 60.0, "seconds": 60.0, "frames": 10000, "hitches": 4, "p50": 6.0, "p95": 7.0,
                          "p99": 8.0, "p999": 40.0, "max": 60.0, "timer_period": 1.0, "shortest_wait": 14.9}]
    session.markers = [{"type": "marker", "frame": 21, "t": 0.2, "clock": "2026-01-01 20:00:00"},
                       {"type": "marker", "frame": 900, "t": 90.0, "clock": "2026-01-01 20:01:30"}]
    text = "\n".join(tool.report(session))
    check("Hitches: 4, one every 15.0 s" in text and "1 x 33 to 50 ms" in text and "3 x 50 to 100 ms" in text, "number and sizes")
    check("2 separate moments; 1 of them are bursts with 3 hitches" in text and "20:00:30: 3 hitches" in text, "bursts")
    check("took 14.9 to 14.9 ms: Windows rounds timed waits up to its clock of 15.6 ms (it reports 1.0 ms" in text, "the timer")
    check("Our DLL: 1 of 4" in text and "(time between two calls): 3 of 4" in text, "who was responsible")
    check("textures created: 1 in 1 hitches (25 %, calm frames 0 %), 2.0 MiB" in text, "what was created")
    check("texture (1024x1024 DXT5, 2.00 MiB): 30.00 ms on the thread of the game" in text, "single events")
    check(tool.tidy("512x256x1, 1 layers, 3 levels, D3D9Format::DXT5, default") == "512x256, 3 levels, DXT5, default", "short texts")
    session.frames.append(frame(900, 85.0))
    check("it went on for at least 25 s" in "\n".join(tool.report(session)), "a session that was cut off")
    check("frame 21: 1 hitches in the 3 s before" in text and "no frames before it" in text, "markers")

    calm = tool.Session(start())
    calm.frames = [frame(i, i * 0.006) for i in range(1, 20)]
    calm.markers = [{"type": "marker", "frame": 19, "t": 0.114, "clock": "2026-01-01 20:00:00"}]
    text = "\n".join(tool.report(calm))
    check("Hitches: none" in text and "no hitch in the 3 s before. The longest frame took 6.0 ms" in text, "a marker without a hitch")


def check_stretches():
    session = tool.Session(start())
    session.frames = [frame(i, i * 0.002, ms=2.0, median=2.0, dll=0.5, game=1.5, running=2.0) for i in range(1, 12)]
    session.frames += [frame(i, i * 0.03, hitch=True, ms=90.0 if i == 20 else 30.0, median=2.0, dll=6.0, game=24.0) for i in range(12, 32)]
    late = scene({"ms": 40.0, "game": 38.0})
    session.frames += [f | {"frame": f["frame"] + 1000, "t": f["t"] + 100} for f in late]
    text = "\n".join(tool.report(session))
    check("20 late frames in 1 moments" in text and "longest 90 ms" in text, "what stands out while loading is part of it")
    check("Hitches: 1" in text and "The game (time between two calls): 1 of 1" in text, "the hitch outside of it is not")


def check_files():
    with tempfile.TemporaryDirectory() as folder:
        path, log = Path(folder) / "hitches.jsonl", Path(folder) / "frames.tsv"
        lines = [start(), start(clock="2026-01-02 08:00:00")] + scene({"ms": 40.0, "game": 38.0}) + [start()]
        path.write_text("\n".join(map(json.dumps, lines)) + '\n{"type":"fra', encoding="utf-8")
        log.write_text("frame\tbegin\tend\n" + "".join(f"{i}\t0\t{40000000 if i == 11 else 6000000}\n" for i in range(1, 22)),
                       encoding="utf-8")
        sessions, bad = tool.read(path)
        check(len(sessions) == 3 and bad == 1 and len(sessions[1].frames) == 21, "sessions, and a line that is cut off")

        def run(*more):
            return subprocess.run([sys.executable, "-I", str(HERE / "analyze_hitches.py"), str(path), *more],
                                  capture_output=True, text=True, check=False)

        result = run("--frame-log", str(log))
        check(result.returncode == 0 and "This is number 2" in result.stdout and "Frame log: 21 frames" in result.stdout,
              "the last session with frames, and a frame log")
        check(run("--session", "4").returncode != 0 and run("--session", "all").stdout.count("Session of") == 3, "--session")


def stall(t, **more):
    """A stall whose stack begins in a system call of this machine's ntdll."""
    size, exports = tool.read_exports(tool.SYMBOLS.folder / "ntdll.dll")
    offset = next(o for o, name in exports if name == "NtDelayExecution") + 0x14
    return {"type": "stall", "where": "game", "frame": 11, "t": t, "ms": 33.0, "seen": 25.0, "process": 30.0, "others": 2.0,
            "samples": [{"at": 8.0, "state": 5, "reason": 4, "stack": [f"ntdll.dll+{offset:#x}", "game.exe+0x10", "game.exe+0x20"]}],
            "threads": [{"id": 1, "name": "", "start": "game.exe+0x99", "ms": 24.0}, {"id": 2, "name": "swvk-cs", "start": "?", "ms": 0.1}],
            "reads": 0, "read_bytes": 0, "page_faults": 3, "hard_faults": 0, "modules": {"ntdll.dll": size, "game.exe": 1}} | more


def check_stalls():
    session = tool.Session(start())
    session.frames = scene({"ms": 40.0, "game": 38.0, "running": 6.0, "gaps": [{"ms": 36.0, "at": 0.5, "after": "Present",
                                                                               "before": "SetTexture"}]})
    late = session.frames[10]
    session.stalls = [stall(late["t"] - 0.003)]
    check(tool.find_stall(session, late) is session.stalls[0] and tool.find_stall(session, session.frames[0]) is None,
          "a stall belongs to the frame of its time")
    text = "\n".join(tool.report(session))
    check("looked at in 1 of its 1 hitches" in text and "1 x it sleeps for a time that the program chose; typically 33.0 ms" in text
          and "1 in ntdll!NtDelayExecution, called from game.exe+0x10 < game.exe+0x20" in text, "a sleep, by the name of the function")
    check("place in the frame: 1 between Present and SetTexture" in text, "where in the frame")
    check("thread at game.exe+0x99 96" in text and "The file cannot tell which" not in text, "who was busy")
    check("processor time in ms: thread at game.exe+0x99 24.0; all other programs 2.0" in text, "a stall in the list")

    changed = stall(0.0, modules={"ntdll.dll": 1})
    check(tool.summarize_stall(changed)["inner"].startswith("ntdll.dll+"), "no names from another version of a DLL")
    ready = stall(0.0, samples=[{"at": 8.0, "state": 1, "reason": 0, "stack": ["game.exe+0x10"]}])
    check(tool.summarize_stall(ready)["cause"].startswith("a free processor"), "a thread that could run")
    ready["samples"][0]["state"] = 2
    check(tool.summarize_stall(ready)["cause"].startswith("nothing"), "a thread that runs")
    paged = stall(0.0, hard_faults=4, samples=[{"at": 8.0, "state": 5, "reason": 39, "stack": ["game.exe+0x10"]}])
    check("from the disk" in tool.summarize_stall(paged)["cause"], "a page on the disk")
    check(tool.summarize_stall(stall(0.0, samples=[]))["inner"] == "?", "a stall that nobody could look at")

    image = tool.Session(start())
    image.frames = scene({"ms": 40.0, "dll": 36.0, "running": 6.0, "calls": {"Present": [1, 35.0]}, "waits": {"image": [1, 34.0]}})
    image.frames[9] |= {"presented": 34.0, "present_held": 0.2, "present_call": 0.1, "present_fence": 33.0, "present_acquire": 0.0}
    image.stalls = [stall(image.frames[9]["t"] + 0.034, where="present")]
    text = "\n".join(tool.report(image))
    check("1 x the driver's fence of an earlier present" in text and "1 in ntdll!NtDelayExecution" in text, "a present that was stuck")


def look(ran, state, *stack):
    return {"at": 10.0, "thread": 1, "ran": ran, "span": 2.0, "state": state, "reason": 0, "stack": list(stack)}


def check_workers():
    size, exports = tool.read_exports(tool.SYMBOLS.folder / "ntdll.dll")
    heap = f"ntdll.dll+{next(o for o, name in exports if name == 'RtlAllocateHeap'):#x}"
    gaps = [{"ms": 36.0, "at": 0.5, "after": "Present", "before": "SetTexture"}]
    call = {"thread": 1, "name": "CreateTexture", "count": 2, "ms": 0.1, "at": 3.0, "until": 5.0}
    session = tool.Session(start())
    session.frames = scene({"ms": 40.0, "game": 38.0, "running": 6.0, "gaps": gaps, "other_calls": [call]})
    work = [look(2.0, 2, "game.exe+0x500", "game.exe+0x99"), look(1.0, 2, heap, "game.exe+0x500", "game.exe+0x99"),
            look(1.0, 5, "ntdll.dll+0x1", "game.exe+0x99"), look(0.0, 5)]
    session.stalls = [stall(session.frames[10]["t"] - 0.003, workers=work)]
    session.modules = {"game.exe": 1, "D3DX9_43.dll": 1}
    text = "\n".join(tool.report(session))
    check("(3 looks in 1 gaps, 4 ms of processor time)" in text and "Threads: thread at game.exe+0x99 100 %" in text, "looks at a worker")
    check("by module: game.exe 67 %, ntdll.dll 33 %" in text, "shares of modules")
    check("67 % game.exe+0x500" in text and "33 % ntdll!RtlAllocateHeap, for game.exe+0x500" in text, "functions, and for whom")
    check("25 % belong to looks that found the thread waiting" in text, "looks at a worker that waits")
    check("100 % game.exe+0x99" in text and "75 % game.exe+0x500" in text, "functions with what they call")
    check("Our DLL (d3d9.dll): never" in text and "helpers: never" in text, "neither our DLL nor D3DX")
    check("during these gaps: 2, by 1 threads: CreateTexture 2" in text, "calls of other threads")
    check("2 modules; D3DX: D3DX9_43.dll" in text, "modules of the session")

    session.stalls[0]["workers"] = [look(3.0, 2, "d3dx9_43.dll+0x10", "game.exe+0x1"), look(1.0, 2, "d3d9.dll+0x10", "game.exe+0x1")]
    session.frames[10]["other_calls"] = [call | {"at": 38.0, "until": 39.0}]
    text = "\n".join(tool.report(session))
    check("(d3d9.dll): on the stack in 25 %" in text and "d3dx9_43.dll on the stack in 75 %" in text, "our DLL and D3DX")
    check("during these gaps: none" in text, "calls after the gap")
    check("(somewhere after " in tool.SYMBOLS.function(heap + "1", {"ntdll.dll": size}) or exports[-1][0] < int(heap[10:] + "1", 16),
          "a function without a name")
    del session.stalls[0]["workers"], session.frames[10]["other_calls"]
    text = "\n".join(tool.report(session))
    check("What the busy threads did" not in text and "in these frames: none" in text, "a file of an older version")


check_classes()
check_stalls()
check_workers()
check_report()
check_stretches()
check_files()
print(f"{len(failed)} failed")
sys.exit(1 if failed else 0)
