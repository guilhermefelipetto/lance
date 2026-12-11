// lance.exe --selftest <dir>: records the real screen for a few seconds without any window, saves three
// clips in a row and checks them (durations, back-to-back joins, keyframes, audio), plus the CPU it cost.
#include "recorder.h"
#include <mfidl.h>
#include <mfreadwrite.h>
#include <future>
#include <shlobj.h>
#include <psapi.h>

std::wstring appFolderFor(HWND fg, const Config& cfg);

namespace {

int fails = 0;
void check(bool ok, const char* what, const std::string& detail = "") {
    if (!ok) fails++;
    logf("[%s] %s%s%s", ok ? "ok" : "FALHOU", what, detail.empty() ? "" : ": ", detail.c_str());
}

struct FileInfo {
    double duration = 0;
    int videoSamples = 0, audioSamples = 0;
    bool firstKey = false;
    double firstVideoT = -1, lastVideoT = 0;
    int w = 0, h = 0;
    bool ok = false;
};

FileInfo inspect(const std::wstring& path) {
    FileInfo fi;
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &r))) return fi;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(r->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &v))) fi.duration = v.uhVal.QuadPart / 1e7;
    PropVariantClear(&v);
    ComPtr<IMFMediaType> nt;
    if (SUCCEEDED(r->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &nt))) {
        UINT32 w = 0, h = 0;
        MFGetAttributeSize(nt.Get(), MF_MT_FRAME_SIZE, &w, &h);
        fi.w = w; fi.h = h;
    }
    // Compressed samples only (no decoding): native types stay selected.
    for (;;) {
        DWORD idx = 0, flags = 0;
        LONGLONG t = 0;
        ComPtr<IMFSample> s;
        if (FAILED(r->ReadSample((DWORD)MF_SOURCE_READER_ANY_STREAM, 0, &idx, &flags, &t, &s))) break;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!s) continue;
        ComPtr<IMFMediaType> mt;
        r->GetCurrentMediaType(idx, &mt);
        GUID major{};
        if (mt) mt->GetGUID(MF_MT_MAJOR_TYPE, &major);
        if (major == MFMediaType_Video) {
            if (fi.videoSamples == 0) {
                fi.firstKey = MFGetAttributeUINT32(s.Get(), MFSampleExtension_CleanPoint, 0) != 0;
                fi.firstVideoT = t / 1e7;
            }
            fi.lastVideoT = t / 1e7;
            fi.videoSamples++;
        } else if (major == MFMediaType_Audio) {
            fi.audioSamples++;
        }
    }
    fi.ok = fi.videoSamples > 0;
    return fi;
}

double cpuSeconds() {
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    auto f = [](FILETIME t) { return (((unsigned long long)t.dwHighDateTime << 32) | t.dwLowDateTime) / 1e7; };
    return f(k) + f(u);
}

ClipResult clipAndWait(Recorder& rec, const wchar_t* name) {
    std::promise<ClipResult> p;
    auto fut = p.get_future();
    rec.clip(name, [&p](const ClipResult& r) { p.set_value(r); });
    if (fut.wait_for(std::chrono::seconds(15)) != std::future_status::ready) {
        ClipResult r;
        r.error = "timeout";
        return r;
    }
    return fut.get();
}

}  // namespace

