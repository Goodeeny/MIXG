// MIX.G — мост к lsp-dsp-units (реализация).
//
// Включается только при MIXG_HAVE_LSP_DSP. Без флага available() = false,
// Peq8::init() возвращает false, и EQ8 откатывается на свои биквады.
#include "dsp/LspDsp.h"

#ifdef MIXG_HAVE_LSP_DSP

#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/dynamics/Compressor.h>
#include <lsp-plug.in/dsp-units/filters/DynamicFilters.h>
#include <lsp-plug.in/dsp-units/filters/Equalizer.h>
#include <lsp-plug.in/dsp-units/filters/common.h>
#include <lsp-plug.in/dsp-units/util/Sidechain.h>

#include "core/Types.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <new>

namespace mixg::dsp::lsp {

namespace {

// LSP говорит в терминах FLT_BT_RLC_*; наш тип полосы — enum BandType
// (peak/shelf/HP/LP/notch/allpass). Отображение — как в EQ8.
// lspType < 0 — полоса выключена (FLT_NONE, не накапливает каскад).
uint32_t mapType(int t) {
    if (t < 0) return ::lsp::dspu::FLT_NONE;
    switch (t) {
        case 0: return ::lsp::dspu::FLT_BT_RLC_BELL;
        case 1: return ::lsp::dspu::FLT_BT_RLC_LOSHELF;
        case 2: return ::lsp::dspu::FLT_BT_RLC_HISHELF;
        case 3: return ::lsp::dspu::FLT_BT_BWC_HIPASS;
        case 4: return ::lsp::dspu::FLT_BT_BWC_LOPASS;
        case 5: return ::lsp::dspu::FLT_BT_RLC_NOTCH;
        default: return ::lsp::dspu::FLT_BT_RLC_ALLPASS;
    }
}

bool g_inited = false;
void ensureInit() {
    if (!g_inited) {
        ::lsp::dsp::init();
        g_inited = true;
    }
}

} // namespace

bool available() { return true; }

int dynLspType(int dynType) {
    // Соответствие kDBell…kDNotch (EQ8.h) и типов LSP.
    switch (dynType) {
        case 1: return ::lsp::dspu::FLT_BT_RLC_LOSHELF;
        case 2: return ::lsp::dspu::FLT_BT_RLC_HISHELF;
        case 3: return ::lsp::dspu::FLT_BT_BWC_HIPASS;
        case 4: return ::lsp::dspu::FLT_BT_BWC_LOPASS;
        case 5: return ::lsp::dspu::FLT_BT_RLC_NOTCH;
        default: return ::lsp::dspu::FLT_BT_RLC_BELL;
    }
}

Peq8::~Peq8() { destroy(); }

namespace {

// Ступень крутизны cut-фильтра (HP/LP) для LSP:
// у BWC-кат-типов LSP пруденциально отправляет в каскад 2·nSlope стадий,
// а fGain у них обнуляет (adjust_gain() = false в para_equalizer.cpp).
// Значит, ГК того, что при 12 dB/oct надо передавать 1.
// Наша полоса HP/LP + gain — простецкая модель: gain — это крутизна,
// 0 → 12 dB/oct (1), |gain| = 24 → 24 dB/oct (4).
int slopeForCut(float gainDb) {
    const float a = std::min(24.0f, std::fabs(gainDb));
    const int   s = 1 + static_cast<int>(a / 24.0f * 3.0f + 0.5f);
    return s < 1 ? 1 : (s > 4 ? 4 : s);
}

// Один эквалайзер. Раньше здесь был кроссфейд на двух — но он менял
// указатели на каждой смене параметра, и состояние фильтра терялось
// (звук «дышал»/скрипел). LSP сохраняет z-состояние сам, пока структура
// каскадов не меняется (nSlope/тип), — этого достаточно для движения ручек.
struct PeqImpl {
    // ДВА Equalizer'а — по одному на канал.
    //
    // Критично: z-состояние фильтров хранится ВНУТРИ Equalizer. Один
    // экземпляр на оба канала = второй вызов продолжает фильтр с чужого
    // состояния: L и R перемешиваются, появляется нелинейность ~-33 дБ
    // (слышный хрип при любом ненулевом gain).
    ::lsp::dspu::Equalizer* eqL = nullptr;
    ::lsp::dspu::Equalizer* eqR = nullptr;

