#pragma once
#include "common.h"

struct Config {
    std::string hotkey = "alt+z";
    double minutes = 5;      // replay buffer length
    int fps = 60;
    int height = 0;          // 0 = monitor resolution
    int quality = 70;        // encoder constant quality (1-100)
    double capMbps = 0;      // bitrate ceiling for heavy scenes, 0 = automatic
    std::string folder;      // base folder; empty = <Videos>/Lance
    bool audio = true;
    bool sound = true;
    bool cursor = true;      // draw the mouse cursor into the video
    int monitor = 0;         // 0 = primary
    // executable stem (lowercase, no .exe) -> folder name
    std::vector<std::pair<std::string, std::string>> names;
    bool testFakeCursor = false;   // selftest only: a moving test square instead of the real cursor

    std::string path;
    // Reads `file`; creates it with the defaults (commented) when missing.
    void load(const std::string& file);
    std::string baseFolder() const;
    const std::string* nameFor(const std::string& exeStemLower) const;
};

// "alt+z" -> "Alt+Z" for menus
std::string prettyHotkey(const std::string& s);

// Platform: the user's Videos folder.
std::string videosDir();
