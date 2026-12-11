#include "common.h"
#include <cstdarg>
#include <ctime>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#include <unistd.h>
#include <climits>
#endif

fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string u8str(const fs::path& p) {
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

std::string lowerAscii(std::string s) {
    for (auto& c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

size_t utf8Length(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80) n++;
    return n;
}

std::string localStamp() {
    std::time_t now = std::time(nullptr);
    std::tm t{};
#ifdef _WIN32
    localtime_s(&t, &now);
#else
    localtime_r(&now, &t);
#endif
    char b[64];
    snprintf(b, sizeof b, "%04d.%02d.%02d - %02d.%02d.%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min,
             t.tm_sec);
    return b;
}

static FILE* gLog = nullptr;
static std::mutex gLogMx;

void logInit(const std::string& path) {
    std::lock_guard<std::mutex> lk(gLogMx);
    if (gLog) fclose(gLog);
#ifdef _WIN32
    gLog = _wfopen(u8path(path).c_str(), L"w");
#else
    gLog = fopen(path.c_str(), "w");
#endif
}

void logf(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lk(gLogMx);
#ifdef _WIN32
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");
#endif
    if (gLog) {
        fputs(buf, gLog);
        fputc('\n', gLog);
        fflush(gLog);
    }
}

double gClockOffset = 0;

#ifdef _WIN32

double nowSec() {
    static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart + gClockOffset;
}

void sleepUntil(double target) {
    thread_local HANDLE timer = [] {
        HANDLE h = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        return h ? h : CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }();
    double d = target - nowSec();
    if (d <= 0) return;
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)(d * 1e7);
    SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
    WaitForSingleObject(timer, INFINITE);
}

std::string exeDir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return u8str(fs::path(std::wstring(buf, n)).parent_path());
}

#else

// CLOCK_BOOTTIME keeps counting while the PC sleeps (CLOCK_MONOTONIC stops), so a wake-up shows up as a clock
// jump and the recorder starts a fresh buffer, like on Windows: no clip silently joins before and after sleeping.
double nowSec() {
    timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9 + gClockOffset;
}

void sleepUntil(double target) {
    double d = target - nowSec();
    if (d <= 0) return;
    timespec ts;
    ts.tv_sec = (time_t)d;
    ts.tv_nsec = (long)((d - (double)ts.tv_sec) * 1e9);
    while (nanosleep(&ts, &ts) != 0) {}
}

std::string exeDir() {
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return ".";
    return u8str(fs::path(std::string(buf, (size_t)n)).parent_path());
}

#endif
