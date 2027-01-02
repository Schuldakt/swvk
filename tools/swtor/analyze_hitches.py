#!/usr/bin/env python3
"""Say in plain language where the hitches of a session came from.

    python -I tools/swtor/analyze_hitches.py <file of SWVK_HITCH_LOG> [--frame-log <file of SWVK_FRAME_LOG>]
                                             [--session <number>|all] [--list 20]

The file is described in docs/D3D9_HANDOFF.md, "Frame-time diagnostics". It can hold several sessions; without
--session, the last one with frames is used. Only the standard library is needed, and nothing is written.

What a hitch is compared with: the calm frames that are written next to it, or the closest ones before that. "Too long"
is what it took more than they did. The part of that inside of our DLL and the part between the calls (the game) decide
who is responsible.

A slow stretch is not a hitch: while the game loads, or right after it shows another scene, all frames take long, and
the median of the frames before is still that of the old scene. Late frames whose neighbors are late as well are counted
on their own, and so is everything within half a second of several of them.
"""

import argparse
import bisect
import json
import os
import statistics
import struct
import sys
from collections import Counter, defaultdict
from datetime import datetime, timedelta
from pathlib import Path

BURST_GAP = 2.0      # seconds without a hitch that end a burst
MARKER_BEFORE = 3.0  # seconds before a marker in which its hitch is looked for
NEAR_FRAMES = 20     # frames on both sides that a hitch is compared with
MANY_FAULTS = 1000   # in one frame, worth a line
FULL_SUMMARY = 60     # seconds; the last summary of a session that was closed is shorter
STRETCH_FRAMES = 5   # late frames among late frames that make a slow stretch
CALM = 1.5           # a frame is calm up to this many medians
PAUSE = 250.0        # ms from which on it is more likely a loading screen than a hitch
SIZES = ((33, "below 33 ms"), (50, "33 to 50 ms"), (100, "50 to 100 ms"), (PAUSE, "100 to 250 ms"))

WAITS = {
    "backlog": "our command thread is too far behind",
    "commands": "our command thread has to finish something first",
    "resource": "the GPU still uses something that the game locks",
    "upload": "too many uploads are on their way to the GPU",
    "image": "the display system has no free image yet",
    "latency": "the GPU is too many frames behind",
    "submission": "commands have to reach the driver first",
    "creation": "the driver creates images or buffers",
}
KINDS = {
    "draw": "draws", "buffer": "locks of vertex and index buffers", "texture": "locks and uploads of textures",
    "state": "state changes", "create": "creation of objects", "release": "destruction of objects",
    "present": "Present", "other": "other calls (clears, copies, queries, resets)",
}
EVENTS = {
    "texture": "textures created", "target": "render targets created", "surface": "other surfaces created",
    "buffer": "buffers created", "shader": "shaders created", "pipeline_link": "pipelines linked",
    "pipeline_wait": "draws that had to wait for a pipeline", "memory": "memory blocks requested from the driver",
    "memory_free": "memory blocks given back to the driver", "reset": "device resets",
    "swapchain": "swap chains created again", "dlaa_model": "changes of the DLAA model",
    "dlaa_history": "restarts of the DLAA history",
}
PARTS = {  # of a present
    "present_held": "our own wait for the GPU to finish the frame. The GPU was busy, or waited for the display's image",
    "present_call": "the present itself (vkQueuePresentKHR)", "present_fence": "the driver's fence of an earlier present",
    "present_acquire": "the next image (vkAcquireNextImageKHR)",
}
RUNNING, WAITING = 2, 5  # states of a thread
# What the innermost function of a thread that waits says, by the begin of its name. The first one that fits counts.
CAUSES = (
    ("NtDelayExecution", "it sleeps for a time that the program chose"),
    ("NtWaitForAlertByThreadId", "a lock or a condition variable that another thread has to release"),
    ("NtWaitForKeyedEvent", "a lock that another thread has to release"),
    ("NtWait", "an event, a thread or another object that somebody has to signal"),
    ("NtSignalAndWait", "an event that somebody has to signal"),
    ("NtRemoveIoCompletion", "a finished input or output operation"),
    ("NtReadFile", "a file (disk)"), ("NtWriteFile", "a file (disk)"), ("NtCreateFile", "a file (disk)"), ("NtOpenFile", "a file (disk)"),
    ("NtUser", "the window system of Windows"), ("NtGdi", "the graphics system of Windows"), ("NtDxgk", "the graphics system of Windows"),
    ("NtAlpc", "another process that has to answer"), ("NtFsControlFile", "another process that has to answer"),
    ("NtDeviceIoControlFile", "a device driver"),
    ("NtAllocateVirtualMemory", "memory from Windows"), ("NtFreeVirtualMemory", "memory from Windows"),
)
SYSTEM = {"ntdll.dll", "kernelbase.dll", "kernel32.dll", "win32u.dll", "user32.dll", "gdi32.dll", "gdi32full.dll", "ucrtbase.dll",
          "msvcrt.dll", "msvcp140.dll", "vcruntime140.dll", "combase.dll", "rpcrt4.dll", "ws2_32.dll", "mswsock.dll"}


