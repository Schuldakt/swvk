#!/usr/bin/env bash
# Compares shader_converter.cxx and shader_lowering.cxx with upstream's d3d9_shader.cpp: Direct3D 9
# bytecode goes through the front end, the pass for constants and render states, the legalization
# and the SPIR-V back end of each side. Compares, bit for bit, the serialized IR before and after
# the pass and in the shader object, metadata, bindings, and the SPIR-V without a pipeline state, for
# random ones, and after the vertex shaders of the game.
#
# The program, the inputs and the upstream half are the ones of tools/port/diff/shader_ir, which feeds
# upstream's output of the pass to both sides. This one replaces the port's half, and does not
# renumber upstream's instructions after the pass, so their IDs have to be equal as well.
#
# usage: tools/port/d3d9/diff/run_lowering.sh [output directory] [generated] [option sets, up to 6]
#   BUILD, DXVK_DIR, CXX, JOBS, SWVK_SHADER_CORPUS (swtor_shader_dump)  as in the other scripts
#   SPIRV_VAL  path of spirv-val. If set, also validates the port's code for every shader of the game:
#              without a pipeline, and after each vertex shader that the game uses with it
#   MUTATE     sed expression applied to a copy of shader_lowering.cxx, to test the comparison
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W)"
R="$(cd "$HERE/../../../.." && pwd -W)"
S="$R/tools/port/diff/shader_ir"
UP="$(cd "${DXVK_DIR:-$R/../dxvk}" && pwd -W)"
export CXX="${CXX:-clang++}" OUT="${1:-$R/${BUILD:-build-d3d9}/diff/lowering}"
JOBS="${JOBS:-12}"
mkdir -p "$OUT/up" "$OUT/port" "$OUT/dxbc"
OUT="$(cd "$OUT" && pwd -W)"
GLSLANG="${GLSLANG:-$(command -v glslang || ls /c/VulkanSDK/*/Bin/glslang.exe | tail -1)}"

python -I "$R/tests/dxbc-spirv/diff/patch_legalize.py" "$UP/subprojects/dxbc-spirv" "$OUT/dxbc"
TR="$OUT/dxbc/dxbc-spirv"

# From the other script: failed assertions of upstream as exceptions, and the generator of shaders
python -I - "$S" "$R/tests/dxbc-spirv/diff/driver_sm3.cxx" "$OUT" <<'P'
import os, re, sys
source, driver, out = sys.argv[1:]
def write(name, text):
    path = out + "/" + name
    if not os.path.exists(path) or open(path, encoding="utf-8").read() != text:
        open(path, "w", encoding="utf-8", newline="\n").write(text)
script = open(source + "/run.sh", encoding="utf-8").read()
write("throwing_assert.h", re.search(r"<<'H'\n(.*?)\nH\n", script, re.S).group(1) + "\n")
text, parts = open(driver, encoding="utf-8").read(), []
for first in (r"static uint32_t versionToken\(", r"struct Entry \{", r"static std::string ctab\(", r"static std::vector<Entry> randomEntries\(", r"class Generator \{"):
    found = re.findall(r"^" + first + r".*?^\}", text, re.S | re.M)
    if len(found) != 1:
        sys.exit(f"driver_sm3.cxx has changed: {first} matches {len(found)} times")
    parts.append(found[0] + (";" if first.startswith(("struct", "class")) else ""))
write("generator.inc", "\n".join(parts) + "\n")
up = open(source + "/up.cpp", encoding="utf-8").read()
up, count = re.subn(r"^    if \(d3d9\) \{ b = ir::Builder\(\);.*\n", "", up, flags=re.M)
if count != 1:
    sys.exit("up.cpp has changed")
# Invalid shaders that the port rejects. Upstream reads the buffer of the vertex shader.
line = "      r.flatInputs = analysis.GetFlatShadingMask();\n"
if up.count(line) != 1:
    sys.exit("up.cpp has changed")
