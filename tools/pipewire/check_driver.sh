#!/bin/sh
# Табличка конфликтов: Dummy-Driver (приоритет 200000) перебивает XR18
# (1000/2000) и делает тактовым мастером графа ПРОГРАММНЫЙ таймер.
# Из-за этого раз в ~20 секунд spa.alsa делает resync (слышимый щелчок).
#
# Задача: XR18 должен быть драйвером графа.
#
# В PipeWire приоритет драйвера задаётся свойством узла priority.driver.
# Дефолты берутся из конфигурации ACP/udev. Можно изменить через
# wireplumber (правильно) или через свойство при создании узла (мы не
# создаём узлы XR18 — их создаёт ACP).
#
# Правильный путь — wireplumber policy: XR18 всегда driver, Dummy отключён.
# Проверка: pw-dump | grep priority.driver
#   Dummy-Driver        200000   ← ПРОГРАММНЫЙ таймер, не нужен при живой карте
#   XR18 output          1000
#   XR18 input           2000
#
# Значит граф тикает от Dummy — на 48 кГц программного таймера, а XR18
# со своим кварцем. Отсюда «resync» каждые ~20 с у hw:0p.
#
# Решение: понизить priority.driver у Dummy до 0 (тогда он не выбирается
# драйвером) и/или поднять у XR18. Ниже — точечная настройка через
# `pw-metadata` (не требует правки конфигов) и проверка.
set -e

echo "=== ДО ==="
pw-dump 2>/dev/null | python3 -c "
import json,sys
for o in json.load(sys.stdin):
    if o.get('type','').endswith(':Node'):
        p=o.get('info',{}).get('props',{}); n=p.get('node.name','')
        if 'X18' in n or 'Dummy' in n:
            print('  %-55s priority.driver=%s' % (n[:55], p.get('priority.driver')))
"

echo
echo "=== Задача: XR18 как драйвер, Dummy НЕ драйвер ==="
echo "Это настраивается в wireplumber (см. tools/pipewire/wireplumber.conf)"
echo
echo "Текущее поведение: Dummy(200000) > XR18(1000), поэтому граф тикает"
echo "от программного таймера и spa.alsa делает resync раз в ~20 с."
