#!/usr/bin/env python3
"""Extract SWTOR's precompiled D3D9 shaders from retailclient/shaders/shaders.bin.

    python tools/swtor/extract_shaders.py <shaders.bin> -o <output dir> [--no-effects] [--no-disassembly]

Container layout (little endian, version 5):

    u32 version
    u32 count
    count * 192-byte record:
        u32  size       size of the effect in bytes
        u32  zero
        char material[75]   zero padded, e.g. "minspec_AtlasBody"
        char variant[101]   zero padded, material plus "#feature" suffixes
        u32  flags      1 firstPass, 2 emissive, 4 envmap, 8 (unnamed), 16 usesFur
        u32  build      0x28800 in every record seen so far
    the effects, back to back, in record order

Each effect is a compiled D3DX9 effect (tag 0xFEFF0901, what fxc /T fx_2_0 writes). Its vertex
and pixel shaders are stored as "large objects" after the technique table; each one is plain
vs_3_0 / ps_3_0 bytecode, the same bytes the game passes to CreateVertexShader/CreatePixelShader.

Nothing is located by searching for magic numbers. Every structure is walked from its header,
and the script fails if any size does not add up:
  - the record sizes must cover the file exactly,
  - walking an effect's tables must end exactly at the end of the effect,
  - walking a shader's tokens must reach the END token exactly at the end of its blob.

Output:
    shaders/<vs|ps>_<sha1>.<vso|pso>  unique shaders, named by content hash. Each file is only the
                                    bytecode, from the version token to the END token.
    effects/<index>_<variant>.fxo   the 642 effects, unmodified (skipped with --no-effects)
    disassembly/<vs|ps>_<sha1>.asm  one listing per shader, from d3dcompiler_47.dll (skipped with
                                    --no-disassembly)
    manifest.json                   effect -> technique -> pass -> shader files
"""

import argparse
import ctypes
import hashlib
import json
import struct
import sys
from pathlib import Path

CONTAINER_VERSION = 5
RECORD_SIZE = 192
MATERIAL_OFFSET, MATERIAL_SIZE = 8, 75
VARIANT_OFFSET, VARIANT_SIZE = 83, 101
FLAGS_OFFSET = 184
FLAG_NAMES = {1: "firstPass", 2: "emissive", 4: "envmap", 8: "unknown8", 16: "usesFur"}

EFFECT_TAG = 0xFEFF0901
EFFECT_BASE = 8  # offsets inside an effect are relative to the byte after tag and offset
USAGE_PASS_STATE = 0

VERSION_VS, VERSION_PS = 0xFFFE, 0xFFFF
OP_COMMENT, OP_END = 0xFFFE, 0xFFFF


class FormatError(Exception):
    pass


def u32s(data, offset, count):
    if offset + 4 * count > len(data):
        raise FormatError(f"read of {count} words at {offset:#x} runs past the end ({len(data):#x})")
    return struct.unpack_from(f"<{count}I", data, offset)


def fixed_string(data):
    text, _, padding = data.partition(b"\0")
    if any(padding):
        raise FormatError(f"name field {data!r} has data after its terminator")
    return text.decode("ascii")


def read_container(data):
    """Returns [(material, variant, flags, build, effect bytes)]."""
    version, count = u32s(data, 0, 2)
    if version != CONTAINER_VERSION:
        raise FormatError(f"container version {version}, expected {CONTAINER_VERSION}: the layout may have changed")
    offset = 8 + count * RECORD_SIZE
    entries = []
    for index in range(count):
        record = data[8 + index * RECORD_SIZE : 8 + (index + 1) * RECORD_SIZE]
        if len(record) != RECORD_SIZE:
            raise FormatError(f"record {index} is truncated")
        size, zero = u32s(record, 0, 2)
        flags, build = u32s(record, FLAGS_OFFSET, 2)
        if zero != 0:
            raise FormatError(f"record {index}: word after the size is {zero:#x}, expected 0")
        material = fixed_string(record[MATERIAL_OFFSET : MATERIAL_OFFSET + MATERIAL_SIZE])
        variant = fixed_string(record[VARIANT_OFFSET : VARIANT_OFFSET + VARIANT_SIZE])
        if offset + size > len(data):
            raise FormatError(f"record {index} ({variant}): effect runs past the end of the file")
        entries.append((material, variant, flags, build, data[offset : offset + size]))
        offset += size
    if offset != len(data):
        raise FormatError(f"records cover {offset} bytes, the file has {len(data)}")
    return entries


