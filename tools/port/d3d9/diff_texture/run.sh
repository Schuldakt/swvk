#!/usr/bin/env bash
# Compares textures, surfaces, volumes, the initializer, and the methods of the device that create, lock,
# upload and copy them, with the unmodified upstream sources. First every combination of type, format,
# pool and usage, then random sequences. Compared are results, descriptions, pitches, pointers, the state
# of every texture, reference counts, every image, view and buffer that is created, the order of all
# commands and the contents of every upload. The backend is a stand-in on both sides. Windows only.
#
# Left out, because upstream reads or writes out of bounds, crashes or records an invalid command: copies
# with UpdateSurface and UpdateTexture that end outside of a level, dirty boxes that do not start at 0 in
# mip maps of sizes that are no powers of two, uploads to the format NULL, ColorFill of compressed formats,
# and volumes of planar formats. Also shared handles and GetDC.
#
# Resolves of the 8-bit formats average linear light in the port and stored values in upstream, on purpose.
# Those of depth take one sample in the port and an average in upstream.
# up.cpp logs upstream's commands as the port has to record them, and the program counts them at the end.
#
# usage: tools/port/d3d9/diff_texture/run.sh [sessions [seed]]
#   DXVK_DIR  upstream clone with submodules (default: next to this repository)
#   OUT       directory for the program (default: build-d3d9/diff_texture)
#   ONLY      names of the source files to compile again, for a change to a few of them
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
R="$(cd "$HERE/../../../.." && pwd -W)"
UP="${DXVK_DIR:-$R/../dxvk}"
OUT="${OUT:-$R/build-d3d9/diff_texture}"
mkdir -p "$OUT"

COMMON=(-O1 -g1 -gcodeview -w -Wno-c++11-narrowing -DNOMINMAX -D_WIN32_WINNT=0x0A00 -I"$HERE")
UPI=(-I"$UP/src" -I"$UP/include/vulkan/include" -I"$UP/include/spirv/include" -I"$UP/subprojects/dxbc-spirv")
PORTI=(-DCOM_STDMETHOD_CAN_THROW -I"$R/include"
       -I"$R/src/util/include" -I"$R/src/util/com/include" -I"$R/src/util/rc/include"
       -I"$R/src/util/log/include" -I"$R/src/util/config/include" -I"$R/src/util/sync/include"
       -I"$R/src/util/sha1/include" -I"$R/src/vulkan/include" -I"$R/src/spirv/include" -I"$R/src/wsi/include"
       -I"$R/src/swtor-vk/include" -I"$R/src/swtor-vk/hud/include" -I"$R/src/d3d9/include" -I"$R/src/dxbc-spirv/include"
       -isystem "$R/include/vulkan/include" -isystem "$R/include/spirv/include")

# The stand-ins come first: the linker takes the first definition of a symbol
OBJS=()
build() {
  local n="${3%.*}"; n="${n#$UP/}"; n="${n#$R/}"
  local o="$OUT/$1_${n//[\\\/:]/_}.o"
  OBJS+=("$o")
  if [[ -z "$ONLY" || " $ONLY " == *" $(basename "$3") "* ]]; then
    clang++ "-std=$2" "${COMMON[@]}" "${@:4}" -c "$3" -o "$o"
  fi
}
build up c++20 "$HERE/up.cpp" -fno-access-control "${UPI[@]}"
build port c++23 "$HERE/port.cxx" -fno-access-control "${PORTI[@]}"
build main c++20 "$HERE/driver.cpp"
for f in d3d9/d3d9_{device,common_texture,texture,surface,volume,initializer,common_buffer,buffer,util,format,names,adapter,interop} \
         dxvk/dxvk_{cs,staging,format,util} util/util_{flush,env,string,gdi} \
         util/log/log util/com/com_{guid,private_data} util/thread util/sync/sync_recursive; do
  build up c++20 "$UP/src/$f.cpp" "${UPI[@]}"
done
for f in d3d9/{device,device_texture,device_state,common_texture,texture,surface,volume,initializer,common_buffer,buffer,util,format,names,adapter,state} \
         swtor-vk/{cs,staging,format,util} util/{flush,env,string,thread,gdi} \
         util/log/log util/com/{guid,private_data}; do
  build port c++23 "$R/src/$f.cxx" "${PORTI[@]}"
done

# Most of both devices stays unresolved and is never called
printf '%s\n' "${OBJS[@]}" > "$OUT/objects.txt"
clang++ "${OBJS[@]}" -fuse-ld=lld -g -Wl,/FORCE:UNRESOLVED -Wl,/FORCE:MULTIPLE -luser32 -lgdi32 -ldbghelp -o "$OUT/diff_texture.exe" \
  > "$OUT/link.txt" 2>&1 || { grep -E 'error' "$OUT/link.txt" | head; exit 1; }
DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none "$OUT/diff_texture.exe" "$@"
