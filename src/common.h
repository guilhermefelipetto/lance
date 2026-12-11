#pragma once
#include <windows.h>
#include <wrl/client.h>
#include <d3d11_4.h>
#include <dxgi1_3.h>
#include <string>
#include <vector>
#include <memory>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <functional>
#include <unordered_map>
#include <atomic>
#include <mutex>
#include <thread>

using Microsoft::WRL::ComPtr;

std::string narrow(const std::wstring& w);
std::wstring widen(const std::string& s);
std::wstring exeDir();
void logInit(const std::wstring& path);
void logf(const char* fmt, ...);
double nowSec();
extern double gClockOffset;   // selftest only: fakes the clock jump of a PC waking from sleep

template <class T> T clampv(T v, T lo, T hi) { return v < lo ? lo : (v > hi ? hi : v); }
