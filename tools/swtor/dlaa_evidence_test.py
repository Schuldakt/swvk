#!/usr/bin/env python3
"""Tests of dlaa_evidence.py with scenes made here. No capture, driver or DLL is needed.

    python -I tools/swtor/dlaa_evidence_test.py [--work build-evidence/test]
"""

import argparse
import importlib.util
import json
import math
import shutil
import struct
import subprocess
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WIDTH, HEIGHT = 330, 130
A, B = 0.8, -0.018
failed = []


def load(name):
    spec = importlib.util.spec_from_file_location(name, HERE / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module  # the processes of a pool find its functions by this name
    spec.loader.exec_module(module)
    return module


evidence = load("dlaa_evidence")


def check(good, text):
    print(f"{'ok  ' if good else 'FAIL'} {text}", flush=True)
    if not good:
        failed.append(text)


def raises(action, error=ValueError):
    try:
        action()
    except error:
        return True
    return False


# ----- scenes -----------------------------------------------------------------------------------

def halton(index, base):
    value, part = 0.0, 1.0
    while index:
        part /= base
        value += part * (index % base)
        index //= base
    return value - 0.5


def jitter(number, count=16):
    index = number % count + 1
    return halton(index, 2), halton(index, 3)


def render(color, offsets, width=WIDTH, height=HEIGHT, light=False):
    """Average a function of the position over samples at p + offset."""
    out = bytearray()
    for y in range(height):
        for x in range(width):
            samples = [color(x + dx, y + dy) for dx, dy in offsets]
            for channel in zip(*samples, strict=True):
                if light:
                    mean = sum(evidence.to_linear(v) for v in channel) / len(channel)
                    value = 255 * (12.92 * mean if mean <= 0.0031308 else 1.055 * mean ** (1 / 2.4) - 0.055)
                else:
                    value = sum(channel) / len(channel)
                out.append(min(255, max(0, int(value + 0.5))))
    return bytes(out)


def bars(x, y):
    """Slanted bars before a dark wall, and a square of the interface in a corner."""
    if x < 60 and y < 40:
        return (200, 200, 40)
    if (x + 0.23 * y) % 37 < 17 or (y + 0.17 * x) % 41 < 9:
        return (210, 190, 170)
    return (30, 40, 50)


def bar_depth(x, y):
    near = not (x < 60 and y < 40) and bars(x, y)[0] == 210
    return A + B / (5 if near else 40)


def waves(x, y):
    """A smooth pattern, which bilinear filtering reproduces."""
    return (128 + 100 * math.sin(x / 11), 128 + 100 * math.sin(y / 13), 128 + 60 * math.sin((x + y) / 17))


MATRIX = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, A, B, 0, 0, 1, 0]
CENTER = [(0.0, 0.0)]
ROTATED = [(-0.125, -0.375), (0.375, -0.125), (-0.375, 0.125), (0.125, 0.375)]


def write_depth(path, values, width=WIDTH, height=HEIGHT):
    evidence.write_img(path, width, height, evidence.D24S8,
                       struct.pack(f"<{len(values)}I", *(round(v * 0xFFFFFF) | 0xAB000000 for v in values)))


def write_motion(path, vectors, width=WIDTH, height=HEIGHT):
    evidence.write_img(path, width, height, evidence.RG16F, struct.pack(f"<{2 * len(vectors)}e", *(v for p in vectors for v in p)))


def write_color(path, rgb, width=WIDTH, height=HEIGHT, kind=44):
    data = bytearray(b"\x7f" * (width * height * 4))
    order = (2, 1, 0) if kind in evidence.BGRA else (0, 1, 2)
    for source, target in enumerate(order):
        data[target::4] = rgb[source::3]
    evidence.write_img(path, width, height, kind, data)


def frame_line(frame, offset=(0.0, 0.0), reset=0):
    return " ".join(map(str, [frame, *offset, reset, *(MATRIX * 4)])) + "\n"


def fresh(path):
    shutil.rmtree(path, ignore_errors=True)
    path.mkdir(parents=True)
    return path


# ----- tests ------------------------------------------------------------------------------------

