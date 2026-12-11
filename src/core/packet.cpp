#include "packet.h"

template <class F> static void forEachNal(const std::vector<uint8_t>& b, F f) {
    size_t n = b.size(), i = 0;
    auto startAt = [&](size_t k) -> size_t {   // length of a start code at k, 0 if none
        if (k + 3 <= n && b[k] == 0 && b[k + 1] == 0 && b[k + 2] == 1) return 3;
        if (k + 4 <= n && b[k] == 0 && b[k + 1] == 0 && b[k + 2] == 0 && b[k + 3] == 1) return 4;
        return 0;
    };
    while (i < n && !startAt(i)) i++;
    while (i < n) {
        size_t sc = startAt(i), s = i + sc, e = s;
        while (e < n && !startAt(e)) e++;
        if (s < n) f(b[s] & 0x1f, i, e);
        i = e;
    }
}

std::vector<uint8_t> extractParamSets(const std::vector<uint8_t>& b) {
    std::vector<uint8_t> out;
    forEachNal(b, [&](int type, size_t s, size_t e) {
        if (type == 7 || type == 8) out.insert(out.end(), b.begin() + s, b.begin() + e);
    });
    return out;
}

bool hasIdr(const std::vector<uint8_t>& b) {
    bool idr = false;
    forEachNal(b, [&](int type, size_t, size_t) { if (type == 5) idr = true; });
    return idr;
}
