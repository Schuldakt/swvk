#!/usr/bin/env bash
# Compiles upstream's SPIR-V back end and the port into one program, and compares the modules that
# they emit word for word.
#
# usage: tests/dxbc-spirv/diff/run_spirv.sh [shaders [option sets]]
#   shaders      number of random HLSL shaders to compile for the comparison (default: 1300)
#   option sets  number of back end options to try for every shader (default: 12)
#   BUILD        configured build folder to take the include paths from (default: build-dxbc3)
#   DXVK_DIR     upstream clone (default: ../dxvk next to this repository)
#   SPIRV_VAL    path of spirv-val. If set, also validates modules of the port.
#   COVERAGE     if set, writes which lines of the back end were reached to $BUILD/diff_spirv
#
# Run it in Git Bash. Upstream objects are kept in $BUILD/diff_spirv/upstream.
set -e
cd "$(dirname "$0")/../../.."
root=$(pwd -W 2>/dev/null || pwd)
export UP="${DXVK_DIR:-$(cd ../dxvk && { pwd -W 2>/dev/null || pwd; })}/subprojects"
build="$root/${BUILD:-build-dxbc3}"
export OUT="$build/diff_spirv"
mkdir -p "$OUT/upstream" "$OUT/port"

find "$UP"/dxbc-spirv/{util,ir,sm3,dxbc,spirv,tests/api} -name '*.cpp' ! -name 'test_api_dump.cpp' -print0 \
  | xargs -0 -P 12 -I{} bash -c 'o="$OUT/upstream/$(basename "$1" .cpp).o"
      [[ -f "$o" ]] || clang++ -std=c++17 -O1 -w -c "$1" -o "$o"' _ {}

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
export INC
export COV=${COVERAGE:+-fprofile-instr-generate -fcoverage-mapping}
rm -f "$OUT"/port/*.o
printf '%s\0' src/dxbc-spirv/{ir,util,spirv}/*.cxx src/util/{log/log,string,env,thread}.cxx \
  tests/dxbc-spirv/diff/driver_spirv.cxx \
  | xargs -0 -P 12 -I{} bash -c \
    'c=; [[ $1 == *spirv/spirv/* ]] && c=$COV
     clang++ -std=c++23 -O1 -w $c $INC -isystem "$UP" -c "$1" -o "$OUT/port/$(tr / _ <<<"$1").o"' _ {}

# With COVERAGE, also shows what upstream's back end does that no shader reaches
upstream=()
for object in "$OUT"/upstream/*.o; do
  if [[ -n $COV && $object == */spirv_builder.o ]]; then
    mkdir -p "$OUT/upstream/coverage"
    object="$OUT/upstream/coverage/spirv_builder.o"
    [[ -f $object ]] \
      || clang++ -std=c++17 -O1 -w $COV -c "$UP/dxbc-spirv/spirv/spirv_builder.cpp" -o "$object"
  fi
  upstream+=("$object")
done
clang++ $COV "$OUT"/port/*.o "${upstream[@]}" -o "$OUT/diff_spirv.exe"

count=${1:-1300}
corpus="$OUT/corpus_$count"
# In batches of 100, because the HLSL compiler sometimes crashes. A batch keeps what it has compiled.
[[ -d $corpus ]] || seq $(((count + 99) / 100)) | xargs -P 12 -I{} bash -c \
  'python -I tests/dxbc-spirv/diff/gen_corpus.py "$1" 100 "$2" > /dev/null 2>&1 \
     || echo "batch $2 of the shaders is not complete"' _ "$corpus" {}

modules=
if [[ -n $SPIRV_VAL ]]; then
  modules="$OUT/modules"
  rm -rf "$modules"
  mkdir -p "$modules"
fi

export LLVM_PROFILE_FILE="$OUT/spirv.profraw"
status=0
"$OUT/diff_spirv.exe" "$corpus" "${2:-12}" $modules || status=$?

if [[ -n $COV ]]; then
  llvm-profdata merge "$OUT/spirv.profraw" -o "$OUT/spirv.profdata"
  llvm-cov report "$OUT/diff_spirv.exe" -instr-profile="$OUT/spirv.profdata"
  llvm-cov show -show-branches=count "$OUT/diff_spirv.exe" -instr-profile="$OUT/spirv.profdata" > "$OUT/coverage.txt"
fi

if [[ -n $modules ]]; then
  export SPIRV_VAL
  find "$modules" -name '*.spv' -print0 | xargs -0 -P 12 -n 1 bash -c \
    'if e=$("$SPIRV_VAL" --target-env vulkan1.3 --scalar-block-layout "$1" 2>&1); then echo valid; else
       echo "invalid $(basename "$1"): $(head -n 1 <<<"$e")"; fi' _ > "$OUT/validation.txt" || true
  echo "spirv-val: $(grep -c '^valid' "$OUT/validation.txt") valid," \
       "$(grep -c '^invalid' "$OUT/validation.txt") invalid, see $OUT/validation.txt"
fi
exit $status
