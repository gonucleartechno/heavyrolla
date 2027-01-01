#!/bin/bash
# Compiles HEAVY ROLLA for the browser with Emscripten: web/build.sh [out.wasm]
set -euo pipefail
cd "$(dirname "$0")/.."
OUT=${1:-docs/play/heavyrolla.wasm}
emcc web/play.c -O3 -DFM1_HOST_TEST -I app -I app/synth -I sdk/include -Wno-unused-function \
  --no-entry -sSTANDALONE_WASM -sINITIAL_MEMORY=4MB -sSTACK_SIZE=128KB -o "$OUT"
ls -l "$OUT"
