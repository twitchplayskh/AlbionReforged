#include "input/ps_pad.h"

#include <setupapi.h>
extern "C" {
#include <hidsdi.h>
#include <hidpi.h>
}
#include <cstring>
#include <cstdio>
#include <string>

#include "common/log.h"

namespace fve {
namespace {

constexpr USHORT kSony = 0x054C;
struct Model { USHORT pid; const char* name; bool dualsense; };
const Model kModels[] = {
    {0x0CE6, "DualSense", true},
    {0x0DF2, "DualSense Edge", true},
    {0x05C4, "DualShock 4", false},
    {0x09CC, "DualShock 4", false},
    {0x0BA0, "DualShock 4 (wireless adapter)", false},
};

SRWLOCK g_lock = SRWLOCK_INIT;
PsPadState g_state{};
ULONGLONG g_lastReport = 0;   // GetTickCount64 of the newest report
char g_name[64] = "";

// XInput button bits
constexpr WORD kUp = 0x0001, kDown = 0x0002, kLeft = 0x0004, kRight = 0x0008, kStart = 0x0010, kBack = 0x0020,
               kL3 = 0x0040, kR3 = 0x0080, kLB = 0x0100, kRB = 0x0200, kA = 0x1000, kB = 0x2000, kX = 0x4000,
               kY = 0x8000;

SHORT Axis(BYTE v, bool invert) {
    int s = ((int)v - 128) * 258;   // 0..255 -> about -32767..32767
    if (s > 32767) s = 32767;
    if (s < -32767) s = -32767;
    return (SHORT)(invert ? -s : s);
}

// Two report layouts carry the same fields:
//   full   (DualSense USB 0x01 / Bluetooth 0x31): LX LY RX RY L2 R2 seq B0 B1 B2
//   simple (DualShock 4, and DualSense Bluetooth before full mode): LX LY RX RY B0 B1 B2 L2 R2
void Decode(const BYTE* d, bool full) {
    const BYTE lx = d[0], ly = d[1], rx = d[2], ry = d[3];
    const BYTE b0 = full ? d[7] : d[4], b1 = full ? d[8] : d[5], b2 = full ? d[9] : d[6];
    const BYTE l2 = full ? d[4] : d[7], r2 = full ? d[5] : d[8];
    WORD b = 0;
    static const WORD kHat[8] = {kUp, kUp | kRight, kRight, kDown | kRight, kDown, kDown | kLeft, kLeft, kUp | kLeft};
    if ((b0 & 0x0F) < 8) b |= kHat[b0 & 0x0F];
    if (b0 & 0x10) b |= kX;   // square
    if (b0 & 0x20) b |= kA;   // cross
    if (b0 & 0x40) b |= kB;   // circle
    if (b0 & 0x80) b |= kY;   // triangle
    if (b1 & 0x01) b |= kLB;
    if (b1 & 0x02) b |= kRB;
    if (b1 & 0x10) b |= kBack;    // Create / Share
    if (b1 & 0x20) b |= kStart;   // Options
    if (b1 & 0x40) b |= kL3;
    if (b1 & 0x80) b |= kR3;
    if (b2 & 0x02) b |= kBack;    // touchpad click
    PsPadState s{b, l2, r2, Axis(lx, false), Axis(ly, true), Axis(rx, false), Axis(ry, true)};
    AcquireSRWLockExclusive(&g_lock);
    g_state = s;
    g_lastReport = GetTickCount64();
    ReleaseSRWLockExclusive(&g_lock);
}

// `usb`: the pad's input reports are 64 bytes (USB); over Bluetooth they are longer. Windows
// returns every report padded to that length, so the length of one read does not tell.
bool Parse(const BYTE* r, DWORD n, bool dualsense, bool usb) {
    if (n < 10) return false;
    if (dualsense) {
        if (r[0] == 0x31 && n >= 12) { Decode(r + 2, true); return true; }    // Bluetooth, full
        if (r[0] == 0x01 && usb && n >= 64) { Decode(r + 1, true); return true; }   // USB
        if (r[0] == 0x01) { Decode(r + 1, false); return true; }              // Bluetooth, simple
        return false;
    }
    if (r[0] == 0x11 && n >= 12) { Decode(r + 3, false); return true; }       // Bluetooth, full
    if (r[0] == 0x01) { Decode(r + 1, false); return true; }                  // USB / simple
    return false;
}

// Finds a connected PlayStation controller; returns its handle (or INVALID_HANDLE_VALUE).
HANDLE Open(const Model** model) {
    GUID hid;
    HidD_GetHidGuid(&hid);
    HDEVINFO set = SetupDiGetClassDevsW(&hid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    HANDLE found = INVALID_HANDLE_VALUE;
    SP_DEVICE_INTERFACE_DATA ifd{sizeof(ifd)};
    for (DWORD i = 0; found == INVALID_HANDLE_VALUE && SetupDiEnumDeviceInterfaces(set, nullptr, &hid, i, &ifd); ++i) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifd, nullptr, 0, &need, nullptr);
        if (!need) continue;
        std::string buf(need, '\0');
        auto* det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(&buf[0]);
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, det, need, nullptr, nullptr)) continue;
        // Attributes can be read without access rights; only Sony pads are opened for reading.
        HANDLE probe = CreateFileW(det->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (probe == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES a{sizeof(a)};
        const bool ok = HidD_GetAttributes(probe, &a);
        CloseHandle(probe);
        if (!ok || a.VendorID != kSony) continue;
        for (const Model& m : kModels) {
            if (m.pid != a.ProductID) continue;
            HANDLE h = CreateFileW(det->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE)
                h = CreateFileW(det->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                FVE_LOG("ps-pad: %s found but could not be opened (error %lu) - another program may hold it", m.name,
                        GetLastError());
                break;
            }
            found = h;
            *model = &m;
            break;
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

DWORD WINAPI Reader(void*) {
    for (;;) {
        const Model* m = nullptr;
        HANDLE h = Open(&m);
        if (h == INVALID_HANDLE_VALUE) {
            Sleep(1000);
            continue;
        }
        // Over Bluetooth the pads send a short report until their calibration is read once;
        // reading it switches them to the full report (harmless over USB).
        BYTE feature[64] = {};
        feature[0] = m->dualsense ? 0x05 : 0x02;
        HidD_GetFeature(h, feature, m->dualsense ? 41 : 37);
        USHORT reportLen = 0;
        PHIDP_PREPARSED_DATA pp = nullptr;
        if (HidD_GetPreparsedData(h, &pp)) {
            HIDP_CAPS caps{};
            if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS) reportLen = caps.InputReportByteLength;
            HidD_FreePreparsedData(pp);
        }
        const bool usb = reportLen == 64;
        BYTE r[600];
        DWORD n = 0;
        bool logged = false;
        unsigned bad = 0;
        while (ReadFile(h, r, sizeof(r), &n, nullptr)) {
            if (!logged && n) {
                snprintf(g_name, sizeof(g_name), "%s (%s)", m->name, usb ? "USB" : "Bluetooth");
                FVE_LOG("ps-pad: %s connected (report 0x%02X, %lu bytes)", g_name, r[0], n);
                logged = true;
            }
            if (!Parse(r, n, m->dualsense, usb) && ++bad == 50)
                FVE_LOG("ps-pad: unrecognised reports (0x%02X, %lu bytes)", r[0], n);
        }
        const DWORD err = GetLastError();
        CloseHandle(h);
        FVE_LOG("ps-pad: %s disconnected (read error %lu)", g_name[0] ? g_name : m->name, err);
        AcquireSRWLockExclusive(&g_lock);
        g_lastReport = 0;
        ReleaseSRWLockExclusive(&g_lock);
        Sleep(500);
    }
}

bool g_installed = false;

}  // namespace

void InstallPsPad() {
    if (g_installed) return;
    g_installed = true;
    if (HANDLE t = CreateThread(nullptr, 64 * 1024, &Reader, nullptr, 0, nullptr)) {
        SetThreadPriority(t, THREAD_PRIORITY_ABOVE_NORMAL);
        CloseHandle(t);
        FVE_LOG("ps-pad: PlayStation controller support on (DualSense, DualSense Edge, DualShock 4)");
    }
}

bool PsPadRead(PsPadState* out) {
    AcquireSRWLockShared(&g_lock);
    // A pad that stops reporting (asleep, out of range) counts as gone after half a second.
    const bool live = g_lastReport && GetTickCount64() - g_lastReport < 500;
    if (live) *out = g_state;
    ReleaseSRWLockShared(&g_lock);
    return live;
}

const char* PsPadName() { return g_name; }

}  // namespace fve
