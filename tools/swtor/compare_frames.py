#!/usr/bin/env python3
"""Compare the frames that two replays of a trace wrote, without showing them.

    python -I tools/swtor/compare_frames.py <folder A> <folder B> [--threshold 8]

Both folders hold the PNG files of "d3dretrace -s <folder>/f -S <calls>" for the same calls. For
each file name in both folders it prints how many pixels differ, how many differ by more than the
threshold in any channel, how many of those are surrounded by others (solid), the largest difference
and the box around the pixels above the threshold.
Frames of the game may show names of people: keep the folders outside of the repository.

A file takes some seconds, because the PNG filters are undone in Python.
"""

import argparse
import struct
import sys
import zlib
from pathlib import Path

CHANNELS = {0: 1, 2: 3, 4: 2, 6: 4}


def paeth_row(line, above, step):
    for i in range(step):
        line[i] = (line[i] + above[i]) & 0xFF
    for i in range(step, len(line)):
        left, up, corner = line[i - step], above[i], above[i - step]
        a, b, c = abs(up - corner), abs(left - corner), abs(left + up - 2 * corner)
        line[i] = (line[i] + (left if a <= b and a <= c else up if b <= c else corner)) & 0xFF


def read_png(path):
    """Return width, height, channels and the rows of an 8-bit PNG without interlacing."""
    raw = path.read_bytes()
    if raw[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path} is not a PNG file")
    pos, data, header = 8, [], None
    while pos < len(raw):
        size, kind = struct.unpack_from(">I4s", raw, pos)
        if kind == b"IHDR":
            header = struct.unpack_from(">IIBBBBB", raw, pos + 8)
        elif kind == b"IDAT":
            data.append(raw[pos + 8:pos + 8 + size])
        pos += 12 + size
    width, height, depth, color, _, _, interlace = header
    if depth != 8 or interlace or color not in CHANNELS:
        raise ValueError(f"{path}: only 8-bit PNG files without a palette are supported")
    step = CHANNELS[color]
    pitch = width * step
    pixels = zlib.decompress(b"".join(data))
    rows, above = [], bytearray(pitch)
    for y in range(height):
        start = y * (pitch + 1)
        kind, line = pixels[start], bytearray(pixels[start + 1:start + 1 + pitch])
        if kind == 1:
            for i in range(step, pitch):
                line[i] = (line[i] + line[i - step]) & 0xFF
        elif kind == 2:
            line = bytearray((a + b) & 0xFF for a, b in zip(line, above, strict=True))
        elif kind == 3:
            for i in range(pitch):
                left = line[i - step] if i >= step else 0
                line[i] = (line[i] + (left + above[i]) // 2) & 0xFF
        elif kind == 4:
            paeth_row(line, above, step)
        rows.append(line)
        above = line
    return width, height, step, rows


def measure(first, second, threshold):
    """Return how many pixels differ, how many by more than the threshold, the largest difference,
    the number of pixels and the box around those above the threshold, and how many of those are solid: all eight
    neighbors are above it as well. Edges with other anti-aliasing are not, a missing object is.
    Different sizes give a text."""
    width, height, step, rows_a = read_png(first)
    if (width, height, step) != (other := read_png(second))[:3]:
        return f"different sizes: {width}x{height}x{step} and {other[0]}x{other[1]}x{other[2]}"
    differing = above = largest = 0
    left, top, right, bottom = width, height, -1, -1
    marks = [0] * height  # one bit for each pixel above the threshold
    for y, (a, b) in enumerate(zip(rows_a, other[3], strict=True)):
        if a == b:
            continue
        for x in range(width):
            i = x * step
            if a[i:i + step] == b[i:i + step]:
                continue
            delta = max(abs(p - q) for p, q in zip(a[i:i + step], b[i:i + step], strict=True))
            differing += 1
            largest = max(largest, delta)
            if delta > threshold:
                above += 1
                marks[y] |= 1 << x
                left, right = min(left, x), max(right, x)
                top, bottom = min(top, y), max(bottom, y)
    inner = [m & (m << 1) & (m >> 1) for m in marks]
    solid = sum((a & b & c).bit_count() for a, b, c in zip(inner, inner[1:], inner[2:]))
    return differing, above, largest, width * height, (left, top, right, bottom), solid


def compare(first, second, threshold):
    result = measure(first, second, threshold)
    if isinstance(result, str):
        return result
    differing, above, largest, total, (left, top, right, bottom), solid = result
    box = f", box {left},{top} to {right},{bottom}" if above else ""
    return (f"{differing} of {total} pixels differ ({100 * differing / total:.3f} %), "
            f"{above} by more than {threshold} ({solid} solid), largest difference {largest}{box}")


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("first", type=Path)
    parser.add_argument("second", type=Path)
    parser.add_argument("--threshold", type=int, default=8)
    options = parser.parse_args()
    names = sorted({p.name for p in options.first.glob("*.png")}
                   & {p.name for p in options.second.glob("*.png")})
    if not names:
        sys.exit("no PNG files with the same name in both folders")
    for name in names:
        text = compare(options.first / name, options.second / name, options.threshold)
        print(f"{name}: {text}", flush=True)


if __name__ == "__main__":
    main()