    ::lsp::dspu::filter_params_t pending[8];
    bool  dirty[8]{};
    bool  dirtyAny = false;
};

} // namespace

bool Peq8::init(int sampleRate) {
    destroy();
    ensureInit();

    auto* im = new (std::nothrow) PeqImpl();
    if (!im) return false;

    auto makeEq = [&](::lsp::dspu::Equalizer*& out) -> bool {
        auto* eq = new (std::nothrow) ::lsp::dspu::Equalizer();
        if (!eq) return false;
        if (!eq->init(8, 12, nullptr)) { eq->destroy(); delete eq; return false; }
        eq->set_mode(::lsp::dspu::EQM_IIR);
        eq->set_sample_rate(static_cast<size_t>(sampleRate > 0 ? sampleRate : 48000));
        out = eq;
        return true;
    };

    if (!makeEq(im->eqL) || !makeEq(im->eqR)) {
        if (im->eqL) { im->eqL->destroy(); delete im->eqL; }
        if (im->eqR) { im->eqR->destroy(); delete im->eqR; }
        delete im;
        return false;
    }

    impl_  = im;
    ready_ = true;
    return true;
}

void Peq8::setBand(int index, int lspType, float freq, float gainDb, float q) {
    if (!ready_ || index < 0 || index >= 8) return;
    auto* im = static_cast<PeqImpl*>(impl_);

    ::lsp::dspu::filter_params_t fp{};
    fp.nType    = mapType(lspType);
    // nSlope — число каскадов, НЕ наклон в дБ/окт. 0 = BYPASS
    // (Filter::rebuild при nSlope == 0 не создаёт каскадов).
    //
    // Для cut-фильтров (HP/LP) величина сдвига задаётся именно количеством
    // каскадов (fGain LSP игнорирует — см. slopeForCut() и decode_filter() в
    // para_equalizer.cpp: у BWC_BT cut порядок РАВЕН 2·nSlope).
    // Поэтому на 12 dB/oct (дефолт при ord=0) — nSlope = 1, а +6 dB крутизны
    // на весь диапазон — это +1..+4 каскада (12…24 dB/oct), а не то, что
    // пользователь называет «усилением».
    const bool isCut = (lspType == 3 || lspType == 4);
    fp.nSlope   = isCut ? slopeForCut(gainDb) : 1;
    fp.fFreq    = freq;
    // fFreq2 = fFreq — как в самом плагине LSP (para_equalizer.cpp:
    // fp->fFreq2 = fp->fFreq). Ноль здесь ломает расчёт BELL: фильтр
    // получает неверные коэффициенты и даёт нелинейность ~-33 дБ (слышный
    // хрип при любом ненулевом gain), вместо -122 дБ у LSP.
    fp.fFreq2   = freq;
    // ВНИМАНИЕ: у LSP fGain — ЛИНЕЙНЫЙ множитель, не дБ
    // (Filter.cpp: sqrtf(fGain), 1/fGain, A = fGain в RLC/BT-формулах).
    fp.fGain    = std::pow(10.0f, gainDb * 0.05f);
    fp.fQuality = q;

    // Только копим параметры — каскады перестроятся в applyPending(),
    // когда эквалайзер пришёл целиком (все 8 полос). Иначе первый же
    // setBand запустил бы fade с недостроенной старой половиной.
    im->pending[index] = fp;
    im->dirty[index]   = true;
    im->dirtyAny       = true;
}

void Peq8::applyPending() {
    if (!ready_) return;
    auto* im = static_cast<PeqImpl*>(impl_);
    if (!im->dirtyAny) return;

    for (int b = 0; b < 8; ++b) {
        if (!im->dirty[b]) continue;
        im->eqL->set_params(static_cast<size_t>(b), &im->pending[b]);
        im->eqR->set_params(static_cast<size_t>(b), &im->pending[b]);
        im->dirty[b] = false;
    }
    im->dirtyAny = false;
}

bool Peq8::fading() const { return false; }

void Peq8::process(float* L, float* R, int frames) {
    if (!ready_ || frames <= 0) return;
    auto* im = static_cast<PeqImpl*>(impl_);
    const size_t count = static_cast<size_t>(frames);
    // Каждый канал — своим экземпляром: состояние фильтра не общее.
    im->eqL->process(L, L, count);
    im->eqR->process(R, R, count);
}

// Моно: один экземпляр (eqL). Буфер один — и второй проход не нужен.
// Это ровно вдвое дешевле стерео и не может дать расхождения L/R.
void Peq8::processMono(float* buf, int frames) {
    if (!ready_ || frames <= 0) return;
    auto* im = static_cast<PeqImpl*>(impl_);
    im->eqL->process(buf, buf, static_cast<size_t>(frames));
}

void Peq8::reset() {
    if (!ready_) return;
    auto* im = static_cast<PeqImpl*>(impl_);
    im->eqL->reset();
    im->eqR->reset();
}

void Peq8::destroy() {
    if (!impl_) return;
    auto* im = static_cast<PeqImpl*>(impl_);
    if (im->eqL) { im->eqL->destroy(); delete im->eqL; }
    if (im->eqR) { im->eqR->destroy(); delete im->eqR; }
    delete im;
    impl_  = nullptr;
    ready_ = false;
}

// ==========================================================================
// DynBand — динамическая полоса
// ==========================================================================
//
// Ловушки LSP, пойманные при сборке (все давали тихие ошибки):
//   * knee у Compressor — ОТНОШЕНИЕ 0..1, не дБ. knee=0 → деление на ноль
//     в update_settings() → start/end = inf → gain = NaN с первого блока.
//   * set_threshold(a, r): r — relative-порог (0..1], а НЕ в дБ.
//   * fGain у filter_params_t — линейный (как в Peq8).
//   * Sidechain ждёт уже модуль по амплитуде внутри (для 1 канала — abs2);
//     при загрузке 0.0 на входе env=0 → log(0)=-inf, поэтому вход
//     ключа и полосы надо пассивировать от ровного нуля (добавим
//     шум ниже −120 дБ — это делает SCF_CLEAR в preprocess).

namespace {

struct DynBandImpl {
    ::lsp::dspu::Sidechain      sc;      // детектор по Л/П каналам полосы
    ::lsp::dspu::Sidechain      scMono;  // детектор по моноключу (сайдчейн)
    ::lsp::dspu::Compressor     cmp;
    // ДВА экземпляра фильтра — по одному на канал.
    // DynamicFilters хранит состояние каскадов внутри себя; один на оба
    // канала = второй вызов продолжает с состояния первого, каналы
    // перемешиваются и появляется слышимый хрип (на низах особенно:
    // там энергия полосы больше и искажение заметнее).
    ::lsp::dspu::DynamicFilters dynL;
    ::lsp::dspu::DynamicFilters dynR;

