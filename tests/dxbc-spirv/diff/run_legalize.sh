#!/usr/bin/env bash
# Compares the whole chain with upstream: legalizeIr in one go, and the SPIR-V back end after it.
#
# usage: tests/dxbc-spirv/diff/run_legalize.sh [shaders [option sets [random modules]]]
#   shaders         number of random HLSL shaders to compile, besides 400 that index resources and
#                   buffers (default 1300)
#   option sets     how often each module runs (default 4): defaults, options of DXVK, random ones
#   random modules  number of modules that each of the two generators builds (default 6000)
#   SPIRV_SETS      number of back end option sets for each result (default 3)
#   UNPATCHED=1     only builds the original upstream, and compares with it. Needs an earlier run
#                   without it, whose list of differences has to match.
#   JOBS            number of processes (default 12)
#   BUILD           build folder with the compile commands (default build-dxbc2)
#   DXVK_DIR        upstream clone (default: ../dxvk next to this repository)
#
# The upstream copy has the bugs fixed that the port fixes, see patch_legalize.py. Every module also
# runs without the fixes, and each difference is explained with the fixes that cause it.
#
# Run it in Git Bash. Everything is kept in $BUILD/diff_legalize.
set -e
cd "$(dirname "$0")/../../.."
root=$(pwd -W 2>/dev/null || pwd)
build="$root/${BUILD:-build-dxbc2}"
upstream="${DXVK_DIR:-$(cd ../dxvk && { pwd -W 2>/dev/null || pwd; })}/subprojects/dxbc-spirv"
variant=${UNPATCHED:+original}
variant=${variant:-patched}
jobs=${JOBS:-12}
out="$build/diff_legalize"
export OUT="$out/$variant"
mkdir -p "$OUT/upstream" "$OUT/port"

python -I tests/dxbc-spirv/diff/patch_legalize.py "$upstream" "$OUT" ${UNPATCHED:+--unpatched}

# A failed assertion in upstream becomes an exception. The driver counts such modules.
cat >"$OUT/throwing_assert.new" <<'H'
#pragma once
#include <cstdint>
struct UpstreamAssert { const char* what; };
extern uint32_t g_fixes;
#define SWVK_FIX(n) ((g_fixes >> (n)) & 1u)
#include <dxbc-spirv/util/util_debug.h>
#undef dxbc_spv_assert
#undef dxbc_spv_unreachable
#define dxbc_spv_assert(cond) do { if (!(cond)) throw UpstreamAssert{__FILE__ ": " #cond}; } while (0)
#define dxbc_spv_unreachable(cond) throw UpstreamAssert{__FILE__ ": unreachable"}
H
cmp -s "$OUT/throwing_assert.new" "$OUT/throwing_assert.h" \
  || cp "$OUT/throwing_assert.new" "$OUT/throwing_assert.h"

