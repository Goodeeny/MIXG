#!/bin/sh
# Один раз: подготовить исходники AmpForge для нативного модуля.
#   extern/ampforge/core          — header-only DSP-блоки (GPL-3.0+)
#   extern/ampforge-nam           — NeuralAmpModelerCore (MIT) + Eigen/nlohmann
# Источник по умолчанию — существующий checkout ~/Desktop/AmpForge (с уже
# загруженными NAM-зависимостями в build/_deps). Иначе — git clone + submodule.
set -e
cd "$(dirname "$0")/.."
SRC="${AMPFORGE_SRC:-$HOME/Desktop/AmpForge}"

if [ -d extern/ampforge/core ] && [ -d extern/ampforge-nam/NAM ]; then
    echo "AmpForge уже на месте: extern/ampforge, extern/ampforge-nam"
    exit 0
fi

mkdir -p extern

# --- core-блоки ---
if [ -d "$SRC/core" ]; then
    echo "Беру core из $SRC/core"
    rm -rf extern/ampforge
    mkdir -p extern/ampforge
    cp -r "$SRC/core" extern/ampforge/core
else
    echo "Нет $SRC/core — клонирую AmpForge"
    rm -rf extern/ampforge
    git clone --depth 1 https://github.com/Loursy/ampforge.git extern/ampforge
fi

# --- NAM-ядро ---
NAMCORE="$SRC/build/_deps/neuralampmodelercore-src"
if [ -d "$NAMCORE/NAM" ]; then
    echo "Беру NeuralAmpModelerCore из $NAMCORE"
    rm -rf extern/ampforge-nam
    mkdir -p extern/ampforge-nam
    cp -r "$NAMCORE/NAM" extern/ampforge-nam/NAM
    cp -r "$NAMCORE/Dependencies" extern/ampforge-nam/Dependencies
else
    echo "Нет $NAMCORE — клонирую NeuralAmpModelerCore + Eigen"
    rm -rf extern/ampforge-nam
    git clone https://github.com/sdatkinson/NeuralAmpModelerCore.git extern/ampforge-nam
    ( cd extern/ampforge-nam && git submodule update --init Dependencies/eigen )
fi
echo "Готово: extern/ampforge, extern/ampforge-nam"
