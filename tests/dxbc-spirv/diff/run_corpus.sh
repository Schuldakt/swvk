#!/usr/bin/env bash
# Compares the translator with upstream on the shaders of SWTOR (see swtor_shader_dump/README.md),
# from the bytecode to the SPIR-V modules, starting with the port's own front end.
#
# usage: tests/dxbc-spirv/diff/run_corpus.sh [folder with .vso and .pso files]
#                                            (default: swtor_shader_dump/shaders)
#   With swtor_shader_dump/shaders_trace, takes the pairs of shaders from manifest_trace.json. Use
#   an absolute path.
#   UNPATCHED=1  compares with the original upstream instead of the copy with the bug fixes of the port.
#                The original ignores the "!" of "if !b", so its front end gets the shader as it is and the
#                port's gets it without the "!". Both modes also check that exactly these shaders differ.
#   SPIRV_VAL    path of spirv-val. If set, also validates the modules of the port.
#   TIME=<n>     measures the translation instead, n times for each shader on one thread, in an
#                optimized build. Takes the port from the library in BUILD_REL.
#   STATS=1      only prints what the shaders use, see tools/swtor/corpus_stats.cxx. Needs BUILD_REL.
#   JOBS         number of processes (default 12)
#   BUILD        build folder with the compile commands (default build-dxbc2)
#   BUILD_REL    build folder with CMAKE_BUILD_TYPE=Release (default build-dxbc2-rel)
#   DXVK_DIR     upstream clone (default: ../dxvk next to this repository)
#
# Run it in Git Bash. Everything is kept in $BUILD/diff_corpus or $BUILD_REL/diff_corpus. Those
# folders contain translated shaders of the game: do not add them to the repository.
#
# The options in driver_legalize.cxx and driver_spirv.cxx are used as they are. tools/port/diff/shader_ir
# compares what comes around the translator, in shader_ir.cxx.
set -e
cd "$(dirname "$0")/../../.."
root=$(pwd -W 2>/dev/null || pwd)
export UP="${DXVK_DIR:-$(cd ../dxvk && { pwd -W 2>/dev/null || pwd; })}"
corpus="${1:-$root/swtor_shader_dump/shaders}"
rel="$root/${BUILD_REL:-build-dxbc2-rel}"
export JOBS=${JOBS:-12}
[[ -d $corpus ]] || { echo "there is no folder $corpus" >&2; exit 1; }

if [[ -n $TIME || -n $STATS ]]; then
  build=$rel variant=time TIME=${TIME:-1}
  [[ -f $rel/Swtor-Vk.lib ]] || { echo "build the library in $rel with CMAKE_BUILD_TYPE=Release first" >&2; exit 1; }
  grep -q 'CMAKE_BUILD_TYPE:STRING=Release' "$rel/CMakeCache.txt"
  runtime="-fms-runtime-lib=static" # as CMAKE_MSVC_RUNTIME_LIBRARY
  export OPT="-O3 -DNDEBUG $runtime"
else
  build="$root/${BUILD:-build-dxbc2}"
  variant=${UNPATCHED:+original}
  variant=${variant:-patched}
  export OPT="-O1"
fi
export OUT="$build/diff_corpus/$variant"
mkdir -p "$OUT/upstream" "$OUT/port" "$OUT/include"

INC=$(python -I - "$build/compile_commands.json" <<'P'
import json, shlex, sys
for entry in json.load(open(sys.argv[1])):
    if entry['file'].replace('\\', '/').endswith('dxbc-spirv/ir/ir.cxx'):
        args, out = iter(shlex.split(entry['command'].replace('\\', '/'))), []
        for arg in args:
            if arg in ('-I', '-isystem'):
                out += [arg, next(args)]
            elif arg.startswith(('-I', '-isystem')) or arg in ('-DNOMINMAX', '-D_WIN32_WINNT=0x0A00'):
                out.append(arg)
        print(' '.join(out))
        break
P
)
export INC="$INC -DSWVK_VERSION=\"0\""

if [[ -n $STATS ]]; then
  clang++ -std=c++23 $OPT -Wall -Wextra $INC tools/swtor/corpus_stats.cxx "$rel/Swtor-Vk.lib" -o "$OUT/corpus_stats.exe"
  exec "$OUT/corpus_stats.exe" "$corpus"
fi

python -I tests/dxbc-spirv/diff/patch_legalize.py "$UP/subprojects/dxbc-spirv" "$OUT" ${UNPATCHED:+--unpatched}
python -I - tests/dxbc-spirv/diff/driver_legalize.cxx "$OUT/generators/compile_options.inc" <<'P'
import re, sys
found = re.findall(r"^template <class O> static O compileOptions\(.*?^\}\n", open(sys.argv[1], encoding="utf-8").read(), re.S | re.M)
if len(found) != 1:
    sys.exit("compileOptions() in driver_legalize.cxx has changed")
open(sys.argv[2], "w", encoding="utf-8").write(found[0])
P

