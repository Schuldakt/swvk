#!/usr/bin/env bash
# Differential tests: builds the unmodified upstream DXVK source and the port into one program
# and compares their results on random inputs. The two header sets cannot share a translation
# unit, so upstream sits behind an extern "C" wrapper (up_<name>.cpp) and the port is driven by
# <name>_driver.cxx.
#
# usage: tools/port/diff/run.sh alloc|fmt|shader|util
#   DXVK_DIR  upstream clone (default ~/Desktop/Repos/dxvk)
#   CXX       compiler (default clang++)
#
# Objects and the program go to build/diff. Each run ends with "<n> checks, 0 mismatches".
set -e
R="$(cd "$(dirname "$0")/../../.." && pwd)"
UP="${DXVK_DIR:-$HOME/Desktop/Repos/dxvk}"
CXX="${CXX:-clang++}"
HERE="$R/tools/port/diff"
OUT="$R/build/diff/$1"
mkdir -p "$OUT"

UPI=(-I"$UP/src" -I"$UP/include/native/windows" -I"$UP/include/native/directx"
     -I"$UP/include/vulkan/include" -I"$UP/include/spirv/include")
RI=(-I"$R/include" -I"$R/include/native" -isystem "$R/include/native/windows"
    -I"$R/src/util/include" -I"$R/src/util/com/include" -I"$R/src/util/rc/include"
    -I"$R/src/util/log/include" -I"$R/src/util/config/include" -I"$R/src/vulkan/include"
    -I"$R/src/spirv/include" -I"$R/src/swtor-vk/include" -I"$HERE"
    -isystem "$R/include/vulkan/include" -isystem "$R/include/spirv/include")

case "$1" in
  alloc)  UPSRC=("$HERE/up_alloc.cpp" "$UP/src/dxvk/dxvk_allocator.cpp")
          PORTSRC=("$HERE/alloc_driver.cxx" "$R/src/swtor-vk/allocator.cxx") ;;
  fmt)    UPSRC=("$HERE/up_fmt.cpp" "$UP/src/dxvk/dxvk_format.cpp")
          PORTSRC=("$HERE/fmt_driver.cxx" "$R/src/swtor-vk/format.cxx") ;;
  shader) UPSRC=("$HERE/up_shader.cpp" "$UP/src/dxvk/dxvk_shader_key.cpp" "$UP/src/dxvk/dxvk_shader_io.cpp")
          PORTSRC=("$HERE/shader_driver.cxx" "$R/src/swtor-vk/shader_key.cxx" "$R/src/swtor-vk/shader_io.cxx") ;;
  util)   UPSRC=("$HERE/up_util.cpp" "$UP/src/dxvk/dxvk_util.cpp" "$UP/src/dxvk/dxvk_format.cpp")
          PORTSRC=("$HERE/util_driver.cxx" "$R/src/swtor-vk/util.cxx" "$R/src/swtor-vk/format.cxx") ;;
  *) echo "usage: $0 alloc|fmt|shader|util"; exit 2 ;;
esac

OBJS=()
for f in "${UPSRC[@]}"; do
  o="$OUT/up_$(basename "${f%.*}").o"
  "$CXX" -std=c++20 -O1 -w "${UPI[@]}" -I"$HERE" -c "$f" -o "$o"; OBJS+=("$o")
done
for f in "${PORTSRC[@]}"; do
  o="$OUT/port_$(basename "${f%.*}").o"
  "$CXX" -std=c++23 -O1 -w "${RI[@]}" -c "$f" -o "$o"; OBJS+=("$o")
done
"$CXX" "${OBJS[@]}" -o "$OUT/diff_$1"
"$OUT/diff_$1"