def test_files(work):
    folder = fresh(work / "files")
    rgb = render(bars, CENTER)
    for kind in (37, 43, 44, 50):
        write_color(folder / "a_color.img", rgb, kind=kind)
        check(evidence.read_picture(folder / "a_color.img") == (WIDTH, HEIGHT, rgb), f"color comes back, format {kind}")
    evidence.write_png(folder / "a.png", WIDTH, HEIGHT, rgb)
    check(evidence.read_picture(folder / "a.png") == (WIDTH, HEIGHT, rgb), "PNG comes back")
    write_depth(folder / "d.img", [0.25] * WIDTH * HEIGHT)
    check(abs(evidence.read_depth(folder / "d.img")[2][7] - 0.25) < 1e-6, "depth without its stencil")
    evidence.write_img(folder / "d32.img", 2, 1, evidence.D32F, struct.pack("<2f", 0.5, 1.0))
    check(list(evidence.read_depth(folder / "d32.img")[2]) == [0.5, 1.0], "depth as a float")
    write_motion(folder / "m.img", [(1.5, -2.25)] * WIDTH * HEIGHT)
    check(list(evidence.read_motion(folder / "m.img")[2][:4]) == [1.5, -2.25, 1.5, -2.25], "motion comes back")
    raw = (folder / "d.img").read_bytes()
    for name, data in (("cut", raw[:-1]), ("magic", b"X" + raw[1:]), ("short", raw[:10]), ("format", raw[:16] + b"\1" + raw[17:])):
        (folder / "bad.img").write_bytes(data)
        check(raises(lambda: evidence.read_img(folder / "bad.img")), f"a file with a fault is refused: {name}")
    (folder / "frames.txt").write_text(frame_line(5, (0.1, -0.2), 3) + frame_line(5, (0.3, -0.4), 0), encoding="utf-8")
    info = evidence.read_frames(folder)[5]
    check(info["jitter"] == (0.3, -0.4) and info["previous sky"] == MATRIX, "frames.txt, the last line of a frame counts")
    mapping = evidence.depth_mapping(info["world"])
    check(abs(mapping[0] - A) < 1e-9 and abs(mapping[1] - B) < 1e-9, "depth mapping from the matrix")
    (folder / "frames.txt").write_text("7 0 0 1 " + " ".join(str(i // 16) for i in range(64)) + "\n", encoding="utf-8")
    info = evidence.read_frames(folder)[7]
    check([info[name][0] for name in ("world", "previous world", "sky", "previous sky")] == [0, 1, 2, 3], "order of the matrices, as in dlaa_dump.cxx")
    (folder / "frames.txt").write_text("5 0 0 0 1 2\n", encoding="utf-8")
    check(raises(lambda: evidence.read_frames(folder)), "a short line of frames.txt is refused")
    tool = [sys.executable, "-I", str(HERE / "dlaa_evidence.py")]
    (folder / "frames.txt").write_text(frame_line(5), encoding="utf-8")
    (folder / "bad.img").unlink()
    result = subprocess.run([*tool, "read", str(folder), "--png", str(folder / "png")], capture_output=True, text=True, check=False)
    check(result.returncode == 0 and len(list((folder / "png").glob("*.png"))) == 4, "command read, with PNG files")
    result = subprocess.run([*tool, "read", str(folder), "--png", str(ROOT / "docs" / "x")], capture_output=True, text=True, check=False)
    check(result.returncode != 0 and not (ROOT / "docs" / "x").exists(), "pictures only go to a build-* folder")


def pan_dump(folder, step, sign=1.0, offsets=((0.0, 0.0), (0.0, 0.0)), output=False):
    """Two frames of a pan; the scene moves by step pixels."""
    fresh(folder)
    lines = ""
    for frame, (dx, dy) in zip((1, 2), offsets, strict=True):
        rgb = render(lambda x, y, k=frame: waves(x - step[0] * k, y - step[1] * k), [(-dx, -dy)])
        write_color(folder / f"f{frame:06}_color.img", rgb)
        if output:
            write_color(folder / f"f{frame:06}_output.img", render(lambda x, y, k=frame: waves(x - step[0] * k, y - step[1] * k), CENTER))
        write_depth(folder / f"f{frame:06}_depth.img", [A + B / 10] * WIDTH * HEIGHT)
        write_motion(folder / f"f{frame:06}_motion.img", [(-sign * step[0], -sign * step[1])] * WIDTH * HEIGHT)
        lines += frame_line(frame, (dx, dy))
    (folder / "frames.txt").write_text(lines, encoding="utf-8")
    return evidence.warp_pair((folder, 2, None, None, 1, None, None))


def test_warp(work):
    good = pan_dump(work / "pan", (3.25, -1.5))
    check(good["world, inside"]["99 %"] <= 1 and good["moving"] == 0, "pan with the right vectors: no error")
    check(good["outside"]["share"] > 0, "pixels that come into the picture are counted apart")
    bad = pan_dump(work / "pan", (3.25, -1.5), -1.0)
    check(bad["world, inside"]["median"] > 20, f"reversed vectors: median error {bad['world, inside']['median']}")
    offsets = ((0.4, -0.3), (-0.45, 0.35))
    check(pan_dump(work / "pan", (3.25, -1.5), offsets=offsets)["world, inside"]["99 %"] <= 1, "jitter of both frames is taken into account")
    check(pan_dump(work / "pan", (3.25, -1.5), offsets=offsets, output=True)["world, inside"]["99 %"] <= 1, "the output has no jitter")
    check(pan_dump(work / "pan", (0.0, 0.0))["speed"] == 0, "a still camera has no speed")
    result = subprocess.run([sys.executable, "-I", str(HERE / "dlaa_evidence.py"), "warp", str(work / "pan"), "--frames", "2", "--still"],
                            capture_output=True, text=True, check=False)
    check(result.returncode == 0 and "ok" in result.stdout, "command warp --still")

    # A square moves by 8 pixels and has no vectors of its own
    folder = fresh(work / "square")
    for frame, left in ((1, 100), (2, 108)):
        def color(x, y, left=left):
            return (250, 20, 20) if left <= x < left + 40 and 40 <= y < 80 else waves(x, y)
        write_color(folder / f"f{frame:06}_color.img", render(color, CENTER))
        write_depth(folder / f"f{frame:06}_depth.img", [A + B / (4 if left <= x < left + 40 and 40 <= y < 80 else 20)
                                                       for y in range(HEIGHT) for x in range(WIDTH)])
        write_motion(folder / f"f{frame:06}_motion.img", [(0.0, 0.0)] * WIDTH * HEIGHT)
    (folder / "frames.txt").write_text(frame_line(1) + frame_line(2), encoding="utf-8")
    result = evidence.warp_pair((folder, 2, None, None, 1, None, fresh(work / "square_crops")))
    hidden = result["disoccluded"]["pixels"]
    check(8 * 40 * 0.9 <= hidden <= 8 * 40 * 1.3, f"what the square uncovers is disoccluded: {hidden} of 320 pixels")
    moving = result["moving"] * WIDTH * HEIGHT
    check(200 <= moving <= 330, f"the front of the square is a moving object: {moving:.0f} pixels")
    check(result["world, inside"]["median"] == 0 and len(result["crops"]) > 0, "the rest has no error, and there are crops")


def test_objects(work):
    """A square that moves over a scene that stands still, with vectors of its own and without."""
    step, folders = (4, -3), [fresh(work / name) for name in ("objects_with", "objects_without")]

    def inside(x, y, k):
        return 100 <= x - step[0] * k < 160 and 50 <= y - step[1] * k < 100

    def scene(x, y, k):
        return waves(4 * (x - step[0] * k), 4 * (y - step[1] * k)) if inside(x, y, k) else waves(x, y)

    for number, folder in enumerate(folders):
        lines = ""
        for frame, offset in ((1, (0.25, -0.125)), (2, (-0.25, 0.375))):
            write_color(folder / f"f{frame:06}_color.img", render(lambda x, y, k=frame: scene(x, y, k), [(-offset[0], -offset[1])]))
            cells = [inside(x, y, frame) for y in range(HEIGHT) for x in range(WIDTH)]
            write_depth(folder / f"f{frame:06}_depth.img", [A + B / (5 if cell else 40) for cell in cells])
            write_motion(folder / f"f{frame:06}_motion.img", [(-step[0], -step[1]) if cell and not number else (0.0, 0.0) for cell in cells])
            lines += frame_line(frame, offset)
        (folder / "frames.txt").write_text(lines, encoding="utf-8")
    result = evidence.objects_pair((*folders, 2, work))
    check(result["pixels"] == 3000 and abs(result["apart"] - 5) < 1e-6, "the pixels of the object, and how far the vectors are apart")
    check(result["with"]["median"] <= 2 < 10 < result["without"]["median"], "the error is smaller with the motion of the object")
    check((work / result["crops"][0][0]).is_file() and len(result["crops"]) == 1, "crops of the vectors, without pictures of DLAA")
    check(len(evidence.objects_table([result])) == 4, "a table with a sum")
    check(evidence.objects_pair((folders[0], folders[0], 2, None))["pixels"] == 0, "equal vectors have no objects")
    # As if DLAA had shown the frame perfectly, with a part of the frame before in it, and blurred
    now, old = (render(lambda x, y, k=frame: scene(x, y, k), CENTER) for frame in (2, 1))
    pictures = {"good": now, "trail": bytes((a + b) // 2 for a, b in zip(now, old, strict=True)), "flat": bytes([128]) * len(now)}
    for name, rgb in pictures.items():
        write_color(fresh(work / name) / "f000002_output.img", rgb)
        shutil.copy2(folders[0] / "f000002_color.img", work / name)
        shutil.copy2(folders[0] / "frames.txt", work / name)
    found = evidence.smear_of(({name: work / name for name in pictures}, folders, 2))
    smear = {name: math.sqrt(found[name][0][0] / found[name][0][1]) for name in pictures}
    check(found["good"][0][1] == 3000 and smear["good"] < 4 < 12 < smear["trail"], f"smear: {smear}")
    check(found["flat"][0][2] == 0 and 0.9 < found["good"][0][2] / found["good"][0][3] < 1.1, "detail: nothing in a flat picture, all in a good one")
    check(len(evidence.smear_table([found])) == 5, "a table of the smear")
    write_color(folders[1] / "f000002_color.img", render(waves, CENTER))
    check(raises(lambda: evidence.objects_pair((*folders, 2, None))), "dumps of different pictures are refused")


def test_edges():
    exact = [((i + 0.5) / 8 - 0.5, (j + 0.5) / 8 - 0.5) for i in range(8) for j in range(8)]
    rows = {}
    for name, offsets in (("1x", CENTER), ("4x", ROTATED), ("64x", exact)):
        plane = evidence.luma(render(bars, offsets))
        rows[name] = evidence.edge_statistic(WIDTH, HEIGHT, plane)
    for axis, text in enumerate("xy"):
        hard = [rows[name][axis][1] for name in rows]
        spread = [rows[name][axis][2] for name in rows]
        check(hard[0] == 1 and hard[0] > hard[1] > hard[2], f"hard steps along {text}: " + ", ".join(f"{v:.2f}" for v in hard))
        check(spread[0] == 1 and spread[0] > spread[1] > spread[2], f"concentration along {text}: " + ", ".join(f"{v:.3f}" for v in spread))
    checker = evidence.luma(render(lambda x, y: ((255,) * 3 if (int(x) // 8 + int(y) // 8) % 2 else (0,) * 3), CENTER))
    result = evidence.edge_statistic(WIDTH, HEIGHT, checker)
    check(result[0][0] == (WIDTH // 8) * HEIGHT, "every edge of a checker is found, once")
    check(evidence.edge_statistic(WIDTH, HEIGHT, checker, bytes(WIDTH * HEIGHT))[0][0] == 0, "a mask leaves edges out")


def test_reference(work, pool):
    folder = fresh(work / "reference")
    truth = render(bars, [((i + 0.5) / 12 - 0.5, (j + 0.5) / 12 - 0.5) for i in range(12) for j in range(12)])
    flat = truth
    errors = []
    for count in (1, 4, 16, 64):
        paths = []
        for number in range(count):
            dx, dy = jitter(number, 64)
            paths.append(folder / f"{number:06}.img")
            evidence.write_img(paths[-1], WIDTH, HEIGHT, evidence.RGB8, render(bars, [(-dx, -dy)]))
        result = evidence.average(paths, pool)
        errors.append(math.sqrt(sum((a - b / 64) ** 2 for a, b in zip(flat, result[2], strict=True)) / len(flat)))
    check(errors[0] > errors[1] > errors[2] > errors[3] and errors[3] < errors[0] / 10, "the average converges: " + ", ".join(f"{e:.2f}" for e in errors))
    same = evidence.average([paths[0]] * 5, pool)
    rgb = evidence.read_picture(paths[0])[2]
    check(all(64 * a == b for a, b in zip(rgb, same[2], strict=True)), "the average of equal pictures is the picture")
    check(all(abs(64 * a - b) <= 12 for a, b in zip(rgb, same[3], strict=True)), "so is the average of the light")
    mask = b"\1" * (WIDTH * HEIGHT)
    direct = math.sqrt(sum((a - b) ** 2 for a, b in zip(rgb, truth, strict=True)) / len(rgb))
    reference = evidence.array("H", [64 * v for v in truth])
    check(abs(evidence.rms([evidence.squares(rgb, reference, mask)]) - direct) < 1e-9, "error against a reference")


def test_shimmer(work):
    folder = fresh(work / "shimmer")
    rgb = render(bars, CENTER)
    for name, change in (("a", 0), ("b", 0), ("c", 3)):
        evidence.write_img(folder / f"{name}.img", WIDTH, HEIGHT, evidence.RGB8, bytes(v + change for v in rgb))
    total, count, above = evidence.change_of((folder / "a.img", folder / "b.img", None))
    check(total == above == 0 and count == len(rgb), "equal frames do not shimmer")
    check(evidence.rms([evidence.change_of((folder / "a.img", folder / "c.img", None))[:2]]) == 3, "a change of 3 levels is 3")


def test_cost(work):
    folder = fresh(work / "cost")
    names = ("frame begin end cycles wall_cycles processor backlog draws clock cache executed cs_cycles presented completed").split()

    def write(path, extra):
        lines, cs = ["\t".join(names)], 0
        for i in range(50):
            begin = 1_000_000_000 + i * 10_000_000
            cs += 4_000_000 + extra
            lines.append("\t".join(map(str, (21 + i, begin, begin + 10_000_000, 25_000_000, 50_000_000, 0, 0, 0, 0, 0,
                                             begin + 11_000_000, cs, begin, begin + 12_000_000 + extra))))
        path.write_text("\n".join(lines) + "\n70\t1", encoding="utf-8")

    write(folder / "a", 0)
    write(folder / "b", 1_000_000)
    lines, result = evidence.cost_table([evidence.read_frame_log(folder / "a")], [evidence.read_frame_log(folder / "b")], (5, 40))
    check(abs(result["CS thread"] - 0.2) < 1e-6 and abs(result["GPU after CS"] - 1) < 1e-6 and result["game thread"] == 0,
          "cost of two frame logs, with a line that was cut")
    (folder / "x.gpu").write_text("# 1 0\n3 0 2000000\n3 1000000 3000000\n4 5000000 6000000\n", encoding="ascii")
    check(evidence.read_gpu_log(folder / "x.gpu") == {3: {"GPU": 3.0}, 4: {"GPU": 1.0}}, "time stamps that overlap count once")
    (folder / "log").write_text("info:  DLAA: Started NVIDIA's runtime in 1900 ms\ninfo:  DLAA: Loaded C:\\Users\\some body\\x\\nvngx_dlss.dll, version 1.2\n"
                                "info:  other\ninfo:  DLAA: On, 10x10, preset K\n", encoding="utf-8")
    said = evidence.ngx_lines(folder / "log")
    check(len(said) == 3 and "Users" not in " ".join(said) and "1900 ms" in said[0], "the log without its paths")


def test_pick(work):
    folder = fresh(work / "pick")
    rows = ["frame\tstate\treset\tlate\tmove\tturn\tworld_fx"]
    for i in range(900):
        state, reset, move, turn, scale = ("ready", 0, 0.0, 0.0, 0.89)
        if i < 100:
            state, scale = "no scene", ""
        elif i < 400:
            scale = 2.37  # character screen
        elif i == 400:
            reset = 1
        elif 700 <= i < 740:
            move, turn = 0.01, 1.5
        elif i >= 740:
            move = 0.2
        rows.append(f"{i}\t{state}\t{reset}\t0\t{move}\t{turn}\t{scale}")
    (folder / "log.tsv").write_text("\n".join(rows) + "\n900\tready", encoding="utf-8")
    rows = evidence.read_dlaa_log(folder / "log.tsv")
    still, pan = evidence.pick_still(rows, 64), evidence.pick_pan(rows, 6)
    check(len(still) == 16 and still[0] == 401 and still[-1] == 636, f"stretches with a still camera in the world: {still}")
    check(len(pan) == 6 and 700 <= pan[0] and pan[-1] < 740, f"frames of the pan: {pan}")
    rows = [(i, True, 0.3, 0.0, 0) for i in range(300)]
    check(evidence.pick_still(rows, 64) == evidence.pick_pan(rows, 6) == [], "nothing is chosen if the camera walks all the time")
    rgb = render(bars, CENTER)
    for name, data in (("a", rgb), ("b", bytes(v + 1 for v in rgb)), ("c", bytes(v + 9 for v in rgb)), ("j", render(bars, [(0.4, 0.3)]))):
        evidence.write_img(folder / f"{name}.img", WIDTH, HEIGHT, evidence.RGB8, data)
    a, b, c, j = (folder / f"{name}.img" for name in "abcj")
    still, useful = evidence.look_at(([a, b], [a, j]))
    check(still == 1 and 0.01 < useful < 0.2, f"a scene that stands still: {100 * useful:.1f} % react to jitter")
    check(evidence.look_at(([a, a], [a, a])) == (1, 0), "a loading screen does not react to jitter")
    check(evidence.look_at(([a, c], [a, j])) == (0, 0), "a picture that fades, with a still camera")


def build_run(work, dlaa_samples, pan_count, spread=1.0):
    """Write what the replays of "run" leave, with a DLAA that averages the given number of samples."""
    fresh(work)
    dumps = work / "dumps"
    dumps.mkdir()
    still, pan = list(range(200, 264)), list(range(300, 300 + pan_count))
    compared = still[-16:]
    plain = sorted({*still[::8], *compared})
    frames = {name: compared + pan for name in evidence.VARIANTS} | {"none": plain + pan, "jitter": still}
    samples = [tuple(-v * spread for v in jitter(i)) for i in range(dlaa_samples)] if dlaa_samples > 1 else CENTER
    ways = {"none": (CENTER, False), "msaa": (ROTATED, True), "dlaa": (samples, False), "dlaa0": (samples, False)}

    def scene(k):
        return lambda x, y: (200, 200, 40) if x < 60 and y < 40 else bars(x - 2 * k + 500, y + 500)

    lines = ""
    for name in evidence.VARIANTS:
        folder = work / "pictures" / name
        folder.mkdir(parents=True)
        ready = None
        for frame in frames[name]:
            if name == "jitter":
                rgb = render(bars, [tuple(-v for v in jitter(frame, 64))])
            elif frame in pan:
                rgb = render(scene(frame), ways[name][0], light=ways[name][1])
            else:
                ready = ready or render(bars, ways[name][0], light=ways[name][1])
                rgb = ready
            evidence.write_img(folder / f"{frame:06}.img", WIDTH, HEIGHT, evidence.RGB8, rgb)
    for frame in compared + pan:
        offset = jitter(frame)
        color = scene(frame) if frame in pan else bars
        shift = [tuple(-v for v in offset)]
        write_color(dumps / f"f{frame:06}_color.img", render(color, shift))
        write_color(dumps / f"f{frame:06}_output.img", render(color, samples))
        write_depth(dumps / f"f{frame:06}_depth.img", [A + B / (5 if color(x, y)[0] == 210 else 40)
                                                      for y in range(HEIGHT) for x in range(WIDTH)])
        write_motion(dumps / f"f{frame:06}_motion.img", [(-2.0 if frame in pan else 0.0, 0.0)] * WIDTH * HEIGHT)
        lines += frame_line(frame, offset)
    (dumps / "frames.txt").write_text(lines, encoding="utf-8")
    return {"still": still, "pan": pan, "none": plain, "variants": evidence.VARIANTS, "pictures": frames, "dumps": str(dumps),
            "dumped still": compared, "depth frame": compared[-1], "depth": str(dumps / f"f{compared[-1]:06}_depth.img")}


def test_run(work):
    plan = build_run(work / "run", 16, 4)
    lines, verdict = evidence.evaluate(plan, work / "run", 4)
    text = "\n".join(lines)
    (work / "run" / "report.md").write_text(text, encoding="utf-8")
    check(verdict == "DLAA clearly beats 4x", f"16 samples for each pixel: {verdict}")
    check(len(list((work / "run" / "crops").glob("*.png"))) >= 6 and "## Moving camera" in text, "report and crops")
    check("nan" not in text, "no number is missing in the report")
    plan = build_run(work / "run1", 1, 0)
    verdict = evidence.evaluate(plan, work / "run1", 4)[1]
    check(verdict == "DLAA does not beat 4x", f"one sample for each pixel: {verdict}")
    build_run(work / "run2", 16, 0, 4.0)
    verdict = evidence.evaluate(plan, work / "run2", 4)[1]
    check(verdict == "DLAA does not beat 4x", f"a blur of four pixels: {verdict}")
    shutil.copytree(work / "run1" / "pictures" / "none", work / "run1" / "pictures" / "jitter", dirs_exist_ok=True)
    for frame in plan["still"]:
        shutil.copy2(work / "run1" / "pictures" / "none" / f"{plan['none'][0]:06}.img", work / "run1" / "pictures" / "jitter" / f"{frame:06}.img")
    check(raises(lambda: evidence.evaluate(plan, work / "run1", 4), SystemExit), "a jitter that does nothing is noticed")
    result = subprocess.run([sys.executable, "-I", str(HERE / "dlaa_evidence.py"), "run", "--trace", "apitrace/swtor.Fleet.trace", "--dll", "none",
                             "--work", "build-evidence/none", "--estimate"], capture_output=True, text=True, check=False)
    check(result.returncode == 0 and "minutes" in result.stdout, "the estimate: " + result.stdout.strip()[:60])
    for name in ("none", "jitter"):
        text = evidence.configuration(name, {"ngx": "C:/a b", "preset": "K", "positions": 64})
        check("dlaaEvaluate = False" in text and '"C:/a b"' in text and "LodBias = 0.0" in text, f"options of {name}")
    options = {"ngx": "C:/a", "preset": "K", "positions": 64}
    check([name for name in evidence.ALL_VARIANTS if evidence.CAMERA_OPTION in evidence.configuration(name, options)] == ["dlaacam"],
          "only the older DLL gets the option that it has")


def test_camera_dll(work):
    folder = fresh(work / "camera")
    old, new = folder / "old.dll", folder / "new.dll"
    old.write_bytes(b"x" + evidence.CAMERA_OPTION.encode() + b"\0")
    new.write_bytes(b"x")

    def find(path, preset="K"):
        return evidence.camera_dll_of(argparse.Namespace(camera_dll=path, preset=preset))

    check(find(old) == old.resolve(), "a DLL that can turn object motion off")
    for arguments, what in (((None,), "no DLL"), ((new,), "a DLL without the option"), ((folder / "none.dll",), "a missing DLL"),
                            ((old, "default"), "two DLLs with a model of their own choice")):
        check(raises(lambda arguments=arguments: find(*arguments), SystemExit), f"refused: {what}")


def fake_perform(done):
    """Return a stand-in for the replays: it writes the files that each step has to leave."""
    known = {}

    def picture(name, frame):
        color = (lambda x, y: (200, 200, 40) if x < 60 and y < 40 else bars(x - 2 * frame + 500, y + 500)) if frame >= 250 else bars
        name = name.removeprefix("look_")
        offsets = {"none": CENTER, "jitter": [tuple(-v for v in jitter(frame, 64))], "msaa": ROTATED}.get(
            name, [tuple(-v for v in jitter(i)) for i in range(16)])
        key = (name, frame if frame >= 250 or name == "jitter" else 0)
        if key not in known:
            known[key] = render(color, offsets, light=name == "msaa")
        return color, known[key]

    def perform(step, work, _lock):
        done.append(step["name"])
        if step["kind"] == "cost":
            out = fresh(work / "cost" / "out")
            names = "frame begin end cycles wall_cycles cs_cycles executed completed".split()
            results = ""
            for config in ("msaa", "dlaa"):
                rows = ["\t".join(names)] + ["\t".join(map(str, (i, i * 10**7, (i + 1) * 10**7, 10**6, 10**7, i * 10**6, i * 10**7, i * 10**7 + 10**6)))
                                             for i in range(320)]
                (out / f"cost_{config}_1.frames").write_text("\n".join(rows), encoding="utf-8")
                (out / f"cost_{config}_1.marks").write_text("memory 200 1048576 0 0 2097152\n", encoding="utf-8")
                results += json.dumps({"set": "cost", "config": config, "label": f"cost_{config}_1", "marks": []}) + "\n"
            (work / "cost" / "results.jsonl").write_text(results, encoding="utf-8")
            return
        folder = fresh(work / "pictures" / step["name"])
        for frame in step["frames"]:
            evidence.write_png(folder / f"{frame:06}.png", WIDTH, HEIGHT, picture(step["name"], frame)[1])
        lines = ""
        for frame in step["dump"]:
            dumps = evidence.dump_folder(work, step["name"])
            dumps.mkdir(exist_ok=True)
            color, output = picture("dlaa", frame)
            write_color(dumps / f"f{frame:06}_color.img", render(color, [tuple(-v for v in jitter(frame))]))
            write_color(dumps / f"f{frame:06}_output.img", output)
            write_depth(dumps / f"f{frame:06}_depth.img", [A + B / (5 if color(x, y)[0] == 210 else 40)
                                                          for y in range(HEIGHT) for x in range(WIDTH)])
            write_motion(dumps / f"f{frame:06}_motion.img", [(-2.0 if frame >= 250 and step["name"] == "dlaa" else 0.0, 0.0)] * WIDTH * HEIGHT)
            lines += frame_line(frame, jitter(frame))
        if lines:
            (evidence.dump_folder(work, step["name"]) / "frames.txt").write_text(lines, encoding="utf-8")
        (work / f"{step['name']}.facts.json").write_text(json.dumps({"seconds": 1, "problems": 0, "ngx": ["DLAA: On"]}), encoding="utf-8")

    return perform


def test_whole_run(work):
    folder = fresh(work / "whole")
    for name in ("x.trace", "d3d9.dll", "nvngx_dlss.dll"):
        (folder / name).write_bytes(b"")
    (folder / "old.dll").write_bytes(evidence.CAMERA_OPTION.encode())
    rows = ["frame\tstate\treset\tlate\tmove\tturn\tworld_fx"]
    rows += [f"{i}\tready\t0\t0\t0.0\t{0.0 if i < 250 else 1.0}\t0.89" for i in range(150, 290)]
    (folder / "log.tsv").write_text("\n".join(rows) + "\n", encoding="utf-8")
    done, used, before = [], {}, evidence.perform
    fake = fake_perform(done)

    def perform(step, work, lock):
        used[step["name"]] = Path(step["dll"]).name
        fake(step, work, lock)

    evidence.perform = perform
    arguments = sys.argv
    sys.argv = ["x", "run", "--trace", str(folder / "x.trace"), "--dll", str(folder / "d3d9.dll"), "--ngx", str(folder), "--work", str(folder),
                "--dlaa-log", str(folder / "log.tsv"), "--cost-runs", "1", "--jobs", "4", "--variants", "none,jitter,msaa,dlaa,dlaacam", "--objects", "268-270",
                "--camera-dll", str(folder / "old.dll"), "--preset", "K"]
    try:
        code = evidence.main()
    finally:
        evidence.perform, sys.argv = before, arguments
    text = (folder / "report.md").read_text(encoding="utf-8")
    check(code == 0 and done == ["look_none", "look_jitter", "none", "jitter", "msaa", "dlaa", "dlaacam", "cost"], f"steps of a whole run: {done}")
    check([name for name, dll in used.items() if dll == "old.dll"] == ["dlaacam"], "the older DLL is for one variant")
    check("Verdict: **DLAA clearly beats 4x**" in text, "its verdict")
    check(all(part in text for part in ("## Still camera", "## At the DLAA point", "## Moving camera", "## Moving objects", "| dlaacam |", "## Cost", "| CS thread |", "## Replays"))
          and "nan" not in text and "Users" not in text, "every part is in the report, and no path")
    check(not list(folder.glob("pictures/*/*.img")), "the unpacked pictures are gone")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path, default=ROOT / "build-evidence" / "test")
    work = evidence.work_folder(parser.parse_args().work)
    test_files(work)
    test_warp(work)
    test_objects(work)
    test_camera_dll(work)
    test_edges()
    with ProcessPoolExecutor(max_workers=4) as pool:
        test_reference(work, pool)
    test_shimmer(work)
    test_cost(work)
    test_pick(work)
    test_run(work)
    test_whole_run(work)
    print(json.dumps({"failed": failed}) if failed else "all passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
