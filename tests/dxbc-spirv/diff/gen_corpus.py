"""Generates random HLSL shaders and compiles them with the system's d3dcompiler_47.dll.

usage: gen_corpus.py <output folder> [count] [seed]

The bytecode is the input of driver_passes_a.cxx. Shader Model 2 and 3 shaders cover what the D3D9
front end produces. Shader Model 5 shaders cover the paths of the passes that need arrays, structured
buffers, shared memory, minimum precision or subroutines.
"""

import ctypes
import os
import random
import sys

DLL = ctypes.WinDLL("C:/Windows/System32/d3dcompiler_47.dll")
SWZ = "xyzw"


def compile_hlsl(source, target, flags):
    code, errors = ctypes.c_void_p(), ctypes.c_void_p()
    data = source.encode()
    result = DLL.D3DCompile(data, ctypes.c_size_t(len(data)), None, None, None, b"main",
                            target.encode(), flags, 0, ctypes.byref(code), ctypes.byref(errors))

    def take(blob):
        if not blob.value:
            return b""
        table = ctypes.cast(ctypes.cast(blob, ctypes.POINTER(ctypes.c_void_p))[0],
                            ctypes.POINTER(ctypes.c_void_p))
        ptr = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(table[3])(blob)
        size = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(table[4])(blob)
        out = ctypes.string_at(ptr, size)
        ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(table[2])(blob)
        return out

    text = take(errors)
    return (take(code) if result == 0 else None), text.decode(errors="replace")