    float*  keyBuf  = nullptr;   // моно-ключ для компрессора
    float*  gainBuf = nullptr;   // VCA (линейный)
    float*  envBuf  = nullptr;   // огибающая (для отладки/метров)
    float*  scTmp   = nullptr;   // буфер Sidechain (совмещение с keyBuf не нужно)
    int     maxFrames = 0;
    float   lastGrDb = 0.0f;   // ТОЛЬКО метр (последний GR)
    float   rangeDb  = 18.0f;  // потолок подавления (из setDynamics)
    float   staticGain = 1.0f;   // fGain полосы (линейный): 1 = без статического усиления

    ::lsp::dspu::filter_params_t params{};
};

float dbToLin(float db) { return db <= -100.0f ? 0.0f : std::pow(10.0f, db * 0.05f); }

} // namespace

DynBand::~DynBand() { destroy(); }

bool DynBand::init(int sampleRate, int maxFrames, uint32_t lspType) {
    destroy();
    ensureInit();
    if (maxFrames <= 0) return false;

    auto* impl = new (std::nothrow) DynBandImpl();
    if (!impl) return false;

    const size_t n = static_cast<size_t>(maxFrames);
    impl->maxFrames = maxFrames;
    impl->keyBuf  = static_cast<float*>(std::malloc(sizeof(float) * n));
    impl->gainBuf = static_cast<float*>(std::malloc(sizeof(float) * n));
    impl->envBuf  = static_cast<float*>(std::malloc(sizeof(float) * n));
    impl->scTmp   = static_cast<float*>(std::malloc(sizeof(float) * n));
    if (!impl->keyBuf || !impl->gainBuf || !impl->envBuf || !impl->scTmp) {
        std::free(impl->keyBuf); std::free(impl->gainBuf);
        std::free(impl->envBuf); std::free(impl->scTmp);
        delete impl;
        return false;
    }

    const int sr = sampleRate > 0 ? sampleRate : 48000;

    // Sidechain: 2 канала (L/R), детектор по максимуму модулей.
    impl->sc.init(2, 10.0f);
    impl->sc.set_sample_rate(static_cast<size_t>(sr));
    impl->sc.set_stereo_mode(::lsp::dspu::SCSM_STEREO);
    impl->sc.set_source(::lsp::dspu::SCS_AMAX);
    impl->sc.set_mode(::lsp::dspu::SCM_PEAK);
    impl->sc.set_reactivity(0.0f);

    // Второй детектор — для моноключа: Sidechain с nChannels==2 не принимает
    // один буфер (читает in[1] для AMAX/SIDE), поэтому под ключ отдельный
    // экземпляр на 1 канал.
    impl->scMono.init(1, 10.0f);
    impl->scMono.set_sample_rate(static_cast<size_t>(sr));
    impl->scMono.set_mode(::lsp::dspu::SCM_PEAK);
    impl->scMono.set_reactivity(0.0f);

    impl->cmp.set_sample_rate(static_cast<size_t>(sr));
    impl->cmp.set_mode(::lsp::dspu::CM_DOWNWARD);
    impl->cmp.set_knee(1.0f);                 // knee — отношение, не дБ

    if (impl->dynL.init(1) != ::lsp::STATUS_OK || impl->dynR.init(1) != ::lsp::STATUS_OK) {
        std::free(impl->keyBuf); std::free(impl->gainBuf);
        std::free(impl->envBuf); std::free(impl->scTmp);
        delete impl;
        return false;
    }
    impl->dynL.set_sample_rate(static_cast<size_t>(sr));
    impl->dynR.set_sample_rate(static_cast<size_t>(sr));

    impl->params = ::lsp::dspu::filter_params_t{};
    impl->params.nType    = lspType;
    // nSlope — число каскадов (НЕ наклон в дБ/окт). 0 = bypass:
    // DynamicFilters::process копирует вход при nSlope == 0.
    impl->params.nSlope   = 1;
    impl->params.fFreq    = 1000.0f;
    impl->params.fFreq2   = 1000.0f;
    impl->params.fGain    = 1.0f;
    impl->params.fQuality = 0.7f;
    impl->dynL.set_params(0, &impl->params);
    impl->dynL.set_filter_active(0, true);
    impl->dynR.set_params(0, &impl->params);
    impl->dynR.set_filter_active(0, true);

    impl_ = impl;
    ready_ = true;
    return true;
}

void DynBand::setBand(float freq, float gainDb, float q) {
    if (!ready_) return;
    auto* impl = static_cast<DynBandImpl*>(impl_);
    impl->params.fFreq    = freq;
    impl->params.fFreq2   = freq;    // как в LSP-плагине, не 0
    impl->params.fGain    = dbToLin(gainDb);   // ЛИНЕЙНЫЙ
    impl->params.fQuality = q < 0.05f ? 0.05f : q;
    impl->dynL.set_params(0, &impl->params);
    impl->dynL.set_filter_active(0, true);
    impl->dynR.set_params(0, &impl->params);
    impl->dynR.set_filter_active(0, true);
    impl->staticGain = impl->params.fGain;
}

void DynBand::setType(uint32_t lspType) {
    if (!ready_) return;
    auto* impl = static_cast<DynBandImpl*>(impl_);
    if (impl->params.nType == lspType) return;
    impl->params.nType = lspType;
    impl->dynL.set_params(0, &impl->params);
    impl->dynL.set_filter_active(0, true);
    impl->dynR.set_params(0, &impl->params);
    impl->dynR.set_filter_active(0, true);
}

void DynBand::setDynamics(float thresholdDb, float ratio, float attackMs,
                          float releaseMs, float kneeDb, float rangeDb, float holdMs) {
    if (!ready_) return;
    auto* impl = static_cast<DynBandImpl*>(impl_);

    const float thr = dbToLin(thresholdDb);
    // release-порог — ОТНОШЕНИЕ к порогу (гистерезис закрытия).
    // 1.0 = закрытие по тому же уровню (без дополнительного гистерезиса).
    impl->cmp.set_threshold(thr, 1.0f);
    impl->cmp.set_timings(attackMs < 0.1f ? 0.1f : attackMs,
                          releaseMs < 1.0f ? 1.0f : releaseMs);
    impl->cmp.set_ratio(ratio < 1.0f ? 1.0f : ratio);
    impl->cmp.set_hold(holdMs < 0.0f ? 0.0f : holdMs);

    // knee: 0 дБ → 1.0 (без излома), >0 → сужаем переход.
    // Формула LSP: start = thr*knee, end = thr/knee. Чем ближе к 1, тем уже.
    float k = 1.0f;
    if (kneeDb > 0.01f) {
        // knee в дБ → ширина переходной зоны по логарифму.
        const float hw = kneeDb * 0.5f / 20.0f * 0.6931472f;   // в ln-единицах
        k = std::exp(-hw);
        if (k < 0.05f) k = 0.05f;
        if (k > 1.0f) k = 1.0f;
    }
    impl->cmp.set_knee(k);
    impl->cmp.update_settings();

    // range — потолок подавления. Храним отдельно от lastGrDb: раньше
    // записывали в same поле, и после первого блока потолок начинал "плавать"
    // (туда же писался реальный GR) — регулировка становилась непредсказуемой.
    impl->rangeDb  = std::fabs(rangeDb);
    impl->lastGrDb = 0.0f;
}

void DynBand::process(float* L, float* R, int frames, const float* key) {
    if (!ready_ || frames <= 0) return;
    auto* impl = static_cast<DynBandImpl*>(impl_);
    const int n = frames > impl->maxFrames ? impl->maxFrames : frames;

    // Детектор: полоса сама (стерео) или внешний ключ (моно → в оба канала).
    float* gainBuf = impl->gainBuf;
    if (key) {
        for (int i = 0; i < n; ++i) impl->keyBuf[i] = key[i];
        const float* in[1] = { impl->keyBuf };
        impl->scMono.process(impl->scTmp, in, static_cast<size_t>(n));
        impl->cmp.process(gainBuf, impl->envBuf, impl->scTmp, static_cast<size_t>(n));
    } else {
        const float* in[2] = { L, R };
        impl->sc.process(impl->scTmp, in, static_cast<size_t>(n));
        impl->cmp.process(gainBuf, impl->envBuf, impl->scTmp, static_cast<size_t>(n));
    }

    // Потолок подавления (range): gain не ниже 10^(-range/20),
    // и итоговое усиление полосы = staticGain * VCA.
    // DynamicFilters ждёт АБСОЛЮТНОЕ усиление полосы (fg = exp(ln(gain)/slope)),
    // а не поправку относительно статического — поэтому умножаем.
    const float g0 = impl->staticGain;
    const float floorGain = dbToLin(-impl->rangeDb) * g0;
    float minG = 1.0f;
    for (int i = 0; i < n; ++i) {
        float g = g0 * gainBuf[i];
        if (g < floorGain) g = floorGain;
        // Исправляем вырожденные значения (log(0) внутри LSP).
        if (!(g > 1e-6f)) g = 1e-6f;
        const float rel = g / g0;       // VCA относительно статики
        if (rel < minG) minG = rel;
        gainBuf[i] = g;
    }

    // Фильтр с переменным усилением: out = in + band(in)*(g - 1).
    // DynamicFilters уже умеет: gain=1 — тождество, gain=g — полоса масштабируется.
#ifdef DYNDBG
    { static int c=0; if(c++<3) { std::fprintf(stderr, "gainBuf[0]=%f g0=%f range=%f\n", gainBuf[0], g0, impl->rangeDb); } }
#endif
    impl->dynL.process(0, L, L, gainBuf, static_cast<size_t>(n));
    impl->dynR.process(0, R, R, gainBuf, static_cast<size_t>(n));

    // GR-метр: подавление относительно статического усиления полосы.
    impl->lastGrDb = minG > 1e-9f ? 20.0f * std::log10(minG) : -120.0f;
}

float DynBand::grDb() const {
    if (!ready_) return 0.0f;
    return static_cast<const DynBandImpl*>(impl_)->lastGrDb;
}

void DynBand::reset() {
    if (!ready_) return;
    auto* impl = static_cast<DynBandImpl*>(impl_);
    impl->dynL.reset();
    impl->dynR.reset();
}

void DynBand::destroy() {
    if (!impl_) return;
    auto* impl = static_cast<DynBandImpl*>(impl_);
    std::free(impl->keyBuf);
    std::free(impl->gainBuf);
    std::free(impl->envBuf);
    std::free(impl->scTmp);
    impl->dynL.destroy();
    impl->dynR.destroy();
    delete impl;
    impl_ = nullptr;
    ready_ = false;
}

} // namespace mixg::dsp::lsp

#else  // !MIXG_HAVE_LSP_DSP

namespace mixg::dsp::lsp {

bool available() { return false; }

int dynLspType(int) { return 0; }

Peq8::~Peq8() = default;

bool Peq8::init(int) { return false; }

void Peq8::setBand(int, int, float, float, float) {}

void Peq8::applyPending() {}

void Peq8::process(float*, float*, int) {}

void Peq8::processMono(float*, int) {}

bool Peq8::fading() const { return false; }

void Peq8::reset() {}

void Peq8::destroy() { impl_ = nullptr; ready_ = false; }

DynBand::~DynBand() = default;

bool DynBand::init(int, int, uint32_t) { return false; }

void DynBand::setBand(float, float, float) {}

void DynBand::setType(uint32_t) {}

void DynBand::setDynamics(float, float, float, float, float, float, float) {}

void DynBand::process(float*, float*, int, const float*) {}

float DynBand::grDb() const { return 0.0f; }

void DynBand::reset() {}

void DynBand::destroy() { impl_ = nullptr; ready_ = false; }

} // namespace mixg::dsp::lsp

#endif
