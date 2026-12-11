#include "pwvideo.h"
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/buffers.h>
#include <spa/buffer/meta.h>

void pwInitOnce() {
    static std::once_flag once;
    std::call_once(once, [] { pw_init(nullptr, nullptr); });
}

namespace {

void cbParam(void* d, uint32_t id, const spa_pod* param) { ((PwVideo*)d)->onParamChanged(id, param); }
void cbProcess(void* d) { ((PwVideo*)d)->onProcess(); }
void cbRemoveBuffer(void* d, pw_buffer* b) { ((PwVideo*)d)->onRemoveBuffer(b); }

const pw_registry_events& registryEvents() {
    static pw_registry_events ev = [] {
        pw_registry_events e{};
        e.version = PW_VERSION_REGISTRY_EVENTS;
        e.global_remove = [](void* d, uint32_t id) { ((PwVideo*)d)->onGlobalRemove(id); };
        return e;
    }();
    return ev;
}
void cbState(void* d, pw_stream_state, pw_stream_state state, const char* error) { ((PwVideo*)d)->onState((int)state, error); }

const pw_stream_events& events() {
    static pw_stream_events ev = [] {
        pw_stream_events e{};
        e.version = PW_VERSION_STREAM_EVENTS;
        e.state_changed = cbState;
        e.param_changed = cbParam;
        e.process = cbProcess;
        e.remove_buffer = cbRemoveBuffer;
        return e;
    }();
    return ev;
}

}  // namespace

PwVideo::~PwVideo() { stop(); }

void PwVideo::stop() {
    if (loop) pw_thread_loop_lock(loop);
    if (stream) {
        {
            std::lock_guard<std::mutex> lk(mx);
            held = nullptr;   // freed with the stream
        }
        pw_stream_disconnect(stream);
        pw_stream_destroy(stream);
        stream = nullptr;
    }
    if (registry) { pw_proxy_destroy((pw_proxy*)registry); registry = nullptr; }
    if (core) { pw_core_disconnect(core); core = nullptr; }
    if (loop) pw_thread_loop_unlock(loop);
    if (loop) pw_thread_loop_stop(loop);
    if (context) { pw_context_destroy(context); context = nullptr; }
    if (loop) { pw_thread_loop_destroy(loop); loop = nullptr; }
    delete (spa_hook*)streamHook;
    streamHook = nullptr;
    delete (spa_hook*)registryHook;
    registryHook = nullptr;
}

bool PwVideo::start(int fd, uint32_t node, int fps, std::string& err) {
    pwInitOnce();
    loop = pw_thread_loop_new("lance-video", nullptr);
    if (!loop) { err = "PipeWire: sem thread loop"; return false; }
    context = pw_context_new(pw_thread_loop_get_loop(loop), nullptr, 0);
    if (!context || pw_thread_loop_start(loop) < 0) { err = "PipeWire: sem contexto"; return false; }
    pw_thread_loop_lock(loop);
    core = pw_context_connect_fd(context, fd, nullptr, 0);   // takes the fd
    if (!core) {
        pw_thread_loop_unlock(loop);
        err = "PipeWire: nao conectou no compartilhamento de tela";
        return false;
    }
    // The screen's node disappears when the share ends (GNOME restarted, sharing stopped): the stream itself only
    // goes to "paused" then, so watch the registry for it.
    target = node;
    registry = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
    registryHook = new spa_hook{};
    pw_registry_add_listener(registry, (spa_hook*)registryHook, &registryEvents(), this);
    stream = pw_stream_new(core, "lance-video",
                           pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE,
                                             "Screen", nullptr));
    streamHook = new spa_hook{};
    pw_stream_add_listener(stream, (spa_hook*)streamHook, &events(), this);

    uint8_t buf[1024];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    spa_rectangle defSize{1920, 1080}, minSize{1, 1}, maxSize{16384, 16384};
    spa_fraction zero{0, 1}, maxRate{(uint32_t)fps, 1}, minRate{1, 1};
    const spa_pod* params[1];
    params[0] = (const spa_pod*)spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA,
                                                        SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA),
        SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&defSize, &minSize, &maxSize),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&zero),
        SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&maxRate, &minRate, &maxRate));
    int rc = pw_stream_connect(stream, PW_DIRECTION_INPUT, node,
                               (pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), params, 1);
    pw_thread_loop_unlock(loop);
    if (rc < 0) { err = "PipeWire: stream recusou conectar (" + std::to_string(rc) + ")"; return false; }
    return true;
}

