#include "lnx.h"
#include "core/wav.h"
#include <glib.h>
#include <fstream>
#include <sstream>
#include <unistd.h>
#include <climits>
#include <pwd.h>

std::string homeDir() {
    const char* h = getenv("HOME");
    if (h && *h) return h;
    passwd* pw = getpwuid(getuid());
    return pw && pw->pw_dir ? pw->pw_dir : "/tmp";
}

std::string configDir() {
    const char* x = getenv("XDG_CONFIG_HOME");
    fs::path base = x && *x ? fs::path(x) : fs::path(homeDir()) / ".config";
    fs::path d = base / "lance";
    std::error_code ec;
    fs::create_directories(d, ec);
    return d.string();
}

std::string exePath() {
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    return n > 0 ? std::string(buf, (size_t)n) : "lance";
}

std::string readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool writeFileIfChanged(const std::string& path, const std::string& data) {
    if (readFile(path) == data && fs::exists(path)) return false;
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ofstream o(path, std::ios::binary | std::ios::trunc);
    o << data;
    return true;
}

bool spawnDetached(const std::vector<std::string>& argv) {
    std::vector<char*> a;
    for (auto& s : argv) a.push_back(const_cast<char*>(s.c_str()));
    a.push_back(nullptr);
    GError* e = nullptr;
    // Without G_SPAWN_DO_NOT_REAP_CHILD glib reaps the child itself: no zombies.
    gboolean ok = g_spawn_async(nullptr, a.data(), nullptr,
                                (GSpawnFlags)(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
                                nullptr, nullptr, nullptr, &e);
    if (!ok) {
        logf("spawn %s: %s", argv.empty() ? "?" : argv[0].c_str(), e ? e->message : "?");
        if (e) g_error_free(e);
    }
    return ok;
}

void notify(const std::string& title, const std::string& body) {
    spawnDetached({"notify-send", "-a", "Lance", "-i", configDir() + "/icons/lance-rec.svg", title, body});
}

void playBeep(bool ok) {
    std::string path = configDir() + (ok ? "/ok.wav" : "/erro.wav");
    if (!fs::exists(path)) {
        auto w = ok ? okBeep() : errorBeep();
        writeFileIfChanged(path, std::string(w.begin(), w.end()));
    }
    static const bool havePw = [] {
        gchar* p = g_find_program_in_path("pw-play");
        bool r = p != nullptr;
        g_free(p);
        return r;
    }();
    spawnDetached({havePw ? "pw-play" : "paplay", path});
}
