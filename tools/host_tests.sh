#!/usr/bin/env bash
# Host regression without CMake: builds afcore from the same sources the CMake target lists, then
# builds and runs every host test in avatarforge-engine/src/test/cpp. Flags mirror CMakeLists:
# C++17, no fast-math, fp-contract off.
#
#   tools/host_tests.sh [test-name-filter]
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CPP="$ROOT/avatarforge-engine/src/main/cpp"
OUT="${OUT:-/tmp/af-host-build}"
mkdir -p "$OUT"
CXX=${CXX:-g++}
FLAGS="-std=c++17 -O1 -fno-math-errno -fno-finite-math-only -ffp-contract=off -Wall -Wextra"
INC="-I$CPP -I$CPP/include -I$CPP/src -I$CPP/src/render"

SOURCES="af_anatomy af_body render/af_avatar_lod af_engine af_field af_glb af_glb_read af_hair_cards
         af_json af_image af_isosurface af_png af_png_decode af_prompt af_rig af_scene af_scene_bridge
         af_profiler af_spec af_texture af_uv"

echo "== compiling afcore ($(echo $SOURCES | wc -w) translation units) =="
pids=""
for s in $SOURCES; do
  o="$OUT/$(echo "$s" | tr '/' '_').o"
  if [ ! -f "$o" ] || [ "$CPP/src/$s.cpp" -nt "$o" ]; then
    $CXX $FLAGS $INC -c "$CPP/src/$s.cpp" -o "$o" 2>"$o.err" &
    pids="$pids $!"
  fi
done
fail=0
for p in $pids; do wait $p || fail=1; done
if [ -s "$OUT/"*.err ] 2>/dev/null; then grep -l . $OUT/*.err 2>/dev/null | head -5; fi
if [ "$fail" -ne 0 ]; then
  echo "afcore compile FAILED - see $OUT/*.err"
  grep -h "error:" $OUT/*.err | head -10
  exit 1
fi
ar rcs "$OUT/libafcore.a" "$OUT"/*.o 2>/dev/null
echo "afcore built: $OUT/libafcore.a ($(stat -c%s "$OUT/libafcore.a") bytes)"

echo "== running host tests =="
filter="${1:-}"
rc=0
for t in "$ROOT"/avatarforge-engine/src/test/cpp/*_test.cpp; do
  name=$(basename "$t" .cpp)
  case "$name" in *"$filter"*) ;; *) continue;; esac
  bin="$OUT/$name"
  if ! $CXX $FLAGS $INC "$t" "$OUT/libafcore.a" -lz -ldl -lpthread -o "$bin" 2>"$OUT/$name.build.log"; then
    echo "BUILD FAIL  $name"; head -5 "$OUT/$name.build.log"; rc=1; continue
  fi
  if timeout 120 "$bin" >"$OUT/$name.log" 2>&1; then
    echo "PASS        $name  ($(grep -c '^PASS' "$OUT/$name.log" 2>/dev/null || echo 0) assertions)"
  else
    echo "FAIL        $name"; tail -8 "$OUT/$name.log"; rc=1
  fi
done
exit $rc
