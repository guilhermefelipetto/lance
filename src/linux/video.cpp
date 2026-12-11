// VideoSource for Linux: desktop portal -> PipeWire frames (shared memory) -> NVENC.
#include "core/backend.h"
#include "portal.h"
#include "pwvideo.h"
#include "nvenc.h"

namespace {

double gRefusedUntil = 0;   // the user said no to screen sharing: don't pop the dialog again right away

class LinuxVideoSource : public VideoSource {
public:
    bool open(const Config& cfg, VideoInfo& info, std::string& err) override {
        if (nowSec() < gRefusedUntil) { err = "compartilhamento de tela recusado (tenta de novo em 1 min)"; return false; }
        ScreenCast::Result r;
        if (!portal.start(cfg.cursor, keepGoing, r, err)) {
            if (r.cancelled) gRefusedUntil = nowSec() + 60;
            return false;
        }
        if (!pw.start(r.fd, r.node, cfg.fps, err)) return false;
        bool rgba = false;
        if (!pw.waitFormat(5.0, W, H, rgba, err)) return false;
        W &= ~1;
        H &= ~1;
        if (cfg.height > 0 && cfg.height < H) logf("video: 'altura' ainda nao funciona no Linux, gravando %dx%d", W, H);
        fps = cfg.fps;
        int capKbps = cfg.capMbps > 0 ? (int)(cfg.capMbps * 1000) : (int)((double)W * H * fps * 0.2 / 1000);
        if (!enc.init(W, H, fps, cfg.quality, capKbps, rgba, err)) return false;
        info.width = W; info.height = H; info.fps = fps;
        info.encoder = enc.name;
        info.monitor = "tela " + std::to_string(r.width) + "x" + std::to_string(r.height) + " (portal)";
        return true;
    }

    bool tick(long long pts, long long dur, const KeyQuery& key, std::vector<Packet>& out, std::string& err) override {
        if (pw.failed() || portal.closed()) { err = "a captura parou (compartilhamento de tela encerrado?)"; return false; }
        if (!pw.hasFrame()) return true;   // nothing on screen yet
        bool k = key(pts);
        double c0 = nowSec();
        bool ok = enc.encode([&](uint8_t* dst, int pitch) { return pw.copyLatest(dst, pitch, W, H); }, pts, dur, k, out, err);
        encSum += nowSec() - c0;
        encN++;
        frames++;
        return ok;
    }

    void dropQueued() override {}
    std::vector<uint8_t> sequenceHeader() override { return enc.sequenceHeader(); }

    VideoStats stats() override {
        VideoStats s;
        s.capturing = !pw.failed() && pw.hasFrame();
        s.frames = frames;
        s.convertMs = encN ? encSum / encN * 1000 : 0;
        s.kbps = enc.rateKbps;
        s.quality = enc.quality;
        s.cursorMoves = pw.frames();   // frames PipeWire sent (the screen changed)
        return s;
    }

private:
    // Order matters: the encoder goes first, then the PipeWire stream, then the portal session.
    ScreenCast portal;
    PwVideo pw;
    NvEncoder enc;
    int W = 0, H = 0, fps = 60;
    long long frames = 0, encN = 0;
    double encSum = 0;
};

}  // namespace

std::unique_ptr<VideoSource> makeVideoSource() { return std::make_unique<LinuxVideoSource>(); }
