#include "winutil.h"

// "alt+z", "ctrl+shift+f9", "f10" -> RegisterHotKey modifiers + virtual key
bool parseHotkey(const std::string& s, UINT& mods, UINT& vk) {
    mods = 0;
    vk = 0;
    std::string t = lowerAscii(s);
    size_t p = 0;
    auto trim = [](const std::string& x) {
        size_t a = x.find_first_not_of(" \t"), b = x.find_last_not_of(" \t");
        return a == std::string::npos ? std::string() : x.substr(a, b - a + 1);
    };
    while (p <= t.size()) {
        size_t q = t.find('+', p);
        if (q == std::string::npos) q = t.size();
        std::string k = trim(t.substr(p, q - p));
        p = q + 1;
        if (k.empty()) continue;
        int fn = k[0] == 'f' && k.size() <= 3 ? atoi(k.c_str() + 1) : 0;
        if (k == "ctrl" || k == "control") mods |= MOD_CONTROL;
        else if (k == "alt") mods |= MOD_ALT;
        else if (k == "shift") mods |= MOD_SHIFT;
        else if (k == "win") mods |= MOD_WIN;
        else if (k.size() == 1 && ((k[0] >= 'a' && k[0] <= 'z') || (k[0] >= '0' && k[0] <= '9'))) vk = (UINT)toupper(k[0]);
        else if (fn >= 1 && fn <= 24) vk = VK_F1 + fn - 1;
        else if (k == "print" || k == "prtsc" || k == "printscreen") vk = VK_SNAPSHOT;
        else if (k == "pause") vk = VK_PAUSE;
        else if (k == "scroll" || k == "scrolllock") vk = VK_SCROLL;
        else if (k == "insert" || k == "ins") vk = VK_INSERT;
        else if (k == "delete" || k == "del") vk = VK_DELETE;
        else if (k == "home") vk = VK_HOME;
        else if (k == "end") vk = VK_END;
        else if (k == "pageup" || k == "pgup") vk = VK_PRIOR;
        else if (k == "pagedown" || k == "pgdn") vk = VK_NEXT;
        else if (k.size() == 4 && k.substr(0, 3) == "num" && isdigit((unsigned char)k[3])) vk = VK_NUMPAD0 + (k[3] - '0');
        else return false;
    }
    return vk != 0;
}
