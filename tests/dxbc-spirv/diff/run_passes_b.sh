#!/usr/bin/env bash
# Compares the passes eval, conditions, cse and arithmetic with upstream.
#
# usage: tests/dxbc-spirv/diff/run_passes_b.sh [first seed] [seeds]
#   first seed  first random module; anything other than 0 only runs random modules
#   seeds       number of random modules (default: 20000)
#   SHADERS     number of random HLSL shaders to generate (default: 400)
#   BUILD       configured build folder to take the include paths from (default: build-dxbc)
#   DXVK_DIR    upstream clone (default: ../dxvk next to this repository)
#   COVERAGE=1  write the lines of the ported passes that were reached to $BUILD/diff-b/coverage.txt
#   ONLY_SHADERS=1  leave out the generated instructions
#   FINAL=1     print size and hash of every legalized shader, to compare with UNPATCHED=1
#   TRACE=1     print every seed; DUMP=1 also prints the shaders of a mismatch
#
# Run it in Git Bash. Objects are kept in $BUILD/diff-b. The upstream copy that is compiled has the
# bugs fixed that the port fixes; see patch() below and docs/DXBC_SPIRV_HANDOFF.md. UNPATCHED=1
# compares with the original.
set -e
cd "$(dirname "$0")/../../.."
root=$(pwd -W 2>/dev/null || pwd)
BUILD="${BUILD:-build-dxbc}"
export UP="${DXVK_DIR:-$(cd ../dxvk && { pwd -W 2>/dev/null || pwd; })}/subprojects"
export OUT="$root/$BUILD/diff-b"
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
export UPFLAGS="-std=c++17 -O1 -w -include $OUT/throwing_assert.h"
passes=src/dxbc-spirv/ir/passes

find "$UP"/dxbc-spirv/{util,ir,sm3,dxbc,tests/api} -name '*.cpp' ! -name 'test_api_dump.cpp' \
  ! -name 'ir_utils.cpp' ! -name 'ir_pass_conditions.cpp' ! -name 'ir_pass_arithmetic.cpp' -print0 \
  | xargs -0 -P 12 -I{} bash -c 'o="$OUT/upstream/$(basename "$1" .cpp).o"
      [[ -f "$o" ]] || clang++ $UPFLAGS -isystem "$UP" -c "$1" -o "$o"' _ {}

defines=()
[[ -f $passes/arithmetic.cxx && -z $NO_ARITHMETIC ]] && defines+=(-DHAVE_ARITHMETIC)

python -I tests/dxbc-spirv/diff/patch_passes_b.py "$UP/dxbc-spirv/ir" "$OUT/patched" \
  ${UNPATCHED:+--unpatched}
for f in ir_utils ir_pass_conditions ir_pass_arithmetic; do
  clang++ $UPFLAGS -isystem "$UP" -I"$UP/dxbc-spirv/ir/passes" -I"$UP/dxbc-spirv/ir" \
    -c "$OUT/patched/$f.cpp" -o "$OUT/patched/$f.o" &
done
wait

INC=$(python -I - "$root/$BUILD/compile_commands.json" <<'P'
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
export INC DEFINES="${defines[*]}"
export COV=${COVERAGE:+-fprofile-instr-generate -fcoverage-mapping}
rm -f "$OUT"/port/*.o
sources=(src/dxbc-spirv/{ir,util}/*.cxx src/util/{log/log,string,env,thread}.cxx
  $passes/{eval,conditions,cse,remove_unused}.cxx tests/dxbc-spirv/diff/driver_passes_b.cxx)
[[ " ${defines[*]} " == *HAVE_ARITHMETIC* ]] \
  && sources+=($passes/arithmetic*.cxx $passes/{lower_consume,scalarize}.cxx)
printf '%s\0' "${sources[@]}" | xargs -0 -P 12 -I{} bash -c \
  'extra=; [[ $1 == *passes/* ]] && extra=$COV; [[ $1 == *driver_passes_b* ]] && extra="-include $OUT/throwing_assert.h"
   clang++ -std=c++23 -O1 -w $extra $INC $DEFINES -isystem "$UP" -c "$1" -o "$OUT/port/$(tr / _ <<<"$1").o"' _ {}

clang++ $COV "$OUT"/port/*.o "$OUT"/upstream/*.o "$OUT"/patched/*.o -o "$OUT/diff.exe"
# Random HLSL shaders, translated by upstream's front ends. The HLSL compiler sometimes crashes, so
# they are made in batches of 100. A batch that did not finish is thrown away and replaced with one
# from another seed. The corpus is only used if it has as many shaders as its batches reported.
shaders="${SHADERS:-400}"
export CORPUS="$OUT/corpus_$shaders"
batches=$(((shaders + 99) / 100))
count_shaders() { find "$CORPUS" -name '*.bin' 2>/dev/null | wc -l; }
if [[ ! -f $CORPUS/complete || $(<"$CORPUS/complete") != $(count_shaders) ]]; then
  rm -rf "$CORPUS" "$CORPUS".batch_*
  mkdir -p "$CORPUS"
  finished=0 expected=0
  for ((seed = 77; finished < batches && seed < 77 + 4 * batches; seed++)); do
    batch="$CORPUS.batch_$seed"
    if log=$(python -I tests/dxbc-spirv/diff/gen_corpus.py "$batch" 100 "$seed" 2>&1) \
      && [[ $log == *"compiled {"* ]]; then
      expected=$((expected + $(find "$batch" -name '*.bin' | wc -l)))
      mv "$batch"/* "$CORPUS"
      finished=$((finished + 1))
    else
      echo "batch with seed $seed is not complete and was replaced"
    fi
    rm -rf "$batch"
  done
  if [[ $finished != "$batches" || $(count_shaders) != "$expected" ]]; then
    echo "error: $finished of $batches batches, $(count_shaders) of $expected shaders" >&2
    exit 1
  fi
  echo "$expected" >"$CORPUS/complete"
fi
echo "corpus: $(count_shaders) shaders that compiled, from $((batches * 100)) sources"
export LLVM_PROFILE_FILE="$OUT/passes.profraw"
status=0
"$OUT/diff.exe" "$CORPUS" "$@" || status=$?
if [[ -n $COV ]]; then
  llvm-profdata merge "$OUT/passes.profraw" -o "$OUT/passes.profdata"
  llvm-cov show "$OUT/diff.exe" -instr-profile="$OUT/passes.profdata" >"$OUT/coverage.txt"
fi
exit $status