# An object is only built again if a patched file is newer. Every file sees the patched headers.
newest=$(find "$OUT/dxbc-spirv" "$OUT/throwing_assert.h" -name '*.h' -newer "$OUT/headers" 2>/dev/null | head -1)
[[ -f $OUT/headers && -z $newest ]] || rm -f "$OUT"/upstream/*.o
touch "$OUT/headers"
find "$OUT"/dxbc-spirv/{util,ir,sm3,dxbc,spirv,tests/api} -name '*.cpp' ! -name 'test_api_dump.cpp' -print0 \
  | xargs -0 -P 12 -I{} bash -c 'o="$OUT/upstream/$(basename "$1" .cpp).o"
      [[ $o -nt $1 ]] || clang++ -std=c++17 -O1 -w -include "$OUT/throwing_assert.h" -isystem "$OUT" -c "$1" -o "$o"' _ {}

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
export INC DEFINES=${UNPATCHED:+-DUNPATCHED}
rm -f "$OUT"/port/*.o
printf '%s\0' src/dxbc-spirv/{ir,ir/passes,util,spirv}/*.cxx src/util/{log/log,string,env,thread}.cxx \
  tests/dxbc-spirv/diff/driver_legalize.cxx \
  | xargs -0 -P 12 -I{} bash -c \
    'extra=; [[ $1 == *driver_* ]] && extra="-include $OUT/throwing_assert.h -I$OUT/generators -Isrc/dxbc-spirv"
     clang++ -std=c++23 -O1 -w $extra $INC $DEFINES -isystem "$OUT" -c "$1" -o "$OUT/port/$(tr / _ <<<"$1").o"' _ {}
clang++ "$OUT"/port/*.o "$OUT"/upstream/*.o -o "$OUT/diff_legalize.exe"

# The HLSL compiler sometimes crashes, which ends the generator in the middle of a batch. A corpus is
# built in a temporary folder, with new batches until there are enough shaders, and only gets its name
# when it is complete. The file "count" has the number of shaders, which is checked before each run.
count_shaders() { find "$1" -name '*.bin' 2>/dev/null | wc -l; }
is_complete() { [[ -s $1/count && $(<"$1/count") -eq $(count_shaders "$1") ]]; }
finish_corpus() {
  count_shaders "$1.tmp" >"$1.tmp/count"
  mv "$1.tmp" "$1"
}

# Seeds that the drivers of the passes do not use
count=${1:-1300}
corpus="$out/corpus_$count"
if ! is_complete "$corpus"; then
  rm -rf "$corpus" "$corpus.tmp"
  seed=5000
  while (($(count_shaders "$corpus.tmp") < count)); do
    ((++seed <= 5020 + count / 10)) || { echo "cannot generate $count shaders" >&2; exit 1; }
    python -I tests/dxbc-spirv/diff/gen_corpus.py "$corpus.tmp" 100 $seed >/dev/null 2>&1 \
      || echo "the HLSL compiler crashed in batch $seed"
  done
  finish_corpus "$corpus"
fi

# Shaders that select one of several resources, or elements of a buffer, with an index. The generator
# is the script inside run_passes_c.sh that reads gen_corpus.py.
indexing="$out/corpus_indexing"
if ! is_complete "$indexing"; then
  rm -rf "$indexing" "$indexing.tmp"
  python -I - tests/dxbc-spirv/diff "$out/gen_indexing.py" <<'P'
import re, sys
text = open(sys.argv[1] + "/run_passes_c.sh", encoding="utf-8").read()
scripts = [s for s in re.findall(r"<<'P'\n(.*?)\nP\n", text, re.S) if "def resource_select" in s]
if len(scripts) != 1:
    sys.exit("the generator in run_passes_c.sh has changed")
open(sys.argv[2], "w", encoding="utf-8").write(scripts[0])
P
  python -I "$out/gen_indexing.py" tests/dxbc-spirv/diff/gen_corpus.py "$indexing.tmp"
  finish_corpus "$indexing"
fi
echo "HLSL shaders: $(count_shaders "$corpus") random, $(count_shaders "$indexing") with indexed resources"

# The original can crash or run forever where the patched copy found that a fix or a limit is needed
cat "$out"/patched/differences_*.txt >"$out/expected.txt" 2>/dev/null || true
rm -f "$OUT"/differences_*.txt "$OUT"/result_*.txt
seq 0 $((jobs - 1)) | xargs -P "$jobs" -I{} bash -c \
  '"$OUT/diff_legalize.exe" "$1" "${@:2:4}" "$OUT/differences_$1.txt" "$6" "${@:7}" >"$OUT/result_$1.txt" \
     2> >(grep -v "No entry point found" >&2) \
     || echo "process $1 failed"' _ {} "$jobs" "${2:-4}" "${SPIRV_SETS:-3}" "${3:-6000}" \
  "$([[ -n $UNPATCHED ]] && echo "$out/expected.txt" || echo /dev/null)" "$corpus" "$indexing"

awk -F'\t' '{ n[$2] += $1 } END { for (k in n) print k ": " n[k] }' "$OUT"/result_*.txt | sort | tee "$OUT/result.txt"
status=0
grep -q "^shards that ended: $jobs\$" "$OUT/result.txt" || { echo "error: a process did not finish" >&2; status=1; }
if [[ -n $UNPATCHED ]]; then
  # The runs that differ are the ones that the patched copy explains with a fix. The ones that assert
  # do so in the patched copy as well, or it knows a fix that avoids it.
  grep -hv '^SKIP' "$OUT"/differences_*.txt | sort >"$OUT/found.txt" || true
  different=$(grep '^DIFFERENT' "$OUT/found.txt" || true)
  # Without the word at the start and the option set at the end, a line is a module
  modules=$(sed -E 's/^[A-Z]+ //; s/( with built-ins)? options [0-9]+$//' <<<"$different" | sort -u)
  echo "differences from the original: $(grep -c . <<<"$different") runs of $(grep -c . <<<"$modules") modules," \
       "$(grep -c '^HLSL' <<<"$modules") of them compiled shaders, $(grep -c '^HLSL shader model [23]' <<<"$modules") of shader model 2 or 3"
  grep -vxFf "$out/expected.txt" "$OUT/found.txt" >"$OUT/unexplained.txt" || true
  echo "assertions of the original: $(grep -c '^ASSERT' "$OUT/found.txt") runs"
  echo "differences and assertions that no fix explains: $(wc -l <"$OUT/unexplained.txt")"
  [[ ! -s $OUT/unexplained.txt ]] || status=1
else
  ! grep '^MISMATCHES' "$OUT/result.txt" | grep -qv ': 0$' || status=1
fi
exit $status
