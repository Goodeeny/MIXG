#!/bin/sh
# Один раз: скачать исходники Calf Studio Gear (LGPL-2.1+) в extern/calf.
# Нужны только DSP-заголовки (chorus/phaser): компилируем их как часть
# mixg-calf.so. GUI/GTK не тянем.
#
# Воспроизводимость: пин на конкретный commit (не master), чтобы сборка не
# «поехала» при обновлении upstream. Если нужен апгрейд — поменяй CALF_REF.
set -e
cd "$(dirname "$0")/.."
CALF_REF="${CALF_REF:-a1b72e10ddf15c905bc10d7deb82d889f575475c}"
if [ -d extern/calf/src/calf ]; then
    echo "Calf уже на месте: extern/calf"
    exit 0
fi
rm -rf extern/calf
git clone https://github.com/calf-studio-gear/calf.git extern/calf
git -C extern/calf checkout --quiet "$CALF_REF"
echo "Готово: extern/calf @ $(git -C extern/calf rev-parse --short HEAD)"
