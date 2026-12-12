// SPDX-License-Identifier: GPL-2.0-only
// gt7ffb.dll - rebuilt force feedback for GT7 on RyGT-based emulators (RyGT, TuberGT7).
//
// Injected into the game process by gt7ffb.exe. It swaps entries of the SDL dynamic-API jump table
// inside libScePad.prx (found at run time, see padscan.h) so the emulator's ~60 Hz constant-force
// updates are captured instead
// of being sent straight to the wheel. An output thread then rebuilds the force at a high
// rate (layer 1) and adds effects synthesised from GT7's UDP telemetry (layer 2).
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <windows.h>
#include <psapi.h>
#include <avrt.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <share.h>
#include <math.h>
#include <limits.h>
#include <atomic>
#include <string>
#include <vector>
#include "common.h"
#include "dsp.h"
#include "gt7tel.h"
#include "lang.h"
#include "latcomp.h"
#include "padscan.h"
#include "wheeldetect.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "avrt.lib")

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

// ------------------------------------------------------------------ config
struct Cfg {
    // layer 1: the game's own force
    double gain = 1.0;        // 1.0 = same size as the emulator's output
    double interp = 1.0;      // interpolation delay in game frames
    double smooth_hz = 80.0;  // low-pass after interpolation, 0 = off
    double gamma = 1.0;       // <1 boosts small forces
    double min_force = 0.0;
    double softclip = 0.85;
    double slew = 0.0;        // full scale per second, 0 = off
    double impact_slew = 15.0;  // max rate of the game's own force, full scale per second, 0 = off
    double out_hz = 500.0;
    // latency compensation from the physical wheel angle
    double latcomp = 1.8;     // strength, 0 = off; ~1.8 makes the centre force lead the wheel slightly
    double latcomp_max = 0.12;
    double shiver_damp = 0.0;   // damping of quick (> ~3 Hz) wheel motion, full scale per rad/s
    double latcomp_hz = 15.0;   // smoothing of the wheel speed used by the compensation
    double chatter_cap = 0.15;  // slide chatter: how much frame-to-frame jumping of the game force to keep, 0 = off
    double chatter_hz = 8.0;    // slide chatter: what is left of the force while it is being calmed
    double latency_ms = 0.0;  // 0 = learn it, otherwise fixed
    int wheel_vid = 0, wheel_pid = 0, wheel_axis = 0, wheel_invert = 0;  // vid 0 = find automatically
    double wheel_range_deg = 720.0;
    // layer 2: telemetry effects
    int telemetry = 1;
    std::string hosts = "auto";
    int listen_port = 33740;
    int game_port = 33739;
    char heartbeat = 'B';
    double road = 0.12;       // torque per 1 m/s left/right front suspension velocity difference
    double kerb = 0.05;       // vibration amplitude at full roughness
    double kerb_ref = 0.30;   // front suspension HF velocity (m/s) treated as full roughness
    double slip = 0.04;       // lock-up / wheelspin vibration amplitude
    double slip_start = 0.08, slip_full = 0.30;
    double slip_hz = 30.0;
    double vib_min_hz = 20.0, vib_max_hz = 90.0;
    int record = 0;
    int language = kLangAuto;  // status messages and log: auto (Windows display language), en, zh
};

static HMODULE g_self;
static wchar_t g_dir[MAX_PATH];
static wchar_t g_cfgPath[MAX_PATH];
static FILE* g_log;
static CRITICAL_SECTION g_logCs;
static double g_qpf;

// The worker thread does everything that can block (files, joystick enumeration) so the 500 Hz
// output thread never waits on a disk or a driver.
static HANDLE g_workEv;                  // wakes the worker thread
static volatile LONG g_workerRunning;
static std::vector<std::string> g_logQ;  // log lines waiting for the worker thread (under g_logCs)
static HANDLE g_thOut, g_thTel, g_thWork;

static Gt7FfbStatus g_stDummy;
static Gt7FfbStatus* g_st = &g_stDummy;

static Cfg g_cfg;
static SRWLOCK g_cfgLock = SRWLOCK_INIT;
static volatile LONG g_cfgVer;
static FILETIME g_cfgTime;

// SDL originals and captured effect state
static PFN_HapticNewEffect g_oNew;
static PFN_HapticUpdateEffect g_oUpdate;
static PFN_HapticRunEffect g_oRun;
static PFN_HapticStopEffect g_oStop;
static PFN_HapticDestroyEffect g_oDestroy;
static CRITICAL_SECTION g_sdlCs;            // serialises every SDL haptic call
static SRWLOCK g_effLock = SRWLOCK_INIT;    // protects g_h / g_id / g_eff / g_fail
static void* g_h;
static int g_id = -1;
static SdlEffect g_eff;
static LONG g_fail;
static volatile LONG g_outRunning;

static Ring g_ring;                         // game force samples (-1..1)
static SRWLOCK g_ringLock = SRWLOCK_INIT;
static volatile LONG64 g_inCount;

// telemetry features
struct TelSnap {
    double t = -1e9;
    bool valid = false;
    char fmt = 0;
    uint16_t flags = 0;
    double speed = 0, kickHp = 0, rough = 0, roughFast = 0, slipAmt = 0, slipF = 0;
    double svFL = 0, svFR = 0, brake = 0, throttle = 0, steer = 0;
};
static TelSnap g_tel;
static SRWLOCK g_telLock = SRWLOCK_INIT;
static Ring g_kick;
static SRWLOCK g_kickLock = SRWLOCK_INIT;

static double Now() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / g_qpf;
}

// ------------------------------------------------------------------ logging
static void Log(const wchar_t* fmt, ...) {
    wchar_t buf[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _TRUNCATE, fmt, ap);
    va_end(ap);
    char u8[4096];
    WideCharToMultiByte(CP_UTF8, 0, buf, -1, u8, sizeof u8, NULL, NULL);
    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[4200];
    _snprintf_s(line, _TRUNCATE, "%04d-%02d-%02d %02d:%02d:%02d.%03d %s\n", st.wYear, st.wMonth, st.wDay, st.wHour,
                st.wMinute, st.wSecond, st.wMilliseconds, u8);
    bool queued = false;
    EnterCriticalSection(&g_logCs);
    if (g_workerRunning) {
        if (g_logQ.size() < 4000) g_logQ.emplace_back(line);
        queued = true;
    } else if (g_log) {
        fputs(line, g_log);
        fflush(g_log);
    }
    LeaveCriticalSection(&g_logCs);
    if (queued) SetEvent(g_workEv);
}

static void SetMsg(const wchar_t* fmt, ...) {
    wchar_t buf[200];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _TRUNCATE, fmt, ap);
    va_end(ap);
    wcscpy_s(g_st->msg, buf);
    Log(L"%s", buf);
}

// ------------------------------------------------------------------ config file
static std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static void ParseCfg(const std::string& text, Cfg& c) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t e = text.find('\n', pos);
        std::string line = text.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        pos = e == std::string::npos ? text.size() : e + 1;
        size_t cm = line.find_first_of(";#");
        if (cm != std::string::npos) line.resize(cm);
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = Trim(line.substr(0, eq)), v = Trim(line.substr(eq + 1));
        for (char& ch : k) ch = (char)tolower((unsigned char)ch);
        double d = atof(v.c_str());
        if (k == "gain") c.gain = d;
        else if (k == "interp_frames") c.interp = d;
        else if (k == "smooth_hz") c.smooth_hz = d;
        else if (k == "gamma") c.gamma = d;
        else if (k == "min_force") c.min_force = d;
        else if (k == "softclip") c.softclip = d;
        else if (k == "slew") c.slew = d;
        else if (k == "impact_slew") c.impact_slew = d;
        else if (k == "out_hz") c.out_hz = d;
        else if (k == "telemetry") c.telemetry = (int)d;
        else if (k == "hosts") c.hosts = v;
        else if (k == "listen_port") c.listen_port = (int)d;
        else if (k == "game_port") c.game_port = (int)d;
        else if (k == "heartbeat") c.heartbeat = v.empty() ? 'B' : v[0];
        else if (k == "road") c.road = d;
        else if (k == "kerb") c.kerb = d;
        else if (k == "kerb_ref") c.kerb_ref = d;
        else if (k == "slip") c.slip = d;
        else if (k == "slip_start") c.slip_start = d;
        else if (k == "slip_full") c.slip_full = d;
        else if (k == "slip_hz") c.slip_hz = d;
        else if (k == "vib_min_hz") c.vib_min_hz = d;
        else if (k == "vib_max_hz") c.vib_max_hz = d;
        else if (k == "record") c.record = (int)d;
        else if (k == "latcomp") c.latcomp = d;
        else if (k == "latcomp_max") c.latcomp_max = d;
        else if (k == "shiver_damp") c.shiver_damp = d;
        else if (k == "latcomp_hz") c.latcomp_hz = d;
        else if (k == "chatter_cap") c.chatter_cap = d;
        else if (k == "chatter_hz") c.chatter_hz = d;
        else if (k == "latency_ms") c.latency_ms = d;
        else if (k == "wheel_vid") c.wheel_vid = (int)strtol(v.c_str(), NULL, 0);
        else if (k == "wheel_pid") c.wheel_pid = (int)strtol(v.c_str(), NULL, 0);
        else if (k == "wheel_axis") c.wheel_axis = (int)d;
        else if (k == "wheel_invert") c.wheel_invert = (int)d;
        else if (k == "wheel_range_deg") c.wheel_range_deg = d;
        else if (k == "language") c.language = ParseLanguage(v.c_str());
    }
    c.latcomp = std::clamp(c.latcomp, 0.0, 3.0);
    c.latcomp_max = std::clamp(c.latcomp_max, 0.0, 0.4);
    c.shiver_damp = std::clamp(c.shiver_damp, 0.0, 0.3);
    c.latcomp_hz = std::clamp(c.latcomp_hz, 5.0, 60.0);
    c.chatter_cap = std::clamp(c.chatter_cap, 0.0, 5.0);
    c.chatter_hz = std::clamp(c.chatter_hz, 2.0, 40.0);
    c.latency_ms = std::clamp(c.latency_ms, 0.0, 200.0);
    c.wheel_axis = std::clamp(c.wheel_axis, 0, 5);
    c.wheel_range_deg = std::clamp(c.wheel_range_deg, 90.0, 3600.0);
    c.gain = std::clamp(c.gain, 0.0, 5.0);
    c.interp = std::clamp(c.interp, 0.0, 3.0);
    c.smooth_hz = std::clamp(c.smooth_hz, 0.0, 250.0);
    c.gamma = std::clamp(c.gamma, 0.3, 3.0);
    c.min_force = std::clamp(c.min_force, 0.0, 0.3);
    c.softclip = std::clamp(c.softclip, 0.5, 1.0);
    c.slew = std::clamp(c.slew, 0.0, 1000.0);
    c.impact_slew = std::clamp(c.impact_slew, 0.0, 1000.0);
    if (c.impact_slew > 0) c.impact_slew = std::max(c.impact_slew, 3.0);
    c.out_hz = std::clamp(c.out_hz, 60.0, 1000.0);
    c.kerb_ref = std::max(c.kerb_ref, 0.01);
    if (c.slip_full <= c.slip_start) c.slip_full = c.slip_start + 0.05;
    c.vib_min_hz = std::clamp(c.vib_min_hz, 5.0, 200.0);
    c.vib_max_hz = std::clamp(c.vib_max_hz, c.vib_min_hz, 200.0);
    if (c.heartbeat != 'A' && c.heartbeat != 'B' && c.heartbeat != '~') c.heartbeat = 'B';
}

