#pragma once
#include "backend.h"

// Keeps the sound on the session clock: resamples to 48 kHz stereo, fills silence when nothing plays,
// drops late duplicates, restarts after a clock jump, and feeds the AAC encoder in 1024-sample frames.
class AudioTrack {
public:
    static constexpr int kRate = 48000;
    explicit AudioTrack(AacEncoder& enc) : enc(enc) {}
    void add(const float* lr, size_t frames, int rate, double time, double t0);
    // Call after each poll: pads to the clock (100 ms behind, for late packets) and encodes what is ready.
    void tick(double now, double t0, std::vector<Packet>& out);

private:
    void padTo(long long index);
    void append(const float* lr, size_t frames, int rate, long long targetIndex);

    AacEncoder& enc;
    double rsPos = 0;            // resampler: next output position in input frames
    float rsPrev[2] = {0, 0};
    bool rsHavePrev = false;
    int rsRate = 0;
    std::vector<int16_t> pcm;    // waiting to be encoded (interleaved stereo)
    long long written = 0;       // samples (per channel) handed to pcm since the session start
    long long encoded = 0;
};
