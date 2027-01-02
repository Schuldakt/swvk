#!/usr/bin/env python3
"""Collect statistics about the Direct3D 9 calls in an apitrace capture of SWTOR.

    apitrace pickle apitrace/swtor.trace | \\
        python -I tools/swtor/analyze_trace.py collect -o <stats.json> \\
        [--manifest swtor_shader_dump/manifest.json] [--shaders swtor_shader_dump/shaders] \\
        [--frames 1000,2500] [--every 1000] [--extract <folder for new shaders>]
    python -I tools/swtor/analyze_trace.py report <stats.json> [--section <name>]
    python -I tools/swtor/analyze_trace.py compare <first stats.json> <second stats.json>
    apitrace pickle --calls=0-60000 apitrace/swtor.trace | \\
        python -I tools/swtor/analyze_trace.py extract -o swtor_shader_dump/shaders_trace
    python -I tools/swtor/analyze_trace.py manifest <stats.json>
    apitrace pickle apitrace/swtor.trace | \\
        python -I tools/swtor/analyze_trace.py queries
    apitrace pickle --calls=0-60000,<first>-<last> apitrace/swtor.1.trace | \\
        python -I tools/swtor/analyze_trace.py merge --first-call <first>
    apitrace pickle apitrace/swtor.Fleet.trace | \\
        python -I tools/swtor/analyze_trace.py fills [--format DXT5] [--levels 4] [--material Atlas]

"collect" reads the whole stream once (about 5 minutes for 54 million calls) and keeps only
counters. "--frames" and "--every" also keep the list of passes of those frames, and "--extract" writes
the shaders that neither the dump nor shaders_trace has. "report" prints the counters as text, with
names in place of the numbers; its section "events" has the rare calls (Reset, surfaces, targets,
display modes and so on) in their order, and what surrounds each Reset. "compare" prints what only the
second capture has. "extract" writes the bytecode of the shaders that the dump
does not have; the game creates all shaders in the first 60,000 calls. "manifest" checks those files and
writes swtor_shader_dump/manifest_trace.json: facts about each, and the pairs that were drawn. "fills" says
which textures of a format get data and are drawn, and how often. "queries"
prints what the game asks about the graphics card, once for each combination of arguments, with the
answer and the number of calls; tests/d3d9/interface_queries.hxx has them. "merge" prints how many neighboring
draws share everything but shader constants, and what ends such a run. Use
"apitrace pickle" without "--symbolic": only then shader arguments are bytecode and not text.
Redirect with bash or cmd; do not use Windows PowerShell 5, which changes binary data in pipes.

The output has no contents of textures, buffers or shaders, and no strings from the trace. The
trace itself does: its header holds the command line of the game, with the account name and the
login token. Do not share a trace, or the header that "apitrace dump" prints.

Definitions:
    frame           the calls up to and including a Present; frame 0 starts at the first call
    shader hash     SHA-1 of the bytecode, first 16 hex digits, as in swtor_shader_dump
    redundant       a Set call that sets the value that is already set
    pipeline        vertex shader, pixel shader, vertex declaration, formats and sample count of the
                    targets, blend state, alpha test, write masks and boolean constants
    stretch         the number of Resets before a call; the first value of the "filter" counters
    live object     created and not yet released to a count of 0
    small copy      a texture whose level 0 has the same bytes as a lower level of a larger texture
"""

import argparse
import hashlib
import json
import pickle
import struct
import sys
import time
from collections import Counter, defaultdict, deque
from pathlib import Path

D3D_OK = 0
MAX_DISTINCT = 400  # distinct values kept for one state
FIXED = "none"

FORMATS = {
    0: "UNKNOWN", 20: "R8G8B8", 21: "A8R8G8B8", 22: "X8R8G8B8", 23: "R5G6B5", 24: "X1R5G5B5",
    25: "A1R5G5B5", 26: "A4R4G4B4", 27: "R3G3B2", 28: "A8", 29: "A8R3G3B2", 30: "X4R4G4B4",
    31: "A2B10G10R10", 32: "A8B8G8R8", 33: "X8B8G8R8", 34: "G16R16", 35: "A2R10G10B10",
    36: "A16B16G16R16", 40: "A8P8", 41: "P8", 50: "L8", 51: "A8L8", 52: "A4L4", 60: "V8U8",
    61: "L6V5U5", 62: "X8L8V8U8", 63: "Q8W8V8U8", 64: "V16U16", 67: "A2W10V10U10",
    70: "D16_LOCKABLE", 71: "D32", 73: "D15S1", 75: "D24S8", 77: "D24X8", 79: "D24X4S4",
    80: "D16", 81: "L16", 82: "D32F_LOCKABLE", 83: "D24FS8", 84: "D32_LOCKABLE",
    85: "S8_LOCKABLE", 100: "VERTEXDATA", 101: "INDEX16", 102: "INDEX32", 110: "Q16W16V16U16",
    111: "R16F", 112: "G16R16F", 113: "A16B16G16R16F", 114: "R32F", 115: "G32R32F",
    116: "A32B32G32R32F", 117: "CxV8U8", 118: "A1", 199: "BINARYBUFFER",
}
POOLS = {0: "DEFAULT", 1: "MANAGED", 2: "SYSTEMMEM", 3: "SCRATCH"}
USAGES = {
    0x1: "RENDERTARGET", 0x2: "DEPTHSTENCIL", 0x8: "WRITEONLY", 0x10: "SOFTWAREPROCESSING",
    0x20: "DONOTCLIP", 0x40: "POINTS", 0x80: "RTPATCHES", 0x100: "NPATCHES", 0x200: "DYNAMIC",
    0x400: "AUTOGENMIPMAP", 0x4000: "DMAP", 0x8000: "QUERY_LEGACYBUMPMAP",
    0x10000: "QUERY_SRGBREAD", 0x20000: "QUERY_FILTER", 0x40000: "QUERY_SRGBWRITE",
    0x80000: "QUERY_POSTPIXELSHADER_BLENDING", 0x100000: "QUERY_VERTEXTEXTURE",
    0x200000: "QUERY_WRAPANDMIP",
}
LOCKS = {
    0x10: "READONLY", 0x800: "NOSYSLOCK", 0x1000: "NOOVERWRITE", 0x2000: "DISCARD",
    0x4000: "DONOTWAIT", 0x8000: "NO_DIRTY_UPDATE",
}
BEHAVIOR = {
    0x2: "FPU_PRESERVE", 0x4: "MULTITHREADED", 0x10: "PUREDEVICE",
    0x20: "SOFTWARE_VERTEXPROCESSING", 0x40: "HARDWARE_VERTEXPROCESSING",
    0x80: "MIXED_VERTEXPROCESSING", 0x100: "DISABLE_DRIVER_MANAGEMENT", 0x200: "ADAPTERGROUP_DEVICE",
}
RTYPES = {1: "SURFACE", 2: "VOLUME", 3: "TEXTURE", 4: "VOLUMETEXTURE", 5: "CUBETEXTURE",
          6: "VERTEXBUFFER", 7: "INDEXBUFFER"}
QUERIES = {4: "VCACHE", 5: "RESOURCEMANAGER", 6: "VERTEXSTATS", 8: "EVENT", 9: "OCCLUSION",
           10: "TIMESTAMP", 11: "TIMESTAMPDISJOINT", 12: "TIMESTAMPFREQ"}
FILTERS = {0: "NONE", 1: "POINT", 2: "LINEAR", 3: "ANISOTROPIC", 6: "PYRAMIDALQUAD",
           7: "GAUSSIANQUAD"}
SAMPLER_STATES = {1: "ADDRESSU", 2: "ADDRESSV", 3: "ADDRESSW", 4: "BORDERCOLOR", 5: "MAGFILTER",
                  6: "MINFILTER", 7: "MIPFILTER", 8: "MIPMAPLODBIAS", 9: "MAXMIPLEVEL",
                  10: "MAXANISOTROPY", 11: "SRGBTEXTURE", 12: "ELEMENTINDEX", 13: "DMAPOFFSET"}
RENDER_STATES = {
    7: "ZENABLE", 8: "FILLMODE", 9: "SHADEMODE", 14: "ZWRITEENABLE", 15: "ALPHATESTENABLE",
    16: "LASTPIXEL", 19: "SRCBLEND", 20: "DESTBLEND", 22: "CULLMODE", 23: "ZFUNC", 24: "ALPHAREF",
    25: "ALPHAFUNC", 26: "DITHERENABLE", 27: "ALPHABLENDENABLE", 28: "FOGENABLE",
    29: "SPECULARENABLE", 34: "FOGCOLOR", 35: "FOGTABLEMODE", 36: "FOGSTART", 37: "FOGEND",
    38: "FOGDENSITY", 48: "RANGEFOGENABLE", 52: "STENCILENABLE", 53: "STENCILFAIL",
    54: "STENCILZFAIL", 55: "STENCILPASS", 56: "STENCILFUNC", 57: "STENCILREF",
    58: "STENCILMASK", 59: "STENCILWRITEMASK", 60: "TEXTUREFACTOR", 128: "WRAP0", 129: "WRAP1",
    130: "WRAP2", 131: "WRAP3", 132: "WRAP4", 133: "WRAP5", 134: "WRAP6", 135: "WRAP7",
    136: "CLIPPING", 137: "LIGHTING", 139: "AMBIENT", 140: "FOGVERTEXMODE", 141: "COLORVERTEX",
    142: "LOCALVIEWER", 143: "NORMALIZENORMALS", 145: "DIFFUSEMATERIALSOURCE",
    146: "SPECULARMATERIALSOURCE", 147: "AMBIENTMATERIALSOURCE", 148: "EMISSIVEMATERIALSOURCE",
    151: "VERTEXBLEND", 152: "CLIPPLANEENABLE", 154: "POINTSIZE", 155: "POINTSIZE_MIN",
    156: "POINTSPRITEENABLE", 157: "POINTSCALEENABLE", 158: "POINTSCALE_A", 159: "POINTSCALE_B",
    160: "POINTSCALE_C", 161: "MULTISAMPLEANTIALIAS", 162: "MULTISAMPLEMASK",
    163: "PATCHEDGESTYLE", 165: "DEBUGMONITORTOKEN", 166: "POINTSIZE_MAX",
    167: "INDEXEDVERTEXBLENDENABLE", 168: "COLORWRITEENABLE", 170: "TWEENFACTOR", 171: "BLENDOP",
    172: "POSITIONDEGREE", 173: "NORMALDEGREE", 174: "SCISSORTESTENABLE",
    175: "SLOPESCALEDEPTHBIAS", 176: "ANTIALIASEDLINEENABLE", 178: "MINTESSELLATIONLEVEL",
    179: "MAXTESSELLATIONLEVEL", 180: "ADAPTIVETESS_X", 181: "ADAPTIVETESS_Y",
    182: "ADAPTIVETESS_Z", 183: "ADAPTIVETESS_W", 184: "ENABLEADAPTIVETESSELLATION",
    185: "TWOSIDEDSTENCILMODE", 186: "CCW_STENCILFAIL", 187: "CCW_STENCILZFAIL",
    188: "CCW_STENCILPASS", 189: "CCW_STENCILFUNC", 190: "COLORWRITEENABLE1",
    191: "COLORWRITEENABLE2", 192: "COLORWRITEENABLE3", 193: "BLENDFACTOR",
    194: "SRGBWRITEENABLE", 195: "DEPTHBIAS", 198: "WRAP8", 206: "SEPARATEALPHABLENDENABLE",
    207: "SRCBLENDALPHA", 208: "DESTBLENDALPHA", 209: "BLENDOPALPHA",
}
FLOAT_STATES = {36, 37, 38, 154, 155, 158, 159, 160, 166, 170, 175, 195}
DECL_TYPES = ["FLOAT1", "FLOAT2", "FLOAT3", "FLOAT4", "D3DCOLOR", "UBYTE4", "SHORT2", "SHORT4",
              "UBYTE4N", "SHORT2N", "SHORT4N", "USHORT2N", "USHORT4N", "UDEC3", "DEC3N",
              "FLOAT16_2", "FLOAT16_4", "UNUSED"]
DECL_USAGES = ["POSITION", "BLENDWEIGHT", "BLENDINDICES", "NORMAL", "PSIZE", "TEXCOORD", "TANGENT",
               "BINORMAL", "TESSFACTOR", "POSITIONT", "COLOR", "FOG", "DEPTH", "SAMPLE"]

