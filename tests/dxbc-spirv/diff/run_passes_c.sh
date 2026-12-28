#!/usr/bin/env bash
# Compares lower_io, descriptor_indexing, buffer_indexing, derivative and sync with upstream.
#
# usage: tests/dxbc-spirv/diff/run_passes_c.sh [shaders] [option sets] [name filter]
#   shaders      lower limit for the number of random HLSL shaders, besides about 400 with
#                indexed resources (default 1300)
#   option sets  how often each shader runs, with random pass options after the first time
#   COVERAGE=1   print the coverage of the ported passes, and write the lines to a file
#   UNPATCHED=1  compare with the original upstream, without the fixes that the port has
#   BUILD        build folder with the compile commands (default build-dxbc6)
#   DXVK_DIR     upstream clone (default: ../dxvk next to this repository)
#
# Run it in Git Bash. Objects are kept in $BUILD/diff.
set -e
cd "$(dirname "$0")/../../.."
root=$(pwd -W 2>/dev/null || pwd)
build="$root/${BUILD:-build-dxbc6}"
export UP="${DXVK_DIR:-$(cd ../dxvk && { pwd -W 2>/dev/null || pwd; })}/subprojects"
export OUT="$build/diff"
mkdir -p "$OUT/upstream" "$OUT/port" "$OUT/patched"

# A failed assertion in upstream becomes an exception. The driver skips and counts such shaders.
cat >"$OUT/throwing_assert.h" <<'H'
#pragma once
#include <dxbc-spirv/util/util_debug.h>
struct UpstreamAssert { const char* what; };
#undef dxbc_spv_assert
#undef dxbc_spv_unreachable
#define dxbc_spv_assert(cond) do { if (!(cond)) throw UpstreamAssert{__FILE__ ": " #cond}; } while (0)
#define dxbc_spv_unreachable(cond) throw UpstreamAssert{__FILE__ ": unreachable"}
H
export UPFLAGS="-std=c++17 -O1 -w -include $OUT/throwing_assert.h -isystem $UP"

find "$UP"/dxbc-spirv/{util,ir,sm3,dxbc,tests/api} -name '*.cpp' ! -name 'test_api_dump.cpp' \
  ! -name 'ir_pass_descriptor_indexing.cpp' ! -name 'ir_pass_buffer_indexing.cpp' \
  ! -name 'ir_pass_derivative.cpp' -print0 \
  | xargs -0 -P 12 -I{} bash -c 'o="$OUT/upstream/$(basename "$1" .cpp).o"
      [[ -f "$o" ]] || clang++ $UPFLAGS -c "$1" -o "$o"' _ {}

# Every fix has to match exactly once, so that a change in upstream does not go unnoticed
python -I - "$UP/dxbc-spirv/ir/passes" "$OUT/patched" "$UNPATCHED" <<'P'
import pathlib, sys
FIXES = {
    # The type of the select has to be the type of its operands, which were cast to it before
    "descriptor_indexing": [("Op::Select(\n          componentType, cond,", "Op::Select(\n          dstType, cond,")],
    # Leaving the loop kept the entry without its index
    "buffer_indexing": [("                  isIndexedSelect = false;\n                  break;",
                         "                  result.resize(resultCount);\n                  break;")],
    # Instructions that the pass has just added have no block yet, and were taken for available
    "derivative": [("      auto argBlock = m_dominance->getBlockForDef(arg.getDef());\n\n      if (m_dominance->dominates(argBlock, dstBlock))",
                    "      auto argBlock = m_dominance->getBlockForDef(arg.getDef());\n"
                    "      if (!argBlock) argBlock = findContainingBlock(m_builder, arg.getDef());\n"
                    "      if (m_dominance->dominates(argBlock, dstBlock))")],
}
for name, fixes in FIXES.items():
    text = (pathlib.Path(sys.argv[1]) / f"ir_pass_{name}.cpp").read_text(encoding="utf-8")
    for old, new in [] if sys.argv[3] else fixes:
        if text.count(old) != 1:
            sys.exit(f"{name}: patch does not apply: {old!r}")
        text = text.replace(old, new)
    (pathlib.Path(sys.argv[2]) / f"ir_pass_{name}.cpp").write_text(text, encoding="utf-8")
