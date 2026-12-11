// MP4 writer and reader for Linux (libavformat). Packets are copied as they are: no re-encoding.
#include "core/backend.h"
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
}

namespace {

void setExtradata(AVCodecParameters* par, const std::vector<uint8_t>& d) {
    par->extradata = (uint8_t*)av_mallocz(d.size() + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!d.empty()) memcpy(par->extradata, d.data(), d.size());
    par->extradata_size = (int)d.size();
}

std::string avErr(int e) {
    char b[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(e, b, sizeof b);
    return b;
}

}  // namespace

bool writeMp4(const std::string& path, const MuxVideoInfo& vi, const AudioFormat* af, const std::vector<PacketRef>& video,
              const std::vector<PacketRef>& audio, long long base, std::string& err) {
    if (video.empty()) { err = "nada gravado ainda"; return false; }
    AVFormatContext* oc = nullptr;
    // The temp file ends in .part: name the container explicitly.
    if (avformat_alloc_output_context2(&oc, nullptr, "mp4", path.c_str()) < 0 || !oc) { err = "mp4 indisponivel"; return false; }
    const AVRational t100ns{1, 10000000};
    AVStream* vs = avformat_new_stream(oc, nullptr);
    vs->time_base = AVRational{1, 90000};
    vs->avg_frame_rate = AVRational{vi.fps, 1};
    AVCodecParameters* vp = vs->codecpar;
    vp->codec_type = AVMEDIA_TYPE_VIDEO;
    vp->codec_id = AV_CODEC_ID_H264;
    vp->width = vi.width;
    vp->height = vi.height;
    // BT.709 limited range, like the Windows side writes.
    vp->color_range = AVCOL_RANGE_MPEG;
    vp->color_primaries = AVCOL_PRI_BT709;
    vp->color_trc = AVCOL_TRC_BT709;
    vp->color_space = AVCOL_SPC_BT709;
    setExtradata(vp, vi.seqHeader);   // Annex-B SPS/PPS: the muxer turns it (and the packets) into MP4 form
    AVStream* as = nullptr;
    bool withAudio = af && !af->asc.empty() && !audio.empty();
    if (withAudio) {
        as = avformat_new_stream(oc, nullptr);
        as->time_base = AVRational{1, af->rate};
        AVCodecParameters* ap = as->codecpar;
        ap->codec_type = AVMEDIA_TYPE_AUDIO;
        ap->codec_id = AV_CODEC_ID_AAC;
        ap->sample_rate = af->rate;
        av_channel_layout_default(&ap->ch_layout, af->channels);
        ap->bit_rate = af->bitrate;
        ap->frame_size = 1024;
        setExtradata(ap, af->asc);
    }
    int rc = avio_open(&oc->pb, path.c_str(), AVIO_FLAG_WRITE);
    if (rc < 0) { err = "nao consegui criar o arquivo (" + avErr(rc) + ")"; avformat_free_context(oc); return false; }
    rc = avformat_write_header(oc, nullptr);
    if (rc < 0) {
        err = "mp4 recusou o cabecalho (" + avErr(rc) + ")";
        avio_closep(&oc->pb);
        avformat_free_context(oc);
        return false;
    }
    long long frameDur = 10000000LL / std::max(1, vi.fps);
    size_t vi_ = 0, ai = 0;
    long long lastAudio = -1;
    bool ok = true;
    while (ok && (vi_ < video.size() || (withAudio && ai < audio.size()))) {
        bool takeVideo = vi_ < video.size() && (!withAudio || ai >= audio.size() || video[vi_]->pts <= audio[ai]->pts);
        AVPacket* pkt = av_packet_alloc();
        const Packet* p;
        AVStream* st;
        long long t, dur;
        if (takeVideo) {
            p = video[vi_].get();
            st = vs;
            t = p->pts - base;
            dur = vi_ + 1 < video.size() ? video[vi_ + 1]->pts - p->pts : frameDur;   // dropped frames last longer
            vi_++;
        } else {
            p = audio[ai].get();
            st = as;
            t = std::max(0LL, p->pts - base);
            dur = p->dur;
            ai++;
            long long ts = av_rescale_q(t, t100ns, st->time_base);
            if (ts <= lastAudio) { av_packet_free(&pkt); continue; }   // never send audio backwards
            lastAudio = ts;
        }
        av_new_packet(pkt, (int)p->data.size());
        memcpy(pkt->data, p->data.data(), p->data.size());
        pkt->stream_index = st->index;
        pkt->pts = pkt->dts = av_rescale_q(t, t100ns, st->time_base);
        pkt->duration = std::max<int64_t>(1, av_rescale_q(dur, t100ns, st->time_base));
        if (p->key) pkt->flags |= AV_PKT_FLAG_KEY;
        rc = av_interleaved_write_frame(oc, pkt);
        av_packet_free(&pkt);
        if (rc < 0) { err = std::string("falha escrevendo ") + (takeVideo ? "video" : "audio") + " (" + avErr(rc) + ")"; ok = false; }
    }
    if (ok && (rc = av_write_trailer(oc)) < 0) { err = "falha fechando o mp4 (" + avErr(rc) + ")"; ok = false; }
    avio_closep(&oc->pb);
    avformat_free_context(oc);
    return ok;
}

Mp4Info inspectMp4(const std::string& path) {
    Mp4Info fi;
    AVFormatContext* ic = nullptr;
    if (avformat_open_input(&ic, path.c_str(), nullptr, nullptr) < 0) return fi;
    avformat_find_stream_info(ic, nullptr);
    if (ic->duration > 0) fi.duration = ic->duration / (double)AV_TIME_BASE;
    int vIdx = av_find_best_stream(ic, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vIdx >= 0) { fi.w = ic->streams[vIdx]->codecpar->width; fi.h = ic->streams[vIdx]->codecpar->height; }
    AVPacket* pkt = av_packet_alloc();
    while (av_read_frame(ic, pkt) >= 0) {
        AVStream* st = ic->streams[pkt->stream_index];
        if (pkt->stream_index == vIdx) {
            if (fi.videoSamples == 0) {
                fi.firstKey = (pkt->flags & AV_PKT_FLAG_KEY) != 0;
                int64_t t = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
                fi.firstVideoT = t * av_q2d(st->time_base);
            }
            fi.videoSamples++;
        } else if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            fi.audioSamples++;
        }
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    avformat_close_input(&ic);
    fi.ok = fi.videoSamples > 0;
    return fi;
}
