#include "venc.h"
#include "core/backend.h"
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>

static ComPtr<IMFSample> makeSample(const Packet& p, long long t, long long dur) {
    ComPtr<IMFMediaBuffer> b;
    if (FAILED(MFCreateMemoryBuffer((DWORD)p.data.size(), &b))) return nullptr;
    BYTE* d = nullptr;
    b->Lock(&d, nullptr, nullptr);
    memcpy(d, p.data.data(), p.data.size());
    b->Unlock();
    b->SetCurrentLength((DWORD)p.data.size());
    ComPtr<IMFSample> s;
    MFCreateSample(&s);
    s->AddBuffer(b.Get());
    s->SetSampleTime(t);
    s->SetSampleDuration(dur);
    if (p.key) s->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
    return s;
}

// The AAC type the MP4 sink wants, rebuilt from the portable description.
static ComPtr<IMFMediaType> aacMediaType(const AudioFormat& f) {
    ComPtr<IMFMediaType> t;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, f.rate);
    t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, f.channels);
    t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, f.bitrate / 8);
    t->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
    t->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, f.profileLevel);
    // MF_MT_USER_DATA = HEAACWAVEINFO without its WAVEFORMATEX (12 bytes) + AudioSpecificConfig
    std::vector<uint8_t> ud(12, 0);
    ud[2] = (uint8_t)(f.profileLevel & 0xff);
    ud[3] = (uint8_t)(f.profileLevel >> 8);
    ud.insert(ud.end(), f.asc.begin(), f.asc.end());
    t->SetBlob(MF_MT_USER_DATA, ud.data(), (UINT32)ud.size());
    return t;
}

bool writeMp4(const std::string& pathU8, const MuxVideoInfo& vi, const AudioFormat* audioFmt,
              const std::vector<PacketRef>& video, const std::vector<PacketRef>& audio, long long base, std::string& err) {
    if (video.empty()) { err = "nada gravado ainda"; return false; }
    std::wstring path = widen(pathU8);
    ComPtr<IMFMediaType> aacT = audioFmt ? aacMediaType(*audioFmt) : nullptr;
    IMFMediaType* aacType = aacT.Get();
    ComPtr<IMFAttributes> a;
    MFCreateAttributes(&a, 2);
    a->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);   // the temp file has no .mp4 extension
    a->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    ComPtr<IMFSinkWriter> sw;
    HRESULT hr = MFCreateSinkWriterFromURL(path.c_str(), nullptr, a.Get(), &sw);
    if (FAILED(hr)) { err = "nao consegui criar o arquivo (hr=" + std::to_string(hr) + ")"; return false; }

    // Passthrough: input type == output type, so the writer only packages the H.264/AAC we already have.
    long long span = std::max<long long>(1, video.back()->pts + video.back()->dur - video.front()->pts);
    size_t bytes = 0;
    for (auto& p : video) bytes += p->data.size();
    ComPtr<IMFMediaType> vt;
    MFCreateMediaType(&vt);
    vt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    vt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    vt->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)std::min<double>(4e9, bytes * 8.0 / (span / 1e7)));
    vt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    vt->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    MFSetAttributeSize(vt.Get(), MF_MT_FRAME_SIZE, vi.width, vi.height);
    MFSetAttributeRatio(vt.Get(), MF_MT_FRAME_RATE, vi.fps, 1);
    MFSetAttributeRatio(vt.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    setColorTags(vt.Get());
    if (!vi.seqHeader.empty()) vt->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, vi.seqHeader.data(), (UINT32)vi.seqHeader.size());
    DWORD vs = 0, as = 0;
    if (FAILED(hr = sw->AddStream(vt.Get(), &vs)) || FAILED(hr = sw->SetInputMediaType(vs, vt.Get(), nullptr))) {
        err = "MP4 recusou o video (hr=" + std::to_string(hr) + ")";
        return false;
    }
    bool withAudio = aacType && !audio.empty();
    if (withAudio) {
        if (FAILED(hr = sw->AddStream(aacType, &as)) || FAILED(hr = sw->SetInputMediaType(as, aacType, nullptr))) {
            logf("mux: MP4 recusou o audio (hr=%08lx), salvando sem som", (unsigned long)hr);
            withAudio = false;
        }
    }
    if (FAILED(hr = sw->BeginWriting())) { err = "BeginWriting falhou (hr=" + std::to_string(hr) + ")"; return false; }

    // Interleave by time. Each video frame lasts until the next one (dropped frames just last longer).
    size_t vi_ = 0, ai = 0;
    long long frameDur = 10000000LL / std::max(1, vi.fps);
    while (vi_ < video.size() || (withAudio && ai < audio.size())) {
        bool takeVideo = vi_ < video.size() && (!withAudio || ai >= audio.size() || video[vi_]->pts <= audio[ai]->pts);
        if (takeVideo) {
            const Packet& p = *video[vi_];
            long long dur = vi_ + 1 < video.size() ? video[vi_ + 1]->pts - p.pts : frameDur;
            auto s = makeSample(p, p.pts - base, std::max<long long>(1, dur));
            if (!s || FAILED(hr = sw->WriteSample(vs, s.Get()))) { err = "falha escrevendo video (hr=" + std::to_string(hr) + ")"; return false; }
            vi_++;
        } else {
            const Packet& p = *audio[ai];
            auto s = makeSample(p, std::max(0LL, p.pts - base), p.dur);
            if (!s || FAILED(hr = sw->WriteSample(as, s.Get()))) { err = "falha escrevendo audio (hr=" + std::to_string(hr) + ")"; return false; }
            ai++;
        }
    }
    if (FAILED(hr = sw->Finalize())) { err = "Finalize falhou (hr=" + std::to_string(hr) + ")"; return false; }
    return true;
}
