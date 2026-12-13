// MIX.G — бинарный кадр метрок для транспорта UI (SSE/бинарный).
//
// Фикс-раскладка, little-endian, «1 кадр ≈ 1 пакет» (устойчиво к потере/фраг-
// ментации на Wi-Fi). Кадр самодостаточен (seq + секции), потеря кадра не
// ломает состояние — UI берёт последний полученный.
//
// Схема (все целые little-endian):
//   u8   ver = 1
//   u8   sections
//   u32  seq
//   u8   flags            // bit0: в кадре есть спектр-секция (kind=5)
//   -- секция метрик (повторяется sections раз):
//   u8   kind             // 0=strip, 1=bus, 2=aux, 3=fx, 4=master
//   u16  count
//   -- записи (count раз):
//   u16  id
//   i16  dbL              // дБ ×100 (clamp -12000..+600)
//   i16  dbR
//   u8   rflags           // bit0 clip, bit1 tpClip
//   -- если kind=4 (master) count==1, после записи ещё:
//   i16  truePeakDb, i16 kmeterDb, i16 lufsM, i16 lufsS, i16 lufsI
//   -- если в flags bit0 установлен, в конце кадра спектр-секция:
//   u8   kind = 5, u16 bins, bins × u8 (dB, офсет +120 -> 0..126)
#pragma once

#include "plan/Plan.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace mixg {

constexpr uint8_t kMeterFrameVersion = 1;

enum MeterKind : uint8_t {
    kMeterStrip = 0, kMeterBus = 1, kMeterAux = 2, kMeterFx = 3, kMeterMaster = 4,
    kMeterSpectrum = 5,
};

enum MeterRecordFlags : uint8_t {
    kFlagClip   = 1u << 0,
    kFlagTpClip = 1u << 1,
};

namespace detail_mf {
inline int16_t dbToI16(float db) {
    if (!std::isfinite(db)) db = -120.0f;
    float v = db * 100.0f;
    if (v < -12000.0f) v = -12000.0f;
    if (v > 600.0f) v = 600.0f;
    return static_cast<int16_t>(std::lround(v));
}
inline void put8(std::vector<uint8_t>& b, uint8_t v)  { b.push_back(v); }
inline void put16(std::vector<uint8_t>& b, uint16_t v) { b.push_back(v & 0xFF); b.push_back((v >> 8) & 0xFF); }
inline void put32(std::vector<uint8_t>& b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back((v >> (8 * i)) & 0xFF);
}
// запись: id, dbL, dbR, flags
inline void putRecord(std::vector<uint8_t>& b, uint16_t id, float dbl, float dbr, uint8_t rflags) {
    put16(b, id); put16(b, static_cast<uint16_t>(dbToI16(dbl))); put16(b, static_cast<uint16_t>(dbToI16(dbr)));
    put8(b, rflags);
}
} // namespace detail_mf

