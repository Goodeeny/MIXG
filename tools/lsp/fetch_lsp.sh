#!/bin/sh
# Один раз: скачать и собрать lsp-dsp-units (вместе с lsp-dsp-lib,
# lsp-common/lltl/runtime — они подтягиваются автоматически).
set -e
DST="$HOME/.cache/mixg/lsp-dspu"
if [ -d "$DST/.build/target/lsp-dsp-units" ]; then
    echo "lsp-dsp-units уже собран: $DST"
    exit 0
fi
rm -rf "$DST"
git clone --depth 1 https://github.com/lsp-plugins/lsp-dsp-units.git "$DST"
cd "$DST"
make config
make fetch
make -j2
echo "готово: $DST"
