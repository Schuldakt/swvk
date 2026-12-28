#!/usr/bin/env bash
# Compares swap chains, resets, presenting and the cursor with upstream: random calls to two complete
# devices on the graphics card of the machine. One is built from the unmodified d3d9 and dxvk directories
# of upstream, the other from the port. Compared are results, outputs, parameters, reference counts, the
# state of the device, contents of back and front buffers, and what is done to windows and displays. The
# window system is a stand-in on both sides: windows stay hidden, no display mode is changed and the mouse
# is not moved. Windows only, Git Bash. Needs glslang for upstream's shaders.
#
# Left out, because upstream is wrong or crashes:
# - Reset without parameters, SetMaximumFrameLatency without a presenter, GetFrontBufferData on a D3D9Ex
#   device whose reset has failed
# - from full screen to a window that is another one, a display mode that fails for another window, and frames
#   for another window in full screen mode
# - the same window in full screen mode twice: with Nvidia's driver, upstream overflows the stack then
# - GetFrontBufferData to a surface that is smaller than the back buffer, and everything outside of the window
# - sample counts that are no power of two
# - a part of a window from a multisampled back buffer
# Creating a device in full screen mode is left out because it activates the window, and vertical
# synchronization because the driver never shows a frame of a hidden window then.
#
# usage: tools/port/d3d9/diff_swapchain/run.sh [sessions [seed [steps [only this session]]]]
#   DXVK_DIR  upstream clone with submodules (default: next to this repository)
#   BUILD     build folder to put the objects into (default: build-d3d9)
#   MUTATE    Python expression "file","old","new": plants an error in a copy of a source of the port
#   LIMIT     seconds after which the program is stopped
#   CHECK     if set, only the objects that are older than a source are built again (headers do not count)
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
export HERE R="$(cd "$HERE/../../../.." && pwd -W)"
export UP="$(cd "${DXVK_DIR:-$R/../dxvk}" && pwd -W)"
export OUT="$R/${BUILD:-build-d3d9}/diff_swapchain"
mkdir -p "$OUT/up" "$OUT/port" "$OUT/shaders"
export COMMON="-O1 -w -DNDEBUG -DNOMINMAX -D_WIN32_WINNT=0x0A00 -I$HERE"
export UPI="-DDXVK_WSI_WIN32 -Wno-c++11-narrowing -I$OUT/shaders -I$UP/src -I$UP/src/util -I$UP/include -I$UP/include/vulkan/include -I$UP/include/spirv/include -I$UP/subprojects/dxbc-spirv -I$UP/subprojects/libdisplay-info/include"
PORTI="-DSWVK_VERSION=\"0\" -DCOM_STDMETHOD_CAN_THROW -I$R/include"
for d in util/include util/{com,rc,log,config,sync,sha1}/include vulkan/include spirv/include wsi/include swtor-vk/include swtor-vk/internal d3d9/include dxbc-spirv/include d3d9/shaders/generated swtor-vk/shaders/generated swtor-vk/hud/include swtor-vk/hud/shaders/generated; do PORTI+=" -I$R/src/$d"; done
export PORTI+=" -isystem $R/include/vulkan/include -isystem $R/include/spirv/include"

if [[ ! -f "$OUT/shaders/version.h" ]]; then
  for f in "$UP"/src/{d3d9/shaders,dxvk/shaders,dxvk/hud/shaders}/*.{vert,frag,comp}; do
    [[ -f "$f" ]] || continue
    n="$(basename "$f")"; n="${n%.*}"
    glslang --quiet --target-env vulkan1.3 --vn "$n" "$f" -o "$OUT/shaders/$n.h"
  done
  printf '#pragma once\n#define DXVK_TARGET "x86_64"\n#define DXVK_COMPILER "clang"\n#define DXVK_COMPILER_VERSION "0"\n' >"$OUT/shaders/buildenv.h"
  printf '#pragma once\n#define DXVK_VERSION "diff"\n' >"$OUT/shaders/version.h"
fi

ls "$UP"/src/{d3d9,dxvk,dxvk/hud,util,util/com,util/config,util/log,util/sha1,util/sync,spirv,vulkan}/*.cpp "$UP"/src/wsi/wsi_platform.cpp "$UP"/subprojects/dxbc-spirv/{sm3,dxbc,spirv,ir,ir/passes,util}/*.cpp 2>/dev/null | grep -v 'd3d9_main.cpp' | tr '\n' '\0' \
  | xargs -0 -P 12 -I{} bash -c 'n="${1#$UP/}"; o="$OUT/up/${n//\//_}.o"; [[ -f "$o" ]] || clang++ -std=c++20 $COMMON $UPI -c "$1" -o "$o"' _ {}
clang++ -std=c++20 $COMMON $UPI -c "$HERE/up.cpp" -o "$OUT/up/_up.o"
clang $COMMON -c "$UP/src/util/sha1/sha1.c" -o "$OUT/up/_sha1.o"

SOURCES=("$HERE/port.cxx" "$HERE/driver.cxx" $(ls "$R"/src/{d3d9,swtor-vk,util,vulkan,spirv,wsi,swtor-vk/hud,util/*,dxbc-spirv/*,dxbc-spirv/*/*}/*.cxx | sort -u | grep -v 'd3d9/main.cxx\|wsi/window.cxx\|wsi/monitor.cxx'))
if [[ -n "$MUTATE" ]]; then
  python -I - "$MUTATE" "$R" "$OUT" <<'P'
import ast, sys
name, old, new = ast.literal_eval(sys.argv[1])
text = open(f'{sys.argv[2]}/src/d3d9/{name}', encoding='utf-8').read()
if old not in text:
    sys.exit('not found: ' + old)
open(f'{sys.argv[3]}/mutated.cxx', 'w', encoding='utf-8').write(text.replace(old, new, 1))
P
  NAME="src_d3d9_$(python -I -c 'import ast,sys; print(ast.literal_eval(sys.argv[1])[0])' "$MUTATE").o"
  clang++ -std=c++23 $COMMON $PORTI -c "$OUT/mutated.cxx" -o "$OUT/mutated.o"
else
  [[ -n "$CHECK" ]] || rm -f "$OUT"/port/*.o
  printf '%s\0' "${SOURCES[@]}" | xargs -0 -P 12 -I{} bash -c 'n="${1#$R/}"; o="$OUT/port/${n//\//_}.o"; [[ -s "$1" && ! "$o" -nt "$1" ]] || exit 0; clang++ -std=c++23 $COMMON $PORTI -c "$1" -o "$o"' _ {}
  NAME=none
fi

EXE="$OUT/diff_swapchain${MUTATE:+_mutated}.exe"; rm -f "$EXE"
{ ls "$OUT"/up/*.o "$OUT"/port/*.o | grep -v "/$NAME"; [[ -z "$MUTATE" ]] || echo "$OUT/mutated.o"; } | sed 's/^/"/; s/$/"/' >"$OUT/objects.rsp"
clang++ "@$OUT/objects.rsp" -fuse-ld=lld -Wl,/FORCE:MULTIPLE -luser32 -lgdi32 -lsetupapi -ladvapi32 -lwinmm -o "$EXE" >"$EXE.txt" 2>&1 || { grep error "$EXE.txt" | head -20; exit 1; }
cd "$OUT"
VK_LOADER_LAYERS_DISABLE='~implicit~' DXVK_LOG_LEVEL="${LOG:-none}" SWVK_LOG_LEVEL="${LOG:-none}" SWVK_SHADER_CACHE=0 DXVK_SHADER_CACHE=0 timeout "${LIMIT:-0}" "$EXE" "$@"