# Values that a new device has, for the states the summaries below read.
DEFAULT_RENDER_STATE = {
    7: 1, 14: 1, 15: 0, 19: 2, 20: 1, 22: 3, 23: 4, 24: 0, 25: 8, 27: 0, 28: 0, 52: 0, 152: 0,
    154: 0x3F800000, 161: 1, 162: 0xFFFFFFFF, 168: 15, 171: 1, 174: 0, 175: 0, 181: 0, 190: 15,
    191: 15, 192: 15, 194: 0, 195: 0, 206: 0, 207: 2, 208: 1, 209: 1,
}
# Calls that are kept one by one, with their arguments
EVENT_FUNCTIONS = {
    "CreateDevice", "CreateDeviceEx", "Reset", "ResetEx", "TestCooperativeLevel", "CheckDeviceState",
    "CreateAdditionalSwapChain", "GetSwapChain", "GetNumberOfSwapChains", "SetGammaRamp",
    "GetGammaRamp", "SetCursorProperties", "SetCursorPosition", "ShowCursor", "SetDialogBoxMode",
    "CreateRenderTarget", "CreateDepthStencilSurface", "CreateOffscreenPlainSurface",
    "CheckDeviceType", "EnumAdapterModes", "GetAdapterModeCount", "GetAdapterDisplayMode",
    "GetAdapterMonitor", "GetRenderTargetData", "GetFrontBufferData", "ColorFill", "UpdateSurface",
    "BeginStateBlock", "EndStateBlock", "CreateStateBlock", "EvictManagedResources",
    "ValidateDevice", "SetClipPlane", "ProcessVertices", "SetSoftwareVertexProcessing",
    "SetNPatchMode", "GetCreationParameters", "GetRasterStatus", "GetAvailableTextureMem",
}
# The modes are counted, not kept one by one
EVENT_HIDDEN = {"this", "pRamp", "Mode", "pMode"}
EVENTS_PER_FUNCTION = 3000
RUNS_AROUND_RESET = 600
DEFAULT_SAMPLER_STATE = {1: 1, 2: 1, 3: 1, 4: 0, 5: 1, 6: 1, 7: 0, 8: 0, 9: 0, 10: 1, 11: 0}


class Pointer(int):
    """Stands in for the class of the same name that "apitrace pickle" writes."""


class CallUnpickler(pickle.Unpickler):
    def find_class(self, module, name):
        if (module, name) == ("unpickle", "Pointer"):
            return Pointer
        raise pickle.UnpicklingError(f"unexpected class {module}.{name}")


def read_calls(stream):
    """Yield (number, thread, function, arguments, result, flags) for every call."""
    unpickler = CallUnpickler(stream)
    while True:
        try:
            yield unpickler.load()
        except EOFError:
            return


def format_name(value):
    if value in FORMATS:
        return FORMATS[value]
    raw = struct.pack("<I", value & 0xFFFFFFFF)
    if all(32 <= byte < 127 for byte in raw):
        return "'" + raw.decode("ascii").rstrip() + "'"
    return hex(value)


def flag_names(value, names):
    found = [name for bit, name in names.items() if value & bit]
    rest = value & ~sum(names)
    if rest:
        found.append(hex(rest))
    return "|".join(found) or "0"


def shader_facts(code):
    """Sampler types and the boolean registers that "if !b" tests, from Shader Model 2+ bytecode."""
    words = struct.unpack(f"<{len(code) // 4}I", code)
    samplers, inverted = {}, set()
    pos = 1
    while pos < len(words) and words[pos] != 0xFFFF:
        token = words[pos]
        opcode = token & 0xFFFF
        if opcode == 0xFFFE:
            pos += 1 + ((token >> 16) & 0x7FFF)
            continue
        length = (token >> 24) & 0xF
        if opcode == 31 and length == 2:  # dcl
            register = words[pos + 2]
            kind = ((register >> 28) & 7) | ((register >> 8) & 0x18)
            if kind == 10:
                samplers[register & 0x7FF] = (words[pos + 1] >> 27) & 0xF
        elif opcode == 40 and length == 1:  # if
            register = words[pos + 1]
            if (register >> 24) & 0xF == 13:
                inverted.add(register & 0x7FF)
        pos += 1 + length
    return samplers, sorted(inverted)


class Surface:
    __slots__ = ("fmt", "width", "height", "samples", "owner", "level", "kind", "pool")

    def __init__(self, fmt, width, height, samples, owner=None, level=0, kind="surface", pool=0):
        self.fmt, self.width, self.height, self.samples = fmt, width, height, samples
        self.owner, self.level, self.kind, self.pool = owner, level, kind, pool

    def name(self):
        samples = f" {self.samples}x" if self.samples else ""
        return f"{format_name(self.fmt)} {self.width}x{self.height}{samples} {self.kind}"


class Texture:
    __slots__ = ("serial", "kind", "fmt", "width", "height", "depth", "levels", "usage", "pool",
                 "frame", "hashes", "source", "sampled")

    def __init__(self, serial, kind, fmt, width, height, depth, levels, usage, pool, frame):
        self.serial, self.kind, self.fmt, self.usage, self.pool = serial, kind, fmt, usage, pool
        self.width, self.height, self.depth, self.levels = width, height, depth, levels
        self.frame, self.hashes, self.source, self.sampled = frame, {}, None, False

    def name(self):
        depth = f"x{self.depth}" if self.kind == "3D" else ""
        return f"{format_name(self.fmt)} {self.width}x{self.height}{depth} {self.kind}"


class Group(Counter):
    """Counter that notes the frame in which each key was counted first."""

    def __init__(self, collector):
        super().__init__()
        self.collector, self.first = collector, {}

    def __missing__(self, key):
        self.first[key] = self.collector.frame
        return 0