def effect_string(effect, offset):
    if offset == 0:
        return ""
    (length,) = u32s(effect, EFFECT_BASE + offset, 1)
    start = EFFECT_BASE + offset + 4
    return effect[start : start + length].split(b"\0")[0].decode("ascii", "replace")


def shader_kind(blob):
    """'vs' or 'ps' if the blob is a complete SM1-3 shader, else None. Raises if it is a broken one."""
    if len(blob) < 8 or len(blob) % 4:
        return None
    (version,) = u32s(blob, 0, 1)
    kind = {VERSION_VS: "vs", VERSION_PS: "ps"}.get(version >> 16)
    if kind is None:
        return None
    major = (version >> 8) & 0xFF
    if major < 2:
        raise FormatError(f"shader model {major} is not handled (SWTOR ships only model 3)")
    words = struct.unpack(f"<{len(blob) // 4}I", blob)
    index = 1
    while index < len(words):
        token = words[index]
        opcode = token & 0xFFFF
        if opcode == OP_END:
            if index + 1 != len(words):
                raise FormatError(f"{kind} shader ends at {4 * index + 4}, blob has {len(blob)} bytes")
            return kind
        if opcode == OP_COMMENT:
            index += 1 + ((token >> 16) & 0x7FFF)
        else:
            index += 1 + ((token >> 24) & 0xF)
    raise FormatError(f"{kind} shader has no END token")


def read_effect(effect):
    """Returns [{'technique', 'pass', 'kind', 'code'}] for every shader of a compiled effect."""
    tag, table_offset = u32s(effect, 0, 2)
    if tag != EFFECT_TAG:
        raise FormatError(f"effect tag {tag:#010x}, expected {EFFECT_TAG:#010x}")
    pos = EFFECT_BASE + table_offset
    parameter_count, technique_count, _, _ = u32s(effect, pos, 4)
    pos += 16
    for _ in range(parameter_count):  # typedef, value, flags, annotation count, annotations
        pos += 16 + 8 * u32s(effect, pos, 4)[3]
    techniques = []
    for _ in range(technique_count):
        name, annotation_count, pass_count = u32s(effect, pos, 3)
        pos += 12 + 8 * annotation_count
        passes = []
        for _ in range(pass_count):
            pass_name, annotation_count, state_count = u32s(effect, pos, 3)
            pos += 12 + 8 * annotation_count + 16 * state_count
            passes.append(effect_string(effect, pass_name))
        techniques.append((effect_string(effect, name), passes))

    small_count, large_count = u32s(effect, pos, 2)
    pos += 8
    for _ in range(small_count):  # strings: texture names and the like
        _, size = u32s(effect, pos, 2)
        if shader_kind(effect[pos + 8 : pos + 8 + size]):
            raise FormatError("shader stored as a small object: not handled")
        pos += 8 + ((size + 3) & ~3)

    shaders = []
    for _ in range(large_count):
        technique, index, _, _, usage, size = u32s(effect, pos, 6)
        blob = effect[pos + 24 : pos + 24 + size]
        pos += 24 + ((size + 3) & ~3)
        kind = shader_kind(blob)
        if kind is None:
            continue
        if usage != USAGE_PASS_STATE:
            raise FormatError(f"shader with usage {usage}: not handled")
        name, passes = techniques[technique]
        shaders.append({"technique": name, "pass": passes[index], "pass_index": index, "kind": kind, "code": blob})
    if pos != len(effect):
        raise FormatError(f"effect tables end at {pos}, effect has {len(effect)} bytes")
    return shaders


