#include "recorder.h"
#include "capture.h"
#include "audio.h"
#include "mux.h"
#include <shlobj.h>

bool Recorder::start(const Config& c, std::string& err) {
    stop();
    cfg = c;
    t0 = nowSec();
    {
        std::lock_guard<std::mutex> lk(mx);
        vq.clear(); aq.clear(); vBytes = aBytes = 0;
        pendingCut.clear(); toSave.clear();
        lastCut = -1;
        st = Stats{};
        st.running = true;
    }
    stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    running = true;
    vThread = std::thread([this] { videoLoop(); });
    if (cfg.audio) aThread = std::thread([this] { audioLoop(); });
    sThread = std::thread([this] { saveLoop(); });
    (void)err;
    return true;
}

void Recorder::stop() {
    if (!running && !vThread.joinable()) return;
    running = false;
    if (stopEvent) SetEvent(stopEvent);
    cv.notify_all();
    if (vThread.joinable()) vThread.join();
    if (aThread.joinable()) aThread.join();
    if (sThread.joinable()) sThread.join();
    if (stopEvent) { CloseHandle(stopEvent); stopEvent = nullptr; }
    std::lock_guard<std::mutex> lk(mx);
    st.running = false;
}

void Recorder::clip(const std::wstring& folder, Done done) {
    Job j;
    j.folder = folder;
    j.done = std::move(done);
    j.asked = nowSec();
    if (!running) {
        ClipResult r;
        r.error = "gravacao parada";
        j.done(r);
        return;
    }
    std::lock_guard<std::mutex> lk(mx);
    pendingCut.push_back(std::move(j));
}

Recorder::Stats Recorder::stats() {
    std::lock_guard<std::mutex> lk(mx);
    Stats s = st;
    if (vq.size() > 1) s.bufferedSec = (vq.back()->pts - vq.front()->pts) / 1e7;
    s.bufferMB = (vBytes + aBytes) / 1048576.0;
    return s;
}

// Drops what is older than the buffer, always keeping a keyframe at the start.
void Recorder::trim() {
    if (vq.empty()) return;
    long long keep = vq.back()->pts - (long long)(cfg.minutes * 60 * 1e7) - 20000000LL;
    size_t lastKey = 0;
    bool found = false;
    for (size_t i = 0; i < vq.size() && vq[i]->pts <= keep; i++)
        if (vq[i]->key) { lastKey = i; found = true; }
    if (found)
        for (size_t i = 0; i < lastKey; i++) { vBytes -= vq.front()->data.size(); vq.pop_front(); }
    long long aKeep = vq.front()->pts - 10000000LL;
    while (!aq.empty() && aq.front()->pts < aKeep) { aBytes -= aq.front()->data.size(); aq.pop_front(); }
}

static void waitUntil(HANDLE timer, HANDLE stop, double target) {
    double d = target - nowSec();
    if (d <= 0) return;
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)(d * 1e7);
    SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
    HANDLE hs[2] = {timer, stop};
    WaitForMultipleObjects(2, hs, FALSE, INFINITE);
}

