#include "wav.h"

std::vector<uint8_t> makeWav(std::initializer_list<std::pair<double, double>> notes, double vol) {
    const int rate = 44100;
    std::vector<int16_t> s;
    for (auto [hz, sec] : notes) {
        int n = (int)(rate * sec);
        for (int i = 0; i < n; i++) {
            double env = std::min(1.0, std::min(i, n - i) / (rate * 0.008));
            s.push_back((int16_t)(std::sin(2 * 3.14159265358979 * hz * i / rate) * env * vol * 32767));
        }
    }
    std::vector<uint8_t> w(44 + s.size() * 2);
    auto put32 = [&](size_t o, uint32_t v) { memcpy(&w[o], &v, 4); };
    auto put16 = [&](size_t o, uint16_t v) { memcpy(&w[o], &v, 2); };
    memcpy(&w[0], "RIFF", 4); put32(4, (uint32_t)w.size() - 8); memcpy(&w[8], "WAVEfmt ", 8);
    put32(16, 16); put16(20, 1); put16(22, 1); put32(24, rate); put32(28, rate * 2); put16(32, 2); put16(34, 16);
    memcpy(&w[36], "data", 4); put32(40, (uint32_t)(s.size() * 2));
    if (!s.empty()) memcpy(&w[44], s.data(), s.size() * 2);
    return w;
}
