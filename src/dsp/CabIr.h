// MIX.G — native-ядро: IR-конвольвер для кабинетов (гитара/бас).
//
// Свёртка сигнала с импульсной характеристикой кабинета через
// ::lsp::dspu::Convolver из lsp-dsp-units (гибрид FFT+direct, zero-latency).
// Импульсы лежат в ~/.config/mixg/ir/ (*.wav/*.flac/*.aif) и выбираются в UI
// слота. Ядро держит ДВА конвольвера (L/R): моно-импульс, стерео-сигнал.
//
// Параметры (индексы фиксированы):
//   mix     — баланс dry/wet (0 = только dry, 1 = только IR)
//   gain    — выходной уровень (dB)
//   preamp  — входной уровень (dB)
//   ir      — индекс импульса в каталоге (0..N-1)
#pragma once

#include "dsp/Kernel.h"

#include <string>
#include <vector>

namespace mixg::dsp {

namespace cabirparam {
constexpr int kMix    = 0;
constexpr int kGain   = 1;
constexpr int kPreamp = 2;
constexpr int kIr     = 3;
constexpr int kNumParams = 4;

// Индексы метро-выходов (read-only): уровень входа/выхода слота в дБ.
constexpr int kMeterIn   = 0;
constexpr int kMeterOut  = 1;
constexpr int kNumMeters = 2;
} // namespace cabirparam

// Максимум импульсов в каталоге, доступных ядру (индекс параметра ir).
constexpr int kIrSlots = 16;

// Каталог импульсов (~/.config/mixg/ir), создаётся при отсутствии.
const char* cabIrDir();

// Список импульсов каталога (имена файлов, отсортированы).
std::vector<std::string> cabIrList();

// Импульс по индексу каталога: полный путь. false — нет такого.
bool cabIrPath(int idx, std::string& path);

// Форма волны импульса для UI: пики (max |x|) по bins бинам канала.
// Возвращает число заполненных bins (0 — нет импульса).
int cabIrWave(int idx, float* peaks, int bins);

// nullptr, если LSP недоступен в сборке.
const KernelDesc* cabIrDesc();

} // namespace mixg::dsp
