#include "control/Recorder.h"

#include "core/Types.h"
#include "plan/Model.h"

#include <sndfile.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;

namespace mixg {
namespace {

// Кадров в кольце записи (максимум): 2^19 ≈ 10.9 с @48k.
constexpr int kRingFrames = 1 << 19;

std::string defaultRecDir() {
    const char* home = std::getenv("HOME");
    std::string base = (home && *home) ? home : "/tmp";
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) base = xdg;
    return base + "/mixg/recordings";
}

// Штамп сессии: <YYYYMMDD-HHMMSS> (имя папки и суффикс в именах файлов).
std::string stampNow() {
    using namespace std::chrono;
    const std::time_t tt = system_clock::to_time_t(system_clock::now());
    std::tm tm{};
    localtime_r(&tt, &tm);
    char buf[32];
    std::snprintf(buf, sizeof buf, "%04d%02d%02d-%02d%02d%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

// Безопасное имя файла (без / \ : * ? " < > | и ведущих точек).
std::string safeBaseName(const std::string& raw) {
    std::string out;
    for (char c : raw) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 32 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|') out.push_back('_');
        else out.push_back(c);
    }
    while (!out.empty() && (out.front() == ' ' || out.front() == '.')) out.erase(out.begin());
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    if (out.empty()) out = "source";
    if (out.size() > 80) out.resize(80);
    return out;
}

// Имя источника для файла: из label убираем суффикс канала L/R.
//   "Master L" → "Master", "BASS L POST" → "BASS POST", "FX 1 R" → "FX 1".
std::string fileNameOf(const RecSource& s) {
    std::string base = s.label;
    // " L …" / " R …" — убираем только если это канал-суффикс (перед ним пробел),
    // и только первый такой сегмент.
    auto stripChan = [&](const std::string& t) {
        for (const char* suf : { " L", " R" }) {
            const size_t p = t.find(suf);
            if (p != std::string::npos &&
                (p + 2 >= t.size() || t[p + 2] == ' ')) {
                std::string r = t.substr(0, p);
                const std::string tail = t.substr(p + 2);
                if (!tail.empty()) r += tail;
                return r;
            }
        }
        return t;
    };
    base = stripChan(base);
    if (base.empty()) base = "source";
    return safeBaseName(base);
}

// Одна группа записи = один файл (источник): коды каналов кольца (1 — моно,
// 2 — стерео), имя файла.
struct OutFile {
    std::string path;
    std::string name;      // имя без расширения
    std::vector<int> ringCh;   // индексы каналов в кольце (1 или 2)
    SNDFILE* sf = nullptr;
};

} // namespace

struct Recorder::Impl {
    std::vector<RecSource> srcs;
    std::string dir;
    std::string sessDir;    // <dir>/<stamp>
    std::string lastErr;
    // Коды источников (порядок каналов кольца) — фиксируются на старте.
    std::vector<int> codes;

    // Кольцо SPSC (RT пишет, writer читает): кадр за кадром, каналы подряд.
    std::unique_ptr<float[]> ring;
    int ringFrames = kRingFrames;
    std::atomic<int64_t> wpos{0};   // кадров произведено
    std::atomic<int64_t> rpos{0};   // кадров потреблено

    std::thread writer;
    std::atomic<bool> quit{false};

    std::vector<OutFile> files;   // один файл на источник
    int rate = 48000;
    int chans = 0;                // каналов в кольце
    int64_t framesWritten = 0;

