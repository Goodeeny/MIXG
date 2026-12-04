#!/bin/sh
# Связать XR18 ↔ MIX.G в PipeWire.
#
# XR18 в PipeWire — два узла:
#   alsa_input.usb-BEHRINGER_X18_XR18_...multichannel-input   (capture_AUX0..17)
#   alsa_output.usb-BEHRINGER_X18_XR18_...multichannel-output (monitor_AUX0..17)
#
#   capture_AUXn (вых. пород XR18) → MIX.G:in_(n+1)     — вход сигнала
#   MIX.G:out_(n+1) → monitor_AUXn (вх. порт XR18)      — выход на XR18
#
# Запуск:
#   sh tools/pipewire/link_xr18.sh            # связать
#   sh tools/pipewire/link_xr18.sh --unlink   # разорвать
set -e

IN_NODE=$(pw-link -o 2>/dev/null | grep -m1 'multichannel-input:capture_AUX0' | sed 's/:capture_AUX0//')
OUT_NODE=$(pw-link -o 2>/dev/null | grep -m1 'multichannel-output:monitor_AUX0' | sed 's/:monitor_AUX0//')

if [ -z "$IN_NODE" ]; then
    echo "XR18 не виден в PipeWire. Проверьте: pw-cli ls Node | grep -i x18"
    echo "Если устройство есть, но не подключено — systemctl --user restart wireplumber"
    exit 1
fi

echo "XR18 capture : $IN_NODE"
echo "XR18 playback: $OUT_NODE"

if [ "$1" = "--unlink" ]; then
    for i in $(seq 0 17); do
        pw-link -d "$IN_NODE:capture_AUX$i" "MIX.G:in_$((i+1))" 2>/dev/null || true
        pw-link -d "MIX.G:out_$((i+1))" "$OUT_NODE:monitor_AUX$i" 2>/dev/null || true
    done
    echo "разорвано"
    exit 0
fi

ok=0; fail=0
for i in $(seq 0 17); do
    c=$((i+1))
    if pw-link "$IN_NODE:capture_AUX$i" "MIX.G:in_$c" 2>/dev/null; then
        ok=$((ok+1))
    else
        fail=$((fail+1))
    fi
    if pw-link "MIX.G:out_$c" "$OUT_NODE:monitor_AUX$i" 2>/dev/null; then
        ok=$((ok+1))
    else
        fail=$((fail+1))
    fi
done
echo "линков: ok=$ok  fail=$fail"
