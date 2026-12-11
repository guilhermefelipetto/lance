#include "config.h"
#include <fstream>
#include <sstream>

#ifdef _WIN32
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
#else
static const char* kDefault =
    "# Lance - configuracao\n"
    "# Depois de mudar, use \"Recarregar configuracao\" no menu do icone da bandeja.\n"
    "# (recarregar reinicia a captura: o que estava guardado no buffer se perde)\n"
    "\n"
    "# atalho pra salvar o clipe (vira um atalho do GNOME). Ex.: alt+z, ctrl+shift+f9, f10\n"
    "atalho=alt+z\n"
    "\n"
    "# quantos minutos ficam guardados. O clipe pega isso, ou so o que veio depois do ultimo clipe.\n"
    "minutos=5\n"
    "\n"
    "fps=60\n"
    "\n"
    "# qualidade constante do encoder da placa (1-100). Mais alto = mais bonito e arquivo maior.\n"
    "qualidade=70\n"
    "\n"
    "# teto de bitrate (Mbps) nas cenas pesadas. 0 = automatico\n"
    "teto_mbps=0\n"
    "\n"
    "# pasta base dos clipes (vazio = ~/Videos/Lance). Dentro dela fica uma pasta por jogo/app.\n"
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
    "[pastas]\n"
    "# executavel (sem .exe, minusculo) = nome da pasta. Jogos do Proton usam o nome do .exe do Windows.\n"
    "# App que nao esta aqui usa o nome do jogo na Steam ou o nome do app no sistema.\n"
    "cs2=Counter-strike 2\n"
    "fpsaimtrainer-win64-shipping=FPSAimTrainer\n"
    "aimlab_tb=Aim Lab\n"
    "brawlhalla=Brawlhalla\n"
    "discovery=THE FINALS\n"
    "risk of rain 2=Risk of Rain 2\n"
    "musedash=Muse Dash\n"
    "nautilus=Desktop\n";
#endif

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

void Config::load(const std::string& file) {
    *this = Config{};
    path = file;
    std::string text;
    {
        std::ifstream f(u8path(file), std::ios::binary);
        if (f) {
            std::stringstream ss;
            ss << f.rdbuf();
            text = ss.str();
        } else {
            std::ofstream o(u8path(file), std::ios::binary);
            o << kDefault;
            text = kDefault;
        }
    }
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF) text = text.substr(3);   // BOM
    std::istringstream in(text);
    std::string line;
    bool inNames = false;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') { inNames = lowerAscii(line) == "[pastas]"; continue; }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = lowerAscii(trim(line.substr(0, eq))), v = trim(line.substr(eq + 1));
        if (inNames) {
            if (k.size() > 4 && k.substr(k.size() - 4) == ".exe") k.resize(k.size() - 4);
            if (!k.empty() && !v.empty()) names.push_back({k, v});
            continue;
        }
        double d = std::strtod(v.c_str(), nullptr);
        if (k == "atalho") hotkey = v;
        else if (k == "minutos") minutes = clampv(d, 0.1, 60.0);
        else if (k == "fps") fps = clampv((int)d, 10, 240);
        else if (k == "altura") height = d <= 0 ? 0 : clampv((int)d, 144, 4320);
        else if (k == "qualidade") quality = clampv((int)d, 1, 100);
        else if (k == "teto_mbps") capMbps = clampv(d, 0.0, 500.0);
        else if (k == "pasta") folder = v;
        else if (k == "audio") audio = d != 0;
        else if (k == "som") sound = d != 0;
        else if (k == "cursor") cursor = d != 0;
        else if (k == "monitor") monitor = clampv((int)d, 0, 16);
    }
}

std::string Config::baseFolder() const {
    if (!folder.empty()) return folder;
    std::string v = videosDir();
    if (v.empty()) v = exeDir();
    return u8str(u8path(v) / "Lance");
}

const std::string* Config::nameFor(const std::string& stem) const {
    for (auto& n : names)
        if (n.first == stem) return &n.second;
    return nullptr;
}

std::string prettyHotkey(const std::string& s) {
    std::string out;
    bool up = true;
    for (char c : s) {
        out += up && c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
        up = c == '+';
    }
    return out;
}
