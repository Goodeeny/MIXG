#!/bin/sh
# Применить RT-настройку стенда MIX.G (Xeon/N150, 4 CPU).
#
# Что делает (каждый шаг идемпотентен):
#   1. irqaffinity: все IRQ на CPU2,3 (не на изолированные 0,1);
#   2. изолированные ядра 0,1: nohz_full + rcu_nocbs (уже в cmdline);
#   3. RT-throttling выкл. (не блокирует наш SCHED_FIFO на 50 ms);
#   4. watchdog выкл. (иначе hrtimer-тик на изолированных ядрах);
#   5. governor performance, C-states off (детерминизм частоты).
#
# Запуск: sudo sh tools/rt_tune.sh
#
# Важно: правильная раскладка на 4-ядерном стенде —
#   CPU2,3 — системные задачи и IRQ (irqaffinity=2,3),
#   CPU0,1 — ТОЛЬКО RT-поток (isolcpus/nohz_full/rcu_nocbs=0,1).
# Значит движок надо запускать с --rt-cpus 0,1.

set -e

echo "== 1. IRQ affinity → CPU2,3 для всех IRQ =="
for f in /proc/irq/*/smp_affinity_list; do
    echo 2,3 > "$f" 2>/dev/null || true
done

# 1b. USB-аудио (XR18 через xhci_hcd) — НА RT-ядра 0,1, а не на 2,3.
# Иначе пробуждение карты идёт через межъядерный путь → джиттер до ~9 мс
# и XRUN на малых блоках. Находим IRQ контроллера xhci по /proc/asound
# (usbbus) или по имени в /proc/interrupts и возвращаем на 0,1.
AUDIO_IRQS=$(awk -F: '/xhci_hcd|snd_usb/ {gsub(/ /,"",$1); print $1}' /proc/interrupts)
for irq in $AUDIO_IRQS; do
    echo 0,1 > "/proc/irq/$irq/smp_affinity_list" 2>/dev/null || true
done
[ -n "$AUDIO_IRQS" ] && echo "   USB-аудио IRQ ($AUDIO_IRQS) → 0,1"

echo "== 2. cmdline уже содержит isolcpus=0,1 nohz_full=0,1 rcu_nocbs=0,1 =="
echo "   (перезагрузка НЕ нужна, если cmdline уже такой; на этом стенде — такой)"

echo "== 3. RT-throttling: выкл. =="
sysctl -w kernel.sched_rt_runtime_us=-1

echo "== 4. Watchdog: выкл. =="
sysctl -w kernel.watchdog=0

echo "== 5. Governor performance + C-states off =="
command -v cpupower >/dev/null 2>&1 && cpupower frequency-set -g performance || true
for f in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
    echo performance > "$f" 2>/dev/null || true
done
for f in /sys/devices/system/cpu/cpu*/cpuidle/state*/disable; do
    echo 1 > "$f" 2>/dev/null || true
done

echo "== 6. cpu_dma_latency=0 (удерживаем fd в фоне) =="
# Один процесс держит /dev/cpu_dma_latency=0 → ядро не уходит в глубокие
# C-states по запросу DMA/аудио (доп. к disable state*).
pkill -f 'cpu_dma_latency_hold' 2>/dev/null || true
setsid sh -c 'exec 9<>/dev/cpu_dma_latency; printf "\000\000\000\000" >&9; exec sleep 2147483647' \
    >/dev/null 2>&1 &
echo "   cpu_dma_latency удерживается"

echo
echo "== проверка =="
echo -n "irq125 affinity: "; cat /proc/irq/125/smp_affinity_list
echo -n "USB-аудио IRQ:   "; for i in $(awk -F: '/xhci_hcd|snd_usb/ {gsub(/ /,"",$1); print $1}' /proc/interrupts); do echo -n "$i=$(cat /proc/irq/$i/smp_affinity_list 2>/dev/null) "; done; echo
echo -n "cpu_dma_hold:    "; held=; for p in $(pgrep sleep); do ls -l /proc/$p/fd 2>/dev/null | grep -q cpu_dma_latency && { held=$p; break; }; done; [ -n "$held" ] && echo "да (pid $held)" || echo "нет"
echo -n "rt_runtime_us:   "; cat /proc/sys/kernel/sched_rt_runtime_us
echo -n "watchdog:        "; cat /proc/sys/kernel/watchdog
echo -n "isolated:        "; cat /sys/devices/system/cpu/isolated
echo -n "nohz_full:       "; cat /sys/devices/system/cpu/nohz_full 2>/dev/null || echo "(нет sysfs-узла)"
echo -n "governor:        "; cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null || echo "(нет cpufreq)"
echo
echo "Движок запускать с: --rt-cpus 0,1"
