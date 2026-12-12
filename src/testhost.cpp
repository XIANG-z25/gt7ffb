// SPDX-License-Identifier: GPL-2.0-only
// testhost.exe - offline test for gt7ffb.dll without the game.
// Maps the real libScePad.prx (imports unresolved), puts fake SDL haptic functions into its
// jump table, loads gt7ffb.dll (or waits to be injected), then plays the emulator's role:
// 60 Hz constant-force updates through the real thunks, plus a fake GT7 telemetry server.
//   testhost.exe [--wait-inject] [--prx path] [--seconds N] [--burn N] [--stall] [--touch ini]
//   testhost.exe --scan path   only look for the SDL haptic functions in a libScePad.prx (mapped as
//                              a non-executable image: nothing in it runs), print them and exit
//   --burn N   N busy threads at normal priority (a loaded CPU, like the emulator)
//   --stall    the fake HID write sometimes blocks (4 ms every 0.5 s, 60 ms every 5 s)
//   --hid-us N how long one fake HID write takes (default 800; a Simucube 3 in GT7 measures ~25)
//   --touch    rewrites the given ini every 4 s (config hot reload while driving)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <math.h>
#include <algorithm>
#include <vector>
#include "common.h"
#include "gt7tel.h"
#include "padscan.h"
#pragma comment(lib, "ws2_32.lib")

static bool ReadableMem(const void* p, size_t len) {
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

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static double g_qpf;
static double Now() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / g_qpf;
}

struct Rec { double t; int level; };
static std::vector<Rec> g_out;
static CRITICAL_SECTION g_cs;
static volatile LONG g_newCalls, g_otherCalls;
static volatile double g_simT0;
static volatile bool g_stop;
static bool g_stall;
static double g_hidS = 0.0008;  // time one fake HID write takes
static volatile LONG g_updCalls;

static int FakeNew(void*, SdlEffect*) { InterlockedIncrement(&g_newCalls); return 0; }
static int FakeUpdate(void*, int, SdlEffect* e) {
    double t0 = Now();
    while (Now() - t0 < g_hidS) {}  // a HID write takes about this long
    LONG k = InterlockedIncrement(&g_updCalls);
    if (g_stall) {  // calls come at ~500 Hz: every 250th blocks 4 ms, every 2500th 60 ms
        if (k % 2500 == 0) Sleep(60);
        else if (k % 250 == 0) { double s0 = Now(); while (Now() - s0 < 0.004) {} }
    }
    EnterCriticalSection(&g_cs);
    g_out.push_back({Now(), e->constant.level});
    LeaveCriticalSection(&g_cs);
    return 0;
}
static int FakeRun(void*, int, uint32_t) { InterlockedIncrement(&g_otherCalls); return 0; }
static int FakeStop(void*, int) { InterlockedIncrement(&g_otherCalls); return 0; }
static void FakeDestroy(void*, int) { InterlockedIncrement(&g_otherCalls); }

// Synthetic car: 108 km/h, a bump under the front-left wheel at 1.5 s, a rumble strip
// 2.5-3.3 s, front lock-up 4.0-4.6 s.
static void BuildPacket(uint8_t* p, int size, int id, double tt) {
    memset(p, 0, size);
    uint32_t magic = 0x47375330u;
    memcpy(p, &magic, 4);
    float speed = 30.0f, rad = 0.33f;
    float rps[4], susp[4];
    for (int i = 0; i < 4; i++) { rps[i] = -speed / rad; susp[i] = 0.10f; }
    uint8_t brake = 0;
    if (tt > 1.5 && tt < 1.55) susp[0] += 0.02f * (float)sin(M_PI * (tt - 1.5) / 0.05);
    if (tt > 2.5 && tt < 3.3) {
        susp[0] += 0.006f * (float)sin(2 * M_PI * 22 * tt);
        susp[1] += 0.006f * (float)sin(2 * M_PI * 22 * tt + 0.8);
    }
    if (tt > 4.0 && tt < 4.6) { rps[0] *= 0.5f; rps[1] *= 0.55f; brake = 255; }
    uint16_t flags = gt7::FLAG_ON_TRACK;
    memcpy(p + gt7::OFF_SPEED, &speed, 4);
    memcpy(p + gt7::OFF_PKTID, &id, 4);
    memcpy(p + gt7::OFF_FLAGS, &flags, 2);
    p[gt7::OFF_BRAKE] = brake;
    for (int i = 0; i < 4; i++) {
        memcpy(p + gt7::OFF_WHEELRPS + 4 * i, &rps[i], 4);
        memcpy(p + gt7::OFF_TYRERAD + 4 * i, &rad, 4);
        memcpy(p + gt7::OFF_SUSP + 4 * i, &susp[i], 4);
    }
}

