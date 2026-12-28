#!/usr/bin/env bash
# Compares the Direct3D 9 interface object with the unmodified d3d9_interface.cpp and d3d9_adapter.cpp:
# random graphics cards, displays and options, and random arguments for every method, up to the point where
# a device of the backend is created. Also asks both what the game asks (tests/d3d9/interface_queries.hxx).
# The backend's instance and adapters are stand-ins, and so are the functions that list displays and monitors. Windows only, Git Bash.
#
# Left out: GetAdapterDisplayMode without an output, which crashes upstream, and queries for the interfaces
# of the parts that are not ported (interop, Direct3D 8).
#
# usage: tools/port/d3d9/diff_interface/run.sh [worlds [seed]]
#   DXVK_DIR  upstream clone with submodules (default: next to this repository)
#   BUILD     configured build folder, for the library and the include paths (default: build-d3d9)
#   MUTATE    Python expression "file","old","new": plants an error in a copy of a source of the port
# Upstream's objects are kept in $BUILD/diff_interface/up.
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
export HERE R="$(cd "$HERE/../../../.." && pwd -W)"
export UP="$(cd "${DXVK_DIR:-$R/../dxvk}" && pwd -W)"
export OUT="$R/${BUILD:-build-d3d9}/diff_interface"
mkdir -p "$OUT/up" "$OUT/port"
export COMMON="-O1 -w -DNOMINMAX -D_WIN32_WINNT=0x0A00 -I$HERE"
export UPI="-DDXVK_WSI_WIN32 -DNDEBUG -Wno-c++11-narrowing -I$UP/src -I$UP/include/vulkan/include -I$UP/include/spirv/include -I$UP/subprojects/dxbc-spirv -I$UP/subprojects/libdisplay-info/include"
PORTI="-DSWVK_VERSION=\"0\" -DCOM_STDMETHOD_CAN_THROW -I$R/include -I$R/tests"
for d in util/include util/{com,rc,log,config,sync,sha1}/include vulkan/include spirv/include wsi/include swtor-vk/include swtor-vk/internal d3d9/include dxbc-spirv/include d3d9/shaders/generated swtor-vk/shaders/generated swtor-vk/hud/include swtor-vk/hud/shaders/generated; do PORTI+=" -I$R/src/$d"; done
export PORTI+=" -isystem $R/include/vulkan/include -isystem $R/include/spirv/include"

printf '%s\0' "$UP"/src/d3d9/d3d9_{interface,interop,bridge,adapter,format,names,monitor,options,util}.cpp "$UP"/src/dxvk/dxvk_{format,util,options}.cpp \
  "$UP"/src/util/log/log.cpp "$UP"/src/util/util_{env,string,luid}.cpp "$UP"/src/util/config/config.cpp "$UP"/src/util/com/com_guid.cpp "$UP"/src/util/thread.cpp \
  "$UP"/src/wsi/wsi_platform.cpp "$UP"/src/wsi/win32/*.cpp \
  | xargs -0 -P 12 -I{} bash -c 'o="$OUT/up/$(basename "$1" .cpp).o"; [[ -f "$o" ]] || clang++ -std=c++20 $COMMON $UPI -c "$1" -o "$o"' _ {}
clang++ -std=c++20 $COMMON $UPI -fno-access-control -c "$HERE/up.cpp" -o "$OUT/up/_up.o"

SOURCES=("$HERE/driver.cxx" $(ls "$R"/src/{d3d9,swtor-vk,util,vulkan,spirv,wsi,swtor-vk/hud,util/*,dxbc-spirv/*,dxbc-spirv/*/*}/*.cxx | sort -u | grep -v d3d9/main.cxx))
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
  # Only what is newer than its object. Remove the folder after a change of a header.
  printf '%s\0' "${SOURCES[@]}" | xargs -0 -P 12 -I{} bash -c 'n="${1#$R/}"; o="$OUT/port/${n//\//_}.o"; [[ -s "$1" && ! "$o" -nt "$1" ]] || exit 0; clang++ -std=c++23 $COMMON $PORTI -c "$1" -o "$o"' _ {}
  NAME=none
fi

EXE="$OUT/diff_interface${MUTATE:+_mutated}.exe"; rm -f "$EXE"
# The stand-ins come first: the linker takes the first definition of a symbol. What only a device needs stays
# unresolved and is never called.
{ echo "$OUT/up/_up.o"; ls "$OUT"/port/*driver.cxx.o; ls "$OUT"/up/*.o "$OUT"/port/*.o | grep -v "/_up.o\|driver.cxx.o\|$NAME"; [[ -z "$MUTATE" ]] || echo "$OUT/mutated.o"; } | sed 's/^/"/; s/$/"/' >"$OUT/objects.rsp"
clang++ "@$OUT/objects.rsp" -fuse-ld=lld -Wl,/FORCE:UNRESOLVED -Wl,/FORCE:MULTIPLE -luser32 -lgdi32 -lsetupapi -ladvapi32 -o "$EXE" >"$EXE.txt" 2>&1 || { grep error "$EXE.txt" | head; exit 1; }
DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none SWVK_SHADER_CACHE=0 "$EXE" "$@"