void Recorder::videoLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    const int fps = cfg.fps;
    auto fail = [&](const std::string& e) {
        logf("video: %s", e.c_str());
        { std::lock_guard<std::mutex> lk(mx); st.error = e; st.capturing = false; }
        WaitForSingleObject(stopEvent, 2000);
    };
    while (running) {
        Capture cap;
        VideoEncoder enc;
        std::string err;
        if (!cap.init(cfg.monitor, err)) { fail(err); continue; }
        cap.drawCursor = cfg.cursor;
        cap.fakeCursor = fakeCursor;
        int W = cap.width(), H = cap.height();
        if (cfg.height > 0 && cfg.height < H) {
            W = (int)std::lround((double)W * cfg.height / H);
            H = cfg.height;
        }
        W &= ~1; H &= ~1;
        // Automatic ceiling ~0.2 bits per pixel: 1080p60 = 25 Mbps (the NVIDIA clips were 50 Mbps)
        int capKbps = cfg.capMbps > 0 ? (int)(cfg.capMbps * 1000) : (int)((double)W * H * fps * 0.2 / 1000);
        if (!enc.init(cap.device(), cap.adapterLuid(), W, H, fps, cfg.quality, capKbps, fps, err)) { fail(err); continue; }
        {
            std::lock_guard<std::mutex> lk(mx);
            vq.clear(); aq.clear(); vBytes = aBytes = 0;   // a new encoder starts a new stream
            lastCut = -1;
            seqHeader = enc.sequenceHeader();
            encW = W; encH = H;
            st.error.clear();
            st.width = W; st.height = H; st.fps = fps;
            st.encoder = enc.name;
            st.monitor = cap.monitorName();
        }
        logf("video: %s -> %dx%d @ %d fps", cap.monitorName().c_str(), W, H, fps);
        long long k = (long long)std::floor((nowSec() - t0) * fps) + 1;
        std::vector<Packet> out;
        bool broken = false;
        double convSum = 0, lastStats = nowSec();
        int convN = 0;
        long long frames = 0, drops = 0, dLate = 0, dEnc = 0, dSlot = 0;
        struct Waiting { ComPtr<ID3D11Texture2D> tex; long long pts, next; };
        std::deque<Waiting> waiting;
        size_t maxWaiting = 0;
        bool keyNext = false;
        while (running && !broken) {
            waitUntil(timer, stopEvent, t0 + (double)k / fps);
            if (!running) break;
            double now = nowSec();
            long long behind = (long long)std::floor((now - t0) * fps) - k;
            if (behind >= 2) { drops += behind; dLate += behind; k += behind; }   // fell behind (system hitch): skip ahead
            if (behind >= fps * 10) {
                // PC slept (or a very long hitch): what is buffered ends hours ago. Start a fresh buffer at a
                // keyframe so no clip spans the gap (the audio thread restarts its track the same way).
                logf("video: relogio pulou %.0f s (PC dormiu?), recomecando o buffer", (double)behind / fps);
                std::lock_guard<std::mutex> lk(mx);
                vq.clear(); vBytes = 0;
                lastCut = -1;
                keyNext = true;
                waiting.clear();
            }
            if (!cap.grab()) { err = "captura perdeu o device (driver reiniciou?)"; broken = true; break; }
            if (!enc.pump(out)) { err = "encoder parou"; broken = true; break; }
            long long pts = k * 10000000LL / fps, next = (k + 1) * 10000000LL / fps;
            if (cap.hasFrame()) {
                double c0 = nowSec();
                ID3D11Texture2D* tex = cap.convert(W, H);
                convSum += nowSec() - c0;
                convN++;
                if (tex) {
                    // The encoder asks for frames when it wants them and sometimes lags a tick behind:
                    // wait in a short queue instead of dropping. The ComPtr keeps the texture busy.
                    if (waiting.size() >= 6) { waiting.pop_front(); drops++; dEnc++; }
                    waiting.push_back({tex, pts, next});
                } else {
                    drops++;
                    dSlot++;
                }
            }
            for (int pass = 0; pass < 2 && !broken; pass++) {
                while (!waiting.empty() && enc.wantsInput() && !broken) {
                    Waiting& f = waiting.front();
                    std::vector<Job> cuts;
                    {
                        std::lock_guard<std::mutex> lk(mx);
                        cuts.swap(pendingCut);
                    }
                    // A clip request cuts here: this frame becomes a keyframe, so the next clip starts
                    // exactly where the previous one ends.
                    if (!enc.encode(f.tex.Get(), f.pts, f.next - f.pts, !cuts.empty() || keyNext)) { err = "encoder recusou um frame"; broken = true; }
                    keyNext = false;
                    frames++;
                    {
                        std::lock_guard<std::mutex> lk(mx);
                        for (auto& j : cuts) { j.cut = f.pts; toSave.push_back(std::move(j)); }
                        if (!cuts.empty()) cv.notify_all();
                    }
                    waiting.pop_front();
                }
                if (!broken && !enc.pump(out)) { err = "encoder parou"; broken = true; }
            }
            maxWaiting = std::max(maxWaiting, waiting.size());
            if (!out.empty()) {
                std::lock_guard<std::mutex> lk(mx);
                for (auto& p : out) {
                    latestVideoPts = p.pts;
                    if (vq.empty() && !p.key) continue;   // the buffer always starts at a keyframe
                    vBytes += p.data.size();
                    vq.push_back(std::make_shared<const Packet>(std::move(p)));
                }
                if (seqHeader.empty()) seqHeader = enc.sequenceHeader();
                trim();
                out.clear();
                cv.notify_all();
            }
            if (now - lastStats >= 1.0) {
                std::lock_guard<std::mutex> lk(mx);
                st.capturing = cap.duplicating() || cap.hasFrame();
                st.frames = frames; st.drops = drops; st.lost = cap.lostCount;
                st.dropLate = dLate; st.dropEncoder = dEnc; st.dropSlot = dSlot; st.maxQueue = (int)maxWaiting;
                st.cursorShapes = cap.shapeUpdates; st.cursorMoves = cap.mouseUpdates; st.cursorDraws = cap.cursorDraws;
                st.cursorType = cap.lastShapeType; st.cursorVisible = cap.cursorVisibleNow();
                st.convertMs = convN ? convSum / convN * 1000 : 0;
                st.kbps = enc.rateKbps;
                st.quality = enc.quality;
                lastStats = now;
            }
            k++;
        }
        if (broken) fail(err);
    }
    CloseHandle(timer);
    CoUninitialize();
}

