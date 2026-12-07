// MIX.G — ABI внешнего нативного модуля плагинов (.so).
//
// Модуль экспортирует две C-функции:
//   uint32_t mixg_plugin_abi(void);                          // версия ABI
//   const KernelDesc* const* mixg_plugins(uint32_t* count);  // массив ядер
//
// Ядра описываются теми же KernelDesc, что и встроенные (с параметрами,
// метрами и динамическими графиками для UI). Движок при старте сканирует
// plugins/*.so и регистрирует их наравне с встроенными.
#pragma once

#include <stdint.h>

// Заголовок самодостаточен для сборки модулей: KernelDesc берётся из движка.
#include "dsp/Kernel.h"

#ifdef __cplusplus
extern "C" {
#endif

// ВАЖНО: поднимать при любом изменении layout KernelDesc/ParamDesc/
// MeterDesc/PlotDesc. Движок отвергает модули с другой версией (dlclose),
// а не читает поля по неверным смещениям. v2: n_plots/plots/plot/capture.
// v3: ParamDesc.desc (подсказка параметра для UI).
// v4: KernelDesc.loadFile/fileInfo (загрузка IR/NAM с control-стороны).
#define MIXG_PLUGIN_ABI_VERSION 4u

typedef uint32_t (*mixg_plugin_abi_fn)(void);
typedef const mixg::KernelDesc* const* (*mixg_plugins_fn)(uint32_t* count);

#ifdef __cplusplus
}
#endif
