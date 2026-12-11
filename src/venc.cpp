#include "venc.h"
#include <mferror.h>
#include <mfidl.h>

VideoEncoder::~VideoEncoder() {
    if (mft) {
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
    }
    codec.Reset();
    events.Reset();
    if (mft) {
        ComPtr<IMFShutdown> sd;
        if (SUCCEEDED(mft.As(&sd))) sd->Shutdown();
    }
    mft.Reset();
}

// BT.709 limited range (what capture.cpp writes), so players and editors read the colors right.
void setColorTags(IMFMediaType* t) {
    t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
}

bool VideoEncoder::setU32(const GUID& g, UINT32 v, bool log) {
    if (!codec) return false;
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_UI4;
    var.ulVal = v;
    HRESULT hr = codec->SetValue(&g, &var);
    if (FAILED(hr) && log) logf("encoder: SetValue falhou (hr=%08lx)", (unsigned long)hr);
    return SUCCEEDED(hr);
}

bool VideoEncoder::init(ID3D11Device* dev, LUID luid, int W, int H, int fps_, int quality_, int capKbps_, int gopFrames,
                        std::string& err) {
    fps = fps_;
    UINT token = 0;
    if (FAILED(MFCreateDXGIDeviceManager(&token, &mgr)) || FAILED(mgr->ResetDevice(dev, token))) {
        err = "DXGI device manager falhou";
        return false;
    }
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, MFVideoFormat_NV12}, out{MFMediaType_Video, MFVideoFormat_H264};
    ComPtr<IMFAttributes> ea;
    MFCreateAttributes(&ea, 1);
    ea->SetBlob(MFT_ENUM_ADAPTER_LUID, (UINT8*)&luid, sizeof luid);   // the encoder of the GPU that has the monitor
    IMFActivate** acts = nullptr;
    UINT32 n = 0;
    HRESULT hr = MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out,
                          ea.Get(), &acts, &n);
    if (FAILED(hr) || n == 0) {
        err = "a placa de video nao tem encoder H.264 de hardware disponivel";
        return false;
    }
    for (UINT32 i = 0; i < n; i++) {
        if (!mft && SUCCEEDED(acts[i]->ActivateObject(IID_PPV_ARGS(&mft)))) {
            WCHAR* fn = nullptr;
            UINT32 len = 0;
            if (SUCCEEDED(acts[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &fn, &len))) {
                name = narrow(fn);
                CoTaskMemFree(fn);
            }
        }
        acts[i]->Release();
    }
    CoTaskMemFree(acts);
    if (!mft) { err = "nao consegui ativar o encoder"; return false; }

    ComPtr<IMFAttributes> ma;
    if (FAILED(mft->GetAttributes(&ma))) { err = "encoder sem atributos"; return false; }
    ma->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
    ma->SetUINT32(MF_LOW_LATENCY, FALSE);
    if (FAILED(mft.As(&events))) { err = "encoder nao e assincrono"; return false; }
    mft.As(&codec);
    hr = mft->GetStreamIDs(1, &inId, 1, &outId);
    if (hr == E_NOTIMPL) { inId = 0; outId = 0; }
    if (FAILED(mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)mgr.Get()))) {
        err = "encoder nao aceitou o device D3D11";
        return false;
    }

    UINT32 num = (UINT32)fps, den = 1;
    ComPtr<IMFMediaType> ot;
    MFCreateMediaType(&ot);
    ot->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    ot->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    ot->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)capKbps_ * 1000 / 2);
    ot->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    ot->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    MFSetAttributeSize(ot.Get(), MF_MT_FRAME_SIZE, W, H);
    MFSetAttributeRatio(ot.Get(), MF_MT_FRAME_RATE, num, den);
    MFSetAttributeRatio(ot.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    setColorTags(ot.Get());
    if (FAILED(hr = mft->SetOutputType(outId, ot.Get(), 0))) {
        err = "encoder recusou H.264 " + std::to_string(W) + "x" + std::to_string(H) + " (hr=" + std::to_string(hr) + ")";
        return false;
    }

    // Rate control has to be set between the output and the input type (that is when the encoder reads it).
    // Constant quality: each scene gets the bits it needs (on his clips: same look as a fixed bitrate, much
    // smaller on easy scenes). The encoder ignores a max bitrate in this mode, so rateGuard() caps it.
    qualityTarget = quality = qualityMin = quality_;
    capKbps = capKbps_;
    qualityMode = setU32(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_Quality, false) &&
                  setU32(CODECAPI_AVEncCommonQuality, (UINT32)quality, false);
    if (!qualityMode) {
        logf("encoder: sem modo de qualidade constante, usando %d kbps", capKbps / 2);
        setU32(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR, false);
        setU32(CODECAPI_AVEncCommonMeanBitRate, (UINT32)capKbps * 1000 / 2, false);
    }
    setU32(CODECAPI_AVEncMPVGOPSize, (UINT32)gopFrames, false);
    setU32(CODECAPI_AVEncMPVDefaultBPictureCount, 0, false);   // no reordering: decode order = display order
    setU32(CODECAPI_AVEncCommonQualityVsSpeed, 100, false);    // best compression; NVENC has plenty of headroom at 60 fps

    ComPtr<IMFMediaType> it;
    MFCreateMediaType(&it);
    it->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    it->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    it->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    setColorTags(it.Get());
    MFSetAttributeSize(it.Get(), MF_MT_FRAME_SIZE, W, H);
    MFSetAttributeRatio(it.Get(), MF_MT_FRAME_RATE, num, den);
    MFSetAttributeRatio(it.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (FAILED(hr = mft->SetInputType(inId, it.Get(), 0))) {
        err = "encoder recusou a entrada NV12 (hr=" + std::to_string(hr) + ")";
        return false;
    }
    MFT_OUTPUT_STREAM_INFO si{};
    mft->GetOutputStreamInfo(outId, &si);
    providesSamples = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    outSize = std::max<DWORD>(si.cbSize, (DWORD)W * H);
    readSequenceHeader();
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    logf("encoder: %s, %dx%d @ %d fps, %s, GOP %d frames", name.c_str(), W, H, fps,
         qualityMode ? ("qualidade " + std::to_string(quality) + " (teto " + std::to_string(capKbps) + " kbps)").c_str()
                     : "bitrate fixo",
         gopFrames);
    return true;
}

void VideoEncoder::readSequenceHeader() {
    ComPtr<IMFMediaType> t;
    if (FAILED(mft->GetOutputCurrentType(outId, &t))) return;
    UINT32 sz = 0;
    if (FAILED(t->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &sz)) || sz == 0) return;
    std::vector<uint8_t> b(sz);
    if (SUCCEEDED(t->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, b.data(), sz, nullptr))) {
        std::lock_guard<std::mutex> lk(seqMx);
        seq = std::move(b);
    }
}