static void LoadCfg() {
    Cfg c;
    std::string text;
    FILE* f = NULL;
    bool found = _wfopen_s(&f, g_cfgPath, L"rb") == 0 && f;
    if (found) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        fclose(f);
        if (text.size() >= 3 && (uint8_t)text[0] == 0xEF && (uint8_t)text[1] == 0xBB && (uint8_t)text[2] == 0xBF)
            text.erase(0, 3);
        ParseCfg(text, c);
    }
    g_english = LanguageIsEnglish(c.language);
    if (!found) Log(TR(L"没有找到配置文件 %s，使用默认值", L"Config file %s not found, using defaults"), g_cfgPath);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(g_cfgPath, GetFileExInfoStandard, &fa)) g_cfgTime = fa.ftLastWriteTime;
    AcquireSRWLockExclusive(&g_cfgLock);
    g_cfg = c;
    ReleaseSRWLockExclusive(&g_cfgLock);
    InterlockedIncrement(&g_cfgVer);
    Log(L"%s gain=%.2f interp=%.2f smooth=%.0fHz gamma=%.2f min=%.3f softclip=%.2f slew=%.0f impact_slew=%.0f chatter=%.2f@%.0fHz out=%.0fHz | "
        L"telemetry=%d hb=%c road=%.3f kerb=%.3f/%.2f slip=%.3f(%.2f-%.2f @%.0fHz) vib=%.0f-%.0fHz record=%d",
        TR(L"配置:", L"Config:"), c.gain, c.interp, c.smooth_hz, c.gamma, c.min_force, c.softclip, c.slew, c.impact_slew, c.chatter_cap, c.chatter_hz, c.out_hz,
        c.telemetry,
        c.heartbeat, c.road, c.kerb, c.kerb_ref, c.slip, c.slip_start, c.slip_full, c.slip_hz, c.vib_min_hz,
        c.vib_max_hz, c.record);
    const wchar_t* latMode = c.latency_ms > 0 ? TR(L"固定", L"fixed") : TR(L"自动", L"auto");
    if (c.wheel_vid)
        Log(TR(L"延迟补偿: latcomp=%.2f max=%.2f shiver_damp=%.3f hz=%.0f latency=%s 方向盘(手动)=%04x:%04x 轴%d 范围%.0f° 反向%d",
               L"Latency comp: latcomp=%.2f max=%.2f shiver_damp=%.3f hz=%.0f latency=%s wheel (manual)=%04x:%04x axis %d range %.0f° invert %d"),
            c.latcomp, c.latcomp_max, c.shiver_damp, c.latcomp_hz, latMode, c.wheel_vid, c.wheel_pid, c.wheel_axis,
            c.wheel_range_deg, c.wheel_invert);
    else
        Log(TR(L"延迟补偿: latcomp=%.2f max=%.2f shiver_damp=%.3f hz=%.0f latency=%s 方向盘=自动识别",
               L"Latency comp: latcomp=%.2f max=%.2f shiver_damp=%.3f hz=%.0f latency=%s wheel=auto-detect"),
            c.latcomp, c.latcomp_max, c.shiver_damp, c.latcomp_hz, latMode);
}

// ------------------------------------------------------------------ physical wheel angle (WinMM)
// The selected axis: manual (VID/PID/axis/range from gt7ffb.ini) or found automatically.
static int g_joy = -1;
static JOYCAPSW g_joyCaps;
static int g_joyAxis = 0;
static double g_joyScale = 0, g_joyOffset = 0;  // rad = scale * norm + offset
static double g_joyRightSign = 1;              // norm * this > 0 = turned right

static const wchar_t kAxisName[] = L"XYZRUV";

static bool AxisPresent(const JOYCAPSW& k, int axis) {
    switch (axis) {
        case 0: case 1: return true;
        case 2: return (k.wCaps & JOYCAPS_HASZ) != 0;
        case 3: return (k.wCaps & JOYCAPS_HASR) != 0;
        case 4: return (k.wCaps & JOYCAPS_HASU) != 0;
        case 5: return (k.wCaps & JOYCAPS_HASV) != 0;
    }
    return false;
}

// Axis position normalised to -1..1; false if it has no range.
static bool AxisNorm(const JOYCAPSW& k, const JOYINFOEX& ji, int axis, double* norm) {
    DWORD v;
    double lo, hi;
    switch (axis) {
        case 1: v = ji.dwYpos; lo = k.wYmin; hi = k.wYmax; break;
        case 2: v = ji.dwZpos; lo = k.wZmin; hi = k.wZmax; break;
        case 3: v = ji.dwRpos; lo = k.wRmin; hi = k.wRmax; break;
        case 4: v = ji.dwUpos; lo = k.wUmin; hi = k.wUmax; break;
        case 5: v = ji.dwVpos; lo = k.wVmin; hi = k.wVmax; break;
        default: v = ji.dwXpos; lo = k.wXmin; hi = k.wXmax; break;
    }
    if (hi <= lo) return false;
    *norm = (v - 0.5 * (lo + hi)) / (0.5 * (hi - lo));
    return true;
}

static bool JoyPoll(UINT id, JOYINFOEX* ji) {
    memset(ji, 0, sizeof *ji);
    ji->dwSize = sizeof *ji;
    ji->dwFlags = JOY_RETURNALL;
    return joyGetPosEx(id, ji) == JOYERR_NOERROR;
}

// A chosen wheel axis, handed from the worker thread to the output thread.
struct JoySel {
    int joy = -1;
    JOYCAPSW caps = {};
    int axis = 0;
    double scale = 0, offset = 0, rightSign = 1;
};

static void JoyApply(const JoySel& s) {
    g_joy = s.joy;
    g_joyCaps = s.caps;
    g_joyAxis = s.axis;
    g_joyScale = s.scale;
    g_joyOffset = s.offset;
    g_joyRightSign = s.rightSign;
}

// Manual mode: the joystick with the configured VID/PID. joyGetDevCaps over every id takes
// 40-180 ms, so this runs on the worker thread.
static bool WheelFindManual(int vid, int pid, int axis, int invert, double rangeDeg, JoySel* s) {
    UINT n = std::min<UINT>(joyGetNumDevs(), 16);
    for (UINT i = 0; i < n; i++) {
        JOYCAPSW caps;
        JOYINFOEX ji;
        if (joyGetDevCapsW(i, &caps, sizeof caps) != JOYERR_NOERROR) continue;
        if (caps.wMid != vid || caps.wPid != pid) continue;
        if (!JoyPoll(i, &ji)) continue;
        double inv = invert ? -1.0 : 1.0;
        s->joy = (int)i;
        s->caps = caps;
        s->axis = axis;
        s->scale = rangeDeg * 0.5 * M_PI / 180.0 * inv;
        s->offset = 0;
        s->rightSign = inv;
        Log(TR(L"方向盘角度(手动): WinMM 手柄 %u (%04x:%04x) 轴 %c 全程 %.0f°",
               L"Wheel angle (manual): WinMM joystick %u (%04x:%04x) axis %c, full range %.0f°"),
            i, caps.wMid, caps.wPid, kAxisName[axis], rangeDeg);
        return true;
    }
    return false;
}

