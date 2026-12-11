#pragma once
// Linux side: small helpers shared by the src/linux files.
#include "core/common.h"

std::string homeDir();
std::string configDir();      // ~/.config/lance (created)
std::string exePath();        // /proc/self/exe
std::string readFile(const std::string& path);
bool writeFileIfChanged(const std::string& path, const std::string& data);   // true if it wrote
// Runs a program in the background (searched in PATH), never waits for it.
bool spawnDetached(const std::vector<std::string>& argv);
void notify(const std::string& title, const std::string& body);
void playBeep(bool ok);
