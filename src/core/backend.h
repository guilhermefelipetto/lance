#pragma once
// What each platform provides to the shared recorder (src/win, src/linux).
#include "config.h"
#include "packet.h"

struct VideoInfo {
    int width = 0, height = 0, fps = 60;
    std::string encoder, monitor;
};

struct VideoStats {
    bool capturing = false;
    long long frames = 0;                       // frames handed to the encoder
    long long lost = 0;                         // capture reopened (mode change, UAC...)
    long long dropEncoder = 0, dropSlot = 0;    // frames dropped inside the backend
    int maxQueue = 0;
    long long cursorShapes = 0, cursorMoves = 0, cursorDraws = 0;
    int cursorType = 0;
    bool cursorVisible = false;
    double convertMs = 0, kbps = 0;
    int quality = 0;
};

// Screen capture of one monitor + hardware H.264 encoder. Called from one thread only.
class VideoSource {
public:
    virtual ~VideoSource() = default;
    // Set by the recorder before open(): false = stop asked. A source that can block for long inside open()
    // (Linux: waiting for the user in the screen-sharing dialog) checks it and gives up.
    const std::atomic<bool>* keepGoing = nullptr;
    virtual bool open(const Config& cfg, VideoInfo& info, std::string& err) = 0;
    // Asked right before a frame goes into the encoder: true = that frame must be a keyframe.
    using KeyQuery = std::function<bool(long long pts)>;
    // One clock tick: take the newest screen image as the frame at `pts` and feed the encoder.
    // Finished packets (in order, no B-frames) go to out. False = broken (err says why): start over.
    virtual bool tick(long long pts, long long dur, const KeyQuery& key, std::vector<Packet>& out, std::string& err) = 0;
    virtual void dropQueued() = 0;   // forget frames not yet in the encoder (the clock jumped)
    virtual std::vector<uint8_t> sequenceHeader() = 0;   // SPS+PPS, Annex-B (may be empty until the first keyframe)
    virtual VideoStats stats() = 0;
};

struct AudioFormat {
    int rate = 48000, channels = 2, bitrate = 192000;
    int profileLevel = 0x29;          // MPEG-4 audioProfileLevelIndication
    std::vector<uint8_t> asc;         // AudioSpecificConfig (decoder config for the MP4)
};

// AAC encoder: 16-bit interleaved PCM in, raw AAC frames out.
class AacEncoder {
public:
    virtual ~AacEncoder() = default;
    virtual bool init(int rate, int channels, int bitrate, std::string& err) = 0;
    virtual AudioFormat format() const = 0;
    virtual bool encode(const int16_t* pcm, size_t frames, long long pts, std::vector<Packet>& out) = 0;
    virtual void reset() = 0;         // drop what is buffered inside (the timeline jumped)
};

// What the PC is playing (loopback of the default output), following default-device changes.
class AudioSource {
public:
    virtual ~AudioSource() = default;
    // Stereo float at `rate`; `time` = when the first frame played, on the nowSec() clock.
    using Sink = std::function<void(const float* lr, size_t frames, int rate, double time)>;
    virtual void poll(const Sink& sink) = 0;   // called every ~10 ms
    virtual bool deviceOpen() const = 0;
    virtual std::string deviceName() const = 0;
};

struct MuxVideoInfo {
    int width = 0, height = 0, fps = 60;
    std::vector<uint8_t> seqHeader;   // SPS+PPS, Annex-B
};

// For the selftest: what an MP4 holds (read back without decoding).
struct Mp4Info {
    double duration = 0;
    int videoSamples = 0, audioSamples = 0;
    bool firstKey = false;
    double firstVideoT = -1;
    int w = 0, h = 0;
    bool ok = false;
};
struct ProcStats {
    double privateMB = 0, residentMB = 0, cpuSec = 0;
    int cpus = 1;
};

// Platform factories and helpers.
Mp4Info inspectMp4(const std::string& path);
ProcStats procStats();
std::string focusedFolderNow();   // where a clip would go right now, with the user's real config (selftest log)
std::unique_ptr<VideoSource> makeVideoSource();
std::unique_ptr<AudioSource> makeAudioSource();
std::unique_ptr<AacEncoder> makeAacEncoder();
void platformThreadInit();   // per worker thread (COM on Windows)
void platformThreadExit();
// Writes already-compressed packets into an MP4 (no re-encoding). Times are rebased so the clip starts at 0.
bool writeMp4(const std::string& path, const MuxVideoInfo& vi, const AudioFormat* audioFmt,
              const std::vector<PacketRef>& video, const std::vector<PacketRef>& audio, long long base, std::string& err);
