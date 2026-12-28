#!/usr/bin/env bash
# Compares constant_state.hxx and constant_state.cxx with the unmodified upstream header and
# source: sizes, bit layouts, every getter and setter, comparisons and normalization. Windows
# only: uses the real SDK.
#
# usage: tools/port/diff/constant_state/run.sh [output directory]
#   DXVK_DIR  upstream clone (default ~/Desktop/Repos/dxvk)
#   CXX       compiler (default clang++)
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
R="$(cd "$HERE/../../../.." && pwd -W)"
UP="${DXVK_DIR:-$HOME/Desktop/Repos/dxvk}"
CXX="${CXX:-clang++}"
OUT="${1:-$R/build/diff/constant_state}"
mkdir -p "$OUT"

UPI=(-DNOMINMAX -I"$UP/src/dxvk" -I"$UP/src" -I"$UP/include/vulkan/include"
     -I"$UP/include/spirv/include" -I"$UP/subprojects/dxbc-spirv" -I"$HERE")
RI=(-DNOMINMAX -D_WIN32_WINNT=0x0A00 -I"$R/include" -I"$R/src/util/include"
    -I"$R/src/util/com/include" -I"$R/src/util/rc/include" -I"$R/src/util/log/include" -I"$R/src/vulkan/include"
    -I"$R/src/swtor-vk/include" -I"$HERE" -isystem "$R/include/vulkan/include")

"$CXX" -std=c++20 -O2 -w "${UPI[@]}" -c "$HERE/up.cpp" -o "$OUT/up.o"
"$CXX" -std=c++20 -O2 -w "${UPI[@]}" -c "$UP/src/dxvk/dxvk_constant_state.cpp" -o "$OUT/up_constant_state.o"
"$CXX" -std=c++23 -O2 -w "${RI[@]}" -c "$HERE/port.cpp" -o "$OUT/port.o"
"$CXX" -std=c++23 -O2 -w "${RI[@]}" -c "$R/src/swtor-vk/constant_state.cxx" -o "$OUT/port_constant_state.o"
"$CXX" "$OUT"/{up,up_constant_state,port,port_constant_state}.o -luser32 -o "$OUT/diff_constant_state.exe"
"$OUT/diff_constant_state.exe"
