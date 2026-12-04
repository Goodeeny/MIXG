#!/bin/sh
# Установка PipeWire под MIX.G (RT-стенд).
#
# Запуск: sh tools/pipewire/install.sh
# Отдельно требует sudo только шаг systemctl --system (если демон системный).
#
# Раскладка:
#   CPU0,1 — RT-аудио (isolcpus=0,1 nohz_full=0,1)  → CPUAffinity=0 1
#   CPU2,3 — IRQ, система (irqaffinity=2,3)          → tools/rt_tune.sh
set -e

HERE=$(cd "$(dirname "$0")" && pwd)

echo "== 1. PipeWire: quantum 64, RT-prio, lock-quantum =="
mkdir -p "$HOME/.config/pipewire/pipewire.conf.d"
cp "$HERE/99-mixg.conf" "$HOME/.config/pipewire/pipewire.conf.d/99-mixg.conf"
echo "   → $HOME/.config/pipewire/pipewire.conf.d/99-mixg.conf"

echo "== 2. Привязка RT-потоков к CPU0,1 =="
if systemctl --user list-unit-files pipewire.service >/dev/null 2>&1; then
    mkdir -p "$HOME/.config/systemd/user/pipewire.service.d"
    cp "$HERE/pipewire.systemd.conf" "$HOME/.config/systemd/user/pipewire.service.d/cpu-affinity.conf"
    systemctl --user daemon-reload
    systemctl --user restart pipewire 2>/dev/null || true
    echo "   → user unit: pipewire.service.d/cpu-affinity.conf"
elif [ -f /etc/systemd/system/pipewire.service ]; then
    echo "   системный демон: скопируйте $HERE/pipewire.systemd.conf"
    echo "   в /etc/systemd/system/pipewire.service.d/cpu-affinity.conf (sudo)"
else
    echo "   systemd-юнита pipewire нет — pipewire запускается вручную."
    echo "   Привязку CPU сделайте при запуске:  taskset -c 0,1 pipewire &"
fi

echo "== 3. Проверка =="
if command -v pw-cli >/dev/null 2>&1; then
    pw-cli info 0 2>/dev/null | head -5 || echo "   (pipewire не отвечает)"
else
    echo "   pw-cli нет: поставьте пакет pipewire-bin"
fi
echo
echo "Дальше: sudo sh tools/rt_tune.sh (IRQ → CPU2,3, governor, watchdog)."
echo "Запуск движка: ./build-lsp/mixg --transport pipewire --in-ch 18 --out-ch 18 --period 64"
