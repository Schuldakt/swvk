#!/usr/bin/env bash
# Compares cs.cxx with the unmodified upstream source: random commands in chunks, chunks from several
# threads, exceptions and shutdown, on a stub device and context. Compared are the order of execution
# and destruction, whether a command fits and the sequence numbers. No case may leak memory.
# Two things differ on purpose and are only counted: a command after structures of 20 bytes is
# aligned, so at the end of a chunk it may not fit where upstream's misaligned one does; and when a
# command throws, upstream destroys the ones before it in the chunk twice. Windows only.
#
# usage: tools/port/diff/cs/run.sh [output directory] [number of cases]
#   DXVK_DIR  upstream clone (default ~/Desktop/Repos/dxvk)
#   CXX       compiler (default clang++)
#   FLAGS     more compiler flags, such as -fsanitize=address
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
R="$(cd "$HERE/../../../.." && pwd -W)"
UP="${DXVK_DIR:-$HOME/Desktop/Repos/dxvk}"
CXX="${CXX:-clang++}"
OUT="${1:-$R/build/diff/cs}"
CASES="${2:-2000}"
mkdir -p "$OUT/upstream"

# A quoted include looks next to the including file first, so upstream's sources are copied away
# from the real device and context headers, next to the stubs.
cp "$UP"/src/dxvk/dxvk_cs.{h,cpp} "$HERE"/stub_up/*.h "$OUT/upstream/"

UPI=(-DNOMINMAX -I"$OUT/upstream" -I"$UP/src/dxvk" -I"$UP/src" -I"$UP/include/vulkan/include"
     -I"$UP/include/spirv/include" -I"$HERE")
RI=(-DNOMINMAX -D_WIN32_WINNT=0x0A00 -I"$HERE/stub_port" -I"$R/include" -I"$R/src/util/include"
    -I"$R/src/util/com/include" -I"$R/src/util/rc/include" -I"$R/src/util/log/include"
    -I"$R/src/util/config/include" -I"$R/src/util/sync/include" -I"$R/src/util/sha1/include"
    -I"$R/src/vulkan/include" -I"$R/src/spirv/include" -I"$R/src/wsi/include"
    -I"$R/src/swtor-vk/include" -I"$HERE" -isystem "$R/include/vulkan/include"
    -isystem "$R/include/spirv/include")

OBJS=()
for f in "$HERE/up.cpp" "$OUT/upstream/dxvk_cs.cpp" "$UP/src/util/log/log.cpp" \
         "$UP/src/util/thread.cpp" "$UP/src/util/util_env.cpp" "$UP/src/util/util_string.cpp"; do
  o="$OUT/up_$(basename "${f%.*}").o"
  "$CXX" -std=c++20 -O2 -w $FLAGS "${UPI[@]}" -c "$f" -o "$o"; OBJS+=("$o")
done
for f in "$HERE/port.cpp" "$R/src/swtor-vk/cs.cxx" "$R/src/util/log/log.cxx" \
         "$R/src/util/thread.cxx" "$R/src/util/env.cxx" "$R/src/util/string.cxx"; do
  o="$OUT/port_$(basename "${f%.*}").o"
  "$CXX" -std=c++23 -O2 -w $FLAGS "${RI[@]}" -c "$f" -o "$o"; OBJS+=("$o")
done
"$CXX" $FLAGS "${OBJS[@]}" -luser32 -o "$OUT/diff_cs.exe"
DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none "$OUT/diff_cs.exe" "$CASES"
