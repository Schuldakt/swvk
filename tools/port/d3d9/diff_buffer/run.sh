#!/usr/bin/env bash
# Compares the vertex and index buffers, and the device's LockBuffer, UnlockBuffer and FlushBuffer with
# what they need, with the unmodified upstream sources. Random buffers, locks and options; compared are
# results, pointers, the state of the buffers, every buffer and allocation that is created, the contents
# of every upload, submissions and waits. The backend is a stand-in on both sides. Windows only.
#
# Left out: locks with a size that start behind the end of a buffer, for which upstream copies memory
# out of bounds, and a discard without memory, for which it crashes.
#
# usage: tools/port/d3d9/diff_buffer/run.sh [sessions [seed]]
#   DXVK_DIR  upstream clone with submodules (default: next to this repository)
#   OUT       directory for the program (default: build-d3d9/diff_buffer)
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
R="$(cd "$HERE/../../../.." && pwd -W)"
UP="${DXVK_DIR:-$R/../dxvk}"
OUT="${OUT:-$R/build-d3d9/diff_buffer}"
mkdir -p "$OUT"

COMMON=(-O1 -w -Wno-c++11-narrowing -DNOMINMAX -D_WIN32_WINNT=0x0A00 -I"$HERE")
UPI=(-I"$UP/src" -I"$UP/include/vulkan/include" -I"$UP/include/spirv/include" -I"$UP/subprojects/dxbc-spirv")
PORTI=(-DCOM_STDMETHOD_CAN_THROW -I"$R/include"
       -I"$R/src/util/include" -I"$R/src/util/com/include" -I"$R/src/util/rc/include"
       -I"$R/src/util/log/include" -I"$R/src/util/config/include" -I"$R/src/util/sync/include"
       -I"$R/src/util/sha1/include" -I"$R/src/vulkan/include" -I"$R/src/spirv/include" -I"$R/src/wsi/include"
       -I"$R/src/swtor-vk/include" -I"$R/src/swtor-vk/hud/include" -I"$R/src/d3d9/include" -I"$R/src/dxbc-spirv/include"
       -isystem "$R/include/vulkan/include" -isystem "$R/include/spirv/include")

# The stand-ins come first: the linker takes the first definition of a symbol
OBJS=()
build() { local o="$OUT/$1_$(basename "${3%.*}").o"; clang++ "-std=$2" "${COMMON[@]}" "${@:4}" -c "$3" -o "$o"; OBJS+=("$o"); }
build up c++20 "$HERE/up.cpp" -fno-access-control "${UPI[@]}"
build port c++23 "$HERE/port.cxx" -fno-access-control "${PORTI[@]}"
build main c++20 "$HERE/driver.cpp"
for f in d3d9/d3d9_{device,common_buffer,buffer,util} dxvk/dxvk_{cs,staging} util/util_{flush,env,string} \
         util/log/log util/com/com_{guid,private_data} util/thread util/sync/sync_recursive; do
  build up c++20 "$UP/src/$f.cpp" "${UPI[@]}"
done
for f in d3d9/{device,common_buffer,buffer,util,initializer} swtor-vk/{cs,staging} util/{flush,env,string,thread} \
         util/log/log util/com/{guid,private_data}; do
  build port c++23 "$R/src/$f.cxx" "${PORTI[@]}"
done

# Most of both devices stays unresolved and is never called
clang++ "${OBJS[@]}" -fuse-ld=lld -Wl,/FORCE:UNRESOLVED -Wl,/FORCE:MULTIPLE -luser32 -lgdi32 -o "$OUT/diff_buffer.exe" \
  > "$OUT/link.txt" 2>&1 || { grep -E 'error' "$OUT/link.txt" | head; exit 1; }
DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none "$OUT/diff_buffer.exe" "$@"