# A failed assertion in upstream becomes an exception. The optimized build has no assertions.
cat >"$OUT/throwing_assert.new" <<'H'
#pragma once
#include <cstdint>
struct UpstreamAssert { const char* what; };
extern uint32_t g_fixes;
#define SWVK_FIX(n) ((g_fixes >> (n)) & 1u)
#ifndef NDEBUG
#include <dxbc-spirv/util/util_debug.h>
#undef dxbc_spv_assert
#undef dxbc_spv_unreachable
#define dxbc_spv_assert(cond) do { if (!(cond)) throw UpstreamAssert{__FILE__ ": " #cond}; } while (0)
#define dxbc_spv_unreachable(cond) throw UpstreamAssert{__FILE__ ": unreachable"}
#endif
H
cmp -s "$OUT/throwing_assert.new" "$OUT/throwing_assert.h" \
  || cp "$OUT/throwing_assert.new" "$OUT/throwing_assert.h"

glslang=$(command -v glslang || ls /c/VulkanSDK/*/Bin/glslang.exe | tail -1)
"$glslang" --quiet --target-env vulkan1.3 --vn dxvk_dummy_frag -o "$OUT/include/dxvk_dummy_frag.h" "$UP/src/dxvk/shaders/dxvk_dummy_frag.frag"

# Objects of upstream are kept until a patched file changes
newest=$(find "$OUT/dxbc-spirv" "$OUT/throwing_assert.h" -name '*.h' -newer "$OUT/headers" 2>/dev/null | head -1)
[[ -f $OUT/headers && -z $newest ]] || rm -f "$OUT"/upstream/*.o
touch "$OUT/headers"
export UPI="$OPT -w -DNOMINMAX -include $OUT/throwing_assert.h -isystem $OUT -I$OUT/include -I$OUT/dxbc-spirv -I$UP/src/d3d9 -I$UP/src/dxvk -I$UP/src -I$UP/include/vulkan/include -I$UP/include/spirv/include"
printf '%s\0' "$UP"/src/dxvk/dxvk_{shader_ir,shader,shader_io,shader_key,pipelayout,util,format}.cpp \
  "$UP"/src/d3d9/d3d9_{shader_analysis,constant_copy}.cpp "$UP"/src/util/{log/log,util_env,util_string}.cpp \
  "$UP"/src/{spirv/spirv_code_buffer,vulkan/vulkan_names}.cpp "$OUT"/dxbc-spirv/{util,ir,ir/passes,sm3,spirv}/*.cpp \
  | xargs -0 -P "$JOBS" -I{} bash -c 'o="$OUT/upstream/$(basename "$1" .cpp).o"
      [[ $o -nt $1 ]] || clang++ -std=c++20 $UPI -c "$1" -o "$o"' _ {}
clang++ -x c++ -std=c++20 $UPI -DCORPUS_UPSTREAM_HALF -c tests/dxbc-spirv/diff/driver_corpus.cxx -o "$OUT/upstream/driver_corpus.o"

rm -f "$OUT"/port/*.o
export PORTI="$OPT -w $INC -Itests -Isrc/dxbc-spirv -I$OUT/generators -isystem $OUT -include $OUT/throwing_assert.h ${UNPATCHED:+-DUNPATCHED}"
clang++ -std=c++23 $PORTI -c tests/dxbc-spirv/diff/driver_corpus.cxx -o "$OUT/port/driver_corpus.o"
if [[ -n $TIME ]]; then
  library=$rel/Swtor-Vk.lib
else
  library=
  printf '%s\0' src/dxbc-spirv/{ir,ir/passes,util,sm3,spirv}/*.cxx src/util/{string,thread,env,log/log}.cxx \
    | xargs -0 -P "$JOBS" -I{} bash -c 'clang++ -std=c++23 $OPT -w $INC -c "$1" -o "$OUT/port/$(tr / _ <<<"$1").o"' _ {}
fi
# d3d9_shader.cpp also creates shader objects, for which the device is missing. Nothing here calls that
# code.
clang++ "$OUT"/upstream/*.o "$OUT"/port/*.o $library -luser32 -Xlinker -force:unresolved -o "$OUT/diff_corpus.exe" 2>"$OUT/link.txt" \
  || { grep -v 'undefined symbol\|>>>' "$OUT/link.txt"; exit 1; }
if grep 'undefined symbol' "$OUT/link.txt" | grep -vE 'Device|Descriptor(Heap|UpdateList|Set)|PipelineManager'; then exit 1; fi
export DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none

if [[ -n $TIME ]]; then
  "$OUT/diff_corpus.exe" time "$TIME" "$OUT/time.csv" "$corpus"
  exec python -I - "$OUT/time.csv" <<'P'
import csv, sys
rows = list(csv.reader(open(sys.argv[1])))
stages = rows[0][4:]
shaders = {side: {r[0]: list(map(float, r[2:])) for r in rows[1:] if r[1] == side and not r[0].startswith("pass ")} for side in ("upstream", "port")}
passes = {side: {r[0][5:]: (int(r[2]), float(r[3])) for r in rows[1:] if r[1] == side and r[0].startswith("pass ")} for side in ("upstream", "port")}
median = lambda v: (lambda w: w[len(w) // 2])(sorted(v))
print(f"{'ms':28}{'upstream':>10}{'port':>10}{'ratio':>8}")
def line(name, a, b):
    print(f"{name:28}{a:10.2f}{b:10.2f}{b / a if a else 0:8.2f}")
u, p = shaders["upstream"], shaders["port"]
for kind in ("", "vs", "ps"):
    keys = [k for k in u if k.startswith(kind)]
    print(f"-- {len(keys)} shaders {kind}")
    line("total", sum(u[k][1] for k in keys), sum(p[k][1] for k in keys))
    line("median", median(u[k][1] for k in keys), median(p[k][1] for k in keys))
    line("99th percentile", *(sorted(s[k][1] for k in keys)[len(keys) * 99 // 100] for s in (u, p)))
    line("largest", max(u[k][1] for k in keys), max(p[k][1] for k in keys))
print("-- total by stage ('parse only' is not part of the total)")
for i, stage in enumerate(stages):
    line(stage, sum(v[2 + i] for v in u.values()), sum(v[2 + i] for v in p.values()))
print("-- slowest shaders")
for k in sorted(p, key=lambda k: -p[k][1])[:8]:
    line(f"{k} {int(p[k][0])}", u[k][1], p[k][1])
print("-- total by pass")
for k in sorted(passes["port"], key=lambda k: -passes["port"][k][1]):
    line(k.replace("RedundantComposites", "..").replace("runResolve", "").replace("lower_consume", "consume"), passes["upstream"].get(k, (0, 0))[1], passes["port"][k][1])
P
fi

manifest="$corpus/../manifest.json"
[[ $(basename "$corpus") != shaders_trace ]] || manifest="$corpus/../manifest_trace.json"
python -I - "$manifest" >"$OUT/pairs.txt" <<'P'
import json, os, sys
if os.path.exists(sys.argv[1]):
    effects = json.load(open(sys.argv[1]))["effects"]
    for pair in sorted({(p["vs"], p["ps"]) for e in effects for p in e["passes"] if "vs" in p and "ps" in p}):
        print(*pair)
P
modules=-
if [[ -n $SPIRV_VAL ]]; then modules="$OUT/modules"; rm -rf "$modules"; mkdir -p "$modules"; fi
rm -f "$OUT"/result_*.txt
seq 0 $((JOBS - 1)) | xargs -P "$JOBS" -I{} bash -c \
  '"$OUT/diff_corpus.exe" "$@" >"$OUT/result_$1.txt" || echo "process $1 failed"' _ {} "$JOBS" "$OUT/pairs.txt" "$modules" "$corpus"
awk -F'\t' '{ n[$2] += $1 } END { for (k in n) print k ": " n[k] }' "$OUT"/result_*.txt | sort >"$OUT/result.txt"
grep -v '^pass, ' "$OUT/result.txt"
python -I - "$OUT/result.txt" <<'P'
import re, sys
table = {}
for line in open(sys.argv[1]):
    m = re.match(r"pass, ([a-z ]+), (vs|ps), (.*): (calls|calls with a change|shaders changed): (\d+)", line)
    if m:
        table.setdefault(m[3], {})[(m[1], m[2], m[4])] = int(m[5])
if table:
    columns = [(f, s) for f in ("strict", "fast", "strict alt", "fast alt") for s in ("vs", "ps")]
    print("shaders that a pass changes, and for 'strict' how many of its calls do")
    print(f"{'':48}" + "".join(f"{f + ' ' + s:>15}" for f, s in columns) + f"{'calls':>10}{'change':>10}")
    for name, v in table.items():
        print(f"{name:48}" + "".join(f"{v.get((f, s, 'shaders changed'), 0):15}" for f, s in columns)
              + "".join(f"{sum(v.get(('strict', s, k), 0) for s in ('vs', 'ps')):10}" for k in ("calls", "calls with a change")))
P

status=0
grep -q "^shards that ended: $JOBS\$" "$OUT/result.txt" || { echo "error: a process did not finish" >&2; status=1; }
! grep -q '^MISMATCHES' "$OUT/result.txt" || status=1
if [[ $modules != - ]]; then
  export SPIRV_VAL
  find "$modules" -name '*.spv' -print0 | xargs -0 -P "$JOBS" -n 50 bash -c \
    'for m; do if e=$("$SPIRV_VAL" --target-env vulkan1.3 --scalar-block-layout "$m" 2>&1); then echo valid; else
       echo "invalid $(basename "$m"): $(head -n 1 <<<"$e")"; fi; done' _ >"$OUT/validation.txt" || true
  echo "spirv-val: $(grep -c '^valid' "$OUT/validation.txt") valid," \
       "$(grep -c '^invalid' "$OUT/validation.txt") invalid, see $OUT/validation.txt"
  ! grep -q '^invalid' "$OUT/validation.txt" || status=1
fi
exit $status