static DWORD WINAPI TelServer(void*) {
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(33739);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (bind(s, (sockaddr*)&a, sizeof a)) { printf("fake telemetry: bind 33739 failed\n"); return 1; }
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    sockaddr_in peer = {};
    bool have = false;
    char hb = 'A';
    int id = 1, heartbeats = 0;
    double next = Now();
    uint8_t pkt[0x200];
    while (!g_stop) {
        char b[64];
        sockaddr_in f;
        int fl = sizeof f;
        int n = recvfrom(s, b, sizeof b, 0, (sockaddr*)&f, &fl);
        if (n > 0) {
            peer = f;
            peer.sin_port = htons(33740);
            have = true;
            hb = b[0];
            if (++heartbeats == 1) printf("fake telemetry: first heartbeat '%c'\n", hb);
        }
        double t = Now();
        if (t < next) { Sleep(1); continue; }
        next += 1.0 / 60.0;
        if (!have) continue;
        int size = gt7::SizeFor(hb);
        BuildPacket(pkt, size, id, fmod(t - g_simT0, 6.0));
        gt7_encrypt(pkt, size, 0x9E3779B9u * (uint32_t)id, gt7::XorFor(hb));
        sendto(s, (const char*)pkt, size, 0, (sockaddr*)&peer, sizeof peer);
        id++;
    }
    return 0;
}

static bool SelfTestSalsa() {
    // eSTREAM Salsa20/20 set 1 vector 0: 256-bit key 80 00..00, IV 0.
    uint8_t key[32] = {0x80}, iv[8] = {0}, buf[64] = {0};
    s20::xor_stream(buf, 64, key, iv);
    static const uint8_t want[16] = {0xE3, 0xBE, 0x8F, 0xDD, 0x8B, 0xEC, 0xA2, 0xE3,
                                     0xEA, 0x8E, 0xF9, 0x47, 0x5B, 0x29, 0xA6, 0xE7};
    return memcmp(buf, want, 16) == 0;
}

