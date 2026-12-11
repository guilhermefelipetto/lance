// lance --selftest <dir>: records the real screen for a few seconds without any window, saves three clips in a
// row and checks them (durations, back-to-back joins, keyframes, audio), plus the CPU it cost.
// lance --soak <dir> <seconds>: records for a long time with a 30 s buffer and logs the process memory, to catch
// leaks. LANCE_NOAUDIO=1 / LANCE_NOCURSOR=1 turn parts off; LANCE_JUMP=1 fakes a PC waking from 10 h of sleep.
#include "recorder.h"
#include <future>
#include <cstdlib>

namespace {

int fails = 0;
void check(bool ok, const char* what, const std::string& detail = "") {
    if (!ok) fails++;
    logf("[%s] %s%s%s", ok ? "ok" : "FALHOU", what, detail.empty() ? "" : ": ", detail.c_str());
}

bool envSet(const char* name) {
    const char* v = std::getenv(name);
    return v && *v && std::strcmp(v, "0") != 0;
}

ClipResult clipAndWait(Recorder& rec, const char* name) {
    auto p = std::make_shared<std::promise<ClipResult>>();
    auto fut = p->get_future();
    rec.clip(name, [p](const ClipResult& r) { p->set_value(r); });
    if (fut.wait_for(std::chrono::seconds(15)) != std::future_status::ready) {
        ClipResult r;
        r.error = "timeout";
        return r;
    }
    return fut.get();
}

std::string fileName(const std::string& path) { return u8str(u8path(path).filename()); }
std::string parentName(const std::string& path) { return u8str(u8path(path).parent_path().filename()); }

void sleepSec(double s) { std::this_thread::sleep_for(std::chrono::milliseconds((long long)(s * 1000))); }

}  // namespace

int runSelftest(const std::string& dir) {
    std::error_code ec;
    fs::create_directories(u8path(dir), ec);
    logInit(u8str(u8path(dir) / "selftest.log"));
    Config cfg;
    cfg.load(u8str(u8path(dir) / "selftest.ini"));   // defaults (written on first run), editable to test other settings
    cfg.folder = u8str(u8path(dir) / "clipes");
    cfg.minutes = 0.5;
    cfg.testFakeCursor = envSet("LANCE_FAKECURSOR");
    logf("selftest: %s", dir.c_str());
    logf("janela em foco agora iria pra pasta: %s", focusedFolderNow().c_str());

    Recorder rec;
    std::string err;
    rec.start(cfg, err);
    // The 8 s count from when frames flow: on Linux the first run waits for the screen-sharing dialog.
    for (double t = nowSec(); nowSec() - t < 120;) {
        auto s0 = rec.stats();
        if (s0.bufferedSec > 0) break;
        sleepSec(0.1);
    }
    ProcStats p0 = procStats();
    double w0 = nowSec();
    sleepSec(8);
    auto s1 = rec.stats();
    check(s1.error.empty(), "captura + encoder rodando", s1.error.empty() ? s1.encoder + " / " + s1.monitor : s1.error);
    ClipResult a = clipAndWait(rec, "Selftest");
    sleepSec(4);
    ClipResult b = clipAndWait(rec, "Selftest");
    sleepSec(0.3);
    ClipResult c = clipAndWait(rec, "Selftest Outro");
    ProcStats p1 = procStats();
    double cpu = p1.cpuSec - p0.cpuSec, wall = nowSec() - w0;
    auto s = rec.stats();
    rec.stop();

    logf("stats: %dx%d %d fps, %lld frames, %lld perdidos, %lld reaberturas da captura, conversao %.3f ms/frame",
         s.width, s.height, s.fps, s.frames, s.drops, s.lost, s.convertMs);
    logf("stats: cursor: %lld formatos recebidos (tipo %d), %lld atualizacoes de posicao, desenhado em %lld frames, visivel agora %d",
         s.cursorShapes, s.cursorType, s.cursorMoves, s.cursorDraws, (int)s.cursorVisible);
    logf("stats: perdidos por atraso do sistema %lld, encoder ocupado %lld, sem textura livre %lld; fila maxima %d frames",
         s.dropLate, s.dropEncoder, s.dropSlot, s.maxQueue);
    logf("stats: buffer %.1f s / %.1f MB, encoder %.0f kbps, qualidade %d, audio %s (%s)", s.bufferedSec, s.bufferMB, s.kbps,
         s.quality, s.audioOn ? "ligado" : "desligado", s.audioDevice.c_str());
    logf("stats: CPU %.2f s em %.1f s = %.1f%% de um nucleo (%.2f%% do PC com %d threads), memoria %.0f MB", cpu, wall,
         cpu / wall * 100, cpu / wall * 100 / p1.cpus, p1.cpus, p1.privateMB);
    check(s.frames > 0 && s.drops <= s.frames / 50, "frames perdidos <= 2%",
          std::to_string(s.drops) + " de " + std::to_string(s.frames + s.drops));

    check(a.ok, "clipe 1 salvo", a.ok ? a.path : a.error);
    check(b.ok, "clipe 2 salvo", b.ok ? b.path : b.error);
    check(c.ok, "clipe 3 salvo (pasta de outro app)", c.ok ? c.path : c.error);
    if (!a.ok || !b.ok || !c.ok) {
        logf("selftest: FALHOU (%d falhas)", fails);
        return fails;
    }
    char d[200];
    snprintf(d, sizeof d, "%.2f s", a.seconds);
    check(a.seconds > 7 && a.seconds < 9.5, "clipe 1 pega desde o inicio (~8 s)", d);
    snprintf(d, sizeof d, "%.2f s", b.seconds);
    check(b.seconds > 3.8 && b.seconds < 4.6, "clipe 2 pega so desde o clipe 1 (~4 s)", d);
    check(b.joined, "clipe 2 comeca exatamente onde o 1 terminou");
    check(c.joined && c.seconds < 1.0, "clipe 3 (logo em seguida) e curto e emendado", std::to_string(c.seconds) + " s");
    check(parentName(c.path) == "Selftest Outro", "clipe 3 na pasta do outro app");

    for (auto* r : {&a, &b, &c}) {
        Mp4Info fi = inspectMp4(r->path);
        snprintf(d, sizeof d, "%dx%d, %.2f s, %d frames, %d pacotes de audio, primeiro frame %s em %.3f s, %.1f MB (%.1f Mbps)",
                 fi.w, fi.h, fi.duration, fi.videoSamples, fi.audioSamples, fi.firstKey ? "keyframe" : "NAO keyframe",
                 fi.firstVideoT, r->bytes / 1048576.0, r->bytes * 8.0 / 1e6 / std::max(0.01, r->seconds));
        check(fi.ok && fi.firstKey && std::abs(fi.firstVideoT) < 0.02 && std::abs(fi.duration - r->seconds) < 0.15 &&
                  (!cfg.audio || fi.audioSamples > 0),
              ("arquivo " + fileName(r->path)).c_str(), d);
    }
    logf("selftest: %s (%d falhas)", fails ? "FALHOU" : "OK", fails);
    return fails;
}