int runSelftest(const std::wstring& dir) {
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    logInit(dir + L"\\selftest.log");
    Config cfg;
    cfg.load(dir + L"\\selftest.ini");   // defaults (written on first run), editable to test other settings
    cfg.folder = dir + L"\\clipes";
    cfg.minutes = 0.5;
    logf("selftest: %s", narrow(dir).c_str());
    {
        Config real;
        real.load(exeDir() + L"\\lance.ini");
        logf("janela em foco agora iria pra pasta: %s", narrow(appFolderFor(GetForegroundWindow(), real)).c_str());
    }

    Recorder rec;
    rec.fakeCursor = GetEnvironmentVariableA("LANCE_FAKECURSOR", nullptr, 0) != 0;
    std::string err;
    double cpu0 = cpuSeconds(), w0 = nowSec();
    rec.start(cfg, err);
    Sleep(8000);
    auto s1 = rec.stats();
    check(s1.error.empty(), "captura + encoder rodando", s1.error.empty() ? s1.encoder + " / " + s1.monitor : s1.error);
    ClipResult a = clipAndWait(rec, L"Selftest");
    Sleep(4000);
    ClipResult b = clipAndWait(rec, L"Selftest");
    Sleep(300);
    ClipResult c = clipAndWait(rec, L"Selftest Outro");
    double cpu = cpuSeconds() - cpu0, wall = nowSec() - w0;
    auto s = rec.stats();
    rec.stop();

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    logf("stats: %dx%d %d fps, %lld frames, %lld perdidos, %lld reaberturas da captura, conversao %.3f ms/frame",
         s.width, s.height, s.fps, s.frames, s.drops, s.lost, s.convertMs);
    logf("stats: cursor: %lld formatos recebidos (tipo %d), %lld atualizacoes de posicao, desenhado em %lld frames, visivel agora %d",
         s.cursorShapes, s.cursorType, s.cursorMoves, s.cursorDraws, (int)s.cursorVisible);
    logf("stats: perdidos por atraso do sistema %lld, encoder ocupado %lld, sem textura livre %lld; fila maxima %d frames", s.dropLate, s.dropEncoder, s.dropSlot, s.maxQueue);
    logf("stats: buffer %.1f s / %.1f MB, encoder %.0f kbps, qualidade %d, audio %s (%s)", s.bufferedSec, s.bufferMB, s.kbps,
         s.quality, s.audioOn ? "ligado" : "desligado", s.audioDevice.c_str());
    logf("stats: CPU %.2f s em %.1f s = %.1f%% de um nucleo (%.2f%% do PC com %lu threads)", cpu, wall, cpu / wall * 100,
         cpu / wall * 100 / si.dwNumberOfProcessors, si.dwNumberOfProcessors);
    check(s.frames > 0 && s.drops <= s.frames / 50, "frames perdidos <= 2%",
          std::to_string(s.drops) + " de " + std::to_string(s.frames + s.drops));

    check(a.ok, "clipe 1 salvo", a.ok ? narrow(a.path) : a.error);
    check(b.ok, "clipe 2 salvo", b.ok ? narrow(b.path) : b.error);
    check(c.ok, "clipe 3 salvo (pasta de outro app)", c.ok ? narrow(c.path) : c.error);
    if (!a.ok || !b.ok || !c.ok) return fails;
    char d[160];
    snprintf(d, sizeof d, "%.2f s", a.seconds);
    check(a.seconds > 7 && a.seconds < 9.5, "clipe 1 pega desde o inicio (~8 s)", d);
    snprintf(d, sizeof d, "%.2f s", b.seconds);
    check(b.seconds > 3.8 && b.seconds < 4.6, "clipe 2 pega so desde o clipe 1 (~4 s)", d);
    check(b.joined, "clipe 2 comeca exatamente onde o 1 terminou");
    check(c.joined && c.seconds < 1.0, "clipe 3 (logo em seguida) e curto e emendado", std::to_string(c.seconds) + " s");
    check(c.path.find(L"\\Selftest Outro\\") != std::wstring::npos, "clipe 3 na pasta do outro app");

    for (auto* r : {&a, &b, &c}) {
        FileInfo fi = inspect(r->path);
        snprintf(d, sizeof d, "%dx%d, %.2f s, %d frames, %d pacotes de audio, primeiro frame %s em %.3f s, %.1f MB (%.1f Mbps)",
                 fi.w, fi.h, fi.duration, fi.videoSamples, fi.audioSamples, fi.firstKey ? "keyframe" : "NAO keyframe",
                 fi.firstVideoT, r->bytes / 1048576.0, r->bytes * 8.0 / 1e6 / std::max(0.01, r->seconds));
        check(fi.ok && fi.firstKey && std::abs(fi.firstVideoT) < 0.02 && std::abs(fi.duration - r->seconds) < 0.15 &&
                  (!cfg.audio || fi.audioSamples > 0),
              ("arquivo " + narrow(r->path.substr(r->path.find_last_of(L'\\') + 1))).c_str(), d);
    }
    logf("selftest: %s (%d falhas)", fails ? "FALHOU" : "OK", fails);
    return fails;
}

// lance.exe --soak <dir> <seconds>: records for a long time with a 30 s buffer and logs the process memory,
// to catch leaks. LANCE_NOAUDIO=1 / LANCE_NOCURSOR=1 turn parts off to find which one leaks.
int runSoak(const std::wstring& dir, int seconds) {
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    logInit(dir + L"\\soak.log");
    Config cfg;
    cfg.load(dir + L"\\selftest.ini");
    cfg.folder = dir + L"\\clipes";
    cfg.minutes = 0.5;
    if (GetEnvironmentVariableA("LANCE_NOAUDIO", nullptr, 0)) cfg.audio = false;
    if (GetEnvironmentVariableA("LANCE_NOCURSOR", nullptr, 0)) cfg.cursor = false;
    logf("soak: %d s, audio %d, cursor %d", seconds, (int)cfg.audio, (int)cfg.cursor);
    Recorder rec;
    std::string err;
    rec.start(cfg, err);
    double w0 = nowSec();
    double firstMB = -1, firstT = 0;
    // LANCE_JUMP=1: at 40 s the clock jumps 10 h ahead, like a PC waking from sleep.
    bool jump = GetEnvironmentVariableA("LANCE_JUMP", nullptr, 0) != 0, jumped = false;
    double real0 = w0;
    while (nowSec() - gClockOffset - real0 < seconds) {
        Sleep(10000);
        if (jump && !jumped && nowSec() - w0 >= 40) { gClockOffset += 36000; w0 += 36000; jumped = true; logf("soak: relogio +10 h"); }
        PROCESS_MEMORY_COUNTERS_EX pm{};
        GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm);
        double priv = pm.PrivateUsage / 1048576.0, t = nowSec() - w0;
        auto s = rec.stats();
        if (t > 60 && firstMB < 0) { firstMB = priv; firstT = t; }   // after the buffer filled up
        double slope = firstMB >= 0 && t > firstT ? (priv - firstMB) / ((t - firstT) / 60) : 0;
        logf("soak: %4.0f s  privada %.1f MB  ws %.1f MB  buffer %.1f s / %.1f MB  frames %lld  %s%.2f MB/min",
             t, priv, pm.WorkingSetSize / 1048576.0, s.bufferedSec, s.bufferMB, s.frames,
             firstMB >= 0 ? "tendencia " : "", slope);
    }
    ClipResult c = clipAndWait(rec, L"Soak");
    rec.stop();
    check(c.ok, "clipe no fim", c.ok ? narrow(c.path) : c.error);
    if (c.ok) {
        FileInfo fi = inspect(c.path);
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