void Recorder::audioLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        AudioCapture ac;
        std::string err;
        if (!ac.initEncoder(err)) {
            logf("audio: %s", err.c_str());
            CoUninitialize();
            return;
        }
        {
            std::lock_guard<std::mutex> lk(mx);
            aacType = ac.aacType();
        }
        std::vector<Packet> out;
        while (running) {
            WaitForSingleObject(stopEvent, 10);
            ac.poll(t0, out);
            std::lock_guard<std::mutex> lk(mx);
            for (auto& p : out) {
                aBytes += p.data.size();
                aq.push_back(std::make_shared<const Packet>(std::move(p)));
            }
            out.clear();
            if (vq.empty()) {   // video not running yet: keep only a few seconds
                while (aq.size() > 500) { aBytes -= aq.front()->data.size(); aq.pop_front(); }
            }
            st.audioOn = ac.deviceOpen();
            st.audioDevice = ac.deviceName;
        }
    }
    CoUninitialize();
}

void Recorder::saveLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (running) {
        std::unique_lock<std::mutex> lk(mx);
        cv.wait_for(lk, std::chrono::milliseconds(250), [&] { return !toSave.empty() || !running; });
        // Requests the video thread never got to (capture down for too long) fail instead of hanging.
        std::vector<Job> expired;
        double now = nowSec();
        for (size_t i = 0; i < pendingCut.size();)
            if (now - pendingCut[i].asked > 3) { expired.push_back(std::move(pendingCut[i])); pendingCut.erase(pendingCut.begin() + i); }
            else i++;
        if (toSave.empty() && expired.empty()) continue;
        std::vector<Job> jobs;
        jobs.swap(toSave);
        lk.unlock();
        for (auto& j : expired) {
            ClipResult r;
            r.error = "a captura nao esta rodando";
            j.done(r);
        }
        for (auto& j : jobs) save(j);
    }
    CoUninitialize();
}

static std::wstring sanitize(std::wstring s) {
    for (auto& c : s)
        if (c < 32 || wcschr(L"<>:\"/\\|?*", c)) c = L'_';
    while (!s.empty() && (s.back() == L'.' || s.back() == L' ')) s.pop_back();
    return s.empty() ? L"Outros" : s;
}