int runSoak(const std::string& dir, int seconds) {
    std::error_code ec;
    fs::create_directories(u8path(dir), ec);
    logInit(u8str(u8path(dir) / "soak.log"));
    Config cfg;
    cfg.load(u8str(u8path(dir) / "selftest.ini"));
    cfg.folder = u8str(u8path(dir) / "clipes");
    cfg.minutes = 0.5;
    if (envSet("LANCE_NOAUDIO")) cfg.audio = false;
    if (envSet("LANCE_NOCURSOR")) cfg.cursor = false;
    logf("soak: %d s, audio %d, cursor %d", seconds, (int)cfg.audio, (int)cfg.cursor);
    Recorder rec;
    std::string err;
    rec.start(cfg, err);
    double w0 = nowSec(), real0 = w0;
    double firstMB = -1, firstT = 0;
    // LANCE_JUMP=1: at 40 s the clock jumps 10 h ahead, like a PC waking from sleep.
    bool jump = envSet("LANCE_JUMP"), jumped = false;
    while (nowSec() - gClockOffset - real0 < seconds) {
        sleepSec(10);
        if (jump && !jumped && nowSec() - w0 >= 40) { gClockOffset += 36000; w0 += 36000; jumped = true; logf("soak: relogio +10 h"); }
        ProcStats ps = procStats();
        double t = nowSec() - w0;
        auto s = rec.stats();
        if (t > 60 && firstMB < 0) { firstMB = ps.privateMB; firstT = t; }   // after the buffer filled up
        double slope = firstMB >= 0 && t > firstT ? (ps.privateMB - firstMB) / ((t - firstT) / 60) : 0;
        logf("soak: %4.0f s  privada %.1f MB  ws %.1f MB  buffer %.1f s / %.1f MB  frames %lld  %s%.2f MB/min", t,
             ps.privateMB, ps.residentMB, s.bufferedSec, s.bufferMB, s.frames, firstMB >= 0 ? "tendencia " : "", slope);
    }
    ClipResult c = clipAndWait(rec, "Soak");
    rec.stop();
    check(c.ok, "clipe no fim", c.ok ? c.path : c.error);
    if (c.ok) {
        Mp4Info fi = inspectMp4(c.path);
        char d[200];
        snprintf(d, sizeof d, "%.2f s (clipe diz %.2f s), %d frames, %d pacotes de audio, primeiro frame %s em %.3f s",
                 fi.duration, c.seconds, fi.videoSamples, fi.audioSamples, fi.firstKey ? "keyframe" : "NAO keyframe", fi.firstVideoT);
        check(fi.ok && fi.firstKey && std::abs(fi.duration - c.seconds) < 0.15 && c.seconds < cfg.minutes * 60 + 3 &&
                  (!cfg.audio || fi.audioSamples > (int)(c.seconds * 40)),
              "arquivo do clipe", d);
    }
    logf("soak: fim (%d falhas)", fails);
    return fails;
}
