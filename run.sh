#!/bin/sh
# MIX.G — запуск headless-движка в фоне.
#
# Почему скрипт, а не `./build/mixg &` руками: процесс, запущенный прямо из
# терминала, умирает вместе с ним (SIGHUP/SIGTERM группе). Здесь движок
# отвязан от сессии через setsid+nohup, и его переживает закрытие терминала.
#
#   sh run.sh                 # default/default, 8080
#   sh run.sh --in hw:1 --out hw:0 --period 96
#   MIXG_SESSIONS=/tmp/s sh run.sh
#   sh run.sh restart         # перезапустить, если уже запущен
#
# Behringer XR18 (USB 18x18, только S32/48k): через plughw и период >= 256.
# На 128 USB-бусы не успевают: underrun -> recover EBUSY -> цикл reconnect.
#   sh run.sh restart --in plughw:0,0 --out plughw:0,0 \
#                     --in-ch 18 --out-ch 18 --period 256
#
# RT: движок сам привязывает RT-поток к isolcpus из /proc/cmdline (--rt-cpus
# не нужен). На стенде: isolcpus=0,1 → RT на cpu0,1, max_wake ~3-4 мс, 0 xrun.
#
# RT-тюнинг (governor=performance, C-states off, IRQ USB-аудио на RT-ядра,
# rt_runtime=-1, watchdog=0, cpu_dma_latency=0) применяется автоматически
# при запуске: `sudo -n sh tools/rt_tune.sh` (если sudo без пароля) и/или
# самим движком при запуске от root. Отключить: MIXG_NO_RT_TUNE=1 или --no-rt-tune.
#
# Лог: /tmp/mixg.log
set -e
cd "$(dirname "$0")"

# --- RT-тюнинг стенда: автоматически перед запуском движка ---
if [ "${MIXG_NO_RT_TUNE:-0}" != "1" ]; then
  case " $* " in
    *" --no-rt-tune "*) : ;;
    *)
      if [ -f tools/rt_tune.sh ]; then
        if [ "$(id -u)" = "0" ]; then
          sh tools/rt_tune.sh > /tmp/mixg_rt_tune.log 2>&1 && echo "RT-тюнинг применён" || echo "RT-тюнинг: не применился (см. /tmp/mixg_rt_tune.log)" >&2
        elif command -v sudo >/dev/null 2>&1 && sudo -n true 2>/dev/null; then
          sudo -n sh tools/rt_tune.sh > /tmp/mixg_rt_tune.log 2>&1 && echo "RT-тюнинг применён (sudo)" || echo "RT-тюнинг: не применился (см. /tmp/mixg_rt_tune.log)" >&2
        else
          echo "RT-тюнинг: нет прав (запустите: sudo sh tools/rt_tune.sh)" >&2
        fi
      fi
      ;;
  esac
fi

BIN=./build/mixg
LOG=${MIXG_LOG:-/tmp/mixg.log}
PIDF=/tmp/mixg.pid

if [ "$1" = "restart" ]; then
  shift
  if [ -f "$PIDF" ]; then kill "$(cat "$PIDF")" 2>/dev/null || true; fi
  pkill -f "$BIN" 2>/dev/null || true
  sleep 1
fi

if pgrep -f "$BIN" >/dev/null 2>&1; then
  echo "MIX.G уже запущен: $(pgrep -f "$BIN" | tr '\n' ' ')"
  echo "см. $LOG   (перезапуск: sh run.sh restart)"
  exit 0
fi

if [ ! -x "$BIN" ]; then
  echo "нет $BIN — сначала: cmake --build build -j2" >&2
  exit 1
fi

setsid nohup "$BIN" "$@" > "$LOG" 2>&1 < /dev/null &
PID=$!
echo "$PID" > "$PIDF"
sleep 2

if kill -0 "$PID" 2>/dev/null; then
  echo "MIX.G запущен (pid $PID) → http://localhost:8080/"
  echo "лог: $LOG"
else
  echo "MIX.G не поднялся. Хвост лога:" >&2
  tail -n 20 "$LOG" >&2
  exit 1
fi
