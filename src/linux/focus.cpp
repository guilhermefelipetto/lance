// Which app had focus when the hotkey was pressed. Wayland doesn't tell apps that, so a tiny GNOME Shell
// extension (installed by Lance) answers over D-Bus with the focused window's class, title and pid.
#include "focus.h"
#include "lnx.h"
#include <gio/gio.h>
#include <fstream>
#include <regex>
#include <sstream>

namespace {

const char* kUuid = "lance-focus@guilhermefelipetto";
const char* kObj = "/io/github/guilhermefelipetto/LanceFocus";
const char* kIface = "io.github.guilhermefelipetto.LanceFocus";

const char* kMetadata = R"json({
  "uuid": "lance-focus@guilhermefelipetto",
  "name": "Lance (app em foco)",
  "description": "Diz ao Lance qual app esta em foco, pra separar os clipes por jogo.",
  "shell-version": ["45", "46", "47", "48", "49"],
  "version": 1
}
)json";

const char* kExtension = R"js(import Gio from 'gi://Gio';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const IFACE = `<node>
  <interface name="io.github.guilhermefelipetto.LanceFocus">
    <method name="Focused">
      <arg type="s" direction="out" name="wmClass"/>
      <arg type="s" direction="out" name="title"/>
      <arg type="i" direction="out" name="pid"/>
    </method>
  </interface>
