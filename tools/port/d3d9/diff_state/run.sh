#!/usr/bin/env bash
# Compares the state of the Direct3D 9 device with the unmodified upstream sources: every method that sets
# or gets a state, state blocks, shader creation, constant buffers and queries. Random calls go to both
# devices; compared are the results, the outputs, everything that reaches the backend, and after most
# steps of a few calls the complete state with its dirty flags. Textures and the backend are stand-ins. Windows only.
#
# Expected, and counted: the port binds a sampler again when a volume texture replaces another one or the other way around,
# because its rules for anisotropic filtering depend on that (see up.cpp).
#
# Left out, because upstream reads or writes out of bounds: sampler states above D3DSAMP_DMAPOFFSET,
# transforms that do not exist, render target 4, a texture for the displacement map sampler, ranges of
# constants that overflow, more query data than there is.
#
# usage: tools/port/d3d9/diff_state/run.sh [sessions [seed]]
#   DXVK_DIR   upstream clone with submodules (default: next to this repository)
#   BUILD      configured build folder, for the include paths (default: build-d3d9)
#   MUTATE     Python expression "file","old","new": plants an error in a copy of a source of the port.
#              See mutate.py, which does this for all states.
#   KEEP       if set, only the port is compiled again
#   EXTRA, LINK  more options for the compiler and the linker
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
export R="$(cd "$HERE/../../../.." && pwd -W)"
export UP="${DXVK_DIR:-$R/../dxvk}"
export OUT="${OUT:-$R/${BUILD:-build-d3d9}/diff_state}"
mkdir -p "$OUT/up" "$OUT/port"

export COMMON="$EXTRA -O1 -w -Wno-c++11-narrowing -DNDEBUG -DNOMINMAX -D_WIN32_WINNT=0x0A00 -I$HERE -I$R/tools/port/d3d9/diff"
export UPI="-I$UP/src -I$UP/include/vulkan/include -I$UP/include/spirv/include -I$UP/subprojects/dxbc-spirv"
export PORTI="-DCOM_STDMETHOD_CAN_THROW -I$R/include"
for d in util/include util/{com,rc,log,config,sync,sha1}/include vulkan/include spirv/include wsi/include swtor-vk/include swtor-vk/hud/include d3d9/include dxbc-spirv/include d3d9/shaders/generated swtor-vk/shaders/generated; do PORTI+=" -I$R/src/$d"; done
PORTI+=" -isystem $R/include/vulkan/include -isystem $R/include/spirv/include"

