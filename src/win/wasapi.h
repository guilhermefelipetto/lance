#pragma once
#include "winutil.h"
#include "core/backend.h"
#include <mfapi.h>
#include <mftransform.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

// What the PC is playing: WASAPI loopback of the default output (the same thing Discord screen share uses),
// folded to stereo float and stamped with the time it played.
class WasapiSource : public AudioSource {
public:
    ~WasapiSource() override;
    void poll(const Sink& sink) override;
    bool deviceOpen() const override { return (bool)client; }
    std::string deviceName() const override { return name; }

private:
    bool openDevice();
    void closeDevice();

    ComPtr<IMMDeviceEnumerator> enumr;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> cap;
    std::wstring deviceId;
    std::string name;
    int devRate = 0, devCh = 0;
    bool devFloat = true;
    int devBits = 32;
    double lastOpenTry = -10, lastDefaultCheck = 0;
    std::vector<float> lr;
};

// The Windows AAC encoder (Media Foundation).
class MfAacEncoder : public AacEncoder {
public:
    bool init(int rate, int channels, int bitrate, std::string& err) override;
    AudioFormat format() const override { return fmt; }
    bool encode(const int16_t* pcm, size_t frames, long long pts, std::vector<Packet>& out) override;
    void reset() override;

private:
    ComPtr<IMFTransform> aac;
    AudioFormat fmt;
    int channels = 2, rate = 48000;
    DWORD outSize = 0;
    bool provides = false;
};