class Collector:
    def __init__(self, manifest, dump, detail_frames, every=0, known=(), extract_to=None):
        self.dump = dump
        self.every, self.known, self.extract_to = every, known, extract_to
        self.materials = defaultdict(set)
        for effect in manifest.get("effects", []):
            for item in effect["passes"]:
                for stage in ("vs", "ps"):
                    if item.get(stage):
                        name = item[stage].rsplit(".", 1)[0]
                        self.materials[name].add(effect["material"])
        self.detail_frames = detail_frames
        self.details = {}

        self.count = defaultdict(lambda: Group(self))  # group -> value -> count
        self.handlers = {}
        self.events = []
        self.event_count = Counter()
        self.windows = {}
        self.runs = deque(maxlen=RUNS_AROUND_RESET)  # [function, repetitions]
        self.follow = None
        self.resets = []
        self.frame = 0
        self.frames = []
        self.now = Counter()  # numbers of the current frame
        self.last_call = 0

        self.shaders = {}  # pointer -> hash
        self.shader_info = {}  # hash -> dict
        self.decls = {0: "none"}
        self.decl_names = {}
        self.textures = {}
        self.texture_serial = 0
        self.surfaces = {}
        self.buffers = {}
        self.queries = {}
        self.locked = {}
        self.content = {}  # hash of level 0 -> first texture
        self.lower_levels = {}  # hash of a lower level -> level and size
        self.uploads = []
        self.small_by_hash = {}

        self.rs = dict(DEFAULT_RENDER_STATE)
        self.ss = defaultdict(lambda: dict(DEFAULT_SAMPLER_STATE))
        self.tss = {}
        self.bound = {}
        self.vs = self.ps = 0
        self.decl = ("decl", 0)
        self.targets = {}
        self.depth = None
        self.streams = {}
        self.freq = {}
        self.indices = 0
        self.constants = {"vs": {}, "ps": {}}
        self.bools = {"vs": [0] * 16, "ps": [0] * 16}
        self.viewport = None

        self.dirty_state = self.dirty_samplers = True
        self.state_key = self.pipeline_key = None
        self.sampler_keys = ()
        self.pipelines = {}
        self.pairs = {}
        self.uploads_since_draw = Counter()  # constant uploads, for the shaders that are not in the dump
        self.pass_key = None
        self.pass_list = []
        self.in_scene = False
        self.cleared_at, self.cleared_view = None, None

    # ----- helpers ------------------------------------------------------------------------------

    def bump(self, group, key, amount=1):
        counter = self.count[group]
        if key in counter or len(counter) < 20000:
            counter[key] += amount
        else:
            counter["(others)"] += amount

    def material(self, name):
        if name == FIXED:
            return "fixed function"
        found = sorted(self.materials.get(name, ()))
        if not found:
            return "not in dump"
        return found[0] if len(found) == 1 else f"{found[0]} +{len(found) - 1}"

    def new_texture(self, pointer, kind, args, width, height, depth):
        self.texture_serial += 1
        levels = args["Levels"]
        if levels == 0:
            size, levels = max(width, height, depth), 1
            while size > 1:
                size, levels = size // 2, levels + 1
        texture = Texture(self.texture_serial, kind, args["Format"], width, height, depth, levels,
                          args["Usage"], args["Pool"], self.frame)
        self.textures[pointer] = texture
        side = max(width, height)
        mips = "1 level" if levels == 1 else "mips"
        key = (kind, format_name(texture.fmt), flag_names(texture.usage, USAGES),
               POOLS[texture.pool])
        self.bump("create texture", (*key, mips))
        size_class = next((s for s in (64, 256, 1024, 2048) if side <= s), 9999)
        self.bump("create texture size", (POOLS[texture.pool], size_class))
        self.now["textures"] += 1
        if texture.usage & 3:
            self.bump("create target texture", (texture.name(), flag_names(texture.usage, USAGES),
                                                levels))
            self.count["create target texture first frame"].setdefault(texture.name(), self.frame)
            self.log("create target texture", (texture.name(), flag_names(texture.usage, USAGES)))

    def shader_created(self, stage, args, result, number):
        code = args["pFunction"]
        name = f"{stage}_{hashlib.sha1(code).hexdigest()[:16]}"
        self.now[f"create {stage}"] += 1
        if result != D3D_OK:
            self.bump("shader failures", (name, result))
        pointer = (args.get("ppShader") or [0])[0]
        self.shaders[pointer] = name
        info = self.shader_info.get(name)
        if info is None:
            samplers, inverted = shader_facts(code)
            info = self.shader_info[name] = {
                "version": hex(struct.unpack_from("<I", code)[0]), "size": len(code),
                "creates": 0, "first_create": self.frame, "first_call": number,
                "first_draw": None, "draws": 0, "samplers": samplers, "inverted": inverted,
                "in_dump": name in self.dump,
            }
            self.now["new shaders"] += 1
            if not info["in_dump"] and name not in self.known:
                info["new"] = True
                if self.extract_to:
                    self.extract_to.mkdir(parents=True, exist_ok=True)
                    (self.extract_to / f"{name}.{stage}o").write_bytes(code)
        info["creates"] += 1

    def detailed(self):
        return self.frame in self.detail_frames or (self.every and self.frame % self.every == 0)

    def plain(self, value):
        """Return an argument without pointers and strings."""
        if isinstance(value, Pointer):
            if not value:
                return "null"
            surface = self.surfaces.get(value)
            return surface.name() if surface else "pointer"
        if isinstance(value, dict):
            return {k: self.window(v) if k in ("hDeviceWindow", "hFocusWindow") else self.plain(v)
                    for k, v in value.items()}
        if isinstance(value, (list, tuple)):
            return [self.plain(item) for item in value[:8]]
        return value if isinstance(value, (int, float)) or value is None else "(hidden)"

    def window(self, pointer):
        return f"window {self.windows.setdefault(pointer, len(self.windows))}" if pointer else "null"

    def log(self, name, arguments, result=None, number=0):
        """Keep one rare call. Repetitions without another rare call between them are counted."""
        if isinstance(result, int):
            result = hex(result & 0xFFFFFFFF)
        entry = [name, arguments, result]
        if self.events and self.events[-1]["what"] == entry:
            self.events[-1]["times"] += 1
            self.events[-1]["last frame"] = self.frame
            return
        self.event_count[name] += 1
        if self.event_count[name] <= EVENTS_PER_FUNCTION:
            self.events.append({"frame": self.frame, "last frame": self.frame, "times": 1,
                                "call": number or self.last_call, "what": entry})

    def live_objects(self):
        """Count what exists, except for the surfaces of textures and of the swap chain."""
        live = Counter()
        for texture in self.textures.values():
            live["texture", texture.kind, POOLS[texture.pool], flag_names(texture.usage, USAGES)] += 1
        for surface in self.surfaces.values():
            if not surface.owner:
                live["surface", surface.name(), POOLS[surface.pool]] += 1
        for kind, _length, usage, pool, _serial in self.buffers.values():
            live[f"{kind} buffer", POOLS[pool], usage] += 1
        for kind in self.queries.values():
            live["query", kind] += 1
        return [[k, v] for k, v in live.most_common()]

    # ----- draws --------------------------------------------------------------------------------

    def refresh_state(self):
        rs = self.rs
        target = self.targets.get(0)
        second = self.targets.get(1)
        depth = self.depth
        blend = (rs[27], rs[19], rs[20], rs[171], rs[206], rs[207], rs[208], rs[209]) if rs[27] \
            else (0,)
        alpha = (rs[25],) if rs[15] else ()
        target_key = (
            target.name() if target else "null",
            second.name() if second else None,
            depth.name() if depth else None,
        )
        self.state_key = (
            target_key, bool(rs[15]), rs[25] if rs[15] else 0, bool(rs[27]), bool(rs[194]),
            rs[7], rs[14], rs[161], bool(rs[52]), bool(rs[174]), rs[168],
        )
        self.pipeline_key = (
            self.vs, self.ps, self.decl_names.get(self.decl[1], self.decl), target_key, blend,
            alpha, rs[168], rs[190] if second else 0, tuple(self.bools["vs"]),
            tuple(self.bools["ps"]),
        )
        self.dirty_state = False

    def refresh_samplers(self):
        keys = []
        name = self.ps or FIXED
        info = self.shader_info.get(name)
        kinds = info["samplers"] if info else None
        if kinds is None:
            kinds = {i: 0 for i in range(8) if self.tss.get((i, 1), 4 if i == 0 else 1) != 1
                     and self.bound.get(i)} if not self.ps else {}
        target = self.targets.get(0)
        where_drawn = len(self.resets), name, target.name() if target else "null"
        kinds_of_filter = set()
        owners = [(s.owner, f"RT{i}") for i, s in self.targets.items() if s and s.owner]
        if self.depth and self.depth.owner:
            owners.append((self.depth.owner, "DS, z write" if self.rs[14] and self.rs[7]
                           else "DS, read only"))
        for index, kind in kinds.items():
            texture = self.bound.get(index)
            declared = {0: "any", 2: "2D", 3: "cube", 4: "3D"}.get(kind, str(kind))
            actual = texture.kind if texture else "null"
            keys.append(("sampler type", (declared, actual)))
            if kind and actual != declared and texture:
                keys.append(("sampler type mismatch", (name, index, declared, texture.name())))
            if not texture:
                keys.append(("null texture", (name, index)))
                continue
            texture.sampled = True
            state = self.ss[index]
            mips = "mips" if texture.levels > 1 else "1 level"
            keys.append(("sampler use", (state[6], state[5], state[7], state[10] if 3 in
                                         (state[5], state[6]) else 1, mips)))
            keys.append(("sampler use lod bias, max level, sRGB", (state[8], state[9], state[11])))
            anisotropic = state[6] == 3 and state[10] > 1
            kinds_of_filter.add((mips, "anisotropic" if anisotropic else
                                 FILTERS.get(min(state[6], 2), "?")))
            keys.append(("filter by shader", (*where_drawn, index, texture.kind, mips, state[6],
                                              state[5], state[7], state[10], state[8])))
            keys.append(("sampled format", (format_name(texture.fmt),
                                            flag_names(texture.usage, USAGES))))
            if texture.usage & 2:
                keys.append(("depth texture sampled", (texture.name(), name, index, state[6],
                                                       state[5])))
            for owner, where in owners:
                if owner is texture:
                    self.now["feedback state changes"] += 1
                    keys.append(("feedback", (name, index, texture.name(), where)))
        # One for each draw: what kinds of textures it samples, and how
        keys.append(("draws by filter", (*where_drawn, tuple(sorted(kinds_of_filter)))))
        self.sampler_keys = keys
        self.dirty_samplers = False

    def draw(self, function, args):
        if self.dirty_state:
            self.refresh_state()
        if self.dirty_samplers:
            self.refresh_samplers()
        for group, key in self.sampler_keys:
            self.count[group][key] += 1
        now = self.now
        now["draws"] += 1
        self.count["draw state"][self.state_key] += 1
        part = self.frame // 100
        self.count["targets by 100 frames"][(part, self.state_key[0])] += 1
        self.count["pixel shaders by 100 frames"][(part, self.ps or FIXED)] += 1
        short = function.rsplit(":", 1)[-1]
        self.count["draw call"][(short, args["PrimitiveType"])] += 1
        primitives = args.get("PrimitiveCount", args.get("primCount", 0))
        now["primitives"] += primitives
        if short.endswith("UP"):
            now["up draws"] += 1
            size = len(args.get("pVertexStreamZeroData") or b"")
            self.count["up bytes"][size if size < 1024 else size // 1024 * 1024] += 1

        vs, ps = self.vs or FIXED, self.ps or FIXED
        if self.pretransformed():
            now["pretransformed draws"] += 1
            self.count["pretransformed draws"][(vs, ps, self.material(ps))] += 1
        for name in (vs, ps):
            info = self.shader_info.get(name)
            if info:
                info["draws"] += 1
                if info["first_draw"] is None:
                    info["first_draw"] = self.frame
                    now["first draw of shader"] += 1
        pair = self.pairs.get((vs, ps))
        if pair is None:
            pair = self.pairs[(vs, ps)] = [self.frame, 0]
        pair[1] += 1
        if self.is_extra(vs) or self.is_extra(ps):
            self.extra_draw(vs, ps, short, args["PrimitiveType"])
        self.uploads_since_draw.clear()
        if vs == FIXED or ps == FIXED:
            now["fixed function draws"] += 1
            layout = self.decl_names.get(self.decl[1]) if self.decl[0] == "decl" \
                else f"FVF {self.decl[1]:#x}"
            stages = tuple((i, self.tss.get((i, 1)), self.tss.get((i, 2)), self.tss.get((i, 3)),
                            self.tss.get((i, 4))) for i in range(2)) if ps == FIXED else None
            target = self.targets.get(0)
            self.count["fixed function"][(vs, ps, layout, stages,
                                          target.name() if target else "null")] += 1
        else:
            self.count["draw layout"][self.decl_names.get(self.decl[1], str(self.decl))] += 1
        info = self.shader_info.get(ps)
        if info and info["inverted"]:
            values = tuple(self.bools["ps"][:13])
            self.count["if !b draws"][(ps, values)] += 1
        known = self.pipelines.get(self.pipeline_key)
        if known is None:
            self.pipelines[self.pipeline_key] = self.frame
            now["new pipelines"] += 1
        if self.freq.get(0, 1) != 1 or self.freq.get(1, 1) != 1:
            now["instanced draws"] += 1
            self.count["instancing"][(hex(self.freq.get(0, 1) & 0xC0000000),
                                      hex(self.freq.get(1, 1) & 0xFFFFFFFF))] += 1
        target_key = self.state_key[0]
        if target_key != self.pass_key:
            now["passes"] += 1
            self.pass_key = target_key
            if self.detailed():
                self.pass_list.append({"target": target_key, "viewport": self.viewport,
                                       "draws": 0, "primitives": 0, "ps": Counter(), "events": []})
        if self.detailed() and self.pass_list:
            item = self.pass_list[-1]
            item["draws"] += 1
            item["primitives"] += primitives
            item["ps"][self.material(ps if ps != FIXED else vs)] += 1

    def is_extra(self, name):
        """Whether the shader is one that the dump does not have."""
        info = self.shader_info.get(name)
        return info is not None and not info["in_dump"]

    def extra_draw(self, vs, ps, function, topology):
        """Count what surrounds a draw with a shader that is not in the dump."""
        rs = self.rs
        layout = self.decl_names.get(self.decl[1], "?") if self.decl[0] == "decl" \
            else f"FVF {self.decl[1]:#x}"
        strides = tuple(self.streams.get(i, (0, 0, 0))[2] for i in range(2))
        frequencies = tuple(hex(self.freq.get(i, 1)) for i in range(2))
        blend = (rs[19], rs[20], rs[171], rs[206]) if rs[27] else "opaque"
        self.count["extra shaders: draws"][(vs, ps, layout, function, topology)] += 1
        self.count["extra shaders: streams"][(vs, strides, frequencies)] += 1
        self.count["extra shaders: states"][
            (ps, f"blend {blend}", f"alpha test {rs[15]}", f"stencil {rs[52]}",
             f"write mask {rs[168]}")] += 1
        info = self.shader_info.get(ps)
        for index in info["samplers"] if info else ():
            texture = self.bound.get(index)
            state = self.ss[index]
            self.count["extra shaders: textures"][
                (ps, f"s{index}", f"{format_name(texture.fmt)} {texture.kind}" if texture else "null",
                 f"address {state[1]} {state[2]}",
                 f"filter {state[6]} {state[5]} {state[7]}")] += 1
        for (stage, kind, start, count), amount in self.uploads_since_draw.items():
            self.count["extra shaders: constants"][
                (vs if stage == "vs" else ps, f"{kind}{start}", count)] += amount

    def pretransformed(self):
        """Direct3D skips the vertex shader when the position is already transformed."""
        kind, value = self.decl
        if kind == "fvf":
            return value & 0x400E == 0x4  # D3DFVF_XYZRHW
        return "POSITIONT" in self.decl_names.get(value, "")

    def event(self, text):
        if self.detailed():
            self.pass_list.append({"event": text})
            self.pass_key = None

    # ----- calls --------------------------------------------------------------------------------

    def set_value(self, table, key, value, name):
        self.now["set " + name] += 1
        if table.get(key) == value:
            self.now["redundant " + name] += 1
            return False
        table[key] = value
        return True

    def lock(self, kind, pointer, level, args, data_name):
        owner = self.textures.get(pointer)
        rect = args.get("pRect") or args.get("pBox")
        flags = flag_names(args["Flags"], LOCKS)
        if owner:
            self.bump("lock texture", (kind, POOLS[owner.pool], flag_names(owner.usage, USAGES),
                                       flags, "part" if rect else "whole"))
        self.now["texture locks"] += 1
        data = (args.get(data_name) or [None])[0]
        if data:
            self.locked[data["pBits"]] = (owner, level, bool(rect))

    def memcpy(self, args):
        data = args["src"]
        size = len(data) if isinstance(data, bytes) else 0
        entry = self.locked.pop(args["dest"], None)
        if entry is None:
            self.now["other bytes"] += size
            return
        owner, level, partial = entry
        if owner == "buffer":
            self.now["buffer bytes"] += size
            return
        self.now["texture bytes"] += size
        if owner is None or partial:
            return
        digest = hashlib.sha1(data).digest()[:12]
        owner.hashes[level] = digest
        if owner.kind != "2D":
            return
        if level == 0:
            first = self.content.get(digest)
            if first is None:
                self.content[digest] = [self.frame, owner.name(), owner.levels, 1]
            else:
                first[3] += 1
        elif isinstance(level, int) and max(owner.width, owner.height) >> level >= 4:
            self.lower_levels.setdefault(digest, (self.frame, owner.name(), level))

    def call(self, number, thread, function, arguments, result):
        now = self.now
        now["calls"] += 1
        self.last_call = number
        self.thread = thread
        self.count["function"][function] += 1
        self.count["thread"][thread] += 1
        if thread != self.main_thread:
            self.bump("other threads", (thread, function))
        runs = self.runs
        if runs and runs[-1][0] == function:
            runs[-1][1] += 1
        else:
            runs.append([function, 1])
            if self.follow is not None:
                self.follow.append(runs[-1])
                if len(self.follow) >= RUNS_AROUND_RESET:
                    self.follow = None
        # Release returns a count, everything else an HRESULT, a number or a pointer
        if isinstance(result, int) and (result < 0 or result & 0xFFFF0000 == 0x88760000):
            self.bump("failed", (function, hex(result & 0xFFFFFFFF)))
        known = self.handlers.get(function)
        if known is None:
            method = function.rsplit(":", 1)[-1]
            known = self.handlers[function] = (getattr(self, "on_" + method, None),
                                               method if method in EVENT_FUNCTIONS else None)
        handler, event = known
        if not handler and not event:
            return
        args = dict(arguments)
        try:
            if event:
                self.log(event, {k: self.plain(v) for k, v in args.items()
                                 if k not in EVENT_HIDDEN and not k.startswith("pp")},
                         result, number)
            if handler:
                handler(function, args, result, number)
        except (KeyError, IndexError, TypeError, ValueError, AttributeError) as error:
            # Most of all calls that failed and have no result. One of them must not end the run.
            self.bump("not counted", (function, type(error).__name__, hex((result or 0) & 0xFFFFFFFF)))

    def on_Release(self, function, args, result, number):
        if result != 0:
            return
        pointer = args["this"]
        for name, table in (("texture", self.textures), ("surface", self.surfaces),
                            ("buffer", self.buffers), ("query", self.queries)):
            found = table.pop(pointer, None)
            if found is not None:
                self.now[f"destroyed {name}"] += 1
                if isinstance(found, Texture) and found.usage & 3 or isinstance(found, Surface):
                    self.log("destroy", found.name(), None, number)

    def on_memcpy(self, function, args, result, number):
        self.memcpy(args)

    def on_SetRenderState(self, function, args, result, number):
        state, value = args["State"], args["Value"]
        values = self.count["render state"]
        key = (state, value)
        values[key] += 1
        if self.set_value(self.rs, state, value, "render state"):
            self.dirty_state = True
            if state in (7, 14):
                self.dirty_samplers = True

    def on_SetSamplerState(self, function, args, result, number):
        sampler, state, value = args["Sampler"], args["Type"], args["Value"]
        self.count["sampler state"][(state, value)] += 1
        if 5 <= state <= 10:
            self.count["filter state by sampler"][(len(self.resets), sampler, state, value)] += 1
        if sampler >= 16:
            self.bump("vertex samplers", (sampler, state))
        if self.set_value(self.ss[sampler], state, value, "sampler state"):
            self.dirty_samplers = True

    def on_SetTextureStageState(self, function, args, result, number):
        self.count["texture stage state"][(args["Stage"], args["Type"], args["Value"])] += 1
        if self.set_value(self.tss, (args["Stage"], args["Type"]), args["Value"], "stage state"):
            self.dirty_samplers = True

    def on_SetTexture(self, function, args, result, number):
        stage = args["Stage"]
        texture = self.textures.get(args["pTexture"]) if args["pTexture"] else None
        if stage >= 16:
            self.bump("vertex textures", stage)
        if args["pTexture"] and texture is None:
            self.bump("unknown object", "texture")
        if self.set_value(self.bound, stage, texture, "texture"):
            self.dirty_samplers = True

    def on_SetVertexShader(self, function, args, result, number):
        name = self.shaders.get(args["pShader"], 0) if args["pShader"] else 0
        now = self.now
        now["set shader"] += 1
        if name == self.vs:
            now["redundant shader"] += 1
        self.vs, self.dirty_state = name, True

    def on_SetPixelShader(self, function, args, result, number):
        name = self.shaders.get(args["pShader"], 0) if args["pShader"] else 0
        now = self.now
        now["set shader"] += 1
        if name == self.ps:
            now["redundant shader"] += 1
        self.ps, self.dirty_state, self.dirty_samplers = name, True, True

    def on_SetVertexDeclaration(self, function, args, result, number):
        self.decl, self.dirty_state = ("decl", args["pDecl"]), True

    def on_SetFVF(self, function, args, result, number):
        self.bump("FVF", hex(args["FVF"]))
        if args["FVF"]:
            self.decl, self.dirty_state = ("fvf", args["FVF"]), True

    def on_CreateVertexDeclaration(self, function, args, result, number):
        elements = []
        for item in args["pVertexElements"]:
            if item["Stream"] == 0xFF:
                break
            method = f" method {item['Method']}" if item["Method"] else ""
            elements.append(f"{item['Stream']}:{item['Offset']} {DECL_TYPES[item['Type']]} "
                            f"{DECL_USAGES[item['Usage']]}{item['UsageIndex']}{method}")
        name = ", ".join(elements)
        self.decl_names[args["ppDecl"][0]] = name
        self.bump("create declaration", name)

    def constants_set(self, stage, args):
        start, count = args["StartRegister"], args["Vector4fCount"]
        self.count[f"{stage} constants"][(start, count)] += 1
        self.uploads_since_draw[(stage, "c", start, count)] += 1
        self.now[f"{stage} constant calls"] += 1
        self.now[f"{stage} constant registers"] += count
        data = args["pConstantData"]
        table = self.constants[stage]
        same = True
        for i in range(count):
            value = data[4 * i:4 * i + 4]
            if table.get(start + i) != value:
                table[start + i] = value
                same = False
        if same:
            self.now[f"redundant {stage} constants"] += 1

    def on_SetVertexShaderConstantF(self, function, args, result, number):
        self.constants_set("vs", args)

    def on_SetPixelShaderConstantF(self, function, args, result, number):
        self.constants_set("ps", args)

    def bools_set(self, stage, args):
        start = args["StartRegister"]
        self.count[f"{stage} bool constants"][(start, args["BoolCount"])] += 1
        self.now["bool constant calls"] += 1
        self.uploads_since_draw[(stage, "b", start, args["BoolCount"])] += 1
        for i, value in enumerate(args["pConstantData"]):
            self.bools[stage][start + i] = int(bool(value))
        self.dirty_state = True

    def on_SetVertexShaderConstantB(self, function, args, result, number):
        self.bools_set("vs", args)

    def on_SetPixelShaderConstantB(self, function, args, result, number):
        self.bools_set("ps", args)

    def on_CreateVertexShader(self, function, args, result, number):
        self.shader_created("vs", args, result, number)

    def on_CreatePixelShader(self, function, args, result, number):
        self.shader_created("ps", args, result, number)

    def on_CreateTexture(self, function, args, result, number):
        if result == D3D_OK:
            self.new_texture(args["ppTexture"][0], "2D", args, args["Width"], args["Height"], 1)

    def on_CreateCubeTexture(self, function, args, result, number):
        if result == D3D_OK:
            edge = args["EdgeLength"]
            self.new_texture(args["ppCubeTexture"][0], "cube", args, edge, edge, 1)

    def on_CreateVolumeTexture(self, function, args, result, number):
        if result == D3D_OK:
            self.new_texture(args["ppVolumeTexture"][0], "3D", args, args["Width"],
                             args["Height"], args["Depth"])

    def create_surface(self, args, kind):
        surface = Surface(args["Format"], args["Width"], args["Height"],
                          args.get("MultiSample", 0), kind=kind, pool=args.get("Pool", 0))
        self.surfaces[args["ppSurface"][0]] = surface
        self.bump("create surface", (surface.name(), args.get("MultisampleQuality"),
                                     POOLS[args.get("Pool", 0)]))
        self.count["create surface first frame"].setdefault(surface.name(), self.frame)

    def on_CreateRenderTarget(self, function, args, result, number):
        self.create_surface(args, "render target")

    def on_CreateDepthStencilSurface(self, function, args, result, number):
        self.create_surface(args, "depth surface")

    def on_CreateOffscreenPlainSurface(self, function, args, result, number):
        self.create_surface(args, "plain surface")

    def on_GetSurfaceLevel(self, function, args, result, number):
        self.level_surface(args, "ppSurfaceLevel", args["Level"], None)

    def on_GetCubeMapSurface(self, function, args, result, number):
        self.level_surface(args, "ppCubeMapSurface", args["Level"], args["FaceType"])

    def level_surface(self, args, name, level, face):
        texture = self.textures.get(args["this"])
        if texture is None:
            self.bump("unknown object", "texture of surface")
            return
        self.surfaces[args[name][0]] = Surface(
            texture.fmt, max(texture.width >> level, 1), max(texture.height >> level, 1), 0,
            texture, level if face is None else (face, level), "texture", texture.pool)

    def default_surface(self, pointer, depth):
        if pointer not in self.surfaces and self.present:
            params = self.present
            self.surfaces[pointer] = Surface(
                params["AutoDepthStencilFormat"] if depth else params["BackBufferFormat"],
                params["BackBufferWidth"], params["BackBufferHeight"], params["MultiSampleType"],
                kind="auto depth" if depth else "back buffer")
        return self.surfaces.get(pointer)

    present = None
    main_thread = None

    def on_CreateDevice(self, function, args, result, number):
        params = args["pPresentationParameters"][0]
        self.bump("create device", json.dumps({
            "function": function, "call": number, "adapter": args["Adapter"],
            "device type": args["DeviceType"], "result": result,
            "behavior": flag_names(args["BehaviorFlags"], BEHAVIOR),
            **{k: v for k, v in params.items() if k != "hDeviceWindow"},
        }))
        if result == D3D_OK:
            self.present = params
            self.main_thread = self.thread

    on_CreateDeviceEx = on_CreateDevice

    def on_Reset(self, function, args, result, number):
        params = args["pPresentationParameters"][0]
        self.bump("reset", json.dumps({"call": number, "frame": self.frame, "result": result,
                                       **{k: v for k, v in params.items()
                                          if k != "hDeviceWindow"}}))
        after = []
        self.resets.append({"call": number, "frame": self.frame, "result": result,
                            "live": self.live_objects(), "before": [list(run) for run in self.runs],
                            "after": after})
        self.follow = after
        if result == D3D_OK:
            self.present = params
            self.start_state()

    on_ResetEx = on_Reset

    def start_state(self):
        """Go back to the state of a new device, which a successful Reset leaves."""
        params = self.present
        self.surfaces = {pointer: surface for pointer, surface in self.surfaces.items()
                         if surface.kind not in ("back buffer", "auto depth")}
        size = params["BackBufferWidth"], params["BackBufferHeight"], params["MultiSampleType"]
        self.targets = {0: Surface(params["BackBufferFormat"], *size, kind="back buffer")}
        self.depth = Surface(params["AutoDepthStencilFormat"], *size, kind="auto depth") \
            if params["EnableAutoDepthStencil"] else None
        self.rs = dict(DEFAULT_RENDER_STATE)
        self.ss.clear()
        for table in (self.tss, self.bound, self.streams, self.freq, *self.constants.values()):
            table.clear()
        self.vs = self.ps = self.indices = 0
        self.decl = ("decl", 0)
        self.bools = {"vs": [0] * 16, "ps": [0] * 16}
        self.viewport = [0, 0, size[0], size[1]]
        self.in_scene = False
        self.dirty_state = self.dirty_samplers = True

    def on_GetRenderTarget(self, function, args, result, number):
        pointer = args["ppRenderTarget"][0] if args["ppRenderTarget"] else 0
        if pointer:
            surface = self.default_surface(pointer, False)
            if args["RenderTargetIndex"] == 0 and 0 not in self.targets:
                self.targets[0] = surface

    def on_GetBackBuffer(self, function, args, result, number):
        if args["ppBackBuffer"] and args["ppBackBuffer"][0]:
            self.default_surface(args["ppBackBuffer"][0], False)

    def on_GetDepthStencilSurface(self, function, args, result, number):
        pointer = args["ppZStencilSurface"][0] if args["ppZStencilSurface"] else 0
        if pointer:
            surface = self.default_surface(pointer, True)
            if self.depth is None:
                self.depth = surface

    def on_SetRenderTarget(self, function, args, result, number):
        index, pointer = args["RenderTargetIndex"], args["pRenderTarget"]
        surface = self.surfaces.get(pointer) if pointer else None
        if pointer and surface is None:
            self.bump("unknown object", "render target")
        self.count["render target"][(index, surface.name() if surface else "null")] += 1
        self.now["set target"] += 1
        if self.targets.get(index) is surface:
            self.now["redundant target"] += 1
        self.targets[index] = surface
        if index == 0 and surface:
            self.viewport = [0, 0, surface.width, surface.height]
        self.dirty_state = self.dirty_samplers = True

    def on_SetDepthStencilSurface(self, function, args, result, number):
        pointer = args["pNewZStencil"]
        self.depth = self.surfaces.get(pointer) if pointer else None
        if pointer and self.depth is None:
            self.bump("unknown object", "depth surface")
        self.count["depth target"][self.depth.name() if self.depth else "null"] += 1
        self.dirty_state = self.dirty_samplers = True

    def on_SetViewport(self, function, args, result, number):
        view = args["pViewport"][0]
        self.viewport = [view["X"], view["Y"], view["Width"], view["Height"]]
        self.bump("viewport depth range", (view["MinZ"], view["MaxZ"]))

    def on_StretchRect(self, function, args, result, number):
        def name(pointer):
            surface = self.surfaces.get(pointer)
            return surface.name() if surface else "unknown"

        def rect(value):
            if not value:
                return "whole"
            box = value[0]
            return f"{box['right'] - box['left']}x{box['bottom'] - box['top']}"

        key = (name(args["pSourceSurface"]), rect(args["pSourceRect"]),
               name(args["pDestSurface"]), rect(args["pDestRect"]),
               FILTERS.get(args["Filter"], args["Filter"]),
               "in scene" if self.in_scene else "outside of a scene", result)
        self.bump("StretchRect", key)
        self.now["StretchRect"] += 1
        self.event(f"StretchRect {key[0]} ({key[1]}) -> {key[2]} ({key[3]}), {key[4]}")

    def on_Clear(self, function, args, result, number):
        target = self.targets.get(0)
        self.now["clears"] += 1
        self.bump("clear", (args["Flags"], args["Count"], args["Z"], args["Stencil"]))
        view = self.viewport
        self.bump("clear viewport", (target.name() if target else "null", args["Flags"],
                                     *(view or ())))
        if self.now["draws"] == self.cleared_at and view == self.cleared_view:
            self.now["clears without a draw since the last one"] += 1
        self.cleared_at, self.cleared_view = self.now["draws"], view
        self.event(f"Clear flags {args['Flags']}, z {args['Z']}, view {view}, "
                   f"target {target.name() if target else 'null'}")

    def on_BeginScene(self, function, args, result, number):
        self.in_scene = True

    def on_EndScene(self, function, args, result, number):
        self.in_scene = False

    def on_UpdateTexture(self, function, args, result, number):
        source = self.textures.get(args["pSourceTexture"])
        target = self.textures.get(args["pDestinationTexture"])
        if source is None or target is None:
            self.bump("unknown object", "UpdateTexture")
            return
        self.now["UpdateTexture"] += 1
        self.bump("UpdateTexture", (target.kind, format_name(target.fmt),
                                    "first" if target.source is None else "again",
                                    source.levels == target.levels))
        target.source = source.serial
        if target.kind == "2D" and source.hashes.get(0):
            digest = source.hashes[0]
            self.uploads.append((self.frame, target.serial, digest, target.width, target.height,
                                 format_name(target.fmt), target.levels))

    def on_UpdateSurface(self, function, args, result, number):
        source = self.surfaces.get(args["pSourceSurface"])
        target = self.surfaces.get(args["pDestinationSurface"])
        self.now["UpdateSurface"] += 1
        self.bump("UpdateSurface", (source.name() if source else "?", target.name() if target
                                    else "?", bool(args["pSourceRect"])))

    def on_LockRect(self, function, args, result, number):
        pointer = args["this"]
        if "Surface9" in function:
            surface = self.surfaces.get(pointer)
            self.bump("lock surface", (surface.name() if surface else "?",
                                       POOLS[surface.pool] if surface else "?",
                                       flag_names(args["Flags"], LOCKS),
                                       "part" if args["pRect"] else "whole"))
            self.now["texture locks"] += 1
            if surface and args["pLockedRect"]:
                self.locked[args["pLockedRect"][0]["pBits"]] = (surface.owner, surface.level,
                                                                bool(args["pRect"]))
            return
        level = args["Level"] if "FaceType" not in args else (args["FaceType"], args["Level"])
        self.lock("cube" if "FaceType" in args else "2D", pointer, level, args, "pLockedRect")

    def on_LockBox(self, function, args, result, number):
        self.lock("3D", args["this"], args["Level"], args, "pLockedVolume")

    def create_buffer(self, kind, args, name):
        pointer = args[name][0]
        length = args["Length"]
        size_class = next((s for s in (4096, 65536, 1 << 20, 4 << 20) if length <= s), 1 << 30)
        usage = flag_names(args["Usage"], USAGES)
        self.texture_serial += 1
        self.buffers[pointer] = (kind, length, usage, args["Pool"], self.texture_serial)
        extra = hex(args["FVF"]) if kind == "vertex" else format_name(args["Format"])
        self.bump("create buffer", (kind, usage, POOLS[args["Pool"]], extra, size_class))
        if args["Usage"] & 0x200:
            self.bump("dynamic buffer", (kind, length, usage, POOLS[args["Pool"]]))
        self.now["buffers"] += 1

    def on_CreateVertexBuffer(self, function, args, result, number):
        self.create_buffer("vertex", args, "ppVertexBuffer")

    def on_CreateIndexBuffer(self, function, args, result, number):
        self.create_buffer("index", args, "ppIndexBuffer")

    def on_Lock(self, function, args, result, number):
        kind, length, usage, pool, serial = self.buffers.get(args["this"], ("?", 0, "?", 0, 0))
        size = args["SizeToLock"]
        part = "whole" if size == 0 or size >= length else "part"
        self.bump("lock buffer", (kind, usage, POOLS[pool], flag_names(args["Flags"], LOCKS), part))
        self.now["buffer locks"] += 1
        if "DYNAMIC" in usage:
            self.now["dynamic buffer locks"] += 1
            self.bump("dynamic lock", (kind, length, flag_names(args["Flags"], LOCKS)))
        if args["ppbData"]:
            self.locked[args["ppbData"][0]] = ("buffer", serial, True)

    def on_CreateQuery(self, function, args, result, number):
        kind = QUERIES.get(args["Type"], args["Type"])
        pointer = args["ppQuery"][0] if args["ppQuery"] else 0
        self.queries[pointer] = kind
        self.bump("create query", (kind, "test" if not pointer else "real", result))

    def on_Issue(self, function, args, result, number):
        self.bump("issue query", (self.queries.get(args["this"], "?"), args["dwIssueFlags"]))

    def on_GetData(self, function, args, result, number):
        self.bump("get query data", (self.queries.get(args["this"], "?"), args["dwSize"],
                                     args["dwGetDataFlags"], result))

    def on_CheckDeviceFormat(self, function, args, result, number):
        self.bump("CheckDeviceFormat", (
            format_name(args["AdapterFormat"]), RTYPES.get(args["RType"], args["RType"]),
            flag_names(args["Usage"], USAGES), format_name(args["CheckFormat"]),
            hex(result & 0xFFFFFFFF)))
        self.now["CheckDeviceFormat"] += 1

    def on_CheckDeviceMultiSampleType(self, function, args, result, number):
        levels = args["pQualityLevels"][0] if args["pQualityLevels"] else None
        self.bump("CheckDeviceMultiSampleType", (
            format_name(args["SurfaceFormat"]), args["Windowed"], args["MultiSampleType"], levels,
            hex(result & 0xFFFFFFFF)))

    def on_CheckDepthStencilMatch(self, function, args, result, number):
        self.bump("CheckDepthStencilMatch", (
            format_name(args["AdapterFormat"]), format_name(args["RenderTargetFormat"]),
            format_name(args["DepthStencilFormat"]), hex(result & 0xFFFFFFFF)))

    def on_CheckDeviceFormatConversion(self, function, args, result, number):
        self.bump("CheckDeviceFormatConversion", (
            format_name(args["SourceFormat"]), format_name(args["TargetFormat"]),
            hex(result & 0xFFFFFFFF)))

    def on_CheckDeviceType(self, function, args, result, number):
        self.bump("CheckDeviceType", (
            format_name(args["AdapterFormat"]), format_name(args["BackBufferFormat"]),
            args["bWindowed"], hex(result & 0xFFFFFFFF)))

    def on_EnumAdapterModes(self, function, args, result, number):
        self.bump("EnumAdapterModes", format_name(args["Format"]))
        mode = args["pMode"][0]
        self.bump("display mode", (mode["Width"], mode["Height"], mode["RefreshRate"]))

    def on_GetDeviceCaps(self, function, args, result, number):
        self.bump("caps", json.dumps(args["pCaps"][0], default=str))

    def on_SetStreamSourceFreq(self, function, args, result, number):
        self.bump("stream frequency", (args["StreamNumber"], hex(args["Setting"] & 0xC0000000)))
        self.freq[args["StreamNumber"]] = args["Setting"]

    def on_SetStreamSource(self, function, args, result, number):
        self.count["stream stride"][(args["StreamNumber"], args["Stride"])] += 1
        value = (args["pStreamData"], args["OffsetInBytes"], args["Stride"])
        self.set_value(self.streams, args["StreamNumber"], value, "stream")

    def on_SetIndices(self, function, args, result, number):
        self.now["set indices"] += 1
        if args["pIndexData"] == self.indices:
            self.now["redundant indices"] += 1
        self.indices = args["pIndexData"]

    def on_SetTransform(self, function, args, result, number):
        self.bump("transform", args["State"])

    def on_SetClipPlane(self, function, args, result, number):
        self.bump("clip plane", args["Index"])

    def on_SetGammaRamp(self, function, args, result, number):
        ramp = args["pRamp"][0]
        linear = all(v == i * 257 for name in ("red", "green", "blue")
                     for i, v in enumerate(ramp[name]))
        self.bump("gamma ramp", (args["Flags"], "identity" if linear else "other", self.frame))

    def on_DrawPrimitive(self, function, args, result, number):
        self.draw(function, args)

    on_DrawIndexedPrimitive = on_DrawPrimitive
    on_DrawPrimitiveUP = on_DrawPrimitive
    on_DrawIndexedPrimitiveUP = on_DrawPrimitive

    def on_Present(self, function, args, result, number):
        self.bump("present", (bool(args["pSourceRect"]), bool(args["pDestRect"]),
                              bool(args["hDestWindowOverride"]), args.get("dwFlags"), result))
        self.now["last call"] = number
        self.frames.append(dict(self.now))
        if self.detailed():
            self.details[self.frame] = self.pass_list
        self.pass_list, self.pass_key = [], None
        self.cleared_at = None
        self.now = Counter()
        self.frame += 1

    on_PresentEx = on_Present

    # ----- result -------------------------------------------------------------------------------

    def result(self):
        small = Counter()
        delays = []
        for frame, _serial, digest, width, height, fmt, _levels in self.uploads:
            lower = self.lower_levels.get(digest)
            if lower:
                small[(fmt, max(width, height), lower[1], lower[2])] += 1
                delays.append(lower[0] - frame)
        repeats = [entry[3] for entry in self.content.values() if entry[3] > 1]
        return {
            "frames": self.frames,
            "after last frame": dict(self.now),
            "events": self.events,
            "events left out": {k: v - EVENTS_PER_FUNCTION for k, v in self.event_count.items()
                                if v > EVENTS_PER_FUNCTION},
            "resets": self.resets,
            "last call": self.last_call,
            "shaders": self.shader_info,
            "pairs": [[*key, *value] for key, value in self.pairs.items()],
            "pipelines": len(self.pipelines),
            "small copies": {
                "uploads": len(self.uploads),
                "uploads that are a small copy": len(delays),
                "delays in frames until the large one is written": delays,
                "kinds": [[list(k), v] for k, v in small.most_common(40)],
            },
            "repeated uploads": {
                "distinct contents": len(self.content), "written more than once": len(repeats),
                "extra writes": sum(repeats) - len(repeats),
            },
            "materials": {k: sorted(v) for k, v in self.materials.items()},
            "details": self.details,
            "counts": {group: [[k, v] for k, v in counter.most_common()]
                       for group, counter in self.count.items()},
            # In the order of "counts"
            "first frames": {group: [counter.first.get(k) for k, _ in counter.most_common()]
                             for group, counter in self.count.items()},
        }


def collect(options):
    manifest = json.loads(options.manifest.read_text()) if options.manifest.exists() else {}
    dump = {path.stem for path in options.shaders.glob("*")} if options.shaders.exists() else set()
    frames = {int(item) for item in options.frames.split(",") if item}
    known = {path.stem for path in options.known.glob("*")} if options.known.exists() else set()
    collector = Collector(manifest, dump, frames, options.every, known, options.extract)
    start = time.time()
    try:
        for number, thread, function, arguments, result, _flags in read_calls(sys.stdin.buffer):
            collector.call(number, thread, function, arguments, result)
            if number % 2_000_000 == 0:
                print(f"call {number}, frame {collector.frame}, {time.time() - start:.0f} s",
                      file=sys.stderr, flush=True)
    except pickle.UnpicklingError as error:
        print(f"the stream ends in the middle of a call: {error}", file=sys.stderr)
    data = collector.result()
    data["dump size"] = len(dump)
    options.output.write_text(json.dumps(data))
    print(f"{collector.last_call} calls, {collector.frame} frames, {time.time() - start:.0f} s",
          file=sys.stderr)


class MergeCounter:
    """Finds runs of draws that one indirect draw could replace.

    Two neighbors belong to one run if everything in their keys is equal. The levels allow more and more to
    differ, always including first index, vertex and count of the draw:
        same            nothing else: the backend makes one call of these already (VK_EXT_multi_draw)
        constants       float constants, which would come from an array indexed by the number of the draw
        + offsets       also the offsets of the vertex buffers
        + textures      also textures and samplers, which would need an index for each draw
        + buffers       also vertex and index buffers, which would need vertices read by the shader
    A Clear, a copy, a query and the end of the frame end every run, and draws from user memory have none.
    """

    LEVELS = {"same": (), "constants": ("constants",), "+ offsets": ("constants", "offsets"),
              "+ textures": ("constants", "offsets", "textures"),
              "+ buffers": ("constants", "offsets", "textures", "buffers")}
    # In this order the first difference is the reason that ends a run
    PARTS = ("event", "targets", "shaders", "states", "textures", "buffers", "offsets", "constants")
    SIZES = ((1, "1"), (4, "2-4"), (16, "5-16"), (1 << 30, "17+"))
    # States that only count while another one is on: state that turns them on, and those that depend on it
    DEPENDENT = ((27, (19, 20, 171, 206, 207, 208, 209, 193)), (15, (24, 25)), (7, (14, 23)),
                 (52, (53, 54, 55, 56, 57, 58, 59, 185, 186, 187, 188, 189)))

    def __init__(self, first_call):
        self.first_call, self.counting, self.frame_draws, self.frames = first_call, False, 0, 0
        self.rs, self.ss, self.tss = dict(DEFAULT_RENDER_STATE), {}, {}
        self.bound, self.streams, self.freq, self.targets = {}, {}, {}, {}
        self.vs = self.ps = self.layout = self.indices = self.depth = 0
        self.other = {}  # viewport, scissor rectangle, boolean and integer constants, transforms
        self.samplers, self.renamed = {}, Counter()
        self.table, self.before = {}, {}
        self.parts, self.dirty = {}, set(self.PARTS)
        self.last, self.event = None, None
        self.lengths = dict.fromkeys(self.LEVELS, 0)
        self.runs = {level: Counter() for level in self.LEVELS}
        self.reasons, self.alone, self.combinations = Counter(), Counter(), Counter()
        self.changed = {"vs": Counter(), "ps": Counter()}
        self.registers = Counter()
        self.totals = Counter()

    def finish(self, level):
        if self.lengths[level]:
            self.runs[level][self.lengths[level]] += 1
        self.lengths[level] = 0

    def refresh(self, args):
        dirty, parts, rs = self.dirty, self.parts, self.rs
        if "targets" in dirty:
            parts["targets"] = (tuple(sorted(self.targets.items())), self.depth, self.other.get("viewport"),
                                self.other.get("scissor") if rs[174] else None)
        if "shaders" in dirty:
            parts["shaders"] = (self.vs, self.ps, self.layout)
        if "states" in dirty:
            unused = {state for switch, states in self.DEPENDENT if not rs.get(switch) for state in states}
            fixed = tuple(sorted(self.tss.items())) if not self.ps or not self.vs else None
            parts["states"] = (tuple(sorted(item for item in rs.items() if item[0] not in unused)), fixed,
                               tuple(sorted((k, v) for k, v in self.other.items() if isinstance(k, tuple))))
        if "textures" in dirty:
            used = [*self.samplers.get(self.ps, range(8)), *(257 + i for i in self.samplers.get(self.vs, ()))]
            parts["textures"] = tuple((i, self.bound.get(i, 0), tuple(sorted(self.ss.get(i, {}).items())))
                                      for i in used)
        if "buffers" in dirty:
            parts["buffers"] = (tuple((i, buffer, stride, self.freq.get(i, 1), self.renamed[buffer])
                                      for i, (buffer, _, stride) in sorted(self.streams.items()) if buffer),
                                self.indices, self.renamed[self.indices])
            parts["offsets"] = tuple((i, offset) for i, (buffer, offset, _) in sorted(self.streams.items()) if buffer)
        dirty.clear()
        return {**parts, "topology": args["PrimitiveType"]}

    def draw(self, function, args):
        if not self.counting:
            return
        user = "UP" in function
        now = self.refresh(args)
        moved = {"vs": 0, "ps": 0}
        for (stage, register), value in self.before.items():
            if self.table[stage, register] != value:
                moved[stage] += 1
        last = self.last
        different = {part for part in self.PARTS if last is None or last.get(part) != now.get(part)}
        different.discard("event")
        different.discard("constants")
        if moved["vs"] or moved["ps"]:
            different.add("constants")
        if last is None or self.event or user or last["topology"] != now["topology"]:
            different.add("event")
        for level, allowed in self.LEVELS.items():
            if different.difference(allowed):
                self.finish(level)
            self.lengths[level] += 1
        blocking = different - {"constants"}
        if blocking:
            reason = next(part for part in self.PARTS if part in blocking)
            if reason == "event":
                reason = self.event or ("user memory" if user else "start or topology")
            self.reasons[reason] += 1
            if len(blocking) == 1:
                self.alone[reason] += 1
            self.combinations[" + ".join(sorted(blocking))] += 1
        elif "constants" in different:
            self.changed["vs"][moved["vs"]] += 1
            self.changed["ps"][moved["ps"]] += 1
            for key, value in self.before.items():
                if self.table[key] != value:
                    self.registers[key] += 1
        self.totals["draws"] += 1
        self.totals["user memory"] += user
        self.totals["instanced"] += self.freq.get(0, 1) != 1
        self.totals["changed registers"] += moved["vs"] + moved["ps"]
        self.before.clear()
        self.event = "user memory" if user else None
        self.last = now

    def constants(self, stage, args):
        start, data = args["StartRegister"], args["pConstantData"]
        for i in range(args["Vector4fCount"]):
            key, value = (stage, start + i), tuple(data[4 * i:4 * i + 4])
            self.before.setdefault(key, self.table.get(key))
            self.table[key] = value

    def store(self, table, key, value, part):
        if table.get(key) != value:
            table[key] = value
            self.dirty.add(part)

    def call(self, number, function, arguments, result):
        name = function.rsplit(":", 1)[-1]
        args = dict(arguments) if name in self.NEEDED else {}
        if name == "SetRenderState":
            self.store(self.rs, args["State"], args["Value"], "states")
            if args["State"] == 174:
                self.dirty.add("targets")
        elif name in ("SetVertexShaderConstantF", "SetPixelShaderConstantF"):
            self.constants("vs" if "Vertex" in name else "ps", args)
        elif name in ("DrawPrimitive", "DrawIndexedPrimitive", "DrawPrimitiveUP", "DrawIndexedPrimitiveUP"):
            self.draw(name, args)
        elif name == "SetTexture":
            self.store(self.bound, args["Stage"], int(args["pTexture"] or 0), "textures")
        elif name == "SetSamplerState":
            self.store(self.ss.setdefault(args["Sampler"], {}), args["Type"], args["Value"], "textures")
        elif name in ("SetVertexShader", "SetPixelShader"):
            setattr(self, "vs" if "Vertex" in name else "ps", int(args["pShader"] or 0))
            self.dirty.update(("shaders", "textures", "states"))
        elif name == "SetStreamSource":
            value = int(args["pStreamData"] or 0), args["OffsetInBytes"], args["Stride"]
            self.store(self.streams, args["StreamNumber"], value, "buffers")
        elif name == "SetStreamSourceFreq":
            self.store(self.freq, args["StreamNumber"], args["Setting"], "buffers")
        elif name == "SetIndices":
            self.indices = int(args["pIndexData"] or 0)
            self.dirty.add("buffers")
        elif name in ("SetVertexDeclaration", "SetFVF"):
            self.layout = int(args.get("pDecl") or args.get("FVF") or 0)
            self.dirty.add("shaders")
        elif name == "SetTextureStageState":
            self.store(self.tss, (args["Stage"], args["Type"]), args["Value"], "states")
        elif name == "SetRenderTarget":
            self.store(self.targets, args["RenderTargetIndex"], int(args["pRenderTarget"] or 0), "targets")
            self.other.pop("viewport", None)
        elif name == "SetDepthStencilSurface":
            self.depth = int(args["pNewZStencil"] or 0)
            self.dirty.add("targets")
        elif name == "SetViewport":
            self.store(self.other, "viewport", tuple(args["pViewport"][0].values()), "targets")
        elif name == "SetScissorRect":
            self.store(self.other, "scissor", tuple(args["pRect"][0].values()), "targets")
        elif name.startswith("Set") and name.endswith(("ConstantB", "ConstantI")):
            for i, value in enumerate(args["pConstantData"]):
                self.store(self.other, (name, args["StartRegister"], i), value, "states")
        elif name == "Lock" and args["Flags"] & 0x2000:
            self.renamed[int(args["this"])] += 1
            self.dirty.add("buffers")
        elif name in ("CreateVertexShader", "CreatePixelShader") and result == D3D_OK:
            self.samplers[int(args["ppShader"][0])] = sorted(shader_facts(args["pFunction"])[0])
        elif name in ("Clear", "StretchRect", "ColorFill", "Issue", "Reset"):
            self.event = self.event or name
        elif name in ("Present", "PresentEx"):
            for level in self.LEVELS:
                self.finish(level)
            self.last, self.event = None, "Present"
            self.frames += self.counting
            # The first frame after the start brings the state of the device up to date
            self.counting = self.counting or number >= self.first_call

    NEEDED = frozenset((
        "SetRenderState", "SetVertexShaderConstantF", "SetPixelShaderConstantF", "DrawPrimitive",
        "DrawIndexedPrimitive", "DrawPrimitiveUP", "DrawIndexedPrimitiveUP", "SetTexture", "SetSamplerState",
        "SetVertexShader", "SetPixelShader", "SetStreamSource", "SetStreamSourceFreq", "SetIndices",
        "SetVertexDeclaration", "SetFVF", "SetTextureStageState", "SetRenderTarget", "SetDepthStencilSurface",
        "SetViewport", "SetScissorRect", "SetVertexShaderConstantB", "SetPixelShaderConstantB",
        "SetVertexShaderConstantI", "SetPixelShaderConstantI", "Lock", "CreateVertexShader", "CreatePixelShader"))

    def print(self):
        draws = max(1, self.totals["draws"])
        print(f"{self.frames} frames, {dict(self.totals)}, {draws / max(1, self.frames):.0f} draws per frame")
        print(f"{'level':14} {'calls left':>10} {'draws saved':>11}  draws in runs of 1, 2-4, 5-16, 17+; of 4 and more")
        for level, runs in self.runs.items():
            sizes, many = Counter(), 0
            for length, count in runs.items():
                sizes[next(name for limit, name in self.SIZES if length <= limit)] += length * count
                many += length * count if length >= 4 else 0
            left = sum(runs.values())
            shares = "  ".join(f"{100 * sizes[name] / draws:5.1f} %" for _, name in self.SIZES)
            print(f"{level:14} {left:10} {100 * (draws - left) / draws:9.1f} %  {shares}; {100 * many / draws:5.1f} %"
                  f"  longest {max(runs, default=0)}")
        blocked = max(1, sum(self.reasons.values()))
        print("what ends a run of the level 'constants': first reason, and how often it is the only one")
        for reason, count in self.reasons.most_common():
            print(f"  {reason:20} {count:10} {100 * count / blocked:5.1f} %  alone {100 * self.alone[reason] / blocked:5.1f} %")
        for reason, count in self.combinations.most_common(12):
            print(f"    {100 * count / blocked:5.1f} %  {reason}")
        print("registers that change between two draws of a run")
        for stage, counts in self.changed.items():
            values = sorted(counts.elements())
            if values:
                print(f"  {stage}: median {percentile(values, 0.5)}, 90 % {percentile(values, 0.9)}, most {values[-1]}; "
                      + ", ".join(f"{k}: {v}" for k, v in counts.most_common(10)))
        print("  " + ", ".join(f"{stage} c{register}: {count}" for (stage, register), count in self.registers.most_common(24)))


def merge(options):
    counter = MergeCounter(options.first_call)
    for number, _thread, function, arguments, result, _flags in read_calls(sys.stdin.buffer):
        try:
            counter.call(number, function, arguments, result)
        except (KeyError, IndexError, TypeError) as error:
            counter.totals[f"not counted: {function.rsplit(':', 1)[-1]} {type(error).__name__}"] += 1
    counter.print()


def extract(options):
    """Write the shaders that the dump does not have, named as in the dump."""
    dump = {path.stem for path in options.shaders.glob("*")}
    options.output.mkdir(parents=True, exist_ok=True)
    written = set()
    for _number, _thread, function, arguments, _result, _flags in read_calls(sys.stdin.buffer):
        stage = {"CreateVertexShader": "vs", "CreatePixelShader": "ps"}.get(
            function.rsplit(":", 1)[-1])
        if stage is None:
            continue
        code = dict(arguments)["pFunction"]
        name = f"{stage}_{hashlib.sha1(code).hexdigest()[:16]}"
        if name not in dump and name not in written:
            written.add(name)
            (options.output / f"{name}.{stage}o").write_bytes(code)
    print(f"{len(written)} shaders written", file=sys.stderr)


QUERY_FUNCTIONS = {
    "Direct3DCreate9", "Direct3DCreate9Ex", "D3DPERF_SetOptions", "GetAdapterCount",
    "GetAdapterIdentifier", "GetAdapterModeCount", "EnumAdapterModes", "GetAdapterDisplayMode",
    "GetDisplayMode", "CheckDeviceType", "CheckDeviceFormat", "CheckDeviceMultiSampleType",
    "CheckDepthStencilMatch", "CheckDeviceFormatConversion", "GetDeviceCaps", "CreateDevice",
}
# Differs from machine to machine or from run to run, and nothing depends on it
QUERY_HIDDEN = {"this", "DeviceName", "DeviceIdentifier", "SubSysId", "hFocusWindow",
                "hDeviceWindow", "ppReturnedDeviceInterface"}


class FillCounter:
    """Finds which 2D textures get data, by any way that Direct3D 9 has, and which are drawn.

    Textures of the same format, size, levels, usage and pool are one group. Only the pixel shader's own
    samplers count as drawn. A texture that is created and never filled was reserved, but never used.
    """

    def __init__(self, materials, prefix):
        self.materials, self.prefix = materials, prefix  # shader -> materials
        self.frame = 0
        self.textures, self.surfaces, self.bound, self.targets = {}, {}, {}, {}
        self.groups = defaultdict(list)
        self.shaders, self.samplers, self.ps = {}, {}, 0
        self.now, self.matched, self.name, self.dirty = (), "", "", True
        self.bindings = Counter()  # (material, sampler, group) -> draws
        self.material_draws = Counter()
        self.unknown = Counter()

    def fill(self, texture, way, level=0, source=None):
        if texture is None:
            return
        # Before a texture was written, copying it moves nothing of use
        if source is not None and not source["fills"]:
            way += " from an empty one"
            texture["empty"] += 1
        else:
            texture["fills"].append(self.frame)
        texture["ways"][way] += 1
        texture["filled levels"].add(level)

    def create(self, args, result):
        if result != D3D_OK:
            return
        group = (format_name(args["Format"]).strip("'"), args["Width"], args["Height"], args["Levels"],
                 flag_names(args["Usage"], USAGES), POOLS[args["Pool"]])
        texture = {"group": group, "created": self.frame, "released": None, "fills": [], "empty": 0,
                   "ways": Counter(), "filled levels": set(), "draws": 0, "material draws": 0,
                   "first draw": None, "last draw": None, "frames": 0, "materials": Counter()}
        self.textures[args["ppTexture"][0]] = texture
        self.groups[group].append(texture)

    def draw(self):
        if self.dirty:
            found = [(i, self.bound.get(i)) for i in self.samplers.get(self.ps, ())]
            self.now = [(i, texture) for i, texture in found if texture]
            names = [m for m in self.materials.get(self.ps, ()) if m.startswith(self.prefix)]
            self.matched = "+".join(sorted(names))
            self.name = "+".join(sorted(self.materials.get(self.ps, ()))) or "not in dump"
            self.dirty = False
        for _index, texture in self.now:
            texture["draws"] += 1
            texture["materials"][self.name] += 1
            if texture["last draw"] != self.frame:
                texture["frames"] += 1
            if texture["first draw"] is None:
                texture["first draw"] = self.frame
            texture["last draw"] = self.frame
        if self.matched:
            self.material_draws[self.matched] += 1
            for index, texture in self.now:
                texture["material draws"] += 1
                self.bindings[self.matched, index, texture["group"]] += 1

    def surface(self, pointer):
        """The texture and the level that a surface belongs to, or nothing if it belongs to none."""
        return self.surfaces.get(pointer, (None, 0))

    def lock(self, args, texture, level):
        if not args["Flags"] & 0x10:  # D3DLOCK_READONLY
            self.fill(texture, "lock", level)

    def call(self, function, arguments, result):
        name = function.rsplit(":", 1)[-1]
        if name.startswith("Draw"):
            self.draw()
            return
        if name in ("Present", "PresentEx"):
            self.frame += 1
            return
        if name not in self.WANTED:
            return
        args = dict(arguments)
        try:
            self.other(name, function, args, result)
        except (KeyError, IndexError, TypeError) as error:
            self.unknown[name, type(error).__name__] += 1

    WANTED = frozenset(("CreateTexture", "CreatePixelShader", "SetPixelShader", "SetTexture", "Release",
                        "GetSurfaceLevel", "UpdateTexture", "UpdateSurface", "StretchRect", "ColorFill",
                        "GetRenderTargetData", "GetFrontBufferData", "SetRenderTarget", "LockRect", "Clear",
                        "Reset", "ResetEx", "CreateRenderTarget", "CreateDepthStencilSurface",
                        "CreateOffscreenPlainSurface"))

    def other(self, name, function, args, result):
        if name == "SetTexture":
            texture = self.textures.get(args["pTexture"]) if args["pTexture"] else None
            self.bound[args["Stage"]], self.dirty = texture, True
        elif name == "SetPixelShader":
            self.ps, self.dirty = self.shaders.get(args["pShader"], 0) if args["pShader"] else 0, True
        elif name == "Release":
            if result == 0:
                self.surfaces.pop(args["this"], None)
                texture = self.textures.pop(args["this"], None)
                if texture:
                    texture["released"] = self.frame
        elif result != D3D_OK:
            self.unknown[name, "failed"] += 1
        elif name == "CreateTexture":
            self.create(args, result)
        elif name == "CreatePixelShader":
            code = args["pFunction"]
            shader = f"ps_{hashlib.sha1(code).hexdigest()[:16]}"
            self.shaders[args["ppShader"][0]] = shader
            self.samplers[shader] = tuple(shader_facts(code)[0])
        elif name == "GetSurfaceLevel":
            self.surfaces[args["ppSurfaceLevel"][0]] = (self.textures.get(args["this"]), args["Level"])
        elif name in ("CreateRenderTarget", "CreateDepthStencilSurface", "CreateOffscreenPlainSurface"):
            self.surfaces.pop(args["ppSurface"][0], None)  # the address may have been one of a texture
        elif name == "UpdateTexture":
            self.fill(self.textures.get(args["pDestinationTexture"]), name, "all",
                      self.textures.get(args["pSourceTexture"]))
        elif name in ("UpdateSurface", "StretchRect"):
            pointer = args["pDestinationSurface" if name == "UpdateSurface" else "pDestSurface"]
            self.fill(self.surface(pointer)[0], name, self.surface(pointer)[1])
        elif name == "ColorFill":
            self.fill(self.surface(args["pSurface"])[0], name, self.surface(args["pSurface"])[1])
        elif name in ("GetRenderTargetData", "GetFrontBufferData"):
            self.fill(self.surface(args["pDestSurface"])[0], name, self.surface(args["pDestSurface"])[1])
        elif name == "SetRenderTarget":
            texture, level = self.surface(args["pRenderTarget"]) if args["pRenderTarget"] else (None, 0)
            self.fill(texture, "render target", level)
        elif name == "LockRect" and "Surface9" in function:
            self.lock(args, *self.surface(args["this"]))
        elif name == "LockRect" and "FaceType" not in args:
            self.lock(args, self.textures.get(args["this"]), args["Level"])
        elif name in ("Reset", "ResetEx"):
            self.bound, self.ps, self.dirty = {}, 0, True

    def describe(self, group):
        textures = self.groups[group]
        filled = [t for t in textures if t["fills"]]
        drawn = [t for t in textures if t["draws"]]
        ways = sum((t["ways"] for t in textures), Counter())
        times = Counter(len(t["fills"]) for t in filled)
        waits = sorted(t["first draw"] - t["fills"][0] for t in filled if t["draws"])
        span = lambda values: f"{min(values)}-{max(values)}" if values else "-"  # noqa: E731
        return {
            "group": f"{group[0]} {group[1]}x{group[2]}, {group[3]} levels, usage {group[4]}, {group[5]}",
            "created": len(textures), "created in frames": span([t["created"] for t in textures]),
            "released": sum(t["released"] is not None for t in textures),
            "filled": len(filled), "fills per texture": {str(k): v for k, v in sorted(times.items())},
            "filled in frames": span([f for t in filled for f in t["fills"]]),
            "ways": dict(ways), "drawn": len(drawn), "drawn without data": sum(not t["fills"] for t in drawn),
            "drawn in frames": span([f for t in drawn for f in (t["first draw"], t["last draw"])]),
            "samples in draws": sum(t["draws"] for t in textures),
            "of them by the material": sum(t["material draws"] for t in textures),
            "frames from data to draw": span(waits),
        }


def fills(options):
    materials = defaultdict(set)
    if options.manifest.exists():
        for effect in json.loads(options.manifest.read_text())["effects"]:
            for item in effect["passes"]:
                if item.get("ps"):
                    materials[item["ps"].rsplit(".", 1)[0]].add(effect["material"])
    counter = FillCounter(materials, options.material)
    start = time.time()
    number = 0
    for number, _thread, function, arguments, result, _flags in read_calls(sys.stdin.buffer):
        counter.call(function, arguments, result)
    print(f"{number} calls, {counter.frame} frames, {time.time() - start:.0f} s")
    print(f"\n== 2D textures of {options.format} with {options.levels} levels ==")
    for group in sorted(counter.groups, key=lambda g: (g[5], g[4], -g[1] * g[2])):
        if group[0] == options.format and group[3] == options.levels:
            print(json.dumps(counter.describe(group)))
            filled = [t for t in counter.groups[group] if t["fills"]]
            for texture in filled if group[5] == "DEFAULT" and len(filled) <= options.each else ():
                print(f"    data in frames {texture['fills']}, drawn in {texture['frames']} frames, "
                      f"{texture['first draw']}-{texture['last draw']}, by {dict(texture['materials'])}")
    print(f"\n== Draws of materials that start with {options.material} ==")
    for material, amount in counter.material_draws.most_common():
        print(f"{amount:10} {material}")
    for (material, index, group), amount in sorted(counter.bindings.items(), key=str):
        print(f"{amount:10} {material} s{index}: {group[0]} {group[1]}x{group[2]}, {group[3]} levels")
    print(f"\nnot counted: {dict(counter.unknown)}")


def query_value(value):
    """Return an argument without what identifies the machine, as something that can be a key."""
    if isinstance(value, dict):
        return tuple((k, query_value(v)) for k, v in value.items() if k not in QUERY_HIDDEN)
    if isinstance(value, (list, tuple)):
        return tuple(query_value(item) for item in value)
    return value


def queries(_options):
    """Print every distinct question about the graphics card with its answer."""
    seen = Counter()
    for _number, _thread, function, arguments, result, _flags in read_calls(sys.stdin.buffer):
        if function.rsplit(":", 1)[-1] not in QUERY_FUNCTIONS:
            continue
        if function.startswith("Direct3DCreate9"):
            result = "null" if not result else "object"
        elif isinstance(result, int):
            result = hex(result & 0xFFFFFFFF)
        seen[function, query_value(dict(arguments)), result] += 1
    for (function, arguments, result), count in seen.items():
        print(json.dumps([function, arguments, result, count]))


def shader_interface(name, code):
    """Check a shader file and return its version, inputs and outputs.

    Inputs and outputs map (usage, index) to the mask of components."""
    words = struct.unpack(f"<{len(code) // 4}I", code[:len(code) & ~3])
    stage, major, minor = words[0] >> 16, (words[0] >> 8) & 0xFF, words[0] & 0xFF
    problems = []
    if len(code) % 4:
        problems.append("the length is not a multiple of 4")
    if stage != {"vs": 0xFFFE, "ps": 0xFFFF}[name[:2]]:
        problems.append("the version token is not the one of the stage")
    if name[3:] != hashlib.sha1(code).hexdigest()[:16]:
        problems.append("the name is not the hash")
    if major < 2:
        # Instructions have no length there
        return f"{name[:2]}_{major}_{minor}", {}, {}, problems
    registers = {"in": {}, "out": {}}
    pos = 1
    while pos < len(words) and words[pos] != 0xFFFF:
        token = words[pos]
        if token & 0xFFFF == 0xFFFE:
            pos += 1 + ((token >> 16) & 0x7FFF)
            continue
        length = (token >> 24) & 0xF
        if token & 0xFFFF == 31 and length == 2 and pos + 2 < len(words):  # dcl
            usage, register = words[pos + 1], words[pos + 2]
            kind = ((register >> 28) & 7) | ((register >> 8) & 0x18)
            side = {1: "in", 6: "out"}.get(kind)
            if side:
                registers[side][(usage & 0x1F, (usage >> 16) & 0xF)] = (register >> 16) & 0xF
        pos += 1 + length
    if pos != len(words) - 1:
        problems.append("the END token is not at the end")
    return f"{name[:2]}_{major}_{minor}", registers["in"], registers["out"], problems


def manifest(options):
    """Check the files that "extract" wrote and describe them, with the pairs that the game draws."""
    data = json.loads(options.stats.read_text())
    folder = options.dump / "shaders_trace"
    expected = {name for name, info in data["shaders"].items() if not info["in_dump"]}
    files = {path.stem: path for path in sorted(folder.glob("*"))}
    problems = [f"{name}: no file" for name in expected - files.keys()]
    problems += [f"{name}: not in the statistics" for name in files.keys() - expected]
    shaders, inputs, outputs = [], {}, {}
    for name in sorted(expected & files.keys()):
        code, info = files[name].read_bytes(), data["shaders"][name]
        version, inputs[name], outputs[name], found = shader_interface(name, code)
        problems += [f"{name}: {problem}" for problem in found]
        shaders.append({"file": files[name].name, "version": version, "size": len(code),
                        "created in frame": info["first_create"], "draws": info["draws"]})
    if problems:
        sys.exit("\n".join(sorted(problems)))

    drawn = sorted(((amount, vs, ps) for vs, ps, _frame, amount in data["pairs"]
                    if vs in expected or ps in expected), reverse=True)
    groups = [("trace", drawn), ("matched", [])]
    paired = {name for _amount, *pair in drawn for name in pair}
    # Shaders without a draw get the first partner with fitting registers, better one without a draw
    partners = defaultdict(list)
    for vs in sorted(outputs):
        if vs.startswith("vs"):
            for ps in sorted(inputs):
                if ps.startswith("ps") and all(mask & ~outputs[vs].get(key, 0) == 0
                                               for key, mask in inputs[ps].items()):
                    unused = len(outputs[vs]) - 1 - len(inputs[ps])  # 1 is the position
                    partners[vs].append((unused, ps in paired, ps))
                    partners[ps].append((unused, ps in paired, vs))
    alone = []
    for name in sorted(outputs):
        if name in paired:
            continue
        if not partners[name]:
            alone.append(name)
            continue
        candidates = sorted((unused, other in paired, other)
                            for unused, _known, other in partners[name])
        other = candidates[0][2]
        paired |= {name, other}
        groups[1][1].append((0, *sorted((name, other), reverse=True)))

    # The same form as manifest.json, one value per line. Each pair is a material of its own.
    effects = []
    for kind, pairs in groups:
        for number, (amount, vs, ps) in enumerate(pairs):
            item = {"technique": kind, "pass": str(number)}
            for stage, name in (("ps", ps), ("vs", vs)):
                if name != FIXED:
                    item[stage] = f"{name}.{stage}o"
            effects.append({"material": f"{kind}_{number}", "draws": amount, "passes": [item]})
    result = {"calls": data["last call"] + 1, "frames": len(data["frames"]), "shaders": shaders,
              "effects": effects}
    output = options.dump / "manifest_trace.json"
    output.write_text(json.dumps(result, indent=1) + "\n", encoding="utf-8", newline="\n")
    print(f"{len(shaders)} shaders, all valid; versions "
          f"{dict(Counter(item['version'] for item in shaders))}; {len(groups[0][1])} pairs drawn, "
          f"{len(groups[1][1])} matched by their registers; without a partner: {alone or 'none'}")


# ----- report -----------------------------------------------------------------------------------

def percentile(values, share):
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(len(ordered) * share))] if ordered else 0


