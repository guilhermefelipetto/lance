#include "portal.h"
#include "lnx.h"
#include <gio/gunixfdlist.h>
#include <unistd.h>

namespace {

const char* kDest = "org.freedesktop.portal.Desktop";
const char* kPath = "/org/freedesktop/portal/desktop";
const char* kIface = "org.freedesktop.portal.ScreenCast";

struct Waiter {
    bool done = false;
    guint32 code = 2;
    GVariant* results = nullptr;
};

void onResponse(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* params, gpointer user) {
    auto* w = (Waiter*)user;
    GVariant* res = nullptr;
    g_variant_get(params, "(u@a{sv})", &w->code, &res);
    w->results = res;
    w->done = true;
}

std::string tokenFile() { return configDir() + "/portal-token"; }

std::string lookupString(GVariant* dict, const char* key) {
    GVariant* v = g_variant_lookup_value(dict, key, nullptr);
    if (!v) return {};
    std::string s;
    if (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING) || g_variant_is_of_type(v, G_VARIANT_TYPE_OBJECT_PATH))
        s = g_variant_get_string(v, nullptr);
    g_variant_unref(v);
    return s;
}

}  // namespace

ScreenCast::ScreenCast() { ctx = g_main_context_new(); }

ScreenCast::~ScreenCast() {
    if (bus && closedSub) g_dbus_connection_signal_unsubscribe(bus, closedSub);
    if (bus && !session.empty()) {
        g_dbus_connection_call_sync(bus, kDest, session.c_str(), "org.freedesktop.portal.Session", "Close", nullptr, nullptr,
                                    G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr);
    }
    if (bus) g_object_unref(bus);
    if (ctx) g_main_context_unref(ctx);
}

std::string ScreenCast::newToken() { return "lance" + std::to_string(getpid()) + "_" + std::to_string(++tokens); }

bool ScreenCast::request(const char* method, GVariant* params, const std::string& token, GVariant** results, guint32& code,
                         int timeoutSec, std::string& err) {
    std::string reqPath = "/org/freedesktop/portal/desktop/request/" + sender + "/" + token;
    Waiter w;
    g_main_context_push_thread_default(ctx);
    // Subscribe before calling, so the answer can't arrive before we listen.
    guint sub = g_dbus_connection_signal_subscribe(bus, nullptr, "org.freedesktop.portal.Request", "Response", reqPath.c_str(),
                                                   nullptr, G_DBUS_SIGNAL_FLAGS_NONE, onResponse, &w, nullptr);
    GError* e = nullptr;
    GVariant* ret = g_dbus_connection_call_sync(bus, kDest, kPath, kIface, method, params, G_VARIANT_TYPE("(o)"),
                                                G_DBUS_CALL_FLAGS_NONE, -1, nullptr, &e);
    bool ok = ret != nullptr;
    if (!ok) {
        err = std::string("portal ") + method + ": " + (e ? e->message : "?");
        if (e) g_error_free(e);
    } else {
        g_variant_unref(ret);
        double until = nowSec() + timeoutSec;
        while (!w.done && nowSec() < until && !stopped()) {
            while (g_main_context_iteration(ctx, FALSE)) {}
            if (!w.done) g_usleep(5000);
        }
        if (!w.done) { err = std::string("portal ") + method + (stopped() ? ": cancelado" : ": sem resposta"); ok = false; }
    }
    g_dbus_connection_signal_unsubscribe(bus, sub);
    g_main_context_pop_thread_default(ctx);
    code = w.code;
    if (ok) *results = w.results;
    else if (w.results) g_variant_unref(w.results);
    return ok;
}

bool ScreenCast::closed() {
    if (!sessionClosed)
        while (g_main_context_iteration(ctx, FALSE)) {}
    if (sessionClosed && !session.empty()) {
        logf("captura: o portal fechou a sessao de compartilhamento de tela");
        session.clear();   // already closed: nothing to Close in the destructor
    }
    return sessionClosed;
}

