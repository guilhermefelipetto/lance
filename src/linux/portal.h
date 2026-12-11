#pragma once
#include "core/common.h"
#include <gio/gio.h>

// Screen sharing through the desktop portal (xdg-desktop-portal, GNOME's "share your screen?" dialog).
// The first time GNOME asks which monitor; the answer is remembered with a restore token, so later starts
// (and autostart with the PC) don't ask again. Gives a PipeWire connection with the monitor's video.
class ScreenCast {
public:
    struct Result {
        int fd = -1;              // PipeWire remote (owned by the caller)
        uint32_t node = 0;        // the monitor's video node
        int width = 0, height = 0;
        bool cancelled = false;   // the user said no
    };
    ScreenCast();
    ~ScreenCast();
    // keepGoing (may be null) turning false stops the wait for the user's answer.
    bool start(bool showCursor, const std::atomic<bool>* keepGoing, Result& r, std::string& err);
    // True once the portal closed the session (GNOME restarted, sharing stopped from the top bar...).
    bool closed();

private:
    // Calls a portal method that answers later through a Request object; waits for that answer.
    bool request(const char* method, GVariant* params, const std::string& token, GVariant** results, guint32& code,
                 int timeoutSec, std::string& err);
    std::string newToken();
    bool stopped() const { return keepGoing && !*keepGoing; }

    GDBusConnection* bus = nullptr;
    GMainContext* ctx = nullptr;   // the portal's answers are dispatched here while we wait
    std::string session;           // session object path
    std::string sender;            // our bus name as the portal writes it in request paths
    int tokens = 0;
    guint closedSub = 0;
    bool sessionClosed = false;
    const std::atomic<bool>* keepGoing = nullptr;
};
