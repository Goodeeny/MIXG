// MIX.G — native-ядро: AmpForge (гитарная цепочка, self-contained).
//
// Перенос интерфейса headless-плагина AmpForge (com.ampforge.headless) в
// нативное MIX.G-ядро с тем же контрактом параметров (module-имена и
// диапазоны совпадают с build/plugins/05-chain-headless/schema.json), но БЕЗ
// внешних зависимостей (DPF/NAM-модели/IR-файлы): цепочка полностью
// самодостаточна и работает как insert в любом слоте.
//
// Порядок обработки (как в AmpForge effect chain, по position-полям):
//   input gain → gate → comp → distortion → amp(EQ+presence+drive) →
//   chorus → delay → reverb.
//
// Секции, требующие внешних ресурсов (NAM-нейросеть, cab-IR), в нативном
// ядре представлены упрощённым tone-shaping (cabinet как фильтр), чтобы
// контракт параметров сохранялся, а ядро оставалось RT-safe и переносимым.
//
// Без аллокаций/lock/syscall в process; все буферы — в init.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace ampparam {
// --- Общие ---
constexpr int kInputGain   = 0;    // -24..24 dB

// --- Gate ---
constexpr int kGateOn      = 1;
constexpr int kGateThresh  = 2;    // -80..0 dB
constexpr int kGateRange   = 3;    // 0..80 dB
constexpr int kGateAttack  = 4;    // 0.5..50 ms
constexpr int kGateRelease = 5;    // 10..1000 ms

// --- Compressor ---
constexpr int kCompOn      = 6;
constexpr int kCompThresh  = 7;    // -60..0 dB
constexpr int kCompRatio   = 8;    // 1..20
constexpr int kCompAttack  = 9;    // 0.5..100 ms
constexpr int kCompRelease = 10;   // 10..1000 ms
constexpr int kCompMakeup  = 11;   // 0..24 dB

// --- Distortion ---
constexpr int kDistOn      = 12;
constexpr int kDistDrive   = 13;   // 1..30 ×
constexpr int kDistTone    = 14;   // 0.05..1
constexpr int kDistLevel   = 15;   // -24..12 dB

// --- Amp (tone stack) ---
constexpr int kAmpOn       = 16;
constexpr int kAmpDrive    = 17;   // 0..36 dB
constexpr int kAmpBass     = 18;   // -12..12 dB
constexpr int kAmpMid      = 19;   // -12..12 dB
constexpr int kAmpTreble   = 20;   // -12..12 dB
constexpr int kAmpVolume   = 21;   // -24..12 dB
constexpr int kAmpPresence = 22;   // 0..12 dB

// --- Chorus ---
constexpr int kChorusOn    = 23;
constexpr int kChorusRate  = 24;   // 0.05..5 Hz
constexpr int kChorusDepth = 25;   // 0.5..20 ms
constexpr int kChorusMix   = 26;   // 0..1

// --- Delay ---
constexpr int kDelayOn     = 27;
constexpr int kDelayTime   = 28;   // 10..1500 ms
constexpr int kDelayFb     = 29;   // 0..0.95
constexpr int kDelayMix    = 30;   // 0..1

// --- Reverb ---
constexpr int kReverbOn    = 31;
constexpr int kReverbSize  = 32;   // 0..1
constexpr int kReverbDamp  = 33;   // 0..1
constexpr int kReverbMix   = 34;   // 0..1

constexpr int kNumParams   = 35;

constexpr int kMeterGr = 0;   // компрессор, дБ
} // namespace ampparam

const KernelDesc& ampForgeDesc();

} // namespace mixg::dsp