</node>`;

export default class LanceFocus extends Extension {
    enable() {
        this._impl = Gio.DBusExportedObject.wrapJSObject(IFACE, this);
        this._impl.export(Gio.DBus.session, '/io/github/guilhermefelipetto/LanceFocus');
    }

    disable() {
        this._impl?.unexport();
        this._impl = null;
    }

    Focused() {
        const w = global.display.focus_window;
        if (!w)
            return ['', '', 0];
        return [w.get_wm_class() ?? '', w.get_title() ?? '', w.get_pid() ?? 0];
    }
}
)js";

std::string extDir() { return homeDir() + "/.local/share/gnome-shell/extensions/" + kUuid; }

std::string baseName(const std::string& p) {
    size_t k = p.find_last_of("/\\");
    return k == std::string::npos ? p : p.substr(k + 1);
}

std::string stripExe(std::string s) {
    if (s.size() > 4 && lowerAscii(s.substr(s.size() - 4)) == ".exe") s.resize(s.size() - 4);
    return s;
}

// Steam games under Proton have the window class "steam_app_<id>": the library says the name.
std::string steamName(const std::string& id) {
    std::vector<std::string> libs;
    for (const char* root : {"/.steam/steam", "/.local/share/Steam", "/snap/steam/common/.local/share/Steam",
                             "/.var/app/com.valvesoftware.Steam/.local/share/Steam"}) {
        std::string r = homeDir() + root;
        if (!fs::exists(r + "/steamapps")) continue;
        libs.push_back(r);
        std::string vdf = readFile(r + "/steamapps/libraryfolders.vdf");
        std::regex path(R"re("path"\s+"([^"]+)")re");
        for (std::sregex_iterator it(vdf.begin(), vdf.end(), path), end; it != end; ++it) libs.push_back((*it)[1].str());
    }
    std::regex name(R"re("name"\s+"([^"]+)")re");
    for (auto& l : libs) {
        std::string acf = readFile(l + "/steamapps/appmanifest_" + id + ".acf");
        std::smatch m;
        if (!acf.empty() && std::regex_search(acf, m, name)) return m[1].str();
    }
    return {};
}

// The app's name from its .desktop file (StartupWMClass or the file name matches the window class).
std::string desktopName(const std::string& wmClass) {
    if (wmClass.empty()) return {};
    std::string lc = lowerAscii(wmClass);
    for (std::string dir : {homeDir() + "/.local/share/applications", std::string("/usr/share/applications"),
                            std::string("/var/lib/snapd/desktop/applications"), std::string("/var/lib/flatpak/exports/share/applications"),
                            homeDir() + "/.local/share/flatpak/exports/share/applications"}) {
        std::error_code ec;
        for (auto& e : fs::directory_iterator(dir, ec)) {
            if (e.path().extension() != ".desktop") continue;
            std::string stem = lowerAscii(e.path().stem().string());
            std::string text = readFile(e.path().string());
            std::string nameV, wmV;
            bool inEntry = false;
            std::istringstream in(text);
            std::string line;
            while (std::getline(in, line)) {
                if (!line.empty() && line[0] == '[') { inEntry = line.rfind("[Desktop Entry]", 0) == 0; continue; }
                if (!inEntry) continue;
                if (line.rfind("Name=", 0) == 0 && nameV.empty()) nameV = line.substr(5);
                else if (line.rfind("StartupWMClass=", 0) == 0) wmV = lowerAscii(line.substr(15));
            }
            if (!nameV.empty() && (wmV == lc || stem == lc || (stem.size() > lc.size() && stem.substr(stem.size() - lc.size() - 1) == "." + lc)))
                return nameV;
        }
    }
    return {};
}

}  // namespace

bool ensureFocusExtension() {
    std::string d = extDir();
    bool wrote = writeFileIfChanged(d + "/metadata.json", kMetadata);
    wrote = writeFileIfChanged(d + "/extension.js", kExtension) || wrote;
    // Turn it on: add to the enabled list (works even before the shell knows the files) and ask the shell.
    GSettingsSchemaSource* src = g_settings_schema_source_get_default();
    GSettingsSchema* schema = src ? g_settings_schema_source_lookup(src, "org.gnome.shell", TRUE) : nullptr;
    if (schema) {
        g_settings_schema_unref(schema);
        GSettings* s = g_settings_new("org.gnome.shell");
        gchar** list = g_settings_get_strv(s, "enabled-extensions");
        bool has = false;
        for (gchar** p = list; p && *p; p++) has = has || g_strcmp0(*p, kUuid) == 0;
        if (!has) {
            std::vector<const gchar*> nl;
            for (gchar** p = list; p && *p; p++) nl.push_back(*p);
            nl.push_back(kUuid);
            nl.push_back(nullptr);
            g_settings_set_strv(s, "enabled-extensions", nl.data());
            g_settings_sync();
        }
        g_strfreev(list);
        g_object_unref(s);
    }
    if (GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr)) {
        GVariant* r = g_dbus_connection_call_sync(bus, "org.gnome.Shell.Extensions", "/org/gnome/Shell/Extensions",
                                                  "org.gnome.Shell.Extensions", "EnableExtension", g_variant_new("(s)", kUuid),
                                                  nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr);
        if (r) g_variant_unref(r);
        g_object_unref(bus);
    }
    if (wrote) logf("foco: extensao do GNOME instalada em %s", d.c_str());
    return focusExtensionWorks();
}

static bool queryFocus(std::string& wmClass, std::string& title, int& pid) {
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) return false;
    GVariant* r = g_dbus_connection_call_sync(bus, "org.gnome.Shell", kObj, kIface, "Focused", nullptr, G_VARIANT_TYPE("(ssi)"),
                                              G_DBUS_CALL_FLAGS_NONE, 300, nullptr, nullptr);
    g_object_unref(bus);
    if (!r) return false;
    const gchar *c = nullptr, *t = nullptr;
    gint32 p = 0;
    g_variant_get(r, "(&s&si)", &c, &t, &p);
    wmClass = c ? c : "";
    title = t ? t : "";
    pid = p;
    g_variant_unref(r);
    return true;
}

bool focusExtensionWorks() {
    std::string c, t;
    int p = 0;
    return queryFocus(c, t, p);
}

std::string focusFolder(const Config& cfg) {
    std::string wmClass, title;
    int pid = 0;
    AppInfo app;
    if (!queryFocus(wmClass, title, pid)) {
        app.title = "Outros";   // extension not active yet (needs one logout/login after installing)
        return folderNameFor(app, cfg);
    }
    if (wmClass.empty() && title.empty()) { app.desktop = true; return folderNameFor(app, cfg); }
    app.title = title;
    std::string exe, winExe;
    if (pid > 0) {
        std::error_code ec;
        exe = baseName(fs::read_symlink("/proc/" + std::to_string(pid) + "/exe", ec).string());
        // Proton/Wine games: the Windows .exe is on the command line.
        std::string cmd = readFile("/proc/" + std::to_string(pid) + "/cmdline");
        size_t i = 0;
        while (i < cmd.size()) {
            std::string arg = cmd.c_str() + i;
            i += arg.size() + 1;
            if (arg.size() > 4 && lowerAscii(arg.substr(arg.size() - 4)) == ".exe") winExe = baseName(arg);
        }
    }
    app.exeStem = !winExe.empty() ? stripExe(winExe) : exe;
    std::string steamId = wmClass.rfind("steam_app_", 0) == 0 ? wmClass.substr(10) : "";
    app.versionString = [steamId, wmClass](const char* key) -> std::string {
        if (std::strcmp(key, "ProductName") != 0) return {};
        if (!steamId.empty()) {
            std::string n = steamName(steamId);
            if (!n.empty()) return n;
        }
        return desktopName(wmClass);
    };
    return folderNameFor(app, cfg);
}
