#!/usr/bin/env bash
# Compares shader.cxx and shader_spirv.cxx with the unmodified upstream sources: metadata,
# layouts, patched SPIR-V word for word, and the create infos of pipeline libraries. Both halves
# run against a stub device that writes every argument to a trace; the traces of the same random
# inputs have to be equal. Windows only: uses the real SDK. Needs the Vulkan SDK's glslang and
# spirv-as for the modules in glsl/ and asm/.
#
# usage: tools/port/diff/shader/run.sh [output directory] [number of cases]
#   DXVK_DIR  upstream clone (default ~/Desktop/Repos/dxvk)
#   CXX       compiler (default clang++)
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
R="$(cd "$HERE/../../../.." && pwd -W)"
UP="${DXVK_DIR:-$HOME/Desktop/Repos/dxvk}"
CXX="${CXX:-clang++}"
OUT="${1:-$R/build/diff/shader_spirv}"
CASES="${2:-200000}"
mkdir -p "$OUT/upstream" "$OUT/modules" "$OUT/port"

# A quoted include looks next to the including file first, so upstream's sources are copied away
# from the real device and pipeline manager headers, next to the stubs.
cp "$UP"/src/dxvk/dxvk_{shader,shader_spirv,shader_io,pipelayout}.cpp "$HERE"/stub_up/*.h "$OUT/upstream/"
glslang --quiet --target-env vulkan1.3 --vn dxvk_dummy_frag -o "$OUT/upstream/dxvk_dummy_frag.h" "$UP/src/dxvk/shaders/dxvk_dummy_frag.frag"

# SPIR-V 1.0 and 1.6 have different rules for the interface of an entry point
rm -f "$OUT"/modules/*
for f in "$HERE"/glsl/*; do for v in 1.0 1.3; do
  glslang --quiet --target-env vulkan$v -o "$OUT/modules/$(basename "$f").$v.spv" "$f"
done; done
spirv-as --target-env spv1.0 -o "$OUT/modules/nested.geom.1.0.spv" "$HERE/asm/nested.geom.spvasm"
spirv-as --target-env spv1.6 -o "$OUT/modules/nested.geom.1.6.spv" "$HERE/asm/nested.geom.spvasm"
spirv-as --target-env spv1.6 -o "$OUT/modules/spec.frag.1.6.spv" "$HERE/asm/spec.frag.spvasm"

# The checked-in built-in shaders
GEN=("$R/src/swtor-vk/shaders/generated" "$R/src/swtor-vk/hud/shaders/generated" "$R/src/d3d9/shaders/generated")
{ for g in "${GEN[@]}"; do (cd "$g" && find . -name '*.hxx' | sort | sed 's|^\./\(.*\)$|#include <\1>|'); done
  echo "static std::vector<std::vector<uint32_t>> builtInModules() { using namespace dakt::swvk::shaders; std::vector<std::vector<uint32_t>> r;"
  grep -rhoE 'constexpr dakt::array<uint32t, [0-9]+U> k[A-Za-z0-9]+' "${GEN[@]}" | sed -E 's|.* (k[A-Za-z0-9]+)$|r.emplace_back(\1.begin(), \1.end());|'
  echo "return r; }"; } > "$OUT/port/built_in_modules.inc"

UPI=(-DNOMINMAX -I"$OUT/upstream" -I"$UP/src/dxvk" -I"$UP/src" -I"$UP/include/vulkan/include"
     -I"$UP/include/spirv/include" -I"$HERE")
RI=(-DNOMINMAX -D_WIN32_WINNT=0x0A00 -I"$HERE/stub_port" -I"$OUT/port" -I"$R/include" -I"$R/src/util/include"
    -I"$R/src/util/com/include" -I"$R/src/util/rc/include" -I"$R/src/util/log/include"
    -I"$R/src/util/config/include" -I"$R/src/util/sync/include" -I"$R/src/util/sha1/include"
    -I"$R/src/vulkan/include" -I"$R/src/spirv/include" -I"$R/src/wsi/include"
    -I"$R/src/swtor-vk/include" -I"$R/tests" -I"$HERE" -isystem "$R/include/vulkan/include"
    -isystem "$R/include/spirv/include")
for g in "${GEN[@]}"; do RI+=(-I"$g"); done

# The stream operators of the Vulkan enums are global in both, so the port's serve both halves
OBJS=()
for f in "$HERE/up.cpp" "$OUT"/upstream/*.cpp "$UP/src/dxvk/dxvk_util.cpp" "$UP/src/dxvk/dxvk_format.cpp" "$UP/src/spirv/spirv_code_buffer.cpp" \
         "$UP/src/util/log/log.cpp" "$UP/src/util/util_env.cpp" "$UP/src/util/util_string.cpp"; do
  o="$OUT/up_$(basename "${f%.*}").o"
  "$CXX" -std=c++20 -O1 -w "${UPI[@]}" -c "$f" -o "$o"; OBJS+=("$o")
done
for f in "$HERE/port.cpp" "$R"/src/swtor-vk/{shader,shader_spirv,shader_io,pipelayout,util,format}.cxx \
         "$R/src/spirv/code_buffer.cxx" "$R/src/util/log/log.cxx" "$R/src/util/env.cxx" \
         "$R/src/util/string.cxx" "$R/src/vulkan/names.cxx"; do
  o="$OUT/port_$(basename "${f%.*}").o"
  "$CXX" -std=c++23 -O1 -w "${RI[@]}" -c "$f" -o "$o"; OBJS+=("$o")
done
"$CXX" "${OBJS[@]}" -luser32 -o "$OUT/diff_shader.exe"
DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none "$OUT/diff_shader.exe" "$CASES" "$OUT"/modules/*.spv
