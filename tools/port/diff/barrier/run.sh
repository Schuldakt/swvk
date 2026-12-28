#!/usr/bin/env bash
# Compares barrier.cxx with the unmodified upstream source: resource access descriptions, the access
# tracker with every node of its trees, and every barrier batch that is handed to Vulkan, for random
# sequences of operations. Both halves run against a stub command list that writes the batches to a
# trace; the traces have to be equal. Windows only.
#
# usage: tools/port/diff/barrier/run.sh [output directory] [number of cases]
#   DXVK_DIR  upstream clone (default ~/Desktop/Repos/dxvk)
#   CXX       compiler (default clang++)
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
R="$(cd "$HERE/../../../.." && pwd -W)"
UP="${DXVK_DIR:-$HOME/Desktop/Repos/dxvk}"
CXX="${CXX:-clang++}"
OUT="${1:-$R/build/diff/barrier}"
CASES="${2:-100000}"
mkdir -p "$OUT/upstream"

# A quoted include looks next to the including file first, so upstream's sources are copied away
# from the real command list header, next to the stubs.
cp "$UP"/src/dxvk/dxvk_barrier.{h,cpp} "$HERE"/stub_up/*.h "$OUT/upstream/"

UPI=(-DNOMINMAX -I"$OUT/upstream" -I"$UP/src/dxvk" -I"$UP/src" -I"$UP/include/vulkan/include"
     -I"$UP/include/spirv/include" -I"$HERE")
RI=(-DNOMINMAX -D_WIN32_WINNT=0x0A00 -I"$HERE/stub_port" -I"$R/include" -I"$R/src/util/include"
    -I"$R/src/util/com/include" -I"$R/src/util/rc/include" -I"$R/src/util/log/include"
    -I"$R/src/util/config/include" -I"$R/src/util/sync/include" -I"$R/src/util/sha1/include"
    -I"$R/src/vulkan/include" -I"$R/src/spirv/include" -I"$R/src/wsi/include"
    -I"$R/src/swtor-vk/include" -I"$R/tests" -I"$HERE" -isystem "$R/include/vulkan/include"
    -isystem "$R/include/spirv/include")

OBJS=()
for f in "$HERE/up.cpp" "$OUT/upstream/dxvk_barrier.cpp" "$UP/src/util/log/log.cpp" \
         "$UP/src/util/util_env.cpp" "$UP/src/util/util_string.cpp"; do
  o="$OUT/up_$(basename "${f%.*}").o"
  "$CXX" -std=c++20 -O1 -w "${UPI[@]}" -c "$f" -o "$o"; OBJS+=("$o")
done
for f in "$HERE/port.cpp" "$R/src/swtor-vk/barrier.cxx" "$R/src/util/log/log.cxx" \
         "$R/src/util/env.cxx" "$R/src/util/string.cxx" "$R/src/vulkan/names.cxx"; do
  o="$OUT/port_$(basename "${f%.*}").o"
  "$CXX" -std=c++23 -O1 -w "${RI[@]}" -c "$f" -o "$o"; OBJS+=("$o")
done
"$CXX" "${OBJS[@]}" -luser32 -o "$OUT/diff_barrier.exe"
DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none "$OUT/diff_barrier.exe" "$CASES"