bool ScreenCast::start(bool showCursor, const std::atomic<bool>* keepGoing_, Result& r, std::string& err) {
    keepGoing = keepGoing_;
    GError* e = nullptr;
    bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &e);
    if (!bus) {
        err = std::string("D-Bus indisponivel: ") + (e ? e->message : "?");
        if (e) g_error_free(e);
        return false;
    }
    sender = g_dbus_connection_get_unique_name(bus) + 1;   // ":1.42" -> "1_42"
    for (auto& c : sender)
        if (c == '.') c = '_';

    // Cursor modes this portal offers: 1 hidden, 2 drawn into the video, 4 as metadata.
    guint32 cursorModes = 1;
    if (GVariant* v = g_dbus_connection_call_sync(bus, kDest, kPath, "org.freedesktop.DBus.Properties", "Get",
                                                  g_variant_new("(ss)", kIface, "AvailableCursorModes"), G_VARIANT_TYPE("(v)"),
                                                  G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr)) {
        GVariant* inner = nullptr;
        g_variant_get(v, "(v)", &inner);
        if (inner && g_variant_is_of_type(inner, G_VARIANT_TYPE_UINT32)) cursorModes = g_variant_get_uint32(inner);
        if (inner) g_variant_unref(inner);
        g_variant_unref(v);
    }

    guint32 code = 2;
    GVariant* res = nullptr;
    // 1. session
    {
        std::string t = newToken();
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&b, "{sv}", "handle_token", g_variant_new_string(t.c_str()));
        g_variant_builder_add(&b, "{sv}", "session_handle_token", g_variant_new_string(newToken().c_str()));
        if (!request("CreateSession", g_variant_new("(a{sv})", &b), t, &res, code, 10, err)) return false;
        if (code != 0) { err = "portal recusou criar a sessao"; g_variant_unref(res); return false; }
        session = lookupString(res, "session_handle");
        g_variant_unref(res);
        if (session.empty()) { err = "portal nao deu a sessao"; return false; }
        // Delivered on ctx, which closed() polls from the video thread.
        g_main_context_push_thread_default(ctx);
        closedSub = g_dbus_connection_signal_subscribe(
            bus, nullptr, "org.freedesktop.portal.Session", "Closed", session.c_str(), nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
            +[](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant*, gpointer self) {
                ((ScreenCast*)self)->sessionClosed = true;
            },
            this, nullptr);
        g_main_context_pop_thread_default(ctx);
    }
    // 2. what to share: one monitor, cursor drawn in (or hidden), remember the choice
    std::string restore = readFile(tokenFile());
    while (!restore.empty() && (restore.back() == '\n' || restore.back() == ' ')) restore.pop_back();
    {
        std::string t = newToken();
        guint32 cursor = showCursor && (cursorModes & 2) ? 2 : 1;
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&b, "{sv}", "handle_token", g_variant_new_string(t.c_str()));
        g_variant_builder_add(&b, "{sv}", "types", g_variant_new_uint32(1));   // monitor
        g_variant_builder_add(&b, "{sv}", "multiple", g_variant_new_boolean(FALSE));
        g_variant_builder_add(&b, "{sv}", "cursor_mode", g_variant_new_uint32(cursor));
        g_variant_builder_add(&b, "{sv}", "persist_mode", g_variant_new_uint32(2));   // until revoked
        if (!restore.empty()) g_variant_builder_add(&b, "{sv}", "restore_token", g_variant_new_string(restore.c_str()));
        if (!request("SelectSources", g_variant_new("(oa{sv})", session.c_str(), &b), t, &res, code, 10, err)) return false;
        g_variant_unref(res);
        if (code != 0) { err = "portal recusou a escolha de tela"; r.cancelled = code == 1; return false; }
    }
    // 3. start (this is when GNOME shows the dialog, unless the restore token is still good)
    {
        std::string t = newToken();
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&b, "{sv}", "handle_token", g_variant_new_string(t.c_str()));
        if (!request("Start", g_variant_new("(osa{sv})", session.c_str(), "", &b), t, &res, code, 300, err)) return false;
        if (code != 0) {
            g_variant_unref(res);
            r.cancelled = code == 1;
            err = r.cancelled ? "compartilhamento de tela recusado" : "portal nao iniciou a captura";
            return false;
        }
        std::string token = lookupString(res, "restore_token");
        if (!token.empty()) writeFileIfChanged(tokenFile(), token + "\n");
        GVariant* streams = g_variant_lookup_value(res, "streams", G_VARIANT_TYPE("a(ua{sv})"));
        bool got = false;
        if (streams && g_variant_n_children(streams) > 0) {
            GVariant* props = nullptr;
            g_variant_get_child(streams, 0, "(u@a{sv})", &r.node, &props);
            g_variant_lookup(props, "size", "(ii)", &r.width, &r.height);
            g_variant_unref(props);
            got = true;
        }
        if (streams) g_variant_unref(streams);
        g_variant_unref(res);
        if (!got) { err = "portal nao deu nenhuma tela"; return false; }
    }
    // 4. the PipeWire connection
    GUnixFDList* fds = nullptr;
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    GVariant* ret = g_dbus_connection_call_with_unix_fd_list_sync(bus, kDest, kPath, kIface, "OpenPipeWireRemote",
                                                                  g_variant_new("(oa{sv})", session.c_str(), &b),
                                                                  G_VARIANT_TYPE("(h)"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
                                                                  &fds, nullptr, &e);
    if (!ret) {
        err = std::string("OpenPipeWireRemote: ") + (e ? e->message : "?");
        if (e) g_error_free(e);
        return false;
    }
    gint32 idx = 0;
    g_variant_get(ret, "(h)", &idx);
    g_variant_unref(ret);
    r.fd = fds ? g_unix_fd_list_get(fds, idx, &e) : -1;
    if (fds) g_object_unref(fds);
    if (r.fd < 0) {
        err = std::string("portal sem PipeWire: ") + (e ? e->message : "?");
        if (e) g_error_free(e);
        return false;
    }
    logf("captura: portal deu a tela %dx%d (node %u, cursor %s)", r.width, r.height, r.node,
         showCursor && (cursorModes & 2) ? "no video" : "escondido");
    return true;
}
