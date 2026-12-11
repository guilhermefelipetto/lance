// Which app had focus when the hotkey was pressed (Windows side; the naming rules live in core/folders).
#include "winutil.h"
#include "core/folders.h"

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

std::string appFolderFor(HWND fg, const Config& cfg) {
    AppInfo app;
    if (!fg) { app.desktop = true; return folderNameFor(app, cfg); }
    wchar_t cls[128] = {};
    GetClassNameW(fg, cls, 128);
    std::wstring c = cls;
    if (c == L"Progman" || c == L"WorkerW" || c == L"Shell_TrayWnd" || c == L"Shell_SecondaryTrayWnd") {
        app.desktop = true;
        return folderNameFor(app, cfg);
    }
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
    app.title = narrow(title);
    if (!exe.empty()) {
        std::wstring stem = fs::path(exe).stem().wstring();
        app.exeStem = narrow(stem);
        app.versionString = [exe](const char* key) { return narrow(versionString(exe, widen(key).c_str())); };
    }
    return folderNameFor(app, cfg);
}
