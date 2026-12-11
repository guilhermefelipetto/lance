// What the PC is playing: a PipeWire capture of the default output's monitor (follows default-device changes),
// and the AAC encoder from libavcodec.
#include "core/backend.h"
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
}
#include <deque>

void pwInitOnce();

namespace {

class PwAudioSource : public AudioSource {
public:
    ~PwAudioSource() override { close(); }

    void poll(const Sink& sink) override {
        double now = nowSec();
        if ((!stream || broken) && now - lastTry > 2.0) {
            lastTry = now;
            close();
            open();
        }
        std::deque<Block> got;
        {
            std::lock_guard<std::mutex> lk(mx);
            got.swap(blocks);
        }
        for (auto& b : got) sink(b.lr.data(), b.lr.size() / 2, kRate, b.time);
    }
    bool deviceOpen() const override { return stream && streaming && !broken; }
    std::string deviceName() const override { return "saida padrao (PipeWire)"; }

    void onProcess() {
        pw_buffer* b = pw_stream_dequeue_buffer(stream);
        if (!b) return;
        spa_data& d = b->buffer->datas[0];
        if (d.data && d.chunk && d.chunk->size > 0) {
            size_t frames = d.chunk->size / (sizeof(float) * 2);
            const float* p = (const float*)((const uint8_t*)d.data + d.chunk->offset);
            Block blk;
            blk.lr.assign(p, p + frames * 2);
            blk.time = nowSec() - (double)frames / kRate;   // the block just finished playing
            std::lock_guard<std::mutex> lk(mx);
            blocks.push_back(std::move(blk));
            while (blocks.size() > 400) blocks.pop_front();   // nobody polling: keep ~4 s
        }
        pw_stream_queue_buffer(stream, b);
    }
    void onState(pw_stream_state state, const char* error) {
        streaming = state == PW_STREAM_STATE_STREAMING;
        if (state == PW_STREAM_STATE_ERROR) {
            logf("audio: PipeWire erro: %s", error ? error : "?");
            broken = true;
        }
    }

private:
    static constexpr int kRate = 48000;
    struct Block {
        std::vector<float> lr;
        double time = 0;
    };

    void open() {
        pwInitOnce();
        broken = false;
        loop = pw_thread_loop_new("lance-audio", nullptr);
        if (!loop) return;
        static pw_stream_events ev = [] {
            pw_stream_events e{};
            e.version = PW_VERSION_STREAM_EVENTS;
            e.state_changed = [](void* d, pw_stream_state, pw_stream_state s, const char* err) { ((PwAudioSource*)d)->onState(s, err); };
            e.process = [](void* d) { ((PwAudioSource*)d)->onProcess(); };
            return e;
        }();
        pw_thread_loop_lock(loop);
        stream = pw_stream_new_simple(pw_thread_loop_get_loop(loop), "lance-audio",
                                      pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
                                                        PW_KEY_MEDIA_ROLE, "Music", PW_KEY_STREAM_CAPTURE_SINK, "true",
                                                        PW_KEY_APP_NAME, "Lance", nullptr),
                                      &ev, this);
        uint8_t buf[512];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
        spa_audio_info_raw ai{};
        ai.format = SPA_AUDIO_FORMAT_F32;
        ai.rate = kRate;
        ai.channels = 2;
        ai.position[0] = SPA_AUDIO_CHANNEL_FL;
        ai.position[1] = SPA_AUDIO_CHANNEL_FR;
        const spa_pod* params[1] = {spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &ai)};
        int rc = stream ? pw_stream_connect(stream, PW_DIRECTION_INPUT, PW_ID_ANY,
                                            (pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), params, 1)
                        : -1;
        pw_thread_loop_unlock(loop);
        if (rc < 0 || pw_thread_loop_start(loop) < 0) {
            logf("audio: PipeWire nao abriu a captura (%d)", rc);
            broken = true;
            return;
        }
        logf("audio: gravando a saida padrao (PipeWire, %d Hz, 2 canais)", kRate);
    }

    void close() {
        if (loop) pw_thread_loop_stop(loop);
        if (stream) { pw_stream_destroy(stream); stream = nullptr; }
        if (loop) { pw_thread_loop_destroy(loop); loop = nullptr; }
        streaming = false;
    }

    pw_thread_loop* loop = nullptr;
    pw_stream* stream = nullptr;
    std::atomic<bool> streaming{false}, broken{false};
    double lastTry = -10;
    std::mutex mx;
    std::deque<Block> blocks;
};

