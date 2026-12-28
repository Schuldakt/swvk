#!/usr/bin/env bash
# Differential test of the shader validator, the shader analysis, the fixed-function shaders and the
# adapter: links the unmodified upstream sources and the port into one program and compares their
# results. Runs in Git Bash with the Windows SDK and glslang.
#
# usage: tools/port/d3d9/diff/run_shader.sh [generated shaders [seed]]
#   BUILD     configured build folder to take the sources and include paths from (default: build-d3d9)
#   DXVK_DIR  upstream clone with submodules (default: next to this repository)
#   GLSLANG   compiler for upstream's fixed-function shaders (default: from the Vulkan SDK)
#
# Then compares the shaders of the game, if they are on this machine, and prints what they use:
#   SWVK_SHADER_CORPUS  folder with the .vso and .pso files (default: swtor_shader_dump/shaders)
#                       and next to it, if it exists, shaders_trace
# They are game data: only file names and counts are printed.
#
# Without assertions on either side, because the inputs include broken shaders. Upstream's objects
# are kept in $BUILD/diff/shader/up; delete the folder after changing the upstream clone.
# Upstream's error messages for broken shaders go to log.txt there. Ends with "<n> checks, 0 mismatches".
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
R="$(cd "$HERE/../../../.." && pwd -W)"
export HERE R UP="$(cd "${DXVK_DIR:-$R/../dxvk}" && pwd -W)"
BUILD="$R/${BUILD:-build-d3d9}"
export OUT="$BUILD/diff/shader"
GLSLANG="${GLSLANG:-$(command -v glslang || ls /c/VulkanSDK/*/Bin/glslang.exe | tail -1)}"
mkdir -p "$OUT/up" "$OUT/port" "$OUT/include"

for s in vert.vert frag.frag frag_sample.frag; do
  name=d3d9_fixed_function_${s%.*}
  "$GLSLANG" --quiet --target-env vulkan1.3 --vn "$name" -o "$OUT/include/$name.h" \
    "$UP/src/d3d9/shaders/d3d9_fixed_function_$s"
done

"$GLSLANG" --quiet --target-env vulkan1.3 --vn dxvk_dummy_frag -o "$OUT/include/dxvk_dummy_frag.h" \
  "$UP/src/dxvk/shaders/dxvk_dummy_frag.frag"

export COMMON="-O1 -w -DNDEBUG -DNOMINMAX -D_WIN32_WINNT=0x0A00"
export UPI="-DDXVK_WSI_WIN32 -I$OUT/include -I$UP/src -I$UP/include/vulkan/include -I$UP/include/spirv/include -I$UP/subprojects/dxbc-spirv -I$UP/subprojects/libdisplay-info/include -I$HERE"

printf '%s\0' "$UP"/src/d3d9/d3d9_{shader_validator,shader_analysis,constant_copy,adapter,format,names,monitor,options,util,fixed_function}.cpp \
  "$UP"/src/dxvk/dxvk_{shader,shader_spirv,shader_io,pipelayout,format,util}.cpp "$UP"/src/spirv/*.cpp \
  "$UP"/src/util/log/log.cpp "$UP"/src/util/util_{env,string,matrix,luid}.cpp "$UP"/src/util/config/config.cpp \
  "$UP"/src/wsi/wsi_platform.cpp "$UP"/src/wsi/win32/*.cpp \
  "$UP"/subprojects/dxbc-spirv/{util,ir,sm3}/*.cpp \
  | xargs -0 -P 12 -I{} bash -c 'o="$OUT/up/$(basename "$1" .cpp).o"
      [[ -f "$o" ]] || clang++ -std=c++20 $COMMON $UPI -Wno-c++11-narrowing -c "$1" -o "$o"' _ {}
clang++ -std=c++20 $COMMON $UPI -c "$HERE/up_shader.cpp" -o "$OUT/up/_shader.o"
clang++ -std=c++20 $COMMON $UPI -fno-access-control -c "$HERE/up_adapter.cpp" -o "$OUT/up/_adapter.o"

python -I - "$BUILD/compile_commands.json" "$OUT" "$R" <<'P'
import json, shlex, sys
flags, files = None, []
for entry in json.load(open(sys.argv[1])):
    name = entry['file'].replace('\\', '/')
    if not name.lower().startswith(sys.argv[3].lower() + '/src/'):
        continue
    files.append(name)
    if name.endswith('/d3d9/util.cxx'):
        args, flags = iter(shlex.split(entry['command'].replace('\\', '/'))), []
        for arg in args:
            if arg == '-isystem':
                flags += [arg, next(args)]
            elif arg.startswith(('-I', '-DSWVK_BUILD_')) or arg == '-DCOM_STDMETHOD_CAN_THROW':
                flags.append(arg)
open(sys.argv[2] + '/files.txt', 'w', newline='').write('\n'.join(files) + '\n')
open(sys.argv[2] + '/flags.txt', 'w', newline='').write(' '.join(flags))
P
export PORTI="$(cat "$OUT/flags.txt") -DSWVK_VERSION=\"0\" -I$R/tests -I$HERE"
rm -f "$OUT"/port/*.o
{ cat "$OUT/files.txt"; echo "$HERE/shader_driver.cxx"; } | tr '\n' '\0' \
  | xargs -0 -P 12 -I{} bash -c 'clang++ -std=c++23 $COMMON $PORTI -c "$1" -o "$OUT/port/$(echo "${1#$R/}" | tr / _).o"' _ {}

# What the frontend's device, the backend's device and libdisplay-info would provide stays
# unresolved and is never called
ls "$OUT"/up/*.o "$OUT"/port/*.o | sed 's/^/"/; s/$/"/' >"$OUT/objects.rsp"
clang++ "@$(cygpath -w "$OUT/objects.rsp" | tr '\\' /)" -fuse-ld=lld -Wl,/FORCE:UNRESOLVED -luser32 -lgdi32 -lsetupapi -ladvapi32 \
  -ld3dcompiler -o "$OUT/diff_shader.exe" 2>&1 | grep -E 'error|undefined symbol' | sort -u >"$OUT/unresolved.txt" || true
grep -vi 'undefined symbol' "$OUT/unresolved.txt" || true
status=0
DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none "$OUT/diff_shader.exe" "$@" 2>"$OUT/log.txt" || status=$?

echo "== shaders of the game"
CORPUS="${SWVK_SHADER_CORPUS:-$R/swtor_shader_dump/shaders}"
DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none "$OUT/diff_shader.exe" corpus "$CORPUS" "$OUT/corpus.tsv" 2>>"$OUT/log.txt" || [[ $? == 77 ]] || status=1

echo "== shaders of the game that are only in the API trace"
DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none "$OUT/diff_shader.exe" corpus "$(dirname "$CORPUS")/shaders_trace" "$OUT/corpus_trace.tsv" 2>>"$OUT/log.txt" || [[ $? == 77 ]] || status=1
exit $status
