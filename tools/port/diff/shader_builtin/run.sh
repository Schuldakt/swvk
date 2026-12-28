#!/usr/bin/env bash
# Compares shader_builtin.cxx with the unmodified upstream source, each on its own translator: the
# SPIR-V word for word, the sampled types and resource kinds, and what printShader logs. The cases
# are one small shader for every format, view type, sample count and aspect, and random shaders out
# of all functions of the builder. Windows only: uses the real SDK.
#
# usage: tools/port/diff/shader_builtin/run.sh [output directory] [number of random cases]
#   DXVK_DIR   upstream clone (default ~/Desktop/Repos/dxvk)
#   CXX        compiler (default clang++)
#   SPIRV_VAL  path of spirv-val. If set, also validates modules of the port.
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
R="$(cd "$HERE/../../../.." && pwd -W)"
UP="${DXVK_DIR:-$HOME/Desktop/Repos/dxvk}"
export CXX="${CXX:-clang++}"
export OUT="${1:-$R/build/diff/shader_builtin}"
CASES="${2:-100000}"
TR="$UP/subprojects/dxbc-spirv"
mkdir -p "$OUT/upstream" "$OUT/up" "$OUT/port"

# A quoted include looks next to the including file first, so upstream's sources are copied away
# from the real device header, next to the stub.
cp "$UP"/src/dxvk/dxvk_shader_builtin.{h,cpp} "$HERE"/stub_up/*.h "$OUT/upstream/"

export UPI="-DNOMINMAX -I$OUT/upstream -I$UP/src/dxvk -I$UP/src -I$TR -I$UP/include/vulkan/include -I$UP/include/spirv/include -I$HERE"
RI="-DNOMINMAX -D_WIN32_WINNT=0x0A00 -I$R/include -I$R/tests -I$HERE -isystem $R/include/vulkan/include -isystem $R/include/spirv/include"
for d in util util/com util/rc util/log util/config util/sync util/sha1 vulkan spirv wsi swtor-vk dxbc-spirv; do RI+=" -I$R/src/$d/include"; done
export RI

rm -f "$OUT"/port/*.o "$OUT"/up/{up,dxvk_shader_builtin}.o
printf '%s\0' "$HERE/up.cpp" "$OUT/upstream/dxvk_shader_builtin.cpp" "$UP"/src/dxvk/dxvk_format.cpp "$UP"/src/util/util_string.cpp \
  "$TR"/{util,ir,ir/passes,spirv}/*.cpp | xargs -0 -P 8 -I{} bash -c \
  'o="$OUT/up/$(basename "$1" .cpp).o"; [[ -f $o ]] || "$CXX" -std=c++20 -O1 -w $UPI -c "$1" -o "$o"' _ {}
printf '%s\0' "$HERE/port.cpp" "$R"/src/swtor-vk/{shader_builtin,format}.cxx "$R"/src/dxbc-spirv/{ir,util,spirv}/*.cxx \
  "$R"/src/dxbc-spirv/ir/passes/{cse,remove_unused,scalarize}.cxx "$R"/src/util/{string,thread}.cxx "$R/src/vulkan/names.cxx" | xargs -0 -P 8 -I{} bash -c \
  'n="${1//\//_}"; "$CXX" -std=c++23 -O1 -w $RI -c "$1" -o "$OUT/port/${n//:/}.o"' _ {}
"$CXX" "$OUT"/up/*.o "$OUT"/port/*.o -luser32 -o "$OUT/diff_shader_builtin.exe"

MODULES=
if [[ -n $SPIRV_VAL ]]; then MODULES="$OUT/modules"; rm -rf "$MODULES"; mkdir -p "$MODULES"; fi
status=0
"$OUT/diff_shader_builtin.exe" "$CASES" $MODULES || status=$?

if [[ -n $MODULES ]]; then
  export SPIRV_VAL
  find "$MODULES" -name '*.spv' -print0 | xargs -0 -P 12 -n 1 bash -c \
    'if e=$("$SPIRV_VAL" --target-env vulkan1.3 --scalar-block-layout "$1" 2>&1); then echo valid; else
       echo "invalid $(basename "$1"): $(head -n 1 <<<"$e")"; fi' _ > "$OUT/validation.txt" || true
  echo "spirv-val: $(grep -c '^valid' "$OUT/validation.txt") valid," \
       "$(grep -c '^invalid' "$OUT/validation.txt") invalid, see $OUT/validation.txt"
fi
exit $status
