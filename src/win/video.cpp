// VideoSource for Windows: Desktop Duplication -> NV12 shader (+cursor) -> hardware H.264 MFT.
#include "core/backend.h"
#include "capture.h"
#include "venc.h"
#include <deque>

namespace {

class WinVideoSource : public VideoSource {
public:
    bool open(const Config& cfg, VideoInfo& info, std::string& err) override {
        if (!cap.init(cfg.monitor, err)) return false;
        cap.drawCursor = cfg.cursor;
        cap.fakeCursor = cfg.testFakeCursor;
        fps = cfg.fps;
        W = cap.width(); H = cap.height();
        if (cfg.height > 0 && cfg.height < H) {
            W = (int)std::lround((double)W * cfg.height / H);
            H = cfg.height;
        }
        W &= ~1; H &= ~1;
        // Automatic ceiling ~0.2 bits per pixel: 1080p60 = 25 Mbps (the NVIDIA clips were 50 Mbps)
        int capKbps = cfg.capMbps > 0 ? (int)(cfg.capMbps * 1000) : (int)((double)W * H * fps * 0.2 / 1000);
        if (!enc.init(cap.device(), cap.adapterLuid(), W, H, fps, cfg.quality, capKbps, fps, err)) return false;
        info.width = W; info.height = H; info.fps = fps;
        info.encoder = enc.name;
        info.monitor = cap.monitorName();
        return true;
    }

    bool tick(long long pts, long long dur, const KeyQuery& key, std::vector<Packet>& out, std::string& err) override {
        if (!cap.grab()) { err = "captura perdeu o device (driver reiniciou?)"; return false; }
        if (!enc.pump(out)) { err = "encoder parou"; return false; }
        if (cap.hasFrame()) {
            double c0 = nowSec();
            ID3D11Texture2D* tex = cap.convert(W, H);
            convSum += nowSec() - c0;
            convN++;
            if (tex) {
                // The encoder asks for frames when it wants them and sometimes lags a tick behind:
                // wait in a short queue instead of dropping. The ComPtr keeps the texture busy.
                if (waiting.size() >= 6) { waiting.pop_front(); dEnc++; }
                waiting.push_back({tex, pts, dur});
            } else {
                dSlot++;
            }
        }
        for (int pass = 0; pass < 2; pass++) {
            while (!waiting.empty() && enc.wantsInput()) {
                Waiting& f = waiting.front();
                bool k = key(f.pts);
                bool ok = enc.encode(f.tex.Get(), f.pts, f.dur, k);
                frames++;
                waiting.pop_front();
                if (!ok) { err = "encoder recusou um frame"; return false; }
            }
            if (!enc.pump(out)) { err = "encoder parou"; return false; }
        }
        maxWaiting = std::max(maxWaiting, waiting.size());
        return true;
    }

    void dropQueued() override { waiting.clear(); }
    std::vector<uint8_t> sequenceHeader() override { return enc.sequenceHeader(); }

    VideoStats stats() override {
        VideoStats s;
        s.capturing = cap.duplicating() || cap.hasFrame();
        s.frames = frames;
        s.lost = cap.lostCount;
        s.dropEncoder = dEnc; s.dropSlot = dSlot;
        s.maxQueue = (int)maxWaiting;
        s.cursorShapes = cap.shapeUpdates; s.cursorMoves = cap.mouseUpdates; s.cursorDraws = cap.cursorDraws;
        s.cursorType = cap.lastShapeType; s.cursorVisible = cap.cursorVisibleNow();
        s.convertMs = convN ? convSum / convN * 1000 : 0;
        s.kbps = enc.rateKbps;
        s.quality = enc.quality;
        return s;
    }

private:
    struct Waiting { ComPtr<ID3D11Texture2D> tex; long long pts, dur; };
    // Order matters: the queue lets go of its textures first, then the encoder, then the capture device.
    Capture cap;
    VideoEncoder enc;
    std::deque<Waiting> waiting;
    int W = 0, H = 0, fps = 60;
    long long frames = 0, dEnc = 0, dSlot = 0;
    size_t maxWaiting = 0;
    double convSum = 0;
    long long convN = 0;
};

}  // namespace

std::unique_ptr<VideoSource> makeVideoSource() { return std::make_unique<WinVideoSource>(); }
