// Lance for Linux (GNOME): replay buffer in the tray. The hotkey is a GNOME shortcut that runs `lance --clip`,
// which tells the running Lance to save the last minutes into ~/Videos/Lance/<app that had focus>/.
#include "core/recorder.h"
#include "lnx.h"
#include "focus.h"
#include <gtk/gtk.h>
#include <glib-unix.h>
#include <libayatana-appindicator/app-indicator.h>
#include <sys/socket.h>
#include <cerrno>
#include <csignal>
#include <sys/un.h>
#include <unistd.h>

int runSelftest(const std::string& dir);
int runSoak(const std::string& dir, int seconds);

namespace {

struct App {
    Config cfg;
    Recorder rec;
    AppIndicator* ind = nullptr;
    GtkWidget* statusItem = nullptr;
    GtkWidget* clipItem = nullptr;
    GtkWidget* lastItem = nullptr;
    GtkWidget* autoItem = nullptr;
    bool settingAuto = false;
    bool iconBad = false;
    std::string lastClip, lastClipInfo;
    int sock = -1;
} app;

const char* kIconRec =
    "<svg xmlns='http://www.w3.org/2000/svg' width='32' height='32'><circle cx='16' cy='16' r='7.5' fill='#EB4034'/>"
    "<circle cx='16' cy='16' r='12.75' fill='none' stroke='#EB4034' stroke-width='3.5'/></svg>\n";
const char* kIconErr =
    "<svg xmlns='http://www.w3.org/2000/svg' width='32' height='32'><circle cx='16' cy='16' r='7.5' fill='#8C8C8C'/>"
    "<circle cx='16' cy='16' r='12.75' fill='none' stroke='#8C8C8C' stroke-width='3.5'/></svg>\n";

std::string socketPath() {
    const char* r = getenv("XDG_RUNTIME_DIR");
    return std::string(r && *r ? r : "/tmp") + "/lance.sock";
}

std::string iconsDir() { return configDir() + "/icons"; }
std::string autostartFile() { return homeDir() + "/.config/autostart/lance.desktop"; }

std::string desktopEntry(bool autostart) {
    std::string e = "[Desktop Entry]\nType=Application\nName=Lance\nComment=Replay buffer: salva os ultimos minutos da tela\n"
                    "Exec=\"" + exePath() + "\"\nIcon=" + iconsDir() + "/lance-rec.svg\nTerminal=false\nCategories=AudioVideo;Video;\n";
    if (autostart) e += "X-GNOME-Autostart-enabled=true\nX-GNOME-Autostart-Delay=5\n";
    return e;
}

std::string fmtDur(double s) {
    int t = (int)std::lround(s);
    char b[32];
    snprintf(b, sizeof b, "%d:%02d", t / 60, t % 60);
    return b;
}

// "alt+z" -> "<Alt>z" (GNOME accelerator)
std::string gnomeAccel(const std::string& hk) {
    std::string t = lowerAscii(hk), out, key;
    size_t p = 0;
    while (p <= t.size()) {
        size_t q = t.find('+', p);
        if (q == std::string::npos) q = t.size();
        std::string k = t.substr(p, q - p);
        p = q + 1;
        k.erase(0, k.find_first_not_of(' '));
        k.erase(k.find_last_not_of(' ') + 1);
        if (k.empty()) continue;
        if (k == "ctrl" || k == "control") out += "<Control>";
        else if (k == "alt") out += "<Alt>";
        else if (k == "shift") out += "<Shift>";
        else if (k == "win" || k == "super") out += "<Super>";
        else if (k.size() == 1) key = k;
        else if (k[0] == 'f' && k.size() <= 3 && atoi(k.c_str() + 1) >= 1) key = "F" + k.substr(1);
        else if (k == "print" || k == "prtsc" || k == "printscreen") key = "Print";
        else if (k == "pause") key = "Pause";
        else if (k == "scroll" || k == "scrolllock") key = "Scroll_Lock";
        else if (k == "insert" || k == "ins") key = "Insert";
        else if (k == "delete" || k == "del") key = "Delete";
        else if (k == "home") key = "Home";
        else if (k == "end") key = "End";
        else if (k == "pageup" || k == "pgup") key = "Page_Up";
        else if (k == "pagedown" || k == "pgdn") key = "Page_Down";
        else if (k.size() == 4 && k.rfind("num", 0) == 0) key = std::string("KP_") + k[3];
        else return {};
    }
    return key.empty() ? std::string() : out + key;
}

// The hotkey is a GNOME custom shortcut (Settings > Keyboard) that runs `lance --clip`.
void ensureShortcut() {
    std::string accel = gnomeAccel(app.cfg.hotkey);
    if (accel.empty()) {
        logf("config: atalho \"%s\" invalido, usando alt+z", app.cfg.hotkey.c_str());
        app.cfg.hotkey = "alt+z";
        accel = "<Alt>z";
    }
    GSettingsSchemaSource* src = g_settings_schema_source_get_default();
    GSettingsSchema* schema = src ? g_settings_schema_source_lookup(src, "org.gnome.settings-daemon.plugins.media-keys", TRUE) : nullptr;
    if (!schema) { logf("atalho: GNOME sem atalhos personalizados (nao e GNOME?)"); return; }
    g_settings_schema_unref(schema);
    const char* path = "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/lance/";
    GSettings* mk = g_settings_new("org.gnome.settings-daemon.plugins.media-keys");
    gchar** list = g_settings_get_strv(mk, "custom-keybindings");
    bool has = false;
    std::vector<const gchar*> nl;
    for (gchar** p = list; p && *p; p++) { has = has || g_strcmp0(*p, path) == 0; nl.push_back(*p); }
    if (!has) {
        nl.push_back(path);
        nl.push_back(nullptr);
        g_settings_set_strv(mk, "custom-keybindings", nl.data());
    }
    g_strfreev(list);
    g_object_unref(mk);
    GSettings* kb = g_settings_new_with_path("org.gnome.settings-daemon.plugins.media-keys.custom-keybinding", path);
    std::string cmd = "'" + exePath() + "' --clip";
    g_settings_set_string(kb, "name", "Lance: salvar clipe");
    g_settings_set_string(kb, "command", cmd.c_str());
    g_settings_set_string(kb, "binding", accel.c_str());
    g_object_unref(kb);
    g_settings_sync();
    logf("atalho: %s (atalho do GNOME -> %s)", prettyHotkey(app.cfg.hotkey).c_str(), cmd.c_str());
}

void setIcon(bool bad) {
    if (bad == app.iconBad) return;
    app.iconBad = bad;
    app_indicator_set_icon_full(app.ind, bad ? "lance-err" : "lance-rec", "Lance");
}

gboolean updateStatus(gpointer) {
    auto s = app.rec.stats();
    std::string text;
    if (!s.error.empty()) text = "Lance: " + s.error;
    else if (!s.capturing && s.frames == 0) text = "Lance: iniciando a captura...";
    else {
        char b[160];
        snprintf(b, sizeof b, "%dx%d %dfps \xE2\x80\xA2 %s guardado (%.0f MB)", s.width, s.height, s.fps, fmtDur(s.bufferedSec).c_str(), s.bufferMB);
        text = b;
    }
    gtk_menu_item_set_label(GTK_MENU_ITEM(app.statusItem), text.c_str());
    setIcon(!s.error.empty());
    return G_SOURCE_CONTINUE;
}

struct DoneMsg {
    ClipResult r;
};

gboolean onClipDone(gpointer p) {
    std::unique_ptr<DoneMsg> m((DoneMsg*)p);
    const ClipResult& r = m->r;
    if (r.ok) {
        app.lastClip = r.path;
        fs::path path(r.path);
        char b[200];
        snprintf(b, sizeof b, "%s %s (%.0f MB)", path.parent_path().filename().c_str(), fmtDur(r.seconds).c_str(), r.bytes / 1048576.0);
        app.lastClipInfo = b;
        gtk_menu_item_set_label(GTK_MENU_ITEM(app.lastItem), ("Mostrar \xC3\xBAltimo clipe: " + app.lastClipInfo).c_str());
        gtk_widget_set_sensitive(app.lastItem, TRUE);
        if (app.cfg.sound) playBeep(true);
    } else {
        playBeep(false);
        notify("Lance: clipe n\xC3\xA3o salvo", r.error);
    }
    return G_SOURCE_REMOVE;
}

void doClip() {
    std::string folder = focusFolder(app.cfg);
    logf("atalho: salvar clipe (foco: %s)", folder.c_str());
    app.rec.clip(folder, [](const ClipResult& r) { g_idle_add(onClipDone, new DoneMsg{r}); });
}

void openPath(const std::string& p) { spawnDetached({"xdg-open", p}); }

void showInFolder(const std::string& file) {
    // The file manager's "show this file" (Nautilus highlights it); falls back to opening the folder.
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    bool ok = false;
    if (bus) {
        gchar* uri = g_filename_to_uri(file.c_str(), nullptr, nullptr);
        if (uri) {
            const gchar* uris[] = {uri, nullptr};
            GVariant* r = g_dbus_connection_call_sync(bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
                                                      "org.freedesktop.FileManager1", "ShowItems", g_variant_new("(^ass)", uris, ""),
                                                      nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr);
            ok = r != nullptr;
            if (r) g_variant_unref(r);
            g_free(uri);
        }
        g_object_unref(bus);
    }
    if (!ok) openPath(fs::path(file).parent_path().string());
}

void startRecording() {
    std::string err;
    app.rec.start(app.cfg, err);
}

void reload() {
    app.rec.stop();
    app.cfg.load(configDir() + "/lance.ini");
    ensureShortcut();
    gtk_menu_item_set_label(GTK_MENU_ITEM(app.clipItem), ("Salvar clipe agora (" + prettyHotkey(app.cfg.hotkey) + ")").c_str());
    startRecording();
}

GtkWidget* addItem(GtkWidget* menu, const char* label, GCallback cb) {
    GtkWidget* it = gtk_menu_item_new_with_label(label);
    if (cb) g_signal_connect(it, "activate", cb, nullptr);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), it);
    return it;
}