// Auto mode: every axis of every joystick, fed to WheelDetect against the telemetry steering angle.
struct JoyList {
    UINT id[16];
    JOYCAPSW caps[16];
    int n = 0;
    void refresh() {
        n = 0;
        UINT cnt = std::min<UINT>(joyGetNumDevs(), 16);
        for (UINT i = 0; i < cnt && n < 16; i++) {
            JOYINFOEX ji;
            if (joyGetDevCapsW(i, &caps[n], sizeof caps[n]) != JOYERR_NOERROR) continue;
            if (!JoyPoll(i, &ji)) continue;
            id[n++] = i;
        }
    }
};

// Joystick enumeration requested by the output thread, run by the worker thread.
enum { kJobNone = 0, kJobManual = 1, kJobList = 2 };
static struct WheelJob {
    SRWLOCK lock = SRWLOCK_INIT;
    int req = kJobNone, busy = 0, done = kJobNone;  // waiting / running / result ready
    int vid = 0, pid = 0, axis = 0, invert = 0;
    double rangeDeg = 0;
    bool found = false;
    JoySel sel;
    JoyList list;
} g_wj;

static bool WheelJobIdle() {
    AcquireSRWLockShared(&g_wj.lock);
    bool idle = g_wj.req == kJobNone && !g_wj.busy && g_wj.done == kJobNone;
    ReleaseSRWLockShared(&g_wj.lock);
    return idle;
}

static void WheelJobPost(int kind, const Cfg& c) {
    AcquireSRWLockExclusive(&g_wj.lock);
    g_wj.req = kind;
    g_wj.vid = c.wheel_vid;
    g_wj.pid = c.wheel_pid;
    g_wj.axis = c.wheel_axis;
    g_wj.invert = c.wheel_invert;
    g_wj.rangeDeg = c.wheel_range_deg;
    ReleaseSRWLockExclusive(&g_wj.lock);
    SetEvent(g_workEv);
}

// Output thread: a finished result of this kind (a result of the other kind, left over from
// before a mode switch, is dropped).
static bool WheelJobTake(int kind, bool* found, JoySel* sel, JoyList* list) {
    bool got = false;
    AcquireSRWLockExclusive(&g_wj.lock);
    if (g_wj.done == kind) {
        got = true;
        *found = g_wj.found;
        if (sel) *sel = g_wj.sel;
        if (list) *list = g_wj.list;
    }
    g_wj.done = kJobNone;
    ReleaseSRWLockExclusive(&g_wj.lock);
    return got;
}

// Worker thread.
static void WheelJobRun() {
    AcquireSRWLockExclusive(&g_wj.lock);
    int kind = g_wj.req;
    int vid = g_wj.vid, pid = g_wj.pid, axis = g_wj.axis, invert = g_wj.invert;
    double rangeDeg = g_wj.rangeDeg;
    g_wj.req = kJobNone;
    if (kind) g_wj.busy = 1;
    ReleaseSRWLockExclusive(&g_wj.lock);
    if (!kind) return;
    static JoyList list;  // ~12 KB: keep it off the stack
    JoySel sel;
    bool found;
    if (kind == kJobManual) {
        found = WheelFindManual(vid, pid, axis, invert, rangeDeg, &sel);
    } else {
        list.refresh();
        found = list.n > 0;
    }
    AcquireSRWLockExclusive(&g_wj.lock);
    g_wj.busy = 0;
    g_wj.done = kind;
    g_wj.found = found;
    g_wj.sel = sel;
    if (kind == kJobList) g_wj.list = list;
    ReleaseSRWLockExclusive(&g_wj.lock);
}

static bool WheelRead(double* rad, double* right) {
    if (g_joy < 0) return false;
    JOYINFOEX ji;
    double norm;
    if (!JoyPoll((UINT)g_joy, &ji) || !AxisNorm(g_joyCaps, ji, g_joyAxis, &norm)) return false;
    *rad = g_joyScale * norm + g_joyOffset;
    *right = norm * g_joyRightSign;
    return true;
}

static Cfg CfgGet() {
    AcquireSRWLockShared(&g_cfgLock);
    Cfg c = g_cfg;
    ReleaseSRWLockShared(&g_cfgLock);
    return c;
}

static void MaybeReload() {
    bool req = InterlockedExchange(&g_st->reload, 0) != 0;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    FILETIME ft = {};
    if (GetFileAttributesExW(g_cfgPath, GetFileExInfoStandard, &fa)) ft = fa.ftLastWriteTime;
    if (req || CompareFileTime(&ft, &g_cfgTime) != 0) {
        Sleep(50);  // let the editor finish writing
        LoadCfg();
        SetMsg(TR(L"配置已重新加载", L"Config reloaded"));
    }
}

// ------------------------------------------------------------------ hooks
static void PushSample(int16_t level) {
    double t = Now();
    AcquireSRWLockExclusive(&g_ringLock);
    g_ring.push(t, level / 32767.0);
    ReleaseSRWLockExclusive(&g_ringLock);
    InterlockedIncrement64(&g_inCount);
}

static void Capture(void* h, int id, const SdlEffect* e) {
    AcquireSRWLockExclusive(&g_effLock);
    bool first = g_id < 0;
    g_h = h;
    g_id = id;
    memcpy(&g_eff, e, sizeof g_eff);
    ReleaseSRWLockExclusive(&g_effLock);
    if (first) {
        InterlockedExchange(&g_st->active, 1);
        Log(TR(L"捕获到游戏的恒定力效果 (haptic=%p id=%d)", L"Captured the game's constant-force effect (haptic=%p id=%d)"), h,
            id);
    }
}

static int Hk_New(void* h, SdlEffect* e) {
    EnterCriticalSection(&g_sdlCs);
    int id = g_oNew(h, e);
    if (id >= 0 && e && e->type == SDL_HAPTIC_CONSTANT_T) {
        Capture(h, id, e);
        PushSample(e->constant.level);
    }
    LeaveCriticalSection(&g_sdlCs);
    return id;
}

static int Hk_Update(void* h, int id, SdlEffect* e) {
    if (e && e->type == SDL_HAPTIC_CONSTANT_T) {
        Capture(h, id, e);
        PushSample(e->constant.level);
        if (g_outRunning && !g_st->bypass) {
            // Our output thread sends this force; report a failure it saw so the emulator
            // recreates the effect.
            AcquireSRWLockExclusive(&g_effLock);
            LONG fail = g_fail;
            g_fail = 0;
            ReleaseSRWLockExclusive(&g_effLock);
            return fail ? -1 : 0;
        }
    }
    EnterCriticalSection(&g_sdlCs);
    int r = g_oUpdate(h, id, e);
    LeaveCriticalSection(&g_sdlCs);
    return r;
}

static int Hk_Run(void* h, int id, uint32_t it) {
    EnterCriticalSection(&g_sdlCs);
    int r = g_oRun(h, id, it);
    LeaveCriticalSection(&g_sdlCs);
    return r;
}

static int Hk_Stop(void* h, int id) {
    EnterCriticalSection(&g_sdlCs);
    int r = g_oStop(h, id);
    LeaveCriticalSection(&g_sdlCs);
    return r;
}

static void Hk_Destroy(void* h, int id) {
    EnterCriticalSection(&g_sdlCs);
    AcquireSRWLockExclusive(&g_effLock);
    if (h == g_h && id == g_id) {
        g_id = -1;
        InterlockedExchange(&g_st->active, 0);
    }
    ReleaseSRWLockExclusive(&g_effLock);
    g_oDestroy(h, id);
    LeaveCriticalSection(&g_sdlCs);
}

struct HookDef {
    int func;  // index into PadHaptics: 0 New, 1 Update, 2 Run, 3 Stop, 4 Destroy
    void* hook;
    void** orig;
    void** entry;
};
static HookDef g_hooks[] = {
    {0, (void*)Hk_New, (void**)&g_oNew, NULL},
    {1, (void*)Hk_Update, (void**)&g_oUpdate, NULL},
    {2, (void*)Hk_Run, (void**)&g_oRun, NULL},
    {3, (void*)Hk_Stop, (void**)&g_oStop, NULL},
    {4, (void*)Hk_Destroy, (void**)&g_oDestroy, NULL},
};

