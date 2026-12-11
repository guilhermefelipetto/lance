#pragma once
#include "common.h"
#include <initializer_list>

// Short tones as an in-memory WAV file: {frequency Hz, seconds} each, volume 0..1.
std::vector<uint8_t> makeWav(std::initializer_list<std::pair<double, double>> notes, double vol);
inline std::vector<uint8_t> okBeep() { return makeWav({{880, 0.06}, {1320, 0.09}}, 0.22); }
inline std::vector<uint8_t> errorBeep() { return makeWav({{300, 0.12}, {220, 0.18}}, 0.3); }
