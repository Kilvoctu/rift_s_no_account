// camera_fs_shm.cpp - Rift S camera -> shared memory via the Windows Frame
// Server (MediaCapture/MediaFrameReader = the stack the Camera app uses, which
// streams this device CONTINUOUSLY where direct MF SourceReader stalls at ~9).
//
// Publishes: named mapping "RiftSCamShm_v1": u64 seq | u64 qpc | 640x856 gray
// (center camera tile from the 3200x856 composite frame).

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <chrono>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Capture.h>
#include <winrt/Windows.Media.Capture.Frames.h>
#include <winrt/Windows.Media.MediaProperties.h>

#include <hidclass.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <vector>

struct CamHidDev {
    HANDLE h = INVALID_HANDLE_VALUE;
    BYTE maxFeature = 0;
    BYTE maxInput = 0;
    bool ok() const { return h != INVALID_HANDLE_VALUE; }
};

// Full camera-enable report (0x0C) is defined in the HID module below.

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Devices::Enumeration;
using namespace Windows::Media::Capture;
using namespace Windows::Media::Capture::Frames;

static const char* SHM_NAME = "RiftSCamShm_v1";
// v2 layout: u64 seq | u64 qpc | DOUBLE-BUFFERED full 3200x856 gray frame.
// seq parity selects the complete (non-tearing) buffer.
#define FS_W 3200
#define FS_H 856
#define FS_FRAME (FS_W * FS_H)
#define SHM_SIZE (16 + 2 * FS_FRAME)

static uint8_t* g_shm = nullptr;
static HANDLE g_mapping = nullptr;
static volatile long long g_seq = 0;
static volatile long g_delivered = 0;
static bool g_dumpFrames = false;
static CamHidDev g_hmdRef;             // HMD handle for the watchdog
static bool g_noHid = false;           // --nohid: skip all HID arming (fs v1 replica)
static bool g_noRekick = false;        // --norekick: no post-open re-kicks
static bool g_noFmt = false;            // --nofmt: skip forced format

// ---------------------------------------------------------------- HID
// Camera enable/lease/prox protocol (from probe5/probe8): the camera engine
// must be ARMED via HID and kept alive - the Frame Server alone does not do it.

static volatile bool g_hidRun = true;
static std::wstring cam_find_hid_path(const char* mi)
{
    std::wstring want;
    for (const char* c = mi; *c; c++) want += (wchar_t)*c;
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO info = SetupDiGetClassDevsW(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (info == INVALID_HANDLE_VALUE) return L"";
    std::wstring found;
    for (DWORD i = 0; !found.size(); i++) {
        SP_DEVICE_INTERFACE_DATA ifdata = { sizeof(ifdata) };
        if (!SetupDiEnumDeviceInterfaces(info, NULL, &guid, i, &ifdata)) break;
        DWORD needed = 0;
        SetupDiGetDeviceInterfaceDetailW(info, &ifdata, NULL, 0, &needed, NULL);
        if (!needed) continue;
        std::vector<BYTE> buf(needed);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(info, &ifdata, detail, needed, NULL, NULL)) continue;
        std::wstring path = detail->DevicePath;
        std::wstring lower;
        for (wchar_t c : path) lower += (wchar_t)tolower(c);
        if (lower.find(L"vid_2833") == std::wstring::npos ||
            lower.find(L"pid_0051") == std::wstring::npos) continue;
        if (lower.find(want) != std::wstring::npos) found = path;
    }
    SetupDiDestroyDeviceInfoList(info);
    return found;
}

static bool cam_hid_open(CamHidDev& d, const wchar_t* path)
{
    d.h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
                      FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (!d.ok()) return false;
    PHIDP_PREPARSED_DATA ppd = NULL;
    if (HidD_GetPreparsedData(d.h, &ppd) && ppd) {
        HIDP_CAPS caps = {};
        if (HidP_GetCaps(ppd, &caps) == HIDP_STATUS_SUCCESS) {
            d.maxFeature = (BYTE)caps.FeatureReportByteLength;
            d.maxInput = (BYTE)caps.InputReportByteLength;
        }
        HidD_FreePreparsedData(ppd);
    }
    return true;
}

