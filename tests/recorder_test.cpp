// MIX.G — тест многоканального рекордера (WAV на диск, папка на сессию).
//
// Проверяем:
//   1) старт записи с источниками → папка сессии <dir>/<YYYYMMDD-HHMMSS> с
//      отдельным WAV на каждый источник; стерео-источник (пара L/R) — один
//      стерео-файл, моно — моно-файл;
//   2) имена файлов = имя источника (без суффикса канала L/R);
//   3) данные в файлах соответствуют своим источникам;
//   4) остановка дожидает писателя и закрывает файлы.
#include "control/Recorder.h"

#include <sndfile.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++failures; } } while (0)

int main() {
    namespace fs = std::filesystem;
    const std::string dir = "/tmp/mixg_rec_test";
    std::error_code ec;
    fs::remove_all(dir, ec);

    Recorder r;
    r.setDir(dir);
    r.setSampleRate(48000);

    // 1) Без источников старт невозможен.
    {
        std::string err;
        CHECK(!r.start(err), "start without sources must fail");
    }

    // 2) Источники: Master L/R (стерео), Bus 1 L/R (стерео), CH 1 POST (моно).
    r.setSources({
        { kRecMasterL, "Master L" }, { kRecMasterR, "Master R" },
        { recBusL(0), "BUS VOX L" }, { recBusR(0), "BUS VOX R" },
        { recChL(kRecChPostBase, 0), "BASS L POST" },
    });
    std::string err;
    CHECK(r.start(err), "start with sources");
    CHECK(r.recording(), "recording flag set");

    // RT-контракт: без записи pushRT — no-op.
    {
        const float a[4] = { 0, 0, 0, 0 };
        const float* ch[1] = { a };
        Recorder idle;
        idle.pushRT(ch, 1, 4);
    }

    const int block = 256;
    std::vector<float> mL(block), mR(block), bL(block), bR(block), chM(block);
    for (int i = 0; i < block; ++i) {
        mL[i]  = 0.25f;                              // Master L
        mR[i]  = -0.50f;                             // Master R
        bL[i]  = 0.10f;                              // BUS VOX L
        bR[i]  = 0.20f;                              // BUS VOX R
        chM[i] = static_cast<float>(i) / block;      // BASS POST (моно)
    }
    const float* chans[5] = { mL.data(), mR.data(), bL.data(), bR.data(), chM.data() };
    for (int n = 0; n < 40; ++n) {
        r.pushRT(chans, 5, block);
        for (int i = 0; i < block; ++i) chM[i] = (n % 2) ? 0.75f : -0.75f;
    }
    CHECK(r.overflows() == 0, "no ring overflows");
    r.stop();
    CHECK(!r.recording(), "stopped");
    const int frames = r.framesWritten();
    CHECK(frames == 40 * block, "frames written == pushed");

    // 3) Папка сессии с датой-временем и отдельный файл на источник.
    const std::string sdir = r.sessionDir();
    CHECK(!sdir.empty(), "session dir set");
    CHECK(fs::exists(sdir, ec), "session dir exists");
    const std::string base = sdir.substr(sdir.find_last_of('/') + 1);
    CHECK(base.size() == 15 && base[8] == '-', "session dir is YYYYMMDD-HHMMSS");
    const auto files = r.files();
    CHECK(files.size() == 3, "one file per source (3 sources → 3 files)");
    if (files.size() == 3) {
        CHECK(files[0].name == "Master" && files[0].channels == 2, "Master stereo file");
        CHECK(files[1].name == "BUS VOX" && files[1].channels == 2, "BUS VOX stereo file");
        CHECK(files[2].name == "BASS POST" && files[2].channels == 1, "BASS POST mono file");
    }

    // 4) Читаем и сверяем данные.
    auto readFile = [&](const std::string& path, int& wch, int& wrate, std::vector<float>& out) {
        SF_INFO info{};
        SNDFILE* sf = sf_open(path.c_str(), SFM_READ, &info);
        if (!sf) return false;
        wch = info.channels; wrate = info.samplerate;
        out.resize(static_cast<size_t>(info.frames) * static_cast<size_t>(info.channels));
        const sf_count_t got = sf_readf_float(sf, out.data(), info.frames);
        sf_close(sf);
        return got == info.frames;
    };
    for (const auto& f : files) {
        int wch = 0, wrate = 0;
        std::vector<float> buf;
        CHECK(readFile(f.path, wch, wrate, buf), ("wav opens: " + f.name).c_str());
        CHECK(wrate == 48000, "wav rate 48000");
        CHECK(wch == f.channels, "wav channel count matches");
    }
    {
        int wch = 0, wrate = 0;
        std::vector<float> buf;
        CHECK(readFile(files[0].path, wch, wrate, buf), "Master opens");
        if (wch == 2 && buf.size() > 20) {
            CHECK(std::fabs(buf[10 * 2 + 0] - 0.25f) < 1e-6f, "Master ch0 = 0.25");
            CHECK(std::fabs(buf[10 * 2 + 1] + 0.50f) < 1e-6f, "Master ch1 = -0.50");
            CHECK(buf.size() / 2 == static_cast<size_t>(frames), "Master frames");
        }
        CHECK(readFile(files[1].path, wch, wrate, buf), "BUS VOX opens");
        if (wch == 2 && buf.size() > 20) {
            CHECK(std::fabs(buf[10 * 2 + 0] - 0.10f) < 1e-6f, "BUS VOX ch0 = 0.10");
            CHECK(std::fabs(buf[10 * 2 + 1] - 0.20f) < 1e-6f, "BUS VOX ch1 = 0.20");
        }
        CHECK(readFile(files[2].path, wch, wrate, buf), "BASS POST opens");
        if (wch == 1 && buf.size() > 10) {
            CHECK(std::fabs(buf[10] - (10.f / 256.f)) < 1e-5f, "BASS POST sample value");
        }
    }

    // 5) Вторая сессия — новая папка (не перезаписывает первую).
    {
        r.setSources({ { kRecMasterL, "Master L" }, { kRecMasterR, "Master R" } });
        std::string err2;
        CHECK(r.start(err2), "second session starts");
        const std::string sdir2 = r.sessionDir();
        CHECK(sdir2 != sdir, "second session has its own folder");
        const float z[block] = { 0 };
        const float* c2[2] = { z, z };
        r.pushRT(c2, 2, block);
        r.stop();
        CHECK(fs::exists(files[0].path, ec), "first session files kept");
    }

    // 6) Пара L/R, выбранная в обратном порядке (R раньше L), всё равно
    //    пишется в один стереофайл (L = ch0, R = ch1).
    {
        Recorder rr;
        rr.setDir(dir);
        rr.setSampleRate(48000);
        rr.setSources({ { recFxR(0), "FX 1 R" }, { recFxL(0), "FX 1 L" } });
        std::string e;
        CHECK(rr.start(e), "reversed L/R session starts");
        std::vector<float> fl(block, 0.3f), fr(block, -0.7f);
        const float* cc[2] = { fr.data(), fl.data() };
        for (int n = 0; n < 8; ++n) rr.pushRT(cc, 2, block);
        rr.stop();
        const auto ff = rr.files();
        CHECK(ff.size() == 1, "reversed L/R → single file");
        if (ff.size() == 1) {
            CHECK(ff[0].name == "FX 1", "reversed L/R file name FX 1");
            CHECK(ff[0].channels == 2, "reversed L/R file is stereo");
            int wch = 0, wrate = 0;
            std::vector<float> buf;
            if (readFile(ff[0].path, wch, wrate, buf) && buf.size() >= 2) {
                CHECK(std::fabs(buf[0] - 0.3f) < 1e-6f, "reversed L/R: ch0 = L (0.3)");
                CHECK(std::fabs(buf[1] + 0.7f) < 1e-6f, "reversed L/R: ch1 = R (-0.7)");
            } else {
                CHECK(false, "reversed L/R wav opens");
            }
        }
    }

    fs::remove_all(dir, ec);
    if (failures == 0) std::printf("Recorder: all tests passed\n");
    return failures ? 1 : 0;
}
