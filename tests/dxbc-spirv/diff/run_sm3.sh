#!/usr/bin/env bash
# Compiles upstream's Direct3D 9 shader front end and the port into one program, and compares
# their results.
#
# usage: tests/dxbc-spirv/diff/run_sm3.sh [iterations [seed]]
#        tests/dxbc-spirv/diff/run_sm3.sh <random option sets> <seed> corpus <folder>
#   The second form only takes the .vso and .pso files of a folder, such as swtor_shader_dump/shaders.
#   BUILD     configured build folder to take the include paths from (default: build-dxbc4)
#   DXVK_DIR  upstream clone (default: ../dxvk next to this repository)
#
# Upstream is not modified. Where the port differs on purpose, in "if !b" and in breakp without a "!",
# the driver changes the bytecode for one side so that both have to agree, and checks the difference
# by itself: see Conditions in driver_sm3.cxx.
#
# Builds and runs two variants: "checked" has the assertions of both sides, and only gets valid
# shaders; "release" has none, and also gets random bytecode. Run it in Git Bash. Upstream objects
# are kept in $BUILD/diff/<variant>/upstream.
#
# With COVERAGE=1, also runs a variant that prints how much of the port's code was run, and leaves
# the lines that were not in $BUILD/diff/coverage/uncovered.txt.
set -e
cd "$(dirname "$0")/../../.."
root=$(pwd -W 2>/dev/null || pwd)
export UP="${DXVK_DIR:-$(cd ../dxvk && { pwd -W 2>/dev/null || pwd; })}/subprojects"
build="$root/${BUILD:-build-dxbc4}"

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

for variant in checked release ${COVERAGE:+coverage}; do
  export OUT="$build/diff/$variant" DEF=""
  [[ $variant == release ]] && DEF="-DNDEBUG -DQUICK_EXIT"
  # Assertions would count as branches that are never taken
  export COV=""
  [[ $variant == coverage ]] && DEF="-DNDEBUG" && COV="-fprofile-instr-generate -fcoverage-mapping"
  mkdir -p "$OUT/upstream" "$OUT/port"

  find "$UP"/dxbc-spirv/{util,ir,sm3} -name '*.cpp' -print0 \
    | xargs -0 -P 12 -I{} bash -c 'o="$OUT/upstream/$(basename "$1" .cpp).o"
        [[ -f "$o" ]] || clang++ -std=c++17 -O1 -w $DEF -c "$1" -o "$o"' _ {}

  rm -f "$OUT"/port/*.o
  printf '%s\0' src/dxbc-spirv/{ir,ir/passes,util,sm3}/*.cxx src/util/{log/log,string,env,thread}.cxx \
    tests/dxbc-spirv/diff/driver_sm3.cxx \
    | xargs -0 -P 12 -I{} bash -c \
      'clang++ -std=c++23 -O1 -w $DEF $COV $INC -isystem "$UP" -c "$1" -o "$OUT/port/$(tr / _ <<<"$1").o"' _ {}

  clang++ $COV "$OUT"/port/*.o "$OUT"/upstream/*.o -ld3dcompiler -o "$OUT/diff_sm3.exe"
  echo "== $variant"
  LLVM_PROFILE_FILE="$OUT/run.profraw" "$OUT/diff_sm3.exe" "$@"
  if [[ $variant == coverage ]]; then
    llvm-profdata merge "$OUT/run.profraw" -o "$OUT/run.profdata"
    llvm-cov report "$OUT/diff_sm3.exe" -instr-profile="$OUT/run.profdata" \
      -ignore-filename-regex='(tests|dxvk|Program Files|/ir/|\\ir\\|src.util|/util/|\\util\\|include.core)' 2>/dev/null
    llvm-cov show "$OUT/diff_sm3.exe" -instr-profile="$OUT/run.profdata" \
      $(ls "$root"/src/dxbc-spirv/sm3/*.cxx) 2>/dev/null | grep -E '^ +[0-9]+\| +0\|' >"$OUT/uncovered.txt" || true
  fi
done