int wmain(int argc, wchar_t** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_qpf = (double)f.QuadPart;
    InitializeCriticalSection(&g_cs);
    bool waitInject = false, scanOnly = false;
    double seconds = 6.0;
    int burn = 0;
    const wchar_t* touch = NULL;
    // default: <emulator>\libs\libScePad.prx with this exe in <emulator>\gt7ffb\build
    wchar_t defPrx[MAX_PATH];
    GetModuleFileNameW(NULL, defPrx, MAX_PATH);
    if (wchar_t* sl = wcsrchr(defPrx, L'\\')) sl[1] = 0;
    wcscat_s(defPrx, L"..\\..\\libs\\libScePad.prx");
    const wchar_t* prx = defPrx;
    for (int i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--wait-inject")) waitInject = true;
        else if (!wcscmp(argv[i], L"--prx") && i + 1 < argc) prx = argv[++i];
        else if (!wcscmp(argv[i], L"--seconds") && i + 1 < argc) seconds = _wtof(argv[++i]);
        else if (!wcscmp(argv[i], L"--burn") && i + 1 < argc) burn = _wtoi(argv[++i]);
        else if (!wcscmp(argv[i], L"--stall")) g_stall = true;
        else if (!wcscmp(argv[i], L"--hid-us") && i + 1 < argc) g_hidS = _wtof(argv[++i]) * 1e-6;
        else if (!wcscmp(argv[i], L"--touch") && i + 1 < argc) touch = argv[++i];
        else if (!wcscmp(argv[i], L"--scan") && i + 1 < argc) { scanOnly = true; prx = argv[++i]; }
    }
    printf("salsa20 test vector: %s\n", SelfTestSalsa() ? "OK" : "MISMATCH");

    if (scanOnly) {
        // Map as a non-executable image (nothing in the file runs) and only look for the functions.
        HMODULE r = LoadLibraryExW(prx, NULL, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
        if (!r) { printf("cannot map %ls (%lu)\n", prx, GetLastError()); return 1; }
        const uint8_t* img = (const uint8_t*)((uintptr_t)r & ~(uintptr_t)3);
        PadHaptics ph;
        const char* why = "";
        bool ok = PadFindHaptics(img, ReadableMem, [](uintptr_t) { return false; }, &ph, &why, true);
        printf("export name: %s\n", PadExportName(img, ReadableMem));
        printf("SDL jump table: %d slots\n", ph.tableSlots);
        static const char* const nm[kHapticFuncs] = {"New", "Update", "Run", "Stop", "Destroy"};
        for (int i = 0; i < kHapticFuncs && ph.slot[0]; i++)
            printf("  %-8s slot RVA 0x%llx thunk RVA 0x%llx calls %d\n", nm[i],
                   (unsigned long long)((const uint8_t*)ph.slot[i] - img),
                   ph.thunk[i] ? (unsigned long long)(ph.thunk[i] - img) : 0ull, ph.calls[i]);
        printf("SCAN %s %s\n", ok ? "OK" : "FAIL", why);
        return ok ? 0 : 1;
    }

    HMODULE m = LoadLibraryExW(prx, NULL, DONT_RESOLVE_DLL_REFERENCES);
    if (!m) { printf("cannot map libScePad.prx (%lu)\n", GetLastError()); return 1; }
    uint8_t* base = (uint8_t*)m;
    PadHaptics ph;
    const char* why = "";
    if (!PadFindHaptics(base, ReadableMem, [](uintptr_t) { return false; }, &ph, &why) || !ph.thunk[0] ||
        !ph.thunk[1] || !ph.thunk[2]) {
        printf("SDL haptic functions not found: %s\n", why);
        return 1;
    }
    printf("libScePad.prx mapped at %p, SDL jump table %d slots, calls new %d update %d\n", base, ph.tableSlots,
           ph.calls[0], ph.calls[1]);
    void* fakes[5] = {(void*)FakeNew, (void*)FakeUpdate, (void*)FakeRun, (void*)FakeStop, (void*)FakeDestroy};
    void** entries[5];
    for (int i = 0; i < 5; i++) {
        entries[i] = ph.slot[i];
        DWORD old;
        VirtualProtect(entries[i], sizeof(void*), PAGE_READWRITE, &old);
        *entries[i] = fakes[i];
    }
    printf("jump table entries: update at RVA 0x%llx\n", (unsigned long long)((uint8_t*)entries[1] - base));

    g_simT0 = Now();
    CreateThread(NULL, 0, TelServer, NULL, 0, NULL);
    if (!waitInject) {
        wchar_t dll[MAX_PATH];
        GetModuleFileNameW(NULL, dll, MAX_PATH);
        wchar_t* sl = wcsrchr(dll, L'\\');
        *sl = 0;
        sl = wcsrchr(dll, L'\\');
        wcscpy_s(sl + 1, MAX_PATH - (sl + 1 - dll), L"gt7ffb.dll");
        if (!LoadLibraryW(dll)) { printf("LoadLibrary gt7ffb.dll failed (%lu)\n", GetLastError()); return 1; }
    } else {
        printf("waiting for injection...\n");
    }
    double w0 = Now();
    while (*(void* volatile*)entries[1] == fakes[1]) {
        if (Now() - w0 > 60) { printf("not hooked after 60 s\n"); return 1; }
        Sleep(20);
    }
    printf("hooked after %.2f s\n", Now() - w0);
    Sleep(1500);  // let the telemetry thread find the fake server

    auto pNew = (PFN_HapticNewEffect)ph.thunk[0];
    auto pUpd = (PFN_HapticUpdateEffect)ph.thunk[1];
    auto pRun = (PFN_HapticRunEffect)ph.thunk[2];
    SdlEffect eff;
    memset(&eff, 0, sizeof eff);
    eff.constant.type = SDL_HAPTIC_CONSTANT_T;
    eff.constant.direction.type = 1;
    eff.constant.direction.dir[0] = 1;
    eff.constant.length = 0xFFFFFFFFu;
    void* fakeHaptic = (void*)0x1234;
    int id = pNew(fakeHaptic, &eff);
    pRun(fakeHaptic, id, 1);

    std::vector<Rec> in;
    int last = 1 << 20;
    g_simT0 = Now();
    double next = g_simT0;
    unsigned seed = 1;
    for (int b = 0; b < burn; b++)
        CreateThread(NULL, 0, [](void*) -> DWORD { volatile double x = 1; for (;;) x = x * 1.0000001 + 1e-9; }, NULL, 0, NULL);
    double nextTouch = g_simT0 + 4.0;
    while (Now() - g_simT0 < seconds) {
        double tt = fmod(Now() - g_simT0, 6.0);
        if (touch && Now() >= nextTouch) {
            nextTouch += 4.0;
            FILE* tf = NULL;
            if (!_wfopen_s(&tf, touch, L"ab") && tf) { fputs("# touch\n", tf); fclose(tf); }
        }
        double force = 0.25 * sin(2 * M_PI * 0.5 * tt) + 0.04 * sin(2 * M_PI * 6 * tt) + (tt > 3.5 && tt < 3.7 ? 0.25 : 0.0);
        int lvl = (int)lrint(force * 32767);
        if (abs(lvl - last) > 96) {
            eff.constant.level = (int16_t)lvl;
            int r = pUpd(fakeHaptic, id, &eff);
            if (r != 0) printf("update returned %d\n", r);
            in.push_back({Now(), lvl});
            last = lvl;
        }
        seed = seed * 1103515245u + 12345u;
        next += 1.0 / 60.0 + ((int)((seed >> 16) % 2000) - 1000) * 1e-6;  // +-1 ms jitter
        while (Now() < next) Sleep(1);
    }
    g_stop = true;
    Sleep(200);

    EnterCriticalSection(&g_cs);
    std::vector<Rec> out = g_out;
    LeaveCriticalSection(&g_cs);
    FILE* csv = NULL;
    wchar_t csvPath[MAX_PATH];
    GetModuleFileNameW(NULL, csvPath, MAX_PATH);
    wcscpy_s(wcsrchr(csvPath, L'\\') + 1, 32, L"test_out.csv");
    _wfopen_s(&csv, csvPath, L"wb");
    if (csv) {
        fprintf(csv, "kind,t,level\n");
        for (const Rec& r : in) fprintf(csv, "in,%.5f,%d\n", r.t - g_simT0, r.level);
        for (const Rec& r : out) fprintf(csv, "out,%.5f,%d\n", r.t - g_simT0, r.level);
        fclose(csv);
    }

    auto window = [&](const std::vector<Rec>& v, double a, double b, double& rate, int& maxStep) {
        int n = 0;
        maxStep = 0;
        for (size_t i = 1; i < v.size(); i++) {
            double t = v[i].t - g_simT0;
            if (t < a || t > b) continue;
            n++;
            maxStep = std::max(maxStep, abs(v[i].level - v[i - 1].level));
        }
        rate = n / (b - a);
    };
    double rIn, rOut;
    int sIn, sOut;
    window(in, 0.5, 2.4, rIn, sIn);
    window(out, 0.5, 2.4, rOut, sOut);
    printf("quiet 0.5-2.4 s: input %.0f Hz max step %d | output %.0f Hz max step %d\n", rIn, sIn, rOut, sOut);

    // vibration content: RMS of (output - 5 ms moving average) per window
    auto hfRms = [&](double a, double b) {
        double acc = 0;
        int n = 0;
        for (size_t i = 3; i + 3 < out.size(); i++) {
            double t = out[i].t - g_simT0;
            if (t < a || t > b) continue;
            double avg = 0;
            for (int k = -3; k <= 3; k++) avg += out[i + k].level;
            avg /= 7;
            acc += (out[i].level - avg) * (out[i].level - avg);
            n++;
        }
        return n ? sqrt(acc / n) / 327.67 : 0.0;  // percent of full scale
    };
    printf("HF rms %%FS: quiet %.2f | bump 1.5-1.7 %.2f | kerb 2.6-3.2 %.2f | lock-up 4.1-4.5 %.2f\n",
           hfRms(0.6, 1.2), hfRms(1.5, 1.7), hfRms(2.6, 3.2), hfRms(4.1, 4.5));

    HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, GT7FFB_SHM_NAME);
    if (map) {
        Gt7FfbStatus* st = (Gt7FfbStatus*)MapViewOfFile(map, FILE_MAP_READ, 0, 0, sizeof(Gt7FfbStatus));
        if (st)
        if (st) {
            printf("status: hooked=%ld active=%ld tel='%c' %.0f Hz upd %.2f ms in=%llu out=%llu err=%llu\n", st->hooked,
                   st->active, st->telFormat ? (char)st->telFormat : '-', st->telRate, st->updMsAvg,
                   (unsigned long long)st->inCount, (unsigned long long)st->outCount,
                   (unsigned long long)st->errCount);
            printf("PERF ticks=%llu late avg=%.3f p99=%.2f max=%.2f ms | busy avg=%.3f max=%.2f ms | send max=%.2f ms | cpu=%.2f%%\n",
                   (unsigned long long)st->perfTicks, st->perfLateAvgMs, st->perfLateP99Ms, st->perfLateMaxMs,
                   st->perfBusyAvgMs, st->perfBusyMaxMs, st->perfSendMaxMs, st->perfCpuPct);
        }
    }
    printf("fake SDL: new=%ld other=%ld, output updates=%zu, input updates=%zu\n", g_newCalls, g_otherCalls,
           out.size(), in.size());
    fflush(stdout);
    ExitProcess(0);
}
