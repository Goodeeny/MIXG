// MIX.G — IR-конвольвер кабинетов (см. CabIr.h).
#include "dsp/CabIr.h"

#ifdef MIXG_HAVE_LSP_DSP

#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/util/Convolver.h>

#include <sndfile.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>
#include <vector>

namespace mixg::dsp {

namespace {

using namespace cabirparam;
namespace fs = std::filesystem;

constexpr int kConvolverRank = 12;      // 2048 сэмплов окно FFT (16..4096)

struct IrData {
    std::vector<float> h;               // импульс (моно), нормализован
    std::string name;                   // имя файла без расширения
    int         length = 0;
    bool        valid  = false;
    long long   fileTick = 0;           // mtime файла (кэш)
};

// Каталог импульсов (имена файлов) и кэш загруженных импульсов по индексу.
std::vector<std::string> gIrFiles;
bool gIrListed = false;
struct IrCache {
    IrData data;
    int    version = 0;
};
IrCache gCache[kIrSlots];

std::string& irDirStr() {
    static std::string d;
    if (d.empty()) {
        const char* xdg = std::getenv("XDG_CONFIG_HOME");
        std::string base = (xdg && *xdg) ? std::string(xdg)
                         : (std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") + "/.config");
        d = base + "/mixg/ir";
    }
    return d;
}

void refreshIrList() {
    gIrFiles.clear();
    std::error_code ec;
    const std::string d = irDirStr();
    if (!fs::is_directory(d, ec)) { gIrListed = true; return; }
    for (const auto& ent : fs::directory_iterator(d, ec)) {
        if (ec) break;
        if (!ent.is_regular_file()) continue;
        std::string ext = ent.path().extension().string();
        for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext == ".wav" || ext == ".flac" || ext == ".aif" || ext == ".aiff")
            gIrFiles.push_back(ent.path().filename().string());
    }
    std::sort(gIrFiles.begin(), gIrFiles.end());
    gIrListed = true;
}

// Прочитать импульс из WAV/FLAC/AIFF → моно float (усреднение каналов),
// пик-нормализация к 0.98 (IR не клипует, громкость предсказуемая).
bool loadIrFile(const std::string& path, IrData& out, std::string* err) {
    SF_INFO info{};
    SNDFILE* sf = sf_open(path.c_str(), SFM_READ, &info);
    if (!sf) {
        if (err) *err = std::string("не удалось открыть импульс: ") + sf_strerror(nullptr);
        return false;
    }
    if (info.channels <= 0 || info.frames <= 0 || info.samplerate <= 0) {
        sf_close(sf);
        if (err) *err = "файл пуст или не аудио";
        return false;
    }
    const sf_count_t frames = std::min<sf_count_t>(info.frames, 48000 * 4);  // до 4 с
    std::vector<float> buf(static_cast<size_t>(frames) * static_cast<size_t>(info.channels), 0.f);
    sf_count_t done = 0;
    while (done < frames) {
        const sf_count_t want = std::min<sf_count_t>(frames - done, 4096);
        const sf_count_t got = sf_readf_float(sf, buf.data() + static_cast<size_t>(done) * info.channels, want);
        if (got <= 0) break;
        done += got;
    }
    sf_close(sf);
    if (done <= 0) { if (err) *err = "не удалось прочитать импульс"; return false; }

    out.h.assign(static_cast<size_t>(done), 0.f);
    float peak = 0.f;
    for (sf_count_t f = 0; f < done; ++f) {
        float s = 0.f;
        for (int c = 0; c < info.channels; ++c)
            s += buf[static_cast<size_t>(f) * info.channels + c];
        s /= static_cast<float>(info.channels);
        out.h[static_cast<size_t>(f)] = s;
        peak = std::max(peak, std::fabs(s));
    }
    if (peak > 1e-9f) {
        const float g = 0.98f / peak;
        for (float& x : out.h) x *= g;
    }
    out.length = static_cast<int>(done);
    out.name = fs::path(path).stem().string();
    out.valid = true;
    return true;
}

// Лёгкий Resampler (линейная интерполяция) для приведения IR к частоте движка.
// Импульсы обычно 48 кГц (часть — 96); при смене частоты пересчитываем.
void resampleIr(IrData& d, int fromRate, int toRate) {
    if (fromRate <= 0 || toRate <= 0 || fromRate == toRate || d.h.empty()) return;
    const double ratio = static_cast<double>(toRate) / static_cast<double>(fromRate);
    const size_t n = static_cast<size_t>(std::max(1.0, std::floor(d.h.size() * ratio)));
    std::vector<float> out(n, 0.f);
    for (size_t i = 0; i < n; ++i) {
        const double pos = static_cast<double>(i) / ratio;
        const size_t i0 = static_cast<size_t>(pos);
        const double f = pos - static_cast<double>(i0);
        const size_t i1 = std::min(i0 + 1, d.h.size() - 1);
        out[i] = static_cast<float>(d.h[i0] + (d.h[i1] - d.h[i0]) * f);
    }
    d.h.swap(out);
}

struct State {
    int   sr = 48000;
    float mix = 1.f;          // dry/wet: 0 = dry, 1 = IR
    float gainDb = 0.f;
    float preampDb = 0.f;
    int   irSlot = 0;         // выбранный слот импульса (0..kIrSlots-1)
    int   loadedSlot = -1;    // слот, загруженный в конвольверы
    int   loadedVersion = -1; // версия слота при загрузке
    int   loadedRate = 0;