bool VideoEncoder::pump(std::vector<Packet>& out) {
    for (;;) {
        ComPtr<IMFMediaEvent> ev;
        HRESULT hr = events->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
        if (hr == MF_E_NO_EVENTS_AVAILABLE) return true;
        if (FAILED(hr)) { logf("encoder: GetEvent hr=%08lx", (unsigned long)hr); return false; }
        MediaEventType type = MEUnknown;
        ev->GetType(&type);
        HRESULT st = S_OK;
        ev->GetStatus(&st);
        if (FAILED(st)) { logf("encoder: evento %lu com erro %08lx", (unsigned long)type, (unsigned long)st); return false; }
        if (type == METransformNeedInput) needInput++;
        else if (type == METransformHaveOutput) { if (!pullOutput(out)) return false; }
        else if (type == MEError) return false;
    }
}

bool VideoEncoder::pullOutput(std::vector<Packet>& out) {
    MFT_OUTPUT_DATA_BUFFER ob{};
    ob.dwStreamID = outId;
    ComPtr<IMFSample> own;
    if (!providesSamples) {
        ComPtr<IMFMediaBuffer> b;
        MFCreateMemoryBuffer(outSize, &b);
        MFCreateSample(&own);
        own->AddBuffer(b.Get());
        ob.pSample = own.Get();
    }
    DWORD status = 0;
    HRESULT hr = mft->ProcessOutput(0, 1, &ob, &status);
    if (ob.pEvents) ob.pEvents->Release();
    ComPtr<IMFSample> s;
    if (ob.pSample) s = ob.pSample;
    if (providesSamples && ob.pSample) ob.pSample->Release();   // we took our own reference above
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        ComPtr<IMFMediaType> t;
        if (SUCCEEDED(mft->GetOutputAvailableType(outId, 0, &t))) mft->SetOutputType(outId, t.Get(), 0);
        readSequenceHeader();
        return true;
    }
    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
    if (FAILED(hr) || !s) { logf("encoder: ProcessOutput hr=%08lx", (unsigned long)hr); return false; }
    Packet p;
    s->GetSampleTime(&p.pts);
    s->GetSampleDuration(&p.dur);
    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(s->ConvertToContiguousBuffer(&buf))) return true;
    BYTE* d = nullptr;
    DWORD len = 0;
    if (FAILED(buf->Lock(&d, nullptr, &len))) return true;
    p.data.assign(d, d + len);
    buf->Unlock();
    p.key = MFGetAttributeUINT32(s.Get(), MFSampleExtension_CleanPoint, 0) != 0 || hasIdr(p.data);
    if (p.key) {
        std::lock_guard<std::mutex> lk(seqMx);
        if (seq.empty()) seq = extractParamSets(p.data);
    }
    if (qualityMode) rateGuard(p.data.size(), p.pts);
    out.push_back(std::move(p));
    return true;
}

