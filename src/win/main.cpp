// Lance: replay buffer that lives in the tray. Alt+Z saves the last minutes of the screen into
// Videos\Lance\<app that had focus>\.
#include "winutil.h"
#include "core/recorder.h"
#include <mfapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <mmsystem.h>
#include <future>

int runSelftest(const std::string& dir);
int runSoak(const std::string& dir, int seconds);
std::string appFolderFor(HWND fg, const Config& cfg);
bool parseHotkey(const std::string& s, UINT& mods, UINT& vk);

namespace {

constexpr UINT WM_TRAY = WM_APP + 1, WM_CLIPDONE = WM_APP + 2;
constexpr int kHotkeyId = 1;
enum { ID_CLIP = 100, ID_OPENDIR, ID_OPENLAST, ID_AUTOSTART, ID_CONFIG, ID_RELOAD, ID_QUIT };

struct App {
    Config cfg;
    Recorder rec;
    HWND wnd = nullptr;
    NOTIFYICONDATAW nid{};
    HICON icoRec = nullptr, icoErr = nullptr, icoCur = nullptr;
    bool hotOk = false;
    std::wstring lastClip, lastClipInfo;
    UINT taskbarCreated = 0;
} app;

HICON makeIcon(COLORREF fill) {
    const int S = 32;
    BITMAPV5HEADER bh{};
    bh.bV5Size = sizeof bh;
    bh.bV5Width = S; bh.bV5Height = -S; bh.bV5Planes = 1; bh.bV5BitCount = 32; bh.bV5Compression = BI_BITFIELDS;
    bh.bV5RedMask = 0x00FF0000; bh.bV5GreenMask = 0x0000FF00; bh.bV5BlueMask = 0x000000FF; bh.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, (BITMAPINFO*)&bh, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    auto* px = (uint32_t*)bits;
    // ring + dot, antialiased by coverage
    for (int y = 0; y < S; y++)
        for (int x = 0; x < S; x++) {
            double cov = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    double dx = x + (sx + 0.5) / 4 - S / 2.0, dy = y + (sy + 0.5) / 4 - S / 2.0, r = std::sqrt(dx * dx + dy * dy);
                    if (r < 7.5 || (r > 11 && r < 14.5)) cov += 1.0 / 16;
                }
            uint32_t a = (uint32_t)(cov * 255);
            uint32_t r = GetRValue(fill) * a / 255, g = GetGValue(fill) * a / 255, b = GetBValue(fill) * a / 255;
            px[y * S + x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    HBITMAP mask = CreateBitmap(S, S, 1, 1, nullptr);
    ICONINFO ii{TRUE, 0, 0, mask, color};
    HICON ico = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return ico;
}

// Short tones in memory for PlaySound.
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
    memcpy(&w[44], s.data(), s.size() * 2);
    return w;
}

void play(bool ok) {
    static auto good = makeWav({{880, 0.06}, {1320, 0.09}}, 0.22);
    static auto bad = makeWav({{300, 0.12}, {220, 0.18}}, 0.3);
    if (!app.cfg.sound && ok) return;
    PlaySoundW((LPCWSTR)(ok ? good : bad).data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

std::wstring fmtDur(double s) {
    int t = (int)std::lround(s);
    wchar_t b[32];
    swprintf(b, 32, L"%d:%02d", t / 60, t % 60);
    return b;
}

void updateTray(bool add = false) {
    auto s = app.rec.stats();
    bool bad = !s.error.empty() || !app.hotOk;
    std::wstring tip;
    if (!s.error.empty()) tip = L"Lance: " + widen(s.error);
    else if (!app.hotOk) tip = L"Lance: atalho " + widen(prettyHotkey(app.cfg.hotkey)) + L" ocupado por outro programa";
    else {
        wchar_t b[128];
        swprintf(b, 128, L"Lance: %dx%d %dfps \x2022 %s guardado (%.0f MB)", s.width, s.height, s.fps,
                 fmtDur(s.bufferedSec).c_str(), s.bufferMB);
        tip = b;
        if (!app.lastClipInfo.empty()) tip += L"\n\xDA" L"ltimo: " + app.lastClipInfo;
    }
    if (tip.size() > 127) tip.resize(127);
    app.nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
    HICON want = bad ? app.icoErr : app.icoRec;
    app.nid.hIcon = want;
    wcscpy_s(app.nid.szTip, tip.c_str());
    if (add) {
        Shell_NotifyIconW(NIM_ADD, &app.nid);
        app.nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &app.nid);
    } else {
        Shell_NotifyIconW(NIM_MODIFY, &app.nid);
    }
    app.icoCur = want;
}

void balloon(const std::wstring& title, const std::wstring& text) {
    NOTIFYICONDATAW n = app.nid;
    n.uFlags = NIF_INFO;
    wcsncpy_s(n.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(n.szInfo, text.c_str(), _TRUNCATE);
    n.dwInfoFlags = NIIF_WARNING | NIIF_NOSOUND;
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

bool autostartOn() {
    wchar_t v[MAX_PATH * 2];
    DWORD sz = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"Lance", RRF_RT_REG_SZ, nullptr, v, &sz) == ERROR_SUCCESS;
}

void setAutostart(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring v = L"\"" + std::wstring(exe) + L"\"";
        RegSetValueExW(k, L"Lance", 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * 2));
    } else {
        RegDeleteValueW(k, L"Lance");
    }
    RegCloseKey(k);
}

void registerHotkey() {
    UnregisterHotKey(app.wnd, kHotkeyId);
    UINT mods, vk;
    if (!parseHotkey(app.cfg.hotkey, mods, vk)) {
        logf("config: atalho \"%s\" invalido, usando alt+z", app.cfg.hotkey.c_str());
        app.cfg.hotkey = "alt+z";
    }
    app.hotOk = parseHotkey(app.cfg.hotkey, mods, vk) && RegisterHotKey(app.wnd, kHotkeyId, mods | MOD_NOREPEAT, vk);
    if (!app.hotOk) logf("atalho %s: RegisterHotKey falhou (%lu)", app.cfg.hotkey.c_str(), GetLastError());
    else logf("atalho: %s", prettyHotkey(app.cfg.hotkey).c_str());
}

void startRecording() {
    std::string err;
    app.rec.start(app.cfg, err);
}

void doClip() {
    std::string folder = appFolderFor(GetForegroundWindow(), app.cfg);
    logf("atalho: salvar clipe (foco: %s)", folder.c_str());
    HWND w = app.wnd;
    app.rec.clip(folder, [w](const ClipResult& r) { PostMessageW(w, WM_CLIPDONE, 0, (LPARAM) new ClipResult(r)); });
}

void showMenu() {
    HMENU m = CreatePopupMenu();
    std::wstring clipLabel = L"Salvar clipe agora\t" + widen(prettyHotkey(app.cfg.hotkey));
    AppendMenuW(m, MF_STRING, ID_CLIP, clipLabel.c_str());
    AppendMenuW(m, MF_STRING, ID_OPENDIR, L"Abrir pasta dos clipes");
    AppendMenuW(m, MF_STRING | (app.lastClip.empty() ? MF_GRAYED : 0), ID_OPENLAST, L"Mostrar \xFAltimo clipe");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (autostartOn() ? MF_CHECKED : 0), ID_AUTOSTART, L"Iniciar com o Windows");
    AppendMenuW(m, MF_STRING, ID_CONFIG, L"Abrir configura\xE7\xE3o");
    AppendMenuW(m, MF_STRING, ID_RELOAD, L"Recarregar configura\xE7\xE3o");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_QUIT, L"Sair");
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(app.wnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, p.x, p.y, 0, app.wnd, nullptr);
    PostMessageW(app.wnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}

LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == app.taskbarCreated && msg != 0) { updateTray(true); return 0; }
    switch (msg) {
    case WM_HOTKEY:
        if (wp == kHotkeyId) doClip();
        return 0;
    case WM_TRAY:
        switch (LOWORD(lp)) {
        case WM_CONTEXTMENU:
        case WM_RBUTTONUP: showMenu(); break;
        case WM_LBUTTONDBLCLK: ShellExecuteW(nullptr, L"open", widen(app.cfg.baseFolder()).c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
        }
        return 0;
    case WM_CLIPDONE: {
        std::unique_ptr<ClipResult> r((ClipResult*)lp);
        if (r->ok) {
            app.lastClip = widen(r->path);
            size_t k = app.lastClip.find_last_of(L'\\'), k2 = k == std::wstring::npos ? 0 : app.lastClip.find_last_of(L'\\', k - 1);
            std::wstring folder = k2 != std::wstring::npos && k != std::wstring::npos ? app.lastClip.substr(k2 + 1, k - k2 - 1) : L"";
            wchar_t b[96];
            swprintf(b, 96, L"%s %s (%.0f MB)", folder.c_str(), fmtDur(r->seconds).c_str(), r->bytes / 1048576.0);
            app.lastClipInfo = b;
            play(true);
        } else {
            play(false);
            balloon(L"Lance: clipe n\xE3o salvo", widen(r->error));
        }
        updateTray();
        return 0;
    }
    case WM_TIMER:
        updateTray();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_CLIP: doClip(); break;
        case ID_OPENDIR: {
            std::wstring d = widen(app.cfg.baseFolder());
            SHCreateDirectoryExW(nullptr, d.c_str(), nullptr);
            ShellExecuteW(nullptr, L"open", d.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }
        case ID_OPENLAST: {
            std::wstring args = L"/select,\"" + app.lastClip + L"\"";
            ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
            break;
        }
        case ID_AUTOSTART: setAutostart(!autostartOn()); break;
        case ID_CONFIG: ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + widen(app.cfg.path) + L"\"").c_str(), nullptr, SW_SHOWNORMAL); break;
        case ID_RELOAD:
            app.rec.stop();
            app.cfg.load(app.cfg.path);
            registerHotkey();
            startRecording();
            updateTray();
            break;
        case ID_QUIT: DestroyWindow(h); break;
        }
        return 0;
    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &app.nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);   // needed by DuplicateOutput1
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    MFStartup(MF_VERSION);
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc >= 3 && std::wstring(argv[1]) == L"--selftest") {
        int rc = runSelftest(narrow(argv[2]));
        MFShutdown();
        return rc;
    }
    if (argc >= 4 && std::wstring(argv[1]) == L"--soak") {
        int rc = runSoak(narrow(argv[2]), _wtoi(argv[3]));
        MFShutdown();
        return rc;
    }
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\LanceReplayBuffer");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"O Lance j\xE1 est\xE1 rodando (\xEDcone na bandeja, perto do rel\xF3gio).", L"Lance", MB_ICONINFORMATION);
        return 0;
    }
    logInit(exeDir() + "\\lance.log");
    app.cfg.load(exeDir() + "\\lance.ini");

    WNDCLASSW wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"LanceTray";
    RegisterClassW(&wc);
    app.wnd = CreateWindowW(wc.lpszClassName, L"Lance", 0, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    app.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    app.icoRec = makeIcon(RGB(235, 64, 52));
    app.icoErr = makeIcon(RGB(140, 140, 140));
    app.nid.cbSize = sizeof app.nid;
    app.nid.hWnd = app.wnd;
    app.nid.uID = 1;
    app.nid.uCallbackMessage = WM_TRAY;
    registerHotkey();
    startRecording();
    updateTray(true);
    if (!app.hotOk) balloon(L"Lance", L"O atalho " + widen(prettyHotkey(app.cfg.hotkey)) + L" est\xE1 em uso por outro programa (overlay da NVIDIA?). Troque em Abrir configura\xE7\xE3o.");
    SetTimer(app.wnd, 1, 2000, nullptr);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    app.rec.stop();
    MFShutdown();
    if (single) CloseHandle(single);
    return 0;
}
