#pragma once
#include "venc.h"
#include <mmdeviceapi.h>
#include <audioclient.h>

// What the PC is playing (WASAPI loopback of the default output, the same thing Discord screen share uses),
// resampled to 48 kHz stereo, kept on the session clock (silence filled in) and encoded to AAC.
class AudioCapture {
public:
    static constexpr int kRate = 48000;
    ~AudioCapture();
    bool initEncoder(std::string& err);
    // Call every ~10 ms. t0 = session start (nowSec clock). New AAC packets go to out.
    void poll(double t0, std::vector<Packet>& out);
    // The AAC media type the MP4 writer needs (with the decoder config).
    ComPtr<IMFMediaType> aacType() const { return outType; }
    bool deviceOpen() const { return (bool)client; }
    std::string deviceName;

private:
    bool openDevice();
    void closeDevice();
    void appendPcm(const float* lr, size_t frames, long long targetIndex);
    void padTo(long long index);
    void encodeReady(std::vector<Packet>& out);

    ComPtr<IMMDeviceEnumerator> enumr;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> cap;
    std::wstring deviceId;
    int devRate = 0, devCh = 0;
    bool devFloat = true;
    int devBits = 32;
    double lastOpenTry = -10, lastDefaultCheck = 0;

    // resampler state (device rate -> 48 kHz), linear
    double rsPos = 0;
    float rsPrev[2] = {0, 0};
    bool rsHavePrev = false;

    std::vector<int16_t> pcm;    // waiting to be encoded (interleaved stereo)
    long long written = 0;       // samples (per channel) handed to pcm since the session start
    long long encoded = 0;

    ComPtr<IMFTransform> aac;
    ComPtr<IMFMediaType> outType;
    DWORD aacOutSize = 0;
    bool aacProvides = false;
};
