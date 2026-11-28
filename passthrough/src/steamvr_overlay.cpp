// SteamVR environment passthrough overlay (optimized).
// Reads RiftSCamShm_v1 from camera_fs_diag --nofmt --nohid --norekick,
// renders the center camera as a head-locked overlay. Passthrough is OFF by
// default while the SteamVR environment is up; clapping the two controllers
// together toggles it. Controller INPUT (buttons) is not available to an
// Overlay app while the dashboard is up, but tracked POSES are.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <d3d11.h>
#include <dxgi.h>
#include "openvr.h"
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

static float pose_dist(const vr::HmdMatrix34_t& a, const vr::HmdMatrix34_t& b)
{
    float dx = a.m[0][3] - b.m[0][3];
    float dy = a.m[1][3] - b.m[1][3];
    float dz = a.m[2][3] - b.m[2][3];
    return sqrtf(dx*dx + dy*dy + dz*dz);
}

static const char* SHM_NAME = "RiftSCamShm_v1";
static const size_t FS_FRAME = (size_t)3200 * 856;

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);

    HANDLE shm = NULL;
    for (int i = 0; i < 240 && !shm; ++i) {
        shm = OpenFileMappingA(FILE_MAP_READ, FALSE, SHM_NAME);
        if (!shm) Sleep(500);
    }
    if (!shm) { printf("shm not found (start camera_fs_diag --nofmt)\n"); return 2; }
    uint8_t* mem = (uint8_t*)MapViewOfFile(shm, FILE_MAP_READ, 0, 0, 16 + 2 * FS_FRAME);
    if (!mem) { printf("MapViewOfFile failed\n"); return 2; }
    printf("shm attached\n");

    vr::EVRInitError err = vr::VRInitError_None;
    vr::IVRSystem* sys = vr::VR_Init(&err, vr::VRApplication_Overlay);
    if (!sys || err != vr::VRInitError_None) {
        printf("VR_Init failed: %s\n", vr::VR_GetVRInitErrorAsEnglishDescription(err));
        return 1;
    }
    vr::IVROverlay* ov = vr::VROverlay();
    if (!ov) { printf("no IVROverlay\n"); return 1; }
    vr::VROverlayHandle_t overlay = vr::k_ulOverlayHandleInvalid;
    vr::EVROverlayError oe = ov->CreateOverlay("rift.s.passthrough",
                                               "Rift S Passthrough", &overlay);
    if (oe != vr::VROverlayError_None || overlay == vr::k_ulOverlayHandleInvalid) {
        printf("CreateOverlay failed: %s\n", ov->GetOverlayErrorNameFromEnum(oe));
        return 1;
    }
    ov->SetOverlayWidthInMeters(overlay, 4.0f);
    ov->SetOverlaySortOrder(overlay, 0);
    vr::HmdMatrix34_t m{};
    m.m[0][0] = 1.0f; m.m[1][1] = 1.0f; m.m[2][2] = 1.0f;
    m.m[2][3] = -2.0f;
    ov->SetOverlayTransformTrackedDeviceRelative(overlay,
        vr::k_unTrackedDeviceIndex_Hmd, &m);
    ov->HideOverlay(overlay);
    printf("overlay created; waiting for dashboard\n");

    vr::TrackedDeviceIndex_t li = sys->GetTrackedDeviceIndexForControllerRole(
        vr::TrackedControllerRole_LeftHand);
    vr::TrackedDeviceIndex_t ri = sys->GetTrackedDeviceIndexForControllerRole(
        vr::TrackedControllerRole_RightHand);
    printf("controllers L=%u R=%u\n", (unsigned)li, (unsigned)ri);
    vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];

    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                 nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) {
        printf("D3D11CreateDevice failed\n"); return 1;
    }
    const int OUT_W = 480, OUT_H = 640;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = OUT_W; td.Height = OUT_H; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex))) { printf("tex failed\n"); return 1; }
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    td.BindFlags = 0;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &staging))) { printf("staging failed\n"); return 1; }
    vr::Texture_t vrt{(void*)tex, vr::TextureType_DirectX, vr::ColorSpace_Auto};

    // Only the center camera tile is needed: 640 bytes per row.
    static uint8_t tile[640 * 856];
    static uint8_t lastGood[640 * 856];
    bool haveGood = false;
    long lastSeq = -1;
    bool shown = false;
    bool toggledOn = false;        // clap toggles this while environment is up
    bool sawClose = false;
    ULONGLONG sawCloseAt = 0;
    bool clapArmed = true;
    ULONGLONG openSince = 0;
    // Measured: hands resting 0.35-0.48 m apart, clap 0.077-0.086 m.
    const float CLAP_CLOSE = 0.12f;
    const float CLAP_OPEN = 0.20f;
    int y0 = 375, y1 = 855;
    uint8_t lut[256];
    for (int i = 0; i < 256; ++i) lut[i] = (uint8_t)i;
    long frames = 0;

    for (;;) {
        {
            static ULONGLONG lastTick = 0;
            ULONGLONG tk = GetTickCount64();
            if (tk - lastTick > 5000) {
                lastTick = tk;
                printf("[tick] visible=%d seq=%lld frames=%ld\n",
                       (int)ov->IsDashboardVisible(), *(volatile long long*)mem, frames);
            }
        }
        vr::VREvent_t ev;
        while (sys->PollNextEvent(&ev, sizeof(ev))) {
            if (ev.eventType == vr::VREvent_ButtonPress ||
                ev.eventType == vr::VREvent_ButtonUnpress ||
                ev.eventType == vr::VREvent_DashboardActivated ||
                ev.eventType == vr::VREvent_DashboardDeactivated) {
                printf("[event] type=%u dev=%u btn=%u\n", (unsigned)ev.eventType,
                       (unsigned)ev.trackedDeviceIndex, (unsigned)ev.data.controller.button);
            }
        }
        bool visible = ov->IsDashboardVisible();
        if (visible != shown) {
            shown = visible;
            ov->HideOverlay(overlay);
            toggledOn = false;
            sawClose = false;
            clapArmed = true;
            openSince = 0;
            printf("dashboard=%d -> %s (passthrough OFF, clap to toggle)\n",
                   (int)visible, visible ? "environment" : "game");
        }

        if (visible) {
            // Clap detection from controller poses (buttons are unavailable).
            sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0,
                                                 poses, vr::k_unMaxTrackedDeviceCount);
            bool lv = li < vr::k_unMaxTrackedDeviceCount && poses[li].bPoseIsValid;
            bool rv = ri < vr::k_unMaxTrackedDeviceCount && poses[ri].bPoseIsValid;
            if (lv && rv) {
                float d = pose_dist(poses[li].mDeviceToAbsoluteTracking,
                                    poses[ri].mDeviceToAbsoluteTracking);
                ULONGLONG now = GetTickCount64();
                if (!clapArmed) {
                    // Re-arm only after a clear, sustained separation, so a
                    // rebound from one clap cannot produce a second toggle.
                    if (d > 0.30f) {
                        if (!openSince) openSince = now;
                        else if (now - openSince > 600) {
                            clapArmed = true;
                            sawClose = false;
                            openSince = 0;
                        }
                    } else openSince = 0;
                } else {
                    if (d < CLAP_CLOSE) {
                        if (!sawClose) { sawClose = true; sawCloseAt = now; }
                    } else if (sawClose && d > CLAP_OPEN) {
                        sawClose = false;
                        ULONGLONG held = now - sawCloseAt;
                        if (held >= 60 && held < 1500) {
                            clapArmed = false;
                            openSince = 0;
                            toggledOn = !toggledOn;
                            if (toggledOn) ov->ShowOverlay(overlay);
                            else ov->HideOverlay(overlay);
                            printf("CLAP d=%.3f held=%lu -> passthrough %s\n", d,
                                   (unsigned long)held, toggledOn ? "ON" : "OFF");
                        }
                    } else if (d > 0.30f) {
                        sawClose = false;
                    }
                }
            }
        }

        if (visible && toggledOn) {
            long long s = *(volatile long long*)mem;
            if (s != lastSeq) {
                lastSeq = s;
                ++frames;
                const uint8_t* src = mem + 16 + (size_t)(s & 1) * FS_FRAME;
                for (int y = 0; y < 856; ++y)
                    memcpy(tile + (size_t)y * 640, src + (size_t)y * 3200 + 1280, 640);

                // SLAM vs IR: the sensor alternates bright SLAM frames with
                // near-black IR CTRL frames. Hold the last good SLAM frame
                // through IR frames (IR is not useful for a room view).
                long sum = 0; int n = 0;
                for (int y = 10; y < 856; y += 8)
                    for (int x = 0; x < 640; x += 8) { sum += tile[(size_t)y * 640 + x]; ++n; }
                long tileMean = n ? sum / n : 0;
                if (tileMean < 8 && haveGood)
                    memcpy(tile, lastGood, sizeof(tile));
                else { memcpy(lastGood, tile, sizeof(tile)); haveGood = true; }

                // Band + LUT are stable; recompute only occasionally.
                if (frames % 30 == 1) {
                    int runStart = -1, bestStart = -1, bestLen = 0;
                    for (int y = 4; y < 856; ++y) {
                        long rs = 0;
                        const uint8_t* row = tile + (size_t)y * 640;
                        for (int x = 0; x < 640; ++x) rs += row[x];
                        if (rs / 640 > 12) {
                            if (runStart < 0) runStart = y;
                        } else if (runStart >= 0) {
                            int len = y - runStart;
                            if (len > bestLen) { bestLen = len; bestStart = runStart; }
                            runStart = -1;
                        }
                    }
                    if (runStart >= 0 && 856 - runStart > bestLen) {
                        bestLen = 856 - runStart; bestStart = runStart;
                    }
                    if (bestLen > 100) { y0 = bestStart; y1 = bestStart + bestLen; }

                    long ls = 0; int lc = 0;
                    for (int y = y0; y < 856; y += 4)
                        for (int x = 0; x < 640; x += 4) {
                            uint8_t v = tile[(size_t)y * 640 + x];
                            if (v > 8) { ls += v; ++lc; }
                        }
                    double gain = lc > 100 ? 110.0 / (double(ls) / lc) : 1.0;
                    if (gain < 1.0) gain = 1.0;
                    if (gain > 8.0) gain = 8.0;
                    for (int i = 0; i < 256; ++i) {
                        double o = i * gain;
                        lut[i] = (uint8_t)(o > 255 ? 255 : o);
                    }
                }

                const int bandH = y1 - y0;
                D3D11_MAPPED_SUBRESOURCE map{};
                if (SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_WRITE, 0, &map))) {
                    for (int y = 0; y < OUT_H; ++y) {
                        unsigned char* row = (unsigned char*)map.pData + (size_t)y * map.RowPitch;
                        int srccol = 639 - y * 640 / OUT_H;
                        if (srccol < 0) srccol = 0;
                        for (int x = 0; x < OUT_W; ++x) {
                            int srcrow = y0 + x * bandH / OUT_W;
                            uint8_t v = lut[tile[(size_t)srcrow * 640 + srccol]];
                            unsigned char* p = row + x * 4;
                            p[0] = v; p[1] = v; p[2] = v; p[3] = 255;
                        }
                    }
                    ctx->Unmap(staging, 0);
                    ctx->CopyResource(tex, staging);
                    ov->SetOverlayTexture(overlay, &vrt);
                }
                if (frames % 300 == 0)
                    printf("uploaded=%ld seq=%lld band=%d..%d mean=%ld\n",
                           frames, s, y0, y1, tileMean);
            }
        }
        Sleep(2);
    }

    ov->DestroyOverlay(overlay);
    if (staging) staging->Release();
    if (tex) tex->Release();
    if (ctx) ctx->Release();
    if (dev) dev->Release();
    vr::VR_Shutdown();
    UnmapViewOfFile(mem);
    CloseHandle(shm);
    return 0;
}
