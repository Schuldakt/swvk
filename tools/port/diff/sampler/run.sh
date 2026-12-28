#!/usr/bin/env bash
# Compares sampler.cxx and descriptor_heap.cxx with the unmodified upstream sources. Both halves
# run against a stub device whose Vulkan functions write every argument to a trace; the traces of
# the same random inputs have to be equal. Windows only: uses the real SDK.
#
# usage: tools/port/diff/sampler/run.sh [output directory]
#   DXVK_DIR  upstream clone (default ~/Desktop/Repos/dxvk)
#   CXX       compiler (default clang++)
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
R="$(cd "$HERE/../../../.." && pwd -W)"
UP="${DXVK_DIR:-$HOME/Desktop/Repos/dxvk}"
CXX="${CXX:-clang++}"
OUT="${1:-$R/build/diff/sampler}"
mkdir -p "$OUT/upstream"

# A quoted include looks next to the including file first, so upstream's files are copied away from
# the real dxvk_device.h and dxvk_buffer.h, next to the stubs.
cp "$UP/src/dxvk/dxvk_sampler.cpp" "$UP/src/dxvk/dxvk_sampler.h" \
   "$UP/src/dxvk/dxvk_descriptor_heap.cpp" "$UP/src/dxvk/dxvk_descriptor_heap.h" \
   "$HERE"/stub_up/*.h "$OUT/upstream/"

UPI=(-DNOMINMAX -I"$OUT/upstream" -I"$UP/src/dxvk" -I"$UP/src" -I"$UP/include/vulkan/include"
     -I"$UP/include/spirv/include" -I"$HERE")
RI=(-DNOMINMAX -D_WIN32_WINNT=0x0A00 -I"$HERE/stub_port" -I"$R/include" -I"$R/src/util/include"
    -I"$R/src/util/com/include" -I"$R/src/util/rc/include" -I"$R/src/util/log/include"
    -I"$R/src/util/config/include" -I"$R/src/util/sync/include" -I"$R/src/util/sha1/include"
    -I"$R/src/vulkan/include" -I"$R/src/spirv/include" -I"$R/src/wsi/include"
    -I"$R/src/swtor-vk/include" -I"$HERE" -isystem "$R/include/vulkan/include"
    -isystem "$R/include/spirv/include")

# The stream operators of the Vulkan enums are global in both, so the port's serve both halves
OBJS=()
for f in "$HERE/up.cpp" "$OUT/upstream/dxvk_sampler.cpp" "$OUT/upstream/dxvk_descriptor_heap.cpp" \
         "$UP/src/dxvk/dxvk_format.cpp"; do
  o="$OUT/up_$(basename "${f%.*}").o"
  "$CXX" -std=c++20 -O1 -w "${UPI[@]}" -c "$f" -o "$o"; OBJS+=("$o")
done
for f in "$HERE/port.cpp" "$R/src/swtor-vk/sampler.cxx" "$R/src/swtor-vk/descriptor_heap.cxx" \
         "$R/src/swtor-vk/format.cxx" "$R/src/vulkan/names.cxx"; do
  o="$OUT/port_$(basename "${f%.*}").o"
  "$CXX" -std=c++23 -O1 -w "${RI[@]}" -c "$f" -o "$o"; OBJS+=("$o")
done
"$CXX" "${OBJS[@]}" -luser32 -o "$OUT/diff_sampler.exe"
"$OUT/diff_sampler.exe"