    // Собрать файлы: сгруппировать коды в пары L/R НЕЗАВИСИМО от порядка
    // выбора. Пара = (файловое имя совпадает) AND (коды — соседние L/R:
    // чётный = L, code+1 = R). Пара не обязана идти подряд в srcs (UX может
    // выбрать FX R раньше FX L). Порядок файлов — по первому появлению.
    void buildFiles() {
        files.clear();
        const size_t n = srcs.size();
        std::vector<bool> used(n, false);
        std::vector<std::string> names(n);
        for (size_t i = 0; i < n; ++i) names[i] = fileNameOf(srcs[i]);
        for (size_t i = 0; i < n; ++i) {
            if (used[i]) continue;
            OutFile f;
            f.name = names[i];
            f.ringCh.push_back(static_cast<int>(i));
            used[i] = true;
            // Парный канал: найти в любом месте списка (код = code±1, тот же
            // файловый имя). L (чётный) — нужен R (code+1); R (нечётный) — L.
            const int code = srcs[i].code;
            const bool isLeft = (code & 1) == 0;
            const int wantCode = isLeft ? code + 1 : code - 1;
            // Сначала ищем прямой партнёр «после» (чтобы ringCh шёл по
            // порядку L,R для стерео-файла).
            for (size_t j = 0; j < n; ++j) {
                if (used[j]) continue;
                if (srcs[j].code == wantCode && names[j] == f.name) {
                    if (isLeft) f.ringCh.push_back(static_cast<int>(j));
                    else f.ringCh.insert(f.ringCh.begin(), static_cast<int>(j));
                    used[j] = true;
                    break;
                }
            }
            files.push_back(std::move(f));
        }
        // Уникальные имена файлов (если совпали — добавим индекс).
        for (size_t k = 0; k < files.size(); ++k) {
            std::string nm = files[k].name;
            int dup = 1;
            for (size_t j = 0; j < k; ++j) {
                if (files[j].name == nm) { dup++; }
            }
            if (dup > 1) files[k].name = nm + " (" + std::to_string(dup) + ")";
            files[k].path = sessDir + "/" + files[k].name + ".wav";
        }
    }
};

Recorder::Recorder() : impl_(new Impl()) {
    impl_->dir = defaultRecDir();
}

Recorder::~Recorder() {
    stop();
}

std::vector<RecSource> recSourcesFromCodes(const EngineModel& m, const std::vector<int>& codes) {
    std::vector<RecSource> out;
    const int ns = std::min<int>(kMaxStrips, m.stripCount.load(std::memory_order_relaxed));
    const int nb = std::min<int>(kMaxBuses, m.busCount.load(std::memory_order_relaxed));
    const int nf = std::min<int>(kMaxFx, m.fxCount.load(std::memory_order_relaxed));
    for (int code : codes) {
        if (code < 0 || code >= kRecMaxCode) continue;
        RecSource s;
        s.code = code;
        bool ok = true;
        if (code == kRecMasterL) s.label = "Master L";
        else if (code == kRecMasterR) s.label = "Master R";
        else if (code >= kRecBusBase && code < kRecBusBase + 2 * kMaxBuses) {
            const int b = (code - kRecBusBase) / 2;
            const bool right = ((code - kRecBusBase) & 1) != 0;
            if (b >= nb) ok = false;
            else {
                const std::string nm = !m.buses[static_cast<size_t>(b)].name.empty()
                                     ? m.buses[static_cast<size_t>(b)].name : ("Bus " + std::to_string(b + 1));
                s.label = nm + (right ? " R" : " L");
            }
        } else if (code >= kRecFxBase && code < kRecFxBase + 2 * kMaxFx) {
            const int f = (code - kRecFxBase) / 2;
            const bool right = ((code - kRecFxBase) & 1) != 0;
            if (f >= nf) ok = false;
            else {
                const std::string nm = !m.fx[static_cast<size_t>(f)].name.empty()
                                     ? m.fx[static_cast<size_t>(f)].name : ("FX " + std::to_string(f + 1));
                s.label = nm + (right ? " R" : " L");
            }
        } else if (code >= kRecChInBase && code < kRecChInBase + 2 * kMaxStrips) {
            const int c = (code - kRecChInBase) / 2;
            const bool right = ((code - kRecChInBase) & 1) != 0;
            if (c >= ns) ok = false;
            else {
                const std::string nm = !m.strips[static_cast<size_t>(c)].name.empty()
                                     ? m.strips[static_cast<size_t>(c)].name : ("CH " + std::to_string(c + 1));
                s.label = nm + (right ? " R" : " L") + " IN";
            }
        } else if (code >= kRecChPreBase && code < kRecChPreBase + 2 * kMaxStrips) {
            const int c = (code - kRecChPreBase) / 2;
            const bool right = ((code - kRecChPreBase) & 1) != 0;
            if (c >= ns) ok = false;
            else {
                const std::string nm = !m.strips[static_cast<size_t>(c)].name.empty()
                                     ? m.strips[static_cast<size_t>(c)].name : ("CH " + std::to_string(c + 1));
                s.label = nm + (right ? " R" : " L") + " PRE";
            }
        } else if (code >= kRecChPostBase && code < kRecChPostBase + 2 * kMaxStrips) {
            const int c = (code - kRecChPostBase) / 2;
            const bool right = ((code - kRecChPostBase) & 1) != 0;
            if (c >= ns) ok = false;
            else {
                const std::string nm = !m.strips[static_cast<size_t>(c)].name.empty()
                                     ? m.strips[static_cast<size_t>(c)].name : ("CH " + std::to_string(c + 1));
                s.label = nm + (right ? " R" : " L") + " POST";
            }
        } else {
            ok = false;   // AUX и прочие коды в запись не входят
        }
        if (!ok) continue;
        bool dup = false;
        for (const auto& e : out) if (e.code == code) { dup = true; break; }
        if (!dup) out.push_back(s);
    }
    return out;
}


void Recorder::setSources(const std::vector<RecSource>& srcs) {
    std::lock_guard<std::mutex> lk(cfgMtx_);
    if (recording_.load(std::memory_order_acquire)) return;   // во время записи не меняем
    impl_->srcs = srcs;
    impl_->codes.clear();
    for (const auto& s : srcs) impl_->codes.push_back(s.code);
}

std::vector<RecSource> Recorder::sources() const {
    std::lock_guard<std::mutex> lk(cfgMtx_);
    return impl_->srcs;
}

std::vector<int> Recorder::sourceCodes() const {
    std::lock_guard<std::mutex> lk(cfgMtx_);
    return impl_->codes;
}

int Recorder::sourceCodesInto(int* dst, int cap) const noexcept {
    if (!dst || cap <= 0) return 0;
    try {
        std::lock_guard<std::mutex> lk(cfgMtx_);
        const int n = static_cast<int>(std::min<size_t>(impl_->codes.size(), static_cast<size_t>(cap)));
        for (int i = 0; i < n; ++i) dst[i] = impl_->codes[static_cast<size_t>(i)];
        return n;
    } catch (...) {
        return 0;
    }
}

void Recorder::setDir(const std::string& dir) {
    std::lock_guard<std::mutex> lk(cfgMtx_);
    if (!dir.empty()) impl_->dir = dir;
}

std::string Recorder::dir() const {
    std::lock_guard<std::mutex> lk(cfgMtx_);
    return impl_->dir;
}

std::string Recorder::sessionDir() const {
    std::lock_guard<std::mutex> lk(cfgMtx_);
    return impl_->sessDir;
}

std::string Recorder::fileName() const {
    std::lock_guard<std::mutex> lk(cfgMtx_);
    return impl_->files.empty() ? std::string() : impl_->files.front().path;
}

std::vector<Recorder::OutInfo> Recorder::files() const {
    std::lock_guard<std::mutex> lk(cfgMtx_);
    std::vector<OutInfo> out;
    out.reserve(impl_->files.size());
    for (const auto& f : impl_->files)
        out.push_back({ f.path, f.name, static_cast<int>(f.ringCh.size()) });
    return out;
}

std::string Recorder::lastError() const {
    std::lock_guard<std::mutex> lk(cfgMtx_);
    return impl_->lastErr;
}

double Recorder::seconds() const noexcept {
    const int r = sampleRate_.load(std::memory_order_relaxed);
    if (r <= 0) return 0.0;
    return static_cast<double>(written_.load(std::memory_order_relaxed)) / r;
}

bool Recorder::start(std::string& err) {
    std::lock_guard<std::mutex> lk(cfgMtx_);
    if (recording_.load(std::memory_order_acquire)) {
        err = "already recording";
        return false;
    }
    if (impl_->srcs.empty()) {
        err = "recorder: no sources selected";
        return false;
    }
    if (impl_->srcs.size() > static_cast<size_t>(::mixg::kMaxRecChans)) {
        err = "recorder: too many channels";
        return false;
    }
    impl_->lastErr.clear();

    // Папка сессии: <dir>/<YYYYMMDD-HHMMSS> (+ суффикс, если папка занята).
    std::error_code ec;
    fs::create_directories(impl_->dir, ec);
    const std::string stamp = stampNow();
    std::string sdir = impl_->dir + "/" + stamp;
    for (int k = 1; fs::exists(sdir, ec) && k < 100; ++k)
        sdir = impl_->dir + "/" + stamp + "-" + std::to_string(k);
    fs::create_directories(sdir, ec);
    impl_->sessDir = sdir;

    // Собираем файлы (один на источник) и открываем WAV'ы.
    impl_->buildFiles();
    const int rate = sampleRate_.load(std::memory_order_relaxed);
    int ringCh = 0;
    for (auto& f : impl_->files) {
        SF_INFO info{};
        info.samplerate = rate;
        info.channels   = static_cast<int>(f.ringCh.size());
        info.format     = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
        SNDFILE* sf = sf_open(f.path.c_str(), SFM_WRITE, &info);
        if (!sf) {
            err = "recorder: cannot open " + f.path + ": " + sf_strerror(nullptr);
            // Закрыть уже открытые.
            for (auto& g : impl_->files) if (g.sf) { sf_close(g.sf); g.sf = nullptr; }
            return false;
        }
        f.sf = sf;
        ringCh += static_cast<int>(f.ringCh.size());
    }

    impl_->rate = rate;
    impl_->chans = ringCh;
    // Кольцо по числу каналов кольца: бюджет ~64 МБ, 8192..2^19 кадров.
    {
        const size_t ch = static_cast<size_t>(std::max(1, ringCh));
        size_t want = (64ull * 1024 * 1024) / (ch * sizeof(float));
        if (want < 8192) want = 8192;
        if (want > static_cast<size_t>(kRingFrames)) want = static_cast<size_t>(kRingFrames);
        impl_->ringFrames = static_cast<int>(want);
        impl_->ring = std::make_unique<float[]>(want * ch);
    }
    impl_->wpos.store(0, std::memory_order_release);
    impl_->rpos.store(0, std::memory_order_release);
    impl_->framesWritten = 0;
    impl_->quit.store(false, std::memory_order_release);
    written_.store(0, std::memory_order_relaxed);
    channels_.store(ringCh, std::memory_order_relaxed);
    overflows_.store(0, std::memory_order_relaxed);

    recording_.store(true, std::memory_order_release);
    active_.store(true, std::memory_order_release);

    impl_->writer = std::thread([this] {
        Impl& I = *impl_;
        const int ch = I.chans;
        const int64_t total = static_cast<int64_t>(I.ringFrames);
        std::vector<float> block;          // общий блок (avail × ch)
        std::vector<float> fileBlock;      // блок для одного файла (avail × его каналов)
        auto drain = [&](int64_t from, int64_t avail) {
            block.resize(static_cast<size_t>(avail) * static_cast<size_t>(ch));
            for (int64_t f = 0; f < avail; ++f) {
                const float* src = I.ring.get() +
                    static_cast<size_t>((from + f) % total) * static_cast<size_t>(ch);
                std::copy(src, src + ch, block.data() + static_cast<size_t>(f) * static_cast<size_t>(ch));
            }
            for (auto& f : I.files) {
                if (!f.sf) continue;
                const int fc = static_cast<int>(f.ringCh.size());
                fileBlock.resize(static_cast<size_t>(avail) * static_cast<size_t>(fc));
                for (int64_t fr = 0; fr < avail; ++fr) {
                    const float* row = block.data() + static_cast<size_t>(fr) * static_cast<size_t>(ch);
                    float* dst = fileBlock.data() + static_cast<size_t>(fr) * static_cast<size_t>(fc);
                    for (int c = 0; c < fc; ++c) dst[c] = row[f.ringCh[static_cast<size_t>(c)]];
                }
                const sf_count_t n = sf_writef_float(f.sf, fileBlock.data(), static_cast<sf_count_t>(avail));
                if (n < 0) I.lastErr = std::string("write failed: ") + sf_strerror(f.sf);
            }
            I.framesWritten += avail;
            written_.store(static_cast<int>(I.framesWritten), std::memory_order_relaxed);
        };
        while (true) {
            const int64_t w = I.wpos.load(std::memory_order_acquire);
            const int64_t r = I.rpos.load(std::memory_order_relaxed);
            int64_t avail = w - r;
            if (avail <= 0) {
                if (I.quit.load(std::memory_order_acquire)) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            if (avail > 4096) avail = 4096;
            drain(r, avail);
            I.rpos.store(r + avail, std::memory_order_release);
        }
        // Дописать остаток кольца после quit.
        while (true) {
            const int64_t w = I.wpos.load(std::memory_order_acquire);
            const int64_t r = I.rpos.load(std::memory_order_relaxed);
            const int64_t avail = std::min<int64_t>(w - r, 4096);
            if (avail <= 0) break;
            drain(r, avail);
            I.rpos.store(r + avail, std::memory_order_release);
        }
        for (auto& f : I.files) if (f.sf) sf_write_sync(f.sf);
    });
    return true;
}

void Recorder::stop() {
    {
        std::lock_guard<std::mutex> lk(cfgMtx_);
        if (!recording_.load(std::memory_order_acquire)) {
            if (impl_->writer.joinable()) {
                impl_->quit.store(true, std::memory_order_release);
                impl_->writer.join();
            }
            return;
        }
        // Сначала RT перестаёт писать, затем писатель добирает кольцо.
        active_.store(false, std::memory_order_release);
        recording_.store(false, std::memory_order_release);
        impl_->quit.store(true, std::memory_order_release);
    }
    if (impl_->writer.joinable()) impl_->writer.join();
    for (auto& f : impl_->files) {
        if (f.sf) { sf_close(f.sf); f.sf = nullptr; }
    }
}

void Recorder::pushRT(const float* const* chans, int nCh, int frames) noexcept {
    if (!rtActive() || frames <= 0 || nCh <= 0) return;
    Impl& I = *impl_;
    if (nCh > I.chans) nCh = I.chans;
    const int64_t total = static_cast<int64_t>(I.ringFrames);
    const int64_t w = I.wpos.load(std::memory_order_relaxed);
    const int64_t r = I.rpos.load(std::memory_order_acquire);
    const int64_t freeN = total - (w - r);
    if (freeN <= 0) {
        overflows_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const int n = static_cast<int>(std::min<int64_t>(frames, freeN));
    for (int f = 0; f < n; ++f) {
        float* dst = I.ring.get() +
            static_cast<size_t>((w + f) % total) * static_cast<size_t>(I.chans);
        for (int c = 0; c < nCh; ++c) dst[c] = chans[c] ? chans[c][f] : 0.0f;
        for (int c = nCh; c < I.chans; ++c) dst[c] = 0.0f;
    }
    I.wpos.store(w + n, std::memory_order_release);
    if (n < frames) overflows_.fetch_add(1, std::memory_order_relaxed);
}

} // namespace mixg
