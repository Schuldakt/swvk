#!/usr/bin/env python3
"""Survey SWTOR's .dds textures from their headers and print the result as Markdown tables.

    python -I tools/swtor/survey_textures.py swtor_assets_dump --csv <textures.csv>
    python -I tools/swtor/survey_textures.py --from-csv <textures.csv>

The first form walks the folder and reads at most 148 bytes of each file: the 128-byte DDS header
and, where the FourCC is "DX10", the 20 bytes after it. No pixel data is read. The CSV gets one
line per file; the second form prints the tables again from it without touching the dump. Write
the CSV outside the repository: it lists 300,000 files of the game.

Definitions used in the tables:
    full chain      as many mip levels as D3DX creates: down to 1x1 (floor(log2(largest side)) + 1)
    partial         more than one level, but fewer than a full chain
    memory          what the levels in the file take in the format they are stored in. R8G8B8 has no
                    Vulkan format and counts as the 32-bit format it has to be expanded to.
    size check      file size against header size plus that of all levels, faces and slices
"""

import argparse
import csv
import os
import struct
import sys
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HEADER_SIZE = 128
DX10_HEADER_SIZE = 20
READERS = 16
TINY = ".tiny.dds"  # small copy of the texture of the same name

DDPF_ALPHAPIXELS, DDPF_ALPHA, DDPF_FOURCC = 0x1, 0x2, 0x4
DDPF_RGB, DDPF_LUMINANCE, DDPF_BUMPDUDV = 0x40, 0x20000, 0x80000
CAPS2_CUBEMAP, CAPS2_FACES, CAPS2_VOLUME = 0x200, 0xFC00, 0x200000
DX10_MISC_CUBE, DX10_DIMENSION_3D = 0x4, 4

# (bits, red, green, blue, alpha mask) -> D3D9 format
RGB_FORMATS = {
    (32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000): "A8R8G8B8",
    (32, 0xFF0000, 0xFF00, 0xFF, 0): "X8R8G8B8",
    (32, 0xFF, 0xFF00, 0xFF0000, 0xFF000000): "A8B8G8R8",
    (32, 0xFF, 0xFF00, 0xFF0000, 0): "X8B8G8R8",
    (32, 0xFFFF, 0xFFFF0000, 0, 0): "G16R16",
    (32, 0x3FF, 0xFFC00, 0x3FF00000, 0xC0000000): "A2B10G10R10",
    (32, 0x3FF00000, 0xFFC00, 0x3FF, 0xC0000000): "A2R10G10B10",
    (24, 0xFF0000, 0xFF00, 0xFF, 0): "R8G8B8",
    (16, 0xF800, 0x7E0, 0x1F, 0): "R5G6B5",
    (16, 0x7C00, 0x3E0, 0x1F, 0x8000): "A1R5G5B5",
    (16, 0x7C00, 0x3E0, 0x1F, 0): "X1R5G5B5",
    (16, 0xF00, 0xF0, 0xF, 0xF000): "A4R4G4B4",
    (16, 0xF00, 0xF0, 0xF, 0): "X4R4G4B4",
    (8, 0xE0, 0x1C, 0x3, 0): "R3G3B2",
}
LUMINANCE_FORMATS = {(8, 0xFF, 0): "L8", (16, 0xFFFF, 0): "L16", (16, 0xFF, 0xFF00): "A8L8", (8, 0xF, 0xF0): "A4L4"}
BUMP_FORMATS = {(16, 0): "V8U8", (32, 0xFF000000): "Q8W8V8U8", (32, 0): "V16U16"}
FOURCC_FORMATS = {
    b"DXT1": "DXT1", b"DXT2": "DXT2", b"DXT3": "DXT3", b"DXT4": "DXT4", b"DXT5": "DXT5",
    b"ATI1": "ATI1", b"BC4U": "ATI1", b"ATI2": "ATI2", b"BC5U": "ATI2",
}
# D3DFORMAT values stored as a number in the FourCC field
NUMERIC_FORMATS = {
    36: "A16B16G16R16", 110: "Q16W16V16U16", 111: "R16F", 112: "G16R16F", 113: "A16B16G16R16F",
    114: "R32F", 115: "G32R32F", 116: "A32B32G32R32F",
}
DXGI_FORMATS = {
    2: "A32B32G32R32F", 10: "A16B16G16R16F", 28: "A8B8G8R8", 29: "A8B8G8R8", 71: "DXT1", 72: "DXT1", 74: "DXT3",
    75: "DXT3", 77: "DXT5", 78: "DXT5", 80: "ATI1", 83: "ATI2", 87: "A8R8G8B8", 88: "X8R8G8B8", 91: "A8R8G8B8",
    98: "BC7", 99: "BC7",  # not a D3D9 format
}
BLOCK_BYTES = {"DXT1": 8, "DXT2": 16, "DXT3": 16, "DXT4": 16, "DXT5": 16, "ATI1": 8, "ATI2": 16, "BC7": 16}
PIXEL_BITS = {
    **{name: key[0] for key, name in RGB_FORMATS.items()},
    **{name: key[0] for key, name in LUMINANCE_FORMATS.items()},
    **{name: key[0] for key, name in BUMP_FORMATS.items()},
    "A8": 8, "A16B16G16R16": 64, "Q16W16V16U16": 64, "R16F": 16, "G16R16F": 32, "A16B16G16R16F": 64, "R32F": 32,
    "G32R32F": 64, "A32B32G32R32F": 128,
}
EXPANDED_BITS = {"R8G8B8": 32}

