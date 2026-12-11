#pragma once
#include "common.h"

struct Config {
    std::wstring hotkey = L"alt+z";
    double minutes = 5;      // replay buffer length
    int fps = 60;
    int height = 0;          // 0 = monitor resolution
    int quality = 70;        // NVENC constant quality (1-100)
    double capMbps = 0;      // bitrate ceiling for heavy scenes, 0 = automatic
    std::wstring folder;     // base folder; empty = Videos\Lance
    bool audio = true;
    bool sound = true;
    bool cursor = true;      // draw the mouse cursor into the video
    int monitor = 0;         // 0 = primary
    // exe stem (lowercase, no .exe) -> folder name
    std::vector<std::pair<std::wstring, std::wstring>> names;

    std::wstring path;
    // Reads `file`; creates it with the defaults (commented) when missing.
    void load(const std::wstring& file);
    std::wstring baseFolder() const;
    const std::wstring* nameFor(const std::wstring& exeStemLower) const;
};

// "alt+z", "ctrl+shift+f9", "f10" -> RegisterHotKey modifiers + virtual key
bool parseHotkey(const std::wstring& s, UINT& mods, UINT& vk);
// "Alt+Z" for menus
std::wstring prettyHotkey(const std::wstring& s);
