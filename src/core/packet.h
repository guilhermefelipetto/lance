#pragma once
#include "common.h"

// One compressed packet (video: one frame, Annex-B H.264; audio: one raw AAC frame).
// Times in 100 ns since the session started.
struct Packet {
    long long pts = 0, dur = 0;
    bool key = false;
    std::vector<uint8_t> data;
};
using PacketRef = std::shared_ptr<const Packet>;

// Pulls SPS/PPS (with start codes) out of an Annex-B keyframe.
std::vector<uint8_t> extractParamSets(const std::vector<uint8_t>& annexB);
bool hasIdr(const std::vector<uint8_t>& annexB);
