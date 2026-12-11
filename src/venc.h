#pragma once
#include "common.h"
#include <mfapi.h>
#include <mftransform.h>
#include <codecapi.h>
#include <strmif.h>

// One compressed packet (video: one frame; audio: one AAC frame). Times in 100 ns since the session started.
struct Packet {
    long long pts = 0, dur = 0;
    bool key = false;
    std::vector<uint8_t> data;
};
using PacketRef = std::shared_ptr<const Packet>;

// The GPU's hardware H.264 encoder (NVENC on NVIDIA), driven directly as an async Media Foundation transform.
// It takes NV12 textures and hands back compressed frames, which the recorder keeps in RAM.
class VideoEncoder {
public:
    ~VideoEncoder();
    bool init(ID3D11Device* dev, LUID luid, int W, int H, int fps, int quality, int capKbps, int gopFrames, std::string& err);
    // Handles pending encoder events without waiting; finished frames go to out. False = encoder broke.
    bool pump(std::vector<Packet>& out);
    bool wantsInput() const { return needInput > 0; }
    bool encode(ID3D11Texture2D* nv12, long long pts, long long dur, bool forceKey);
    std::vector<uint8_t> sequenceHeader() const { std::lock_guard<std::mutex> lk(seqMx); return seq; }
    std::string name;
    int quality = 0, qualityTarget = 0, qualityMin = 0, capKbps = 0;
    bool qualityMode = false;
    double rateKbps = 0;

private:
    bool pullOutput(std::vector<Packet>& out);
    bool setU32(const GUID& g, UINT32 v, bool log = true);
    void rateGuard(size_t bytes, long long pts);
    void readSequenceHeader();

    ComPtr<IMFTransform> mft;
    ComPtr<IMFMediaEventGenerator> events;
    ComPtr<ICodecAPI> codec;
    ComPtr<IMFDXGIDeviceManager> mgr;
    DWORD inId = 0, outId = 0;
    int needInput = 0;
    bool providesSamples = true;
    DWORD outSize = 0;
    int fps = 60;
    mutable std::mutex seqMx;
    std::vector<uint8_t> seq;
    long long guardStart = -1;
    size_t guardBytes = 0;
};

// Pulls SPS/PPS (with start codes) out of an Annex-B keyframe.
std::vector<uint8_t> extractParamSets(const std::vector<uint8_t>& annexB);
bool hasIdr(const std::vector<uint8_t>& annexB);
void setColorTags(IMFMediaType* t);