class Gen:
    """Random statements over float4 f[0-3], int4 n[0-1], uint4 u[0-1] and arrays."""

    def __init__(self, rnd, sm3, stage):
        self.r, self.sm3, self.stage = rnd, sm3, stage
        self.depth = self.loops = self.uid = 0
        self.breakable = []
        self.min16 = not sm3 and rnd.random() < 0.3
        self.dbl = not sm3 and rnd.random() < 0.15

    def pick(self, *options):
        return self.r.choice(options)

    def swz(self, n):
        return "".join(self.r.choice(SWZ) for _ in range(n))

    def idx(self, size):
        """An index into an array, constant or dynamic"""
        r = self.r.random()
        if r < 0.35:
            return str(self.r.randrange(size))
        if self.sm3:
            return self.pick(f"(int)abs(f{self.r.randrange(4)}.{self.swz(1)}) % {size}",
                             f"(int)(c1.{self.swz(1)})")
        base = self.pick(f"n0.{self.swz(1)}", f"u0.{self.swz(1)}", "ci.x", "ci.y",
                         f"(int)f1.{self.swz(1)}")
        return self.pick(f"({base}) & {size - 1}", f"({base}) & {size - 1}", base,
                         f"(({base}) & {max(size // 2 - 1, 0)}) + {self.r.randrange(max(size // 2, 1))}")

    def widx(self, size):
        """An index to write to, which differs between the threads of a group"""
        return f"(({self.idx(size)}) ^ (gi & {size - 1}))" if self.stage == "cs" else self.idx(size)

    def f1(self, d=0):
        return f"({self.f4(d)}).{self.swz(1)}"

    def f4(self, d=0):
        r = self.r
        atoms = [lambda: f"f{r.randrange(4)}.{self.swz(4)}", lambda: f"i{r.randrange(3)}.{self.swz(4)}",
                 lambda: f"c{r.randrange(2)}.{self.swz(4)}", lambda: f"ca[{self.idx(8)}].{self.swz(4)}",
                 lambda: self.pick("float4(.5,.5,.5,.5)", "float4(2,2,2,2)", "float4(0,0,0,0)", "float4(1,1,1,1)", "float4(1,2,3,4)", "float4(0,0,1,1)")]
        if self.stage != "vs" or not self.sm3:
            atoms.append(self.tex)
        if not self.sm3:
            atoms += [lambda: f"arr[{self.idx(8)}].{self.swz(4)}", lambda: f"(arr1[{self.idx(16)}]).xxxx",
                      lambda: f"icb[{self.idx(8)}].{self.swz(4)}", lambda: f"mat[{self.idx(4)}].{self.swz(4)}",
                      lambda: f"sb[{self.idx(16)}].a", lambda: f"sb[{self.idx(16)}].b.{self.swz(4).replace('w', 'x')}",
                      lambda: f"asfloat(sb[{self.idx(16)}].k[{self.idx(4)}]).xxxx",
                      lambda: f"asfloat(ba.Load4({self.idx(64)} * 4))", lambda: f"tb[{self.idx(16)}]",
                      lambda: f"asfloat(ba.Load(({self.idx(64)}) * 16 + 4)).xxxx",
                      lambda: f"asfloat(ba.Load3({self.idx(64)} * 12)).{self.swz(4).replace('w', 'x')}",
                      lambda: f"sf[{self.idx(16)}].xxxx", lambda: f"cs[{self.idx(4)}].v.{self.swz(4)}",
                      lambda: f"cs[{self.idx(4)}].s.xxxx", lambda: f"sm[{self.idx(4)}].m[{self.idx(4)}]",
                      lambda: f"asfloat({self.u4(3)})", lambda: f"asfloat({self.n4(3)})"]
            if self.min16:
                atoms += [lambda: f"(float4)h0.{self.swz(4)}", lambda: f"harr[{self.idx(4)}].{self.swz(4)}"]
            if self.stage == "cs":
                atoms += [lambda: f"gsf[{self.idx(16)}].{self.swz(4)}", lambda: f"(gs1[{self.idx(16)}]).xxxx",
                          lambda: f"gst[{self.idx(8)}].a.xyzx"]
        if self.dbl:
            atoms.append(lambda: f"((float)(db0 * (double)f0.{self.swz(1)})).xxxx")
        if d > 2 or r.random() < 0.35:
            return r.choice(atoms)()
        n = d + 1
        ops = [lambda: f"({self.f4(n)} + {self.f4(n)})", lambda: f"({self.f4(n)} * {self.f4(n)})",
               lambda: f"({self.f4(n)} - {self.f4(n)})", lambda: f"min({self.f4(n)}, {self.f4(n)})",
               lambda: f"max({self.f4(n)}, {self.f4(n)})", lambda: f"abs({self.f4(n)})",
               lambda: f"(-{self.f4(n)})", lambda: f"frac({self.f4(n)})", lambda: f"floor({self.f4(n)})",
               lambda: f"dot({self.f4(n)}, {self.f4(n)}).xxxx", lambda: f"dot({self.f4(n)}.xyz, {self.f4(n)}.yzw).xxxx",
               lambda: f"sin({self.f1(n)}).xxxx", lambda: f"rcp({self.f1(n)}).xxxx",
               lambda: f"sqrt({self.f1(n)}).xxxx", lambda: f"exp2({self.f1(n)}).xxxx",
               lambda: f"pow({self.f1(n)}, {self.f1(n)}).xxxx", lambda: f"saturate({self.f4(n)})",
               lambda: f"lerp({self.f4(n)}, {self.f4(n)}, {self.f4(n)})", lambda: f"({self.cond(n)} ? {self.f4(n)} : {self.f4(n)})",
               lambda: f"(({self.f4(n)}) < ({self.f4(n)}) ? {self.f4(n)} : {self.f4(n)})",
               lambda: f"mul(cm, {self.f4(n)})", lambda: f"normalize({self.f4(n)}.xyz).xyzx",
               lambda: f"float4({self.f1(n)}, {self.f1(n)}, {self.f1(n)}, {self.f1(n)})"]
        if self.stage == "ps" and self.target != "ps_2_0":
            ops += [lambda: f"ddx({self.f4(n)})", lambda: f"ddy({self.f4(n)})"]
        if not self.sm3:
            ops += [lambda: f"(float4)({self.n4(n)})", lambda: f"(float4)({self.u4(n)})",
                    lambda: f"f16tof32({self.u4(n)})"]
        return r.choice(ops)()

    def tex(self):
        if self.sm3:
            c = f"f{self.r.randrange(4)}"
            o = [f"tex2D(s0, {c}.xy)", f"texCUBE(s1, {c}.xyz)", f"tex3D(s2, {c}.xyz)", f"tex2Dbias(s0, {c})",
                 f"tex2Dproj(s0, {c})"]
            if self.target == "ps_3_0":
                o += [f"tex2Dlod(s0, {c})", f"tex2Dgrad(s0, {c}.xy, {c}.zw, {c}.wx)"]
            return self.r.choice(o)
        c = f"f{self.r.randrange(4)}"
        return self.pick(f"t0.SampleLevel(sm0, {c}.xy, {c}.z)", f"t0.Load(int3(n0.xy, 0))",
                         f"t1.SampleLevel(sm0, float3({c}.xy, n0.x), 0)", f"t0.GatherGreen(sm0, {c}.xy)",
                         f"t2.SampleGrad(sm0, {c}.xyz, {c}.yzw, {c}.zwx)")

    def n4(self, d=0):
        r = self.r
        atoms = [lambda: f"n{r.randrange(2)}.{self.swz(4)}", lambda: f"ci.{self.swz(4)}", lambda: f"iarr[{self.idx(8)}].{self.swz(4)}",
                 lambda: self.pick("int4(1,1,1,1)", "int4(-1,-1,-1,-1)", "int4(7,7,7,7)", "int4(1,2,3,4)", "int4(0x7fffffff,0,1,-5)"), lambda: f"sb[{self.idx(16)}].c.{self.swz(4).replace('z', 'x').replace('w', 'y')}",
                 lambda: f"(int4)ba.Load4({self.idx(64)} * 4)", lambda: f"cs[{self.idx(4)}].i.{self.swz(4)}",
                 lambda: f"iicb[{self.idx(8)}].xxxx"]
        if self.stage == "cs":
            atoms += [lambda: f"(gsi[{self.idx(16)}]).xxxx", lambda: f"gst[{self.idx(8)}].i.xxxx"]
        if d > 2 or r.random() < 0.4:
            return r.choice(atoms)()
        n = d + 1
        ops = [lambda: f"({self.n4(n)} + {self.n4(n)})", lambda: f"({self.n4(n)} * {self.n4(n)})", lambda: f"({self.n4(n)} ^ {self.n4(n)})",
               lambda: f"({self.n4(n)} & {self.n4(n)})", lambda: f"({self.n4(n)} >> 3)", lambda: f"({self.n4(n)} << {self.n4(n)})",
               lambda: f"min({self.n4(n)}, {self.n4(n)})", lambda: f"asint({self.f4(n)})", lambda: f"(int4)({self.f4(n)})",
               lambda: f"({self.cond(n)} ? {self.n4(n)} : {self.n4(n)})", lambda: f"abs({self.n4(n)})", lambda: f"(-{self.n4(n)})"]
        return r.choice(ops)()

    def u4(self, d=0):
        r = self.r
        atoms = [lambda: f"u{r.randrange(2)}.{self.swz(4)}", lambda: f"ba.Load4({self.idx(64)} * 4)", lambda: f"(ba.Load({self.idx(64)} * 4)).xxxx",
                 lambda: self.pick("uint4(1,1,1,1)", "uint4(0xffff,0xff,0xff00,1)", "uint4(1,2,3,4)", "uint4(0,0,0,0)"), lambda: f"sb[{self.idx(16)}].k[{self.idx(4)}].xxxx",
                 lambda: f"ba.Load2({self.idx(64)} * 8).xyxy", lambda: f"tu[{self.idx(16)}]"]
        if self.stage == "cs":
            atoms.append(lambda: f"(gsu[{self.idx(16)}]).xxxx")
        if d > 2 or r.random() < 0.4:
            return r.choice(atoms)()
        n = d + 1
        ops = [lambda: f"({self.u4(n)} + {self.u4(n)})", lambda: f"({self.u4(n)} * {self.u4(n)})", lambda: f"({self.u4(n)} | {self.u4(n)})",
               lambda: f"({self.u4(n)} >> 3)", lambda: f"({self.u4(n)} / {self.u4(n)})", lambda: f"({self.u4(n)} % 7)",
               lambda: f"asuint({self.f4(n)})", lambda: f"(uint4)({self.f4(n)})", lambda: f"countbits({self.u4(n)})",
               lambda: f"reversebits({self.u4(n)})", lambda: f"firstbithigh({self.u4(n)})", lambda: f"f32tof16({self.f4(n)})",
               lambda: f"max({self.u4(n)}, {self.u4(n)})"]
        return r.choice(ops)()

    def cond(self, d=0):
        c = self.pick("<", ">", ">=", "<=", "==", "!=")
        if self.sm3 or self.r.random() < 0.5:
            if self.target != "ps_2_0" and self.r.random() < 0.2 and self.sm3:
                return "b0"
            return f"({self.f1(d + 1)} {c} {self.f1(d + 1)})"
        if self.r.random() < 0.3 and d < 2:
            return f"({self.cond(d + 1)} {self.pick('&&', '||')} {self.cond(d + 1)})"
        g = self.pick(self.n4, self.u4)
        return f"(({g(d + 1)}).x {c} ({g(d + 1)}).y)"

    def mask(self):
        return "".join(c for c in SWZ if self.r.random() < 0.6) or "x"

    def store(self):
        r = self.r
        m = self.mask()
        s = m
        o = [lambda: f"f{r.randrange(4)}.{m} = ({self.f4()}).{s};"] * (4 if self.sm3 else 6)
        if self.sm3:
            if self.target != "ps_2_0" and self.stage == "ps":
                o.append(lambda: f"clip({self.f4(2)});")
            return r.choice(o)()
        o += [lambda: f"n{r.randrange(2)}.{m} = ({self.n4()}).{s};", lambda: f"u{r.randrange(2)}.{m} = ({self.u4()}).{s};",
              lambda: f"arr[{self.idx(8)}].{m} = ({self.f4()}).{s};", lambda: f"arr[{self.idx(8)}] = {self.f4()};",
              lambda: f"arr1[{self.idx(16)}] = {self.f1()};", lambda: f"iarr[{self.idx(8)}].{m} = ({self.n4()}).{s};",
              lambda: f"mat[{self.idx(4)}] = {self.f4()};"]
        if self.min16:
            o += [lambda: f"h0.{m} = ((min16float4)({self.f4()})).{s};", lambda: f"harr[{self.idx(4)}].{m} = ((min16float4)({self.f4()})).{s};",
                  lambda: f"mi.{m} = ((min16int4)({self.n4()}) + mi).{s};", lambda: f"mu.{m} = ((min16uint4)({self.u4()}) * mu).{s};",
                  lambda: f"n0.{m} = ((int4)mi).{s};", lambda: f"u0.{m} = ((uint4)mu).{s};", lambda: f"h0.{m} = (h0 * h0.wzyx + (min16float)0.5).{s};"]
        if self.dbl:
            o += [lambda: f"db0 = db0 + (double)f0.{self.swz(1)};", lambda: f"asuint(db0, u0.x, u0.y);", lambda: "db0 = asdouble(u0.x, u0.y);",
                  lambda: f"db0 = sd[{self.idx(16)}];"]
        if self.stage in ("cs", "ps"):
            o += [lambda: f"rs[{self.widx(16)}].a = {self.f4()};", lambda: f"rs[{self.widx(16)}].b.{self.swz(1).replace('w', 'z')} = {self.f1()};",
                  lambda: f"rb.Store4({self.widx(64)} * 4, {self.u4()});", lambda: f"rb.Store({self.widx(64)} * 4, asuint({self.f1()}));",
                  lambda: f"rb.InterlockedAdd({self.widx(64)} * 4, 1, u1.x);", lambda: f"rt[{self.widx(16)}] = {self.f4()};",
                  lambda: f"rt2[{'id.xy' if self.stage == 'cs' else 'n0.xy'}] = {self.f4()};", lambda: f"InterlockedMax(rs[{self.widx(16)}].k, 3u, u0.x);",
                  lambda: f"ru[{self.widx(16)}] = {self.pick(self.u4, self.f4)()}.x;", lambda: f"u0.x = rsc.IncrementCounter();",
                  lambda: f"rsc[u0.x ^ {self.widx(16)}] = {self.f4()};", lambda: f"rb.Store2({self.widx(64)} * 8, {self.u4()}.xy);"]
        if self.stage == "cs":
            o += [lambda: f"gsf[{self.widx(16)}] = {self.f4()};", lambda: f"gs1[{self.widx(16)}] = {self.f1()};",
                  lambda: f"gsi[{self.widx(16)}] = ({self.n4()}).x;", lambda: f"InterlockedAdd(gsu[{self.widx(16)}], 2u, u1.y);",
                  lambda: f"gst[{self.widx(8)}].a = {self.f4()}.xyz;", lambda: f"gst[{self.widx(8)}].i = ({self.n4()}).x;",
                  lambda: "GroupMemoryBarrierWithGroupSync();" if self.depth == 0 else "GroupMemoryBarrier();"]
        return r.choice(o)()

    def block(self, n):
        self.depth += 1
        s = " ".join(self.stmt() for _ in range(n))
        self.depth -= 1
        return "{ " + s + " }"

    def stmt(self):
        r = self.r
        x = r.random()
        if self.depth > 3 or x < 0.62 or self.target == "ps_2_0":
            return self.store() + "\n"
        flow = "" if self.sm3 and self.target.startswith("vs_2") else self.pick("[branch] ", "[branch] ", "")
        if x < 0.78:
            s = f"{flow}if ({self.cond()}) {self.block(r.randrange(1, 4))}"
            if r.random() < 0.5:
                s += f" else {self.block(r.randrange(1, 4))}"
            return s + "\n"
        if x < 0.9 and self.loops < 2:
            self.uid += 1
            v = f"l{self.uid}"
            self.loops += 1
            self.breakable.append("loop")
            lim = self.pick("4", "8", "ci.x") if not self.sm3 else self.pick("4", "6", "3")
            s = f"[loop] for (int {v} = 0; {v} < {lim}; {v}++) {self.block(r.randrange(1, 4))}"
            self.breakable.pop()
            self.loops -= 1
            return s + "\n"
        if x < 0.94 and self.breakable:
            w = self.pick("break", "continue") if self.breakable[-1] == "loop" else "break"
            return f"[branch] if ({self.cond(1)}) {{ {self.store()} {w}; }}\n"
        if x < 0.96 and not self.sm3 and self.depth > 0 and self.stage != "vs":
            return f"if ({self.cond(1)}) {{ {self.store()} {self.leave} }}\n"
        if not self.sm3 and "switch" not in self.breakable and x < 0.99:
            self.breakable.append("switch")
            a = self.pick("[branch] ", "[branch] ", "[forcecase] ", "[call] ")
            cases = r.sample(range(8), r.randrange(1, 5))
            s = f"{a}switch ({self.pick('n0.x', 'u0.y', 'ci.z', 'n1.w & 3')}) {{ "
            for c in cases:
                if a != "[call] " and r.random() < 0.2:
                    s += f"case {c + 10}: "
                s += f"case {c}: {self.block(r.randrange(1, 3))} break; "
            if r.random() < 0.6:
                s += f"default: {self.block(1)} break; "
            self.breakable.pop()
            return s + "}\n"
        return self.store() + "\n"

    def body(self, n):
        return "".join(self.stmt() for _ in range(n))

    def source(self, target):
        self.target = target
        r = self.r
        n = r.randrange(2, 14)
        if self.sm3:
            head = """float4 c0, c1; float4 ca[8]; float4x4 cm; bool b0; int i4;
sampler2D s0; samplerCUBE s1; sampler3D s2;
"""
            init = "float4 f0 = i0, f1 = i1, f2 = i2, f3 = i0 * i1;\n"
            if self.stage == "vs":
                return head + ("void main(float4 i0 : POSITION, float4 i1 : NORMAL, float4 i2 : COLOR0, out float4 o0 : POSITION, "
                               "out float4 o1 : TEXCOORD0, out float4 o2 : COLOR0) {\n") + init + self.body(n) + "o0 = f0; o1 = f1 + f3; o2 = f2; }"
            depth = self.pick("", ", out float od : DEPTH")
            pos = "float4 i2 : VPOS" if target == "ps_3_0" and r.random() < 0.3 else "float4 i2 : TEXCOORD1"
            if "VPOS" in pos:
                pos = "float2 vp : VPOS, float4 i2 : TEXCOORD1"
            return head + (f"float4 main(float4 i0 : TEXCOORD0, float4 i1 : COLOR0, {pos}{depth}) : COLOR {{\n") + init + self.body(n) + \
                ("od = f3.x; " if depth else "") + "return f0 + f1 * f2 + f3; }"
        head = """cbuffer C0 : register(b0) { float4 c0, c1; float4 ca[8]; float4x4 cm; int4 ci; };
struct CS { float4 v; int4 i; float s; float3 p; };
cbuffer C1 : register(b1) { CS cs[4]; };
struct SB { float4 a; float3 b; int2 c; uint k[4]; };
struct SM { float4x4 m; };
struct RS { float4 a; float3 b; uint k; };
StructuredBuffer<SB> sb : register(t4); StructuredBuffer<float> sf : register(t5); StructuredBuffer<SM> sm : register(t6);
ByteAddressBuffer ba : register(t7); Buffer<float4> tb : register(t8); Buffer<uint4> tu : register(t9);
Texture2D t0 : register(t0); Texture2DArray t1 : register(t1); TextureCube t2 : register(t2); SamplerState sm0 : register(s0);
RWStructuredBuffer<RS> rs : register(u1); RWByteAddressBuffer rb : register(u2); RWBuffer<float4> rt : register(u3);
RWTexture2D<float4> rt2 : register(u4); RWStructuredBuffer<uint> ru : register(u5); RWStructuredBuffer<float4> rsc : register(u6);
static const float4 icb[8] = { {1,2,3,4}, {5,6,7,8}, {0,0,1,1}, {.5,.5,2,2}, {1,0,0,1}, {3,3,3,3}, {9,8,7,6}, {0,1,0,1} };
static const int iicb[8] = { 1, 5, -2, 7, 9, 11, 0, 3 };
"""
        if self.dbl:
            head += "StructuredBuffer<double> sd : register(t10);\n"
        if self.stage == "cs":
            head += "struct GT { float3 a; int i; };\ngroupshared float4 gsf[16]; groupshared float gs1[16]; groupshared int gsi[16]; groupshared uint gsu[16]; groupshared GT gst[8];\n"
        init = """float4 f0 = i0, f1 = i1, f2 = i2, f3 = i0 * i1; int4 n0 = (int4)i1, n1 = ci; uint4 u0 = asuint(i2), u1 = 1;
float4 arr[8]; float arr1[16]; int4 iarr[8]; float4 mat[4] = { cm[0], cm[1], cm[2], cm[3] };
[unroll] for (int q = 0; q < 8; q++) { arr[q] = i0 * q; iarr[q] = q; arr1[q] = q; arr1[q + 8] = i1.x; }
"""
        if self.min16:
            init += "min16float4 h0 = (min16float4)i2; min16float4 harr[4]; [unroll] for (int w = 0; w < 4; w++) harr[w] = h0 * w; min16int4 mi = (min16int4)n0; min16uint4 mu = (min16uint4)u0;\n"
        if self.dbl:
            init += "double db0 = (double)i0.x;\n"
        if self.stage == "cs":
            self.leave = "return;"
            init += "gsf[gi] = i0; gs1[gi] = i1.x; gsi[gi] = gi; gsu[gi] = gi; gst[gi & 7].a = i2.xyz; gst[gi & 7].i = gi; GroupMemoryBarrierWithGroupSync();\n"
            return head + "[numthreads(4, 4, 1)] void main(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex) {\nfloat4 i0 = id.xyzx, i1 = gi, i2 = c0;\n" + \
                init + self.body(n) + "rt2[id.xy] = f0 + f1 + f2 + f3 + arr[id.x & 7] + arr1[id.y & 15] + mat[id.z & 3] + iarr[gi & 7]" + \
                (" + h0 + (float4)mi + (float4)mu" if self.min16 else "") + (" + (float)db0" if self.dbl else "") + "; rs[gi].k = u0.x + n0.y; }"
        if self.stage == "gs":
            self.leave = "return;"
            return head + "struct V { float4 a : A; float4 p : SV_Position; };\n[maxvertexcount(4)] void main(triangle V v[3], inout TriangleStream<V> s) {\n" \
                "float4 i0 = v[0].a, i1 = v[1].a, i2 = v[2].p;\n" + init + self.body(n) + \
                "V o; for (int e = 0; e < 3; e++) { o.a = v[e].a + f0 + arr[e]; o.p = v[e].p * f1 + iarr[n0.x & 7]; s.Append(o); } s.RestartStrip(); }"
        if self.stage == "hs":
            self.leave = "return o;"
            return head + "struct V { float4 a : A; float4 p : P; }; struct K { float e[3] : SV_TessFactor; float i : SV_InsideTessFactor; float4 z : Z; };\n" \
                "K pc(InputPatch<V, 3> v, OutputPatch<V, 3> c) { K o; float4 f = v[0].a * c[1].p; o.e[0] = f.x; o.e[1] = v[1].a.y; o.e[2] = c[2].a.z; o.i = f.w + o.e[0]; o.z = f; return o; }\n" \
                '[domain("tri")] [partitioning("fractional_odd")] [outputtopology("triangle_cw")] [outputcontrolpoints(3)] [patchconstantfunc("pc")]\n' \
                "V main(InputPatch<V, 3> v, uint ip : SV_OutputControlPointID) {\nV o = (V)0; float4 i0 = v[ip].a, i1 = v[1].a, i2 = v[2].p;\n" + init + self.body(n) + \
                "o.a = f0 + f1 + arr[ip]; o.p = f2 + f3 + iarr[ip]; return o; }"
        self.leave = "discard;" if self.stage == "ps" else ""
        out = "f0 + f1 + f2 + f3 + arr[n0.x & 7] + arr1[n1.x & 15] + mat[n0.y & 3] + iarr[n0.z & 7]" + (" + h0 + (float4)mi + (float4)mu" if self.min16 else "")
        sem = "SV_Target" if self.stage == "ps" else "SV_Position"
        return head + f"float4 main(float4 i0 : A, {self.pick('', 'nointerpolation ') if self.stage == 'ps' else ''}float4 i1 : B, float4 i2 : C) : {sem} {{\n" + init + self.body(n) + f"return {out}; }}"


