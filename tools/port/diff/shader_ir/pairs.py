"""Lists the shaders of the game, each with the vertex shaders that the manifest pairs it with.

usage: pairs.py <swtor_shader_dump> <output file> [_trace]
  With _trace, takes shaders_trace and manifest_trace.json: the shaders that only the API trace has.
"""

import json
import os
import sys

suffix = sys.argv[3] if len(sys.argv) > 3 else ""
used = {name: set() for name in os.listdir(sys.argv[1] + "/shaders" + suffix)}
with open(sys.argv[1] + "/manifest" + suffix + ".json", encoding="utf-8") as f:
    effects = json.load(f)["effects"]
for effect in effects:
    for p in effect["passes"]:
        if p.get("vs") and p.get("ps"):
            used[p["ps"]].add(p["vs"])
with open(sys.argv[2], "w", encoding="utf-8", newline="\n") as f:
    f.writelines(" ".join([name, *sorted(vs)]) + "\n" for name, vs in sorted(used.items()))