def as_float(value):
    return round(struct.unpack("<f", struct.pack("<I", value & 0xFFFFFFFF))[0], 7)


def print_counter(title, rows, limit=60):
    print(f"\n## {title} ({len(rows)} distinct, {sum(row[1] for row in rows)} in total)")
    for key, amount in rows[:limit]:
        text = " | ".join(str(part) for part in key) if isinstance(key, list) else key
        print(f"{amount:>10}  {text}")
    if len(rows) > limit:
        print(f"            ... {len(rows) - limit} more")


def report_states(title, rows, names, floats):
    print(f"\n## {title}")
    values = defaultdict(list)
    for (state, value), amount in rows:
        values[state].append((value, amount))
    for state in sorted(values):
        show = [f"{as_float(v) if state in floats else v}: {n}" for v, n in values[state][:14]]
        more = f", ... {len(values[state]) - 14} more" if len(values[state]) > 14 else ""
        print(f"{names.get(state, state)}: {', '.join(show)}{more}")


def report_frames(data):
    frames = data["frames"]
    print(f"\n## Frames: {len(frames)}, calls up to {data['last call']}")
    keys = sorted({key for frame in frames for key in frame if key != "last call"})
    print(f"{'':32}{'total':>12}{'median':>10}{'p99':>10}{'max':>10}  frame of max")
    for key in keys:
        values = [frame.get(key, 0) for frame in frames]
        print(f"{key:32}{sum(values):>12}{percentile(values, 0.5):>10}"
              f"{percentile(values, 0.99):>10}{max(values):>10}  {values.index(max(values))}")
    step = 100
    names = ["calls", "draws", "passes", "new shaders", "create vs", "create ps",
             "first draw of shader", "new pipelines", "textures", "UpdateTexture", "buffers"]
    print(f"\n### Per {step} frames (median for calls, draws and passes, else sum)")
    print("frames      " + "".join(f"{name[:12]:>13}" for name in names) + "  texture MiB")
    for start in range(0, len(frames), step):
        part = frames[start:start + step]
        row = [percentile([f.get(n, 0) for f in part], 0.5) if n in ("calls", "draws", "passes")
               else sum(f.get(n, 0) for f in part) for n in names]
        mib = sum(f.get("texture bytes", 0) for f in part) / (1 << 20)
        print(f"{start:>5}-{start + len(part) - 1:<6}" + "".join(f"{v:>13}" for v in row)
              + f"{mib:>12.1f}")


