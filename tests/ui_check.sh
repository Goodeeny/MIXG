#!/bin/sh
# MIX.G — проверка, что UI-модули парсятся.
#
# Зачем: пустая страница с «нет связи» внешне НЕ ОТЛИЧАЕТСЯ от упавшего
# сервера, а причина — синтаксическая ошибка в одном .js (так и случилось:
# комментарий потерял '/*', и edit-screen.js не загрузился).
#
# Проверяем headless-браузером: он ловит ошибки, которые python-баланс
# скобок не видит (незакрытый комментарий скобки не нарушает).
set -e
ROOT=$(dirname "$0")/..
UI="$ROOT/web/ui"

CHROME=""
for c in chromium chromium-browser google-chrome; do
  if command -v "$c" >/dev/null 2>&1; then CHROME="$c"; break; fi
done
if [ -z "$CHROME" ]; then
  echo "ui_check: браузер не найден — пропускаю"; exit 0
fi

PORT=${MIXG_TEST_PORT:-8765}
python3 -m http.server "$PORT" --directory "$UI" >/dev/null 2>&1 &
SRV=$!
trap 'kill $SRV 2>/dev/null' EXIT
sleep 1

fail=0
# Каждый запуск браузера ограничен по времени: зависший headless-процесс
# крутит CPU и блокирует систему (так и случилось: ui_check «повесил» машину).
# TMO сек. — потолок на одну браузерную команду.
TMO=${MIXG_UI_TMO:-20}
run_chrome() {
  # run_chrome <budget_ms> <url> — с жёстким таймаутом.
  timeout "$TMO" "$CHROME" --headless=new --disable-gpu --no-sandbox \
    --disable-dev-shm-usage --no-first-run --no-default-browser-check \
    --virtual-time-budget="$1" --dump-dom "$2" 2>/dev/null || true
}
for f in "$UI"/*.js; do
  name=$(basename "$f")
  # Ошибку парсинга ES-модуля видно только через import (а не как текст).
  probe=$(mktemp --suffix=.html)
  printf '<script type="module">import "./%s";</script>' "$name" > "$probe"
  cp "$probe" "$UI/__probe.html"
  out=$(run_chrome 2500 "http://127.0.0.1:$PORT/__probe.html")
  rm -f "$probe" "$UI/__probe.html"
  if printf '%s' "$out" | grep -q "Uncaught"; then
    echo "FAIL: $name не парсится"
    fail=1
  fi
done

if [ "$fail" -eq 0 ]; then echo "UI: все модули парсятся"; fi

# Модальные диалоги должны РЕАЛЬНО создаваться: забытый appendChild давал
# пустой тёмный экран при парсящемся модуле (так и случилось с запуском).
if [ -f "$ROOT/tests/ui_dialog_check.html" ]; then
  cp "$ROOT/tests/ui_dialog_check.html" "$UI/__dlg.html"
  dlg=$(run_chrome 6000 "http://127.0.0.1:$PORT/__dlg.html")
  rm -f "$UI/__dlg.html"
  if ! printf '%s' "$dlg" | grep -q 'dialog=1 selects=3 startBtn=1 picker=2'; then
    echo "FAIL: диалоги не создаются — пустой экран вместо окна"
    printf '%s\n' "$dlg" | grep -o 'id="res"[^<]*' | head -1
    fail=1
  fi
  # Окно сабгрупп — отдельная проверка: оно должно создаваться и строить строки.
  if ! printf '%s' "$dlg" | grep -q 'sgDialog=1 sgChips=2 sgAdd=1'; then
    echo "FAIL: окно сабгрупп не создаётся"
    printf '%s\n' "$dlg" | grep -o 'id="res"[^<]*' | head -1
    fail=1
  fi
fi

if [ "$fail" -eq 0 ]; then echo "UI: диалоги создаются"; fi
exit $fail
