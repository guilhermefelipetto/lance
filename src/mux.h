#pragma once
#include "venc.h"

struct MuxVideoInfo {
    int width = 0, height = 0, fps = 60;
    std::vector<uint8_t> seqHeader;   // SPS+PPS, Annex-B
};

// Writes already-compressed packets into an MP4 (no re-encoding). Times are rebased so the clip starts at 0.
bool writeMp4(const std::wstring& path, const MuxVideoInfo& vi, IMFMediaType* aacType, const std::vector<PacketRef>& video,
              const std::vector<PacketRef>& audio, long long base, std::string& err);