class AvAacEncoder : public AacEncoder {
public:
    ~AvAacEncoder() override { free(); }

    bool init(int rate_, int channels_, int bitrate_, std::string& err) override {
        rate = rate_; channels = channels_; bitrate = bitrate_;
        return open(err);
    }
    AudioFormat format() const override { return fmt; }

    bool encode(const int16_t* pcm, size_t frames, long long pts, std::vector<Packet>& out) override {
        if (!ctx) return false;
        frame->nb_samples = (int)frames;
        if (av_frame_make_writable(frame) < 0) return false;
        for (int c = 0; c < channels; c++) {
            float* dst = (float*)frame->data[c];
            for (size_t i = 0; i < frames; i++) dst[i] = pcm[i * channels + c] / 32768.f;
        }
        frame->pts = pts * rate / 10000000LL;
        if (avcodec_send_frame(ctx, frame) < 0) return false;
        while (avcodec_receive_packet(ctx, pkt) == 0) {
            Packet p;
            p.pts = av_rescale_q(pkt->pts, AVRational{1, rate}, AVRational{1, 10000000});
            p.dur = av_rescale_q(pkt->duration > 0 ? pkt->duration : 1024, AVRational{1, rate}, AVRational{1, 10000000});
            p.key = true;
            p.data.assign(pkt->data, pkt->data + pkt->size);
            av_packet_unref(pkt);
            out.push_back(std::move(p));
        }
        return true;
    }

    // The native AAC encoder can't flush mid-stream: start a fresh one.
    void reset() override {
        free();
        std::string err;
        if (!open(err)) logf("audio: %s", err.c_str());
    }

private:
    bool open(std::string& err) {
        const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
        if (!codec) { err = "libavcodec sem encoder AAC"; return false; }
        ctx = avcodec_alloc_context3(codec);
        ctx->sample_rate = rate;
        av_channel_layout_default(&ctx->ch_layout, channels);
        ctx->sample_fmt = AV_SAMPLE_FMT_FLTP;
        ctx->bit_rate = bitrate;
        ctx->time_base = AVRational{1, rate};
        ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;   // the decoder config goes to extradata (for the MP4)
        if (avcodec_open2(ctx, codec, nullptr) < 0) { err = "encoder AAC nao abriu"; free(); return false; }
        fmt = AudioFormat{};
        fmt.rate = rate; fmt.channels = channels; fmt.bitrate = bitrate;
        fmt.asc.assign(ctx->extradata, ctx->extradata + ctx->extradata_size);
        frame = av_frame_alloc();
        frame->format = AV_SAMPLE_FMT_FLTP;
        av_channel_layout_copy(&frame->ch_layout, &ctx->ch_layout);
        frame->sample_rate = rate;
        frame->nb_samples = ctx->frame_size > 0 ? ctx->frame_size : 1024;
        if (av_frame_get_buffer(frame, 0) < 0) { err = "sem memoria pro audio"; free(); return false; }
        pkt = av_packet_alloc();
        return true;
    }
    void free() {
        if (ctx) avcodec_free_context(&ctx);
        if (frame) av_frame_free(&frame);
        if (pkt) av_packet_free(&pkt);
    }

    AVCodecContext* ctx = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* pkt = nullptr;
    AudioFormat fmt;
    int rate = 48000, channels = 2, bitrate = 192000;
};

}  // namespace

std::unique_ptr<AudioSource> makeAudioSource() { return std::make_unique<PwAudioSource>(); }
std::unique_ptr<AacEncoder> makeAacEncoder() { return std::make_unique<AvAacEncoder>(); }
