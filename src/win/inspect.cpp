// Selftest helpers for Windows: read an MP4 back (Media Foundation, no decoding), process stats, focus folder.
#include "winutil.h"
#include "core/backend.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <psapi.h>

std::string appFolderFor(HWND fg, const Config& cfg);

Mp4Info inspectMp4(const std::string& path) {
    Mp4Info fi;
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(widen(path).c_str(), nullptr, &r))) return fi;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(r->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &v))) fi.duration = v.uhVal.QuadPart / 1e7;
    PropVariantClear(&v);
    ComPtr<IMFMediaType> nt;
    if (SUCCEEDED(r->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &nt))) {
        UINT32 w = 0, h = 0;
        MFGetAttributeSize(nt.Get(), MF_MT_FRAME_SIZE, &w, &h);
        fi.w = w; fi.h = h;
    }
    // Compressed samples only (no decoding): native types stay selected.
    for (;;) {
        DWORD idx = 0, flags = 0;
        LONGLONG t = 0;
        ComPtr<IMFSample> s;
        if (FAILED(r->ReadSample((DWORD)MF_SOURCE_READER_ANY_STREAM, 0, &idx, &flags, &t, &s))) break;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!s) continue;
        ComPtr<IMFMediaType> mt;
        r->GetCurrentMediaType(idx, &mt);
        GUID major{};
        if (mt) mt->GetGUID(MF_MT_MAJOR_TYPE, &major);
        if (major == MFMediaType_Video) {
            if (fi.videoSamples == 0) {
                fi.firstKey = MFGetAttributeUINT32(s.Get(), MFSampleExtension_CleanPoint, 0) != 0;
                fi.firstVideoT = t / 1e7;
            }
            fi.videoSamples++;
        } else if (major == MFMediaType_Audio) {
            fi.audioSamples++;
        }
    }
    fi.ok = fi.videoSamples > 0;
    return fi;
}

ProcStats procStats() {
    ProcStats s;
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    auto f = [](FILETIME t) { return (((unsigned long long)t.dwHighDateTime << 32) | t.dwLowDateTime) / 1e7; };
    s.cpuSec = f(k) + f(u);
    PROCESS_MEMORY_COUNTERS_EX pm{};
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm);
    s.privateMB = pm.PrivateUsage / 1048576.0;
    s.residentMB = pm.WorkingSetSize / 1048576.0;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    s.cpus = (int)si.dwNumberOfProcessors;
    return s;
}

std::string focusedFolderNow() {
    Config real;
    real.load(exeDir() + "\\lance.ini");
    return appFolderFor(GetForegroundWindow(), real);
}
