// MIX.G — native-ядро: AmpForge (гитарная цепочка, self-contained).
//
// 1:1 с headless-плагином AmpForge (com.ampforge.headless): индексы, имена,
// диапазоны и дефолты параметров совпадают с
// build/plugins/05-chain-headless/schema.json. Реализованы ВСЕ 19 педалей:
//   gate, comp, wah, screamer, distortion, nam, amp, cabinet, eq, deesser,
//   autotune, harmonizer, doubler, chorus, phaser, tremolo, exciter,
//   delay, reverb.
//
// Ключевые свойства:
//   * У каждой педали есть *_on (вкл), *_bypass (обход звука, ручки помнят),
//     *_position (порядок обработки) и свои ручки.
//   * ОБРАБОТКА ИДЁТ ПО *_position (стабильная сортировка): перестановка
//     педалей на доске меняет реальный порядок сигнала.
//   * input_gain — громкость входа; input_level (meter) — индикатор входа
//     (peak с затуханием ~250 мс, как в headless).
//
// Внешние ресурсы (NAM-модель, cab-IR) недоступны → эти секции работают как
// tone-shaping / gain-стадии с сохранением контракта параметров.
// Без аллокаций/lock/syscall в process; все буферы — в init.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace ampparam {
// Точные индексы из AmpForge schema.json (порядок = порядок параметров ядра).
constexpr int kGateOn        = 0;
constexpr int kGatePosition  = 1;
constexpr int kGateThresh    = 2;
constexpr int kGateAttack    = 3;
constexpr int kGateRelease   = 4;
constexpr int kCompOn        = 5;
constexpr int kCompPosition  = 6;
constexpr int kCompThresh    = 7;
constexpr int kCompRatio     = 8;
constexpr int kCompAttack    = 9;
constexpr int kCompRelease   = 10;
constexpr int kCompMakeup    = 11;
constexpr int kWahOn         = 12;
constexpr int kWahPosition   = 13;
constexpr int kWahPedal      = 14;
constexpr int kWahQ          = 15;
constexpr int kScreamOn      = 16;
constexpr int kScreamPosition= 17;
constexpr int kScreamDrive   = 18;
constexpr int kScreamTone    = 19;
constexpr int kScreamLevel   = 20;
constexpr int kAmpPosition   = 21;
constexpr int kAmpDrive      = 22;
constexpr int kAmpBass       = 23;
constexpr int kAmpMid        = 24;
constexpr int kAmpTreble     = 25;
constexpr int kAmpVolume     = 26;
constexpr int kChorusOn      = 27;
constexpr int kChorusPosition= 28;
constexpr int kChorusRate    = 29;
constexpr int kChorusDepth   = 30;
constexpr int kChorusMix     = 31;
constexpr int kPhaserOn      = 32;
constexpr int kPhaserPosition= 33;
constexpr int kPhaserRate    = 34;
constexpr int kPhaserDepth   = 35;
constexpr int kPhaserMix     = 36;
constexpr int kTremoloOn     = 37;
constexpr int kTremoloPosition = 38;
constexpr int kTremoloRate   = 39;
constexpr int kTremoloDepth  = 40;
constexpr int kDelayOn       = 41;
constexpr int kDelayPosition = 42;
constexpr int kDelayTime     = 43;
constexpr int kDelayFb       = 44;
constexpr int kDelayMix      = 45;
constexpr int kReverbOn      = 46;
constexpr int kReverbPosition= 47;
constexpr int kReverbSize    = 48;
constexpr int kReverbDamp    = 49;
constexpr int kReverbMix     = 50;
constexpr int kGateBypass    = 51;
constexpr int kCompBypass    = 52;
constexpr int kWahBypass     = 53;
constexpr int kScreamBypass  = 54;
constexpr int kChorusBypass  = 55;
constexpr int kPhaserBypass  = 56;
constexpr int kTremoloBypass = 57;
constexpr int kDelayBypass   = 58;
constexpr int kReverbBypass  = 59;
constexpr int kDistOn        = 60;
constexpr int kDistPosition  = 61;
constexpr int kDistDrive     = 62;
constexpr int kDistTone      = 63;
constexpr int kDistLevel     = 64;
constexpr int kDistBypass    = 65;
constexpr int kCabOn         = 66;
constexpr int kCabPosition   = 67;
constexpr int kCabMix        = 68;
constexpr int kCabLevel      = 69;
constexpr int kCabBypass     = 70;
constexpr int kGateRange     = 71;
constexpr int kInputGain     = 72;
constexpr int kDelaySync     = 73;
constexpr int kTremoloSync   = 74;
constexpr int kChorusSync    = 75;
constexpr int kTunerOn       = 76;
constexpr int kAmpType       = 77;
constexpr int kNamOn         = 78;
constexpr int kNamPosition   = 79;
constexpr int kNamInputTrim  = 80;
constexpr int kNamOutputLevel= 81;
constexpr int kNamMix        = 82;
constexpr int kNamBypass     = 83;
constexpr int kAmpOn         = 84;
constexpr int kAmpBypass     = 85;
constexpr int kAutoOn        = 86;
constexpr int kAutoPosition  = 87;
constexpr int kAutoKey       = 88;
constexpr int kAutoScale     = 89;
constexpr int kAutoSpeed     = 90;
constexpr int kAutoBypass    = 91;
constexpr int kDeessOn       = 92;
constexpr int kDeessPosition = 93;
constexpr int kDeessFreq     = 94;
constexpr int kDeessThresh   = 95;
constexpr int kDeessReduce   = 96;
constexpr int kDeessBypass   = 97;
constexpr int kEqOn          = 98;
constexpr int kEqPosition    = 99;
constexpr int kEqLowFreq     = 100;
constexpr int kEqLowGain     = 101;
constexpr int kEqMidFreq     = 102;
constexpr int kEqMidGain     = 103;
constexpr int kEqHighFreq    = 104;
constexpr int kEqHighGain    = 105;
constexpr int kEqBypass      = 106;
constexpr int kAmpPresence   = 107;
constexpr int kDoublerOn     = 108;
constexpr int kDoublerPosition = 109;
constexpr int kDoublerDelay  = 110;
constexpr int kDoublerDepth  = 111;
constexpr int kDoublerMix    = 112;
constexpr int kDoublerBypass = 113;
constexpr int kHarmOn        = 114;
constexpr int kHarmPosition  = 115;
constexpr int kHarmInterval  = 116;
constexpr int kHarmMix       = 117;
constexpr int kHarmBypass    = 118;
constexpr int kExciterOn     = 119;
constexpr int kExciterPosition = 120;
constexpr int kExciterFreq   = 121;
constexpr int kExciterAmount = 122;
constexpr int kExciterBypass = 123;
constexpr int kInputLevel    = 124;
constexpr int kCpuLoad       = 125;
constexpr int kTunerFreq     = 126;
constexpr int kBufferSize    = 127;
constexpr int kSampleRate    = 128;

constexpr int kNumParams = 129;

/// Метры: 0 = GR компрессора (дБ), 1 = уровень входа (0..1), 2 = CPU (0..1),
/// 3 = частота тюнера (Гц, 0 = нет сигнала).
constexpr int kMeterGr    = 0;
constexpr int kMeterInput = 1;
constexpr int kMeterCpu   = 2;
constexpr int kMeterTuner = 3;
} // namespace ampparam

const KernelDesc& ampForgeDesc();

} // namespace mixg::dsp
