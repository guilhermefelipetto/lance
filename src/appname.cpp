// Which folder a clip goes to: the app that had focus when the hotkey was pressed.
#include "config.h"

static std::wstring lowerS(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

static std::wstring versionString(const std::wstring& exe, const wchar_t* key) {
    DWORD h = 0, n = GetFileVersionInfoSizeW(exe.c_str(), &h);
    if (!n) return {};
    std::vector<uint8_t> buf(n);
    if (!GetFileVersionInfoW(exe.c_str(), 0, n, buf.data())) return {};
    struct Lang { WORD lang, cp; }* langs = nullptr;
    UINT len = 0;
    std::vector<std::wstring> tries;
    if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", (void**)&langs, &len) && len >= sizeof(Lang)) {
        wchar_t b[64];
        swprintf(b, 64, L"\\StringFileInfo\\%04x%04x\\", langs[0].lang, langs[0].cp);
        tries.push_back(b);
    }
    tries.push_back(L"\\StringFileInfo\\040904b0\\");
    tries.push_back(L"\\StringFileInfo\\040904e4\\");
    for (auto& t : tries) {
        wchar_t* v = nullptr;
        UINT vl = 0;
        if (VerQueryValueW(buf.data(), (t + key).c_str(), (void**)&v, &vl) && v && vl > 1) {
            std::wstring s(v);
            while (!s.empty() && iswspace(s.back())) s.pop_back();
            if (!s.empty()) return s;
        }
    }
    return {};
}

std::wstring appFolderFor(HWND fg, const Config& cfg) {
    if (!fg) return L"Desktop";
    wchar_t cls[128] = {};
    GetClassNameW(fg, cls, 128);
    std::wstring c = cls;
    if (c == L"Progman" || c == L"WorkerW" || c == L"Shell_TrayWnd" || c == L"Shell_SecondaryTrayWnd") return L"Desktop";

    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    std::wstring exe;
    // Only asks Windows for the .exe path (the same query Task Manager makes); nothing is read from the process.
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t b[MAX_PATH * 2];
        DWORD n = MAX_PATH * 2;
        if (QueryFullProcessImageNameW(p, 0, b, &n)) exe.assign(b, n);
        CloseHandle(p);
    }
    wchar_t title[256] = {};
    GetWindowTextW(fg, title, 256);
    if (exe.empty()) return title[0] ? title : L"Desktop";

    size_t k = exe.find_last_of(L"\\/");
    std::wstring stem = exe.substr(k == std::wstring::npos ? 0 : k + 1);
    if (stem.size() > 4 && lowerS(stem.substr(stem.size() - 4)) == L".exe") stem.resize(stem.size() - 4);
    std::wstring ls = lowerS(stem);
    if (const std::wstring* n = cfg.nameFor(ls)) return *n;

    // Java games (Minecraft) all run as javaw.exe: the window title says which game it is.
    if (ls == L"javaw" || ls == L"java") {
        std::wstring t = title;
        if (lowerS(t).rfind(L"minecraft", 0) == 0) return L"Minecraft";
        if (!t.empty() && t.size() < 60) return t;
    }
    std::wstring prod = versionString(exe, L"ProductName"), desc = versionString(exe, L"FileDescription");
    auto generic = [](const std::wstring& s) {
        std::wstring l = lowerS(s);
        return s.empty() || l.find(L"operating system") != std::wstring::npos || l.find(L"unreal") != std::wstring::npos ||
               l.find(L"unity") != std::wstring::npos || l.find(L"epic games") != std::wstring::npos ||
               l.find(L"bootstrap") != std::wstring::npos || l.find(L"launcher") != std::wstring::npos;
    };
    if (!generic(prod)) return prod;
    if (!generic(desc)) return desc;
    // Unreal games: "Game-Win64-Shipping"
    size_t ship = ls.find(L"-win64-shipping");
    if (ship != std::wstring::npos) return stem.substr(0, ship);
    if (title[0] && lstrlenW(title) < 60) return title;
    return stem;
}
