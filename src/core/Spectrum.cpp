// MIX.G — реализация анализаторов спектра (master + tap слота).
#include "core/Spectrum.h"

#include "core/Types.h"

#ifdef MIXG_HAVE_LSP_DSP

#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/util/Analyzer.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>

namespace mixg {

namespace {

// Кольцо на 4 FFT-окна: при отставании UI берём последнее окно.
constexpr int kRingMul = 4;

float dbOf(float x) {
    return x > 1e-9f ? 20.0f * std::log10(x) : -180.0f;
}

struct Impl {
    ::lsp::dspu::Analyzer* an = nullptr;
    int    sr      = 48000;
    int    fftSize = 2048;

    float* ring    = nullptr;
    int    ringCap = 0;
    std::atomic<uint32_t> writePos{0};   // RT пишет
    std::atomic<uint32_t> readDone{0};   // control читает

    float  snap[2][kSpectrumBins];
    std::atomic<int> active{0};

    float    freq[kSpectrumBins];
    uint32_t idx[kSpectrumBins];
};

} // namespace

// ==========================================================================
// SpectrumTap
// ==========================================================================

SpectrumTap::~SpectrumTap() { destroy(); }

bool SpectrumTap::init(int sampleRate, int fftSize) {
    destroy();
    ::lsp::dsp::init();

    auto* im = new (std::nothrow) Impl();
    if (!im) return false;

    im->sr      = sampleRate > 0 ? sampleRate : 48000;
    im->fftSize = std::max(256, std::min(fftSize, 4096));
    im->ringCap = im->fftSize * kRingMul;
    im->ring    = static_cast<float*>(std::malloc(sizeof(float) * im->ringCap));
    if (!im->ring) { delete im; return false; }
    std::memset(im->ring, 0, sizeof(float) * im->ringCap);

    size_t rank = 0;
    while ((1u << rank) < static_cast<size_t>(im->fftSize)) ++rank;

    im->an = new (std::nothrow) ::lsp::dspu::Analyzer();
    if (!im->an || !im->an->init(1, rank, static_cast<size_t>(im->sr) * 2, 20.0f, 0)) {
        delete im->an;
        std::free(im->ring);
        delete im;
        return false;
    }
    im->an->set_sample_rate(static_cast<size_t>(im->sr));
    im->an->set_rate(static_cast<float>(im->sr) / static_cast<float>(im->fftSize));
    im->an->set_activity(true);
    im->an->get_frequencies(im->freq, im->idx, 20.0f, 20000.0f, kSpectrumBins, false);

    for (int k = 0; k < kSpectrumBins; ++k) {
        im->snap[0][k] = -180.0f;
        im->snap[1][k] = -180.0f;
    }

    impl_    = im;
    ready_   = true;
    fftSize_ = im->fftSize;
    return true;
}

void SpectrumTap::pushBlock(const float* mono, int frames) noexcept {
    if (!impl_ || !mono || frames <= 0) return;
    auto* im = static_cast<Impl*>(impl_);
    uint32_t pos = im->writePos.load(std::memory_order_relaxed);
    for (int i = 0; i < frames; ++i) {
        im->ring[pos] = mono[i];
        if (++pos >= static_cast<uint32_t>(im->ringCap)) pos = 0;
    }
    im->writePos.store(pos, std::memory_order_release);
}

bool SpectrumTap::update() {
    if (!impl_) return false;
    auto* im = static_cast<Impl*>(impl_);

    const uint32_t wpos = im->writePos.load(std::memory_order_acquire);
    const uint32_t rpos = im->readDone.load(std::memory_order_relaxed);
    if (wpos == rpos) return false;

    // Analyzer потоковый: подаём ТОЛЬКО новые сэмплы (дельту). Повторная
    // подача одного и того же окна оставляла спектр нулевым.
    const auto cap = static_cast<uint32_t>(im->ringCap);
    uint32_t from  = rpos;
    uint32_t avail = (wpos + cap - from) % cap;
    if (avail == 0) return false;
    if (avail > static_cast<uint32_t>(im->fftSize * 2)) {
        from  = (wpos + cap - static_cast<uint32_t>(im->fftSize)) % cap;
        avail = static_cast<uint32_t>(im->fftSize);
    }

    float chunk[kMaxBlock];
    while (avail > 0) {
        const uint32_t take = avail > static_cast<uint32_t>(kMaxBlock)
                                  ? static_cast<uint32_t>(kMaxBlock) : avail;
        for (uint32_t i = 0; i < take; ++i) {
            uint32_t p = from + i;
            if (p >= cap) p -= cap;
            chunk[i] = im->ring[p];
        }
        const float* in[1] = { chunk };
        im->an->process(in, static_cast<size_t>(take));
        from = (from + take) % cap;
        avail -= take;
    }
    im->readDone.store(wpos, std::memory_order_relaxed);

    float spec[kSpectrumBins];
    if (!im->an->get_spectrum(0, spec, im->idx, kSpectrumBins)) return false;

    const int next = 1 - im->active.load(std::memory_order_relaxed);
    for (int k = 0; k < kSpectrumBins; ++k)
        im->snap[next][k] = std::isfinite(spec[k]) ? dbOf(spec[k]) : -180.0f;
    im->active.store(next, std::memory_order_release);
    return true;
}

int SpectrumTap::read(float* dst, int count) const {
    if (!impl_ || !dst || count <= 0) return 0;
    auto* im = static_cast<Impl*>(impl_);
    const int cur = im->active.load(std::memory_order_acquire);
    const int n = std::min(count, kSpectrumBins);
    std::memcpy(dst, im->snap[cur], sizeof(float) * static_cast<size_t>(n));
    return n;
}

void SpectrumTap::clear() noexcept {
    if (!impl_) return;
    auto* im = static_cast<Impl*>(impl_);
    std::memset(im->ring, 0, sizeof(float) * static_cast<size_t>(im->ringCap));
    im->writePos.store(0, std::memory_order_release);
    im->readDone.store(0, std::memory_order_relaxed);
    for (int k = 0; k < kSpectrumBins; ++k) {
        im->snap[0][k] = -180.0f;
        im->snap[1][k] = -180.0f;
    }
}

void SpectrumTap::destroy() {
    if (!impl_) return;
    auto* im = static_cast<Impl*>(impl_);
    if (im->an) { im->an->destroy(); delete im->an; }
    std::free(im->ring);
    delete im;
    impl_    = nullptr;
    ready_   = false;
    fftSize_ = 0;
}

// ==========================================================================
// SpectrumAnalyzer
// ==========================================================================

SpectrumAnalyzer::~SpectrumAnalyzer() { destroy(); }

bool SpectrumAnalyzer::init(int sampleRate) {
    destroy();
    // FFT-размер: по умолчанию 2048; можно задать env MIXG_FFT_SIZE (2048/4096)
    // для экспериментов с разрешением/нагрузкой (тесты плотности RTA).
    int fft = 2048;
    if (const char* e = std::getenv("MIXG_FFT_SIZE")) {
        const int v = std::atoi(e);
        if (v >= 256 && v <= 8192) fft = v;
    }
    master_.init(sampleRate, fft);
    tap_.init(sampleRate, fft);
    // Мастер обязан работать: без него UI нечего показывать на обзорных
    // экранах. Тап опционален (эквалайзер может быть не открыт).
    return master_.ready();
}

void SpectrumAnalyzer::destroy() {
    master_.destroy();
    tap_.destroy();
}

} // namespace mixg

#else  // !MIXG_HAVE_LSP_DSP

namespace mixg {

SpectrumTap::~SpectrumTap() = default;
bool SpectrumTap::init(int, int) { return false; }
void SpectrumTap::pushBlock(const float*, int) noexcept {}
bool SpectrumTap::update() { return false; }
int  SpectrumTap::read(float*, int) const { return 0; }
void SpectrumTap::clear() noexcept {}
void SpectrumTap::destroy() { impl_ = nullptr; ready_ = false; fftSize_ = 0; }

SpectrumAnalyzer::~SpectrumAnalyzer() = default;
bool SpectrumAnalyzer::init(int) { return false; }
void SpectrumAnalyzer::destroy() {}

} // namespace mixg

#endif
