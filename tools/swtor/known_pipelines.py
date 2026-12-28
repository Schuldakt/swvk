#!/usr/bin/env python3
"""Make the list of known pipelines that is built into d3d9.dll.

    python -I tools/swtor/known_pipelines.py <file>.swvk.pipelines ... -o src/d3d9/known_pipelines.txt
    python -I tools/swtor/known_pipelines.py <file>.swvk.pipelines          # only counts them

d3d9.dll remembers which pipelines were drawn with in *.swvk.pipelines in the folder of the shader cache
(SwvkPipelineDatabase). Play or replay a session with an empty folder to get the pipelines of that session. Several
files are merged in the order in which they are given, so the most common session comes first: the pipelines are
compiled in this order.

The list has names of shaders, which are hashes, and numbers of the pipeline state. There is no code of a shader in it.

Format: the first line is the version. "s" lines are pipeline states: the 32-bit words that are not 0, as
index:value. "p" lines are pipelines: vertex shader, pixel shader or "-", number of the state. A "_" in a name is a space.
"""

import argparse
import struct
import sys
from pathlib import Path

VERSION = 1  # of the list
FILE_VERSIONS = {1: 3, 2: 4}  # version of a database: numbers in front of each state
STATE_WORDS = 104
MASK_WORDS = 4


class Reader:
    def __init__(self, data):
        self.data, self.offset = data, 0

    def words(self, count):
        result = struct.unpack_from(f"<{count}I", self.data, self.offset)
        self.offset += 4 * count
        return result

    def name(self):
        size, = struct.unpack_from("<H", self.data, self.offset)
        start = self.offset + 2
        self.offset = start + size
        return self.data[start:self.offset].decode("ascii")


def read(path):
    """Return the pipelines of a database as (vertex shader, pixel shader, state words)."""
    data = path.read_bytes()
    version, state_size = struct.unpack_from("<2I", data, 4)
    if data[:4] != b"SWPD" or version not in FILE_VERSIONS or state_size != 4 * STATE_WORDS:
        sys.exit(f"{path}: not a pipeline database of version {min(FILE_VERSIONS)} to {max(FILE_VERSIONS)}")
    reader = Reader(data[20:])
    _, count = reader.words(2)
    names = [reader.name() for _ in range(count)]
    result = []
    for _ in range(reader.words(1)[0]):
        vs, fs, *_ = reader.words(FILE_VERSIONS[version])
        mask = reader.words(MASK_WORDS)
        state = tuple(reader.words(1)[0] if mask[i // 32] >> (i % 32) & 1 else 0 for i in range(STATE_WORDS))
        result.append((names[vs], names[fs], state))
    if reader.offset != len(reader.data):
        sys.exit(f"{path}: damaged")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("databases", type=Path, nargs="+")
    parser.add_argument("-o", "--output", type=Path)
    options = parser.parse_args()

    pipelines = {}
    for path in options.databases:
        found = read(path)
        before = len(pipelines)
        pipelines.update(dict.fromkeys(found))
        print(f"{path}: {len(found)} pipelines, {len(pipelines) - before} new")

    states, lines = {}, [str(VERSION), "# Made by tools/swtor/known_pipelines.py, which explains the format"]
    for vs, fs, state in pipelines:
        if state not in states:
            states[state] = len(states)
            lines.append(" ".join(["s", *(f"{i}:{word:x}" for i, word in enumerate(state) if word)]))
        lines.append(f"p {vs.replace(' ', '_')} {fs.replace(' ', '_') or '-'} {states[state]}")
    print(f"{len(pipelines)} pipelines, {len({p[:2] for p in pipelines})} pairs of shaders, {len(states)} states")
    if options.output:
        options.output.write_text("\n".join(lines) + "\n", encoding="ascii", newline="\n")
        print(f"{options.output}: {options.output.stat().st_size} bytes")


if __name__ == "__main__":
    main()