# The stand-ins come first: the linker takes the first definition of a symbol
name() { basename "$(dirname "$1")"_"$(basename "${1%.*}")"; } # some sources have the same name
upc() { local o="$OUT/up/$(name "$1").o"; [[ -n "$2" || ! -f "$o" ]] || return 0; clang++ -std=c++20 $COMMON $UPI $2 -c "$1" -o "$o"; }
portc() { clang++ -std=c++23 $COMMON $PORTI $2 -c "$1" -o "$OUT/port/$(name "$1").o"; }
export -f name upc portc
if [[ -z "$KEEP$MUTATE" ]]; then
  upc "$HERE/up.cpp" -fno-access-control & clang++ -std=c++20 $COMMON -c "$HERE/driver.cpp" -o "$OUT/driver.o" -O2 & portc "$HERE/port.cxx" -fno-access-control & wait
  [[ -f "$OUT/up/diff_state_up.o" && -f "$OUT/driver.o" && -f "$OUT/port/diff_state_port.o" ]] || exit 1
  if [[ "$EXTRA" == *DIFF_DRAW* ]]; then # the inputs of the fixed-function vertex shader
    GLSLANG="${GLSLANG:-$(command -v glslang || ls /c/VulkanSDK/*/Bin/glslang.exe | tail -1)}"
    for x in vert.vert frag.frag frag_sample.frag; do "$GLSLANG" --quiet --target-env vulkan1.3 --vn "d3d9_fixed_function_${x%.*}" -o "$OUT/d3d9_fixed_function_${x%.*}.h" "$UP/src/d3d9/shaders/d3d9_fixed_function_$x"; done
    upc "$UP/src/d3d9/d3d9_fixed_function.cpp" "-I$OUT"; upc "$UP/src/dxvk/dxvk_constant_state.cpp"
  fi
  printf '%s\0' "$UP"/src/d3d9/d3d9_{state,stateblock,constant_buffer,constant_copy,query,common_buffer,buffer,util,format,texture,surface,volume,vertex_declaration,shader_analysis,names}.cpp \
    "$UP"/src/dxvk/dxvk_{cs,staging,util,format,shader_key}.cpp "$UP"/src/util/util_{flush,env,string,matrix}.cpp "$UP"/src/util/log/log.cpp "$UP"/src/vulkan/vulkan_names.cpp \
    "$UP"/src/util/com/com_{guid,private_data}.cpp "$UP"/src/util/thread.cpp "$UP"/src/util/sync/sync_recursive.cpp \
    "$UP"/subprojects/dxbc-spirv/{util,ir,sm3}/*.cpp | xargs -0 -P 12 -I{} bash -c 'upc "$1"' _ {}
fi

[[ "$EXTRA" == *DIFF_DRAW* ]] && MORE=("$R"/src/d3d9/device_{draw,bind,fixed_function,texture}.cxx "$R"/src/swtor-vk/constant_state.cxx) # see diff_draw
SOURCES=("${MORE[@]}" "$R"/src/d3d9/{device,device_state,state,stateblock,constant_buffer,constant_set,constant_copy,query,common_buffer,buffer,util,format,texture,surface,volume,vertex_declaration,shader_analysis,shader_converter,spec_data,names,initializer,fixed_function_state}.cxx
  "$R"/src/swtor-vk/{cs,staging,format,shader_key}.cxx "$R"/src/util/{flush,env,string,matrix,thread}.cxx "$R"/src/util/log/log.cxx "$R"/src/util/sha1/*.cxx "$R"/src/vulkan/names.cxx "$R"/src/util/com/{guid,private_data}.cxx "$R"/src/dxbc-spirv/{util,ir,sm3}/*.cxx)
EXE="$OUT/diff_state.exe"; RSP="$OUT/objects.rsp"
objects() { echo "\"$OUT/up/diff_state_up.o\""; echo "\"$OUT/port/diff_state_port.o\""; echo "\"$OUT/driver.o\""; ls "$OUT"/up/*.o "$OUT"/port/*.o | grep -v 'diff_state_' | sed 's/^/"/; s/$/"/'; }
if [[ -n "$MUTATE" ]]; then
  # The rest has to be there from a run without it. Several of these can run at once.
  M="$OUT/mutated/$$"; EXE="$M/diff_state.exe"; RSP="$M/objects.rsp"; mkdir -p "$M/d3d9"; trap 'rm -rf "$M"' EXIT
  FILE="$(python -I - "$MUTATE" "$R" "$M" <<'P'
import ast, sys
name, old, new = ast.literal_eval(sys.argv[1])
text = open(f'{sys.argv[2]}/src/d3d9/{name}', encoding='utf-8').read()
if old not in text:
    sys.exit('not found: ' + old)
open(f'{sys.argv[3]}/d3d9/{name}', 'w', encoding='utf-8').write(text.replace(old, new, 1))
print(f'{sys.argv[3]}/d3d9/{name}')
P
)"
  clang++ -std=c++23 $COMMON $PORTI -c "$FILE" -o "$M/mutated.o"
  objects | sed "s|^\"$OUT/port/$(name "$FILE").o\"$|\"$M/mutated.o\"|" > "$RSP"
else
  printf '%s\0' "${SOURCES[@]}" | xargs -0 -P 12 -I{} bash -c 'portc "$1"' _ {}
  objects > "$RSP"
fi

# Most of both devices stays unresolved and is never called
clang++ "@$RSP" -fuse-ld=lld -Wl,/FORCE:UNRESOLVED -Wl,/FORCE:MULTIPLE -luser32 -lgdi32 -ld3dcompiler $LINK -o "$EXE" > "$EXE.txt" 2>&1 || { grep -E 'error' "$EXE.txt" | head; exit 1; }
DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none "$EXE" "$@"
