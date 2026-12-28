#!/usr/bin/env bash
# Compares the swap chain blitter and the HUD with the unmodified upstream sources. Both run on a
# device and a command list of the harness: random configurations of the HUD, counters, memory
# statistics, times, images, rectangles, gamma ramps and cursors over a few frames. Compared are the
# text with its layout, the bytes of the buffers that the host writes, every command with its
# parameters, and what images, buffers, samplers, layouts and pipelines are created with. Windows only.
#
# usage: tools/port/diff/swapchain_blitter/run.sh [output directory] [number of cases]
#   DXVK_DIR   upstream clone (default ~/Desktop/Repos/dxvk)
#   CXX        compiler (default clang++)
#
# Differences that the harness knows about, since the port has them on purpose:
#  - the pixel shaders for presenting have fixes, so only which one is used is compared
#  - the lines "Dispatch calls" and "Compute shaders" and the item "latency" are gone. The latter
#    also shifts where other items go, so it is only part of the item "full"
#  - the name of the project in the version
#  - upstream forgets to end a debug label if the image is outside of the window
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
R="$(cd "$HERE/../../../.." && pwd -W)"
UP="${DXVK_DIR:-$HOME/Desktop/Repos/dxvk}"
export CXX="${CXX:-clang++}"
export OUT="${1:-$R/build/diff/swapchain_blitter}"
CASES="${2:-20000}"
mkdir -p "$OUT/shaders" "$OUT/port"

for f in "$UP"/src/dxvk/shaders/dxvk_{present,cursor}_*.{vert,frag} "$UP"/src/dxvk/hud/shaders/hud_*.{vert,frag,comp}; do
  [[ -f $f ]] || continue
  n="$(basename "${f%.*}")"
  glslang --quiet --target-env vulkan1.3 --vn "$n" -o "$OUT/shaders/$n.h" "$f"
done
echo '#define DXVK_VERSION "v0"' > "$OUT/shaders/version.h"

TIME="-DQueryPerformanceCounter=fakeCounter -DQueryPerformanceFrequency=fakeFrequency"
UPI="-DNOMINMAX $TIME -I$UP/src -I$UP/src/dxvk -I$OUT/shaders -I$UP/include/vulkan/include -I$UP/include/spirv/include -I$UP/subprojects/dxbc-spirv -I$HERE -include $HERE/up_stub.h"
RI="-DNOMINMAX -D_WIN32_WINNT=0x0A00 -DSWVK_VERSION=\"0\" $TIME -I$R/include -I$R/tests -I$HERE -isystem $R/include/vulkan/include -isystem $R/include/spirv/include -I$R/src/swtor-vk/shaders/generated -I$R/src/swtor-vk/hud/include -I$R/src/swtor-vk/hud/shaders/generated"
for d in util util/com util/rc util/log util/config util/sync util/sha1 vulkan spirv wsi swtor-vk dxbc-spirv; do RI+=" -I$R/src/$d/include"; done
export RI STUB="-include $HERE/port_stub.hxx"

rm -f "$OUT"/port/*.o "$OUT"/up*.o
"$CXX" -std=c++20 -O1 -w $UPI -c "$HERE/up.cpp" -o "$OUT/up.o" &
for f in dxvk/dxvk_format util/util_string dxvk/dxvk_stats util/util_env; do [[ -f $UP/src/$f.cpp ]] && "$CXX" -std=c++20 -O1 -w -DNOMINMAX -I"$UP/src/dxvk" -I"$UP/src" -I"$UP/include/vulkan/include" -I"$UP/include/spirv/include" -c "$UP/src/$f.cpp" -o "$OUT/up_$(basename "$f").o" & done
printf '%s\0' "$HERE/port.cpp" "$R"/src/swtor-vk/swapchain_blitter.cxx "$R"/src/swtor-vk/hud/*.cxx | xargs -0 -P 8 -I{} bash -c 'n="${1//\//_}"; "$CXX" -std=c++23 -O1 -w $RI $STUB -c "$1" -o "$OUT/port/${n//:/}.o"' _ {}
printf '%s\0' "$R"/src/swtor-vk/{format,options}.cxx "$R"/src/util/{string,thread,env}.cxx "$R"/src/util/config/*.cxx | xargs -0 -P 8 -I{} bash -c 'n="${1//\//_}"; "$CXX" -std=c++23 -O1 -w $RI -c "$1" -o "$OUT/port/${n//:/}.o"' _ {}
wait
"$CXX" "$OUT"/up*.o "$OUT"/port/*.o -luser32 -o "$OUT/diff_blitter.exe"
"$OUT/diff_blitter.exe" "$CASES"