void Recorder::save(Job& j) {
    ClipResult r;
    double w0 = nowSec();
    // Frames come out in order (no B-frames): once the cut frame is out, everything before it is too.
    while (latestVideoPts < j.cut && nowSec() - w0 < 3) Sleep(5);
    if (cfg.audio) {   // audio trails the clock by ~100 ms
        for (;;) {
            long long last;
            {
                std::lock_guard<std::mutex> lk(mx);
                last = aq.empty() ? -1 : aq.back()->pts;
            }
            if (last >= j.cut - 213333 || nowSec() - w0 > 1.0) break;
            Sleep(10);
        }
    }
    std::vector<PacketRef> v, a;
    MuxVideoInfo info;
    ComPtr<IMFMediaType> aType;
    long long base = 0;
    {
        std::lock_guard<std::mutex> lk(mx);
        long long start = j.cut - (long long)(cfg.minutes * 60 * 1e7);
        if (lastCut >= 0 && lastCut > start) start = lastCut;
        size_t i0 = SIZE_MAX, firstKey = SIZE_MAX;
        for (size_t i = 0; i < vq.size() && vq[i]->pts < j.cut; i++) {
            if (!vq[i]->key) continue;
            if (firstKey == SIZE_MAX) firstKey = i;
            if (vq[i]->pts <= start) i0 = i;
            else break;
        }
        if (i0 == SIZE_MAX) i0 = firstKey;
        if (i0 != SIZE_MAX)
            for (size_t i = i0; i < vq.size() && vq[i]->pts < j.cut; i++) v.push_back(vq[i]);
        if (!v.empty()) {
            base = v.front()->pts;
            r.joined = lastCut >= 0 && base == lastCut;
            if (lastCut >= 0 && base < lastCut)
                logf("clipe: comeca %.3f s antes do fim do anterior (keyframe forcado nao veio?)", (lastCut - base) / 1e7);
            for (auto& p : aq)
                if (p->pts >= base && p->pts < j.cut) a.push_back(p);
        }
        info.width = encW; info.height = encH; info.fps = cfg.fps;
        info.seqHeader = seqHeader;
        aType = aacType;
    }
    if (v.empty()) {
        r.error = "nada gravado ainda";
        j.done(r);
        return;
    }
    std::wstring dir = cfg.baseFolder() + L"\\" + sanitize(j.folder);
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t stamp[64];
    swprintf(stamp, 64, L"%04d.%02d.%02d - %02d.%02d.%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    std::wstring stem = dir + L"\\" + sanitize(j.folder) + L" " + stamp, path = stem + L".mp4";
    for (int n = 2; GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; n++) path = stem + L" (" + std::to_wstring(n) + L").mp4";
    std::wstring tmp = path + L".part";
    double m0 = nowSec();
    if (!writeMp4(tmp, info, aType.Get(), v, a, base, r.error)) {
        DeleteFileW(tmp.c_str());
        logf("clipe: falhou: %s", r.error.c_str());
        j.done(r);
        return;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), 0)) {
        r.error = "nao consegui renomear o arquivo";
        DeleteFileW(tmp.c_str());
        j.done(r);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(mx);
        lastCut = j.cut;
    }
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa))
        r.bytes = ((long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    r.ok = true;
    r.path = path;
    r.seconds = (v.back()->pts + 10000000LL / cfg.fps - base) / 1e7;
    logf("clipe: %s (%.1f s, %.1f MB, %zu frames, %zu pacotes de audio%s), atalho->pronto %.0f ms, mux %.0f ms",
         narrow(path).c_str(), r.seconds, r.bytes / 1048576.0, v.size(), a.size(), r.joined ? ", emenda exata" : "",
         (nowSec() - j.asked) * 1000, (nowSec() - m0) * 1000);
    j.done(r);
}