def report_shaders(data):
    shaders = data["shaders"]
    print(f"\n## Shaders: {len(shaders)} distinct, dump has {data['dump size']}")
    for stage in ("vs", "ps"):
        mine = {k: v for k, v in shaders.items() if k.startswith(stage)}
        print(f"{stage}: {sum(v['creates'] for v in mine.values())} creates, {len(mine)} distinct, "
              f"{sum(v['in_dump'] for v in mine.values())} in the dump, "
              f"{sum(v['draws'] > 0 for v in mine.values())} used in draws")
    print("not in the dump:")
    for name, info in shaders.items():
        if not info["in_dump"]:
            print(f"  {name} {info['version']} {info['size']} bytes, creates {info['creates']}, "
                  f"frame {info['first_create']}, draws {info['draws']}")
    print("with if !b:")
    for name, info in shaders.items():
        if info["inverted"]:
            print(f"  {name} b{info['inverted']} creates {info['creates']} frame "
                  f"{info['first_create']} draws {info['draws']} {data['materials'].get(name)}")
    firsts = Counter(info["first_create"] for info in shaders.values())
    print("distinct shaders by frame of first create:", dict(firsts.most_common(20)))
    lags = [i["first_draw"] - i["first_create"] for i in shaders.values()
            if i["first_draw"] is not None]
    print(f"frames from first create to first draw: median {percentile(lags, 0.5)}, "
          f"same frame {sum(lag == 0 for lag in lags)}, 1 to 10 {sum(0 < g < 11 for g in lags)}, "
          f"more {sum(lag > 10 for lag in lags)}")
    print(f"pairs drawn: {len(data['pairs'])}; pipelines (approximation): {data['pipelines']}")


