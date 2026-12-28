#!/usr/bin/env bash
# Compares the passes that prepare a shader (cfg_convert up to remove_unused) with upstream.
#
# usage: tests/dxbc-spirv/diff/run_passes_a.sh [shaders] [option sets] [name filter]
#   shaders      number of random HLSL shaders to generate in small batches (default 1300)
#   option sets  how often each shader runs, with random pass options after the first time
#   SYNTHETIC    number of random modules that the driver builds itself (default 6000)
#   COVERAGE=1   print the lines of the ported passes that no shader reached
#   BUILD        build folder with the compile commands (default build-dxbc2)
#   DXVK_DIR     upstream clone (default: ../dxvk next to this repository)
#
# Run it in Git Bash. Upstream objects are kept in $BUILD/diff/upstream.
set -e
cd "$(dirname "$0")/../../.."
root=$(pwd -W 2>/dev/null || pwd)
export UP="${DXVK_DIR:-$(cd ../dxvk && { pwd -W 2>/dev/null || pwd; })}/subprojects"
export OUT="$root/${BUILD:-build-dxbc2}/diff"
mkdir -p "$OUT/upstream" "$OUT/port_a"

find "$UP"/dxbc-spirv/{util,ir,sm3,dxbc,tests/api} -name '*.cpp' ! -name 'test_api_dump.cpp' -print0 \
  | xargs -0 -P 12 -I{} bash -c 'o="$OUT/upstream/$(basename "$1" .cpp).o"
      [[ -f "$o" ]] || clang++ -std=c++17 -O1 -w -c "$1" -o "$o"' _ {}

INC=$(python -I - "$root/${BUILD:-build-dxbc2}/compile_commands.json" <<'P'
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
export INC
passes=()
for pass in cfg_convert cfg_cleanup function ssa lower_min16 scalarize lower_consume scratch \
            propagate_types propagate_resource_types buffer_kind remove_unused; do
  file=src/dxbc-spirv/ir/passes/$pass.cxx
  if [[ -f $file ]]; then passes+=("$file"); fi
done
export COV=${COVERAGE:+-fprofile-instr-generate -fcoverage-mapping}
rm -f "$OUT"/port_a/*.o
printf '%s\0' src/dxbc-spirv/{ir,util}/*.cxx src/util/{log/log,string,env,thread}.cxx "${passes[@]}" \
  tests/dxbc-spirv/diff/driver_passes_a.cxx \
  | xargs -0 -P 12 -I{} bash -c \
    'c=; [[ $1 == *passes/* ]] && c=$COV
     clang++ -std=c++23 -O1 -w $c $INC -isystem "$UP" -c "$1" -o "$OUT/port_a/$(tr / _ <<<"$1").o"' _ {}

clang++ $COV "$OUT"/port_a/*.o "$OUT"/upstream/*.o -o "$OUT/diff_passes_a.exe"

count=${1:-1300}
corpus="$OUT/corpus_a_$count"
# The HLSL compiler can crash on a random shader, which ends the process that generates them. Small
# batches keep the loss small, and the folder only gets its final name when all of them have run.
# A batch has two shaders for each of the 13 targets of the generator.
batch=26
if [[ ! -d $corpus ]]; then
  rm -rf "$corpus.tmp"
  for ((seed = 1; (seed - 1) * batch < count; seed++)); do
    python -I tests/dxbc-spirv/diff/gen_corpus.py "$corpus.tmp" "$batch" "$seed" > /dev/null 2>&1 \
      || echo "batch $seed of the shaders is incomplete"
  done
  mv "$corpus.tmp" "$corpus"
fi
# Some random shaders do not compile, but most of them have to be there
modules=$(find "$corpus" -name '*.bin' | wc -l)
echo "$modules compiled shaders of $count requested"
if ((modules * 10 < count * 6)); then
  echo "too few shaders, delete $corpus and try again" >&2
  exit 1
fi
export LLVM_PROFILE_FILE="$OUT/passes_a.profraw"
"$OUT/diff_passes_a.exe" "$corpus" "${2:-3}" ${3:+"$3"}
if [[ -n $COV ]]; then
  llvm-profdata merge "$OUT/passes_a.profraw" -o "$OUT/passes_a.profdata"
  llvm-cov report "$OUT/diff_passes_a.exe" -instr-profile="$OUT/passes_a.profdata"
  llvm-cov show "$OUT/diff_passes_a.exe" -instr-profile="$OUT/passes_a.profdata" \
    > "$OUT/passes_a_coverage.txt"
  echo "lines that were not reached are marked with 0 in $OUT/passes_a_coverage.txt"
fi