up = up.replace(line, line + '      if (c.isPs && analysis.GetConstantsInfo().floatsAccessedDynamically) { r.error = "or rather, pixel shader with indexed constants, left out"; return; }\n')
write("lowering_up.cpp", up)
P

"$GLSLANG" --quiet --target-env vulkan1.3 --vn dxvk_dummy_frag -o "$OUT/dxvk_dummy_frag.h" "$UP/src/dxvk/shaders/dxvk_dummy_frag.frag"

export UPI="-DNOMINMAX -DUNPATCHED=0 -include $OUT/throwing_assert.h -I$OUT -I$TR -I$UP/src/d3d9 -I$UP/src/dxvk -I$UP/src -I$UP/include/vulkan/include -I$UP/include/spirv/include -I$S"
RI="-DNOMINMAX -D_WIN32_WINNT=0x0A00 -DNDEBUG -DCOM_STDMETHOD_CAN_THROW -DSWVK_VERSION=\"0\" -I$R/include -I$R/tests -I$S -isystem $R/include/vulkan/include -isystem $R/include/spirv/include"
for d in util util/com util/rc util/log util/config util/sync util/sha1 vulkan spirv wsi swtor-vk swtor-vk/hud swtor-vk/shaders dxbc-spirv d3d9; do RI+=" -I$R/src/$d/include"; done
export RI="$RI -I$R/src/swtor-vk/shaders/generated"

LOWERING="$R/src/d3d9/shader_lowering.cxx"
if [[ -n $MUTATE ]]; then
  sed -E "$MUTATE" "$LOWERING" >"$OUT/shader_lowering.cxx"
  cmp -s "$LOWERING" "$OUT/shader_lowering.cxx" && { echo "error: MUTATE changes nothing" >&2; exit 2; }
  LOWERING="$OUT/shader_lowering.cxx"
fi

