#!/bin/sh
# Проверка: один клиент-драйвер в PipeWire + наш MIX.G узел.
#
# pw-cat запускается в режиме воспроизведения (playback) с 18 каналами, и
# становится драйвером графа (у него есть hardware clock — Dummy-Driver,
# если нет реальной карты). Этот же клиент подключается к нашему узлу.
#
# Использование:
#   sh tools/pipewire/test_graph.sh            # авто: подключить и посмотреть
#   sh tools/pipewire/test_graph.sh --stop     # убить тестовый драйвер
set -e

if [ "$1" = "--stop" ]; then
    pkill -f "pw-cat.*mixg-test" 2>/dev/null || true
    pkill -x mixg 2>/dev/null || true
    echo "остановлено"
    exit 0
fi

echo "== 1. Запуск MIX.G-узла =="
pkill -x mixg 2>/dev/null || true
sleep 1
./build-pw/mixg --transport pipewire --in-ch 18 --out-ch 18 --period 64 \
    > /tmp/mixg-pw.log 2>&1 &
MIXG_PID=$!
sleep 3

echo "== 2. Запуск драйвера (pw-cat → null sink): 18 каналов =="
# Читает тишину F32P 18ch 48k из /dev/zero и играет → обеспечивает
# реальную «железную» частоту графа, без чего фильтр висит в SUSPENDED.
# -P = playback, -m = latency/qurantum. --target 0 = куда угодно.
head -c 1000000000 /dev/zero > /tmp/mixg-silence.raw
if pw-cat --playback --raw --rate 48000 --channels 18 --format f32 \
         --target 0 < /tmp/mixg-silence.raw > /tmp/pwcat.log 2>&1 &
then
    CAT_PID=$!
    echo "   pw-cat драйвер: PID $CAT_PID"
fi
sleep 3

echo "== 3. Состояние =="
pw-dump 2>/dev/null | python3 -c "
import json,sys
d=json.load(sys.stdin)
for o in d:
    if o.get('type')=='PipeWire:Interface:Node':
        p=o.get('info',{}).get('props',{})
        if p.get('node.name')=='MIX.G':
            print('MIX.G state:', o.get('info',{}).get('state'))
"

echo "== 4. DSP и процесс =="
curl -s localhost:8080/api/status | python3 -c "
import json,sys
d=json.load(sys.stdin)
print('running', d['running'], '| avg_proc', round(d['avg_proc_us'],1), 'us | avg_wake', round(d['avg_wake_us'],1), 'us')
"

echo
echo "Лог: /tmp/mixg-pw.log  |  драйвер: /tmp/pwcat.log"
echo "Остановить: sh tools/pipewire/test_graph.sh --stop"
