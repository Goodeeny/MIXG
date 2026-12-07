#!/bin/sh
# Один раз: скачать исходники Calf Studio Gear (LGPL-2.1+) в extern/calf.
# Нужны только DSP-заголовки (chorus/phaser): компилируем их как часть
# mixg-calf.so. GUI/GTK не тянем.
set -e
cd "$(dirname "$0")/.."
if [ -d extern/calf/src/calf ]; then
    echo "Calf уже на месте: extern/calf"
    exit 0
fi
git clone --depth 1 https://github.com/calf-studio-gear/calf.git extern/calf
echo "Готово: extern/calf"
