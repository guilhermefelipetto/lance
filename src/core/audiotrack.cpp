#include "audiotrack.h"

void AudioTrack::padTo(long long index) {
    if (index <= written) return;
    // The clock jumped (PC woke from sleep): hours of silence would be gigabytes of PCM. Restart the track at
    // the new time instead; the video side drops the old buffer at the same jump, so no clip spans the gap.
    if (index - written > (long long)kRate * 10) {
        logf("audio: relogio pulou %.0f s (PC dormiu?), recomecando a faixa", (index - written) / (double)kRate);
        pcm.clear();
        pcm.shrink_to_fit();
        enc.reset();
        written = encoded = index;
        rsHavePrev = false;
        return;
    }
    pcm.insert(pcm.end(), (size_t)(index - written) * 2, (int16_t)0);
    written = index;
    rsHavePrev = false;
}

void AudioTrack::add(const float* lr, size_t frames, int rate, double time, double t0) {
    if (!frames || rate <= 0) return;
    append(lr, frames, rate, (long long)std::llround((time - t0) * kRate));
}

// lr = stereo float at `rate`. targetIndex = where (in 48 kHz samples) the first frame belongs.
void AudioTrack::append(const float* lr, size_t frames, int rate, long long targetIndex) {
    if (rate != rsRate) { rsRate = rate; rsHavePrev = false; }
    long long expectOut = (long long)std::llround(frames * (double)kRate / rate);
    if (targetIndex > written + kRate / 100) padTo(targetIndex);   // gap > 10 ms (nothing played): silence
    else if (targetIndex + expectOut < written - kRate / 20) return;   // already covered (late duplicate)
    auto put = [&](float l, float r) {
        pcm.push_back((int16_t)std::lround(clampv(l, -1.f, 1.f) * 32767.f));
        pcm.push_back((int16_t)std::lround(clampv(r, -1.f, 1.f) * 32767.f));
        written++;
    };
    if (rate == kRate) {
        for (size_t i = 0; i < frames; i++) put(lr[i * 2], lr[i * 2 + 1]);
        return;
    }
    // Linear resampling; rsPos = position of the next output sample in input frames (relative to this block,
    // -1 = between the previous block's last frame and this block's first).
    double step = (double)rate / kRate;
    if (!rsHavePrev) rsPos = 0;
    while (rsPos < (double)frames - 1) {
        double p = rsPos;
        float l0, r0, l1, r1;
        int i = (int)std::floor(p);
        double fr = p - i;
        if (i < 0) { l0 = rsPrev[0]; r0 = rsPrev[1]; l1 = lr[0]; r1 = lr[1]; fr = p + 1; }
        else { l0 = lr[i * 2]; r0 = lr[i * 2 + 1]; l1 = lr[i * 2 + 2]; r1 = lr[i * 2 + 3]; }
        put((float)(l0 + (l1 - l0) * fr), (float)(r0 + (r1 - r0) * fr));
        rsPos += step;
    }
    rsPos -= (double)frames;
    rsPrev[0] = lr[(frames - 1) * 2];
    rsPrev[1] = lr[(frames - 1) * 2 + 1];
    rsHavePrev = true;
}

void AudioTrack::tick(double now, double t0, std::vector<Packet>& out) {
    // Nothing playing = loopback sends nothing. Keep the track on the clock (100 ms behind, for late packets).
    padTo((long long)((now - t0 - 0.1) * kRate));
    const size_t chunk = 1024;
    size_t at = 0;
    while (pcm.size() - at >= chunk * 2) {
        enc.encode(pcm.data() + at, chunk, encoded * 10000000LL / kRate, out);
        at += chunk * 2;
        encoded += chunk;
    }
    pcm.erase(pcm.begin(), pcm.begin() + at);
    if (pcm.capacity() > (1u << 20) && pcm.size() < (1u << 16)) pcm.shrink_to_fit();   // never sit on a burst
}
