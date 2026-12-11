#pragma once
#include "config.h"

// What the platform knows about the app that had focus when the hotkey was pressed.
struct AppInfo {
    bool desktop = false;    // the desktop / taskbar / file manager itself
    std::string exeStem;     // executable name without extension (original case)
    std::string title;       // window title
    // Version-resource strings ("ProductName", "FileDescription"); asked only when needed. May be empty.
    std::function<std::string(const char* key)> versionString;
};

// Which folder the clip goes to: the [pastas] map, then smart guesses (Java games by title, product name,
// Unreal "-Win64-Shipping" names), then the window title or the executable name.
std::string folderNameFor(const AppInfo& app, const Config& cfg);
