// SPDX-License-Identifier: GPL-2.0-only
// Shared definitions for gt7ffb.dll (runs inside GT7.exe) and gt7ffb.exe (injector / status).
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define GT7FFB_SHM_NAME L"Local\\GT7FFB_Status_v5"
#define GT7FFB_MAGIC    0x37465447u
#define GT7FFB_VERSION  5u

// Live status, written by the DLL, read (and the flags set) by gt7ffb.exe.
struct Gt7FfbStatus {
    uint32_t magic;
    uint32_t version;
    uint32_t pid;
    volatile LONG hooked;     // 1 = hooks installed
    volatile LONG bypass;     // 1 = pass the emulator's own FFB through (A/B test)
    volatile LONG reload;     // 1 = reload gt7ffb.ini now
    volatile LONG active;     // 1 = the game's constant-force effect has been captured
    volatile LONG telFormat;  // 0, 'A', 'B' or '~' (GT7 telemetry packet type)
    double inRate, outRate, updMsAvg, updMsMax;
    double rawLevel, outLevel, peakRaw, peakOut, clipPct;
    double telRate, speedKmh, slipFront, rough, kick, vib;
    uint64_t inCount, outCount, telCount, errCount;
    wchar_t msg[200];
    // latency compensation
    volatile LONG latOff;     // 1 = compensation switched off (L key)
    volatile LONG wheelOk;    // 1 = physical wheel angle is being read
    volatile LONG latValid;   // 1 = delay/stiffness estimate is usable
    double latMs, latK, latR2, latComp, wheelDeg;
    volatile LONG wheelAuto;  // 1 = wheel axis is being found automatically
    // output loop timing, cumulative since load (the log has 10 s windows)
    uint64_t perfTicks;
    double perfLateAvgMs, perfLateP99Ms, perfLateMaxMs;  // how late the 500 Hz loop wakes up
    double perfBusyAvgMs, perfBusyMaxMs;                 // work per tick
    double perfSendMaxMs;                                // longest single force update to the wheel
    double perfCpuPct;                                   // all plugin threads' CPU, % of one core
};

// ---- SDL2 haptic ABI, as statically linked into libScePad.prx ----
#pragma pack(push, 8)
struct SdlDirection { uint8_t type; int32_t dir[3]; };
struct SdlConstant {
    uint16_t type;
    SdlDirection direction;
    uint32_t length;
    uint16_t delay, button, interval;
    int16_t  level;
    uint16_t attack_length, attack_level, fade_length, fade_level;
};
union SdlEffect { uint16_t type; SdlConstant constant; uint8_t raw[0x48]; };
#pragma pack(pop)
static_assert(offsetof(SdlConstant, level) == 0x1E, "SDL_HapticConstant.level offset");
static_assert(sizeof(SdlEffect) == 0x48, "SDL_HapticEffect size");
#define SDL_HAPTIC_CONSTANT_T 1

typedef int  (*PFN_HapticNewEffect)(void* h, SdlEffect* e);
typedef int  (*PFN_HapticUpdateEffect)(void* h, int id, SdlEffect* e);
typedef int  (*PFN_HapticRunEffect)(void* h, int id, uint32_t iterations);
typedef int  (*PFN_HapticStopEffect)(void* h, int id);
typedef void (*PFN_HapticDestroyEffect)(void* h, int id);

// Where these functions are inside libScePad.prx is found at run time: see padscan.h.