P
for f in descriptor_indexing buffer_indexing derivative; do
  clang++ $UPFLAGS -I"$UP/dxbc-spirv/ir/passes" -c "$OUT/patched/ir_pass_$f.cpp" \
    -o "$OUT/patched/ir_pass_$f.o"
done

INC=$(python -I - "$build/compile_commands.json" <<'P'
import json, shlex, sys
for entry in json.load(open(sys.argv[1])):
    if entry['file'].replace('\\', '/').endswith('dxbc-spirv/ir/ir.cxx'):
        args, out = iter(shlex.split(entry['command'].replace('\\', '/'))), []
        for arg in args:
            if arg in ('-I', '-isystem'):
                out += [arg, next(args)]
            # The program is linked without the settings of the debug runtime library
            elif arg.startswith(('-I', '-isystem', '-D')) and arg not in ('-D_DEBUG', '-D_MT', '-D_DLL'):
                out.append(arg)
        print(' '.join(out))
        break
P
)
export INC COV=${COVERAGE:+-fprofile-instr-generate -fcoverage-mapping}
rm -f "$OUT"/port/*.o
passes=src/dxbc-spirv/ir/passes
printf '%s\0' src/dxbc-spirv/{ir,util}/*.cxx src/util/{log/log,string,env,thread}.cxx \
  $passes/{lower_io,descriptor_indexing,buffer_indexing,derivative,sync}.cxx \
  $passes/{remove_unused,scalarize,ssa}.cxx tests/dxbc-spirv/diff/driver_passes_c.cxx \
  | xargs -0 -P 12 -I{} bash -c \
    'c=; [[ $1 == *passes/* ]] && c=$COV; [[ $1 == *driver_* ]] && c="-include $OUT/throwing_assert.h"
     clang++ -std=c++23 -O1 -w $c $INC -isystem "$UP" -c "$1" -o "$OUT/port/$(tr / _ <<<"$1").o"' _ {}
clang++ $COV "$OUT"/port/*.o "$OUT"/upstream/*.o "$OUT"/patched/*.o -o "$OUT/diff_passes_c.exe"

# The HLSL compiler sometimes crashes, which ends the generator in the middle of a batch. A corpus is
# built in a temporary folder, with new batches until there are enough shaders, and only gets its name
# when it is complete. The file "count" has the number of shaders, which is checked before each run.
count_shaders() { find "$1" -name '*.bin' 2>/dev/null | wc -l; }
is_complete() { [[ -s $1/count && $(<"$1/count") -eq $(count_shaders "$1") ]]; }
finish_corpus() {
  count_shaders "$1.tmp" >"$1.tmp/count"
  mv "$1.tmp" "$1"
}

count=${1:-1300}
corpus="$OUT/corpus_$count"
if ! is_complete "$corpus"; then
  rm -rf "$corpus" "$corpus.tmp"
  seed=0
  while (($(count_shaders "$corpus.tmp") < count)); do
    ((++seed <= count / 10 + 20)) || { echo "cannot generate $count shaders" >&2; exit 1; }
    python -I tests/dxbc-spirv/diff/gen_corpus.py "$corpus.tmp" 100 $seed >/dev/null 2>&1 \
      || echo "the HLSL compiler crashed in batch $seed"
  done
  finish_corpus "$corpus"
fi

# Shaders that select one of several resources, or elements of a buffer, with an index
if ! is_complete "$OUT/corpus_indexing"; then
  rm -rf "$OUT/corpus_indexing" "$OUT/corpus_indexing.tmp"
  python -I - tests/dxbc-spirv/diff/gen_corpus.py "$OUT/corpus_indexing.tmp" <<'P'
import os, random, sys
source = open(sys.argv[1], encoding="utf-8").read()
exec(source[:source.rindex("\nmain()")])
folder, r = sys.argv[2], random.Random(11)
os.makedirs(folder)

HEAD = """cbuffer C0 : register(b0) { float4 c0; int ci; uint cu; uint cv; uint pad; };
cbuffer C1 : register(b1) { float4 a4[32]; }; cbuffer C2 : register(b2) { struct { float2 x; float y; float z; float4 w; } st[16]; };
struct S { float4 a; float3 b; uint c; };
StructuredBuffer<S> sb : register(t40); StructuredBuffer<float> sf : register(t41); ByteAddressBuffer ba : register(t42);
RWStructuredBuffer<S> rw : register(u5);
SamplerState s0 : register(s0); SamplerComparisonState sc : register(s1);
"""

def access(kind, reg):
    return {"tex": [f"t{reg}.SampleLevel(s0, uv.xy, uv.z)", f"t{reg}.Load(int3(uv.xy, 0))", f"t{reg}.Gather(s0, uv.xy)",
                    f"t{reg}.SampleGrad(s0, uv.xy, uv.zw, uv.yx)"],
            "one": [f"t{reg}.Load(p).xxxx", f"t{reg}[p + 1].xxxx"], "buf": [f"t{reg}.Load(p)", f"t{reg}[p + 1]"], "uint": [f"t{reg}.Load(int3(uv.xy, 0))"],
            "raw": [f"t{reg}.Load4(p * 4).xyzw"]}[kind]

def resource_select(n):
    kind = r.choice(["tex", "tex", "buf", "one", "uint", "raw"])
    decl = {"tex": "Texture2D<float4>", "buf": "Buffer<float4>", "one": "Buffer<float>", "uint": "Texture2D<uint4>", "raw": "ByteAddressBuffer"}[kind]
    value = "uint4" if kind in ("uint", "raw") else "float4"
    dim = r.choice([1, 1, 2, 3, 4])
    comps = "xyzw"[:dim]
    count, first, base = r.randrange(1, 7), r.choice([0, 0, 1, 3, -1]), r.choice([0, 2])
    index = r.choice(["idx", "cu", "ci"] if first >= 0 else ["ci", "(int)idx"])
    pick = r.randrange(8)
    fallback = r.choice([None, "c0", "0", "1", "asfloat(cu)", "uv"])
    regs = [base + i for i in range(count)]
    if r.random() < 0.15:
        r.shuffle(regs)
    if r.random() < 0.15:
        regs[r.randrange(count)] += 1
    text = HEAD + "".join(f"{decl} t{i} : register(t{i});\n" for i in range(base, base + count + 1))
    body = f"{value} v = ({value})({fallback or 0}); uint p = cv; float x = 0;\n"
    def assign(i):
        a = access(kind, regs[i])
        a = a[pick % len(a)] if r.random() < 0.95 else r.choice(a)
        s = f"v.{comps} = ({a}).{comps};"
        return s + (" x += 1;" if r.random() < 0.05 else "")
    order = list(range(count))
    if r.random() < 0.5:
        if r.random() < 0.3:
            r.shuffle(order)
        gap = r.random() < 0.1
        body += f"[{r.choice(['branch', 'forcecase'])}] switch ({index}) {{ "
        for i in order:
            body += f"case {first + i + (gap and i == count - 1)}: {assign(i)} break; "
        if fallback is None or r.random() < 0.3:
            body += f"default: v = {r.choice(['0', '(%s)c0' % value, 'v'])}; break; "
        body += "}\n"
    else:
        for i in order[:-1] if r.random() < 0.6 and count > 1 else order:
            body += f"[branch] if ({index} == {first + i}) {{ {assign(i)} }} else "
        body += f"{{ {assign(count - 1) if r.random() < 0.7 else 'v = 0;'} }}\n"
    result = r.choice(["(float4)v", "asfloat(v)", "(float4)v * c0", "(float4)max(v, 1)"])
    return text, body, result + " + x"

def buffer_select(n):
    kind = r.choice(["a4", "st", "sb", "sf", "ba", "tb"])
    text = HEAD + "Buffer<float4> tb : register(t43); Buffer<uint2> tu : register(t44);\n"
    index = r.choice(["idx", "cu", "ci"])
    dyn = r.choice(["", "", "cv + ", "(uint)uv.x + "])
    stride, offset = r.choice([1, 1, 2, 3]), r.randrange(4)
    member = {"a4": "", "st": r.choice([".x", ".y", ".w"]), "sb": r.choice([".a", ".b"]), "sf": "", "tb": "", "ba": ""}[kind]
    comp = r.choice([".x", ".y", ".xy", ".xyzw"]) if kind in ("a4", "tb") or member in (".a", ".w") else ""
    def element(i, s=None):
        e = f"{dyn}{offset + i * (s or stride)}"
        if kind == "ba":
            return f"asfloat(ba.Load(({e}) * 4))"
        return f"{kind}[{e}]{member}{comp}"
    count = r.randrange(2, 7)
    body = "float4 v = 0;\n"
    for _ in range(r.randrange(1, 3)):
        expression = r.choice(["0", "c0.x", element(0)])
        order = list(range(count))
        if r.random() < 0.3:
            r.shuffle(order)
        for i in order:
            compare = f"{index} == {i}u" if r.random() < 0.85 else f"{index} != {i}u"
            e = element(i) if r.random() < 0.93 else element(i, 5)
            expression = f"({compare} ? {e} : ({expression}))" if "==" in compare else f"({compare} ? ({expression}) : {e})"
        body += f"v += float4(({expression}).xxxx);\n" if not comp or r.random() < 0.5 else f"v{comp} += {expression};\n"
        offset = r.randrange(4)
    if r.random() < 0.2:
        body += f"v += {element(1)}.x;\n"
    return text, body, "v"

done = 0
for i in range(400):
    make = resource_select if i & 1 else buffer_select
    text, body, result = make(i)
    stage = r.choice(["ps", "ps", "cs", "vs"])
    code_ = {"ps": f"float4 main(float4 uv : A, nointerpolation uint idx : I) : SV_Target {{\n{body}return {result}; }}",
             "vs": f"float4 main(float4 uv : A, uint idx : I) : SV_Position {{\n{body}return {result}; }}",
             "cs": "RWTexture2D<float4> o : register(u0); [numthreads(4, 4, 1)] void main(uint3 id : SV_DispatchThreadID, uint idx : SV_GroupIndex) {\n"
                   f"float4 uv = id.xyzx;\n{body}o[id.xy] = {result}; }}"}[stage]
    code, errors = compile_hlsl(text + code_, stage + "_5_0", r.choice([0, 1 << 2, 1 << 14, 1 << 15]))
    if code is None:
        if done == 0 or "-v" in sys.argv: print(errors[:300])
        continue
    done += 1
    open(f"{folder}/{stage}_index_{i:04}.bin", "wb").write(code)
    open(f"{folder}/{stage}_index_{i:04}.hlsl", "w").write(text + code_)
print("compiled", done, "of 400 shaders with indexed resources")
if done < 390:
    sys.exit("too few shaders with indexed resources")
P
  finish_corpus "$OUT/corpus_indexing"
fi
echo "HLSL shaders: $(count_shaders "$corpus") random, $(count_shaders "$OUT/corpus_indexing") with indexed resources"

export LLVM_PROFILE_FILE="$OUT/passes_c.profraw"
status=0
"$OUT/diff_passes_c.exe" "${2:-3}" "${3:--}" "$OUT/corpus_indexing" "$corpus" || status=$?
if [[ -n $COV ]]; then
  llvm-profdata merge "$OUT/passes_c.profraw" -o "$OUT/passes_c.profdata"
  llvm-cov report "$OUT/diff_passes_c.exe" -instr-profile="$OUT/passes_c.profdata"
  llvm-cov show "$OUT/diff_passes_c.exe" -instr-profile="$OUT/passes_c.profdata" >"$OUT/passes_c_coverage.txt"
  echo "lines that were not reached are marked with 0 in $OUT/passes_c_coverage.txt"
fi
exit $status