static bool cam_set_feature(const CamHidDev& d, const uint8_t* data, size_t len)
{
    std::vector<BYTE> buf(d.maxFeature ? d.maxFeature : len, 0);
    if (buf.size() < len) buf.resize(len);
    memcpy(buf.data(), data, len);
    return HidD_SetFeature(d.h, buf.data(), (ULONG)buf.size()) != FALSE;
}

// ---------------------------------------------------------------- metadata
// From rift_s_camera_metadata.h (BSL-1.0): row-4 bit pattern with magic+CRC.
// Frames failing validation (or ctrl-type frames) must NOT be displayed.

#define RIFT_S_METADATA_SIZE 50

struct FrameMetadata
{
    uint8_t frameType;
    uint16_t frameCtr;
    uint64_t frameTsUs;
    uint32_t frameCtr2;
    uint16_t exposure[5];
    uint8_t gain[5];
    enum Status { OK, BAD_LAYOUT, BAD_MAGIC, BAD_CRC } status;
};

static uint16_t meta_crc(const uint8_t* data, size_t len)
{
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int bit = 0; bit < 8; bit++)
            crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}

static uint64_t meta_le(const uint8_t* d, size_t len)
{
    uint64_t r = 0;
    for (size_t i = 0; i < len; i++) r |= (uint64_t)d[i] << (8 * i);
    return r;
}

static FrameMetadata meta_extract(const uint8_t* gray, size_t stride, size_t height)
{
    FrameMetadata m = {};
    m.status = FrameMetadata::BAD_LAYOUT;
    if (height < 8) return m;
    const uint8_t* row = gray + 4 * stride;
    uint8_t raw[RIFT_S_METADATA_SIZE] = { 0 };
    for (size_t i = 0; i < RIFT_S_METADATA_SIZE * 8; i++)
        if (row[4 + 8 * i] > 128)
            raw[i / 8] |= (uint8_t)(1u << (7 - i % 8));
    if (meta_le(raw + 1, 2) != 0xabcd || meta_le(raw + 48, 2) != 0xface) {
        m.status = FrameMetadata::BAD_MAGIC;
        return m;
    }
    if (meta_crc(raw + 16, 30) != meta_le(raw + 46, 2)) {
        m.status = FrameMetadata::BAD_CRC;
        return m;
    }
    m.status = FrameMetadata::OK;
    m.frameType = raw[0];
    m.frameCtr = (uint16_t)meta_le(raw + 3, 2);
    m.frameTsUs = meta_le(raw + 16, 8);
    m.frameCtr2 = (uint32_t)meta_le(raw + 24, 4);
    for (int i = 0; i < 5; i++) {
        m.exposure[i] = (uint16_t)meta_le(raw + 28 + 2 * i, 2);
        m.gain[i] = raw[40 + i];
    }
    return m;
}

#pragma pack(push, 1)
struct CamReport
{
    uint8_t id;
    uint8_t uvcEnable;
    uint8_t radioSyncFlag;
    uint16_t exposures[5];
    uint8_t gains[5];
    uint8_t marker[3];
    uint32_t unknown32[5];
};
#pragma pack(pop)

static void cam_report_init(CamReport& r)
{
    memset(&r, 0, sizeof(r));
    r.id = 0x05;
    r.uvcEnable = 1;
    r.radioSyncFlag = 1;
    r.marker[0] = 0x26; r.marker[1] = 0x00; r.marker[2] = 0x40;
    for (int i = 0; i < 5; i++) {
        r.exposures[i] = 0x36b3;
        r.gains[i] = 0xf0;
        r.unknown32[i] = 0x04bc;
    }
}

