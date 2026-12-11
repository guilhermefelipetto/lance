// Linux implementations of the small platform hooks the core needs.
#include "core/backend.h"
#include "lnx.h"
#include "focus.h"
#include <sys/resource.h>
#include <unistd.h>

void platformThreadInit() {}
void platformThreadExit() {}

// XDG_VIDEOS_DIR from ~/.config/user-dirs.dirs ("~/Vídeos" on a pt-BR install).
std::string videosDir() {
    std::string text = readFile(homeDir() + "/.config/user-dirs.dirs");
    size_t k = text.find("XDG_VIDEOS_DIR=\"");
    if (k != std::string::npos) {
        size_t s = k + 16, e = text.find('"', s);
        std::string v = text.substr(s, e - s);
        if (v.rfind("$HOME", 0) == 0) v = homeDir() + v.substr(5);
        if (!v.empty() && v != homeDir()) return v;
    }
    return homeDir() + "/Videos";
}

ProcStats procStats() {
    ProcStats s;
    rusage ru{};
    getrusage(RUSAGE_SELF, &ru);
    s.cpuSec = ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6 + ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
    std::string st = readFile("/proc/self/status");
    auto kb = [&](const char* key) {
        size_t k = st.find(key);
        return k == std::string::npos ? 0.0 : std::strtod(st.c_str() + k + std::strlen(key), nullptr);
    };
    s.residentMB = kb("VmRSS:") / 1024.0;
    s.privateMB = (kb("RssAnon:") + kb("VmSwap:")) / 1024.0;   // anonymous memory, resident or swapped out
    s.cpus = (int)sysconf(_SC_NPROCESSORS_ONLN);
    return s;
}

std::string focusedFolderNow() {
    Config real;
    real.load(configDir() + "/lance.ini");
    return focusFolder(real);
}
