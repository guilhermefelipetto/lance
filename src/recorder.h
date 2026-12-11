#pragma once
#include "config.h"
#include "venc.h"
#include <deque>
#include <condition_variable>

struct ClipResult {
    bool ok = false;
    std::wstring path;
    double seconds = 0;
    long long bytes = 0;
    bool joined = false;   // started exactly where the previous clip ended
    std::string error;
};

// Keeps the last N minutes of screen + sound, compressed, in RAM. clip() cuts at the next frame and writes
// everything since max(cut - N, previous cut) to an MP4 in <base>\<folder>\.
class Recorder {
public:
    ~Recorder() { stop(); }
    bool start(const Config& c, std::string& err);
    void stop();
    using Done = std::function<void(const ClipResult&)>;
    void clip(const std::wstring& folderName, Done done);

    struct Stats {
        bool running = false, capturing = false, audioOn = false;
        int width = 0, height = 0, fps = 0;
        double bufferedSec = 0, bufferMB = 0, kbps = 0;
        int quality = 0;
        long long frames = 0, drops = 0, lost = 0;
        long long dropLate = 0, dropEncoder = 0, dropSlot = 0;
        int maxQueue = 0;
        long long cursorShapes = 0, cursorMoves = 0, cursorDraws = 0;
        int cursorType = 0;
        bool cursorVisible = false;
        double convertMs = 0;
        std::string error, encoder, monitor, audioDevice;
    };
    Stats stats();
    bool fakeCursor = false;   // selftest only

private:
    struct Job {
        std::wstring folder;
        Done done;
        long long cut = -1;
        double asked = 0;
    };
    void videoLoop();
    void audioLoop();
    void saveLoop();
    void save(Job& j);
    void trim();

    Config cfg;
    double t0 = 0;
    std::atomic<bool> running{false};
    std::thread vThread, aThread, sThread;
    HANDLE stopEvent = nullptr;

    std::mutex mx;   // guards everything below
    std::condition_variable cv;
    std::deque<PacketRef> vq, aq;
    size_t vBytes = 0, aBytes = 0;
    std::vector<Job> pendingCut, toSave;
    long long lastCut = -1;
    std::vector<uint8_t> seqHeader;
    ComPtr<IMFMediaType> aacType;
    Stats st;
    int encW = 0, encH = 0;
    std::atomic<long long> latestVideoPts{-1};
};
