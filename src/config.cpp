#include "config.h"
#include <shlobj.h>
#include <fstream>
#include <sstream>

static const char* kDefault =
    "# Lance - configuracao\n"
    "# Depois de mudar, use \"Recarregar configuracao\" no menu do icone da bandeja.\n"
    "# (recarregar reinicia a captura: o que estava guardado no buffer se perde)\n"
    "\n"
    "# atalho pra salvar o clipe. Ex.: alt+z, ctrl+shift+f9, f10\n"
    "atalho=alt+z\n"
    "\n"
    "# quantos minutos ficam guardados. O clipe pega isso, ou so o que veio depois do ultimo clipe.\n"
    "minutos=5\n"
    "\n"
    "fps=60\n"
    "\n"
    "# altura do video: 0 = resolucao do monitor. Ex.: 1080, 720 (clipes menores)\n"
    "altura=0\n"
    "\n"
    "# qualidade constante do encoder da placa (1-100). Mais alto = mais bonito e arquivo maior.\n"
    "qualidade=70\n"
    "\n"
    "# teto de bitrate (Mbps) nas cenas pesadas. 0 = automatico\n"
    "teto_mbps=0\n"
    "\n"
    "# pasta base dos clipes (vazio = Videos\\Lance). Dentro dela fica uma pasta por jogo/app.\n"
    "pasta=\n"
    "\n"
    "# 1 = grava o som do PC\n"
    "audio=1\n"
    "\n"
    "# 1 = mostra o cursor do mouse no video, 0 = esconde\n"
    "cursor=1\n"
    "\n"
    "# 1 = toca um bipe quando o clipe salva\n"
    "som=1\n"
    "\n"
    "# 0 = monitor principal; 1, 2... = outros monitores na ordem do Windows\n"
    "monitor=0\n"
    "\n"
    "[pastas]\n"
    "# executavel (sem .exe, minusculo) = nome da pasta\n"
    "# App que nao esta aqui usa o nome do produto que vem no .exe.\n"
    "valorant-win64-shipping=Valorant\n"
    "overwatch=Overwatch 2\n"
    "cs2=Counter-strike 2\n"
    "fpsaimtrainer-win64-shipping=FPSAimTrainer\n"
    "aimlab_tb=Aim Lab\n"
    "rainbowsix=Tom Clancy's Rainbow Six Siege\n"
    "rainbowsix_vulkan=Tom Clancy's Rainbow Six Siege\n"
    "rainbowsix_be=Tom Clancy's Rainbow Six Siege\n"
    "fortniteclient-win64-shipping=Fortnite\n"
    "brawlhalla=Brawlhalla\n"
    "discovery=THE FINALS\n"
    "gta5_enhanced=Grand Theft Auto V Enhanced\n"
    "risk of rain 2=Risk of Rain 2\n"
    "musedash=Muse Dash\n"
    "explorer=Desktop\n";

static std::wstring trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n"), b = s.find_last_not_of(L" \t\r\n");
    return a == std::wstring::npos ? L"" : s.substr(a, b - a + 1);
}

static std::wstring lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