void PwVideo::onState(int state, const char* error) {
    logf("captura: PipeWire %s%s%s", pw_stream_state_as_string((pw_stream_state)state), error ? " - " : "", error ? error : "");
    if (state == PW_STREAM_STATE_ERROR || (state == PW_STREAM_STATE_UNCONNECTED && haveFormat)) broken = true;
}

void PwVideo::onParamChanged(uint32_t id, const void* p) {
    const spa_pod* param = (const spa_pod*)p;
    if (!param || id != SPA_PARAM_Format) return;
    uint32_t mediaType = 0, mediaSubtype = 0;
    if (spa_format_parse(param, &mediaType, &mediaSubtype) < 0) return;
    if (mediaType != SPA_MEDIA_TYPE_video || mediaSubtype != SPA_MEDIA_SUBTYPE_raw) return;
    spa_video_info_raw info{};
    if (spa_format_video_raw_parse(param, &info) < 0) return;
    fmtW = (int)info.size.width;
    fmtH = (int)info.size.height;
    fmtRgba = info.format == SPA_VIDEO_FORMAT_RGBx || info.format == SPA_VIDEO_FORMAT_RGBA;
    logf("captura: formato %s (%u) %dx%d", fmtRgba ? "RGBx" : "BGRx", (unsigned)info.format, fmtW, fmtH);

    // Shared-memory buffers (the encoder reads them from the CPU side), plus the header with the "corrupted" flag.
    uint8_t buf[512];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    const spa_pod* params[2];
    params[0] = (const spa_pod*)spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 3, 8),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd)));
    params[1] = (const spa_pod*)spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
        SPA_PARAM_META_size, SPA_POD_Int(sizeof(spa_meta_header)));
    pw_stream_update_params(stream, params, 2);
    haveFormat = true;
}

void PwVideo::onProcess() {
    // Take the newest buffer, give the older ones straight back.
    pw_buffer* newest = nullptr;
    while (pw_buffer* b = pw_stream_dequeue_buffer(stream)) {
        if (newest) pw_stream_queue_buffer(stream, newest);
        newest = b;
    }
    if (!newest) return;
    spa_buffer* sb = newest->buffer;
    auto* h = (spa_meta_header*)spa_buffer_find_meta_data(sb, SPA_META_Header, sizeof(spa_meta_header));
    bool bad = sb->n_datas < 1 || !sb->datas[0].data || !sb->datas[0].chunk || sb->datas[0].chunk->size == 0 ||
               (h && (h->flags & SPA_META_HEADER_FLAG_CORRUPTED));
    if (bad) { pw_stream_queue_buffer(stream, newest); return; }
    pw_buffer* old;
    {
        std::lock_guard<std::mutex> lk(mx);
        old = held;
        held = newest;
    }
    if (old) pw_stream_queue_buffer(stream, old);
    got++;
}

void PwVideo::onGlobalRemove(uint32_t id) {
    if (id != target || broken) return;
    logf("captura: a tela compartilhada (node %u) sumiu do PipeWire", id);
    broken = true;
}

// The buffer is about to be unmapped (renegotiation, or the screen share went away): never read it again.
void PwVideo::onRemoveBuffer(pw_buffer* b) {
    std::lock_guard<std::mutex> lk(mx);
    if (held == b) held = nullptr;
}

bool PwVideo::waitFormat(double sec, int& w, int& h, bool& rgbaOrder, std::string& err) {
    double until = nowSec() + sec;
    while (!haveFormat && !broken && nowSec() < until) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (!haveFormat) { err = broken ? "PipeWire: captura deu erro" : "PipeWire: a tela nao respondeu"; return false; }
    w = fmtW; h = fmtH; rgbaOrder = fmtRgba;
    return true;
}

bool PwVideo::hasFrame() {
    std::lock_guard<std::mutex> lk(mx);
    return held != nullptr;
}

bool PwVideo::copyLatest(uint8_t* dst, int dstPitch, int w, int h) {
    std::lock_guard<std::mutex> lk(mx);
    if (!held) return false;
    spa_data& d = held->buffer->datas[0];
    const uint8_t* src = (const uint8_t*)d.data + d.chunk->offset;
    int stride = d.chunk->stride > 0 ? d.chunk->stride : fmtW * 4;
    int rows = std::min(h, fmtH), bytes = std::min(w, fmtW) * 4;
    if ((size_t)stride * (rows - 1) + bytes > d.maxsize - d.chunk->offset) return false;
    for (int y = 0; y < rows; y++) memcpy(dst + (size_t)y * dstPitch, src + (size_t)y * stride, bytes);
    return true;
}
