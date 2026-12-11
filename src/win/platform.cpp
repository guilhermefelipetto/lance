// Windows implementations of the small platform hooks the core needs.
#include "wasapi.h"
#include "core/config.h"
#include <shlobj.h>

std::unique_ptr<AudioSource> makeAudioSource() { return std::make_unique<WasapiSource>(); }
std::unique_ptr<AacEncoder> makeAacEncoder() { return std::make_unique<MfAacEncoder>(); }

void platformThreadInit() { CoInitializeEx(nullptr, COINIT_MULTITHREADED); }
void platformThreadExit() { CoUninitialize(); }

std::string videosDir() {
    PWSTR p = nullptr;
    std::string v;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &p))) v = narrow(p);
    CoTaskMemFree(p);
    return v;
}
