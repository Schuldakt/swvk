#!/usr/bin/env bash
# Compiles upstream's dxbc-spirv and the port into one program, and compares their results.
#
# usage: tests/dxbc-spirv/diff/run.sh [quick]
#   quick     skip the exhaustive 32-bit float conversion
#   DXVK_DIR  upstream clone (default: ../dxvk next to this repository)
#
# Needs a configured build-dxbc, whose compile commands it takes the include paths from. Run it in
# Git Bash. Upstream objects are kept in build-dxbc/diff/upstream.
set -e
cd "$(dirname "$0")/../../.."
root=$(pwd -W 2>/dev/null || pwd)
export UP="${DXVK_DIR:-$(cd ../dxvk && { pwd -W 2>/dev/null || pwd; })}/subprojects"
export OUT="$root/build-dxbc/diff"
mkdir -p "$OUT/upstream" "$OUT/port"

find "$UP"/dxbc-spirv/{util,ir,tests/api} -name '*.cpp' ! -name 'test_api_dump.cpp' -print0 \
  | xargs -0 -P 12 -I{} bash -c 'o="$OUT/upstream/$(basename "$1" .cpp).o"
      [[ -f "$o" ]] || clang++ -std=c++17 -O1 -w -c "$1" -o "$o"' _ {}

INC=$(python - "$root/build-dxbc/compile_commands.json" <<'P'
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
rm -f "$OUT"/port/*.o
printf '%s\0' src/dxbc-spirv/{ir,util}/*.cxx src/util/{log/log,string,env,thread}.cxx \
  tests/dxbc-spirv/diff/driver.cxx \
  | xargs -0 -P 12 -I{} bash -c \
    'clang++ -std=c++23 -O1 -w $INC -isystem "$UP" -c "$1" -o "$OUT/port/$(tr / _ <<<"$1").o"' _ {}

clang++ "$OUT"/port/*.o "$OUT"/upstream/*.o -o "$OUT/diff.exe"
"$OUT/diff.exe" "$@"
