#pragma once
// Shared by both platforms: plain C++20, no OS headers.
#include <string>
#include <vector>
#include <memory>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <functional>
#include <atomic>
#include <mutex>
#include <thread>
#include <filesystem>

namespace fs = std::filesystem;

void logInit(const std::string& path);
void logf(const char* fmt, ...);
double nowSec();                    // monotonic seconds
extern double gClockOffset;         // selftest only: fakes the clock jump of a PC waking from sleep
void sleepUntil(double t);          // precise sleep on the nowSec() clock
std::string exeDir();               // folder of the running executable (UTF-8)

// All paths and names are UTF-8 std::string; these convert to/from filesystem paths.
fs::path u8path(const std::string& s);
std::string u8str(const fs::path& p);
std::string lowerAscii(std::string s);
size_t utf8Length(const std::string& s);
std::string localStamp();           // "2026.12.06 - 21.30.12"

template <class T> T clampv(T v, T lo, T hi) { return v < lo ? lo : (v > hi ? hi : v); }