// Sync capture (PROVEN to deliver frames - async MF never fires callbacks on
// this device). One attempt per thread; when the stream stalls (known issue),
// this thread blocks in ReadSample and the supervisor logs it. No hammering.


// Publish the FULL tiled gray frame into the double buffer at slot (seq+1)&1,
// then bump seq (parity = which buffer is complete). No tearing for readers.
static bool bitmap_to_shm(const Windows::Graphics::Imaging::SoftwareBitmap& bmp)
{
    using namespace Windows::Graphics::Imaging;
    UINT32 w = bmp.PixelWidth(), h = bmp.PixelHeight();
    BitmapBuffer buf = bmp.LockBuffer(BitmapBufferAccessMode::Read);
    auto ref = buf.CreateReference();
    auto byteAccess = ref.as<winrt::impl::IMemoryBufferByteAccess>();
    uint8_t* data = nullptr; uint32_t cap = 0;
    if (FAILED(byteAccess->GetBuffer(&data, &cap))) return false;
    auto desc = buf.GetPlaneDescription(0);

    long long cur = g_seq;
    uint8_t* dst = g_shm + 16 + (size_t)((cur + 1) & 1) * FS_FRAME;
    static bool logged = false;
    if (!logged) {
        printf("frame: %ux%u plane0: start=%d stride=%d (cap=%u)\n",
               w, h, desc.StartIndex, desc.Stride, cap);
        logged = true;
    }
    // Compressed (MJPG) delivery: the frameserver serves the raw JPEG when the
    // stream was committed as MJPG (e.g. by the Camera app). Find SOI/EOI and
    // save it as a user-visible artifact.
    if ((UINT32)desc.Stride < FS_W && cap > 4) {
        const uint8_t* p = data + desc.StartIndex;
        static int hexDumps = 0;
        if (hexDumps < 5) {
            hexDumps++;
            printf("[cmp] first 32 bytes: ");
            for (int i = 0; i < 32 && i < (int)cap; i++) printf("%02X ", p[i]);
            printf("\n");
        }
        // stride-640 raw mono: publish rows into the shm tile-0 slot and dump
        // a viewable BMP every ~2 s
        UINT32 sw = (UINT32)desc.Stride;
        UINT32 rowsAvail = cap / sw;
        memset(g_shm + 16, 0, 2 * FS_FRAME);
        for (UINT32 y = 0; y < FS_H && y < rowsAvail; y++)
            memcpy(g_shm + 16 + (size_t)y * FS_W, p + (size_t)y * sw, sw);
        LARGE_INTEGER qpc2; QueryPerformanceCounter(&qpc2);
        *(uint64_t*)(g_shm + 8) = (uint64_t)qpc2.QuadPart;
        InterlockedExchange64((volatile long long*)g_shm, cur + 1);
        static int bmpCount = 0;
        static auto tLastBmp = std::chrono::steady_clock::now();
        auto tn = std::chrono::steady_clock::now();
        if (tn - tLastBmp > std::chrono::seconds(2) && bmpCount < 10) {
            tLastBmp = tn;
            char path[256];
            snprintf(path, sizeof(path),
                     "G:\\randomDevStuff\\rift_s_passthrough\\frames\\_diagnostic\\fs_crop_%d.bmp", bmpCount++);
            FILE* f = fopen(path, "wb");
            if (f) {
                UINT32 bh = rowsAvail < FS_H ? rowsAvail : FS_H;
                uint32_t dataSize = sw * bh;
                uint32_t fsz = 54 + 1024 + dataSize;
                uint32_t off2 = 54 + 1024, ihs = 40;
                uint16_t planes = 1, bpp = 8;
                uint8_t hdr[54] = {};
                hdr[0]='B'; hdr[1]='M';
                memcpy(hdr+2, &fsz, 4); memcpy(hdr+10, &off2, 4);
                memcpy(hdr+14, &ihs, 4);
                int32_t w32 = (int32_t)sw, h32 = (int32_t)bh;
                memcpy(hdr+18, &w32, 4); memcpy(hdr+22, &h32, 4);
                memcpy(hdr+26, &planes, 2); memcpy(hdr+28, &bpp, 2);
                memcpy(hdr+34, &dataSize, 4);
                fwrite(hdr, 1, 54, f);
                for (int i = 0; i < 256; i++) { uint8_t pal[4] = {(uint8_t)i,(uint8_t)i,(uint8_t)i,0}; fwrite(pal, 1, 4, f); }
                for (int y = (int)bh - 1; y >= 0; y--) fwrite(p + (size_t)y * sw, 1, sw, f);
                fclose(f);
                printf("[cmp] crop bmp %s (%ux%u)\n", path, sw, bh);
            }
        }
        return true;
    }
    if (w >= FS_W) {
        for (UINT32 y = 0; y < FS_H && y < h; y++)
            memcpy(dst + (size_t)y * FS_W,
                   data + desc.StartIndex + (size_t)y * desc.Stride, FS_W);
    } else if ((UINT32)desc.Stride >= FS_W) {
        // declared width 1600 but stride 3200: the plane carries the full
        // tiled line - copy by stride
        for (UINT32 y = 0; y < FS_H && y < h; y++)
            memcpy(dst + (size_t)y * FS_W,
                   data + desc.StartIndex + (size_t)y * desc.Stride, FS_W);
    } else {
        memset(dst, 0, FS_FRAME);
        for (UINT32 y = 0; y < FS_H && y < h; y++)
            memcpy(dst + (size_t)y * w,
                   data + desc.StartIndex + (size_t)y * desc.Stride,
                   w < FS_W ? w : FS_W);
    }
    LARGE_INTEGER qpc;
    QueryPerformanceCounter(&qpc);
    *(uint64_t*)(g_shm + 8) = (uint64_t)qpc.QuadPart;
    InterlockedExchange64((volatile long long*)g_shm, cur + 1);
    return true;
}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    printf("=== camera_fs_shm: Frame Server capture -> shm ===\n");
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--dump")) g_dumpFrames = true;
        else if (!strcmp(argv[i], "--nohid")) g_noHid = true;
        else if (!strcmp(argv[i], "--norekick")) g_noRekick = true;
        else if (!strcmp(argv[i], "--nofmt")) g_noFmt = true;
    }

    init_apartment();
    HANDLE mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                        0, SHM_SIZE, SHM_NAME);
    if (!mapping) { printf("CreateFileMapping failed err=%lu\n", GetLastError()); return 2; }
    g_mapping = mapping;
    g_shm = (uint8_t*)MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, SHM_SIZE);
    if (!g_shm) { printf("MapViewOfFile failed\n"); return 2; }
    *(uint64_t*)g_shm = 0;
    printf("shm published: %s\n", SHM_NAME);

    // probe5 order: ARM the cameras via HID FIRST, then wait for the UVC
    // device to enumerate (proximity + camera report gates enumeration).
    {
        CamHidDev hmd, status, ctrl;
        struct { const char* mi; CamHidDev* dev; } ifs[3] = {
            { "&mi_06", &hmd }, { "&mi_07", &status }, { "&mi_08", &ctrl },
        };
        bool hidOk = true;
        for (int i = 0; i < 3 && hidOk; i++) {
            std::wstring p = cam_find_hid_path(ifs[i].mi);
            if (p.empty()) { printf("[hid] %s not found\n", ifs[i].mi); hidOk = false; break; }
            if (!cam_hid_open(*ifs[i].dev, p.c_str())) { printf("[hid] %s open failed\n", ifs[i].mi); hidOk = false; }
        }
        if (!g_noHid) if (hidOk) {
            uint8_t b2[2];
            // FULL disable->enable cycle (probe5 --forever does this between
            // activations: enable without disable is a firmware no-op once
            // OVRServer/another host has configured the device)
            b2[0] = 0x14; b2[1] = 0x00; cam_set_feature(hmd, b2, 2);
            b2[0] = 0x0A; b2[1] = 0x00; cam_set_feature(hmd, b2, 2);
            b2[0] = 0x02; b2[1] = 0x00; cam_set_feature(hmd, b2, 2);
            { CamReport rOff; cam_report_init(rOff); rOff.uvcEnable = 0; cam_set_feature(hmd, (uint8_t*)&rOff, sizeof(rOff)); }
            { const uint8_t ka[6] = { 0x93, 0x01, 0xb8, 0x0b, 0x00, 0x00 }; cam_set_feature(hmd, ka, 6); }
            Sleep(200);
            b2[0] = 0x14; b2[1] = 0x01; cam_set_feature(hmd, b2, 2);
            b2[0] = 0x0A; b2[1] = 0x02; cam_set_feature(hmd, b2, 2);
            b2[0] = 0x02; b2[1] = 0x01; cam_set_feature(hmd, b2, 2);
            CamReport r; cam_report_init(r);
            cam_set_feature(hmd, (uint8_t*)&r, sizeof(r));
            printf("[hid] cameras armed (device+radio+prox+IMU+camera)\n");
            g_hmdRef = hmd;
            // probe5 sequence: ~1 s after enable, re-send the camera report
            Sleep(1000);
            cam_set_feature(hmd, (uint8_t*)&r, sizeof(r));
            printf("[hid] delayed camera report re-sent\n");
            CreateThread(NULL, 0, [](LPVOID p) -> DWORD {
                CamHidDev* h = (CamHidDev*)p;
                while (g_hidRun) {
                    const uint8_t buf[6] = { 0x93, 0x01, 0xb8, 0x0b, 0x00, 0x00 };
                    cam_set_feature(*h, buf, 6);
                    Sleep(500);
                }
                return 0;
            }, new CamHidDev(hmd), 0, NULL);
            if (status.ok())
                CreateThread(NULL, 0, [](LPVOID p) -> DWORD {
                    CamHidDev* h = (CamHidDev*)p;
                    std::vector<BYTE> buf(64, 0);
                    DWORD read = 0;
                    int lastProx = -1;
                    while (g_hidRun) {
                        if (!ReadFile(h->h, buf.data(), (DWORD)buf.size(), &read, NULL)) {
                            if (!g_hidRun) break;
                            Sleep(50); continue;
                        }
                        if (read >= 2 && buf[0] == 0x66) {
                            int prox = buf[1] ? 1 : 0;
                            if (prox == 1 && lastProx != 1) {
                                CamReport r2; cam_report_init(r2);
                                uint8_t se[2] = { 0x08, 0x01 };
                                cam_set_feature(g_hmdRef, se, 2);
                                cam_set_feature(g_hmdRef, (uint8_t*)&r2, sizeof(r2));
                                printf("[hid] prox %d -> camera report re-sent (hmd)\n", prox);
                            }
                            lastProx = prox;
                        }
                        // diagnostics: log each distinct report ID once
                        {
                            static volatile long seen[256] = {};
                            BYTE id = buf[0];
                            if (read > 0 && InterlockedCompareExchange(&seen[id], 1, 0) == 0)
                                printf("[hid] status report id=0x%02X first2=%02X %02X\n",
                                       (unsigned)id, (unsigned)buf[0], (unsigned)buf[1]);
                        }
                    }
                    return 0;
                }, new CamHidDev(status), 0, NULL);
            CamHidDev* drainTargets[2] = { &hmd, &ctrl };
            for (int di = 0; di < 2; di++) {
                if (!drainTargets[di]->ok()) continue;
                CreateThread(NULL, 0, [](LPVOID p) -> DWORD {
                    CamHidDev* h = (CamHidDev*)p;
                    std::vector<BYTE> buf(h->maxInput ? h->maxInput : 64, 0);
                    DWORD read = 0;
                    while (g_hidRun) {
                        if (!ReadFile(h->h, buf.data(), (DWORD)buf.size(), &read, NULL)) {
                            if (!g_hidRun) break;
                            Sleep(50); continue;
                        }
                    }
                    return 0;
                }, new CamHidDev(*drainTargets[di]), 0, NULL);
            }
            printf("[hid] keepalive + prox + drain threads running\n");
        } else {
            printf("[hid] camera arming FAILED\n");
        }
    }

    // Wait for the Rift S frame source group to appear (up to 30 s).
    MediaFrameSourceGroup chosen = nullptr;
    winrt::hstring chosenName;
    for (int retry = 0; retry < 15 && !chosen; retry++) {
        auto groups = MediaFrameSourceGroup::FindAllAsync().get();
        for (uint32_t i = 0; i < groups.Size(); i++) {
            auto g = groups.GetAt(i);
            auto dn = g.DisplayName();
            printf("  group: %ws (%u sources)\n", dn.c_str(), g.SourceInfos().Size());
            bool hasRift = false;
            for (uint32_t j = 0; j < g.SourceInfos().Size(); j++) {
                auto si = g.SourceInfos().GetAt(j);
                auto id = si.DeviceInformation().Id();
                auto dev = DeviceInformation::CreateFromIdAsync(id).get();
                auto name = dev.Name();
                if (std::wstring(name.c_str()).find(L"Rift S") != std::wstring::npos) hasRift = true;
            }
            if (hasRift && !chosen) { chosen = g; chosenName = dn; }
        }
        if (!chosen) { printf("  (no Rift S group yet, retry %d/15)\n", retry + 1); Sleep(2000); }
    }
    if (!chosen) { printf("no Rift S frame source group found\n"); return 1; }
    printf("chosen group: %ws\n", chosenName.c_str());

    MediaCaptureInitializationSettings settings;
    settings.SourceGroup(chosen);
    settings.SharingMode(MediaCaptureSharingMode::SharedReadOnly);
    settings.MemoryPreference(MediaCaptureMemoryPreference::Cpu);
    settings.StreamingCaptureMode(StreamingCaptureMode::Video);

    MediaCapture capture;
    capture.InitializeAsync(settings).get();
    printf("MediaCapture initialized (SharedReadOnly, Cpu)\n");

    // pick the Color frame source and force the NATIVE 3200x856 format -
    // the frameserver's down-conversion to 1600x856 outputs zeros for this
    // exotic tiled sensor.
    MediaFrameSource colorSource = nullptr;
    auto sources = capture.FrameSources();
    for (auto&& pair : sources) {
        auto info = pair.Value().Info();
        printf("  frame source: kind=%d\n", (int)info.SourceKind());
        if (info.SourceKind() == MediaFrameSourceKind::Color && !colorSource)
            colorSource = pair.Value();
    }
    if (!colorSource) { printf("no Color frame source\n"); return 1; }

    if (!g_noFmt) {
        auto fmts = colorSource.SupportedFormats();
        Windows::Media::Capture::Frames::MediaFrameFormat picked = nullptr;
        for (uint32_t i = 0; i < fmts.Size(); i++) {
            auto f = fmts.GetAt(i);
            auto vf = f.VideoFormat();
            UINT32 w = vf ? vf.Width() : 0, h = vf ? vf.Height() : 0;
            double fw = f.FrameRate().Denominator()
                ? (double)f.FrameRate().Numerator() / (double)f.FrameRate().Denominator() : 0.0;
            printf("  fmt %u: %u x %u subtype=%ws fps=%.1f\n", i, w, h,
                   f.Subtype().c_str(), fw);
            if (w == 3200 && h == 856 && !picked) picked = f;
            if (w == 3200 && h == 856 && f.Subtype() == L"MJPG") picked = f; // prefer MJPG path
        }
        if (picked) {
            printf("forcing %ws %ux%u format\n", picked.Subtype().c_str(),
                   picked.VideoFormat() ? picked.VideoFormat().Width() : 0,
                   picked.VideoFormat() ? picked.VideoFormat().Height() : 0);
            bool setOk = false;
            for (int attempt = 0; attempt < 20 && !setOk; attempt++) {
                try {
                    colorSource.SetFormatAsync(picked).get();
                    printf("format set OK (attempt %d)\n", attempt + 1);
                    setOk = true;
                } catch (const winrt::hresult_error& ex) {
                    if (attempt == 0 || attempt % 4 == 0)
                        printf("SetFormatAsync hresult=0x%08lX (attempt %d)\n",
                               (unsigned long)ex.code().value, attempt + 1);
                    Sleep(250);
                } catch (...) {
                    printf("SetFormatAsync failed (unknown, attempt %d)\n", attempt + 1);
                    Sleep(250);
                }
            }
            if (!setOk) printf("!! format request failed - continuing with default\n");
        } else {
            printf("!! no 3200x856 format offered - staying with negotiated default\n");
        }
    }

    // Default reader (MJPG subtype request failed to start; the source-level
    // format request above carries the preference).
    auto reader = capture.CreateFrameReaderAsync(colorSource).get();
    long long lastSeqLocal = 0;

    static volatile long g_events = 0, g_noFrame = 0, g_noVmf = 0, g_noBmp = 0;
    reader.FrameArrived([](MediaFrameReader sender, MediaFrameArrivedEventArgs const&) {
        if (InterlockedIncrement(&g_events) <= 5) printf("[evt] event fired #%ld\n", g_events);
        auto frame = sender.TryAcquireLatestFrame();
        if (!frame) { if (InterlockedIncrement(&g_noFrame) <= 3) printf("[evt] no frame\n"); return; }
        auto vmf = frame.VideoMediaFrame();
        if (!vmf) { if (InterlockedIncrement(&g_noVmf) <= 3) printf("[evt] no VideoMediaFrame\n"); return; }
        auto bmp = vmf.SoftwareBitmap();
        if (!bmp) { if (InterlockedIncrement(&g_noBmp) <= 3) printf("[evt] no SoftwareBitmap\n"); return; }
        if (bitmap_to_shm(bmp)) {
            InterlockedIncrement(&g_delivered);
            LARGE_INTEGER qpc; QueryPerformanceCounter(&qpc);
            *(uint64_t*)(g_shm + 8) = (uint64_t)qpc.QuadPart;
            InterlockedExchange64((volatile long long*)g_shm, (long long)(++g_seq));
        }
    });

    auto status2 = reader.StartAsync().get();
    printf("frame reader started (status %d)\n", (int)status2);

    // Re-kick the engine AFTER the frameserver has opened the device: its
    // stream-open resets the sensor's iso flow (all historical FS successes
    // rode a stream established BEFORE the frameserver attached).
    if (!g_noRekick) CreateThread(NULL, 0, [](LPVOID) -> DWORD {
        Sleep(3000);
        while (g_hidRun) {
            CamReport r; cam_report_init(r);
            uint8_t se[2] = { 0x08, 0x01 };
            cam_set_feature(g_hmdRef, se, 2);
            cam_set_feature(g_hmdRef, (uint8_t*)&r, sizeof(r));
            printf("[hid] post-open camera re-kick sent\n");
            Sleep(10000);
        }
        return 0;
    }, NULL, 0, NULL);



    auto t0 = std::chrono::steady_clock::now();
    auto tReport = t0;
    while (true) {
        Sleep(2000);
        auto now = std::chrono::steady_clock::now();
        if (now - tReport > std::chrono::seconds(5)) {
            tReport = now;
            double dur = std::chrono::duration<double>(now - t0).count();
            printf("DIAG events=%ld noFrame=%ld noVmf=%ld noBmp=%ld | delivered=%ld seq=%lld (%.1f fps avg)\n", g_events, g_noFrame, g_noVmf, g_noBmp,
                   g_delivered, g_seq, g_seq / dur);
        }
    }
    return 0;
}