SIZE_LIMITS = (64, 256, 1024)
SIZE_LABELS = ("up to 64", "65 to 256", "257 to 1024", "over 1024")

COLUMNS = ["path", "size", "format", "width", "height", "depth", "mips", "faces", "volume", "dx10", "implied", "problem"]


def format_name(header, extension):
    flags, fourcc, bits, red, green, blue, alpha = struct.unpack_from("<I4s5I", header, 80)
    if flags & DDPF_FOURCC:
        if fourcc == b"DX10":
            code = struct.unpack_from("<I", extension)[0] if len(extension) == DX10_HEADER_SIZE else 0
            return DXGI_FORMATS.get(code, f"DXGI {code}")
        code = struct.unpack("<I", fourcc)[0]
        return FOURCC_FORMATS.get(fourcc) or NUMERIC_FORMATS.get(code) or f"FourCC {fourcc!r}"
    alpha = alpha if flags & (DDPF_ALPHAPIXELS | DDPF_ALPHA) else 0
    if flags & DDPF_RGB:
        name = RGB_FORMATS.get((bits, red, green, blue, alpha))
    elif flags & DDPF_LUMINANCE:
        name = LUMINANCE_FORMATS.get((bits, red, alpha))
    elif flags & DDPF_BUMPDUDV:
        name = BUMP_FORMATS.get((bits, alpha))
    else:
        name = "A8" if flags & DDPF_ALPHA and bits == 8 else None
    return name or f"flags {flags:#x}, {bits} bits, {red:#x}/{green:#x}/{blue:#x}/{alpha:#x}"


