#!/usr/bin/env python3
"""Numbers and crops that decide whether DLAA beats the game's 4x multisampling.

    python -I tools/swtor/dlaa_evidence.py run --trace apitrace/swtor.AA.High.trace --dll <d3d9.dll> \\
        --work build-evidence/high --lock D [--estimate]        # everything, one report
    python -I tools/swtor/dlaa_evidence.py read <folder or .img> [--png <folder>]
    python -I tools/swtor/dlaa_evidence.py warp <dump folder> --frames 1720-1725 [--still] [--work <folder>]
    python -I tools/swtor/dlaa_evidence.py objects <dump folder> <the same without object motion> --frames 1720-1725
    python -I tools/swtor/dlaa_evidence.py smear K=<dumps> M=<dumps> --mask <dumps with> <dumps without> --frames 1720-1725
    python -I tools/swtor/dlaa_evidence.py edges none=<folder> msaa=<folder> dlaa=<folder> [--rect x,y,w,h] --work <folder>
    python -I tools/swtor/dlaa_evidence.py reference --jitter <folder> none=<folder> msaa=<folder> ...
    python -I tools/swtor/dlaa_evidence.py shimmer none=<folder> jitter=<folder> msaa=<folder> dlaa=<folder>
    python -I tools/swtor/dlaa_evidence.py cost --a <frame logs> --b <frame logs> [--range 800-6600] [--log <log of the DLL>]
    python -I tools/swtor/dlaa_evidence.py pick <file of SWVK_DLAA_LOG>

A folder of pictures has the PNG files of d3dretrace, or dumps of the DLL (SWVK_DLAA_DUMP). Of dumps, "_color" is
used; "name=<folder>:output" takes the "_output" files. Pictures of two folders belong together by their file names,
so all have to be replays of the same capture.

"run" replays the capture once per variant and needs a DLL with stage 3b:

    none     dlaa on, evaluate off, no jitter       one sample for each pixel
    jitter   dlaa on, evaluate off, 64 positions    its average is the reference
    msaa     dlaa off, whatever DLLs there are      what the game has today
    dlaa     dlaa on, as it ships
    dlaa0    dlaa on, without the bias of the mip levels: separates edges from sharper textures
    dlaacam  dlaa on, without object motion. Only with --variants; --objects compares both on what moves. Object motion
             cannot be turned off since 2027-01-01, so this one needs --camera-dll, a DLL from before, and a --preset

"objects" and "smear --mask" compare dumps that are there. New dumps without object motion need such a DLL as well.

With --lock <label> each replay goes through build-diag/with_build_lock.sh and the evaluation runs without the lock. A
run that was interrupted goes on where it stopped: a step is only repeated if its settings or the DLL changed.

What the numbers mean and their limits: docs/DLAA_HANDOFF.md, "Stage 3b: evidence tools". The tests are in
dlaa_evidence_test.py. The security rules of replay_trace.py apply. Pictures can show names of people: --work has to be
in a build-* folder, and nothing but numbers belongs anywhere else.
"""

import argparse
import csv
import importlib.util
import json
import math
import os
import re
import shutil
import statistics
import struct
import subprocess
import sys
import time
import zlib
from array import array
from collections import Counter
from concurrent.futures import ProcessPoolExecutor
from itertools import compress, pairwise
from operator import add, mul, sub
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

MAGIC = b"SWVKIMG1"
RGB8 = 23  # VK_FORMAT_R8G8B8_UNORM, for pictures that this script writes
RGBA, BGRA = (37, 43), (44, 50)
R32F, D32F, D32FS8, RG16F, D24S8 = 100, 126, 130, 83, 129
FORMAT_NAMES = {RGB8: "R8G8B8_UNORM", 37: "R8G8B8A8_UNORM", 43: "R8G8B8A8_SRGB", 44: "B8G8R8A8_UNORM",
                50: "B8G8R8A8_SRGB", R32F: "R32_SFLOAT", D32F: "D32_SFLOAT", D32FS8: "D32_SFLOAT_S8_UINT",
                RG16F: "R16G16_SFLOAT", D24S8: "D24_UNORM_S8_UINT"}
BYTES = {RGB8: 3, RG16F: 4, D24S8: 4, D32F: 4, D32FS8: 4, R32F: 4} | dict.fromkeys(RGBA + BGRA, 4)

SKY_LIMIT = 0.8  # depth from here on is the sky camera; the matrices of the frame give the exact value
DEFAULT_MAPPING = (0.80001, -0.018)
EDGE_CONTRAST = 50  # levels; as in stage 2
HARD_SHARE = 0.9
DEPTH_STEP = 0.02  # bend of the depth, relative to the distance to the limit, that is an edge of geometry
OCCLUDED = 0.05  # a surface this much nearer in the previous frame hid the pixel
STATIC_TOLERANCE = 2  # levels
HIGH_ERROR = 24
TILE = (160, 120)
VARIANTS = ("none", "jitter", "msaa", "dlaa", "dlaa0")
CAMERA_ONLY = "dlaacam"  # DLAA without object motion, only on request and with an older DLL
CAMERA_OPTION = "d3d9.dlaaObjectMotion"  # that DLL has it, those since 2027-01-01 do not
ALL_VARIANTS = (*VARIANTS, CAMERA_ONLY)
COMPARED = 16  # still frames in which the variants are compared: one period of DLAA's jitter


def load(name):
    spec = importlib.util.spec_from_file_location(name, HERE / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


# ----- files ------------------------------------------------------------------------------------

class Image:
    """A dump: width, height, VkFormat, bytes per texel, and the rows without gaps."""

    def __init__(self, width, height, kind, step, data):
        self.width, self.height, self.kind, self.step, self.data = width, height, kind, step, data


def read_img(path, header_only=False):
    path = Path(path)
    with path.open("rb") as stream:
        head = stream.read(24)
        if len(head) != 24 or head[:8] != MAGIC:
            raise ValueError(f"{path.name}: not a dump, the magic is missing")
        width, height, kind, step = struct.unpack("<4I", head[8:])
        size = width * height * step
        if BYTES.get(kind) != step:
            raise ValueError(f"{path.name}: format {kind} with {step} bytes per texel is not known")
        if path.stat().st_size != 24 + size or not size:
            raise ValueError(f"{path.name}: {path.stat().st_size} bytes instead of {24 + size}")
        return Image(width, height, kind, step, b"" if header_only else stream.read())


def write_img(path, width, height, kind, data):
    step = BYTES[kind]
    if len(data) != width * height * step:
        raise ValueError("size of the data")
    Path(path).write_bytes(MAGIC + struct.pack("<4I", width, height, kind, step) + bytes(data))


def write_png(path, width, height, rgb):
    pitch = width * 3
    raw = b"".join(b"\0" + rgb[y * pitch:(y + 1) * pitch] for y in range(height))

    def chunk(name, data):
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))

    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                           + chunk(b"IDAT", zlib.compress(raw, 3)) + chunk(b"IEND", b""))


