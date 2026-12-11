#include "audio.h"
#include <mferror.h>
#include <functiondiscoverykeys_devpkey.h>

static const GUID kSubFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID kSubPcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

AudioCapture::~AudioCapture() { closeDevice(); }

bool AudioCapture::initEncoder(std::string& err) {
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Audio, MFAudioFormat_PCM}, out{MFMediaType_Audio, MFAudioFormat_AAC};
    IMFActivate** acts = nullptr;
    UINT32 n = 0;
    MFTEnumEx(MFT_CATEGORY_AUDIO_ENCODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in,
              &out, &acts, &n);
    for (UINT32 i = 0; i < n; i++) {
        if (!aac) acts[i]->ActivateObject(IID_PPV_ARGS(&aac));
        acts[i]->Release();
    }
    CoTaskMemFree(acts);
    if (!aac) { err = "encoder AAC do Windows nao encontrado"; return false; }

    ComPtr<IMFMediaType> it, ot;
    MFCreateMediaType(&it);
    it->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    it->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    it->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    it->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate);
    it->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    it->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    it->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kRate * 4);
    MFCreateMediaType(&ot);
    ot->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    ot->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    ot->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    ot->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate);
    ot->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    ot->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000);   // 192 kbps, same as the NVIDIA clips
    ot->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);                 // raw AAC, what MP4 stores
    HRESULT hr = aac->SetInputType(0, it.Get(), 0);
    if (SUCCEEDED(hr)) hr = aac->SetOutputType(0, ot.Get(), 0);
    if (FAILED(hr)) {   // the other order
        hr = aac->SetOutputType(0, ot.Get(), 0);
        if (SUCCEEDED(hr)) hr = aac->SetInputType(0, it.Get(), 0);
    }
    if (FAILED(hr)) { err = "encoder AAC recusou o formato (hr=" + std::to_string(hr) + ")"; return false; }
    aac->GetOutputCurrentType(0, &outType);
    MFT_OUTPUT_STREAM_INFO si{};
    aac->GetOutputStreamInfo(0, &si);
    aacProvides = (si.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
    aacOutSize = std::max<DWORD>(si.cbSize, 8192);
    aac->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    aac->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
}

void AudioCapture::closeDevice() {
    if (client) client->Stop();
    cap.Reset();
    client.Reset();
    rsHavePrev = false;
}

bool AudioCapture::openDevice() {
    closeDevice();
    if (!enumr && FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumr)))) return false;
    ComPtr<IMMDevice> dev;
    if (FAILED(enumr->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) return false;
    LPWSTR id = nullptr;
    dev->GetId(&id);
    deviceId = id ? id : L"";
    CoTaskMemFree(id);
    ComPtr<IPropertyStore> ps;
    deviceName.clear();
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) deviceName = narrow(v.pwszVal);
        PropVariantClear(&v);
    }
    if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)client.GetAddressOf()))) return false;
    WAVEFORMATEX* wf = nullptr;
    if (FAILED(client->GetMixFormat(&wf))) { client.Reset(); return false; }
    devRate = (int)wf->nSamplesPerSec;
    devCh = wf->nChannels;
    devBits = wf->wBitsPerSample;
    devFloat = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        auto* x = (WAVEFORMATEXTENSIBLE*)wf;
        devFloat = IsEqualGUID(x->SubFormat, kSubFloat);
        if (!devFloat && !IsEqualGUID(x->SubFormat, kSubPcm)) devBits = 0;
    }
    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2000000, 0, wf, nullptr);
    CoTaskMemFree(wf);
    bool okFmt = (devFloat && devBits == 32) || (!devFloat && (devBits == 16 || devBits == 32));
    if (FAILED(hr) || !okFmt || FAILED(client->GetService(IID_PPV_ARGS(&cap))) || FAILED(client->Start())) {
        logf("audio: nao consegui abrir \"%s\" (hr=%08lx, %d bits %s)", deviceName.c_str(), (unsigned long)hr, devBits,
             devFloat ? "float" : "int");
        closeDevice();
        return false;
    }
    logf("audio: gravando \"%s\" (%d Hz, %d canais)", deviceName.c_str(), devRate, devCh);
    return true;
}

void AudioCapture::padTo(long long index) {
    if (index <= written) return;
    // The clock jumped (PC woke from sleep): hours of silence would be gigabytes of PCM. Restart the track at
    // the new time instead; the video side drops the old buffer at the same jump, so no clip spans the gap.
    if (index - written > (long long)kRate * 10) {
        logf("audio: relogio pulou %.0f s (PC dormiu?), recomecando a faixa", (index - written) / (double)kRate);
        pcm.clear();
        pcm.shrink_to_fit();
        if (aac) aac->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        written = encoded = index;
        rsHavePrev = false;
        return;
    }
    pcm.insert(pcm.end(), (size_t)(index - written) * 2, (int16_t)0);
    written = index;
    rsHavePrev = false;
}

