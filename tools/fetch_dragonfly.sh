#!/bin/sh
# Один раз: скачать исходники Dragonfly Reverb (GPL-3) в extern/dragonfly-reverb.
# Нужен только common/freeverb + (для справки) plugins/*. Сборка — наш CMake
# (modular .so mixg-dragonfly).
set -e
cd "$(dirname "$0")/.."
if [ -d extern/dragonfly-reverb/common/freeverb ]; then
    echo "Dragonfly Reverb уже на месте: extern/dragonfly-reverb"
    exit 0
fi
git clone --depth 1 https://github.com/michaelwillis/dragonfly-reverb.git extern/dragonfly-reverb
echo "Готово: extern/dragonfly-reverb"

# Патч под C++17: убрать устаревшие динамические спецификации исключений.
sed -i -E 's/[[:space:]]*throw\(std::bad_alloc\)//g' extern/dragonfly-reverb/common/freeverb/*.hpp \
         extern/dragonfly-reverb/common/freeverb/*.cpp 2>/dev/null || true
echo "Патч freeverb (throw specs) применён"