def pick_channels(data, step, order):
    out = bytearray(len(data) // step * 3)
    for target, source in enumerate(order):
        out[target::3] = data[source::step]
    return bytes(out)


def read_picture(path):
    """Return width, height and the RGB bytes of a PNG file or a dump of color."""
    path = Path(path)
    if path.suffix == ".png":
        width, height, step, rows = load("compare_frames").read_png(path)
        data = b"".join(rows)
        if step not in (3, 4):
            raise ValueError(f"{path.name}: {step} channels")
        return width, height, data if step == 3 else pick_channels(data, 4, (0, 1, 2))
    image = read_img(path)
    if image.kind == RGB8:
        return image.width, image.height, image.data
    if image.kind not in RGBA + BGRA:
        raise ValueError(f"{path.name}: {FORMAT_NAMES[image.kind]} is not a color")
    order = (0, 1, 2) if image.kind in RGBA else (2, 1, 0)
    return image.width, image.height, pick_channels(image.data, 4, order)


def read_depth(path):
    """Return width, height and the depth of each pixel, 0 near and 1 far."""
    image = read_img(path)
    if image.kind == D24S8:
        scale = 1 / 0xFFFFFF
        return image.width, image.height, array("f", [(v & 0xFFFFFF) * scale for v in memoryview(image.data).cast("I")])
    if image.kind not in (D32F, D32FS8, R32F):
        raise ValueError(f"{Path(path).name}: {FORMAT_NAMES[image.kind]} is not a depth")
    return image.width, image.height, array("f", image.data)


def read_motion(path):
    """Return width, height and x, y, x, y, ... : previous position minus the current one, in pixels."""
    image = read_img(path)
    if image.kind != RG16F:
        raise ValueError(f"{Path(path).name}: {FORMAT_NAMES[image.kind]} is not motion")
    return image.width, image.height, array("f", struct.unpack(f"<{image.width * image.height * 2}e", image.data))


def read_frames(folder):
    """Return {frame: jitter, reset, matrices} of frames.txt. A repeated frame counts once, the last time."""
    found = {}
    path = Path(folder) / "frames.txt"
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        words = line.replace(",", " ").split()
        if not words or not words[0].isdigit():
            continue  # a heading
        if len(words) != 4 + 64:
            raise ValueError(f"frames.txt, line {number}: {len(words)} words instead of 68")
        numbers = [float(word) for word in words[4:]]
        names = ("world", "previous world", "sky", "previous sky")  # describeDlaaDump() in dlaa_dump.cxx
        found[int(words[0])] = {"jitter": (float(words[1]), float(words[2])), "reset": int(words[3], 0)} | {
            name: numbers[16 * i:16 * i + 16] for i, name in enumerate(names)}
    return found


def depth_mapping(matrix):
    """Return a and b of depth = a + b / distance, from the rows of a view-projection matrix."""
    if not matrix:
        return DEFAULT_MAPPING
    z, w = matrix[8:12], matrix[12:16]
    length = math.sumprod(w[:3], w[:3])
    if length < 1e-12:
        return DEFAULT_MAPPING
    a = math.sumprod(z[:3], w[:3]) / length
    b = z[3] - a * w[3]
    return (a, b) if 0.5 < a < 0.9 and b < 0 else DEFAULT_MAPPING


def numbers_of(text):
    """Parse "3,7-9" into a list."""
    found = []
    for part in text.split(","):
        first, _, last = part.partition("-")
        found += range(int(first), int(last or first) + 1)
    return found


def rectangle(text):
    found = tuple(int(word) for word in text.split(","))
    if len(found) != 4 or min(found) < 0 or not found[2] or not found[3]:
        raise argparse.ArgumentTypeError("x,y,width,height")
    return found


def work_folder(path):
    """Return the folder, made if needed. Only folders that git ignores are allowed."""
    path = Path(path).resolve()
    parts = path.relative_to(ROOT).parts if path.is_relative_to(ROOT) else ()
    if not parts or not parts[0].startswith("build-"):
        sys.exit("--work has to be in a build-* folder of the repository: pictures can show names")
    path.mkdir(parents=True, exist_ok=True)
    return path


# ----- planes -----------------------------------------------------------------------------------

def luma(rgb):
    return bytes([(77 * r + 150 * g + 29 * b) >> 8 for r, g, b in zip(rgb[0::3], rgb[1::3], rgb[2::3], strict=True)])


def differs(first, second, tolerance):
    """Return a plane with 1 where a channel of two RGB pictures differs by more than the tolerance."""
    if first == second:
        return bytes(len(first) // 3)
    table = bytes(int(v > tolerance) for v in range(256))
    delta = bytes(map(abs, map(sub, first, second))).translate(table)
    planes = [int.from_bytes(delta[i::3], "little") for i in range(3)]
    return (planes[0] | planes[1] | planes[2]).to_bytes(len(first) // 3, "little")


def join(planes):
    """Return 1 where any of the planes has 1."""
    total = 0
    for plane in planes:
        total |= int.from_bytes(plane, "little")
    return total.to_bytes(len(planes[0]), "little")


def invert(plane):
    return plane.translate(bytes([1]) + bytes(255))


def grow(plane, width):
    """Return the plane with the neighbors of each 1. Rows are joined at the border, which nobody will notice."""
    value = int.from_bytes(plane, "little")
    value |= value << 8 | value >> 8
    value |= value << 8 * width | value >> 8 * width
    return (value & (1 << 8 * len(plane)) - 1).to_bytes(len(plane), "little")


def outside(width, height, rectangles):
    """Return a plane with 0 in the rectangles and 1 elsewhere."""
    plane = bytearray(b"\1" * (width * height))
    for x, y, w, h in rectangles:
        w = min(w, width - x)
        for row in range(y, min(y + h, height)):
            if w > 0:
                plane[row * width + x:row * width + x + w] = bytes(w)
    return bytes(plane)


def geometry_edges(width, height, depth, limit):
    """Return a plane with 1 at silhouettes. On a flat surface depth is linear on the screen, so its bend is 0."""
    # Sky counts as very far, so its border is an edge and nothing within it is
    near = [limit - d if d < limit - 1e-6 else 1e-6 for d in depth]
    marks = bytearray(width * height)
    for step in (1, width):
        for i, (a, b, c) in enumerate(zip(near, near[step:], near[2 * step:], strict=False), step):
            if abs(a + c - b - b) > DEPTH_STEP * (b if b > 1e-5 else 1e-5) and (a > 1e-5 or b > 1e-5 or c > 1e-5):
                marks[i] = 1
    return bytes(marks)


def crop(width, height, rgb, rect, zoom=1):
    """Return width, height and pixels of a part, each pixel repeated."""
    x, y, w, h = rect
    x, y = min(max(x, 0), max(width - w, 0)), min(max(y, 0), max(height - h, 0))
    w, h = min(w, width), min(h, height)
    out = bytearray()
    for row in range(y, y + h):
        line = rgb[(row * width + x) * 3:(row * width + x + w) * 3]
        if zoom > 1:
            line = b"".join(line[i:i + 3] * zoom for i in range(0, len(line), 3))
        out += line * zoom
    return w * zoom, h * zoom, bytes(out)


def side_by_side(path, pictures):
    """Write pictures of the same size next to each other, with a white bar between them."""
    width, height = pictures[0][:2]
    bar = b"\xff" * 18
    rows = [bar.join(rgb[y * width * 3:(y + 1) * width * 3] for _, _, rgb in pictures) for y in range(height)]
    write_png(path, len(rows[0]) // 3, height, b"".join(rows))


def busiest(width, height, weights, count, size=TILE):
    """Return the tiles with the largest sum of a plane of bytes, not next to each other."""
    w, h = min(size[0], width), min(size[1], height)
    found = []
    for y in range(0, height - h + 1, h):
        sums = [0] * (width // w)
        for row in range(y, y + h):
            line = weights[row * width:(row + 1) * width]
            for i in range(len(sums)):
                sums[i] += sum(line[i * w:(i + 1) * w])
        found += [(value, (i * w, y, w, h)) for i, value in enumerate(sums) if value]
    chosen = []
    for _, rect in sorted(found, reverse=True):
        if all(abs(rect[0] - x) > w or abs(rect[1] - y) > h for x, y, _, _ in chosen):
            chosen.append(rect)
        if len(chosen) == count:
            break
    return chosen


# ----- edges ------------------------------------------------------------------------------------

def line_edges(line, mask, result):
    """Add the edges of one row or column. result: edges, hard ones, sum of the concentration."""
    for i, (a, d) in enumerate(zip(line, line[3:], strict=False)):
        total = d - a
        if -EDGE_CONTRAST <= total <= EDGE_CONTRAST or not mask[i + 1]:
            continue
        b, c = line[i + 1], line[i + 2]
        first, middle, last = b - a, c - b, d - c
        if total < 0:
            total, first, middle, last = -total, -first, -middle, -last
        if first < 0 or last < 0 or middle < first or middle <= last:
            continue  # not a single step, or centered somewhere else
        result[0] += 1
        result[1] += middle > HARD_SHARE * total
        result[2] += (first * first + middle * middle + last * last) / (total * total)


def edge_statistic(width, height, plane, mask=None):
    """Return for steps along x and along y: number of edges, share of hard ones, mean concentration.

    An edge is a change of more than 50 levels within three pixels, always in the same direction, with the
    largest part in the middle. It is hard if 90 % of it lies between two pixels. The concentration is the sum of
    the squared parts: 1 for a hard step, 1/2 for two equal ones, 2/3 on average for edges with perfect coverage.
    """
    mask = mask or b"\1" * len(plane)
    found = []
    for lines in (((plane[y * width:(y + 1) * width], mask[y * width:(y + 1) * width]) for y in range(height)),
                  ((plane[x::width], mask[x::width]) for x in range(width))):
        result = [0, 0, 0.0]
        for line, wanted in lines:
            line_edges(line, wanted, result)
        count = result[0]
        found.append((count, result[1] / count, result[2] / count) if count else (0, math.nan, math.nan))
    return found


def edges_of(task):
    path, mask = task
    width, height, rgb = read_picture(path)
    return edge_statistic(width, height, luma(rgb), Path(mask).read_bytes() if mask else None)


def mean_edges(rows):
    """Average the statistic of several frames, weighted with the number of edges."""
    found = []
    for axis in range(2):
        count = sum(row[axis][0] for row in rows)
        found.append((count // len(rows), *(sum(row[axis][0] * row[axis][i] for row in rows if row[axis][0]) / count
                                            if count else math.nan for i in (1, 2))))
    return found


# ----- reference --------------------------------------------------------------------------------

SCALE = 64  # the reference has 1/64 of a level


def to_linear(value):
    value /= 255
    return value / 12.92 if value <= 0.04045 else ((value + 0.055) / 1.055) ** 2.4


LINEAR = [round(to_linear(v) * 0xFFFF) for v in range(256)]


def add_pictures(paths):
    """Return width, height, number, and the sums of the values and of the linear light."""
    size, plain, linear = None, None, None
    for path in paths:
        width, height, rgb = read_picture(path)
        light = map(LINEAR.__getitem__, rgb)
        if size is None:
            size, plain, linear = (width, height), array("I", rgb and list(rgb)), array("I", light)
        elif size != (width, height):
            raise ValueError("pictures of different sizes")
        else:
            plain, linear = array("I", map(add, plain, rgb)), array("I", map(add, linear, light))
    return *size, len(paths), plain, linear


def average(paths, pool, parts=8):
    """Return width, height and two averages in steps of 1/64 level: of the values, and of the light.

    The pictures are averaged without moving them back by their jitter. Pixel p of a frame shows the scene at p - jitter,
    so the frames of a whole period are samples spread over the area of the pixel, and their mean is its coverage. Moving
    them back would need interpolation, which blurs the reference. What is left is the mean of the offsets (0.03 pixels).
    """
    groups = [paths[i::parts] for i in range(min(parts, len(paths)))]
    results = list(pool.map(add_pictures, groups))
    width, height = results[0][:2]
    if any(result[:2] != (width, height) for result in results):
        raise ValueError("pictures of different sizes")
    count = sum(result[2] for result in results)
    plain, linear = results[0][3:]
    for result in results[1:]:
        plain, linear = array("I", map(add, plain, result[3])), array("I", map(add, linear, result[4]))
    # Light back to 1/64 of a level through a table of 4,096 steps, finer near black
    steps = 4096

    def to_value(light):
        return 12.92 * light if light <= 0.0031308 else 1.055 * light ** (1 / 2.4) - 0.055

    table = [round(to_value((i / steps) ** 2) * 255 * SCALE) for i in range(steps + 1)]
    full = count * 0xFFFF
    root = math.sqrt
    factor = steps / root(full)
    return (width, height, array("H", [(SCALE * v + count // 2) // count for v in plain]),
            array("H", [table[int(root(v) * factor + 0.5)] for v in linear]))


def squares(rgb, reference, mask):
    """Return the sum of the squared differences in levels, and the number of values, where the mask has 1."""
    total = count = 0
    for channel in range(3):
        a = list(compress(rgb[channel::3], mask))
        r = list(compress(reference[channel::3], mask))
        total += SCALE * SCALE * math.sumprod(a, a) - 2 * SCALE * math.sumprod(a, r) + math.sumprod(r, r)
        count += len(a)
    return total / (SCALE * SCALE), count


def errors_of(task):
    """Return [(squares, count)] for each reference and mask."""
    path, references, masks = task
    width, height, rgb = read_picture(path)
    planes = [Path(mask).read_bytes() if mask else b"\1" * (width * height) for mask in masks]
    found = []
    for name in references:
        reference = array("H", Path(name).read_bytes())
        if len(reference) != len(rgb):
            raise ValueError("the reference has another size")
        found.append([squares(rgb, reference, plane) for plane in planes])
    return found


def rms(pairs):
    pairs = list(pairs)
    count = sum(pair[1] for pair in pairs)
    return math.sqrt(sum(pair[0] for pair in pairs) / count) if count else math.nan


# ----- shimmer ----------------------------------------------------------------------------------

def change_of(task):
    """Return squares, count, and the values that differ by more than 8 levels, between two pictures."""
    first, second, mask = task
    width, height, a = read_picture(first)
    size = read_picture(second)
    if size[:2] != (width, height):
        raise ValueError("pictures of different sizes")
    b = size[2]
    plane = Path(mask).read_bytes() if mask else b"\1" * (width * height)
    total = count = above = 0
    for channel in range(3):
        delta = list(compress(map(abs, map(sub, a[channel::3], b[channel::3])), plane))
        total += math.sumprod(delta, delta)
        count += len(delta)
        above += sum(1 for value in delta if value > 8)
    return total, count, above


def changed_pixels(task):
    first, second, tolerance = task
    return differs(read_picture(first)[2], read_picture(second)[2], tolerance)


def unlike(pool, first, others, tolerance):
    """Return 1 for each pixel that is not the same in the first picture and all others."""
    return join(list(pool.map(changed_pixels, [(first, other, tolerance) for other in others])))


# ----- warp -------------------------------------------------------------------------------------

WARP_CLASSES = ("not counted", "world, inside", "world, edges", "sky", "disoccluded", "outside")
SKIPPED, INSIDE, EDGE, SKY, HIDDEN, OUTSIDE = range(6)


def warp(width, height, previous, current, motion, depth, previous_depth, limit, shift=(0.0, 0.0), row_step=1, mask=None):
    """Move the previous picture with the vectors. Return the moved picture, the error and the class of each pixel."""
    moved, error, classes = bytearray(len(current)), bytearray(width * height), bytearray(width * height)
    edges = grow(geometry_edges(width, height, depth, limit), width)
    right, bottom = width - 1, height - 1
    shift_x, shift_y = shift
    for y in range(0, height, row_step):
        base = y * width
        for x in range(width):
            i = base + x
            if mask and not mask[i]:
                continue
            px, py = x + motion[2 * i] + shift_x, y + motion[2 * i + 1] + shift_y
            if not (0 <= px <= right and 0 <= py <= bottom):
                classes[i] = OUTSIDE  # also vectors that are not a number
                continue
            ix, iy = int(px), int(py)
            fx, fy = px - ix, py - iy
            p = iy * width + ix
            dx, dy = 1 if fx else 0, width if fy else 0
            here = depth[i]
            if here >= limit - 1e-6:
                classes[i] = SKY
            else:
                classes[i] = EDGE if edges[i] else INSIDE
            if previous_depth:
                nearest = min(previous_depth[p], previous_depth[p + dx], previous_depth[p + dy], previous_depth[p + dx + dy])
                # The distance is proportional to 1 / (limit - depth)
                if limit - nearest > (1 + OCCLUDED) * max(limit - here, 0) + 1e-5:
                    classes[i] = HIDDEN
            p *= 3
            i3 = 3 * i
            dx *= 3
            dy *= 3
            w3 = fx * fy
            w1, w2 = fx - w3, fy - w3
            w0 = 1 - fx - w2
            r = int(previous[p] * w0 + previous[p + dx] * w1 + previous[p + dy] * w2 + previous[p + dx + dy] * w3 + 0.5)
            p += 1
            g = int(previous[p] * w0 + previous[p + dx] * w1 + previous[p + dy] * w2 + previous[p + dx + dy] * w3 + 0.5)
            p += 1
            b = int(previous[p] * w0 + previous[p + dx] * w1 + previous[p + dy] * w2 + previous[p + dx + dy] * w3 + 0.5)
            moved[i3], moved[i3 + 1], moved[i3 + 2] = r, g, b
            error[i] = max(abs(r - current[i3]), abs(g - current[i3 + 1]), abs(b - current[i3 + 2]))
    return bytes(moved), bytes(error), bytes(classes)


def histogram_numbers(counts):
    total = sum(counts.values())
    if not total:
        return {"pixels": 0}
    found, reached = {"pixels": total}, 0
    limits = [("median", 0.5), ("90 %", 0.9), ("99 %", 0.99)]
    for value in sorted(counts):
        reached += counts[value]
        while limits and reached >= limits[0][1] * total:
            found[limits.pop(0)[0]] = value
    return found | {"> 8": sum(n for v, n in counts.items() if v > 8) / total,
                    "> 24": sum(n for v, n in counts.items() if v > 24) / total,
                    "rms": math.sqrt(sum(n * v * v for v, n in counts.items()) / total)}


def warp_pair(task):
    """Evaluate one pair of frames. Pictures given in the task replace the colors of the dump."""
    folder, frame, first, second, row_step, mask, crops = task
    folder = Path(folder)
    frames = read_frames(folder)
    info, before = frames.get(frame), frames.get(frame - 1)
    if info is None:
        raise ValueError(f"frame {frame} is not in frames.txt")
    limit = depth_mapping(info["world"])[0]
    width, height, motion = read_motion(folder / f"f{frame:06}_motion.img")
    depth = read_depth(folder / f"f{frame:06}_depth.img")[2]
    old = folder / f"f{frame - 1:06}_depth.img"
    previous_depth = read_depth(old)[2] if old.is_file() else None
    shift = (0.0, 0.0)
    if second is None:
        # Pixel p of a dumped color shows the scene at p - jitter, the output of DLAA shows it at p
        second = folder / f"f{frame:06}_color.img"
        first = folder / f"f{frame - 1:06}_output.img"
        shift = tuple(-v for v in info["jitter"])
        if not first.is_file():
            first = folder / f"f{frame - 1:06}_color.img"
            shift = tuple(a + b for a, b in zip(shift, before["jitter"] if before else (0.0, 0.0), strict=True))
    a, b = read_picture(first), read_picture(second)
    if a[:2] != (width, height) or b[:2] != (width, height):
        raise ValueError("pictures and vectors of different sizes")
    plane = Path(mask).read_bytes() if mask else None
    moved, error, classes = warp(width, height, a[2], b[2], motion, depth, previous_depth, limit, shift, row_step, plane)
    result = {"frame": frame, "reset": info["reset"], "previous depth": previous_depth is not None}
    seen = sum(1 for value in classes if value)
    for index, name in enumerate(WARP_CLASSES[1:], 1):
        chosen = classes.translate(bytes(int(v == index) for v in range(256)))
        result[name] = histogram_numbers(Counter(compress(error, chosen)))
        result[name]["share"] = result[name]["pixels"] / seen if seen else 0.0
    # Moving: wrong in the inside of a surface, not hidden before, and so are all neighbors; and what is wrong next to
    # that, edges included. Rows that were left out have no neighbors, so then only those to the left and right count.
    high = bytes(int(e > HIGH_ERROR and c in (INSIDE, EDGE)) for e, c in zip(error, classes, strict=True))
    value = int.from_bytes(high, "little")
    solid = value & int.from_bytes(classes.translate(bytes(int(v == INSIDE) for v in range(256))), "little")
    solid &= solid << 8 & solid >> 8
    if row_step == 1:
        solid &= solid << 8 * width & solid >> 8 * width
    for _ in range(3):
        solid |= (solid << 8 | solid >> 8 | solid << 8 * width | solid >> 8 * width) & value
    world = result["world, inside"]["pixels"] + result["world, edges"]["pixels"]
    result["moving"] = solid.bit_count() / world if world else 0.0
    speeds = [math.hypot(motion[2 * i], motion[2 * i + 1]) for i in range(0, width * height, 97) if depth[i] < limit]
    result["speed"] = statistics.median(speeds) if speeds else 0.0
    result["fastest"] = max(speeds, default=0.0)
    same = max(map(abs, map(sub, info["world"], info["previous world"])))
    result["still camera"] = same < 1e-6 * max(1.0, *map(abs, info["world"]))
    if crops:
        crops = Path(crops)
        shown = bytes(v for e in error for v in (min(255, 4 * e),) * 3)
        write_png(crops / f"warp_{frame:06}_error.png", width, height, shown)
        names = []
        for number, rect in enumerate(busiest(width, height, error, 4), 1):
            name = f"warp_{frame:06}_{number}.png"
            side_by_side(crops / name, [crop(width, height, p, rect, 2) for p in (moved, b[2], shown)])
            names.append((name, rect))
        result["crops"] = names
    return result


def warp_table(results):
    lines = ["| Frame | Part | Share | Median | 90 % | 99 % | > 8 | > 24 | RMS |", "| --- " * 9 + "|"]
    for row in results:
        for name in WARP_CLASSES[1:-1]:
            part = row[name]
            if part["pixels"]:
                lines.append(f"| {row['frame']} | {name} | {100 * part['share']:.2f} % | {part['median']} | {part['90 %']} | "
                             f"{part['99 %']} | {100 * part['> 8']:.2f} % | {100 * part['> 24']:.2f} % | {part['rms']:.2f} |")
        lines.append(f"| {row['frame']} | speed {row['speed']:.2f}, fastest {row['fastest']:.1f} pixels; moving objects about "
                     f"{100 * row['moving']:.2f} % of the world | {100 * row['outside']['share']:.2f} % outside | | | | | | |")
    return lines


OBJECT_MOTION = 0.05  # pixels; vectors of two dumps that differ by more belong to an object that moves


def objects_pair(task):
    """Compare the vectors of two dumps of a frame, with and without object motion, on the pixels where they differ.

    Both move the color of the frame before, so nothing of DLAA is in the numbers. What was hidden before is left out,
    by the vectors with object motion, and so are the same pixels for both.
    """
    folders, frame, crops = [Path(folder) for folder in task[:2]], task[2], task[3]
    frames = read_frames(folders[0])
    info, before = frames[frame], frames[frame - 1]
    limit = depth_mapping(info["world"])[0]
    names = [f"f{frame - 1:06}_color.img", f"f{frame:06}_color.img"]
    pictures_ = [read_picture(folders[0] / name)[2] for name in names]
    if any(read_picture(folders[1] / name)[2] != rgb for name, rgb in zip(names, pictures_, strict=True)):
        raise ValueError(f"frame {frame}: the two dumps do not show the same picture")
    depth = read_depth(folders[0] / f"f{frame:06}_depth.img")[2]
    previous_depth = read_depth(folders[0] / f"f{frame - 1:06}_depth.img")[2]
    vectors = [read_motion(folder / f"f{frame:06}_motion.img") for folder in folders]
    width, height = vectors[0][:2]
    vectors = [item[2] for item in vectors]
    apart = [math.hypot(vectors[0][i] - vectors[1][i], vectors[0][i + 1] - vectors[1][i + 1])
             for i in range(0, 2 * width * height, 2)]
    mask = bytes(int(value > OBJECT_MOTION) for value in apart)
    world = sum(1 for value in depth if value < limit)
    result = {"frame": frame, "reset": info["reset"], "share": sum(mask) / world if world else 0.0, "pixels": sum(mask)}
    if not result["pixels"]:
        return result
    shift = tuple(old - new for old, new in zip(before["jitter"], info["jitter"], strict=True))
    warped = [warp(width, height, *pictures_, motion, depth, previous_depth, limit, shift, 1, mask) for motion in vectors]
    seen = bytes(int(value in (INSIDE, EDGE)) for value in warped[0][2])
    result["compared"] = sum(seen)
    result["apart"] = statistics.median(compress(apart, mask))
    result["with"], result["without"] = (histogram_numbers(Counter(compress(item[1], seen))) for item in warped)
    if crops:
        rect = busiest(width, height, mask, 1, (240, 240))[0]
        outputs = [folder / f"f{frame:06}_output.img" for folder in folders]
        shown = [(width, height, item[0]) for item in reversed(warped)] + [(width, height, pictures_[1])]
        result["crops"] = [(f"objects_{frame:06}_vectors.png", rect)]
        side_by_side(Path(crops) / result["crops"][0][0], [crop(*item, rect, 2) for item in shown])
        if all(path.is_file() for path in outputs):
            result["crops"].append((f"objects_{frame:06}_picture.png", rect))
            shown = [read_picture(path) for path in reversed(outputs)] + [(width, height, pictures_[1])]
            side_by_side(Path(crops) / result["crops"][1][0], [crop(*item, rect, 3) for item in shown])
    return result


def objects_table(results):
    lines = ["| Frame | Share of the world | Vectors apart, median | Error without: median / RMS / > 24 | with |", "| --- " * 5 + "|"]
    for row in results:
        if not row.get("compared"):
            lines.append(f"| {row['frame']} | {100 * row['share']:.3f} % | | | |")
            continue
        columns = [f"{row[name]['median']} / {row[name]['rms']:.2f} / {percent(row[name]['> 24'])}" for name in ("without", "with")]
        lines.append(f"| {row['frame']} | {100 * row['share']:.3f} % | {row['apart']:.2f} px | {columns[0]} | {columns[1]} |")
    rows = [row for row in results if row.get("compared")]
    total = sum(row["compared"] for row in rows)
    if total:
        columns = []
        for name in ("without", "with"):
            square = sum(row[name]["rms"] ** 2 * row["compared"] for row in rows) / total
            high = sum(row[name]["> 24"] * row["compared"] for row in rows) / total
            columns.append(f"{math.sqrt(square):.2f} / {percent(high)}")
        lines.append(f"| all | {total} pixels | | {columns[0]} | {columns[1]} |")
    return lines


SMEAR_BAND = 12  # pixels around an object, where it leaves a trail


def moving_mask(folder, without, frame):
    """Return the pixels whose vector is another one with object motion, and the band around them."""
    width, height, first = read_motion(Path(folder) / f"f{frame:06}_motion.img")
    second = read_motion(Path(without) / f"f{frame:06}_motion.img")[2]
    mask = bytes(int(abs(first[i] - second[i]) + abs(first[i + 1] - second[i + 1]) > OBJECT_MOTION) for i in range(0, 2 * width * height, 2))
    wide = mask
    for _ in range(SMEAR_BAND):
        wide = grow(wide, width)
    return width, height, mask, bytes(map(sub, wide, mask))


def shifted(plane, width, dx, dy):
    """Return a plane whose pixel p has the value of the given one at p + (dx, dy), at most a pixel away."""
    ix, iy = math.floor(dx), math.floor(dy)
    fx, fy = dx - ix, dy - iy
    size = len(plane)
    parts = []
    for ox, oy, weight in ((ix, iy, (1 - fx) * (1 - fy)), (ix + 1, iy, fx * (1 - fy)), (ix, iy + 1, (1 - fx) * fy), (ix + 1, iy + 1, fx * fy)):
        offset = ox + oy * width
        moved = plane[offset:] + bytes(offset) if offset >= 0 else bytes(-offset) + plane[:size + offset]
        parts.append(moved.translate(bytes(256)) if not weight else moved)
        parts.append(weight)
    a, wa, b, wb, c, wc, d, wd = parts
    return array("f", [wa * p + wb * q + wc * r + wd * t for p, q, r, t in zip(a, b, c, d, strict=True)])


def smear_of(task):
    """Compare pictures of DLAA with what the game drew in the same frame, on moving objects and in the band around them.

    The input has one sample for each pixel, so single pixels differ in any case. The means of 5x5 pixels do not, unless the
    picture has something from other frames in it: that is "smear", RMS in levels. "Detail" is the sum of all differences
    between neighbors, as a part of that of the input: below 1 is a blur. The input is aliased, so 1 is not the best value.
    """
    folders, masks, frame = task
    width, height, mask, band = moving_mask(*masks, frame)
    first = Path(next(iter(folders.values())))
    real = luma(read_picture(first / f"f{frame:06}_color.img")[2])
    # Pixel p of the input shows the scene at p - jitter
    offset = [-value for value in read_frames(first)[frame]["jitter"]]
    found = {}
    for name, folder in folders.items():
        shown = luma(read_picture(Path(folder) / f"f{frame:06}_output.img")[2])
        moved = shifted(shown, width, *offset)
        found[name] = []
        for region in (mask, band):
            square = count = own = base = 0
            for i in compress(range(width * height), region):
                x, y = i % width, i // width
                if not (2 <= x < width - 2 and 2 <= y < height - 2):
                    continue
                total = 0
                for row in range(i - 2 * width - 2, i + 2 * width, width):
                    total += sum(moved[row:row + 5]) - sum(real[row:row + 5])
                square += (total / 25) ** 2
                own += abs(shown[i] - shown[i + 1]) + abs(shown[i] - shown[i + width])
                base += abs(real[i] - real[i + 1]) + abs(real[i] - real[i + width])
                count += 1
            found[name].append((square, count, own, base))
    return found


def smear_table(results):
    lines = ["| Variant | Objects: smear | Objects: detail | Around them: smear | detail |", "| --- " * 5 + "|"]
    for name in results[0]:
        columns = []
        for region in range(2):
            square, count, own, base = map(sum, zip(*(row[name][region] for row in results), strict=True))
            columns += [f"{math.sqrt(square / count):.2f}" if count else "-", f"{own / base:.3f}" if base else "-"]
        lines.append(f"| {name} | " + " | ".join(columns) + " |")
    return lines


# ----- cost -------------------------------------------------------------------------------------

def read_frame_log(path):
    """Return {frame from 0: numbers in ms} of a file of SWVK_FRAME_LOG. Its first line is the first Present."""
    rows, last = {}, None
    with Path(path).open(encoding="utf-8", newline="") as stream:
        first = None
        for row in csv.DictReader(stream, delimiter="\t"):
            if None in row.values() or None in row:
                continue  # the program ended within the line
            row = {key: int(value) for key, value in row.items()}
            first = row["frame"] if first is None else first
            wall, ns = row["wall_cycles"], row["end"] - row["begin"]
            if last and wall and ns > 0:
                rate = wall / ns * 1e6  # cycles in a millisecond
                rows[row["frame"] - first] = {
                    "frame": ns / 1e6, "game thread": row["cycles"] / rate,
                    "CS thread": max(0, row["cs_cycles"] - last["cs_cycles"]) / rate,
                    # Not the time of the GPU: only what it still has to do when the CS thread is done
                    "GPU after CS": max(0, row["completed"] - row["executed"]) / 1e6}
            last = row
    return rows


def read_gpu_log(path):
    """Return {frame: ms} of the layer in build-dlaa0-rel/gputime: time stamps around each submission."""
    lines = Path(path).read_text(encoding="ascii").splitlines()
    period, found, last = float(lines[0].split()[1]), Counter(), 0
    for line in lines[1:]:
        frame, start, end = map(int, line.split())
        found[frame] += max(0, end - max(start, last)) * period / 1e6
        last = max(last, end)
    return {frame: {"GPU": ms} for frame, ms in found.items()}


def quantile(values, part):
    values = sorted(values)
    return values[min(len(values) - 1, int(part * len(values)))]


def cost_table(first, second, where=None):
    """Compare two lists of runs. Each run is {frame: {name: ms}}. The median of the runs is taken for each frame."""
    lines = ["| ms per frame | A: mean / median / 99 % | B: mean / median / 99 % | B - A: mean, 5 / 50 / 95 % of the frames |",
             "| --- | --- | --- | --- |"]
    names = [name for run in first for row in list(run.values())[:1] for name in row]
    result = {}
    for name in dict.fromkeys(names):
        columns = []
        for runs in (first, second):
            runs = [run for run in runs if name in next(iter(run.values()), {})]
            shared = set.intersection(*(set(run) for run in runs)) if runs else set()
            columns.append({frame: statistics.median(run[frame][name] for run in runs) for frame in shared
                            if where is None or where[0] <= frame <= where[1]})
        a, b = columns
        both = sorted(a.keys() & b.keys())
        if not both:
            continue
        a, b = [a[frame] for frame in both], [b[frame] for frame in both]
        delta = [y - x for x, y in zip(a, b, strict=True)]
        result[name] = statistics.mean(delta)
        lines.append(f"| {name} | " + " | ".join(
            f"{statistics.mean(v):.3f} / {statistics.median(v):.3f} / {quantile(v, 0.99):.3f}" for v in (a, b))
            + f" | {statistics.mean(delta):+.3f}, " + " / ".join(f"{quantile(delta, q):+.3f}" for q in (0.05, 0.5, 0.95)) + " |")
    return lines, result


def ngx_lines(path):
    """Return what the log of our DLL says about NGX, without paths."""
    found = []
    for line in Path(path).read_text(encoding="utf-8", errors="replace").splitlines():
        text = line.partition(":")[2].strip()
        if text.startswith("DLAA: "):
            text = re.sub(r"[A-Za-z]:[\\/]\S.*?([\w.]+\.dll)", r"\1", text)
            found.append(text if not re.search(r"[A-Za-z]:[\\/]", text) else "DLAA: (a line with a path)")
    return found


def memory_table(runs, where):
    """Median and peak of the memory samples of measure_replay.py: video, shared, private bytes in MiB."""
    lines = ["| MiB, median / peak | Video | Shared | Private bytes |", "| --- | --- | --- | --- |"]
    measure = load("measure_replay")
    for name, paths in runs.items():
        rows = [row for path in paths for row in measure.read_marks(Path(path))[1]
                if where is None or where[0] <= row[0] <= where[1]]
        if rows:
            columns = [[row[i] / (1 << 20) for row in rows] for i in (1, 2, 4)]
            lines.append(f"| {name} | " + " | ".join(f"{statistics.median(c):.0f} / {max(c):.0f}" for c in columns) + " |")
    return lines


# ----- choice of the frames ---------------------------------------------------------------------

def read_dlaa_log(path):
    """Return the frames of SWVK_DLAA_LOG: number, whether the world is drawn, movement, turn in degrees, reset."""
    rows = []
    limit = csv.field_size_limit(1 << 30)
    try:
        with Path(path).open(encoding="utf-8", newline="") as stream:
            for row in csv.DictReader(stream, delimiter="\t", quoting=csv.QUOTE_NONE):
                if row.get("world_fx") is None or row.get("reset") is None:
                    continue  # the program ended within the line
                # The character screen has another field of view (fx 2.4 instead of 0.9), and depth of field
                world = row["state"] == "ready" and row["late"] == "0" and 0 < float(row["world_fx"] or 0) < 1.5
                rows.append((int(row["frame"]), world, float(row["move"]), float(row["turn"]), int(row["reset"])))
    finally:
        csv.field_size_limit(limit)
    return rows


def runs_of(rows, wanted):
    """Return (first, last) of all rows of neighbors that are wanted."""
    found, start, last = [], None, None
    for row in rows:
        good = wanted(row)
        if start is not None and (not good or row[0] != last + 1):
            found.append((start, last))
            start = None
        if good:
            start = row[0] if start is None else start
            last = row[0]
    return found + ([(start, last)] if start is not None else [])


def pick_still(rows, count, most=16):
    """Return the first frames of up to "most" stretches of "count" frames in which the camera does not move.

    The first of each run is among them. The last four frames of the capture are left out. DLAA needs no time before the
    stretch, since only its last 16 frames are compared. That the camera is still does not mean that the picture is:
    look_at() finds out.
    """
    runs = [(first, min(last, rows[-1][0] - 4) - count + 1)
            for first, last in runs_of(rows, lambda r: r[1] and not r[4] and r[2] < 1e-4 and r[3] < 1e-4)]
    runs = [(first, last) for first, last in runs if last >= first]
    places = [first for a, b in runs for first in range(a, b + 1)]
    if len(places) <= most:
        return places
    return sorted({places[round(i * (len(places) - 1) / (most - 1))] for i in range(most)} | {first for first, _ in runs})


def pick_pan(rows, count):
    """Return the middle of the longest pan of 0.15 to 5 degrees per frame. Those that hardly move are preferred."""
    for limit in (0.02, 0.5):
        found = [(b - a + 1, a) for a, b in runs_of(rows, lambda r: r[1] and not r[4] and 0.15 < r[3] < 5 and r[2] < limit)]
        size, first = max(found, default=(0, 0))
        if size >= count + 4:
            start = first + (size - count) // 2
            return list(range(start, start + count))
    return []


def look_at(task):
    """Return the share of a stretch that does not change without jitter, and the share that also reacts to jitter.

    The second one is what can be compared: edges and details of the scene. A loading screen and the interface have none,
    and an open window of the interface makes it smaller.
    """
    plain, shaken = task
    first = read_picture(plain[0])[2]
    moving = join([differs(first, read_picture(path)[2], STATIC_TOLERANCE) for path in plain[1:]])
    reacts = join([differs(first, read_picture(path)[2], STATIC_TOLERANCE) for path in shaken])
    useful = invert(join([moving, invert(reacts)]))
    return 1 - sum(moving) / len(moving), sum(useful) / len(useful)


# ----- evaluation of all variants ---------------------------------------------------------------

def percent(value):
    return "-" if math.isnan(value) else f"{100 * value:.1f} %"


def judge(numbers):
    """Return the verdict and its reasons from {name: value}. The limits are explained in docs/DLAA_HANDOFF.md."""
    checks = [
        ("error at edges of geometry, at most 0.80 of 4x", numbers["edge ratio"], 0.80),
        ("error of the whole scene, at most 0.90 of 4x", numbers["scene ratio"], 0.90),
        ("hard steps minus those of 4x, at most 0.01 (the larger of x and y)", numbers["hard steps"], 0.01),
        ("change from frame to frame on a still picture, RMS, at most 1.0 level more than 4x", numbers["flicker"], 1.0)]
    lines = [f"- {'yes' if value <= limit else 'NO '} {text}: {value:.3f}" for text, value, limit in checks]
    if all(value <= limit for _, value, limit in checks):
        return "DLAA clearly beats 4x", lines
    if numbers["edge ratio"] >= 1:
        return "DLAA does not beat 4x", lines
    return "not clear", lines


def pictures(folder, frames):
    return {frame: Path(folder) / f"{frame:06}.img" for frame in frames}


def still_part(pool, pics, plan, scratch, crops, rectangles, zones):
    """Evaluate the still frames. Return the lines of the report and the numbers for the verdict."""
    still, compared = plan["still"], plan["still"][-COMPARED:]
    variants = [name for name in ALL_VARIANTS if name in plan["variants"] and name != "jitter"]
    first = pics["none"][compared[0]]
    width, height, plain = read_picture(first)
    pixels = width * height

    # What changes without jitter is animation. What the jitter does not change is the interface, or flat.
    moving = unlike(pool, first, [pics["none"][f] for f in plan["none"] if f != compared[0]], STATIC_TOLERANCE)
    shaken = unlike(pool, first, [pics["jitter"][f] for f in still[::max(1, len(still) // 16)]], STATIC_TOLERANCE)
    if not any(shaken):
        raise SystemExit("the variants none and jitter are equal: the jitter does not work, or the DLL lacks its options")
    scene = invert(join([grow(moving, width), invert(grow(shaken, width)), invert(outside(width, height, zones))]))
    depth = scratch / "depth.img"
    shutil.copy2(plan["depth"], depth)
    size = read_depth(depth)
    if size[:2] != (width, height):
        raise SystemExit("the dump of the depth has another size than the pictures")
    frame = read_frames(Path(plan["depth"]).parent).get(plan["depth frame"], {})
    edges = grow(geometry_edges(width, height, size[2], depth_mapping(frame.get("world"))[0]), width)
    masks = {"whole scene": scene, "edges of geometry": invert(join([invert(scene), invert(edges)])),
             "inside of surfaces": invert(join([invert(scene), edges]))}
    files = []
    for number, plane in enumerate(masks.values()):
        files.append(scratch / f"mask{number}")
        files[-1].write_bytes(plane)
    lines = ["## Still camera", "",
             f"Frames {still[0]} to {still[-1]}. The reference is the average of {len(still)} positions. The variants are compared in the "
             f"last {len(compared)}.", "",
             f"- {100 * sum(moving) / pixels:.1f} % of the picture is animated without jitter, "
             f"{100 * (1 - sum(shaken) / pixels):.1f} % does not react to jitter (interface, flat).",
             f"- Compared: {100 * sum(scene) / pixels:.1f} % of the picture, {100 * sum(masks['edges of geometry']) / pixels:.1f} % at edges "
             "of geometry.", ""]
    if sum(scene) < 0.05 * pixels:
        lines += ["**Less than 5 % of the picture can be compared. These numbers mean little.**", ""]

    result = average([pics["jitter"][f] for f in still], pool)
    references = [scratch / "reference", scratch / "reference_light"]
    for path, plane in zip(references, result[2:], strict=True):
        path.write_bytes(plane.tobytes())
    shown = bytes([min(255, (v + SCALE // 2) // SCALE) for v in result[2]])
    write_img(scratch / "reference.img", width, height, RGB8, shown)

    lines += ["### Error against the reference, RMS in 1/255", "",
              "| Variant | " + " | ".join(f"{m}, {k}" for k in ("values", "light") for m in masks) + " |",
              "| --- " * (1 + 2 * len(masks)) + "|"]
    table = {}
    tasks = [(pics[name][f], references, files) for name in variants for f in compared]
    results = list(pool.map(errors_of, tasks))
    for index, name in enumerate(variants):
        rows = results[index * len(compared):(index + 1) * len(compared)]
        table[name] = [rms(row[k][m] for row in rows) for k in range(2) for m in range(len(masks))]
        lines.append(f"| {name} | " + " | ".join(f"{value:.2f}" for value in table[name]) + " |")
    half = [result2[2:] for result2 in (average([pics["jitter"][f] for f in part], pool)
                                         for part in (still[:len(still) // 2], still[len(still) // 2:]))]
    noise = squares_between(half[0][0], half[1][0], masks["edges of geometry"])
    lines += ["", "\"Values\" and \"light\" are two references: the average of the 8-bit values, and of linear light, as 4x does it. The verdict "
              "takes the smaller error of each variant.", "", f"Uncertainty of the reference, from its two halves, at edges of geometry: {noise / 2:.2f}.", ""]

    lines += ["### Steps at edges", "", "| Variant | Edges x / y | Hard steps x / y | Concentration x / y |", "| --- " * 4 + "|"]
    hard, sample = {}, compared[::5]
    names = [*variants, "reference"]
    tasks = [(pics[name][f], files[0]) for name in variants for f in sample] + [(scratch / "reference.img", files[0])]
    results = list(pool.map(edges_of, tasks))
    for index, name in enumerate(names):
        rows = mean_edges(results[index * len(sample):(index + 1) * len(sample)])
        hard[name] = [row[1] for row in rows]
        lines.append(f"| {name} | {rows[0][0]} / {rows[1][0]} | {percent(rows[0][1])} / {percent(rows[1][1])} | "
                     f"{rows[0][2]:.3f} / {rows[1][2]:.3f} |")

    lines += ["", "### Change from frame to frame", "", "| Variant | RMS, mean | RMS, largest | Values > 8 levels |", "| --- " * 4 + "|"]
    flicker = {}
    everything = [*variants, "jitter"]
    tasks = [(pics[name][a], pics[name][b], files[0]) for name in everything for a, b in pairwise(compared)]
    results = list(pool.map(change_of, tasks))
    step = len(compared) - 1
    for index, name in enumerate(everything):
        rows = results[index * step:(index + 1) * step]
        flicker[name] = rms(row[:2] for row in rows)
        lines.append(f"| {name} | {flicker[name]:.3f} | {max(rms([row[:2]]) for row in rows):.3f} | "
                     f"{100 * sum(row[2] for row in rows) / max(1, sum(row[1] for row in rows)):.4f} % |")
    lines += ["", "none and msaa hardly change here by the choice of the pixels: what is animated without jitter is left out.", ""]

    gray = luma(plain)
    energy = bytes(map(mul, map(abs, map(sub, gray, gray[1:] + gray[-1:])), scene))
    order = [*variants, "reference"]
    lines += ["### Crops", "", "Three times enlarged, from left to right: " + ", ".join(order) + ".", ""]
    sources = {name: read_picture(pics[name][compared[-1]]) for name in variants} | {"reference": (width, height, shown)}
    for number, rect in enumerate([*busiest(width, height, energy, 4), *rectangles], 1):
        name = f"still_{number}.png"
        side_by_side(crops / name, [crop(*sources[v], rect, 3) for v in order])
        lines.append(f"- `{name}`: {','.join(map(str, rect))}")
    lines.append("")
    numbers = {}
    if "msaa" in table:
        for name in ("dlaa", "dlaa0", CAMERA_ONLY):
            if name in table:
                # Each against the reference that is averaged as it averages itself, the closer one. At strong edges the two
                # references are further apart than 4 and 16 samples are, so with one of them the way of averaging would win.
                def ratio(column, name=name):
                    own, base = (min(table[key][column], table[key][column + len(masks)]) for key in (name, "msaa"))
                    return own / base if base else math.inf
                numbers[name] = {"edge ratio": ratio(1), "scene ratio": ratio(0),
                                 "hard steps": max(a - b for a, b in zip(hard[name], hard["msaa"], strict=True)),
                                 "flicker": flicker[name] - flicker["msaa"]}
    return lines, numbers


def squares_between(first, second, mask):
    """Return the RMS difference of two references in levels."""
    total = count = 0
    for channel in range(3):
        delta = list(compress(map(sub, first[channel::3], second[channel::3]), mask))
        total += math.sumprod(delta, delta)
        count += len(delta)
    return math.sqrt(total / count) / SCALE if count else math.nan


def pan_part(pool, pics, plan, dumps, scratch, crops, zones):
    pan = plan["pan"]
    variants = [name for name in ALL_VARIANTS if name in plan["variants"] and name != "jitter"]
    lines = ["## Moving camera", "", f"Frames {pan[0]} to {pan[-1]}.", "", "### Vectors",
             "", "The frame before (the output of DLAA) is moved with the vectors and compared with the color of the frame. "
             "\"Disoccluded\": something nearer was there before. \"Moving objects\": errors above 24 inside of surfaces, with "
             "wrong neighbors, that this does not explain.", ""]
    results = list(pool.map(warp_pair, [(dumps, f, None, None, 1, None, crops) for f in pan[1:]]))
    lines += warp_table(results) + [""]
    lines += [f"- `{name}`: moved, real, error x 4, at {','.join(map(str, rect))}" for name, rect in results[len(results) // 2]["crops"]]

    # The interface does not move with the camera
    width, height, _ = read_picture(pics["none"][pan[0]])
    changing = unlike(pool, pics["none"][pan[0]], [pics["none"][f] for f in pan[1:]], STATIC_TOLERANCE)
    mask = scratch / "mask_pan"
    mask.write_bytes(invert(join([invert(grow(changing, width)), invert(outside(width, height, zones))])))
    lines += ["", "### Stability in motion", "", "Finished pictures: each frame against the one before, moved with the same vectors for all "
              "variants. Lower is steadier, but a blurred picture is lower as well, so read it with the edges.", "",
              "| Variant | Inside, RMS | Inside, > 24 | Edges, RMS | Edges, > 24 | Hard steps x / y |", "| --- " * 6 + "|"]
    tasks = [(dumps, f, pics[name][f - 1], pics[name][f], 2, mask, None) for name in variants for f in pan[1:]]
    results = list(pool.map(warp_pair, tasks))
    steps = list(pool.map(edges_of, [(pics[name][pan[len(pan) // 2]], mask) for name in variants]))
    size = len(pan) - 1
    for index, name in enumerate(variants):
        rows = results[index * size:(index + 1) * size]
        columns = []
        for part in ("world, inside", "world, edges"):
            total = sum(row[part]["pixels"] for row in rows)
            values = [row[part] for row in rows if row[part]["pixels"]]
            columns += [f"{math.sqrt(sum(v['rms'] ** 2 * v['pixels'] for v in values) / max(1, total)):.2f}",
                        percent(sum(v["> 24"] * v["pixels"] for v in values) / max(1, total))]
        lines.append(f"| {name} | " + " | ".join(columns) + f" | {percent(steps[index][0][1])} / {percent(steps[index][1][1])} |")
    order = [name for name in ("none", "msaa", CAMERA_ONLY, "dlaa", "dlaa0") if name in variants]
    middle = pan[len(pan) // 2]
    sources = {name: read_picture(pics[name][middle]) for name in order}
    gray = luma(sources["none"][2])
    energy = bytes(map(mul, map(abs, map(sub, gray, gray[1:] + gray[-1:])), mask.read_bytes()))
    lines += ["", "Three times enlarged, from left to right: " + ", ".join(order) + ".", ""]
    for number, rect in enumerate(busiest(width, height, energy, 3), 1):
        name = f"pan_{number}.png"
        side_by_side(crops / name, [crop(*sources[v], rect, 3) for v in order])
        lines.append(f"- `{name}`: {','.join(map(str, rect))}")
    return [*lines, ""]


def objects_part(pool, plan, dumps, crops):
    """What the vectors of moving objects gain, if there are dumps without them."""
    frames = plan.get("objects", [])
    pairs = [(dumps, Path(plan["dumps without"]), f, crops) for f in frames if f - 1 in frames]
    if not pairs:
        return []
    results = list(pool.map(objects_pair, pairs))
    return ["## Moving objects", "", "Pixels whose vector is another one with object motion. The color of the frame before is moved with both kinds of "
            "vectors, and compared with the frame. What was hidden before is left out of both.", "", *objects_table(results), "",
            "Crops. Vectors: moved without, moved with, real. Picture: DLAA without, DLAA with, its input.", "",
            *[f"- `{name}`: {','.join(map(str, rect))}" for row in results for name, rect in row.get("crops", ())], ""]


def dump_part(pool, plan, dumps, scratch):
    """Before the interface and the color grading: DLAA's input and output against the average of its own inputs."""
    frames = [f for f in plan["dumped still"] if (dumps / f"f{f:06}_color.img").is_file()]
    if len(frames) < 2 or not (dumps / f"f{frames[-1]:06}_output.img").is_file():
        return []
    colors = [dumps / f"f{f:06}_color.img" for f in frames]
    result = average(colors, pool)
    path = scratch / "reference_dump"
    path.write_bytes(result[2].tobytes())
    # Leaves out what is animated: there is no variant without jitter here, so the mask of the pictures is used
    mask = scratch / "mask0"
    outputs = [dumps / f"f{f:06}_output.img" for f in frames]
    rows = list(pool.map(errors_of, [(p, [path], [mask]) for p in colors + outputs if p.is_file()]))
    split = len(colors)
    return ["## At the DLAA point", "", f"Dumps of {len(frames)} frames, without interface and color grading, against their own average. This is the "
            "measure of stage 3a: there it was 28.7 before and 5.5 after DLAA, on a harder pattern.", "",
            f"- Input of DLAA: {rms(row[0][0] for row in rows[:split]):.2f}",
            f"- Output of DLAA: {rms(row[0][0] for row in rows[split:]):.2f}", ""]


def evaluate(plan, work, jobs, rectangles=(), zones=()):
    """Write the report for pictures and dumps that are there. Return its lines and the verdict."""
    scratch, crops, dumps = work / "scratch", work / "crops", Path(plan["dumps"])
    for folder in (scratch, crops):
        shutil.rmtree(folder, ignore_errors=True)
        folder.mkdir(parents=True)
    pics = {name: pictures(work / "pictures" / name, frames) for name, frames in plan["pictures"].items()}
    lines, verdict = [], "not decided: the capture has no still camera"
    with ProcessPoolExecutor(max_workers=jobs) as pool:
        if plan["still"]:
            part, numbers = still_part(pool, pics, plan, scratch, crops, rectangles, zones)
            lines += part
            verdicts = []
            for name, values in numbers.items():
                verdict, reasons = judge(values)
                verdicts += [f"**{name}: {verdict}**", "", *reasons, ""]
            lines = ["## Verdict on the still camera", "", *verdicts] + lines
            verdict = judge(numbers["dlaa"])[0] if "dlaa" in numbers else "not decided"
            lines += dump_part(pool, plan, dumps, scratch)
        if plan["pan"]:
            lines += pan_part(pool, pics, plan, dumps, scratch, crops, zones)
        else:
            lines += ["## Moving camera", "", "The capture has no pan that is long enough.", ""]
        lines += objects_part(pool, plan, dumps, crops)
    shutil.rmtree(scratch, ignore_errors=True)
    return lines, verdict


# ----- the whole run ----------------------------------------------------------------------------

# Seconds of one replay without pictures, from runs with 32 to 64 pictures
REPLAY_SECONDS = {"swtor.AA.High": 30, "swtor.Korriban.Fight": 125, "swtor.Fleet": 75}
SNAPSHOT_SECONDS, EVALUATION_SECONDS = 0.3, 420


def configuration(name, options):
    if name == "msaa":
        return "; d3d9.dlaa = False"
    text = f'; d3d9.dlaa = True; swvk.ngxPath = "{Path(options["ngx"]).as_posix()}"; swvk.dlaaPreset = {options["preset"]}'
    # The runtime decides whether there is DLAA at all, so all variants get the path
    if name in ("none", "jitter"):
        phases = 0 if name == "none" else options["positions"]
        text += f"; d3d9.dlaaEvaluate = False; d3d9.dlaaJitterPhases = {phases}"
    if name == CAMERA_ONLY:
        return text + f"; {CAMERA_OPTION} = False"
    return text if name == "dlaa" else text + "; d3d9.dlaaLodBias = 0.0"


def camera_dll_of(options):
    """Return the DLL for the variant without object motion, or end with the reason why there is none."""
    if options.camera_dll is None:
        sys.exit(f"{CAMERA_ONLY} needs --camera-dll: a DLL from before 2027-01-01, later ones cannot turn object motion off")
    if options.preset == "default":
        # The DLLs choose different models for the same setting of the game
        sys.exit(f"{CAMERA_ONLY} needs --preset J, K, L or M, so that both DLLs use the same model")
    path = options.camera_dll.resolve()
    if not path.is_file() or CAMERA_OPTION.encode() not in path.read_bytes():
        sys.exit(f"--camera-dll is no DLL with the option {CAMERA_OPTION}")
    return path


def dump_folder(work, name):
    return work / (f"dumps_{name}" if name == CAMERA_ONLY else "dumps")


def step_replay(step):
    """Replay one variant. Everything that d3dretrace writes stays in replay_trace.py."""
    replay = load("replay_trace")
    work, trace = Path(step["work"]), Path(step["trace"])
    tools = replay.find_tools(step["apitrace"])
    if tools is None or not trace.is_file():
        sys.exit("no d3dretrace or no trace")
    folder = work / "replay"
    replay.prepare(tools, folder, Path(step["dll"]), False)
    calls = replay.frame_calls(tools, trace, work)
    if step["frames"] and max(step["frames"]) >= len(calls):
        sys.exit(f"{trace.name} has only the frames 0 to {len(calls) - 1}")
    environment = {"SWVK_CONFIG": replay.APPLICATION_FILTERS + step["config"], "SWVK_NO_DIALOGS": "1"}
    arguments = []
    target = work / "pictures" / step["name"]
    if step["frames"]:
        shutil.rmtree(target, ignore_errors=True)
        target.mkdir(parents=True)
        arguments = ["-s", target / "f", "--call-nos", "-S", ",".join(str(calls[f]) for f in step["frames"])]
    if step["dump"]:
        dumps = dump_folder(work, step["name"])
        shutil.rmtree(dumps, ignore_errors=True)
        dumps.mkdir()
        environment |= {"SWVK_DLAA_DUMP": str(dumps), "SWVK_DLAA_DUMP_FRAMES": ",".join(map(str, step["dump"]))}
    if step["log"]:
        environment["SWVK_DLAA_LOG"] = step["log"]
    code, output, seconds = replay.replay(folder, trace, arguments, environment)
    good = replay.report_run(step["name"], code, output)
    problems = replay.check_log(folder)
    if problems is None:
        sys.exit("our DLL wrote no log: it was not the one that was loaded")
    log = next(iter(folder.glob("*_d3d9.log")))
    said = ngx_lines(log)
    print(f"{step['name']}: {seconds:.0f} s, {len(problems)} errors and warnings in the log", flush=True)
    if step["name"].startswith("dlaa") and not any(line.startswith("DLAA: On") for line in said):
        sys.exit("DLAA did not start, so there is nothing to compare. The log says: " + ("; ".join(said) or "nothing"))
    if step["name"].startswith("dlaa") and any("DLAA" in line for line in problems):
        # After a failure the rest of the session has neither DLAA nor 4x
        sys.exit("DLAA reported a problem, so later frames may be without it: " + str(folder / "d3dretrace_d3d9.log"))
    if not good:
        sys.exit(f"{step['name']}: the replay failed")
    for frame in step["frames"]:
        picture = target / f"f{calls[frame]:010}.png"
        if not picture.is_file():
            sys.exit(f"no picture of frame {frame}")
        picture.rename(target / f"{frame:06}.png")
    (work / f"{step['name']}.facts.json").write_text(json.dumps(
        {"seconds": round(seconds), "problems": len(problems), "ngx": said}), encoding="utf-8")


def step_cost(step):
    """Measure msaa and dlaa in turn with measure_replay.py."""
    measure = load("measure_replay")
    measure.MODELS |= {"msaa": configuration("msaa", {}), "dlaa": step["config"]}
    extra = ["SWVK_FRAME_LOG={output}.frames"]
    if step["layer"]:
        extra += [f"VK_LAYER_PATH={step['layer']}", "VK_INSTANCE_LAYERS=VK_LAYER_SWVK_gputime", "GPUTIME_OUT={output}.gpu"]
    work = Path(step["work"]) / "cost"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    measure.run(argparse.Namespace(
        trace=Path(step["trace"]), work=work, dll=Path(step["dll"]), dxvk=None, marks="", apitrace=step["apitrace"],
        configs="msaa,dlaa", runs=step["runs"], warm_up=1, set="cost", stop=0, memory=20, sample=0, cold=False, no_cache=False,
        patience=5, env=extra, qos="high"))


def do_step(options):
    step = json.loads(options.file.read_text(encoding="utf-8"))
    (step_cost if step["kind"] == "cost" else step_replay)(step)
    options.file.with_suffix(".done").write_text(options.file.read_text(encoding="utf-8"), encoding="utf-8")
    return 0


def perform(step, work, lock):
    """Run a step in a process of its own, under the lock if there is one. Skip it if it was done before."""
    file = work / f"step_{step['name']}.json"
    text = json.dumps(step, indent=1)
    done = file.with_suffix(".done")
    if done.is_file() and done.read_text(encoding="utf-8") == text:
        print(f"{step['name']}: done before", flush=True)
        return
    done.unlink(missing_ok=True)
    file.write_text(text, encoding="utf-8")
    command = [sys.executable, "-I", str(HERE / "dlaa_evidence.py"), "step", str(file)]
    if lock:
        shell = shutil.which("sh") or shutil.which("sh", path=r"C:\Program Files\Git\usr\bin;C:\Program Files\Git\bin")
        if not shell:
            sys.exit("--lock needs the sh of Git")
        command = [shell, "build-diag/with_build_lock.sh", lock, *(part.replace("\\", "/") for part in command)]
    if subprocess.run(command, cwd=ROOT, check=False).returncode:
        sys.exit(f"{step['name']}: failed")


def decode(task):
    source, target = task
    width, height, rgb = read_picture(source)
    write_img(target, width, height, RGB8, rgb)


def estimate(stem, options):
    """Return the seconds of the replays, the evaluation and the measurement of the cost."""
    replay = REPLAY_SECONDS.get(stem, 120)
    pictures_ = 3 * (COMPARED + 6) + options.positions + 6 + COMPARED + 6
    count = 8 - bool(options.dlaa_log) - 2 * bool(options.still)
    pictures_ += 0 if options.still else 128
    return (count * replay + pictures_ * SNAPSHOT_SECONDS + 60, EVALUATION_SECONDS,
            2 * (options.cost_runs + 1) * (replay + 15) if options.cost_runs else 0)


def find_still(rows, options, common, work, settings):
    """Choose the stretch in which most of the scene stands still, from pictures with and without jitter."""
    count = options.positions
    places = pick_still(rows, count)
    if not places:
        return []
    # A flash or somebody who walks by may be over at the next picture, so there are four
    looks = {first: [first + i * (count - 1) // 3 for i in range(4)] for first in places}
    for name in ("none", "jitter"):
        perform(common | {"name": f"look_{name}", "config": configuration(name, settings), "dump": [], "log": "",
                          "frames": sorted({f for item in looks.values() for f in item})}, work, options.lock)
    with ProcessPoolExecutor(max_workers=options.jobs) as pool:
        found = list(pool.map(look_at, [[[work / "pictures" / f"look_{name}" / f"{f:06}.png" for f in item]
                                         for name in ("none", "jitter")] for item in looks.values()]))
    for first, (still, useful) in zip(places, found, strict=True):
        print(f"  frames {first}-{first + count - 1}: {100 * still:.1f} % of the picture stands still, {100 * useful:.2f} % of it can be compared")
    best = max(range(len(places)), key=lambda i: found[i][1])
    if found[best][1] < 0.005:
        print("  nothing to compare: less than 0.5 % in each of them")
        return []
    return list(range(places[best], places[best] + count))


def run(options):
    trace, dll, stem = options.trace.resolve(), options.dll.resolve(), options.trace.stem
    parts = estimate(stem, options)
    print(f"{stem}: about {sum(parts) / 60:.0f} minutes: replays {parts[0] / 60:.0f}, evaluation {parts[1] / 60:.0f}, cost "
          f"{parts[2] / 60:.0f}, without waiting for the lock or a quiet machine. About 6 GB in --work for the time of the run.", flush=True)
    if options.estimate:
        return 0
    if not trace.is_file() or not dll.is_file():
        sys.exit("no trace or no DLL")
    if not (options.ngx / "nvngx_dlss.dll").is_file():
        sys.exit("--ngx has no nvngx_dlss.dll")
    camera_dll = camera_dll_of(options) if CAMERA_ONLY in options.variants.split(",") else None
    work, start = work_folder(options.work), time.perf_counter()
    settings = {"ngx": str(options.ngx.resolve()), "preset": options.preset, "positions": options.positions}
    common = {"kind": "replay", "trace": str(trace), "dll": str(dll), "dll time": dll.stat().st_mtime_ns, "work": str(work),
              "apitrace": str(options.apitrace) if options.apitrace else os.environ.get("SWVK_APITRACE_BIN")}

    log = options.dlaa_log.resolve() if options.dlaa_log else work / "dlaa.tsv"
    if not options.dlaa_log:
        perform(common | {"name": "scout", "config": configuration("none", settings), "frames": [], "dump": [], "log": str(log)},
                work, options.lock)
    rows = read_dlaa_log(log)
    pan = numbers_of(options.pan) if options.pan else pick_pan(rows, 6)
    still = numbers_of(options.still) if options.still else find_still(rows, options, common, work, settings)
    if not still and not pan:
        sys.exit("the capture has neither a still camera nor a pan")
    print(f"still frames {still[0]}-{still[-1]}" if still else "no still frames", f"pan {pan[0]}-{pan[-1]}" if pan else "no pan",
          sep=", ", flush=True)
    variants = [name for name in ALL_VARIANTS if name in options.variants.split(",")]
    if still and not {"none", "jitter", "msaa", "dlaa"} <= {*variants}:
        sys.exit("--variants needs none, jitter, msaa and dlaa for the still camera")
    if options.objects and not {"dlaa", CAMERA_ONLY} <= {*variants}:
        sys.exit(f"--objects needs the variants dlaa and {CAMERA_ONLY}")
    objects = numbers_of(options.objects) if options.objects else []
    compared = still[-COMPARED:]
    # Enough of the frames before to find what is animated
    plain = sorted({*still[::8], *compared})
    frames = {name: compared + pan for name in variants} | {"none": plain + pan, "jitter": still}
    dumped = compared + pan
    for name in variants:
        other = {"dll": str(camera_dll), "dll time": camera_dll.stat().st_mtime_ns} if name == CAMERA_ONLY else {}
        perform(common | other | {"name": name, "config": configuration(name, settings), "frames": sorted(frames[name]),
                          "dump": {"dlaa": sorted({*dumped, *objects}), CAMERA_ONLY: objects}.get(name, []), "log": ""}, work, options.lock)
    if options.cost_runs:
        layer = options.gpu_layer.resolve() if options.gpu_layer and (options.gpu_layer / "gputime.dll").is_file() else None
        perform(common | {"kind": "cost", "name": "cost", "config": configuration("dlaa", settings), "runs": options.cost_runs,
                          "layer": str(layer) if layer else ""}, work, options.lock)

    with ProcessPoolExecutor(max_workers=options.jobs) as pool:
        tasks = [(work / "pictures" / name / f"{f:06}.png", work / "pictures" / name / f"{f:06}.img")
                 for name in variants for f in frames[name]]
        list(pool.map(decode, tasks))
    dumps = work / "dumps"
    plan = {"still": still, "pan": pan, "none": plain, "variants": variants, "pictures": frames, "dumps": str(dumps),
            "objects": objects, "dumps without": str(dump_folder(work, CAMERA_ONLY)),
            "dumped still": compared, "depth frame": compared[-1] if still else 0,
            "depth": str(dumps / f"f{compared[-1] if still else 0:06}_depth.img")}
    lines, verdict = evaluate(plan, work, options.jobs, options.rect, options.exclude)
    lines = [f"# DLAA against 4x: {stem}", "", f"Verdict: **{verdict}**.", "",
             f"Preset {options.preset}. DLL of {time.strftime('%Y-%m-%d %H:%M', time.localtime(dll.stat().st_mtime))}. "
             "Crops are in `crops`; they can show names, keep them here.", "", *lines]
    if options.cost_runs:
        lines += cost_part(work / "cost", stem, still or pan)
    lines += ["## Replays", ""]
    for name in variants:
        facts = json.loads((work / f"{name}.facts.json").read_text(encoding="utf-8"))
        lines.append(f"- {name}: {facts['seconds']} s, {facts['problems']} errors and warnings in the log")
        if name == "dlaa":
            lines += [f"  - {line}" for line in facts["ngx"]]
    report = work / "report.md"
    report.write_text("\n".join(lines) + "\n", encoding="utf-8")
    if not options.keep:
        for path in work.glob("pictures/*/*.img"):
            path.unlink()
    print(f"{verdict}. {report}, {(time.perf_counter() - start) / 60:.0f} minutes")
    return 0


def cost_part(folder, stem, frames):
    where = load("measure_replay").RANGES.get(stem, {}).get("world", ((frames[0], frames[-1]),))[0]
    out = folder / "out"
    labels = {"msaa": [], "dlaa": []}
    lines = ["## Cost, A: msaa, B: dlaa", "", f"Frames {where[0]} to {where[1]}.", ""]
    for line in (folder / "results.jsonl").read_text(encoding="utf-8").splitlines():
        item = json.loads(line)
        if item["set"] == "cost":
            labels[item["config"]].append(item["label"])
            if item["marks"]:
                lines.append(f"- {item['label']}, a condition was not met: {'; '.join(item['marks'])}")
    if not all(labels.values()):
        return [*lines, "No run of one of the two worked.", ""]
    logs = [[read_frame_log(out / f"{label}.frames") for label in names] for names in labels.values()]
    lines += ["", *cost_table(*logs, where)[0]]
    stamps = [[read_gpu_log(out / f"{label}.gpu") for label in names if (out / f"{label}.gpu").is_file()] for names in labels.values()]
    if all(stamps):
        lines += cost_table(*stamps, where)[0][2:]
    else:
        lines += ["", "**No time stamps of the GPU** (--gpu-layer). \"GPU after CS\" is only what is left when the CS thread is done."]
    lines += ["", *memory_table({name: [out / f"{label}.marks" for label in names] for name, names in labels.items()}, where), ""]
    log = out / f"{labels['dlaa'][-1]}.log"
    if log.is_file():
        lines += [f"- {line}" for line in ngx_lines(log)]
    return [*lines, ""]


# ----- commands ---------------------------------------------------------------------------------

def sources(items):
    """Parse name=folder[:color|:output] and return {name: {file name: path}}."""
    found = {}
    for item in items:
        name, _, folder = item.partition("=")
        head, _, kind = folder.rpartition(":")
        if kind not in ("color", "output"):
            head, kind = folder, "color"
        files = {path.stem.removesuffix(f"_{kind}"): path for path in Path(head).glob("*")
                 if path.suffix == ".png" or path.name.endswith(f"_{kind}.img") or re.fullmatch(r"\d+\.img", path.name)}
        if not files:
            sys.exit(f"{name}: no pictures")
        found[name] = files
    return found


def shared_names(found):
    names = sorted(set.intersection(*(set(files) for files in found.values())))
    if not names:
        sys.exit("no picture is in all folders")
    return names


def command_read(options):
    files = sorted(options.path.glob("*.img")) if options.path.is_dir() else [options.path]
    for path in files:
        image = read_img(path, header_only=True)
        print(f"{path.name}: {image.width}x{image.height} {FORMAT_NAMES[image.kind]}")
        if options.png:
            target = work_folder(options.png) / f"{path.stem}.png"
            if image.kind == RG16F:
                width, height, motion = read_motion(path)
                write_png(target, width, height, motion_colors(motion))
            elif image.kind in (D24S8, D32F, D32FS8, R32F):
                width, height, depth = read_depth(path)
                write_png(target, width, height, depth_colors(depth))
            else:
                write_png(target, *read_picture(path))
    folder = options.path if options.path.is_dir() else options.path.parent
    if (folder / "frames.txt").is_file():
        for frame, info in sorted(read_frames(folder).items()):
            a, b = depth_mapping(info["world"])
            print(f"frame {frame}: jitter {info['jitter'][0]:+.4f} {info['jitter'][1]:+.4f}, reset {info['reset']}, "
                  f"depth = {a:.5f} {b:+.5f} / distance")
    return 0


def motion_colors(motion):
    """Direction as hue, length as brightness: 32 pixels and more are full."""
    import colorsys  # noqa: PLC0415
    known, out = {}, bytearray()
    for x, y in zip(motion[0::2], motion[1::2], strict=True):
        key = (round(x * 4), round(y * 4)) if math.isfinite(x) and math.isfinite(y) else None
        if key not in known:
            known[key] = b"\xff\0\xff" if key is None else bytes(round(255 * v) for v in colorsys.hsv_to_rgb(
                math.atan2(key[1], key[0]) / math.tau % 1, 1, min(1, math.log2(1 + math.hypot(*key) / 4) / 5)))
        out += known[key]
    return bytes(out)


def depth_colors(depth):
    """Near is bright, logarithmic up to 1000 units. The sky is blue."""
    a, b = DEFAULT_MAPPING
    known, out = {}, bytearray()
    for value in depth:
        if value not in known:
            if value >= a:
                known[value] = b"\0\0\x60"
            else:
                level = 255 - round(255 * min(1, max(0, math.log(max(b / (value - a), 0.1) / 0.1) / math.log(1e4))))
                known[value] = bytes((level, level, level))
        out += known[value]
    return bytes(out)


def command_warp(options):
    work = work_folder(options.work) if options.work else None
    with ProcessPoolExecutor(max_workers=options.jobs) as pool:
        results = list(pool.map(warp_pair, [(options.folder, f, None, None, options.row_step, None, work)
                                            for f in numbers_of(options.frames)]))
    print("\n".join(warp_table(results)))
    if not options.still:
        return 0
    good = True
    for row in results:
        inside = row["world, inside"]
        fine = row["still camera"] and row["fastest"] < 0.01 and inside.get("median", 0) <= 1
        good = good and fine
        print(f"{row['frame']}: camera {'still' if row['still camera'] else 'MOVES'}, longest vector {row['fastest']:.4f}, "
              f"median error {inside.get('median', 0)}: {'ok' if fine else 'WRONG'}")
    return 0 if good else 1


def command_objects(options):
    work = work_folder(options.work) if options.work else None
    with ProcessPoolExecutor(max_workers=options.jobs) as pool:
        results = list(pool.map(objects_pair, [(options.folder, options.without, f, work) for f in numbers_of(options.frames)]))
    print("\n".join(objects_table(results)))
    for row in results:
        for name, rect in row.get("crops", ()):
            print(f"{name}: {','.join(map(str, rect))}")
    return 0


def command_smear(options):
    folders = dict(item.split("=", 1) for item in options.sources)
    with ProcessPoolExecutor(max_workers=options.jobs) as pool:
        results = list(pool.map(smear_of, [(folders, options.mask, f) for f in numbers_of(options.frames)]))
    print("\n".join(smear_table(results)))
    return 0


def command_edges(options):
    found = sources(options.sources)
    names = shared_names(found)
    work = work_folder(options.work) if options.work else None
    with ProcessPoolExecutor(max_workers=options.jobs) as pool:
        print("| Variant | Edges x / y | Hard steps x / y | Concentration x / y |\n" + "| --- " * 4 + "|")
        for name, files in found.items():
            rows = mean_edges(list(pool.map(edges_of, [(files[n], None) for n in names])))
            print(f"| {name} | {rows[0][0]} / {rows[1][0]} | {percent(rows[0][1])} / {percent(rows[1][1])} | "
                  f"{rows[0][2]:.3f} / {rows[1][2]:.3f} |", flush=True)
    if work:
        loaded = [read_picture(files[names[0]]) for files in found.values()]
        width, height, rgb = loaded[0]
        gray = luma(rgb)
        energy = bytes(map(abs, map(sub, gray, gray[1:] + gray[-1:])))
        for number, rect in enumerate([*busiest(width, height, energy, 4), *options.rect], 1):
            side_by_side(work / f"edges_{number}.png", [crop(*picture, rect, 3) for picture in loaded])
            print(f"edges_{number}.png: {', '.join(found)} at {','.join(map(str, rect))}")
    return 0


def command_reference(options):
    work = work_folder(options.work)
    jitter = next(iter(sources([f"jitter={options.jitter}"]).values()))
    found = sources(options.sources)
    with ProcessPoolExecutor(max_workers=options.jobs) as pool:
        result = average(list(jitter.values()), pool)
        paths = [work / "reference", work / "reference_light"]
        for path, plane in zip(paths, result[2:], strict=True):
            path.write_bytes(plane.tobytes())
        print(f"average of {len(jitter)} pictures\n| Variant | RMS, values | RMS, light |\n| --- | --- | --- |")
        for name, files in found.items():
            rows = list(pool.map(errors_of, [(path, paths, [None]) for path in files.values()]))
            print(f"| {name} | {rms(row[0][0] for row in rows):.2f} | {rms(row[1][0] for row in rows):.2f} |", flush=True)
    for path in paths:
        path.unlink()
    return 0


def command_shimmer(options):
    found = sources(options.sources)
    work = work_folder(options.work)
    mask = None
    with ProcessPoolExecutor(max_workers=options.jobs) as pool:
        if options.exclude or {"none", "jitter"} <= found.keys():
            first = next(iter(next(iter(found.values())).values()))
            width, height, _ = read_picture(first)
            plane = outside(width, height, options.exclude)
            if {"none", "jitter"} <= found.keys():
                names = shared_names({name: found[name] for name in ("none", "jitter")})
                base = found["none"][names[0]]
                shaken = unlike(pool, base, [found["jitter"][n] for n in names], STATIC_TOLERANCE)
                plane = invert(join([invert(plane), invert(grow(shaken, width))]))
            mask = work / "mask_shimmer"
            mask.write_bytes(plane)
            print(f"compared: {100 * sum(plane) / len(plane):.1f} % of the picture")
        print("| Variant | RMS, mean | RMS, largest | Values > 8 levels |\n" + "| --- " * 4 + "|")
        for name, files in found.items():
            rows = list(pool.map(change_of, [(a, b, mask) for a, b in pairwise(files[n] for n in sorted(files))]))
            if rows:
                print(f"| {name} | {rms(row[:2] for row in rows):.3f} | {max(rms([row[:2]]) for row in rows):.3f} | "
                      f"{100 * sum(row[2] for row in rows) / max(1, sum(row[1] for row in rows)):.4f} % |", flush=True)
    if mask:
        mask.unlink()
    return 0


def command_cost(options):
    where = tuple(map(int, options.range.split("-"))) if options.range else None

    def read(path):
        return read_gpu_log(path) if path.suffix == ".gpu" else read_frame_log(path)

    print("\n".join(cost_table([read(p) for p in options.a], [read(p) for p in options.b], where)[0]))
    if options.log:
        print("\n".join(ngx_lines(options.log)))
    if options.marks:
        print("\n".join(memory_table({path.stem: [path] for path in options.marks}, where)))
    return 0


def command_pick(options):
    rows = read_dlaa_log(options.file)
    pan = pick_pan(rows, options.pan_count)
    print("still camera, first frames:", ", ".join(map(str, pick_still(rows, options.count))) or "none")
    print(f"pan: {pan[0]}-{pan[-1]}" if pan else "pan: none")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    jobs = min(8, os.cpu_count() or 1)

    item = commands.add_parser("run")
    item.add_argument("--trace", type=Path, required=True)
    item.add_argument("--dll", type=Path, required=True)
    item.add_argument("--work", type=Path, required=True, help="in a build-* folder")
    item.add_argument("--apitrace", type=Path, help="the folder of d3dretrace.exe; SWVK_APITRACE_BIN if missing")
    item.add_argument("--ngx", type=Path, default=ROOT / "NVIDIADLSS" / "lib" / "Windows_x86_64" / "rel")
    item.add_argument("--preset", default="default")
    item.add_argument("--positions", type=int, default=64, help="positions of the jitter in the reference")
    item.add_argument("--dlaa-log", type=Path, help="a file of SWVK_DLAA_LOG for this capture; saves one replay")
    item.add_argument("--still", help="still frames, instead of the choice from the log")
    item.add_argument("--pan", help="frames of a pan, instead of the choice from the log")
    item.add_argument("--variants", default=",".join(VARIANTS), help=f"some of {', '.join(ALL_VARIANTS)}")
    item.add_argument("--camera-dll", type=Path, help=f"a DLL from before 2027-01-01, for the variant {CAMERA_ONLY}")
    item.add_argument("--objects", help=f"frames in which something moves; compares dlaa with {CAMERA_ONLY}, each frame with the one before")
    item.add_argument("--cost-runs", type=int, default=3, help="0 leaves the cost out")
    item.add_argument("--gpu-layer", type=Path, default=ROOT / "build-dlaa0-rel" / "gputime",
                      help="folder of the layer that writes time stamps")
    item.add_argument("--lock", help="label for build-diag/with_build_lock.sh")
    item.add_argument("--rect", type=rectangle, action="append", default=[], help="another crop: x,y,width,height")
    item.add_argument("--exclude", type=rectangle, action="append", default=[], help="not a part of the scene")
    item.add_argument("--jobs", type=int, default=jobs)
    item.add_argument("--keep", action="store_true", help="keep the unpacked pictures")
    item.add_argument("--estimate", action="store_true", help="only print the time")
    item.set_defaults(action=run)

    item = commands.add_parser("step", help="used by run")
    item.add_argument("file", type=Path)
    item.set_defaults(action=do_step)

    item = commands.add_parser("read")
    item.add_argument("path", type=Path)
    item.add_argument("--info", action="store_true", help="only the list, which is the default")
    item.add_argument("--png", type=Path)
    item.set_defaults(action=command_read)

    item = commands.add_parser("warp")
    item.add_argument("folder", type=Path)
    item.add_argument("--frames", required=True, help="each is compared with the one before")
    item.add_argument("--still", action="store_true", help="check that nothing moves")
    item.add_argument("--row-step", type=int, default=1, help="2 looks at every second row")
    item.add_argument("--work", type=Path, help="for the map and crops of the error")
    item.add_argument("--jobs", type=int, default=jobs)
    item.set_defaults(action=command_warp)

    item = commands.add_parser("objects")
    item.add_argument("folder", type=Path, help="dumps with object motion")
    item.add_argument("without", type=Path, help="dumps of the same frames without it")
    item.add_argument("--frames", required=True, help="each is compared with the one before")
    item.add_argument("--work", type=Path, help="for crops: without, with, and the real picture")
    item.add_argument("--jobs", type=int, default=jobs)
    item.set_defaults(action=command_objects)

    item = commands.add_parser("smear")
    item.add_argument("sources", nargs="+", metavar="NAME=FOLDER", help="dumps of the same frames")
    item.add_argument("--mask", nargs=2, required=True, metavar="FOLDER", help="dumps with and without object motion: they tell what moves")
    item.add_argument("--frames", required=True)
    item.add_argument("--jobs", type=int, default=jobs)
    item.set_defaults(action=command_smear)

    for name, action in (("edges", command_edges), ("reference", command_reference), ("shimmer", command_shimmer)):
        item = commands.add_parser(name)
        item.add_argument("sources", nargs="+", metavar="NAME=FOLDER[:output]")
        item.add_argument("--work", type=Path, required=name != "edges")
        item.add_argument("--jobs", type=int, default=jobs)
        item.set_defaults(action=action)
        if name == "edges":
            item.add_argument("--rect", type=rectangle, action="append", default=[])
        elif name == "reference":
            item.add_argument("--jitter", required=True, metavar="FOLDER", help="one period of a still camera")
        else:
            item.add_argument("--exclude", type=rectangle, action="append", default=[])

    item = commands.add_parser("cost")
    item.add_argument("--a", type=Path, nargs="+", required=True, help="files of SWVK_FRAME_LOG, or .gpu files")
    item.add_argument("--b", type=Path, nargs="+", required=True)
    item.add_argument("--range", help="first-last frame")
    item.add_argument("--log", type=Path, help="log of the DLL, for the start of NGX")
    item.add_argument("--marks", type=Path, nargs="+", help="files of measure_replay.py --memory")
    item.set_defaults(action=command_cost)

    item = commands.add_parser("pick")
    item.add_argument("file", type=Path)
    item.add_argument("--count", type=int, default=64)
    item.add_argument("--pan-count", type=int, default=6)
    item.set_defaults(action=command_pick)

    options = parser.parse_args()
    return options.action(options)


if __name__ == "__main__":
    sys.exit(main())
