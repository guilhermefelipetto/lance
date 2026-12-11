#pragma once
#include "core/folders.h"

// Installs/enables the small GNOME Shell extension that reports the focused window. True if it answers now
// (a freshly installed extension only loads after one logout/login on Wayland).
bool ensureFocusExtension();
bool focusExtensionWorks();
// The clip folder for whatever has focus now.
std::string focusFolder(const Config& cfg);