def report_events(data):
    print(f"\n## Rare calls: {len(data['events'])}, left out {data['events left out']}")
    for item in data["events"]:
        name, arguments, result = item["what"]
        frames = f"{item['frame']}" + (f"-{item['last frame']}" if item["times"] > 1 else "")
        times = f" x{item['times']}" if item["times"] > 1 else ""
        print(f"frame {frames} call {item['call']}: {name}{times} {json.dumps(arguments)}"
              + (f" = {result}" if result else ""))
    for item in data["resets"]:
        print(f"\n## Reset in frame {item['frame']}, call {item['call']}, result {item['result']}")
        print("live objects:")
        for key, amount in item["live"]:
            print(f"  {amount:>6}  {' | '.join(map(str, key))}")
        for name in ("before", "after"):
            print(f"{name}: " + ", ".join(function.replace("IDirect3D", "") + (f" x{n}" if n > 1 else "")
                                         for function, n in item[name]))


def compare(options):
    """Print the keys of every counter that only the second capture has."""
    first, second = (json.loads(path.read_text()) for path in (options.first, options.second))
    left_out = {"other threads", "thread", "sampler type mismatch"}
    for group, rows in sorted(second["counts"].items()):
        if group in left_out or "100 frames" in group:
            continue
        old = {json.dumps(key) for key, _ in first["counts"].get(group, [])}
        starts = second["first frames"][group]
        new = [(key, amount, frame) for (key, amount), frame in zip(rows, starts, strict=True)
               if json.dumps(key) not in old]
        if not new:
            continue
        print(f"\n## {group}: {len(new)} new of {len(rows)}")
        for key, amount, frame in new[:options.limit]:
            if group in ("render state", "sampler state"):
                render = group == "render state"
                names, floats = (RENDER_STATES, FLOAT_STATES) if render else (SAMPLER_STATES, {8})
                key = [names.get(key[0], key[0]), as_float(key[1]) if key[0] in floats else key[1]]
            text = " | ".join(str(part) for part in key) if isinstance(key, list) else key
            print(f"{amount:>10}  first in frame {frame}: {text}")
        if len(new) > options.limit:
            print(f"            ... {len(new) - options.limit} more")


