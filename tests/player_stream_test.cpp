// MIX.G — потоковое декодирование плеера и бесшовная смена трека.
//
// Что проверяем:
//   1) load() читает только заголовок → метаданные (каналы/частота/кадры)
//      доступны сразу, а декодирование идёт в фоне (decodedFrames растёт);
//   2) render() отдаёт звук ДО полной загрузки файла (первый блок сразу
//      после load+play, не дожидаясь конца файла);
//   3) очередь setQueue(...) — при доигрывании текущего трека следующий
//      начинает звучать БЕЗ паузы (сигнал непрерывно ненулевой через границу;
//      номер/имя трека меняется, nextIndex сдвигается).
#include "control/Player.h"

#include <sndfile.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

namespace {

// Записать моно/стерео WAV (16 бит) с постоянным тоном частоты f.
void writeWav(const std::string& path, int ch, int rate, int frames, double f, double amp) {
    SF_INFO info{};
    info.channels = ch;
    info.samplerate = rate;
    info.format = SF_FORMAT_WAV | SF_FORMAT_PCM_16;
    SNDFILE* sf = sf_open(path.c_str(), SFM_WRITE, &info);
    if (!sf) { std::printf("cannot write %s\n", path.c_str()); return; }
    std::vector<float> buf(static_cast<size_t>(frames) * ch);
    for (int i = 0; i < frames; ++i) {
        const float v = static_cast<float>(amp * std::sin(2.0 * M_PI * f * i / rate));
        for (int c = 0; c < ch; ++c) buf[static_cast<size_t>(i) * ch + c] = v;
    }
    sf_writef_float(sf, buf.data(), frames);
    sf_close(sf);
}

// Прочитать блок из Player (стерео) и вернуть первый канал.
std::vector<float> renderBlock(Player& p, int frames) {
    std::vector<float> l(frames, 0.0f), r(frames, 0.0f);
    std::vector<float*> dst = { l.data(), r.data() };
    p.render(frames, dst.data(), 2);
    return l;
}

} // namespace

