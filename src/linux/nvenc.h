#pragma once
#include "core/packet.h"

// NVIDIA's hardware H.264 encoder, loaded from the driver (libnvidia-encode / libcuda): nothing to install
// besides the NVIDIA driver. Takes 32-bit RGB frames from system memory; NVENC converts them to YUV itself.
class NvEncoder {
public:
    ~NvEncoder();
    bool init(int W, int H, int fps, int quality, int capKbps, bool rgbaOrder, std::string& err);
    // fill(dst, pitch) writes the frame into the encoder's input buffer. Output packets go to out.
    bool encode(const std::function<bool(uint8_t* dst, int pitch)>& fill, long long pts, long long dur, bool forceKey,
                std::vector<Packet>& out, std::string& err);
    std::vector<uint8_t> sequenceHeader() const { return seq; }
    std::string name = "NVENC H.264";
    int quality = 0;
    double rateKbps = 0;

private:
    struct Impl;
    Impl* d = nullptr;
    std::vector<uint8_t> seq;
    long long rateStart = -1;
    size_t rateBytes = 0;
};
