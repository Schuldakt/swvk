#!/usr/bin/env bash
# Compares meta_clear, meta_blit, meta_mipgen, meta_copy and meta_resolve with the unmodified
# upstream sources, each on its own translator: the SPIR-V word for word, and every value that is
# passed to createBuiltInPipelineLayout, createBuiltInComputePipeline, createBuiltInGraphicsPipeline
# and createView of a stub device and image. Exhaustive over formats, view types, sample counts,
# aspects and resolve modes; random for input attachment copies and for the views. Windows only.
#
# usage: tools/port/diff/meta/run.sh [output directory] [number of random cases]
#   DXVK_DIR   upstream clone (default ~/Desktop/Repos/dxvk)
#   CXX        compiler (default clang++)
#   SPIRV_VAL  path of spirv-val. If set, also validates a sample of the port's modules.
#              Blits of multisampled arrays (1_*) are invalid in both halves: the pixel shader joins
#              a signed coordinate and an unsigned layer. Direct3D 9 has no multisampled arrays.
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
R="$(cd "$HERE/../../../.." && pwd -W)"
UP="${DXVK_DIR:-$HOME/Desktop/Repos/dxvk}"
export CXX="${CXX:-clang++}"
export OUT="${1:-$R/build/diff/meta}"
CASES="${2:-20000}"
TR="$UP/subprojects/dxbc-spirv"
mkdir -p "$OUT/upstream" "$OUT/up" "$OUT/port"

# A quoted include looks next to the including file first, so upstream's sources are copied away
# from the real device header, next to the stubs.
cp "$UP"/src/dxvk/dxvk_shader_builtin.{h,cpp} "$UP"/src/dxvk/dxvk_meta_{clear,blit,mipgen,copy,resolve}.{h,cpp} "$HERE"/stub_up/*.h "$OUT/upstream/"
glslang --quiet --target-env vulkan1.3 --vn dxvk_mipgen -o "$OUT/upstream/dxvk_mipgen.h" "$UP"/src/dxvk/shaders/dxvk_mipgen.comp

export UPI="-DNOMINMAX -I$OUT/upstream -I$UP/src/dxvk -I$UP/src -I$TR -I$UP/include/vulkan/include -I$UP/include/spirv/include -I$HERE"
RI="-DNOMINMAX -D_WIN32_WINNT=0x0A00 -I$HERE/stub_port -I$R/include -I$R/tests -I$HERE -isystem $R/include/vulkan/include -isystem $R/include/spirv/include -I$R/src/swtor-vk/shaders/generated"
for d in util util/com util/rc util/log util/config util/sync util/sha1 vulkan spirv wsi swtor-vk dxbc-spirv; do RI+=" -I$R/src/$d/include"; done
export RI

rm -f "$OUT"/port/*.o "$OUT"/up/{up,dxvk_shader_builtin,dxvk_meta_}*.o
printf '%s\0' "$HERE/up.cpp" "$OUT"/upstream/*.cpp "$UP"/src/dxvk/dxvk_format.cpp "$UP"/src/util/util_string.cpp \
  "$TR"/{util,ir,ir/passes,spirv}/*.cpp | xargs -0 -P 8 -I{} bash -c \
  'o="$OUT/up/$(basename "$1" .cpp).o"; [[ -f $o ]] || "$CXX" -std=c++20 -O1 -w $UPI -c "$1" -o "$o"' _ {}
printf '%s\0' "$HERE/port.cpp" "$R"/src/swtor-vk/{shader_builtin,format,meta_clear,meta_blit,meta_mipgen,meta_copy,meta_resolve}.cxx "$R"/src/dxbc-spirv/{ir,util,spirv}/*.cxx \
  "$R"/src/dxbc-spirv/ir/passes/*.cxx "$R"/src/util/{string,thread}.cxx "$R/src/vulkan/names.cxx" | xargs -0 -P 8 -I{} bash -c \
  'n="${1//\//_}"; "$CXX" -std=c++23 -O1 -w $RI -c "$1" -o "$OUT/port/${n//:/}.o"' _ {}
"$CXX" "$OUT"/up/*.o "$OUT"/port/*.o -luser32 -o "$OUT/diff_meta.exe"

MODULES=
if [[ -n $SPIRV_VAL ]]; then MODULES="$OUT/modules"; rm -rf "$MODULES"; mkdir -p "$MODULES"; fi
status=0
"$OUT/diff_meta.exe" "$CASES" $MODULES || status=$?

if [[ -n $MODULES ]]; then
  export SPIRV_VAL
  find "$MODULES" -name '*.spv' -print0 | xargs -0 -P 12 -n 1 bash -c \
    'if e=$("$SPIRV_VAL" --target-env vulkan1.3 --scalar-block-layout "$1" 2>&1); then echo "valid $(basename "$1")"; else
       echo "invalid $(basename "$1"): $(head -n 1 <<<"$e")"; fi' _ > "$OUT/validation.txt" || true
  echo "spirv-val: $(grep -c '^valid' "$OUT/validation.txt") valid," \
       "$(grep -c '^invalid' "$OUT/validation.txt") invalid, see $OUT/validation.txt"
fi
exit $status