void buildTray() {
    writeFileIfChanged(iconsDir() + "/lance-rec.svg", kIconRec);
    writeFileIfChanged(iconsDir() + "/lance-err.svg", kIconErr);
    app.ind = app_indicator_new("lance", "lance-rec", APP_INDICATOR_CATEGORY_APPLICATION_STATUS);
    app_indicator_set_icon_theme_path(app.ind, iconsDir().c_str());
    app_indicator_set_icon_full(app.ind, "lance-rec", "Lance");
    app_indicator_set_title(app.ind, "Lance");
    GtkWidget* menu = gtk_menu_new();
    app.statusItem = addItem(menu, "Lance: iniciando...", nullptr);
    gtk_widget_set_sensitive(app.statusItem, FALSE);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    app.clipItem = addItem(menu, ("Salvar clipe agora (" + prettyHotkey(app.cfg.hotkey) + ")").c_str(), G_CALLBACK(+[](GtkMenuItem*, gpointer) { doClip(); }));
    addItem(menu, "Abrir pasta dos clipes", G_CALLBACK(+[](GtkMenuItem*, gpointer) {
        std::error_code ec;
        fs::create_directories(app.cfg.baseFolder(), ec);
        openPath(app.cfg.baseFolder());
    }));
    app.lastItem = addItem(menu, "Mostrar \xC3\xBAltimo clipe", G_CALLBACK(+[](GtkMenuItem*, gpointer) {
        if (!app.lastClip.empty()) showInFolder(app.lastClip);
    }));
    gtk_widget_set_sensitive(app.lastItem, FALSE);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    app.autoItem = gtk_check_menu_item_new_with_label("Iniciar com o sistema");
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(app.autoItem), fs::exists(autostartFile()));
    g_signal_connect(app.autoItem, "toggled", G_CALLBACK(+[](GtkCheckMenuItem* it, gpointer) {
        std::error_code ec;
        if (gtk_check_menu_item_get_active(it)) writeFileIfChanged(autostartFile(), desktopEntry(true));
        else fs::remove(autostartFile(), ec);
    }), nullptr);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), app.autoItem);
    addItem(menu, "Abrir configura\xC3\xA7\xC3\xA3o", G_CALLBACK(+[](GtkMenuItem*, gpointer) { openPath(configDir() + "/lance.ini"); }));
    addItem(menu, "Recarregar configura\xC3\xA7\xC3\xA3o", G_CALLBACK(+[](GtkMenuItem*, gpointer) { reload(); }));
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    addItem(menu, "Sair", G_CALLBACK(+[](GtkMenuItem*, gpointer) { gtk_main_quit(); }));
    gtk_widget_show_all(menu);
    app_indicator_set_menu(app.ind, GTK_MENU(menu));
    app_indicator_set_status(app.ind, APP_INDICATOR_STATUS_ACTIVE);
}

