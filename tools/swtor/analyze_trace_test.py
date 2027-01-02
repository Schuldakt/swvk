#!/usr/bin/env python3
"""Tests of "analyze_trace.py fills" with calls made here. No game, capture or DLL is needed.

    python -I tools/swtor/analyze_trace_test.py
"""

import importlib.util
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
DXT5 = 0x35545844
DEVICE = "IDirect3DDevice9::"
# ps_3_0 with "dcl_2d s0", which is all that shader_facts reads
CODE = struct.pack("<5I", 0xFFFF0300, 0x0200001F, 0x90000000, 0xA00F0800, 0x0000FFFF)
failed = []


def load(name):
    spec = importlib.util.spec_from_file_location(name, HERE / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


tool = load("analyze_trace")


def check(good, text):
    print(f"{'ok  ' if good else 'FAIL'} {text}")
    if not good:
        failed.append(text)


def create(counter, pointer, width, height, pool=0, usage=0):
    counter.call(DEVICE + "CreateTexture", [("Width", width), ("Height", height), ("Levels", 4), ("Usage", usage),
                                            ("Format", DXT5), ("Pool", pool), ("ppTexture", [pointer])], 0)


def session():
    name = "ps_" + tool.hashlib.sha1(CODE).hexdigest()[:16]
    counter = tool.FillCounter({name: {"AtlasBody"}}, "Atlas")
    create(counter, 1, 2048, 1024)  # never filled
    create(counter, 2, 512, 256)  # filled from 3 and drawn
    create(counter, 3, 512, 256, pool=2)
    create(counter, 4, 512, 256)  # "filled" from 5, which has no data
    create(counter, 5, 512, 256, pool=2)
    create(counter, 6, 128, 128, usage=1)  # rendered into
    counter.call("IDirect3DTexture9::LockRect", [("this", 3), ("Level", 0), ("Flags", 0)], 0)
    counter.call("IDirect3DTexture9::LockRect", [("this", 5), ("Level", 0), ("Flags", 0x10)], 0)
    for source, target in ((3, 2), (5, 4)):
        counter.call(DEVICE + "UpdateTexture", [("pSourceTexture", source), ("pDestinationTexture", target)], 0)
    counter.call("IDirect3DTexture9::GetSurfaceLevel", [("this", 6), ("Level", 0), ("ppSurfaceLevel", [60])], 0)
    counter.call(DEVICE + "SetRenderTarget", [("RenderTargetIndex", 0), ("pRenderTarget", 60)], 0)
    counter.call(DEVICE + "CreatePixelShader", [("pFunction", CODE), ("ppShader", [9])], 0)
    counter.call(DEVICE + "SetPixelShader", [("pShader", 9)], 0)
    counter.call(DEVICE + "SetTexture", [("Stage", 0), ("pTexture", 2)], 0)
    counter.call(DEVICE + "SetTexture", [("Stage", 1), ("pTexture", 1)], 0)  # the shader does not read it
    counter.call(DEVICE + "Present", [], 0)
    counter.call(DEVICE + "DrawPrimitive", [], 0)
    counter.call(DEVICE + "DrawPrimitive", [], 0)
    return counter


def main():
    counter = session()
    large = counter.describe(("DXT5", 2048, 1024, 4, "0", "DEFAULT"))
    check((large["created"], large["filled"], large["drawn"]) == (1, 0, 0), "a texture without data is not filled")
    small = counter.describe(("DXT5", 512, 256, 4, "0", "DEFAULT"))
    check((small["created"], small["filled"], small["drawn"]) == (2, 1, 1), "only the copy of a written texture counts")
    check(small["ways"] == {"UpdateTexture": 1, "UpdateTexture from an empty one": 1}, "the ways are told apart")
    check(small["samples in draws"] == 2 and small["frames from data to draw"] == "1-1", "draws and the wait are counted")
    drawn = counter.textures[2]
    check((drawn["frames"], dict(drawn["materials"])) == (1, {"AtlasBody": 2}), "frames and materials are kept per texture")
    target = counter.describe(("DXT5", 128, 128, 4, "RENDERTARGET", "DEFAULT"))
    check(target["ways"] == {"render target": 1}, "a render target is filled through its surface")
    check(counter.material_draws == {"AtlasBody": 2}, "draws are counted by material")
    check(not counter.unknown, "no call was left out")
    print(f"{len(failed)} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
