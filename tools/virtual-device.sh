#!/bin/sh
# MIX.G — виртуальное ALSA-устройство 4×4 на базе snd-aloop + генератор.
#
# Что получается:
#   - ядро создаёт loopback-пару PCM:
#       hw:Loopback,0,0  — сюда ПИШЕТ генератор (playback)
#       hw:Loopback,1,0  — отсюда ЧИТАЕТ MIX.G   (capture), те же 4 канала
#   - генератор (tools/siggen) шлёт в эти каналы:
#       CH1 синус 440 Гц −6 дБ, CH2 синус 1 кГц −18 дБ,
#       CH3 kick, CH4 snare
#   - MIX.G открывается на hw:Loopback,1,0 (вход) и на реальную карту (выход).
#
# Требуется root — загрузка модуля ядра:
#   sudo modprobe snd-aloop pcm_substreams=2
#
# Использование:
#   sh tools/virtual-device.sh start     # загрузить модуль + запустить генератор
#   sh tools/virtual-device.sh stop      # остановить генератор (модуль оставить)
#   sh tools/virtual-device.sh status    # что видно в ALSA
#
# После start движок на виртуальном входе:
#   MIXG_SESSIONS=/tmp/mixg_s sh run.sh restart \
#       --in hw:Loopback,1,0 --out default --period 128
set -e
cd "$(dirname "$0")/.."

BIN=./build/siggen
LOG=/tmp/siggen.log
PIDF=/tmp/siggen.pid
CARD="Loopback"

build_siggen() {
  if [ ! -x "$BIN" ] || [ tools/siggen.cpp -nt "$BIN" ]; then
    echo "сборка siggen…"
    timeout 120 cmake --build build --target siggen -j2 >/dev/null 2>&1 || \
      g++ -O2 -std=c++17 tools/siggen.cpp -o "$BIN" -lasound
  fi
}

card_present() {
  grep -q "$CARD" /proc/asound/cards 2>/dev/null
}

case "${1:-status}" in
  start)
    build_siggen
    if ! card_present; then
      echo "загружаю snd-aloop (нужен пароль sudo)…"
      sudo modprobe snd-aloop pcm_substreams=2 || {
        echo "не удалось загрузить snd-aloop" >&2; exit 1; }
      sleep 1
    fi
    if [ -f "$PIDF" ] && kill -0 "$(cat "$PIDF")" 2>/dev/null; then
      echo "генератор уже работает (pid $(cat "$PIDF"))"
    else
      setsid nohup "$BIN" -D hw:Loopback,0,0 -c 4 -r 48000 -p 256 \
        > "$LOG" 2>&1 < /dev/null &
      echo $! > "$PIDF"
      sleep 1
      echo "генератор запущен (pid $(cat "$PIDF")) → лог $LOG"
    fi
    echo
    echo "виртуальный вход для MIX.G: hw:Loopback,1,0  (4 канала)"
    echo "запуск движка: MIXG_SESSIONS=/tmp/mixg_s sh run.sh restart \\"
    echo "    --in plughw:Loopback,1,0 --in-ch 4 --out default --period 256"
    ;;
  stop)
    if [ -f "$PIDF" ]; then
      kill "$(cat "$PIDF")" 2>/dev/null || true
      rm -f "$PIDF"
      echo "генератор остановлен"
    else
      echo "генератор не запущен"
    fi
    ;;
  status)
    echo "cards:"; cat /proc/asound/cards 2>/dev/null || true
    echo
    if card_present; then
      echo "Loopback PCM:"; arecord -l 2>/dev/null | grep -A1 "$CARD" || true
    else
      echo "snd-aloop НЕ загружен (нужен: sudo modprobe snd-aloop)"
    fi
    if [ -f "$PIDF" ] && kill -0 "$(cat "$PIDF")" 2>/dev/null; then
      echo "генератор: работает (pid $(cat "$PIDF"))"
    else
      echo "генератор: не запущен"
    fi
    ;;
  *)
    echo "usage: $0 {start|stop|status}" >&2; exit 2;;
esac