static bool Readable(const void* p, size_t len) {
    MEMORY_BASIC_INFORMATION mbi;
    const uint8_t* a = (const uint8_t*)p;
    while (len) {
        if (!VirtualQuery(a, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
        size_t avail = (size_t)((const uint8_t*)mbi.BaseAddress + mbi.RegionSize - a);
        if (avail >= len) return true;
        a += avail;
        len -= avail;
    }
    return true;
}

static bool ExecutableMemory(uintptr_t v) {
    MEMORY_BASIC_INFORMATION mbi;
    return VirtualQuery((void*)v, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT &&
           (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
}

static uint8_t* FindPad() {
    HMODULE h = GetModuleHandleW(L"libScePad.prx");
    if (h) return (uint8_t*)h;
    HMODULE mods[2048];
    DWORD need = 0;
    if (EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) {
        DWORD cnt = std::min<DWORD>(need / sizeof(HMODULE), 2048);
        for (DWORD i = 0; i < cnt; i++) {
            wchar_t nm[MAX_PATH];
            if (GetModuleBaseNameW(GetCurrentProcess(), mods[i], nm, MAX_PATH) && !_wcsicmp(nm, L"libScePad.prx"))
                return (uint8_t*)mods[i];
        }
    }
    // Manually mapped image: a PE whose export directory names it libScePad.prx.
    MEMORY_BASIC_INFORMATION mbi;
    uint8_t* p = (uint8_t*)0x10000;
    while (VirtualQuery(p, &mbi, sizeof mbi)) {
        uint8_t* b = (uint8_t*)mbi.BaseAddress;
        if (mbi.State == MEM_COMMIT && b == mbi.AllocationBase && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
            b[0] == 'M' && b[1] == 'Z' && !_stricmp(PadExportName(b, Readable), "libScePad.prx"))
            return b;
        uint8_t* nx = b + mbi.RegionSize;
        if (nx <= p) break;
        p = nx;
    }
    return NULL;
}

static void WritePtr(void** entry, void* value) {
    MEMORY_BASIC_INFORMATION mbi;
    DWORD old = 0;
    bool prot = false;
    if (VirtualQuery(entry, &mbi, sizeof mbi) &&
        !(mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        prot = VirtualProtect(entry, sizeof(void*), PAGE_READWRITE, &old) != 0;
    InterlockedExchangePointer(entry, value);
    if (prot) VirtualProtect(entry, sizeof(void*), old, &old);
}

// Installs the hooks, or re-installs them when SDL rewrote its jump table.
static int ApplyHooks() {
    int changed = 0;
    for (HookDef& h : g_hooks) {
        void* cur = *(void* volatile*)h.entry;
        if (cur == h.hook) continue;
        *(void* volatile*)h.orig = cur;  // original first, then publish the hook
        MemoryBarrier();
        WritePtr(h.entry, h.hook);
        changed++;
    }
    return changed;
}

// ------------------------------------------------------------------ telemetry thread
static std::vector<sockaddr_in> HeartbeatTargets(const Cfg& c) {
    std::vector<sockaddr_in> out;
    auto add = [&](const char* ip) {
        sockaddr_in a = {};
        a.sin_family = AF_INET;
        a.sin_port = htons((u_short)c.game_port);
        if (inet_pton(AF_INET, ip, &a.sin_addr) != 1) return;
        for (const sockaddr_in& o : out)
            if (o.sin_addr.s_addr == a.sin_addr.s_addr) return;
        out.push_back(a);
    };
    if (c.hosts == "auto" || c.hosts.empty()) {
        add("127.0.0.1");
        char hn[256];
        if (gethostname(hn, sizeof hn) == 0) {
            addrinfo hints = {}, *res = NULL;
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_DGRAM;
            if (getaddrinfo(hn, NULL, &hints, &res) == 0) {
                for (addrinfo* r = res; r; r = r->ai_next) {
                    char ip[64];
                    inet_ntop(AF_INET, &((sockaddr_in*)r->ai_addr)->sin_addr, ip, sizeof ip);
                    add(ip);
                }
                freeaddrinfo(res);
            }
        }
    } else {
        size_t p = 0;
        while (p <= c.hosts.size()) {
            size_t e = c.hosts.find(',', p);
            std::string ip = Trim(c.hosts.substr(p, e == std::string::npos ? std::string::npos : e - p));
            if (!ip.empty()) add(ip.c_str());
            if (e == std::string::npos) break;
            p = e + 1;
        }
    }
    return out;
}

static DWORD WINAPI TelemetryThread(void*) {
    Cfg c = CfgGet();
    LONG cfgVer = g_cfgVer;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET s = INVALID_SOCKET;
    for (;;) {
        s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        BOOL off = FALSE;
        DWORD br = 0;
        WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &br, NULL, NULL);
        sockaddr_in a = {};
        a.sin_family = AF_INET;
        a.sin_port = htons((u_short)c.listen_port);
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(s, (sockaddr*)&a, sizeof a) == 0) break;
        SetMsg(TR(L"遥测端口 %d 被占用（SimHub 的 GT7 遥测开着吗？），10 秒后重试",
                  L"Telemetry port %d is in use (is SimHub's GT7 telemetry on?), retrying in 10 s"),
               c.listen_port);
        closesocket(s);
        Sleep(10000);
    }
    DWORD to = 100;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof to);
    std::vector<sockaddr_in> targets = HeartbeatTargets(c);
    {
        std::wstring list;
        for (const sockaddr_in& t : targets) {
            char ip[64];
            inet_ntop(AF_INET, &t.sin_addr, ip, sizeof ip);
            wchar_t w[64];
            swprintf_s(w, L"%S ", ip);
            list += w;
        }
        Log(TR(L"遥测: 监听 %d，向 %s端口 %d 发心跳 '%c'", L"Telemetry: listening on %d, heartbeat to %son port %d, type '%c'"),
            c.listen_port, list.c_str(), c.game_port, c.heartbeat);
    }

    char hb = c.heartbeat;
    double lastHb = -1e9, lastPkt = Now(), lastSwitch = Now(), statT0 = Now();
    uint64_t statN = 0, bad = 0;
    bool loggedFirst = false, locked = false;
    uint8_t buf[2048], dec[2048];
    bool havePrev = false;
    int32_t prevId = 0;
    float prevSusp[4] = {};
    HP1 hpKick, hpRough;
    double rough = 0, roughFast = 0;

    for (;;) {
        double t = Now();
        if (g_cfgVer != cfgVer) { cfgVer = g_cfgVer; c = CfgGet(); }
        if (t - lastHb > 1.0) {
            for (const sockaddr_in& a : targets) sendto(s, &hb, 1, 0, (const sockaddr*)&a, sizeof a);
            lastHb = t;
        }
        if (!locked && t - lastPkt > 6.0 && t - lastSwitch > 6.0) {  // no data yet: try another packet type
            hb = hb == 'B' ? 'A' : hb == 'A' ? '~' : 'B';
            lastSwitch = t;
        }
        if (t - statT0 >= 1.0) {
            g_st->telRate = statN / (t - statT0);
            g_st->telCount += statN;
            if (t - lastPkt > 1.0) g_st->telFormat = 0;
            statN = 0;
            statT0 = t;
        }

        sockaddr_in from;
        int fl = sizeof from;
        int n = recvfrom(s, (char*)buf, sizeof buf, 0, (sockaddr*)&from, &fl);
        if (n <= 0) continue;
        char fmt = 0;
        if (n < gt7::SIZE_A || !gt7::Decrypt(buf, n, dec, &fmt)) {
            if (++bad == 1 || bad % 1000 == 0)
                Log(TR(L"遥测: 收到 %llu 个无法解密的包 (长度 %d)", L"Telemetry: %llu packets could not be decrypted (length %d)"),
                    bad, n);
            continue;
        }
        t = Now();
        lastPkt = t;
        statN++;
        gt7::Packet p;
        gt7::Parse(dec, n, fmt, p);
        if (!loggedFirst) {
            loggedFirst = true;
            locked = true;
            hb = fmt;
            Log(TR(L"遥测: 收到第一个 GT7 数据包，类型 '%c'，长度 %d", L"Telemetry: first GT7 packet received, type '%c', length %d"),
                fmt, n);
        }
        g_st->telFormat = fmt;

        bool on = (p.flags & gt7::FLAG_ON_TRACK) && !(p.flags & (gt7::FLAG_PAUSED | gt7::FLAG_LOADING));
        double svFL = 0, svFR = 0, kickHp = 0;
        if (havePrev && p.id == prevId) continue;  // duplicate
        if (havePrev && p.id > prevId && p.id - prevId <= 6) {
            double dtp = (p.id - prevId) / 60.0;
            double sv[4];
            for (int i = 0; i < 4; i++) sv[i] = (p.susp[i] - prevSusp[i]) / dtp;
            svFL = sv[0];
            svFR = sv[1];
            kickHp = hpKick.step(sv[0] - sv[1], 3.0, dtp);
            double hf = hpRough.step(0.5 * (sv[0] + sv[1]), 6.0, dtp);
            rough = Ema(rough, fabs(hf), dtp, 0.08);
            // the vibration follows the surface within a frame or two (the slow one decides kerb or slide)
            roughFast = Ema(roughFast, fabs(hf), dtp, 0.03);
        } else {
            hpKick.reset();
            hpRough.reset();
            rough = roughFast = 0;
        }
        prevId = p.id;
        memcpy(prevSusp, p.susp, sizeof prevSusp);
        havePrev = true;

        double v = p.speed, slipF = 0, slipAmt = 0;
        if (v > 3.0) {
            for (int i = 0; i < 2; i++) {
                if (p.tyreRad[i] <= 0.05f) continue;
                double ws = fabs(p.wheelRps[i]) * p.tyreRad[i];
                double sr = (ws - v) / std::max(v, 5.0);
                if (fabs(sr) > fabs(slipF)) slipF = sr;
            }
            slipAmt = Smooth01((fabs(slipF) - c.slip_start) / (c.slip_full - c.slip_start));
        }

        TelSnap ts;
        ts.t = t;
        ts.valid = on;
        ts.fmt = fmt;
        ts.flags = p.flags;
        ts.speed = v;
        ts.kickHp = on ? kickHp : 0;
        ts.rough = on ? rough : 0;
        ts.roughFast = on ? roughFast : 0;
        ts.slipAmt = on ? slipAmt : 0;
        ts.slipF = slipF;
        ts.svFL = svFL;
        ts.svFR = svFR;
        ts.brake = p.brake / 255.0;
        ts.throttle = p.throttle / 255.0;
        ts.steer = p.steer;

        AcquireSRWLockExclusive(&g_telLock);
        g_tel = ts;
        ReleaseSRWLockExclusive(&g_telLock);
        AcquireSRWLockExclusive(&g_kickLock);
        g_kick.push(t, ts.kickHp);
        ReleaseSRWLockExclusive(&g_kickLock);
        g_st->speedKmh = v * 3.6;
        g_st->slipFront = slipF;
        g_st->rough = rough;
    }
}

// ------------------------------------------------------------------ output thread
static FILE* OpenRecording() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t path[MAX_PATH];
    swprintf_s(path, L"%s\\logs\\rec-%04d%02d%02d-%02d%02d%02d.csv", g_dir, st.wYear, st.wMonth, st.wDay, st.wHour,
               st.wMinute, st.wSecond);
    FILE* f = _wfsopen(path, L"wb", _SH_DENYNO);
    if (!f) return NULL;
    fprintf(f, "t,raw,recon,main,road,vib,total,level,bypass,tel_age,speed,flags,svFL,svFR,kickHp,rough,slipF,"
               "slipAmt,brake,throttle,steer,wheel,comp,estL_ms,estK,estR2,latOn,chat\n");
    Log(TR(L"开始记录: %s", L"Recording to %s"), path);
    return f;
}

// What the latency estimator learned, kept between sessions (logs\latcomp_state.txt:
// "lag_s k scale"). k is force per radian of the wheel angle as this plugin measured it; `scale` is
// that measure (rad per unit of the joystick axis): manual mode uses the physical angle, auto mode
// the game's steering angle with its own sign, so k must be converted when the measure changes.
// Files from v1.1 and older have no scale (0 = unknown, used as is).
static void LatStatePath(wchar_t* p) { swprintf_s(p, MAX_PATH, L"%s\\logs\\latcomp_state.txt", g_dir); }

static bool LoadLatState(PhaseEst& e, double* scale) {
    *scale = 0;
    wchar_t p[MAX_PATH];
    LatStatePath(p);
    FILE* f = _wfsopen(p, L"rb", _SH_DENYNO);
    if (!f) return false;
    double lag = 0, k = 0, sc = 0;
    int n = fscanf(f, "%lf %lf %lf", &lag, &k, &sc);
    bool ok = n >= 2 && lag >= 0 && lag <= 0.15 && fabs(k) >= 0.1 && fabs(k) < 20;
    fclose(f);
    if (ok) {
        e.lag = lag;
        e.k = k;
        e.valid = true;
        if (n >= 3 && fabs(sc) > 1e-6 && fabs(sc) < 100) *scale = sc;
    }
    return ok;
}

static void SaveLatState(double lag, double k, double scale) {
    wchar_t p[MAX_PATH];
    LatStatePath(p);
    FILE* f = _wfsopen(p, L"wb", _SH_DENYNO);
    if (!f) return;
    fprintf(f, "%.4f %.4f %.9g\n", lag, k, scale);
    fclose(f);
}

// Output thread -> worker thread: the learned values to write.
static SRWLOCK g_latSaveLock = SRWLOCK_INIT;
static bool g_latSavePending;
static double g_latSaveLag, g_latSaveK, g_latSaveScale;

static void SaveLatStateLater(const PhaseEst& e, double scale) {
    AcquireSRWLockExclusive(&g_latSaveLock);
    g_latSavePending = true;
    g_latSaveLag = e.lag;
    g_latSaveK = e.k;
    g_latSaveScale = scale;
    ReleaseSRWLockExclusive(&g_latSaveLock);
}

// Recording rows (100 Hz) go through a single-producer / single-consumer queue: the output
// thread fills a row, the worker thread formats and writes it.
struct RecRow {
    double t, raw, recon, main, road, vib, total;
    int level, bypass;
    double telAge, speed;
    unsigned flags;
    double svFL, svFR, kickHp, rough, slipF, slipAmt, brake, throttle, steer, wheel, comp, lagMs, k, r2;
    int latOn;
    double chat;
};
static const uint32_t kRecCap = 2048;  // 20 s
static RecRow g_recQ[kRecCap];
static std::atomic<uint32_t> g_recHead{0}, g_recTail{0};  // head: output thread, tail: worker thread
static std::atomic<uint32_t> g_recDrop{0};

static void RecPush(const RecRow& r) {
    uint32_t h = g_recHead.load(std::memory_order_relaxed);
    if (h - g_recTail.load(std::memory_order_acquire) >= kRecCap) {
        g_recDrop.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    g_recQ[h % kRecCap] = r;
    g_recHead.store(h + 1, std::memory_order_release);
}

static void RecWrite(FILE* f, const RecRow& r) {
    fprintf(f, "%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%d,%d,%.3f,%.2f,%u,%.4f,%.4f,%.4f,%.4f,%.4f,%.3f,%.2f,%.2f,%.4f,"
               "%.5f,%.4f,%.1f,%.3f,%.3f,%d,%.3f\n",
            r.t, r.raw, r.recon, r.main, r.road, r.vib, r.total, r.level, r.bypass, r.telAge, r.speed, r.flags, r.svFL,
            r.svFR, r.kickHp, r.rough, r.slipF, r.slipAmt, r.brake, r.throttle, r.steer, r.wheel, r.comp, r.lagMs, r.k,
            r.r2, r.latOn, r.chat);
}

static DWORD WINAPI WorkerThread(void*) {
    Cfg c = CfgGet();
    LONG cfgVer = g_cfgVer;
    double nextCfgCheck = Now() + 0.5, recFlush = 0, recRetry = 0, lastRowT = -1e9;
    FILE* rec = NULL;
    std::vector<std::string> lines;
    for (;;) {
        WaitForSingleObject(g_workEv, 50);
        double t = Now();

        EnterCriticalSection(&g_logCs);
        lines.swap(g_logQ);
        LeaveCriticalSection(&g_logCs);
        if (!lines.empty() && g_log) {
            for (const std::string& l : lines) fputs(l.c_str(), g_log);
            fflush(g_log);
        }
        lines.clear();

        if (t >= nextCfgCheck) {
            nextCfgCheck = t + 0.5;
            MaybeReload();
        }
        if (g_cfgVer != cfgVer) {
            cfgVer = g_cfgVer;
            c = CfgGet();
        }

        WheelJobRun();

        AcquireSRWLockExclusive(&g_latSaveLock);
        bool save = g_latSavePending;
        double lag = g_latSaveLag, k = g_latSaveK, scale = g_latSaveScale;
        g_latSavePending = false;
        ReleaseSRWLockExclusive(&g_latSaveLock);
        if (save) SaveLatState(lag, k, scale);

        uint32_t tail = g_recTail.load(std::memory_order_relaxed);
        uint32_t head = g_recHead.load(std::memory_order_acquire);
        if (head != tail) lastRowT = t;
        if (head != tail && !rec && t >= recRetry) {
            rec = OpenRecording();
            if (!rec) recRetry = t + 5.0;
        }
        for (; tail != head; tail++)
            if (rec) RecWrite(rec, g_recQ[tail % kRecCap]);
        g_recTail.store(tail, std::memory_order_release);
        if (rec && t >= recFlush) {
            fflush(rec);
            recFlush = t + 1.0;
        }
        // record = 0: close once the output thread has also seen it and the queue is empty
        if (rec && !c.record && t - lastRowT > 1.0) {
            fclose(rec);
            rec = NULL;
        }
    }
}

// Timing of the output loop: how late each tick wakes up and how long its work takes.
struct PerfStat {
    static const int NB = 401;  // 0.05 ms bins up to 20 ms, last bin = longer
    uint32_t hist[NB];
    uint64_t n;
    double lateSum, lateMax, busySum, busyMax, sendMax, otherMax;
    PerfStat() { reset(); }
    void reset() {
        memset(hist, 0, sizeof hist);
        n = 0;
        lateSum = lateMax = busySum = busyMax = sendMax = otherMax = 0;
    }
    // busyMs = whole tick, sendMs = its force update to the wheel (the rest is our own work, or the
    // thread being held off by others)
    void add(double lateMs, double busyMs, double sendMs) {
        hist[lateMs < (NB - 1) * 0.05 ? (int)(lateMs / 0.05) : NB - 1]++;  // (no int overflow after a long sleep)
        n++;
        lateSum += lateMs;
        lateMax = std::max(lateMax, lateMs);
        busySum += busyMs;
        busyMax = std::max(busyMax, busyMs);
        otherMax = std::max(otherMax, busyMs - sendMs);
    }
    double lateP99() const {
        uint64_t want = n - n / 100, acc = 0;
        for (int i = 0; i < NB; i++) {
            acc += hist[i];
            if (acc >= want) return (i + 1) * 0.05;
        }
        return NB * 0.05;
    }
};

static double ThreadCpuSeconds(HANDLE th) {
    FILETIME c, e, k, u;
    if (!GetThreadTimes(th, &c, &e, &k, &u)) return 0;
    ULARGE_INTEGER a, b;
    a.LowPart = k.dwLowDateTime; a.HighPart = k.dwHighDateTime;
    b.LowPart = u.dwLowDateTime; b.HighPart = u.dwHighDateTime;
    return (a.QuadPart + b.QuadPart) * 1e-7;
}

static DWORD WINAPI OutputThread(void*) {
    timeBeginPeriod(1);
    // MMCSS "Pro Audio" runs this thread in the real-time range next to the game's own audio threads.
    // At plain "highest" (10-11) the emulator's busy threads, boosted to 14-16 by Windows, could hold
    // it off for tens of ms (seen at a race start). It needs ~35 us every 2 ms, so others lose nothing.
    DWORD avTask = 0;
    HANDLE av = AvSetMmThreadCharacteristicsW(L"Pro Audio", &avTask);
    if (!av) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    Log(TR(L"输出线程优先级: %s", L"Output thread priority: %s"),
        av ? L"MMCSS Pro Audio" : TR(L"Highest（MMCSS 不可用）", L"Highest (MMCSS unavailable)"));
    HANDLE tm = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!tm) tm = CreateWaitableTimerW(NULL, FALSE, NULL);

    const int kUnset = 1 << 20;
    Cfg c = CfgGet();
    LONG cfgVer = g_cfgVer;
    LP2 lpMain;
    double prevMain = 0, roughAmp = 0, slipAmp = 0, gate = 0, phR = 0, phS = 0;
    double t = Now(), tPrev = t, next = t;
    int lastSent = kUnset;
    double lastSendT = 0;
    bool wasBypass = false;
    double nextRec = 0;

    // stats
    double statT0 = t, nextLog = t + 10;
    LONG64 in0 = g_inCount;
    long sends = 0, ticks = 0, clips = 0, errs = 0;
    double updSum = 0, updMax = 0, peakRaw = 0, peakOut = 0, lastRaw = 0, lastOut = 0;
    double sumRoad = 0, sumVib = 0, sumComp = 0, lastWheel = 0;

    // latency compensation state
    AngleHist hist;
    PhaseEst est;
    LearnGate learnGate;
    double kScale = 0;  // angle measure est.k is in (rad per axis unit), 0 = unknown
    if (LoadLatState(est, &kScale))
        Log(TR(L"延迟补偿: 沿用上次学到的值 延迟 %.0fms 刚度 %.2f/rad",
               L"Latency comp: using the values learned last time, lag %.0fms stiffness %.2f/rad"),
            est.lag * 1000.0, est.k);
    double nextLearn = t, nextSave = t + 30.0;
    LatComp latc;
    WheelRate wrate;
    ShiverDamp sdamp;
    GameForceGate gfg;
    SlewLimiter impactLim;
    ChatterFilter chat;
    double lastRawT = -1e9;
    long impactN = 0, gfOffN = 0, chatN = 0;
    double nextWheelTry = t, nextSolve = t + 0.5, joySum = 0;
    long joyN = 0, joyFail = 0;
    bool wheelWarned = false, wasManual = c.wheel_vid != 0;
    double lastDetT = 0, nextDetSolve = t + 1.0;
    JoyList joys;
    WheelDetect det;

    PerfStat perfWin, perfAll;
    // CPU of all plugin threads (this one, telemetry, worker)
    auto pluginCpu = [] {
        return ThreadCpuSeconds(GetCurrentThread()) + (g_thTel ? ThreadCpuSeconds(g_thTel) : 0.0) +
               (g_thWork ? ThreadCpuSeconds(g_thWork) : 0.0);
    };
    double cpu0 = pluginCpu(), cpuWin0 = cpu0, perfT0 = t, perfWinT0 = t;
    double tickSendMs = 0;  // force update time within the current tick
    bool prevActive = false;

    InterlockedExchange(&g_outRunning, 1);
    for (;;) {
        bool active = g_st->active != 0;
        double period = active ? 1.0 / c.out_hz : 0.02;
        next += period;
        double now = Now();
        double busyMs = (now - t) * 1000.0;  // work of the previous tick
        double sched = next;
        // more than a tick behind (a slow HID write): carry on from now instead of running the
        // missed ticks back to back
        if (now - next > period) next = now;
        double wait = next - now;
        if (wait > 0) {
            LARGE_INTEGER due;
            due.QuadPart = -(LONGLONG)(wait * 1e7);
            SetWaitableTimer(tm, &due, 0, NULL, NULL, FALSE);
            WaitForSingleObject(tm, 100);
        }
        t = Now();
        if (active && prevActive) {
            double lateMs = std::max(0.0, t - sched) * 1000.0;
            perfWin.add(lateMs, busyMs, tickSendMs);
            perfAll.add(lateMs, busyMs, tickSendMs);
        }
        prevActive = active;
        tickSendMs = 0;
        double dt = std::clamp(t - tPrev, 0.0, 0.02);
        tPrev = t;

        if (g_cfgVer != cfgVer) {  // the worker thread reloaded gt7ffb.ini
            cfgVer = g_cfgVer;
            c = CfgGet();
        }

        // ---- stats
        if (t - statT0 >= 1.0) {
            double el = t - statT0;
            LONG64 inC = g_inCount;
            g_st->inRate = (inC - in0) / el;
            g_st->outRate = sends / el;
            g_st->updMsAvg = sends ? updSum / sends : 0;
            g_st->updMsMax = updMax;
            g_st->rawLevel = lastRaw * 100;
            g_st->outLevel = lastOut * 100;
            g_st->peakRaw = peakRaw * 100;
            g_st->peakOut = peakOut * 100;
            g_st->clipPct = ticks ? 100.0 * clips / ticks : 0;
            g_st->kick = ticks ? sumRoad / ticks : 0;
            g_st->vib = ticks ? sumVib / ticks : 0;
            g_st->inCount = (uint64_t)inC;
            g_st->outCount += sends;
            g_st->errCount += errs;
            g_st->wheelOk = g_joy >= 0;
            g_st->wheelAuto = c.wheel_vid == 0;
            g_st->wheelDeg = lastWheel * 180.0 / M_PI;
            g_st->latValid = est.valid;
            g_st->latMs = (c.latency_ms > 0 ? c.latency_ms / 1000.0 : est.lag) * 1000.0;
            g_st->latK = est.k;
            g_st->latR2 = est.r2;
            g_st->latComp = ticks ? sumComp / ticks : 0;
            double cpuNow = pluginCpu();
            g_st->perfTicks = perfAll.n;
            g_st->perfLateAvgMs = perfAll.n ? perfAll.lateSum / perfAll.n : 0;
            g_st->perfLateP99Ms = perfAll.n ? perfAll.lateP99() : 0;
            g_st->perfLateMaxMs = perfAll.lateMax;
            g_st->perfBusyAvgMs = perfAll.n ? perfAll.busySum / perfAll.n : 0;
            g_st->perfBusyMaxMs = perfAll.busyMax;
            g_st->perfSendMaxMs = perfAll.sendMax;
            g_st->perfCpuPct = t > perfT0 ? 100.0 * (cpuNow - cpu0) / (t - perfT0) : 0;
            if (active && t >= nextLog && perfWin.n) {
                uint32_t drop = g_recDrop.exchange(0);
                Log(TR(L"性能: 循环 %.0fHz 唤醒迟到 平均 %.3f p99 %.2f 最长 %.2fms | 每拍 平均 %.3f 最长 %.2fms | "
                       L"其中 USB 发送最长 %.2fms 其他最长 %.2fms | 插件 CPU %.2f%%%s",
                       L"Perf: loop %.0fHz wake-up late avg %.3f p99 %.2f max %.2fms | per tick avg %.3f max %.2fms | "
                       L"of which USB send max %.2fms other max %.2fms | plugin CPU %.2f%%%s"),
                    perfWin.n / std::max(t - perfWinT0, 1e-3), perfWin.lateSum / perfWin.n, perfWin.lateP99(),
                    perfWin.lateMax, perfWin.busySum / perfWin.n, perfWin.busyMax, perfWin.sendMax, perfWin.otherMax,
                    100.0 * (cpuNow - cpuWin0) / std::max(t - perfWinT0, 1e-3),
                    drop ? TR(L" 记录丢行!", L" recording dropped rows!") : L"");
            }
            if (t >= nextLog) {
                perfWin.reset();
                perfWinT0 = t;
                cpuWin0 = cpuNow;
            }
            if (active && t >= nextLog) {
                nextLog = t + 10;
                Log(TR(L"输入 %.0fHz 输出 %.0fHz 更新 %.2f/%.2fms 峰值 原%.0f%% 出%.0f%% 限幅 %.1f%% 遥测 %c %.0fHz "
                       L"%.0fkm/h 路面 %.3f 震动 %.3f 错误 %ld%s",
                       L"In %.0fHz out %.0fHz update %.2f/%.2fms peak game %.0f%% out %.0f%% clipped %.1f%% telemetry %c %.0fHz "
                       L"%.0fkm/h road %.3f vibration %.3f errors %ld%s"),
                    g_st->inRate, g_st->outRate, g_st->updMsAvg, updMax, peakRaw * 100, peakOut * 100,
                    g_st->clipPct, g_st->telFormat ? (wchar_t)g_st->telFormat : L'-', g_st->telRate,
                    g_st->speedKmh, g_st->kick, g_st->vib, errs,
                    g_st->bypass ? TR(L" [原版模式]", L" [original FFB]") : L"");
                Log(TR(L"延迟补偿%s: 方向盘%s %.1f° 延迟 %.0fms 刚度 %.2f/rad R²=%.2f%s 平均补偿 %.3f 读盘 %.3fms | "
                       L"游戏无力(自动驾驶/回放) %.1fs 撞击限速生效 %.2fs 打滑抖动抑制 %.1fs",
                       L"Latency comp%s: wheel %s %.1f° lag %.0fms stiffness %.2f/rad R²=%.2f%s avg comp %.3f wheel read %.3fms | "
                       L"no game force (autopilot/replay) %.1fs impact limiter %.2fs slide-chatter suppression %.1fs"),
                    g_st->latOff ? TR(L"(已关)", L" (off)") : L"", g_joy >= 0 ? TR(L"正常", L"ok") : TR(L"未找到", L"not found"),
                    g_st->wheelDeg, g_st->latMs, est.k, est.r2, est.valid ? L"" : TR(L"(还在学习)", L" (still learning)"),
                    g_st->latComp,
                    joyN ? joySum / joyN * 1000.0 : 0.0, gfOffN / std::max(c.out_hz, 1.0),
                    impactN / std::max(c.out_hz, 1.0), chatN / std::max(c.out_hz, 1.0));
                gfOffN = impactN = chatN = 0;
            }
            in0 = inC;
            sends = ticks = clips = errs = 0;
            updSum = updMax = peakRaw = peakOut = sumRoad = sumVib = sumComp = 0;
            joySum = 0;
            joyN = 0;
            statT0 = t;
        }

        if (!active) continue;
        bool bypass = g_st->bypass != 0;
        if (bypass) {
            wasBypass = true;
        } else if (wasBypass) {
            wasBypass = false;
            lastSent = kUnset;
        }

        // ---- telemetry snapshot (used by both layers)
        TelSnap ts;
        AcquireSRWLockShared(&g_telLock);
        ts = g_tel;
        ReleaseSRWLockShared(&g_telLock);
        double telAge = t - ts.t;
        bool telOk = c.telemetry && ts.valid && telAge < 0.25;

        // ---- physical wheel angle
        double wheel = 0, wheelRight = 0;
        bool wheelOk = false;
        bool manual = c.wheel_vid != 0;
        if (manual != wasManual) {  // switched in gt7ffb.ini
            wasManual = manual;
            g_joy = -1;
            wheelWarned = false;
            det.reset();
            nextWheelTry = t;
        }
        if (g_joy < 0) {
            // joystick enumeration runs on the worker thread; its result arrives a few ticks later
            bool found;
            if (manual) {
                JoySel sel;
                if (WheelJobTake(kJobManual, &found, &sel, NULL)) {
                    if (found) {
                        JoyApply(sel);
                    } else if (!wheelWarned) {
                        wheelWarned = true;
                        Log(TR(L"没找到方向盘 %04x:%04x，延迟补偿不可用（wheel_vid = 0 可改为自动识别）",
                               L"Wheel %04x:%04x not found, latency compensation unavailable (wheel_vid = 0 finds the wheel automatically)"),
                            c.wheel_vid, c.wheel_pid);
                    }
                }
                if (g_joy < 0 && t >= nextWheelTry && WheelJobIdle()) {
                    nextWheelTry = t + 5.0;
                    WheelJobPost(kJobManual, c);
                }
            } else {
                WheelJobTake(kJobList, &found, NULL, &joys);
                if (t >= nextWheelTry && WheelJobIdle()) {
                    nextWheelTry = t + 5.0;
                    WheelJobPost(kJobList, c);
                }
                // sample every axis together with the game's own steering angle (packet B / ~ only).
                // WinMM serialises joystick calls: joyGetPosEx here would wait for the worker's
                // enumeration (40-260 ms every 5 s until the wheel is found), so skip while it runs.
                if (WheelJobIdle() && telOk && ts.fmt != 'A' && ts.speed > 3.0 && ts.t != lastDetT) {
                    lastDetT = ts.t;
                    for (int j = 0; j < joys.n; j++) {
                        JOYINFOEX ji;
                        if (!JoyPoll(joys.id[j], &ji)) continue;
                        for (int ax = 0; ax < 6; ax++) {
                            double nv;
                            if (AxisPresent(joys.caps[j], ax) && AxisNorm(joys.caps[j], ji, ax, &nv))
                                det.add((int)joys.id[j], ax, nv, ts.steer);
                        }
                    }
                }
                if (t >= nextDetSolve) {
                    nextDetSolve = t + 1.0;
                    WheelDetect::Result r = det.best();
                    if (r.ok) {
                        for (int j = 0; j < joys.n; j++) {
                            if ((int)joys.id[j] != r.joy) continue;
                            g_joy = r.joy;
                            g_joyCaps = joys.caps[j];
                            g_joyAxis = r.axis;
                            g_joyScale = r.scale;
                            g_joyOffset = r.offset;
                            g_joyRightSign = 1;
                            Log(TR(L"自动识别方向盘: WinMM 手柄 %d (%04x:%04x) 轴 %c，游戏转向角 %.0f°/满量程，相关 %.3f",
                                   L"Wheel found: WinMM joystick %d (%04x:%04x) axis %c, game steering %.0f° per full scale, correlation %.3f"),
                                r.joy, g_joyCaps.wMid, g_joyCaps.wPid, kAxisName[r.axis], fabs(r.scale) * 180.0 / M_PI,
                                r.r);
                        }
                    }
                }
            }
        }
        if (g_joy >= 0 && g_joyScale != kScale) {  // wheel (re)found: is the learned k in this measure?
            if (kScale != 0 && est.valid && fabs(g_joyScale / kScale - 1.0) > 1e-3) {
                est.rescale(kScale / g_joyScale);
                Log(TR(L"延迟补偿: 方向盘角度的换算和上次不同（手动/自动识别切换过？），学到的刚度换算为 %.2f/rad",
                       L"Latency comp: the wheel angle scale differs from last time (switched between manual and auto?), "
                       L"learned stiffness converted to %.2f/rad"),
                    est.k);
            }
            kScale = g_joyScale;
        }
        if (g_joy >= 0) {
            double j0 = Now();
            wheelOk = WheelRead(&wheel, &wheelRight);
            joySum += Now() - j0;
            joyN++;
            if (wheelOk) {
                hist.push(t, wheel);
                joyFail = 0;
            } else if (++joyFail > 500) {
                g_joy = -1;
                joyFail = 0;
                det.reset();
                Log(TR(L"方向盘角度读取失败，重新识别", L"Reading the wheel angle failed, finding the wheel again"));
            }
        }

        // ---- layer 1: rebuild the game's force
        double raw, recon, rawT, ringPeriod;
        AcquireSRWLockShared(&g_ringLock);
        recon = g_ring.eval(t, c.interp);
        raw = g_ring.latest();
        rawT = g_ring.latestT();
        ringPeriod = g_ring.period;
        ReleaseSRWLockShared(&g_ringLock);

        double xg = lpMain.step(recon, c.smooth_hz, dt);
        // no force from the game (it is driving the car itself) -> nothing to compensate or learn
        double gfGate = gfg.step(t, raw, dt);
        if (!gfg.on && telOk && ts.speed > 3.0) gfOffN++;

        // learn, near centre, how far the force (after our own smoothing) trails the wheel (100 Hz),
        // only while the car is settled (see LearnGate)
        double wRate = wheelOk ? (wheel - hist.at(t - 0.02)) / 0.02 : 0.0;
        bool settledOk = learnGate.ok(t, chat.s > 0.1 || (telOk && ts.slipAmt > 0), wRate);
        if (t >= nextLearn) {
            nextLearn = t + 0.01;
            if (wheelOk && telOk && gfg.on && !bypass && ts.speed * 3.6 > 50.0 && fabs(wheel) < 0.07 && settledOk)
                est.add(wheel, wRate, xg);
        }

        // slide chatter: GT7's force jumps back and forth when the front tyres are far past their grip
        if (rawT != lastRawT) {
            lastRawT = rawT;
            chat.update(raw, t);
        }
        double xc = xg;
        if (c.chatter_cap > 0) {
            // kerbs, grass, gravel and rough tarmac keep the game's own rumble unless the car is in a big slide
            double w = telOk ? ChatterWeight(ts.rough, c.kerb_ref, wheelOk ? fabs(wheel) : -1.0) : 1.0;
            xc = chat.step(xg, t, c.chatter_cap, c.chatter_hz, w, dt);
            if (chat.s > 0.3) chatN++;
        } else {
            chat.s = 0;
            chat.init = false;
        }

        // impact limiter: crashes arrive as 50-70 % steps of the game's force within one frame
        double x = impactLim.step(xc, c.impact_slew, dt);
        if (fabs(x - xc) > 0.02) impactN++;
        if (t >= nextSolve) {
            nextSolve = t + 0.5;
            est.solve();
            if (est.valid && t >= nextSave) {
                nextSave = t + 30.0;
                SaveLatStateLater(est, kScale);
            }
        }

        // latency compensation: force change the game will produce for the steering done during
        // the delay the wheel feels
        // the game force will change by k*(angle change during its lag) ~= k*lag*wheelSpeed; using the
        // wheel speed keeps this a damper at every frequency (see WheelRate in latcomp.h)
        if (!wheelOk) wrate.init = false;
        // the plugin-to-motor path takes ~10 ms: keep the speed term smooth so it never turns into
        // negative damping around 15-20 Hz (a hands-off buzz, worse with low base inertia)
        double wv = wheelOk ? wrate.step(wheel, dt, c.latcomp_hz) : 0.0;
        double dmp = sdamp.step(wv, c.shiver_damp, dt);
        double u = 0;
        if (wheelOk && !g_st->latOff) {
            double lead = 0;
            if (c.latcomp > 0 && est.valid) {
                double W = c.latency_ms > 0 ? c.latency_ms / 1000.0 : est.lag;
                lead = c.latcomp * est.k * W * wv;
            }
            double wAng = std::clamp((0.45 - fabs(wheel)) / 0.30, 0.0, 1.0);
            double wSpd = telOk ? std::clamp((ts.speed * 3.6 - 20.0) / 20.0, 0.0, 1.0) : 0.0;
            u = (lead + dmp) * wAng * wSpd;
        }
        double comp = latc.step(u, c.latcomp_max, gfGate, dt);
        x += comp;
        double ax = fabs(x);
        double y = c.gamma != 1.0 ? pow(ax, c.gamma) : ax;
        if (c.min_force > 0) y += c.min_force * std::min(1.0, ax / 0.02);
        y = copysign(y, x) * c.gain;
        if (c.slew > 0) {
            double m = c.slew * dt;
            y = prevMain + std::clamp(y - prevMain, -m, m);
        }
        prevMain = y;

        // ---- layer 2: telemetry effects
        double kick;
        AcquireSRWLockShared(&g_kickLock);
        kick = g_kick.eval(t, c.interp);
        ReleaseSRWLockShared(&g_kickLock);
        gate = Ema(gate, telOk ? 1.0 : 0.0, dt, 0.03);
        double roughT = telOk ? c.kerb * std::min(ts.roughFast / c.kerb_ref, 1.5) : 0.0;
        double slipT = telOk ? c.slip * ts.slipAmt : 0.0;
        roughAmp = Ema(roughAmp, roughT, dt, 0.01);
        slipAmp = Ema(slipAmp, slipT, dt, 0.02);
        // like a surface's vibration in Assetto Corsa: one cycle every 0.6 m travelled (AC's grass)
        double fR = std::clamp(ts.speed / 0.6, c.vib_min_hz, c.vib_max_hz);
        phR = fmod(phR + 2.0 * M_PI * fR * dt, 2.0 * M_PI);
        phS = fmod(phS + 2.0 * M_PI * c.slip_hz * dt, 2.0 * M_PI);
        double vib = roughAmp * sin(phR) + slipAmp * sin(phS);
        double road = std::clamp(kick * c.road, -0.15, 0.15);
        double eff = gate * (road + vib);

        double total = y + eff;
        ticks++;
        if (fabs(total) > 1.0) clips++;
        double out = std::clamp(SoftClip(total, c.softclip), -1.0, 1.0);
        int level = (int)lrint(out * 32767.0);
        lastRaw = raw;
        lastOut = out;
        peakRaw = std::max(peakRaw, fabs(raw));
        peakOut = std::max(peakOut, fabs(out));
        sumRoad += fabs(gate * road);
        sumVib += fabs(gate * vib);
        sumComp += fabs(comp);
        lastWheel = wheel;

        // ---- send
        if (!bypass && (abs(level - lastSent) >= 3 || t - lastSendT > 0.05)) {
            EnterCriticalSection(&g_sdlCs);
            AcquireSRWLockShared(&g_effLock);
            int id = g_id;
            void* h = g_h;
            SdlEffect e = g_eff;
            ReleaseSRWLockShared(&g_effLock);
            if (id >= 0 && h) {
                e.constant.level = (int16_t)level;
                double t0 = Now();
                int r = g_oUpdate(h, id, &e);
                double ms = (Now() - t0) * 1000.0;
                updSum += ms;
                updMax = std::max(updMax, ms);
                perfWin.sendMax = std::max(perfWin.sendMax, ms);
                perfAll.sendMax = std::max(perfAll.sendMax, ms);
                tickSendMs += ms;
                sends++;
                if (r < 0) {
                    errs++;
                    AcquireSRWLockExclusive(&g_effLock);
                    g_fail = 1;
                    ReleaseSRWLockExclusive(&g_effLock);
                    lastSent = kUnset;
                } else {
                    lastSent = level;
                    lastSendT = t;
                }
            }
            LeaveCriticalSection(&g_sdlCs);
        }

        // ---- recording (100 Hz, written by the worker thread)
        if (c.record && t >= nextRec) {
            nextRec = t + 0.01;
            RecRow r;
            r.t = t;
            r.raw = raw;
            r.recon = recon;
            r.main = y;
            r.road = gate * road;
            r.vib = gate * vib;
            r.total = total;
            r.level = level;
            r.bypass = bypass ? 1 : 0;
            r.telAge = std::min(telAge, 99.0);
            r.speed = ts.speed;
            r.flags = ts.flags;
            r.svFL = ts.svFL;
            r.svFR = ts.svFR;
            r.kickHp = ts.kickHp;
            r.rough = ts.rough;
            r.slipF = ts.slipF;
            r.slipAmt = ts.slipAmt;
            r.brake = ts.brake;
            r.throttle = ts.throttle;
            r.steer = ts.steer;
            r.wheel = wheelOk ? wheel : NAN;
            r.comp = comp;
            r.lagMs = est.lag * 1000.0;
            r.k = est.k;
            r.r2 = est.r2;
            r.latOn = g_st->latOff ? 0 : 1;
            r.chat = chat.s;
            RecPush(r);
        }
    }
}

// ------------------------------------------------------------------ init
static DWORD WINAPI InitThread(void*) {
    HMODULE pin;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&InitThread,
                       &pin);
    GetModuleFileNameW(g_self, g_dir, MAX_PATH);
    wchar_t* sl = wcsrchr(g_dir, L'\\');
    if (sl) *sl = 0;
    wchar_t logs[MAX_PATH], logPath[MAX_PATH];
    swprintf_s(logs, L"%s\\logs", g_dir);
    CreateDirectoryW(logs, NULL);
    swprintf_s(logPath, L"%s\\gt7ffb.log", logs);
    g_log = _wfsopen(logPath, L"ab", _SH_DENYNO);
    DWORD envLen = GetEnvironmentVariableW(L"GT7FFB_CONFIG", g_cfgPath, MAX_PATH);
    if (!envLen || envLen >= MAX_PATH) swprintf_s(g_cfgPath, L"%s\\gt7ffb.ini", g_dir);

    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(Gt7FfbStatus),
                                    GT7FFB_SHM_NAME);
    if (map) {
        Gt7FfbStatus* st = (Gt7FfbStatus*)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Gt7FfbStatus));
        if (st) {
            memset(st, 0, sizeof *st);
            st->version = GT7FFB_VERSION;
            st->pid = GetCurrentProcessId();
            MemoryBarrier();
            st->magic = GT7FFB_MAGIC;
            g_st = st;
        }
    }
    g_english = LanguageIsEnglish(ReadLanguageSetting(g_cfgPath));  // LoadCfg sets it again
    Log(TR(L"==== gt7ffb 已加载 (进程 %u)", L"==== gt7ffb loaded (process %u)"), GetCurrentProcessId());
    LoadCfg();
    g_workEv = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_thWork = CreateThread(NULL, 0, WorkerThread, NULL, 0, NULL);
    if (g_thWork) {
        EnterCriticalSection(&g_logCs);
        g_workerRunning = 1;  // from now on Log() only queues lines
        LeaveCriticalSection(&g_logCs);
    }

    uint8_t* base = NULL;
    for (int i = 0; i < 240 && !base; i++) {
        base = FindPad();
        if (!base) Sleep(500);
    }
    if (!base) {
        SetMsg(TR(L"没找到 libScePad.prx，未挂钩", L"libScePad.prx not found, nothing hooked"));
        return 0;
    }
    PadHaptics pad;
    const char* why = "";
    if (!PadFindHaptics(base, Readable, ExecutableMemory, &pad, &why)) {
        SetMsg(TR(L"libScePad.prx 里没找到 SDL 力反馈函数（%hs），未挂钩",
                  L"SDL force-feedback functions not found in libScePad.prx (%hs), nothing hooked"),
               why);
        return 0;
    }
    Log(TR(L"SDL 跳转表 %d 项，力反馈函数在 %d-%d 项，游戏代码调用 新建 %d 处 更新 %d 处",
           L"SDL jump table: %d slots, haptic functions in slots %d-%d, called by the pad code: new effect %d times, update %d times"),
        pad.tableSlots, kSdlSlotHapticNew, kSdlSlotHapticNew + kHapticFuncs - 1, pad.calls[0], pad.calls[1]);
    for (HookDef& h : g_hooks) h.entry = pad.slot[h.func];
    ApplyHooks();
    InterlockedExchange(&g_st->hooked, 1);
    SetMsg(TR(L"已挂钩 libScePad.prx @ %p", L"Hooked libScePad.prx @ %p"), base);

    if (CfgGet().telemetry) g_thTel = CreateThread(NULL, 0, TelemetryThread, NULL, 0, NULL);
    g_thOut = CreateThread(NULL, 0, OutputThread, NULL, 0, NULL);
    // SDL may (re)initialise its jump table later; keep our entries in place.
    for (;;) {
        Sleep(500);
        int n = ApplyHooks();
        if (n) Log(TR(L"SDL 跳转表被重写，已重新挂钩 %d 项", L"SDL rewrote its jump table, re-hooked %d entries"), n);
    }
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = h;
        DisableThreadLibraryCalls(h);
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        g_qpf = (double)f.QuadPart;
        InitializeCriticalSection(&g_sdlCs);
        InitializeCriticalSection(&g_logCs);
        HANDLE th = CreateThread(NULL, 0, InitThread, NULL, 0, NULL);
        if (th) CloseHandle(th);
    }
    return TRUE;
}
