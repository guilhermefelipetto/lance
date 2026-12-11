#include "folders.h"

std::string folderNameFor(const AppInfo& app, const Config& cfg) {
    if (app.desktop) return "Desktop";
    if (app.exeStem.empty()) return app.title.empty() ? "Desktop" : app.title;
    const std::string& stem = app.exeStem;
    std::string ls = lowerAscii(stem);
    if (const std::string* n = cfg.nameFor(ls)) return *n;

    // Java games (Minecraft) all run as javaw/java: the window title says which game it is.
    if (ls == "javaw" || ls == "java") {
        if (lowerAscii(app.title).rfind("minecraft", 0) == 0) return "Minecraft";
        if (!app.title.empty() && utf8Length(app.title) < 60) return app.title;
    }
    auto generic = [](const std::string& s) {
        std::string l = lowerAscii(s);
        return s.empty() || l.find("operating system") != std::string::npos || l.find("unreal") != std::string::npos ||
               l.find("unity") != std::string::npos || l.find("epic games") != std::string::npos ||
               l.find("bootstrap") != std::string::npos || l.find("launcher") != std::string::npos;
    };
    if (app.versionString) {
        std::string prod = app.versionString("ProductName");
        if (!generic(prod)) return prod;
        std::string desc = app.versionString("FileDescription");
        if (!generic(desc)) return desc;
    }
    // Unreal games: "Game-Win64-Shipping"
    size_t ship = ls.find("-win64-shipping");
    if (ship != std::string::npos) return stem.substr(0, ship);
    if (!app.title.empty() && utf8Length(app.title) < 60) return app.title;
    return stem;
}
