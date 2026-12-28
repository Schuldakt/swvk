#!/usr/bin/env bash
# Compares resource.hxx, and the inline methods of common_texture.hxx, with d3d9_resource.h and
# d3d9_common_texture.h of upstream. Runs in Git Bash with the Windows SDK.
#
# usage: tools/port/d3d9/diff_resource/run.sh
#   BUILD     debug build folder of the port, with the library and the compile commands (default: build)
#   DXVK_DIR  upstream clone with submodules (default: next to this repository)
#   OUT       directory for the program (default: $BUILD/diff_resource)
#
# Prints the number of checks and of mismatches.
set -e
HERE="$(cd "$(dirname "$0")" && (pwd -W 2>/dev/null || pwd))"
R="$(cd "$HERE/../../../.." && (pwd -W 2>/dev/null || pwd))"
UP="${DXVK_DIR:-$R/../dxvk}"
BUILD="$R/${BUILD:-build}"
OUT="${OUT:-$BUILD/diff_resource}"
mkdir -p "$OUT"

# The flags of a file of the frontend, without what names that file
python -I - "$BUILD/compile_commands.json" >"$OUT/flags.rsp" <<'P'
import json, shlex, sys
for entry in json.load(open(sys.argv[1])):
    if entry["file"].replace("\\", "/").endswith("src/d3d9/surface.cxx"):
        args = iter(shlex.split(entry["command"].replace('\\"', "@QUOTE@").replace("\\", "/"))[1:])
        for arg in args:
            if arg in ("-o", "-c"):
                next(args)
            elif not arg.startswith("@CMakeFiles"):
                print('"' + arg.replace("@QUOTE@", '\\"') + '"')
        break
else:
    sys.exit("src/d3d9/surface.cxx has no compile command")
P

UPF=(-std=c++20 -O0 -w -Wno-c++11-narrowing -DNOMINMAX -D_WIN32_WINNT=0x0A00 -fms-runtime-lib=static_dbg
     -I"$UP/src" -I"$UP/include/vulkan/include" -I"$UP/include/spirv/include"
     -I"$UP/subprojects/dxbc-spirv")
OBJS=()
for f in "$HERE/up.cpp" "$UP/src/util/com/com_private_data.cpp" "$UP/src/util/log/log.cpp" "$UP"/src/util/util_{env,string}.cpp; do
  o="$OUT/up_$(basename "${f%.*}").o"; clang++ "${UPF[@]}" -c "$f" -o "$o"; OBJS+=("$o")
done
clang++ "@$OUT/flags.rsp" -I"$R/tools/port/d3d9/diff" -w -c "$HERE/driver.cxx" -o "$OUT/driver.o"

# The device is not part of the test: symbols that need it stay unresolved and are never called
clang++ "${OBJS[@]}" "$OUT/driver.o" "$BUILD/Swtor-Vk.lib" -fuse-ld=lld -fms-runtime-lib=static_dbg \
  -Wl,/FORCE:UNRESOLVED -luser32 -lgdi32 -o "$OUT/diff_resource.exe" 2>&1 \
  | grep -E 'error|undefined symbol' | sort -u | cut -c1-200 | tee "$OUT/unresolved.txt" || true
DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none "$OUT/diff_resource.exe"
