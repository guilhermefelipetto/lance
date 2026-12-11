#include "recorder.h"
#include "audiotrack.h"
#include <system_error>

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
    cv.notify_all();
    if (vThread.joinable()) vThread.join();
    if (aThread.joinable()) aThread.join();
    if (sThread.joinable()) sThread.join();
    std::lock_guard<std::mutex> lk(mx);
    st.running = false;
}

void Recorder::waitWhileRunning(double sec) {
    double until = nowSec() + sec;
    while (running && nowSec() < until) std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

void Recorder::clip(const std::string& folder, Done done) {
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

void Recorder::videoLoop() {
    platformThreadInit();
    const int fps = cfg.fps;
    auto fail = [&](const std::string& e) {
        logf("video: %s", e.c_str());
        { std::lock_guard<std::mutex> lk(mx); st.error = e; st.capturing = false; }
        waitWhileRunning(2.0);
    };
    while (running) {
        std::unique_ptr<VideoSource> src = makeVideoSource();
        src->keepGoing = &running;
        VideoInfo vi;
        std::string err;
        if (!src->open(cfg, vi, err)) { src.reset(); fail(err); continue; }
        {
            std::lock_guard<std::mutex> lk(mx);
            vq.clear(); aq.clear(); vBytes = aBytes = 0;   // a new encoder starts a new stream
            lastCut = -1;
            seqHeader = src->sequenceHeader();
            encW = vi.width; encH = vi.height;
            st.error.clear();
            st.width = vi.width; st.height = vi.height; st.fps = fps;
            st.encoder = vi.encoder;
            st.monitor = vi.monitor;
        }
        logf("video: %s -> %dx%d @ %d fps", vi.monitor.c_str(), vi.width, vi.height, fps);
        long long k = (long long)std::floor((nowSec() - t0) * fps) + 1;
        std::vector<Packet> out;
        bool broken = false;
        double lastStats = nowSec();
        long long dLate = 0;
        bool keyNext = false;
        // A clip request cuts at the next frame that goes into the encoder: that frame becomes a keyframe,
        // so the next clip starts exactly where the previous one ends.
        VideoSource::KeyQuery keyQuery = [&](long long pts) {
            std::vector<Job> cuts;
            std::lock_guard<std::mutex> lk(mx);
            cuts.swap(pendingCut);
            for (auto& j : cuts) { j.cut = pts; toSave.push_back(std::move(j)); }
            if (!cuts.empty()) cv.notify_all();
            bool key = !cuts.empty() || keyNext;
            keyNext = false;
            return key;
        };
        while (running && !broken) {
            sleepUntil(t0 + (double)k / fps);
            if (!running) break;
            double now = nowSec();
            long long behind = (long long)std::floor((now - t0) * fps) - k;
            if (behind >= 2) { dLate += behind; k += behind; }   // fell behind (system hitch): skip ahead
            if (behind >= fps * 10) {
                // PC slept (or a very long hitch): what is buffered ends hours ago. Start a fresh buffer at a
                // keyframe so no clip spans the gap (the audio track restarts the same way).
                logf("video: relogio pulou %.0f s (PC dormiu?), recomecando o buffer", (double)behind / fps);
                std::lock_guard<std::mutex> lk(mx);
                vq.clear(); vBytes = 0;
                lastCut = -1;
                keyNext = true;
                src->dropQueued();
            }
            long long pts = k * 10000000LL / fps, next = (k + 1) * 10000000LL / fps;
            if (!src->tick(pts, next - pts, keyQuery, out, err)) broken = true;
            if (!out.empty()) {
                std::lock_guard<std::mutex> lk(mx);
                for (auto& p : out) {
                    latestVideoPts = p.pts;
                    if (vq.empty() && !p.key) continue;   // the buffer always starts at a keyframe
                    vBytes += p.data.size();
                    vq.push_back(std::make_shared<const Packet>(std::move(p)));
                }
                if (seqHeader.empty()) seqHeader = src->sequenceHeader();
                trim();
                out.clear();
                cv.notify_all();
            }
            if (now - lastStats >= 1.0) {
                VideoStats vs = src->stats();
                std::lock_guard<std::mutex> lk(mx);
                st.capturing = vs.capturing;
                st.frames = vs.frames; st.lost = vs.lost;
                st.dropLate = dLate; st.dropEncoder = vs.dropEncoder; st.dropSlot = vs.dropSlot;
                st.drops = dLate + vs.dropEncoder + vs.dropSlot;
                st.maxQueue = vs.maxQueue;
                st.cursorShapes = vs.cursorShapes; st.cursorMoves = vs.cursorMoves; st.cursorDraws = vs.cursorDraws;
                st.cursorType = vs.cursorType; st.cursorVisible = vs.cursorVisible;
                st.convertMs = vs.convertMs;
                st.kbps = vs.kbps;
                st.quality = vs.quality;
                lastStats = now;
            }
            k++;
        }
        src.reset();
        if (broken) fail(err);
    }
    platformThreadExit();
}

void Recorder::audioLoop() {
    platformThreadInit();
    {
        std::unique_ptr<AacEncoder> enc = makeAacEncoder();
        std::string err;
        if (!enc->init(AudioTrack::kRate, 2, 192000, err)) {
            logf("audio: %s", err.c_str());
            platformThreadExit();
            return;
        }
        {
            std::lock_guard<std::mutex> lk(mx);
            audioFmt = enc->format();
            haveAudioFmt = true;
        }
        std::unique_ptr<AudioSource> src = makeAudioSource();
        AudioTrack track(*enc);
        std::vector<Packet> out;
        while (running) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            src->poll([&](const float* lr, size_t frames, int rate, double time) { track.add(lr, frames, rate, time, t0); });
            track.tick(nowSec(), t0, out);
            std::lock_guard<std::mutex> lk(mx);
            for (auto& p : out) {
                aBytes += p.data.size();
                aq.push_back(std::make_shared<const Packet>(std::move(p)));
            }
            out.clear();
            if (vq.empty()) {   // video not running yet: keep only a few seconds
                while (aq.size() > 500) { aBytes -= aq.front()->data.size(); aq.pop_front(); }
            }
            st.audioOn = src->deviceOpen();
            st.audioDevice = src->deviceName();
        }
    }
    platformThreadExit();
}

void Recorder::saveLoop() {
    platformThreadInit();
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
    platformThreadExit();
}

static std::string sanitize(std::string s) {
    for (auto& c : s)
        if ((unsigned char)c < 32 || strchr("<>:\"/\\|?*", c)) c = '_';
    while (!s.empty() && (s.back() == '.' || s.back() == ' ')) s.pop_back();
    return s.empty() ? "Outros" : s;
}

void Recorder::save(Job& j) {
    ClipResult r;
    double w0 = nowSec();
    // Frames come out in order (no B-frames): once the cut frame is out, everything before it is too.
    while (latestVideoPts < j.cut && nowSec() - w0 < 3) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (cfg.audio) {   // audio trails the clock by ~100 ms
        for (;;) {
            long long last;
            {
                std::lock_guard<std::mutex> lk(mx);
                last = aq.empty() ? -1 : aq.back()->pts;
            }
            if (last >= j.cut - 213333 || nowSec() - w0 > 1.0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    std::vector<PacketRef> v, a;
    MuxVideoInfo info;
    AudioFormat af;
    bool withAudioFmt = false;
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
        af = audioFmt;
        withAudioFmt = haveAudioFmt;
    }
    if (v.empty()) {
        r.error = "nada gravado ainda";
        j.done(r);
        return;
    }
    std::string name = sanitize(j.folder);
    fs::path dir = u8path(cfg.baseFolder()) / u8path(name);
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::string stem = name + " " + localStamp();
    fs::path path = dir / u8path(stem + ".mp4");
    for (int n = 2; fs::exists(path, ec); n++) path = dir / u8path(stem + " (" + std::to_string(n) + ").mp4");
    fs::path tmp = path;
    tmp += ".part";
    double m0 = nowSec();
    if (!writeMp4(u8str(tmp), info, withAudioFmt ? &af : nullptr, v, a, base, r.error)) {
        fs::remove(tmp, ec);
        logf("clipe: falhou: %s", r.error.c_str());
        j.done(r);
        return;
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        r.error = "nao consegui renomear o arquivo";
        fs::remove(tmp, ec);
        j.done(r);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(mx);
        lastCut = j.cut;
    }
    auto sz = fs::file_size(path, ec);
    r.bytes = ec ? 0 : (long long)sz;
    r.ok = true;
    r.path = u8str(path);
    r.seconds = (v.back()->pts + 10000000LL / cfg.fps - base) / 1e7;
    logf("clipe: %s (%.1f s, %.1f MB, %zu frames, %zu pacotes de audio%s), atalho->pronto %.0f ms, mux %.0f ms",
         r.path.c_str(), r.seconds, r.bytes / 1048576.0, v.size(), a.size(), r.joined ? ", emenda exata" : "",
         (nowSec() - j.asked) * 1000, (nowSec() - m0) * 1000);
    j.done(r);
}