def report(options):
    data = json.loads(options.stats.read_text())
    counts = data["counts"]
    sections = {"frames": report_frames, "shaders": report_shaders, "events": report_events}
    wanted = options.section
    for name, function in sections.items():
        if not wanted or wanted == name:
            function(data)
    if not wanted or wanted == "states":
        report_states("Render states", counts.get("render state", []), RENDER_STATES, FLOAT_STATES)
        report_states("Sampler states", counts.get("sampler state", []), SAMPLER_STATES, {8})
    if not wanted or wanted == "textures":
        for name in ("small copies", "repeated uploads"):
            item = dict(data[name])
            delays = item.pop("delays in frames until the large one is written", None)
            print(f"\n## {name}: {json.dumps(item)[:3000]}")
            if delays:
                print(f"delay: median {percentile(delays, 0.5)}, p10 {percentile(delays, 0.1)}, "
                      f"p90 {percentile(delays, 0.9)}, before {sum(d > 0 for d in delays)}, "
                      f"same frame {sum(d == 0 for d in delays)}, "
                      f"after {sum(d < 0 for d in delays)}")
    if not wanted or wanted == "counts":
        for group, rows in counts.items():
            if group not in ("render state", "sampler state"):
                print_counter(group, rows, options.limit)
    if not wanted or wanted == "details":
        for frame, passes in data["details"].items():
            print(f"\n## Frame {frame}")
            for item in passes:
                if "event" in item:
                    print("  " + item["event"])
                    continue
                shaders = ", ".join(f"{k} {v}" for k, v in
                                    sorted(item["ps"].items(), key=lambda kv: -kv[1])[:6])
                print(f"- {item['target']} view {item['viewport']}: {item['draws']} draws, "
                      f"{item['primitives']} primitives: {shaders}")


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    item = commands.add_parser("collect", help="read 'apitrace pickle' from standard input")
    item.add_argument("-o", "--output", type=Path, required=True)
    item.add_argument("--manifest", type=Path, default=Path("swtor_shader_dump/manifest.json"))
    item.add_argument("--shaders", type=Path, default=Path("swtor_shader_dump/shaders"))
    item.add_argument("--frames", default="", help="frames to keep the list of passes of")
    item.add_argument("--every", type=int, default=0, help="keep the passes of every n-th frame too")
    item.add_argument("--known", type=Path, default=Path("swtor_shader_dump/shaders_trace"),
                      help="more shaders that are known already")
    item.add_argument("--extract", type=Path, help="folder for the shaders that are in neither "
                      "(game data: keep it out of the repository)")
    item.set_defaults(run=collect)
    item = commands.add_parser("manifest", help="check the extracted shaders and describe them")
    item.add_argument("stats", type=Path, help="output of 'collect'")
    item.add_argument("--dump", type=Path, default=Path("swtor_shader_dump"),
                      help="folder with shaders_trace, gets manifest_trace.json")
    item.set_defaults(run=manifest)
    item = commands.add_parser("extract", help="write shaders that are not in the dump to a folder "
                               "(game data: keep it out of the repository)")
    item.add_argument("-o", "--output", type=Path, required=True)
    item.add_argument("--shaders", type=Path, default=Path("swtor_shader_dump/shaders"))
    item.set_defaults(run=extract)
    item = commands.add_parser("merge", help="count draws that one indirect draw could replace")
    item.add_argument("--first-call", type=int, default=0, help="count from the frame after this call on")
    item.set_defaults(run=merge)
    item = commands.add_parser("fills", help="count which textures ever get data, and which are drawn")
    item.add_argument("--format", default="DXT5")
    item.add_argument("--levels", type=int, default=4, help="the character atlases have 4")
    item.add_argument("--each", type=int, default=0, metavar="N",
                      help="also list each filled texture of the groups with at most N of them")
    item.add_argument("--material", default="Atlas", help="start of the names of materials to list")
    item.add_argument("--manifest", type=Path, default=Path("swtor_shader_dump/manifest.json"))
    item.set_defaults(run=fills)
    item = commands.add_parser("queries", help="print what the game asks about the graphics card")
    item.set_defaults(run=queries)
    item = commands.add_parser("compare", help="print what only the second capture has")
    item.add_argument("first", type=Path)
    item.add_argument("second", type=Path)
    item.add_argument("--limit", type=int, default=60)
    item.set_defaults(run=compare)
    item = commands.add_parser("report", help="print the statistics")
    item.add_argument("stats", type=Path)
    item.add_argument("--section", choices=["frames", "shaders", "events", "states", "textures",
                                            "counts", "details"])
    item.add_argument("--limit", type=int, default=60)
    item.set_defaults(run=report)
    options = parser.parse_args()
    options.run(options)


if __name__ == "__main__":
    main()