// --- single instance + `lance --clip` (a Unix socket in the user's runtime dir)

int connectRunning() {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s", socketPath().c_str());
    if (connect(fd, (sockaddr*)&a, sizeof a) == 0) return fd;
    close(fd);
    return -1;
}

gboolean onSocket(gint fd, GIOCondition, gpointer) {
    int c = accept4(fd, nullptr, nullptr, SOCK_CLOEXEC);
    if (c < 0) return G_SOURCE_CONTINUE;
    char buf[64] = {};
    ssize_t n = read(c, buf, sizeof buf - 1);
    close(c);
    std::string cmd(buf, n > 0 ? (size_t)n : 0);
    if (cmd.rfind("clip", 0) == 0) doClip();
    return G_SOURCE_CONTINUE;
}

bool listenSocket() {
    std::string p = socketPath();
    unlink(p.c_str());   // stale socket from a crash (a live instance was ruled out before)
    app.sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s", p.c_str());
    if (bind(app.sock, (sockaddr*)&a, sizeof a) < 0 || listen(app.sock, 4) < 0) {
        logf("socket %s: %s", p.c_str(), strerror(errno));
        return false;
    }
    g_unix_fd_add(app.sock, G_IO_IN, onSocket, nullptr);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::string a1 = argc > 1 ? argv[1] : "";
    if (a1 == "--selftest" && argc >= 3) return runSelftest(argv[2]);
    if (a1 == "--soak" && argc >= 4) return runSoak(argv[2], atoi(argv[3]));
    if (a1 == "--clip") {
        int fd = connectRunning();
        if (fd < 0) {
            notify("Lance n\xC3\xA3o est\xC3\xA1 rodando", "Abra o Lance pra poder salvar clipes.");
            return 1;
        }
        ssize_t w = write(fd, "clip\n", 5);
        close(fd);
        return w == 5 ? 0 : 1;
    }
    if (int fd = connectRunning(); fd >= 0) {
        close(fd);
        notify("Lance", "O Lance j\xC3\xA1 est\xC3\xA1 rodando (\xC3\xAD" "cone na barra de cima).");
        return 0;
    }
    gtk_init(&argc, &argv);
    logInit(configDir() + "/lance.log");
    app.cfg.load(configDir() + "/lance.ini");
    listenSocket();
    // App grid entry, so Lance can be opened from Activities.
    writeFileIfChanged(homeDir() + "/.local/share/applications/lance.desktop", desktopEntry(false));
    if (fs::exists(autostartFile())) writeFileIfChanged(autostartFile(), desktopEntry(true));   // follow the exe if it moved
    ensureShortcut();
    if (!ensureFocusExtension()) {
        logf("foco: extensao ainda nao carregou (Wayland: sair e entrar na sessao; X11: Alt+F2, r)");
        const char* st = getenv("XDG_SESSION_TYPE");
        bool x11 = st && std::strcmp(st, "x11") == 0;
        notify("Lance", std::string("Pra separar os clipes por jogo, ") +
                            (x11 ? "aperte Alt+F2, digite r e Enter (reinicia o GNOME e ativa a extens\xC3\xA3o do Lance). "
                                 : "saia e entre de novo na sess\xC3\xA3o uma vez (ativa a extens\xC3\xA3o do Lance). ") +
                            "At\xC3\xA9 l\xC3\xA1 os clipes v\xC3\xA3o pra pasta Outros.");
    }
    buildTray();
    startRecording();
    g_timeout_add(2000, updateStatus, nullptr);
    // Logout / kill: leave like "Sair" (stops the capture, removes the socket).
    for (int sig : {SIGTERM, SIGINT, SIGHUP})
        g_unix_signal_add(sig, +[](gpointer) -> gboolean { gtk_main_quit(); return G_SOURCE_REMOVE; }, nullptr);
    gtk_main();
    app.rec.stop();
    if (app.sock >= 0) {
        close(app.sock);
        unlink(socketPath().c_str());
    }
    return 0;
}
