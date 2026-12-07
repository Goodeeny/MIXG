#!/bin/sh
# Один раз: скачать исходники Dragonfly Reverb (GPL-3) в extern/dragonfly-reverb.
# Нужен только common/freeverb + (для справки) plugins/*. Сборка — наш CMake
# (modular .so mixg-dragonfly).
#
# Воспроизводимость: пин на конкретный commit (не master). Для апгрейда —
# поменяй DF_REF.
set -e
cd "$(dirname "$0")/.."
DF_REF="${DF_REF:-faf0322e8d3d44cdf998e19a037aacba25231dcc}"
if [ -d extern/dragonfly-reverb/common/freeverb ]; then
    echo "Dragonfly Reverb уже на месте: extern/dragonfly-reverb"
    exit 0
fi
rm -rf extern/dragonfly-reverb
git clone https://github.com/michaelwillis/dragonfly-reverb.git extern/dragonfly-reverb
git -C extern/dragonfly-reverb checkout --quiet "$DF_REF"

# Патч под C++17: убрать устаревшие динамические спецификации исключений.
sed -i -E 's/[[:space:]]*throw\(std::bad_alloc\)//g' extern/dragonfly-reverb/common/freeverb/*.hpp \
         extern/dragonfly-reverb/common/freeverb/*.cpp 2>/dev/null || true
echo "Готово: extern/dragonfly-reverb @ $(git -C extern/dragonfly-reverb rev-parse --short HEAD) (патч C++17 применён)"