def level_bytes(name, width, height, depth, bits=None):
    if name in BLOCK_BYTES:
        return ((width + 3) // 4) * ((height + 3) // 4) * depth * BLOCK_BYTES[name]
    return (width * (bits or PIXEL_BITS[name]) + 7) // 8 * height * depth


def payload_bytes(row, bits=None):
    """Size of all levels, faces and slices; 0 for a format whose size is not known."""
    if row["format"] not in BLOCK_BYTES and row["format"] not in PIXEL_BITS:
        return 0
    return row["faces"] * sum(
        level_bytes(row["format"], max(row["width"] >> i, 1), max(row["height"] >> i, 1), max(row["depth"] >> i, 1), bits)
        for i in range(row["mips"]))


def read_texture(entry):
    path, relative, size = entry
    row = dict.fromkeys(COLUMNS, 0) | {"path": relative, "size": size, "format": "none", "problem": ""}
    with open(path, "rb", buffering=0) as file:
        data = file.read(HEADER_SIZE + DX10_HEADER_SIZE)
    if len(data) < HEADER_SIZE or data[:4] != b"DDS " or struct.unpack_from("<I", data, 4)[0] != 124:
        return row | {"problem": "empty" if not data else "not a DDS file"}
    height, width, _, depth, mips = struct.unpack_from("<5I", data, 12)
    caps2 = struct.unpack_from("<I", data, 112)[0]
    dx10 = data[84:88] == b"DX10"
    extension = data[HEADER_SIZE:] if dx10 else b""
    volume, faces = bool(caps2 & CAPS2_VOLUME), (caps2 & CAPS2_FACES).bit_count() if caps2 & CAPS2_CUBEMAP else 1
    if len(extension) == DX10_HEADER_SIZE:
        _, dimension, misc, array_size, _ = struct.unpack("<5I", extension)
        volume = volume or dimension == DX10_DIMENSION_3D
        faces = max(array_size, 1) * (6 if misc & DX10_MISC_CUBE else 1)
    if not width or not height or not 0 <= mips <= max(width, height, depth).bit_length():
        return row | {"problem": "invalid header"}
    row |= {
        "format": format_name(data, extension), "width": width, "height": height, "depth": max(depth, 1) if volume else 1,
        "mips": max(mips, 1), "faces": faces, "volume": int(volume), "dx10": int(dx10),
    }
    payload = payload_bytes(row)
    if not payload:
        return row | {"problem": "unknown format"}
    row["implied"] = HEADER_SIZE + (DX10_HEADER_SIZE if dx10 else 0) + payload
    if size != row["implied"]:
        row["problem"] = "truncated" if size < row["implied"] else "oversized"
    return row


def find_textures(root):
    pending = [root]
    while pending:
        with os.scandir(pending.pop()) as entries:
            for entry in entries:
                if entry.is_dir(follow_symlinks=False) and not entry.is_junction():
                    pending.append(entry.path)
                elif entry.name.lower().endswith(".dds") and entry.is_file(follow_symlinks=False):
                    yield entry.path, os.path.relpath(entry.path, root).replace("\\", "/"), entry.stat().st_size


def largest(row):
    return max(row["width"], row["height"], row["depth"])


def full_chain(row):
    return largest(row).bit_length()


def is_power_of_two(value):
    return value & (value - 1) == 0


def mip_class(row):
    if row["mips"] == 1:
        return "none" if largest(row) > 1 else "full"
    return "full" if row["mips"] >= full_chain(row) else "partial"


def size_class(row):
    side = largest(row)
    lower = 1 << (side.bit_length() - 1)
    return f"{lower}" if lower == side else f"{lower + 1}-{2 * lower - 1}"


def shape(row):
    return "volume" if row["volume"] else "cube" if row["faces"] >= 6 else "2D"


def use(row):
    parts = row["path"].split("/")
    return {"art": "scene", "world": "maps"}.get(parts[1] if len(parts) > 1 else "", "interface")


def is_tiny(row):
    return row["path"].lower().endswith(TINY)


def suffix(row):
    stem = row["path"].rsplit("/", 1)[-1][:-4].lower().removesuffix(".tiny")
    head, underscore, tail = stem.rpartition("_")
    return f"_{tail}" if underscore and head and len(tail) <= 2 and tail.isalpha() else "(none)"


def ratio(tiny, main):
    return f"{largest(main) / largest(tiny):g}" if main else "no such texture"


def directory(row):
    return "/".join(row["path"].split("/")[:-1][:3])


def memory(row):
    return payload_bytes(row, EXPANDED_BITS.get(row["format"]))


def mib(value):
    return f"{value / 2**20:,.1f}"


def table(title, header, rows):
    print(f"\n### {title}\n\n| {' | '.join(header)} |\n| {' | '.join('---' for _ in header)} |")
    for row in rows:
        print(f"| {' | '.join(f'{cell:,}' if isinstance(cell, int) else str(cell) for cell in row)} |")


def grouped(rows, key):
    groups = defaultdict(list)
    for row in rows:
        groups[key(row)].append(row)
    return groups


def grouped_pairs(pairs):
    groups = defaultdict(list)
    for tiny, main in pairs:
        groups[ratio(tiny, main)].append(tiny)
    return groups


def by_count(groups):
    return sorted(groups.items(), key=lambda item: (-len(item[1]), item[0]))


def mips_split(rows):
    counts = Counter(map(mip_class, rows))
    return [counts["full"], counts["partial"], counts["none"]]


def formats_of(rows, limit=5):
    counts = Counter(row["format"] for row in rows).most_common()
    text = ", ".join(f"{name} {count:,}" for name, count in counts[:limit])
    return text + (f", {len(counts) - limit} more" if len(counts) > limit else "")


def report(rows):
    valid = [row for row in rows if row["width"] and row["height"]]
    print(f"{len(rows):,} files, {sum(row['size'] for row in rows):,} bytes; {len(valid):,} with a valid header")
    table("Formats", ["Format", "Files", "Share", "File MiB", "Memory MiB", "Full mips", "Partial", "None"],
          [[name, len(group), f"{100 * len(group) / len(rows):.2f} %", mib(sum(r["size"] for r in group)),
            mib(sum(map(memory, group))), *mips_split(group)] for name, group in by_count(grouped(valid, lambda r: r["format"]))])
    table("Largest side", ["Pixels", "Files", "File MiB", "Full mips", "Partial", "None"],
          [[size_class(group[0]), len(group), mib(sum(r["size"] for r in group)), *mips_split(group)] for _, group in
           sorted(grouped(valid, lambda r: (largest(r).bit_length(), not is_power_of_two(largest(r)))).items())])
    table("Mip chains by use, format and largest side", ["Use", "Format", "Largest side", "Files", "Full mips", "Partial", "None"],
          [[*key[:2], SIZE_LABELS[key[2]], len(group), *mips_split(group)] for key, group in
           sorted(grouped(valid, lambda r: (use(r), r["format"], sum(largest(r) > limit for limit in SIZE_LIMITS))).items())])
    table("Dimensions", ["Kind", "Files", "File MiB", "Formats"],
          [[name, len(group), mib(sum(r["size"] for r in group)), formats_of(group)] for name, group in (
              ("both sides a power of two", [r for r in valid if is_power_of_two(r["width"]) and is_power_of_two(r["height"])]),
              ("not a power of two", [r for r in valid if not (is_power_of_two(r["width"]) and is_power_of_two(r["height"]))]),
              ("not a power of two, with mips", [r for r in valid if r["mips"] > 1
                                                  and not (is_power_of_two(r["width"]) and is_power_of_two(r["height"]))]),
              ("not square", [r for r in valid if r["width"] != r["height"]]),
              ("block-compressed, side not a multiple of 4", [r for r in valid if r["format"] in BLOCK_BYTES
                                                              and (r["width"] % 4 or r["height"] % 4)]))])
    partial = [r for r in valid if mip_class(r) == "partial"]
    table("Partial chains by largest side of the last level", ["Last level", "Files", "Formats"],
          [[size, len(group), formats_of(group)] for size, group in
           sorted(grouped(partial, lambda r: max(largest(r) >> (r["mips"] - 1), 1)).items())])
    table("Shapes", ["Shape", "Format", "Size", "Mips", "Files"],
          [[*key, len(group)] for key, group in by_count(grouped(
              [r for r in valid if shape(r) != "2D"],
              lambda r: (shape(r), r["format"], f"{r['width']}x{r['height']}" + (f"x{r['depth']}" if r["volume"] else ""),
                         r["mips"])))][:40])
    by_path = {row["path"].lower(): row for row in valid}
    pairs = [(row, by_path.get(row["path"].lower().removesuffix(TINY) + ".dds")) for row in valid if is_tiny(row)]
    table("Small copies (`.tiny.dds`)", ["Side of the texture / side of its copy", "Pairs", "Formats of the copy"],
          [[name, len(group), formats_of(group)] for name, group in by_count(grouped_pairs(pairs))])
    table("Name suffixes (`.tiny` removed)", ["Suffix", "Files", "File MiB", "Full mips", "Partial", "None", "Formats"],
          [[name, len(group), mib(sum(r["size"] for r in group)), *mips_split(group), formats_of(group)]
           for name, group in by_count(grouped(valid, suffix))[:25]])
    table("Directories", ["Directory", "Files", "File MiB", "Full mips", "Partial", "None", "Formats"],
          [[name, len(group), mib(sum(r["size"] for r in group)), *mips_split(group), formats_of(group, 4)]
           for name, group in by_count(grouped(valid, directory))[:45]])
    table("Largest files", ["File", "Format", "Size", "Mips", "MiB"],
          [[f"`{r['path']}`", r["format"], f"{r['width']}x{r['height']}x{r['depth']}x{r['faces']}", r["mips"], mib(r["size"])]
           for r in sorted(valid, key=lambda r: -r["size"])[:20]])
    table("Size check", ["Result", "Files", "Formats", "Example"],
          [[name or "exact", len(group), formats_of(group), f"`{group[0]['path']}` ({group[0]['size']:,} bytes, header implies "
            f"{group[0]['implied']:,})" if name else ""] for name, group in by_count(grouped(rows, lambda r: r["problem"]))])


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("root", type=Path, nargs="?", help="folder to survey, e.g. swtor_assets_dump")
    parser.add_argument("--csv", type=Path, help="write one line per texture to this file")
    parser.add_argument("--from-csv", type=Path, help="print the tables from such a file instead of reading textures")
    args = parser.parse_args()
    if (args.root is None) == (args.from_csv is None):
        parser.error("give either a folder or --from-csv")

    if args.from_csv:
        with args.from_csv.open(newline="", encoding="utf-8") as file:
            rows = [{key: value if key in ("path", "format", "problem") else int(value) for key, value in row.items()}
                    for row in csv.DictReader(file)]
    else:
        if not args.root.is_dir():
            sys.exit(f"error: {args.root} is not a folder")
        with ThreadPoolExecutor(READERS) as pool:
            rows = sorted(pool.map(read_texture, find_textures(str(args.root))), key=lambda row: row["path"])
        if args.csv:
            with args.csv.open("w", newline="", encoding="utf-8") as file:
                writer = csv.DictWriter(file, COLUMNS)
                writer.writeheader()
                writer.writerows(rows)
    sys.stdout.reconfigure(encoding="utf-8")
    report(rows)
    return 0


if __name__ == "__main__":
    sys.exit(main())