class Session:
    def __init__(self, start):
        self.start = start
        self.frames, self.markers, self.summaries, self.stalls = [], [], [], []
        self.modules = {}

    def clock(self, t):
        """Time of day of a time in the file. The first frame comes a moment after the line of the session."""
        try:
            begin = datetime.strptime(self.start["clock"], "%Y-%m-%d %H:%M:%S")
        except (KeyError, ValueError):
            return "?"
        return (begin + timedelta(seconds=t)).strftime("%H:%M:%S")


def read(path):
    """Return the sessions of a file and the number of lines that cannot be read."""
    sessions, bad = [], 0
    with open(path, encoding="utf-8", errors="replace") as file:
        for line in file:
            try:
                item = json.loads(line)
                kind = item["type"]
            except (ValueError, KeyError, TypeError):
                bad += 1
                continue
            if kind == "start":
                sessions.append(Session(item))
            elif not sessions:
                bad += 1
            elif kind == "frame":
                sessions[-1].frames.append(item)
            elif kind == "marker":
                sessions[-1].markers.append(item)
            elif kind == "summary":
                sessions[-1].summaries.append(item)
            elif kind == "stall":
                sessions[-1].stalls.append(item)
            elif kind == "modules":
                sessions[-1].modules |= item["modules"]
    return sessions, bad


def read_exports(path):
    """Return the size in memory of a DLL and its exported functions as a sorted list of (offset, name)."""
    data = Path(path).read_bytes()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    sections, optional = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
    if data[pe:pe + 4] != b"PE\0\0" or struct.unpack_from("<H", data, pe + 24)[0] != 0x20B:
        raise ValueError("not a 64-bit DLL")
    size, directory = struct.unpack_from("<I", data, pe + 24 + 56)[0], struct.unpack_from("<I", data, pe + 24 + 112)[0]
    table = [struct.unpack_from("<4I", data, pe + 24 + optional + 40 * i + 8) for i in range(sections)]

    def place(offset):
        for virtual_size, start, raw_size, raw in table:
            if start <= offset < start + max(virtual_size, raw_size):
                return offset - start + raw
        raise ValueError("an address outside of the file")

    if not directory:
        return size, []
    count, functions, names, ordinals = struct.unpack_from("<4I", data, place(directory) + 24)
    functions, names, ordinals = place(functions), place(names), place(ordinals)
    result = []
    for i in range(count):
        start = place(struct.unpack_from("<I", data, names + 4 * i)[0])
        name = data[start:data.index(b"\0", start)].decode("ascii", "replace")
        ordinal = struct.unpack_from("<H", data, ordinals + 2 * i)[0]
        result.append((struct.unpack_from("<I", data, functions + 4 * ordinal)[0], name))
    # Of several names for the same place, the one of the system call
    return size, sorted(result, key=lambda e: (e[0], e[1].startswith("Nt")))


