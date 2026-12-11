#pragma once
#include "core/common.h"

struct pw_thread_loop;
struct pw_context;
struct pw_core;
struct pw_stream;
struct pw_buffer;
struct pw_registry;

// The monitor's video from PipeWire (what the portal shares). Frames arrive in shared memory whenever the
// screen changes; the newest one is kept (not copied) until the next arrives, and the encoder copies it out.
class PwVideo {
public:
    ~PwVideo();
    bool start(int fd, uint32_t node, int fps, std::string& err);
    // Waits for the format negotiation. rgbaOrder: bytes in memory are R,G,B,A (else B,G,R,A).
    bool waitFormat(double sec, int& w, int& h, bool& rgbaOrder, std::string& err);
    bool hasFrame();
    // Copies the newest frame (w x h, 4 bytes per pixel) into dst.
    bool copyLatest(uint8_t* dst, int dstPitch, int w, int h);
    bool failed() const { return broken; }
    long long frames() const { return got; }

    // PipeWire callbacks
    void onParamChanged(uint32_t id, const void* param);
    void onProcess();
    void onRemoveBuffer(pw_buffer* b);
    void onGlobalRemove(uint32_t id);
    void onState(int state, const char* error);

private:
    void stop();
    pw_thread_loop* loop = nullptr;
    pw_context* context = nullptr;
    pw_core* core = nullptr;
    pw_stream* stream = nullptr;
    void* streamHook = nullptr;   // spa_hook
    pw_registry* registry = nullptr;   // to notice the screen's node going away
    void* registryHook = nullptr;      // spa_hook
    uint32_t target = 0;
    std::mutex mx;
    pw_buffer* held = nullptr;
    std::atomic<bool> haveFormat{false}, broken{false};
    std::atomic<long long> got{0};
    int fmtW = 0, fmtH = 0;
    bool fmtRgba = false;
};
