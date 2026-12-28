#!/usr/bin/env bash
# Differential test of the Direct3D 9 frontend: links the unmodified upstream sources and the port
# into one program and compares their results. Runs in Git Bash with the Windows SDK.
#
# usage: tools/port/d3d9/diff/run.sh
#   DXVK_DIR  upstream clone with submodules (default: next to this repository)
#   OUT       directory for the program (default: build-d3d9/diff)
#
# Ends with "<n> checks, 0 mismatches".
set -e
HERE="$(cd "$(dirname "$0")" && pwd -W 2>/dev/null || pwd)"
R="$(cd "$HERE/../../../.." && (pwd -W 2>/dev/null || pwd))"
UP="${DXVK_DIR:-$R/../dxvk}"
OUT="${OUT:-$R/build-d3d9/diff}"
mkdir -p "$OUT"

COMMON=(-O1 -w -Wno-c++11-narrowing -DNOMINMAX -D_WIN32_WINNT=0x0A00)
UPI=(-I"$UP/src" -I"$UP/include/vulkan/include" -I"$UP/include/spirv/include"
     -I"$UP/subprojects/dxbc-spirv" -I"$HERE")
PORTI=(-DCOM_STDMETHOD_CAN_THROW -I"$R/include" -I"$R/include/native" -I"$R/tests" -I"$HERE"
       -I"$R/src/util/include" -I"$R/src/util/com/include" -I"$R/src/util/rc/include"
       -I"$R/src/util/log/include" -I"$R/src/util/config/include" -I"$R/src/util/sync/include"
       -I"$R/src/vulkan/include" -I"$R/src/wsi/include" -I"$R/src/swtor-vk/include"
       -I"$R/src/d3d9/include" -I"$R/src/dxbc-spirv/include" -isystem "$R/include/vulkan/include"
       -isystem "$R/include/spirv/include")

UPSRC=("$HERE/up_d3d9.cpp" "$UP"/src/d3d9/d3d9_{format,names,util,monitor,vertex_declaration,constant_copy}.cpp
       "$UP"/src/util/log/log.cpp "$UP"/src/util/util_{env,string,matrix}.cpp)
PORTSRC=("$HERE/d3d9_driver.cxx" "$R"/src/d3d9/{format,names,util,monitor,vertex_declaration,constant_copy,constant_set,spec_data,fixed_function_state}.cxx
         "$R"/src/util/log/log.cxx "$R"/src/util/com/guid.cxx "$R"/src/util/{env,string,matrix}.cxx)

OBJS=()
for f in "${UPSRC[@]}"; do
  o="$OUT/up_$(basename "${f%.*}").o"; clang++ -std=c++20 "${COMMON[@]}" "${UPI[@]}" -c "$f" -o "$o"; OBJS+=("$o")
done
for f in "${PORTSRC[@]}"; do
  o="$OUT/port_$(basename "${f%.*}").o"; clang++ -std=c++23 "${COMMON[@]}" "${PORTI[@]}" -c "$f" -o "$o"; OBJS+=("$o")
done

# The format table and QueryInterface need the adapter and the device, which are not part of the
# test: those symbols stay unresolved and are never called.
clang++ "${OBJS[@]}" -fuse-ld=lld -Wl,/FORCE:UNRESOLVED -luser32 -lgdi32 -o "$OUT/diff_d3d9.exe" 2>&1 \
  | grep -E 'error|undefined symbol' | sort -u | tee "$OUT/unresolved.txt"
DXVK_LOG_LEVEL=none SWVK_LOG_LEVEL=none "$OUT/diff_d3d9.exe"
