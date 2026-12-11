#include "wasapi.h"
#include <mferror.h>
#include <functiondiscoverykeys_devpkey.h>

static const GUID kSubFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID kSubPcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

// --- capture

WasapiSource::~WasapiSource() { closeDevice(); }

void WasapiSource::closeDevice() {
    if (client) client->Stop();
    cap.Reset();
    client.Reset();
}

bool WasapiSource::openDevice() {
    closeDevice();
    if (!enumr && FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumr)))) return false;
    ComPtr<IMMDevice> dev;
    if (FAILED(enumr->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) return false;
    LPWSTR id = nullptr;
    dev->GetId(&id);
    deviceId = id ? id : L"";
    CoTaskMemFree(id);
    ComPtr<IPropertyStore> ps;
    name.clear();
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) name = narrow(v.pwszVal);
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
        logf("audio: nao consegui abrir \"%s\" (hr=%08lx, %d bits %s)", name.c_str(), (unsigned long)hr, devBits,
             devFloat ? "float" : "int");
        closeDevice();
        return false;
    }
    logf("audio: gravando \"%s\" (%d Hz, %d canais)", name.c_str(), devRate, devCh);
    return true;
}

void WasapiSource::poll(const Sink& sink) {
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
        cap->ReleaseBuffer(frames);
        if (frames) sink(lr.data(), frames, devRate, pktTime);
    }
}

// --- AAC encoder

bool MfAacEncoder::init(int rate_, int channels_, int bitrate, std::string& err) {
    rate = rate_;
    channels = channels_;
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
    it->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    it->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels);
    it->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 2 * channels);
    it->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * 2 * channels);
    MFCreateMediaType(&ot);
    ot->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    ot->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    ot->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    ot->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    ot->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels);
    ot->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, bitrate / 8);   // 192 kbps = same as the NVIDIA clips
    ot->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);                       // raw AAC, what MP4 stores
    HRESULT hr = aac->SetInputType(0, it.Get(), 0);
    if (SUCCEEDED(hr)) hr = aac->SetOutputType(0, ot.Get(), 0);
    if (FAILED(hr)) {   // the other order
        hr = aac->SetOutputType(0, ot.Get(), 0);
        if (SUCCEEDED(hr)) hr = aac->SetInputType(0, it.Get(), 0);
    }
    if (FAILED(hr)) { err = "encoder AAC recusou o formato (hr=" + std::to_string(hr) + ")"; return false; }

    // The decoder config the MP4 needs: MF_MT_USER_DATA = the HEAACWAVEINFO tail (12 bytes) + AudioSpecificConfig.
    ComPtr<IMFMediaType> cur;
    aac->GetOutputCurrentType(0, &cur);
    fmt = AudioFormat{};
    fmt.rate = rate; fmt.channels = channels; fmt.bitrate = bitrate;
    UINT32 sz = 0;
    if (cur && SUCCEEDED(cur->GetBlobSize(MF_MT_USER_DATA, &sz)) && sz > 12) {
        std::vector<uint8_t> ud(sz);
        cur->GetBlob(MF_MT_USER_DATA, ud.data(), sz, nullptr);
        fmt.profileLevel = ud[2] | (ud[3] << 8);
        fmt.asc.assign(ud.begin() + 12, ud.end());
    }
    if (fmt.asc.empty()) { err = "encoder AAC nao deu a configuracao do decoder"; return false; }

    MFT_OUTPUT_STREAM_INFO si{};
    aac->GetOutputStreamInfo(0, &si);
    provides = (si.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
    outSize = std::max<DWORD>(si.cbSize, 8192);
    aac->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    aac->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
}

void MfAacEncoder::reset() {
    if (aac) aac->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
}

bool MfAacEncoder::encode(const int16_t* pcm, size_t frames, long long pts, std::vector<Packet>& out) {
    DWORD bytes = (DWORD)(frames * 2 * channels);
    ComPtr<IMFMediaBuffer> b;
    MFCreateMemoryBuffer(bytes, &b);
    BYTE* d = nullptr;
    b->Lock(&d, nullptr, nullptr);
    memcpy(d, pcm, bytes);
    b->Unlock();
    b->SetCurrentLength(bytes);
    ComPtr<IMFSample> s;
    MFCreateSample(&s);
    s->AddBuffer(b.Get());
    s->SetSampleTime(pts);
    s->SetSampleDuration((LONGLONG)frames * 10000000LL / rate);
    if (FAILED(aac->ProcessInput(0, s.Get(), 0))) return false;
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER ob{};
        ComPtr<IMFSample> os;
        if (!provides) {
            ComPtr<IMFMediaBuffer> ob2;
            MFCreateMemoryBuffer(outSize, &ob2);
            MFCreateSample(&os);
            os->AddBuffer(ob2.Get());
            ob.pSample = os.Get();
        }
        DWORD st = 0;
        HRESULT hr = aac->ProcessOutput(0, 1, &ob, &st);
        if (ob.pEvents) ob.pEvents->Release();
        if (provides && ob.pSample) { os = ob.pSample; ob.pSample->Release(); }
        if (FAILED(hr)) break;   // NEED_MORE_INPUT
        Packet p;
        os->GetSampleTime(&p.pts);
        os->GetSampleDuration(&p.dur);
        if (p.dur <= 0) p.dur = 1024LL * 10000000 / rate;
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
    return true;
}