class Disassembler:
    """D3DDisassemble from d3dcompiler_47.dll, which ships with Windows."""

    def __init__(self):
        self._function = ctypes.WinDLL("d3dcompiler_47.dll").D3DDisassemble
        self._function.restype = ctypes.c_long
        self._function.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint, ctypes.c_char_p,
                                   ctypes.POINTER(ctypes.c_void_p)]

    @staticmethod
    def _method(blob, slot, restype):
        vtable = ctypes.cast(ctypes.cast(blob, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
        return ctypes.WINFUNCTYPE(restype, ctypes.c_void_p)(vtable[slot])

    def __call__(self, code):
        blob = ctypes.c_void_p()
        result = self._function(code, len(code), 0, None, ctypes.byref(blob))
        if result < 0:
            raise FormatError(f"D3DDisassemble failed: {result & 0xFFFFFFFF:#010x}")
        try:
            pointer = self._method(blob, 3, ctypes.c_void_p)(blob)  # GetBufferPointer
            size = self._method(blob, 4, ctypes.c_size_t)(blob)  # GetBufferSize
            return ctypes.string_at(pointer, size).rstrip(b"\0")
        finally:
            self._method(blob, 2, ctypes.c_ulong)(blob)  # Release


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("input", type=Path, help="path to shaders.bin")
    parser.add_argument("-o", "--output", type=Path, required=True, help="directory to write to")
    parser.add_argument("--no-effects", action="store_true", help="do not write the compiled effects")
    parser.add_argument("--no-disassembly", action="store_true", help="do not write the .asm listings")
    args = parser.parse_args()

    data = args.input.read_bytes()
    entries = read_container(data)
    disassemble = None if args.no_disassembly else Disassembler()
    asm_dir = args.output / "disassembly"
    if disassemble:
        asm_dir.mkdir(parents=True, exist_ok=True)

    effect_dir, shader_dir = args.output / "effects", args.output / "shaders"
    if not args.no_effects:
        effect_dir.mkdir(parents=True, exist_ok=True)
    shader_dir.mkdir(parents=True, exist_ok=True)

    manifest, written, total = [], set(), 0
    for index, (material, variant, flags, build, effect) in enumerate(entries):
        try:
            shaders = read_effect(effect)
        except FormatError as error:
            raise FormatError(f"effect {index} ({variant}): {error}") from error
        effect_name = f"{index:03d}_{variant.replace('#', '.')}.fxo"
        if not args.no_effects:
            (effect_dir / effect_name).write_bytes(effect)

        passes = {}
        for shader in shaders:
            total += 1
            digest = hashlib.sha1(shader["code"]).hexdigest()
            name = f"{shader['kind']}_{digest[:16]}.{shader['kind']}o"
            if name not in written:
                written.add(name)
                (shader_dir / name).write_bytes(shader["code"])
                if disassemble:
                    (asm_dir / name).with_suffix(".asm").write_bytes(disassemble(shader["code"]))
            key = (shader["technique"], shader["pass_index"])
            entry = passes.setdefault(key, {"technique": shader["technique"], "pass": shader["pass"]})
            if shader["kind"] in entry:
                raise FormatError(f"effect {index} ({variant}): pass {key} has two {shader['kind']} shaders")
            entry[shader["kind"]] = name
        manifest.append({
            "index": index, "material": material, "variant": variant, "flags": flags,
            "features": [name for bit, name in FLAG_NAMES.items() if flags & bit],
            "build": build, "file": effect_name, "sha1": hashlib.sha1(effect).hexdigest(),
            "passes": [passes[key] for key in sorted(passes)],
        })

    (args.output / "manifest.json").write_text(json.dumps(
        {"source_sha1": hashlib.sha1(data).hexdigest(), "source_size": len(data), "effects": manifest}, indent=1))
    kinds = {kind: sum(name.startswith(kind) for name in written) for kind in ("vs", "ps")}
    print(f"{len(entries)} effects, {total} shader references, "
          f"{len(written)} unique shaders ({kinds['vs']} vertex, {kinds['ps']} pixel) -> {args.output}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except FormatError as error:
        sys.exit(f"error: {error}")