// Собрать кадр метрок из плана (control-поток, не RT). Если spectrum!=nullptr
// и spectrumBins>0 — добавить спектр-секцию (uint8 dB, офсет +120).
inline std::vector<uint8_t> buildMeterFrame(const Plan* p, uint32_t seq,
                                            const float* spectrum = nullptr,
                                            int spectrumBins = 0)
{
    using namespace detail_mf;
    std::vector<uint8_t> b;
    b.reserve(1024);

    // Посчитаем секции заранее (для заголовка).
    const bool hasSpectrum = (spectrum && spectrumBins > 0);
    uint8_t sections = 0;
    if (p) {
        if (p->strips.size() > 0) ++sections;
        if (p->buses.size()  > 0) ++sections;
        if (p->auxes.size()  > 0) ++sections;
        if (p->fx.size()     > 0) ++sections;
        ++sections;  // master всегда
    }
    put8(b, kMeterFrameVersion);
    put8(b, sections);
    put32(b, seq);
    put8(b, hasSpectrum ? 0x01u : 0x00u);

    if (!p) return b;

    auto emitSection = [&](uint8_t kind, int count, auto&& each) {
        if (count <= 0) return;
        put8(b, kind);
        put16(b, static_cast<uint16_t>(count));
        for (int i = 0; i < count; ++i) each(i);
    };

    // Каналы: раздельные L/R (для стерео-канала два метра).
    emitSection(kMeterStrip, static_cast<int>(p->strips.size()), [&](int i) {
        const auto& s = p->strips[i];
        const uint8_t fl = (s.clip.load(std::memory_order_relaxed) != 0) ? kFlagClip : 0;
        putRecord(b, static_cast<uint16_t>(i),
                  s.meterPeakL.load(std::memory_order_relaxed),
                  s.meterPeakR.load(std::memory_order_relaxed), fl);
    });
    emitSection(kMeterBus, static_cast<int>(p->buses.size()), [&](int i) {
        const auto& s = p->buses[i];
        const uint8_t fl = (s.clip.load(std::memory_order_relaxed) != 0) ? kFlagClip : 0;
        putRecord(b, static_cast<uint16_t>(i),
                  s.meterPeakL.load(std::memory_order_relaxed),
                  s.meterPeakR.load(std::memory_order_relaxed), fl);
    });
    emitSection(kMeterAux, static_cast<int>(p->auxes.size()), [&](int i) {
        const auto& s = p->auxes[i];
        const uint8_t fl = (s.clip.load(std::memory_order_relaxed) != 0) ? kFlagClip : 0;
        putRecord(b, static_cast<uint16_t>(i),
                  s.meterPeakL.load(std::memory_order_relaxed),
                  s.meterPeakR.load(std::memory_order_relaxed), fl);
    });
    emitSection(kMeterFx, static_cast<int>(p->fx.size()), [&](int i) {
        const auto& s = p->fx[i];
        const uint8_t fl = (s.clip.load(std::memory_order_relaxed) != 0) ? kFlagClip : 0;
        putRecord(b, static_cast<uint16_t>(i),
                  s.meterPeakL.load(std::memory_order_relaxed),
                  s.meterPeakR.load(std::memory_order_relaxed), fl);
    });

    // Мастер: 1 запись + доп. метрики (TP/K/LUFS).
    {
        const auto& m = p->master;
        put8(b, kMeterMaster);
        put16(b, 1);
        uint8_t fl = 0;
        if (m.masterClip.load(std::memory_order_relaxed) != 0)   fl |= kFlagClip;
        if (m.masterTpClip.load(std::memory_order_relaxed) != 0) fl |= kFlagTpClip;
        putRecord(b, 0,
                  m.masterPeakL.load(std::memory_order_relaxed),
                  m.masterPeakR.load(std::memory_order_relaxed), fl);
        put16(b, static_cast<uint16_t>(dbToI16(m.masterTruePeakDb.load(std::memory_order_relaxed))));
        put16(b, static_cast<uint16_t>(dbToI16(m.masterKmeterDb.load(std::memory_order_relaxed))));
        put16(b, static_cast<uint16_t>(dbToI16(m.lufsMomentary.load(std::memory_order_relaxed))));
        put16(b, static_cast<uint16_t>(dbToI16(m.lufsShort.load(std::memory_order_relaxed))));
        put16(b, static_cast<uint16_t>(dbToI16(m.lufsIntegrated.load(std::memory_order_relaxed))));
    }

    // Спектр: uint8 dB, офсет +120 (0 = -120 дБ, 126 = +6 дБ).
    if (hasSpectrum) {
        put8(b, kMeterSpectrum);
        put16(b, static_cast<uint16_t>(spectrumBins));
        for (int i = 0; i < spectrumBins; ++i) {
            float db = spectrum[i];
            if (!std::isfinite(db)) db = -120.0f;
            long v = std::lround(db + 120.0f);
            if (v < 0) v = 0;
            if (v > 126) v = 126;
            b.push_back(static_cast<uint8_t>(v));
        }
    }
    return b;
}

} // namespace mixg