bool VideoEncoder::encode(ID3D11Texture2D* tex, long long pts, long long dur, bool forceKey) {
    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), tex, 0, FALSE, &buf))) return false;
    ComPtr<IMF2DBuffer> b2;
    DWORD len = 0;
    if (SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->GetContiguousLength(&len))) buf->SetCurrentLength(len);
    ComPtr<IMFSample> s;
    MFCreateSample(&s);
    s->AddBuffer(buf.Get());
    s->SetSampleTime(pts);
    s->SetSampleDuration(dur);
    if (forceKey && !setU32(CODECAPI_AVEncVideoForceKeyFrame, 1, false)) logf("encoder: nao aceitou forcar keyframe");
    needInput--;
    HRESULT hr = mft->ProcessInput(inId, s.Get(), 0);
    if (FAILED(hr)) { logf("encoder: ProcessInput hr=%08lx", (unsigned long)hr); return false; }
    return true;
}

// Every second of output: if the bitrate passed the ceiling, lower the quality live; raise it back when calm.
void VideoEncoder::rateGuard(size_t bytes, long long pts) {
    if (guardStart < 0) guardStart = pts;
    guardBytes += bytes;
    long long span = pts - guardStart;
    if (span < 10000000) return;
    double kb = guardBytes * 8.0 / 1000.0 / (span / 1e7);
    rateKbps = rateKbps > 0 ? 0.5 * rateKbps + 0.5 * kb : kb;
    guardStart = pts;
    guardBytes = 0;
    int q = quality;
    if (rateKbps > capKbps) q = std::max(20, q - (rateKbps > 2.0 * capKbps ? 15 : 5));
    else if (rateKbps < 0.6 * capKbps && q < qualityTarget) q = std::min(qualityTarget, q + 5);
    if (q != quality && setU32(CODECAPI_AVEncCommonQuality, (UINT32)q, false)) {
        static int logs = 0;
        if (logs++ < 20) logf("encoder: %.0f kbps (teto %d), qualidade %d -> %d", rateKbps, capKbps, quality, q);
        quality = q;
        qualityMin = std::min(qualityMin, q);
    }
}

// --- Annex-B helpers

template <class F> static void forEachNal(const std::vector<uint8_t>& b, F f) {
    size_t n = b.size(), i = 0;
    auto startAt = [&](size_t k) -> size_t {   // length of a start code at k, 0 if none
        if (k + 3 <= n && b[k] == 0 && b[k + 1] == 0 && b[k + 2] == 1) return 3;
        if (k + 4 <= n && b[k] == 0 && b[k + 1] == 0 && b[k + 2] == 0 && b[k + 3] == 1) return 4;
        return 0;
    };
    while (i < n && !startAt(i)) i++;
    while (i < n) {
        size_t sc = startAt(i), s = i + sc, e = s;
        while (e < n && !startAt(e)) e++;
        if (s < n) f(b[s] & 0x1f, i, e);
        i = e;
    }
}

std::vector<uint8_t> extractParamSets(const std::vector<uint8_t>& b) {
    std::vector<uint8_t> out;
    forEachNal(b, [&](int type, size_t s, size_t e) {
        if (type == 7 || type == 8) out.insert(out.end(), b.begin() + s, b.begin() + e);
    });
    return out;
}

bool hasIdr(const std::vector<uint8_t>& b) {
    bool idr = false;
    forEachNal(b, [&](int type, size_t, size_t) { if (type == 5) idr = true; });
    return idr;
}