    // Два конвольвера (L и R): моно-импульс, независимые входы — сохраняем стерео.
    ::lsp::dspu::Convolver* convL = nullptr;
    ::lsp::dspu::Convolver* convR = nullptr;

    float* in  = nullptr;     // входной буфер (кадр)
    float* out = nullptr;     // выходной буфер
    int    cap = 0;

    // Метры уровня за блок (дБ, <=0): вход/выход слота.
    float meterIn  = -120.f;
    float meterOut = -120.f;

    // Предыдущие гейны/mix для ramp на блоке (плавная смена ручек без щелчков).
    float inGPrev  = 1.f;
    float outGPrev = 1.f;
    float mixPrev  = 1.f;
    bool  prevInit = false;
};

// Обеспечить загрузку импульса из каталога в кэш (control init/set).
void ensureIr(int idx) {
    if (idx < 0) idx = 0;
    if (idx >= kIrSlots) idx = kIrSlots - 1;
    if (!gIrListed) refreshIrList();
    if (idx >= static_cast<int>(gIrFiles.size())) return;
    IrCache& c = gCache[idx];
    const std::string path = irDirStr() + "/" + gIrFiles[static_cast<size_t>(idx)];
    if (c.data.valid && c.data.name == gIrFiles[static_cast<size_t>(idx)] &&
        c.version > 0) {
        // Файл мог смениться на диске — перечитываем, если возраст иной.
        std::error_code ec;
        const auto t = fs::last_write_time(path, ec);
        if (!ec && static_cast<long long>(t.time_since_epoch().count()) == c.data.fileTick) return;
    }
    IrData d;
    std::string err;
    if (!loadIrFile(path, d, &err)) return;
    std::error_code ec;
    d.fileTick = static_cast<long long>(fs::last_write_time(path, ec).time_since_epoch().count());
    c.data = std::move(d);
    ++c.version;
}

void applyParams(State& s) {
    if (s.irSlot < 0) s.irSlot = 0;
    if (s.irSlot >= kIrSlots) s.irSlot = kIrSlots - 1;
    ensureIr(s.irSlot);
    const IrCache& ss = gCache[s.irSlot];
    const int rate = s.sr;
    if (s.loadedSlot != s.irSlot || s.loadedVersion != ss.version || s.loadedRate != rate) {
        s.loadedSlot = s.irSlot;
        s.loadedVersion = ss.version;
        s.loadedRate = rate;
        if (ss.data.valid && !ss.data.h.empty()) {
            IrData d = ss.data;          // копия: ресемплинг под частоту движка
            resampleIr(d, 48000, rate);  // IR в каталоге — 48 кГц (по умолчанию)
            if (d.h.size() > 48000 * 4) d.h.resize(48000 * 4);
            if (s.convL) s.convL->init(d.h.data(), d.h.size(), kConvolverRank, 0.0f);
            if (s.convR) s.convR->init(d.h.data(), d.h.size(), kConvolverRank, 0.0f);
        } else {
            if (s.convL) s.convL->init(nullptr, 0, kConvolverRank, 0.0f);
            if (s.convR) s.convR->init(nullptr, 0, kConvolverRank, 0.0f);
        }
    }
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();
    s.sr = sr > 0 ? sr : 48000;
    ::lsp::dsp::init();
    s.convL = new (std::nothrow) ::lsp::dspu::Convolver();
    s.convR = new (std::nothrow) ::lsp::dspu::Convolver();
    if (!s.convL || !s.convR) return false;
    s.convL->construct();
    s.convR->construct();
    s.cap = 8192;
    s.in  = new (std::nothrow) float[static_cast<size_t>(s.cap)];
    s.out = new (std::nothrow) float[static_cast<size_t>(s.cap)];
    if (!s.in || !s.out) return false;
    std::memset(s.in, 0, sizeof(float) * static_cast<size_t>(s.cap));
    std::memset(s.out, 0, sizeof(float) * static_cast<size_t>(s.cap));
    applyParams(s);
    return true;
}

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    if (s.convL) { s.convL->destroy(); delete s.convL; s.convL = nullptr; }
    if (s.convR) { s.convR->destroy(); delete s.convR; s.convR = nullptr; }
    delete[] s.in;  s.in  = nullptr;
    delete[] s.out; s.out = nullptr;
    s.cap = 0;
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    if (s.convL) s.convL->clear();
    if (s.convR) s.convR->clear();
}

void set(void* st, const float* v, bool /*bypass*/) {
    auto& s = *static_cast<State*>(st);
    s.mix      = std::clamp(v[kMix], 0.f, 1.f);
    s.gainDb   = std::clamp(v[kGain], -60.f, 24.f);
    s.preampDb = std::clamp(v[kPreamp], -60.f, 24.f);
    s.irSlot   = static_cast<int>(std::lround(std::clamp(v[kIr], 0.f, static_cast<float>(kIrSlots - 1))));
    applyParams(s);
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    const int n = static_cast<int>(frames);
    if (n <= 0) return;
    const float inG  = std::pow(10.f, s.preampDb * 0.05f);
    const float outG = std::pow(10.f, s.gainDb * 0.05f);
    const float wet  = s.mix;
    const float dry  = 1.f - wet;
    const bool stereo = (R != L);
    if (!s.prevInit) { s.inGPrev = inG; s.outGPrev = outG; s.mixPrev = wet; s.prevInit = true; }
    const float inG0 = s.inGPrev, outG0 = s.outGPrev, wet0 = s.mixPrev;
    const float invN = n > 1 ? 1.f / static_cast<float>(n - 1) : 1.f;

    // Без импульса — только уровень.
    if (!s.convL || !gCache[s.irSlot].data.valid) {
        float inPk = 0.f, outPk = 0.f;
        for (int i = 0; i < n; ++i) {
            const float t = i * invN;
            const float g = (inG0 + (inG - inG0) * t) * (outG0 + (outG - outG0) * t);
            const float r = stereo ? R[i] : L[i];
            const float ai = std::max(std::fabs(L[i]), std::fabs(r));
            if (ai > inPk) inPk = ai;
            L[i] *= g; if (stereo) R[i] *= g;
            const float ao = std::max(std::fabs(L[i]), std::fabs(stereo ? R[i] : L[i]));
            if (ao > outPk) outPk = ao;
        }
        s.inGPrev = inG; s.outGPrev = outG; s.mixPrev = wet;
        s.meterIn  = inPk  > 1e-9f ? 20.f * std::log10(inPk)  : -120.f;
        s.meterOut = outPk > 1e-9f ? 20.f * std::log10(outPk) : -120.f;
        return;
    }

    // Блоки больше буфера — частями.
    if (n > s.cap) {
        for (int off = 0; off < n; off += 256) {
            float bl[256], br[256];
            const int m = std::min(256, n - off);
            for (int i = 0; i < m; ++i) { bl[i] = L[off + i]; br[i] = stereo ? R[off + i] : bl[i]; }
            process(st, bl, stereo ? br : bl, static_cast<PFrames>(m), ScParams{});
            for (int i = 0; i < m; ++i) { L[off + i] = bl[i]; if (stereo) R[off + i] = br[i]; }
        }
        return;
    }

    // Вход: измеряем ДО преампа/свёртки (что пришло на слот).
    float inPk = 0.f;
    for (int i = 0; i < n; ++i) {
        const float r = stereo ? R[i] : L[i];
        const float ai = std::max(std::fabs(L[i]), std::fabs(r));
        if (ai > inPk) inPk = ai;
    }
    // Ramp гейнов/mix на блоке: вход (inG) — до свёртки, mix/outG — на выходе.
    // L: in → convolver → out.
    for (int i = 0; i < n; ++i) {
        const float t = i * invN;
        s.in[i] = L[i] * (inG0 + (inG - inG0) * t);
    }
    s.convL->process(s.out, s.in, static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const float t = i * invN;
        const float w = wet0 + (wet - wet0) * t, d = 1.f - w;
        const float og = outG0 + (outG - outG0) * t;
        const float l0 = s.in[i];
        L[i] = (l0 * d + s.out[i] * w) * og;
    }
    if (stereo) {
        for (int i = 0; i < n; ++i) {
            const float t = i * invN;
            s.in[i] = R[i] * (inG0 + (inG - inG0) * t);
        }
        s.convR->process(s.out, s.in, static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            const float t = i * invN;
            const float w = wet0 + (wet - wet0) * t, d = 1.f - w;
            const float og = outG0 + (outG - outG0) * t;
            const float r0 = s.in[i];
            R[i] = (r0 * d + s.out[i] * w) * og;
        }
    }
    s.inGPrev = inG; s.outGPrev = outG; s.mixPrev = wet;
    float outPk = 0.f;
    for (int i = 0; i < n; ++i) {
        const float ao = std::max(std::fabs(L[i]), std::fabs(stereo ? R[i] : L[i]));
        if (ao > outPk) outPk = ao;
    }
    s.meterIn  = inPk  > 1e-9f ? 20.f * std::log10(inPk)  : -120.f;
    s.meterOut = outPk > 1e-9f ? 20.f * std::log10(outPk) : -120.f;
}

float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    switch (idx) {
        case cabirparam::kMeterIn:  return s.meterIn;
        case cabirparam::kMeterOut: return s.meterOut;
        default: return 0.f;
    }
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

int latency(const void*) { return 0; }   // Convolver гибридный, zero-latency

const ParamDesc kParams[kNumParams] = {
    { "mix",    0.f, 1.f, 1.f, 0, 0, "", "Баланс dry/wet (0 — сухой сигнал, 1 — импульс)" },
    { "gain",  -60.f, 24.f, 0.f, 0, 0, "dB", "Выходной уровень" },
    { "preamp", -60.f, 24.f, 0.f, 0, 0, "dB", "Входной уровень (ATT)" },
    { "ir",     0.f, static_cast<float>(kIrSlots - 1), 0.f, 1, 0, "", "Импульс кабинета (индекс из списка)" },
};

const MeterDesc kMeters[kNumMeters] = {
    { "input_level",  "dB" },
    { "output_level", "dB" },
};

const KernelDesc kDesc = {
    "ircab",
    kNumParams,
    kNumMeters,
    static_cast<uint32_t>(sizeof(State)),
    kParams,
    kMeters,
    &init, &reset, &set, &process, &processMono, &latency, &meter, &destroy,
    0, nullptr, nullptr, nullptr,
};

} // namespace

