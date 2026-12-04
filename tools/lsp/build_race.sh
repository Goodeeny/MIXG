#!/bin/sh
# Собрать unit-benchmark всех DSP: наши ядра, LSP, Calf.
#
# Требует уже собранных:
#   /tmp/lsp-dsp      (lsp-dsp-lib)     make config && make fetch && make
#   /tmp/lsp-dspu     (lsp-dsp-units)   make config && make fetch && make
#   /tmp/calf-src     (calf)            cmake -DWANT_GUI=OFF ... && make
#   /tmp/calf-stub    (заглушка fluidsynth.h — только для сборки Calf)
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)

LSP=/tmp/lsp-dsp
LSPU=/tmp/lsp-dspu
CALF=/tmp/calf-src
STUB=/tmp/calf-stub

g++ -O3 -march=native -std=c++17 \
    "$ROOT/tools/lsp/all_bench.cpp" \
    -I"$ROOT/src" -I"$ROOT/extern/clap/include" \
    -I"$LSP/modules/lsp-common-lib/include" \
    -I"$LSP/include" -I"$LSPU/include" \
    -I"$CALF/src" -I"$CALF/build" -I"$STUB" \
    -L"$ROOT/build" -lmixg_rt \
    "$LSPU/.build/target/lsp-dsp-units/liblsp-dsp-units-1.0.39.a" \
    "$CALF/build/src/libcalf.a" \
    -lpthread -lm -lsndfile -lexpat \
    -o "$ROOT/build/mixg_race"

echo "built: $ROOT/build/mixg_race"