def main():
    folder, count, seed = sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 600, int(sys.argv[3]) if len(sys.argv) > 3 else 1
    os.makedirs(folder, exist_ok=True)
    targets = ["ps_3_0", "vs_3_0", "ps_3_0", "vs_3_0", "ps_2_0", "vs_2_0", "ps_5_0", "cs_5_0", "cs_5_0", "ps_5_0", "vs_5_0", "gs_5_0", "hs_5_0"]
    good, bad = {}, []
    for i in range(count):
        rnd = random.Random(seed * 1000003 + i)
        target = targets[i % len(targets)]
        source = Gen(rnd, target[3] in "23", target[:2]).source(target)
        # Bit 0: skip validation of nothing, 2: skip optimization, 15: O3
        flags = rnd.choice([0, 0, 1 << 2, 1 << 15, 1 << 14])
        code, errors = compile_hlsl(source, target, flags)
        if code is None:
            source = source.replace("[branch] ", "").replace("[loop] ", "").replace("[forcecase] ", "")
            code, errors = compile_hlsl(source, target, flags)
        if code is None:
            if "-v" in sys.argv:
                bad.append(target[:4] + ' '.join([x.split(': ', 1)[-1] for x in errors.splitlines() if 'error' in x][:1])[:90])
            continue
        good[target] = good.get(target, 0) + 1
        with open(f"{folder}/{target}_{seed}_{i:05}.bin", "wb") as file:
            file.write(code)
        with open(f"{folder}/{target}_{seed}_{i:05}.hlsl", "w") as file:
            file.write(source)
    for text in sorted(set(bad), key=bad.count)[-25:]:
        print(bad.count(text), text)
    print("compiled", good, "of", count)


main()