const char* cabIrDir() {
    const std::string& d = irDirStr();
    std::error_code ec;
    fs::create_directories(d, ec);
    return d.c_str();
}

std::vector<std::string> cabIrList() {
    refreshIrList();
    return gIrFiles;
}

bool cabIrPath(int idx, std::string& path) {
    if (!gIrListed) refreshIrList();
    if (idx < 0 || idx >= static_cast<int>(gIrFiles.size())) return false;
    path = irDirStr() + "/" + gIrFiles[static_cast<size_t>(idx)];
    return true;
}

int cabIrWave(int idx, float* peaks, int bins) {
    if (!peaks || bins <= 0) return 0;
    ensureIr(idx);
    if (idx < 0 || idx >= kIrSlots || !gCache[idx].data.valid || gCache[idx].data.h.empty()) return 0;
    const auto& h = gCache[idx].data.h;
    const int n = static_cast<int>(h.size());
    for (int b = 0; b < bins; ++b) {
        const int f0 = (b * n) / bins;
        const int f1 = ((b + 1) * n) / bins;
        float m = 0.f;
        for (int f = f0; f < f1 && f < n; ++f) {
            const float v = std::fabs(h[static_cast<size_t>(f)]);
            if (v > m) m = v;
        }
        peaks[b] = m;
    }
    return bins;
}

const KernelDesc* cabIrDesc() { return &kDesc; }

} // namespace mixg::dsp

#else  // !MIXG_HAVE_LSP_DSP

#include <string>
#include <vector>

namespace mixg::dsp {
const KernelDesc* cabIrDesc() { return nullptr; }
const char* cabIrDir() { return ""; }
std::vector<std::string> cabIrList() { return {}; }
bool cabIrPath(int, std::string&) { return false; }
int cabIrWave(int, float*, int) { return 0; }
} // namespace mixg::dsp

#endif // MIXG_HAVE_LSP_DSP