# Objects are kept until their source changes; upstream's also until a patched file changes
newest=$(find "$TR" "$OUT/throwing_assert.h" -name '*.h' -newer "$OUT/headers" 2>/dev/null | head -1)
[[ -f $OUT/headers && -z $newest ]] || rm -f "$OUT"/up/*.o
touch "$OUT/headers"
[[ -n $MUTATE ]] || rm -f "$OUT"/port/*.o
rm -f "$OUT"/port/*shader_lowering*.o
printf '%s\0' "$OUT/lowering_up.cpp" "$UP"/src/dxvk/dxvk_{shader_ir,shader,shader_io,shader_key,pipelayout,util,format}.cpp \
  "$UP"/src/d3d9/d3d9_{shader_analysis,constant_copy}.cpp "$UP"/src/util/{log/log,util_env,util_string}.cpp "$UP/src/spirv/spirv_code_buffer.cpp" \
  "$TR"/{util,ir,ir/passes,sm3,spirv}/*.cpp | xargs -0 -P "$JOBS" -I{} bash -c \
  'o="$OUT/up/$(basename "$1" .cpp).o"; [[ $o -nt $1 ]] || "$CXX" -std=c++20 -O1 -w $UPI -c "$1" -o "$o"' _ {}
printf '%s\0' "$HERE/lowering_port.cpp" "$S/main.cpp" "$LOWERING" "$R"/src/d3d9/{shader_converter,shader_analysis,constant_copy}.cxx \
  "$R"/src/swtor-vk/{shader_ir,shader,shader_io,shader_key,pipelayout,util,format}.cxx \
  "$R"/src/dxbc-spirv/{ir,ir/passes,util,sm3,spirv}/*.cxx "$R/src/spirv/code_buffer.cxx" "$R/src/util/sha1/util.cxx" \
  "$R"/src/util/{string,thread,env,log/log}.cxx "$R/src/vulkan/names.cxx" | xargs -0 -P "$JOBS" -I{} bash -c \
  'n="${1//\//_}"; o="$OUT/port/${n//:/}.o"; [[ $o -nt $1 ]] || "$CXX" -std=c++23 -O1 -w $RI -I"$OUT" -c "$1" -o "$o"' _ {}
# The sources that hold the base class also create pipelines, for which the device is missing. Nothing
# here calls that code.
ls "$OUT"/up/*.o "$OUT"/port/*.o | sed 's/^/"/; s/$/"/' >"$OUT/objects.rsp"
"$CXX" "@$OUT/objects.rsp" -luser32 -ld3dcompiler -Xlinker -force:unresolved -o "$OUT/diff_lowering.exe" 2>"$OUT/link.txt" \
  || { grep -v 'undefined symbol\|>>>' "$OUT/link.txt"; exit 1; }
if grep 'undefined symbol' "$OUT/link.txt" | grep -vE 'Device|Descriptor(Heap|UpdateList|Set)|PipelineManager'; then exit 1; fi

export DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none SPIRV_VAL
status=0

# compare <name> <arguments of the program after the number of processes>
compare() {
  local name="$1"; shift
  rm -f "$OUT/result_$name"_*.txt
  echo "== $name"
  seq 0 $((JOBS - 1)) | xargs -P "$JOBS" -I{} bash -c \
    '"$OUT/diff_lowering.exe" "${@:2}" >"$OUT/result_$1_$2.txt" 2>"$OUT/errors_$1_$2.txt" || echo "process $2 failed"' _ \
    "$name" {} "$JOBS" "$@"
  grep -h '^MISMATCH ' "$OUT/result_$name"_*.txt | cut -c1-300 | head -12 || true
  awk -F'\t' '/\t/ { n[$2] += $1 } END { for (k in n) print k ": " n[k] }' "$OUT/result_$name"_*.txt | sort | tee "$OUT/result_$name.txt"
  grep -q "^shards that ended: $JOBS\$" "$OUT/result_$name.txt" || { echo "error: a process did not finish" >&2; status=1; }
  grep -q '^MISMATCHES: 0$' "$OUT/result_$name.txt" || status=1
}

# No shaders made of instructions: they have nothing for the pass
compare made "${2:-6000}" 0 "${3:-6}"

# The shaders of the game are not part of the repository. "trace" has the ones that the game has in its
# program and not in shaders.bin.
CORPUS="${SWVK_SHADER_CORPUS:-$R/swtor_shader_dump}"

# compare_game <name> <suffix of the folder and the manifest> <name of the run for spirv-val>
compare_game() {
  if [[ ! -f $CORPUS/manifest$2.json ]]; then
    echo "== $1: skipped, there is no $CORPUS/manifest$2.json"
    return
  fi

  python -I "$S/pairs.py" "$CORPUS" "$OUT/$1.txt" $2
  compare "$1" game "$OUT/$1.txt" 8 "$CORPUS/shaders$2"

  if [[ -n $SPIRV_VAL ]]; then
    # Made shaders are not validated: some are nonsense, for which upstream's code is not valid either
    export LINKED_MODULES="$OUT/modules$2"
    rm -rf "$LINKED_MODULES"; mkdir -p "$LINKED_MODULES"
    compare "$3" game "$OUT/$1.txt" 1 "$CORPUS/shaders$2"
    # Many files for each process, since starting one takes longer than validating a module
    find "$LINKED_MODULES" -name '*.spv' -print0 | xargs -0 -P "$JOBS" -n 20 bash -c \
      'for m; do if e=$("$SPIRV_VAL" --target-env vulkan1.3 --scalar-block-layout "$m" 2>&1); then echo valid; else
         echo "invalid $(basename "$m"): $(head -n 1 <<<"$e")"; fi; done' _ >"$OUT/validation$2.txt" || true
    if grep '^invalid' "$OUT/validation$2.txt" >"$OUT/invalid$2.txt"; then head -5 "$OUT/invalid$2.txt"; status=1; fi
    echo "spirv-val: $(grep -c '^valid' "$OUT/validation$2.txt") valid, $(grep -c '^invalid' "$OUT/validation$2.txt") invalid"
    unset LINKED_MODULES
  fi
}

compare_game game "" validated
compare_game trace _trace validated_trace
exit $status