class Symbols:
    """Names of functions in the DLLs of Windows, as long as they are the ones that the session had."""

    def __init__(self, folder=None):
        self.folder = Path(folder or Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32")
        self.known = {}

    def exports(self, module, modules):
        """Return the sorted exports of a module, or nothing if the file is not there or another one."""
        if module not in self.known:
            try:
                self.known[module] = read_exports(self.folder / module)
            except (OSError, ValueError, struct.error):
                self.known[module] = (0, [])
        size, exports = self.known[module]
        return exports if size == modules.get(module) else []

    def function(self, address, modules):
        """Name the begin of a function. Most functions of a DLL are not exported, so those get the one before as a hint."""
        module, _, offset = address.partition("+")
        exports = self.exports(module, modules) if offset else []
        i = bisect.bisect_right(exports, (int(offset, 16), "~")) - 1 if exports else -1
        if i < 0:
            return address
        start, name = exports[i]
        return f"{module.rsplit('.', 1)[0]}!{name}" if start == int(offset, 16) else f"{address} (somewhere after {name})"

    def name(self, address, modules):
        module, _, offset = address.partition("+")
        if module.lower() not in SYSTEM or not offset:
            return address
        exports = self.exports(module, modules)
        i = bisect.bisect_right(exports, (int(offset, 16), "~")) - 1
        return f"{module.rsplit('.', 1)[0]}!{exports[i][1]}" if i >= 0 else address


SYMBOLS = Symbols()


def is_system(address):
    return address.partition("+")[0].lower() in SYSTEM


def summarize_stall(stall):
    """Return {cause, inner, callers} of the first look at a stall that has a stack."""
    samples = [s for s in stall["samples"] if s["stack"]]
    if not samples:
        return {"cause": "unknown, because there is no stack", "inner": "?", "callers": ()}
    sample = samples[0]
    inner = SYMBOLS.name(sample["stack"][0], stall["modules"])
    function = inner.partition("!")[2]
    if stall["hard_faults"] and sample["state"] == WAITING and not function.startswith("Nt"):
        cause = "memory that Windows has to read from the disk"
    elif sample["state"] == RUNNING:
        cause = "nothing, it was working"
    elif sample["state"] != WAITING:
        cause = "a free processor: other threads or programs had them"
    else:
        cause = next((text for begin, text in CAUSES if function.startswith(begin)), "something that the stack does not name")
    callers = tuple(a for a in sample["stack"] if not is_system(a) and a != "?")[:3]
    return {"cause": cause, "inner": inner, "callers": callers}


def find_stall(session, frame, where="game"):
    """Return the longest stall that belongs to a frame, or None."""
    begin = frame["t"] - frame["ms"] / 1000 - 0.005
    mine = [s for s in session.stalls if s["where"] == where and begin <= s["t"] <= frame["t"] + 0.005]
    return max(mine, key=lambda s: s["ms"], default=None)


def thread_name(thread):
    return thread["name"] or f"thread at {thread['start']}"


def describe_stall(stall):
    """Describe a stall in lines."""
    summary = summarize_stall(stall)
    lines = [f"waited for: {summary['cause']} ({summary['inner']}"
             + (f", called from {' < '.join(summary['callers'])}" if summary["callers"] else "") + ")"]
    busy = [f"{thread_name(t)} {t['ms']:.1f}" for t in stall["threads"] if t["ms"] >= 0.5][:4]
    lines.append(f"in the last {stall['seen']:.0f} ms of it, processor time in ms: " + (", ".join(busy) or "nobody in the game")
                 + f"; all other programs {stall['others']:.1f}; {stall['reads']} reads ({stall['read_bytes'] / 1048576:.1f} MiB), "
                 f"{stall['page_faults']} page faults, {stall['hard_faults']} of them from the disk")
    return lines


def report_stalls(session, results):
    """Describe what the thread waited for in the hitches of the game, and where our presents were stuck."""
    pairs = [(r, find_stall(session, r["frame"])) for r in results if r["who"] == "game"]
    found = [(r, s) for r, s in pairs if s]
    lines = []
    if found:
        lines.append(f"What the thread of the game waited for (looked at in {len(found)} of its {len(pairs)} hitches):")
        groups, spots = defaultdict(list), defaultdict(Counter)
        for result, stall in found:
            cause = summarize_stall(stall)["cause"]
            groups[cause].append(stall)
            for gap in result["frame"]["gaps"][:1]:
                spots[cause][f"between {gap['after']} and {gap['before']}"] += 1
        for cause, stalls in sorted(groups.items(), key=lambda g: -len(g[1])):
            lines.append(f"  {len(stalls):4} x {cause}; typically {statistics.median(s['ms'] for s in stalls):.1f} ms")
            places = Counter((summarize_stall(s)["inner"], summarize_stall(s)["callers"][:2]) for s in stalls)
            for (inner, callers), count in places.most_common(3):
                lines.append(f"           {count} in {inner}" + (f", called from {' < '.join(callers)}" if callers else ""))
            # A frame rate limit of the game would sleep at the same place in every frame, such as right after Present
            lines.append("           place in the frame: " + ", ".join(f"{n} {spot}" for spot, n in spots[cause].most_common(3)))
        busy, seen = Counter(), sum(s["seen"] for _, s in found)
        for _, stall in found:
            for thread in stall["threads"]:
                busy[thread_name(thread)] += thread["ms"]
        lines.append("  Who was busy meanwhile, in percent of the time of one processor: "
                     + ", ".join(f"{name} {100 * ms / max(seen, 1e-9):.0f}" for name, ms in busy.most_common(6)))
        disk = sum(bool(s["hard_faults"]) for _, s in found)
        lines.append(f"  Memory was read from the disk in {disk} of them, files in {sum(bool(s['reads']) for _, s in found)}")
        lines += report_other_calls([r["frame"] for r, _ in found])
        lines += report_workers([s for _, s in found])
    parts, stuck = Counter(), []
    before = {f["frame"]: f for f in session.frames}
    for result in results:
        # The image is late because the present of the frame before is not through
        last = before.get(result["frame"]["frame"] - 1)
        if result.get("wait") != "image" or not last or "present_call" not in last:
            continue
        parts[max(PARTS, key=lambda p: last.get(p, 0.0))] += 1
        begin = last["t"] - 0.005
        end = last["t"] + last["presented"] / 1000 + 0.005
        stuck += [s for s in session.stalls if s["where"] == "present" and begin <= s["t"] <= end][:1]
    if parts:
        lines.append("Where the present before a late image was stuck:")
        lines += [f"  {count:4} x {PARTS[part]}" for part, count in parts.most_common()]
        places = Counter((summarize_stall(s)["inner"], summarize_stall(s)["callers"][:2]) for s in stuck)
        lines += [f"           {count} in {inner}" + (f", called from {' < '.join(callers)}" if callers else "")
                  for (inner, callers), count in places.most_common(3)]
    return lines


def module_of(address):
    return address.partition("+")[0]


def is_d3dx(module):
    return module.lower().startswith(("d3dx", "d3dcompiler"))


def percent(part, whole):
    return f"{100 * part / max(whole, 1e-9):.0f} %"


def during(gap, call):
    """Tell whether calls of another thread may have been made during a gap."""
    return call["until"] >= gap["at"] and call["at"] <= gap["at"] + gap["ms"]


def report_other_calls(frames):
    """Say whether other threads called our DLL during the longest gaps of these frames."""
    if not all("other_calls" in f for f in frames):
        count = sum(f["other_thread_calls"] for f in frames)
        return [f"  D3D9 calls from other threads in these frames: {count or 'none'}"]
    calls, threads = Counter(), set()
    for frame in frames:
        for call in frame["other_calls"]:
            if frame["gaps"] and during(frame["gaps"][0], call):
                calls[call["name"]] += call["count"]
                threads.add(call["thread"])
    if not calls:
        return ["  D3D9 calls from other threads during these gaps: none"]
    return [f"  D3D9 calls from other threads during these gaps: {sum(calls.values())}, by {len(threads)} threads: "
            + ", ".join(f"{name} {count}" for name, count in calls.most_common(6))]


def report_workers(stalls):
    """Say what the other threads did during gaps of the game, from many looks at their stacks.

    A look counts as much as the thread ran since the look before, so that the shares are shares of processor time.
    """
    looks = [(s, w) for s in stalls for w in s.get("workers", ()) if w["stack"]]
    if not looks:
        return []
    total = sum(w["ran"] for _, w in looks)
    by_thread = Counter()
    for stall, work in looks:
        by_thread[next((thread_name(t) for t in stall["threads"] if t["id"] == work["thread"]), "another thread")] += work["ran"]
    lines = [f"What the busy threads did meanwhile ({len(looks)} looks in {len({id(s) for s, _ in looks})} gaps, "
             f"{total:.0f} ms of processor time):",
             "  Threads: " + ", ".join(f"{name} {percent(ms, total)}" for name, ms in by_thread.most_common(4))]

    inner, anywhere, places, functions, waiting = Counter(), Counter(), Counter(), Counter(), Counter()
    for stall, work in looks:
        ran, stack, names = work["ran"], work["stack"], stall["modules"]
        for module in {module_of(a) for a in stack}:
            anywhere[module] += ran
        for address in set(stack):
            functions[SYMBOLS.function(address, names)] += ran
        if work["state"] == WAITING:
            waiting[SYMBOLS.function(stack[0], names)] += ran
            continue
        inner[module_of(stack[0])] += ran
        caller = next((a for a in stack[1:] if not is_system(a) and a != "?"), None) if is_system(stack[0]) else None
        places[SYMBOLS.function(stack[0], names) + (f", for {SYMBOLS.function(caller, names)}" if caller else "")] += ran
    working = sum(inner.values())
    if working:
        lines.append("  Where the processor was, by module: " + ", ".join(f"{m} {percent(ms, working)}" for m, ms in inner.most_common(6)))
        lines.append("  The functions it was in most:")
        lines += [f"    {percent(ms, working):>5} {place}" for place, ms in places.most_common(6)]
    if waiting:
        lines.append(f"  {percent(sum(waiting.values()), total)} belong to looks that found the thread waiting, mostly in "
                     f"{waiting.most_common(1)[0][0]}")
    lines.append("  Functions that were on the stack most, with all that they called:")
    lines += [f"    {percent(ms, total):>5} {name}" for name, ms in functions.most_common(12)]
    ours = anywhere["d3d9.dll"]
    lines.append("  Our DLL (d3d9.dll): " + (f"on the stack in {percent(ours, total)} of the time" if ours else "never on the stack"))
    helpers = {m: ms for m, ms in anywhere.items() if is_d3dx(m)}
    lines.append("  Microsoft's D3DX helpers: " + (", ".join(f"{m} on the stack in {percent(ms, total)}" for m, ms in helpers.items())
                                                 or "never on the stack"))
    return lines


def by_kind(frame, kinds):
    """Return the time in each kind of call."""
    result = Counter()
    for name, (_, ms) in frame["calls"].items():
        result[kinds.get(name, "other")] += ms
    return result


def is_calm(frame, median):
    return not frame.get("hitch") and frame["ms"] <= CALM * median


def baseline(frames, index, kinds):
    """Return what calm frames took, as medians: those around a frame, or else the last ones before it."""
    this = frames[index]
    near = [f for f in frames[max(0, index - NEAR_FRAMES):index + NEAR_FRAMES + 1]
            if is_calm(f, this["median"]) and abs(f["frame"] - this["frame"]) <= NEAR_FRAMES]
    if not near:
        near = [f for f in frames[max(0, index - 10 * NEAR_FRAMES):index] if is_calm(f, this["median"])][-NEAR_FRAMES:]
    if not near:
        near = [{"ms": this["median"], "dll": 0.0, "game": this["median"], "running": this["median"], "calls": {}, "waits": {}}]

    def median(values):
        return statistics.median(list(values))

    split = [by_kind(f, kinds) for f in near]
    return {
        "dll": median(f["dll"] for f in near), "game": median(f["game"] for f in near),
        "idle": median(f["ms"] - f["running"] for f in near),
        "kinds": {k: median(s[k] for s in split) for k in KINDS},
        "waits": {w: median(f["waits"].get(w, (0, 0.0))[1] for f in near) for w in WAITS},
    }


def is_stretch(frames, index, factor):
    """Tell whether the frames around a late one are late as well, so that it does not stand out."""
    this = frames[index]
    near = [f["ms"] for i, f in enumerate(frames[max(0, index - 10):index + 11], max(0, index - 10))
            if i != index and abs(f["frame"] - this["frame"]) <= 10]
    return len(near) >= 5 and this["ms"] < factor * statistics.median(near)


def explain(frames, index, kinds):
    """Return who made a frame late: {who, what, extra, share, idle, detail}."""
    frame, base = frames[index], baseline(frames, index, kinds)
    dll, game = frame["dll"] - base["dll"], frame["game"] - base["game"]
    idle = max(0.0, frame["ms"] - frame["running"] - base["idle"])
    waits = {w: frame["waits"].get(w, (0, 0.0))[1] - base["waits"][w] for w in WAITS}
    waited = sum(max(0.0, v) for v in waits.values())
    result = {"frame": frame, "extra": max(0.0, dll) + max(0.0, game)}

    if game >= dll:
        # What is idle and not in a wait of ours has to be somewhere between the calls, or in a lock of the driver
        blocked = min(max(0.0, idle - waited - max(0.0, dll - waited)), game)
        result |= {"who": "game", "share": game, "blocked": blocked >= game / 2}
        gap = frame["gaps"][0] if frame["gaps"] else None
        if gap is None or gap["ms"] < game / 2:
            result |= {"what": "all over the frame", "detail": "no single gap has half of the time"}
        else:
            where = ("right after Present" if gap["after"].startswith("Present")
                     else "right before Present" if gap["before"].startswith("Present") else "in the middle of the frame")
            result |= {"what": f"one gap {where}",
                       "detail": f"{gap['ms']:.1f} ms between {gap['after']} and {gap['before']}"}
        return result

    result |= {"who": "dll", "share": dll, "blocked": idle >= dll / 2}
    wait = max(waits, key=waits.get)
    if waits[wait] >= dll / 2:
        result |= {"what": f"wait: {WAITS[wait]}", "wait": wait, "detail": f"{waits[wait]:.1f} ms in '{wait}'"}
        return result
    now = by_kind(frame, kinds)
    kind = max(KINDS, key=lambda k: now[k] - base["kinds"][k])
    longest = frame.get("longest_call")
    detail = f"{now[kind] - base['kinds'][kind]:.1f} ms more than usual"
    if longest:
        detail += f"; the longest call was {longest['name']} with {longest['ms']:.1f} ms"
    result |= {"what": f"calls: {KINDS[kind]}", "detail": detail}
    return result


def bursts(hitches):
    """Group the hitches that follow each other within BURST_GAP."""
    groups = []
    for hitch in hitches:
        if groups and hitch["t"] - groups[-1][-1]["t"] <= BURST_GAP:
            groups[-1].append(hitch)
        else:
            groups.append([hitch])
    return groups


def split_stretches(results):
    """Return the late frames of slow stretches, in groups, and the hitches.

    A single frame that seems to be part of a stretch is a hitch. One that stands out in a stretch is part of it.
    """
    moments = [g for g in bursts([r["frame"] for r in results if r["stretch"]]) if len(g) >= STRETCH_FRAMES]
    groups, hitches = [[] for _ in moments], []
    for result in results:
        t = result["frame"]["t"]
        place = next((i for i, g in enumerate(moments) if g[0]["t"] - 0.5 <= t <= g[-1]["t"] + 0.5), None)
        (hitches if place is None else groups[place]).append(result)
    return groups, hitches


def size_name(ms):
    return next((name for limit, name in SIZES if ms < limit), "250 ms and more (loading, or a pause)")


def tidy(text):
    """Leave out of the description of an object what is the same for nearly all of them."""
    return text.replace("D3D9Format::", "").replace(", 1 layers", "").replace("x1, ", ", ", 1)


def happened(frame, limit=3):
    """Describe what was created and so on in a frame, the longest first."""
    parts = []
    for event in sorted(frame["events"], key=lambda e: -e["ms"])[:limit]:
        size = f", {event['bytes'] / 1048576:.2f} MiB" if event.get("bytes") else ""
        details = tidy(event["text"]) + size
        parts.append(f"{event['what']}{f' ({details})' if details else ''}: {event['ms']:.2f} ms on "
                     f"{'the thread of the game' if event['thread'] == 'game' else 'another thread'}")
    left = sum(s[0] for s in frame["sums"].values()) - len(parts)
    if left > 0:
        parts.append(f"and {left} more; all together: "
                     + ", ".join(f"{name} {s[0]} ({s[2]:.1f} ms)" for name, s in frame["sums"].items()))
    upload = frame["upload_buffer"] + frame["upload_texture"]
    if upload >= 1048576:
        parts.append(f"{upload / 1048576:.1f} MiB uploaded")
    if frame["page_faults"] >= MANY_FAULTS:
        parts.append(f"{frame['page_faults']} page faults: Windows gave the program new memory, or took some away")
    return parts


def describe(result, session, indent="  "):
    frame = result["frame"]
    who = "our DLL" if result["who"] == "dll" else "the game"
    lines = [f"{indent}frame {frame['frame']} at {session.clock(frame['t'])}: {frame['ms']:.1f} ms instead of "
             f"{frame['median']:.1f} - {who}, {result['what']} ({result['detail']}); the thread was "
             f"{'mostly not running' if result['blocked'] else 'mostly busy'}"]
    stall = find_stall(session, frame) if result["who"] == "game" else None
    if stall:
        lines += [f"{indent}    {part}" for part in describe_stall(stall)]
    lines += [f"{indent}    {part}" for part in happened(frame)]
    return lines


def report_classes(results, has_stalls=False):
    lines = ["Who was responsible:"]
    for who, title in (("dll", "Our DLL"), ("game", "The game (time between two calls)")):
        mine = [r for r in results if r["who"] == who]
        lines.append(f"  {title}: {len(mine)} of {len(results)}")
        groups = defaultdict(list)
        for r in mine:
            groups[r["what"]].append(r)
        for what, group in sorted(groups.items(), key=lambda g: -len(g[1])):
            blocked = sum(r["blocked"] for r in group)
            median = statistics.median(r["share"] for r in group)
            lines.append(f"    {len(group):4} x {what}; typically {median:.1f} ms too long; the thread was not running "
                         f"in {blocked}, busy in {len(group) - blocked}")
            places = Counter((r["frame"]["gaps"][0]["after"], r["frame"]["gaps"][0]["before"]) for r in group
                             if who == "game" and r["what"].startswith("one gap"))
            for (after, before), count in places.most_common(3):
                lines.append(f"           {count} between {after} and {before}")
    if not has_stalls and any(r["who"] == "game" and r["blocked"] for r in results):
        lines.append('  "Not running" means that the thread waited for something: another thread of the game, the disk, '
                     "Windows. The file cannot tell which.")
    return lines


def report_events(frames, hitches):
    calm = [f for f in frames if not f.get("hitch")]
    lines = ["What happened in these frames, and how often it does in the calm frames that are in the file:"]
    for name, title in EVENTS.items():
        with_it = [f for f in hitches if name in f["sums"]]
        if not with_it:
            continue
        count = sum(f["sums"][name][0] for f in with_it)
        size = sum(f["sums"][name][1] for f in with_it) / 1048576
        time = sum(f["sums"][name][2] for f in with_it)
        usual = 100 * sum(name in f["sums"] for f in calm) / len(calm) if calm else 0
        lines.append(f"  {title}: {count} in {len(with_it)} hitches ({100 * len(with_it) / len(hitches):.0f} %, calm "
                     f"frames {usual:.0f} %){f', {size:.1f} MiB' if size >= 0.05 else ''}, {time:.1f} ms in all")
    for key, title in (("upload_buffer", "buffer data"), ("upload_texture", "texture data")):
        late = statistics.mean(f[key] for f in hitches) / 1048576
        usual = statistics.mean(f[key] for f in calm) / 1048576 if calm else 0
        lines.append(f"  {title} uploaded: {late:.2f} MiB per hitch, {usual:.2f} per calm frame")
    faults = statistics.median(f["page_faults"] for f in hitches)
    usual = statistics.median(f["page_faults"] for f in calm) if calm else 0
    lines.append(f"  page faults: {faults:.0f} in the middle hitch, {usual:.0f} in the middle calm frame")
    return lines


def report_bursts(session, hitches):
    groups = bursts(hitches)
    many = [g for g in groups if len(g) > 1]
    lines = [f"In time: {len(groups)} separate moments; {len(many)} of them are bursts with "
             f"{sum(map(len, many))} hitches (less than {BURST_GAP:.0f} s apart)"]
    for group in sorted(many, key=lambda g: -len(g))[:5]:
        lines.append(f"  {session.clock(group[0]['t'])}: {len(group)} hitches within "
                     f"{group[-1]['t'] - group[0]['t']:.1f} s, longest {max(h['ms'] for h in group):.0f} ms")
    return lines


def report_markers(session, results):
    lines = [f"Marker key: pressed {len(session.markers)} times"]
    for marker in session.markers:
        near = [r for r in results if 0 <= marker["t"] - r["frame"]["t"] <= MARKER_BEFORE]
        frames = [f for f in session.frames if 0 <= marker["t"] - f["t"] <= MARKER_BEFORE]
        head = f"  {marker['clock'][-8:]}, frame {marker['frame']}: "
        if near:
            lines.append(head + f"{len(near)} hitches in the {MARKER_BEFORE:.0f} s before")
            for result in sorted(near, key=lambda r: -r["frame"]["ms"])[:3]:
                lines += describe(result, session, "    ")
        elif frames:
            worst = max(frames, key=lambda f: f["ms"])
            lines.append(head + f"no hitch in the {MARKER_BEFORE:.0f} s before. The longest frame took "
                         f"{worst['ms']:.1f} ms (usual: {worst['median']:.1f}), so what you felt is not in the times "
                         "between two Presents, or below the limit.")
        else:
            lines.append(head + "no frames before it in the file")
    return lines


def read_frame_log(path):
    """Return {frame: (ms, page faults or None)} of a file of SWVK_FRAME_LOG."""
    result = {}
    with open(path, encoding="utf-8", errors="replace") as file:
        names = {name: i for i, name in enumerate(file.readline().rstrip("\n").split("\t"))}
        for line in file:
            cells = line.rstrip("\n").split("\t")
            if len(cells) < len(names):
                continue
            result[int(cells[names["frame"]])] = (int(cells[names["end"]]) - int(cells[names["begin"]])) / 1e6
    return result


def report_frame_log(session, path):
    times = read_frame_log(path)
    same = [abs(times[f["frame"]] - f["ms"]) for f in session.frames if f["frame"] in times]
    if not times or not same:
        return ["The frame log has none of these frames."]
    if statistics.median(same) > 0.01:
        return ["The frame log is of another session: its frames have other times."]
    ordered = sorted(times.values())
    return [f"Frame log: {len(ordered)} frames, {sum(ordered) / 60000:.1f} minutes, median {ordered[len(ordered) // 2]:.2f} "
            f"ms, 99 % below {ordered[int(0.99 * len(ordered))]:.2f} ms, longest {ordered[-1]:.1f} ms"]


def report_length(session):
    """Describe the frames of a session, most of which are not in the file."""
    seconds, count = sum(s["seconds"] for s in session.summaries), sum(s["frames"] for s in session.summaries)
    if not count:
        return seconds, []
    medians = [s["p50"] for s in session.summaries]
    usual = f"{min(medians):.1f}" if max(medians) - min(medians) < 0.1 else f"{min(medians):.1f} to {max(medians):.1f}"
    lines = [f"{count} frames in {seconds / 60:.1f} minutes, {count / max(seconds, 1e-9):.0f} per second; median of each minute "
             f"{usual} ms; longest {max(s['max'] for s in session.summaries):.0f} ms"]
    waits = [s["shortest_wait"] for s in session.summaries if s.get("shortest_wait")]
    if waits:
        coarse = max(waits) > 5
        lines.append(f"A wait of 1 ms in this process took {min(waits):.1f} to {max(waits):.1f} ms: Windows "
                     + ("rounds timed waits up to its clock of 15.6 ms" if coarse else "does not round timed waits up to 15.6 ms")
                     + f" (it reports {session.summaries[-1]['timer_period']:.1f} ms, for all programs together)")
    end = max([f["t"] for f in session.frames] + [seconds])
    if session.summaries[-1]["seconds"] >= FULL_SUMMARY:
        lines.append("The program ended without closing the device, so up to a minute at the end has no summary. Hitches in that time "
                     f"are in the file{f' (it went on for at least {end - seconds:.0f} s)' if end - seconds > 1 else ''}.")
    return end, lines


def report(session, listed=10, frame_log=None):
    """Return the lines about a session."""
    start, frames = session.start, session.frames
    lines = [f"Session of {start.get('clock', '?')}, {start.get('device', '?')}, driver {start.get('driver', '?')}"]
    seconds, length = report_length(session)
    lines += length
    if frame_log:
        lines += report_frame_log(session, frame_log)
    factor = start.get("factor", 2.5)
    lines.append(f"A hitch: at least {start.get('minimum_ms', 20)} ms, and {factor} times the median of the "
                 f"{start.get('median_frames', 120)} frames before")
    kinds = start.get("kinds", {})
    results = [explain(frames, i, kinds) | {"stretch": is_stretch(frames, i, factor)}
               for i, f in enumerate(frames) if f.get("hitch")]
    groups, results = split_stretches(results)
    slow = [r for group in groups for r in group]
    hitches = [r["frame"] for r in results]
    if slow:
        time, ours = sum(r["frame"]["ms"] for r in slow), sum(r["frame"]["dll"] for r in slow)
        lines += ["", f"Slow stretches (loading, or a new scene): {len(slow)} late frames in {len(groups)} moments, {time / 1000:.1f} s "
                      f"in all, longest {max(r['frame']['ms'] for r in slow):.0f} ms. They do not count as hitches, because the frames "
                      "next to them are slow as well.",
                  f"  Our DLL had {100 * ours / time:.0f} % of that time, the game {100 - 100 * ours / time:.0f} %"]
        for group in sorted(groups, key=lambda g: -sum(r["frame"]["ms"] for r in g))[:5]:
            late = [r["frame"] for r in group]
            lines.append(f"  {session.clock(late[0]['t'])}: {len(late)} frames within {late[-1]['t'] - late[0]['t']:.1f} s, "
                         f"{sum(f['sums'].get('texture', (0,))[0] for f in late)} textures created, "
                         f"{sum(f['upload_buffer'] + f['upload_texture'] for f in late) / 1048576:.0f} MiB uploaded, "
                         f"{sum(f['page_faults'] for f in late)} page faults")
    if not hitches:
        lines += ["", "Hitches: none"]
        return lines + ([""] + report_markers(session, []) if session.markers else [])
    every = f", one every {seconds / len(hitches):.1f} s" if seconds else ""
    lines += ["", f"Hitches: {len(hitches)}{every}"]
    sizes = Counter(size_name(h["ms"]) for h in hitches)
    lines += [f"  {sizes[name]:4} x {name}" for name in [s[1] for s in SIZES] + [size_name(PAUSE)] if sizes[name]]
    lines += [""] + report_bursts(session, hitches) + [""] + report_classes(results, bool(session.stalls))
    if session.modules:
        helpers = sorted(m for m in session.modules if is_d3dx(m))
        lines += ["", f"The process had {len(session.modules)} modules; D3DX: {', '.join(helpers) or 'none'}"]
    stalls = report_stalls(session, results)
    lines += [""] + stalls if stalls else []
    lines += [""] + report_events(frames, hitches)
    if session.markers:
        lines += [""] + report_markers(session, results)
    if listed:
        lines += ["", f"The longest {min(listed, len(results))}:"]
        for result in sorted(results, key=lambda r: -r["frame"]["ms"])[:listed]:
            lines += describe(result, session)
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("file", type=Path, help="file of SWVK_HITCH_LOG")
    parser.add_argument("--frame-log", type=Path, help="file of SWVK_FRAME_LOG of the same session")
    parser.add_argument("--session", default="", help="number of the session, from 1, or all")
    parser.add_argument("--list", type=int, default=10, help="how many hitches to describe one by one (10)")
    args = parser.parse_args()

    sessions, bad = read(args.file)
    if bad:
        print(f"{bad} lines cannot be read and are left out (the last one is cut off if the game was ended by force)")
    if not sessions:
        sys.exit("There is no session in this file.")
    if args.session == "all":
        chosen = sessions
    elif args.session:
        if not args.session.isdigit() or not 1 <= int(args.session) <= len(sessions):
            sys.exit(f"--session: a number from 1 to {len(sessions)}, or all")
        chosen = [sessions[int(args.session) - 1]]
    else:
        chosen = [s for s in sessions if s.frames or s.summaries][-1:] or sessions[-1:]
        if len(sessions) > 1:
            print(f"The file has {len(sessions)} sessions. This is number {sessions.index(chosen[0]) + 1}.")
    for session in chosen:
        print("\n".join(report(session, args.list, args.frame_log)) + "\n")


if __name__ == "__main__":
    main()