// lr = stereo float at the device rate. targetIndex = where (in 48 kHz samples) the first frame belongs.
void AudioCapture::appendPcm(const float* lr, size_t frames, long long targetIndex) {
    long long expectOut = (long long)std::llround(frames * (double)kRate / devRate);
    if (targetIndex > written + kRate / 100) padTo(targetIndex);   // gap > 10 ms (nothing played): silence
    else if (targetIndex + expectOut < written - kRate / 20) return;   // already covered (late duplicate)
    auto put = [&](float l, float r) {
        pcm.push_back((int16_t)std::lround(clampv(l, -1.f, 1.f) * 32767.f));
        pcm.push_back((int16_t)std::lround(clampv(r, -1.f, 1.f) * 32767.f));
        written++;
    };
    if (devRate == kRate) {
        for (size_t i = 0; i < frames; i++) put(lr[i * 2], lr[i * 2 + 1]);
        return;
    }
    // Linear resampling; rsPos = position of the next output sample in input frames (relative to this block,
    // -1 = between the previous block's last frame and this block's first).
    double step = (double)devRate / kRate;
    if (!rsHavePrev) { rsPos = 0; }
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

void AudioCapture::poll(double t0, std::vector<Packet>& out) {
    double now = nowSec();
    if (!client && now - lastOpenTry > 1.0) {
        lastOpenTry = now;
        openDevice();
    }
    // The user switched the default output (headset <-> speakers): follow it.
    if (client && now - lastDefaultCheck > 2.0) {
        lastDefaultCheck = now;
        ComPtr<IMMDevice> d;
        LPWSTR id = nullptr;
        if (enumr && SUCCEEDED(enumr->GetDefaultAudioEndpoint(eRender, eConsole, &d)) && SUCCEEDED(d->GetId(&id))) {
            if (deviceId != id) { logf("audio: saida padrao mudou"); openDevice(); }
            CoTaskMemFree(id);
        }
    }
    std::vector<float> lr;
    while (cap) {
        UINT32 next = 0;
        HRESULT hr = cap->GetNextPacketSize(&next);
        if (FAILED(hr)) { logf("audio: dispositivo perdido (hr=%08lx)", (unsigned long)hr); closeDevice(); break; }
        if (next == 0) break;
        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD flags = 0;
        UINT64 devPos = 0, qpcPos = 0;
        if (FAILED(cap->GetBuffer(&data, &frames, &flags, &devPos, &qpcPos))) { closeDevice(); break; }
        lr.assign((size_t)frames * 2, 0.f);
        if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data) {
            for (UINT32 i = 0; i < frames; i++) {
                float ch[8] = {};
                int nc = std::min(devCh, 8);
                for (int c = 0; c < nc; c++) {
                    size_t k = (size_t)i * devCh + c;
                    if (devFloat) ch[c] = ((const float*)data)[k];
                    else if (devBits == 16) ch[c] = ((const int16_t*)data)[k] / 32768.f;
                    else ch[c] = ((const int32_t*)data)[k] / 2147483648.f;
                }
                if (devCh == 1) ch[1] = ch[0];
                float c3 = devCh >= 3 ? ch[2] * 0.707f : 0.f;   // 5.1/7.1: fold the center in
                lr[i * 2] = ch[0] + c3;
                lr[i * 2 + 1] = ch[1] + c3;
            }
        }
        double pktTime = (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) || qpcPos == 0 ? now : qpcPos * 1e-7 + gClockOffset;
        long long target = (long long)std::llround((pktTime - t0) * kRate);
        cap->ReleaseBuffer(frames);
        if (frames) appendPcm(lr.data(), frames, target);
    }
    // Nothing playing = loopback sends nothing. Keep the track on the clock (100 ms behind, for late packets).
    padTo((long long)((now - t0 - 0.1) * kRate));
    encodeReady(out);
}

void AudioCapture::encodeReady(std::vector<Packet>& out) {
    const size_t chunk = 1024;
    size_t at = 0;
    while (pcm.size() - at >= chunk * 2) {
        ComPtr<IMFMediaBuffer> b;
        MFCreateMemoryBuffer((DWORD)(chunk * 4), &b);
        BYTE* d = nullptr;
        b->Lock(&d, nullptr, nullptr);
        memcpy(d, pcm.data() + at, chunk * 4);
        b->Unlock();
        b->SetCurrentLength((DWORD)(chunk * 4));
        ComPtr<IMFSample> s;
        MFCreateSample(&s);
        s->AddBuffer(b.Get());
        s->SetSampleTime(encoded * 10000000LL / kRate);
        s->SetSampleDuration((LONGLONG)chunk * 10000000LL / kRate);
        at += chunk * 2;
        encoded += chunk;
        if (FAILED(aac->ProcessInput(0, s.Get(), 0))) continue;
        for (;;) {
            MFT_OUTPUT_DATA_BUFFER ob{};
            ComPtr<IMFSample> os;
            if (!aacProvides) {
                ComPtr<IMFMediaBuffer> ob2;
                MFCreateMemoryBuffer(aacOutSize, &ob2);
                MFCreateSample(&os);
                os->AddBuffer(ob2.Get());
                ob.pSample = os.Get();
            }
            DWORD st = 0;
            HRESULT hr = aac->ProcessOutput(0, 1, &ob, &st);
            if (ob.pEvents) ob.pEvents->Release();
            if (aacProvides && ob.pSample) { os = ob.pSample; ob.pSample->Release(); }
            if (FAILED(hr)) break;   // NEED_MORE_INPUT
            Packet p;
            os->GetSampleTime(&p.pts);
            os->GetSampleDuration(&p.dur);
            if (p.dur <= 0) p.dur = 1024LL * 10000000 / kRate;
            p.key = true;
            ComPtr<IMFMediaBuffer> cb;
            if (FAILED(os->ConvertToContiguousBuffer(&cb))) continue;
            BYTE* od = nullptr;
            DWORD len = 0;
            cb->Lock(&od, nullptr, &len);
            p.data.assign(od, od + len);
            cb->Unlock();
            if (!p.data.empty()) out.push_back(std::move(p));
        }
    }
    pcm.erase(pcm.begin(), pcm.begin() + at);
    if (pcm.capacity() > (1u << 20) && pcm.size() < (1u << 16)) pcm.shrink_to_fit();   // never sit on a burst
}