void Config::load(const std::wstring& file) {
    path = file;
    *this = Config{};
    path = file;
    std::string text;
    {
        std::ifstream f(file, std::ios::binary);
        if (f) {
            std::stringstream ss;
            ss << f.rdbuf();
            text = ss.str();
        } else {
            std::ofstream o(file, std::ios::binary);
            o << kDefault;
            text = kDefault;
        }
    }
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF) text = text.substr(3);   // BOM
    std::wistringstream in(widen(text));
    std::wstring line;
    bool inNames = false;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == L'#' || line[0] == L';') continue;
        if (line[0] == L'[') { inNames = lower(line) == L"[pastas]"; continue; }
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring k = lower(trim(line.substr(0, eq))), v = trim(line.substr(eq + 1));
        if (inNames) {
            if (k.size() > 4 && k.substr(k.size() - 4) == L".exe") k.resize(k.size() - 4);
            if (!k.empty() && !v.empty()) names.push_back({k, v});
            continue;
        }
        double d = _wtof(v.c_str());
        if (k == L"atalho") hotkey = v;
        else if (k == L"minutos") minutes = clampv(d, 0.1, 60.0);
        else if (k == L"fps") fps = clampv((int)d, 10, 240);
        else if (k == L"altura") height = d <= 0 ? 0 : clampv((int)d, 144, 4320);
        else if (k == L"qualidade") quality = clampv((int)d, 1, 100);
        else if (k == L"teto_mbps") capMbps = clampv(d, 0.0, 500.0);
        else if (k == L"pasta") folder = v;
        else if (k == L"audio") audio = d != 0;
        else if (k == L"som") sound = d != 0;
        else if (k == L"cursor") cursor = d != 0;
        else if (k == L"monitor") monitor = clampv((int)d, 0, 16);
    }
    UINT m, vk;
    if (!parseHotkey(hotkey, m, vk)) {
        logf("config: atalho \"%s\" invalido, usando alt+z", narrow(hotkey).c_str());
        hotkey = L"alt+z";
    }
}

std::wstring Config::baseFolder() const {
    if (!folder.empty()) return folder;
    PWSTR p = nullptr;
    std::wstring v;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &p))) v = p;
    CoTaskMemFree(p);
    if (v.empty()) v = exeDir();
    return v + L"\\Lance";
}

const std::wstring* Config::nameFor(const std::wstring& stem) const {
    for (auto& n : names)
        if (n.first == stem) return &n.second;
    return nullptr;
}

bool parseHotkey(const std::wstring& s, UINT& mods, UINT& vk) {
    mods = 0;
    vk = 0;
    std::wstring t = lower(s);
    size_t p = 0;
    while (p <= t.size()) {
        size_t q = t.find(L'+', p);
        if (q == std::wstring::npos) q = t.size();
        std::wstring k = trim(t.substr(p, q - p));
        p = q + 1;
        if (k.empty()) continue;
        if (k == L"ctrl" || k == L"control") mods |= MOD_CONTROL;
        else if (k == L"alt") mods |= MOD_ALT;
        else if (k == L"shift") mods |= MOD_SHIFT;
        else if (k == L"win") mods |= MOD_WIN;
        else if (k.size() == 1 && ((k[0] >= L'a' && k[0] <= L'z') || (k[0] >= L'0' && k[0] <= L'9'))) vk = towupper(k[0]);
        else if (k[0] == L'f' && k.size() <= 3 && _wtoi(k.c_str() + 1) >= 1 && _wtoi(k.c_str() + 1) <= 24) vk = VK_F1 + _wtoi(k.c_str() + 1) - 1;
        else if (k == L"print" || k == L"prtsc" || k == L"printscreen") vk = VK_SNAPSHOT;
        else if (k == L"pause") vk = VK_PAUSE;
        else if (k == L"scroll" || k == L"scrolllock") vk = VK_SCROLL;
        else if (k == L"insert" || k == L"ins") vk = VK_INSERT;
        else if (k == L"delete" || k == L"del") vk = VK_DELETE;
        else if (k == L"home") vk = VK_HOME;
        else if (k == L"end") vk = VK_END;
        else if (k == L"pageup" || k == L"pgup") vk = VK_PRIOR;
        else if (k == L"pagedown" || k == L"pgdn") vk = VK_NEXT;
        else if (k.size() == 4 && k.substr(0, 3) == L"num" && iswdigit(k[3])) vk = VK_NUMPAD0 + (k[3] - L'0');
        else return false;
    }
    return vk != 0;
}

std::wstring prettyHotkey(const std::wstring& s) {
    std::wstring t = s, out;
    bool up = true;
    for (wchar_t c : t) {
        out += up ? (wchar_t)towupper(c) : c;
        up = c == L'+';
    }
    return out;
}