int main() {
    const int rate = 48000;
    // Трек 1: 2 с (96000 кадров) тона 440 Гц, трек 2: 2 с тона 880 Гц.
    const std::string p1 = "/tmp/mixg_pl_a.wav";
    const std::string p2 = "/tmp/mixg_pl_b.wav";
    writeWav(p1, 2, rate, rate * 2, 440.0, 0.5);
    writeWav(p2, 2, rate, rate * 2, 880.0, 0.5);

    // 1) Загрузка читает только заголовок: метаданные сразу, декодер в фоне.
    {
        Player pl;
        std::string err;
        CHECK(pl.load(p1, err), "load header");
        CHECK(pl.channels() == 2, "channels known right after load");
        CHECK(pl.rate() == rate, "rate known right after load");
        CHECK(pl.frames() == rate * 2, "frames known right after load");

        // Декодер работает в фоне: через полсекунды что-то уже декодировано,
        // но, вероятно, ещё не весь файл (2 с).
        for (int i = 0; i < 50; ++i) {
            if (pl.decodedFrames() > 0 && pl.decodedFrames() < rate * 2) break;
            struct timespec ts{ 0, 10 * 1000 * 1000 }; nanosleep(&ts, nullptr);
        }
        CHECK(pl.decodedFrames() > 0, "decoder fills ring in background");
        // Дождаться конца декодирования.
        for (int i = 0; i < 500 && !pl.streamDone(); ++i) {
            struct timespec ts{ 0, 10 * 1000 * 1000 }; nanosleep(&ts, nullptr);
        }
        CHECK(pl.streamDone(), "decoder finishes track");
    }

    // 2) Звук начинается ДО полной загрузки (потоковое чтение).
    {
        Player pl;
        std::string err;
        CHECK(pl.loadAndPlay(p1, err), "loadAndPlay");
        // Подождать немного — декодер успеет заполнить кольцо, но, скорее
        // всего, не весь файл (2 с).
        struct timespec ts{ 0, 50 * 1000 * 1000 }; nanosleep(&ts, nullptr);
        // Воспроизвести немного и проверить, что сигнал есть.
        for (int b = 0; b < 2; ++b) {
            auto l = renderBlock(pl, 64);
            // Блок не пустой (есть звук).
            float peak = 0.0f;
            for (float v : l) peak = std::fmax(peak, std::fabs(v));
            CHECK(peak > 0.01f, "streaming: sound plays before full load");
        }
        (void)err;
    }

    // 2b) STOP ← начало (а не «как после паузы»): после stop+play звук идёт
    //     с кадра 0, позиция сбрасывается; и seek в середину перезаписывает кольцо.
    {
        Player pl;
        std::string err;
        CHECK(pl.loadAndPlay(p1, err), "loadAndPlay for stop test");
        for (int i = 0; i < 100 && pl.decodedFrames() < 4096; ++i) {
            struct timespec ts{ 0, 5 * 1000 * 1000 }; nanosleep(&ts, nullptr);
        }
        // Проиграть немного — позиция уйдёт вперёд.
        for (int b = 0; b < 20; ++b) renderBlock(pl, 256);
        const int posBefore = pl.position();
        CHECK(posBefore > 0, "position advanced before stop");

        // STOP → позиция на 0, звук не идёт.
        pl.stop();
        CHECK(pl.position() == 0, "stop resets position to 0");
        CHECK(!pl.playing(), "stop pauses");

        // PLAY снова — должно играть С НАЧАЛА (позиция растёт от 0).
        pl.play();
        // Подождать, пока декодер перемотает кольцо на начало.
        for (int i = 0; i < 100; ++i) {
            auto l = renderBlock(pl, 256);
            (void)l;
            if (pl.position() > 0) break;
            struct timespec ts{ 0, 2 * 1000 * 1000 }; nanosleep(&ts, nullptr);
        }
        const int posAfter = pl.position();
        CHECK(posAfter > 0 && posAfter < 4096, "play after stop restarts from the beginning");

        // SEEK в середину (1 с) — позиция скакнула туда, звук идёт оттуда.
        pl.seek(rate);
        CHECK(pl.position() == rate, "seek sets position");
        float peak = 0.0f;
        for (int i = 0; i < 100; ++i) {
            auto l = renderBlock(pl, 256);
            for (float v : l) peak = std::fmax(peak, std::fabs(v));
            if (peak > 0.01f) break;
            struct timespec ts{ 0, 2 * 1000 * 1000 }; nanosleep(&ts, nullptr);
        }
        CHECK(peak > 0.01f, "sound plays after seek");
        CHECK(pl.position() >= rate, "position stays >= seek point");
        pl.stop();
    }

    // 3) Бесшовное переключение: play p1 (короткий), в очередь p2.
    {
        // Короткие треки по 0.5 с — дойдём до границы быстро.
        const std::string c1 = "/tmp/mixg_pl_c1.wav";
        const std::string c2 = "/tmp/mixg_pl_c2.wav";
        writeWav(c1, 2, rate, rate / 2, 440.0, 0.5);
        writeWav(c2, 2, rate, rate / 2, 880.0, 0.5);

        Player pl;
        std::string err;
        CHECK(pl.loadAndPlay(c1, err), "loadAndPlay c1");
        pl.setNextTrack(c2, 1);
        CHECK(pl.nextIndex() == 1, "next index set");

        // Ждём, пока оба трека декодируются (кольцо вмещает 2×0.5 c,
        // но можно и чуть дольше — ждём streamDone текущего).
        for (int i = 0; i < 300 && !pl.streamDone(); ++i) {
            struct timespec ts{ 0, 10 * 1000 * 1000 }; nanosleep(&ts, nullptr);
        }
        // Проигрываем: первый трек 0.5 c = 24000 кадров, затем должен идти
        // второй без паузы. Проиграем ~0.6 c (блоками по 512) и проверим, что
        // после границы (кадр 24000) звук НЕ пропадает.
        int silentAfterBoundary = 0;
        const int block = 512;
        const int total = 30000;   // > 24000 → за границей
        std::vector<int> peakPerBlock;
        for (int pos = 0, nb = 0; pos < total; pos += block, ++nb) {
            auto l = renderBlock(pl, block);
            float peak = 0.0f;
            for (float v : l) peak = std::fmax(peak, std::fabs(v));
            if (pos >= rate / 2 && pos < rate / 2 + 8 * block) {
                if (peak < 0.01f) ++silentAfterBoundary;
            }
            peakPerBlock.push_back(peak > 0.01f ? 1 : 0);
            // Control-loop (в тесте эмулируем): обновление метаданных/очереди
            // после бесшовного переключения на следующий трек.
            pl.syncMetaAfterSwitch();
            struct timespec ts{ 0, 2 * 1000 * 1000 }; nanosleep(&ts, nullptr);
        }
        CHECK(silentAfterBoundary == 0, "no gap at track boundary (seamless switch)");
        // Индекс следующего сдвинулся/снят после переключения на второй трек
        // (очередь состояла из 1 трека → после перехода nextIndex == -1).
        CHECK(pl.nextIndex() == -1, "queue advanced after switch");
    }

    // 4) Плейлист в памяти: все треки декодируются в RAM, переход по autoPlay.
    {
        const std::string m1 = "/tmp/mixg_pl_m1.wav";
        const std::string m2 = "/tmp/mixg_pl_m2.wav";
        writeWav(m1, 2, rate, rate / 2, 440.0, 0.5);   // 0.5 c
        writeWav(m2, 2, rate, rate / 2, 880.0, 0.5);   // 0.5 c

        Player pl;
        std::vector<Player::PlayerTrack> tracks = {
            { m1, 0, false },
            { m2, 1, true },    // при переходе на 2-й — продолжать играть
        };
        pl.loadPlaylistInMemory(tracks);
        CHECK(pl.inPlaylistMode(), "playlist mode on");
        CHECK(pl.playlistCount() == 2, "playlist size 2");
        CHECK(pl.playlistIndex() == 0, "first valid track selected");
        CHECK(!pl.playing(), "select playlist -> stop (not playing)");
        // Ждём декодирования всего плейлиста.
        for (int i = 0; i < 500 && pl.playlistReadyCount() < 2; ++i) {
            struct timespec ts{ 0, 10 * 1000 * 1000 }; nanosleep(&ts, nullptr);
        }
        CHECK(pl.playlistReadyCount() == 2, "all playlist tracks decoded to memory");

        pl.seek(0); pl.play();
        // Проиграть 0.62 c: 0.5 c первого + за границей — должен идти второй без паузы.
        int silentAfterBoundary = 0;
        const int block = 512;
        for (int pos = 0; pos < 30000; pos += block) {
            auto l = renderBlock(pl, block);
            float peak = 0.0f;
            for (float v : l) peak = std::fmax(peak, std::fabs(v));
            if (pos >= rate / 2 && pos < rate / 2 + 8 * block && peak < 0.01f) ++silentAfterBoundary;
        }
        CHECK(silentAfterBoundary == 0, "memory playlist: seamless switch by autoPlay");
        CHECK(pl.currentIndex() == 1, "memory playlist: currentIndex advanced to 1");
        CHECK(pl.playing(), "memory playlist: still playing after autoPlay switch");
    }

    // 4b) autoPlay=false у следующего — останавливается на нём (позиция 0).
    {
        const std::string m1 = "/tmp/mixg_pl_m1.wav";
        const std::string m2 = "/tmp/mixg_pl_m2.wav";
        Player pl;
        std::vector<Player::PlayerTrack> tracks = {
            { m1, 0, false },
            { m2, 1, false },   // autoPlay=false
        };
        pl.loadPlaylistInMemory(tracks);
        for (int i = 0; i < 500 && pl.playlistReadyCount() < 2; ++i) {
            struct timespec ts{ 0, 10 * 1000 * 1000 }; nanosleep(&ts, nullptr);
        }
        pl.seek(0); pl.play();
        const int block = 512;
        for (int pos = 0; pos < 26000; pos += block) renderBlock(pl, block);
        CHECK(pl.currentIndex() == 1, "autoPlay=false: moved to next track");
        CHECK(!pl.playing(), "autoPlay=false: stopped on next track");
        CHECK(pl.position() == 0, "autoPlay=false: position 0 of next track");
    }

    // 4c) selectPlaylistTrack: сброс на 0, не играет; loop — зацикливает трек.
    {
        const std::string m1 = "/tmp/mixg_pl_m1.wav";
        const std::string m2 = "/tmp/mixg_pl_m2.wav";
        Player pl;
        pl.loadPlaylistInMemory({ { m1, 0, false }, { m2, 1, false } });
        for (int i = 0; i < 500 && pl.playlistReadyCount() < 2; ++i) {
            struct timespec ts{ 0, 10 * 1000 * 1000 }; nanosleep(&ts, nullptr);
        }
        CHECK(pl.selectPlaylistTrack(1), "select track 1");
        CHECK(pl.playlistIndex() == 1 && !pl.playing() && pl.position() == 0, "select: pos 0, stop");
        pl.setLoop(true);
        pl.play();
        const int block = 512;
        for (int pos = 0; pos < rate / 2 + 4096; pos += block) renderBlock(pl, block);
        CHECK(pl.playlistIndex() == 1, "loop: stays on same track");
        CHECK(pl.playing(), "loop: keeps playing");
    }

    // 5) Кэш пиков (A) + патчинг каналов трека в том же .pk:
    //    v2 — peaks + секция патчинга; каждый трек хранит свой патчинг;
    //    перезапись пиков не теряет патчинг.
    {
        // Тестовый каталог: .peaks кладётся в /tmp/mixg_peaks_test.
        setenv("MIXG_PEAKS_DIR", "/tmp/mixg_peaks_test", 1);
        std::vector<std::vector<float>> big(2, std::vector<float>(kPlayerWaveBins, 0.0f));
        big[0][0] = 0.1f; big[0][1] = 0.2f; big[0][2] = 0.3f;
        big[1][0] = 0.4f; big[1][1] = 0.5f; big[1][2] = 0.6f;
        Player::savePeaksCache(p1, 2, big);
        std::vector<std::vector<float>> pk;
        CHECK(Player::loadPeaksCache(p1, 2, pk), "peaks cache round-trip (v2)");
        CHECK(pk.size() == 2 && pk[0].size() == kPlayerWaveBins, "peaks cache shape");
        CHECK(pk.size() == 2 && std::fabs(pk[0][0] - 0.1f) < 1e-4f && std::fabs(pk[1][2] - 0.6f) < 1e-4f,
              "peaks cache values");

        // Патчинг трека: канал 0 → strip 2, канал 1 → R стерео strip 1 (-2).
        const std::vector<int> pat = { 2, -2 };
        Player::savePatchCache(p1, 2, pat);
        std::vector<int> rd;
        CHECK(Player::loadPatchCache(p1, 2, rd), "patch cache round-trip");
        CHECK(rd == pat, "patch cache values");

        // Пики после сохранения патчинга всё ещё на месте.
        pk.clear();
        CHECK(Player::loadPeaksCache(p1, 2, pk) && std::fabs(pk[0][1] - 0.2f) < 1e-4f,
              "patch save keeps peaks");
        // Перезапись пиков не теряет патчинг.
        std::vector<std::vector<float>> big2(2, std::vector<float>(kPlayerWaveBins, 0.0f));
        big2[0][0] = 0.7f; big2[0][1] = 0.8f; big2[1][0] = 0.9f; big2[1][1] = 1.0f;
        Player::savePeaksCache(p1, 2, big2);
        rd.clear();
        CHECK(Player::loadPatchCache(p1, 2, rd) && rd == pat, "peaks rewrite keeps patch");
        pk.clear();
        CHECK(Player::loadPeaksCache(p1, 2, pk) && std::fabs(pk[0][0] - 0.7f) < 1e-4f, "peaks rewrite values");

        // Второй трек имеет свой патчинг (индивидуально для каждого трека).
        CHECK(!Player::loadPatchCache(p2, 2, rd), "track 2 has no patch yet");
        const std::vector<int> pat2 = { -1, 0 };
        Player::savePatchCache(p2, 2, pat2);
        rd.clear();
        CHECK(Player::loadPatchCache(p2, 2, rd) && rd == pat2, "track 2 own patch");
        rd.clear();
        CHECK(Player::loadPatchCache(p1, 2, rd) && rd == pat, "track 1 patch unaffected by track 2");

        // Микшер каналов трека (gain/mute/solo) в том же .pk (v3): индивидуально
        // для трека; сохраняется вместе с патчингом; атомики Player.
        {
            std::vector<Player::TrackMixChannel> mix(2);
            mix[0] = { 0.5f, true, false };
            mix[1] = { 1.25f, false, true };
            Player::saveMixCache(p1, 2, mix);
            std::vector<Player::TrackMixChannel> rmix;
            CHECK(Player::loadMixCache(p1, 2, rmix), "mix cache round-trip");
            CHECK(rmix.size() == 2 && std::fabs(rmix[0].gain - 0.5f) < 1e-4f && rmix[0].mute &&
                  std::fabs(rmix[1].gain - 1.25f) < 1e-4f && rmix[1].solo && !rmix[1].mute,
                  "mix cache values");
            // Перезапись патчинга/пиков не теряет mix.
            const std::vector<int> patM = { 2, -2 };
            Player::savePatchCache(p1, 2, patM);
            std::vector<std::vector<float>> pm;
            if (Player::loadPeaksCache(p1, 2, pm)) Player::savePeaksCache(p1, 2, pm);
            rmix.clear();
            CHECK(Player::loadMixCache(p1, 2, rmix) && rmix.size() == 2 &&
                  std::fabs(rmix[0].gain - 0.5f) < 1e-4f && rmix[0].mute && rmix[1].solo,
                  "mix survives patch/peaks rewrite");

            // player state: setChannelMix → saveTrackMixForPath → applyTrackStateForPath.
            Player plm;
            std::string err;
            CHECK(plm.load(p1, err), "load for mix state");
            plm.setChannelMix(0, 0.0f, true, false);
            plm.setChannelMix(1, 2.0f, false, true);
            const std::vector<Player::TrackMixChannel> curMix = {
                { 0.0f, true, false }, { 2.0f, false, true }
            };
            plm.saveTrackMixForPath(p1, 2, curMix);
            plm.resetChannelMix();
            CHECK(plm.channelGain(0) == 1.0f && !plm.channelMute(0), "mix reset");
            CHECK(plm.applyTrackStateForPath(p1), "applyTrackStateForPath");
            CHECK(plm.channelGain(0) == 0.0f && plm.channelMute(0) &&
                  plm.channelGain(1) == 2.0f && plm.channelSolo(1) && !plm.channelMute(1),
                  "mix applied from track state");
            // Свой mix у второго трека (не пересекается с первым).
            const std::vector<Player::TrackMixChannel> curMix2 = {
                { 3.0f, false, false }, { 0.25f, false, false }
            };
            plm.saveTrackMixForPath(p2, 2, curMix2);
            plm.resetChannelMix();
            CHECK(plm.applyTrackStateForPath(p1) && plm.channelGain(1) == 2.0f, "p1 mix independent");
            CHECK(plm.applyTrackStateForPath(p2) && plm.channelGain(0) == 3.0f, "p2 mix independent");
        }

        // БАГ-РЕГРЕСС: патчинг сохранили ДО того, как посчитались пики (кэш
        // создан с нулевыми пиками). Такой кэш пиков невалиден — перед
        // декодированием (haveCache=false) пики должны пересчитаться, а не
        // остаться пустыми навсегда (волна «пропала»).
        {
            const std::string pZero = p1 + "_zero";
            writeWav(pZero, 2, rate, rate / 2, 440.0, 0.5);
            // 1) сохранили патч, не имея пиков (файл .pk с нулевыми пиками)
            Player::savePatchCache(pZero, 2, { 3, -2 });
            // 2) пики как кэш НЕ считаются валидными (иначе волна не пересчитается)
            std::vector<std::vector<float>> zpk;
            CHECK(!Player::loadPeaksCache(pZero, 2, zpk), "zero-peaks cache is invalid (recompute)");
            // 3) патчинг при этом сохраняется
            std::vector<int> zrd;
            const std::vector<int> zpat = { 3, -2 };
            CHECK(Player::loadPatchCache(pZero, 2, zrd) && zrd == zpat,
                  "patch survives zero-peaks cache");
            // 4) после пересчёта пиков (как делает декодер) кэш валиден и патч на месте
            std::vector<std::vector<float>> zpk2(2, std::vector<float>(kPlayerWaveBins, 0.0f));
            zpk2[0][0] = 0.5f; zpk2[1][kPlayerWaveBins - 1] = 0.25f;
            Player::savePeaksCache(pZero, 2, zpk2);
            zpk.clear();
            CHECK(Player::loadPeaksCache(pZero, 2, zpk) && std::fabs(zpk[0][0] - 0.5f) < 1e-4f,
                  "recomputed peaks are cached");
            zrd.clear();
            CHECK(Player::loadPatchCache(pZero, 2, zrd) && zrd == zpat,
                  "patch kept after peaks recompute");
        }

        // Патчинг текущего трека через Player (trackPatch / saveTrackPatch).
        Player pl;
        std::string err;
        CHECK(pl.load(p1, err), "load p1 for track patch");
        std::vector<int> fromCur;
        CHECK(pl.trackPatchForPath(p1, fromCur) && fromCur == pat, "trackPatchForPath p1");
        CHECK(pl.trackPatchForPath(p2, fromCur) && fromCur == pat2, "trackPatchForPath p2");
        pl.saveTrackPatch({ 5, 6 });
        fromCur.clear();
        CHECK(pl.trackPatchForPath(p1, fromCur) && (fromCur == std::vector<int>{ 5, 6 }),
              "saveTrackPatch p1 updates only p1");
        fromCur.clear();
        CHECK(pl.trackPatchForPath(p2, fromCur) && fromCur == pat2, "saveTrackPatch p1 does not touch p2");
    }

    if (failures == 0) std::printf("PlayerStream: all tests passed\n");
    else std::printf("PlayerStream: %d failures\n", failures);
    return failures ? 1 : 0;
}
