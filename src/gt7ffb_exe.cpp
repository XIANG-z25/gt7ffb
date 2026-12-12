// SPDX-License-Identifier: GPL-2.0-only
// gt7ffb.exe - waits for the game (GT7.exe, or RyGT7.exe), injects gt7ffb.dll and shows live status.
//   gt7ffb.exe [process.exe] [--seconds N]
// Keys: B = switch between rebuilt / original FFB, R = reload gt7ffb.ini, Q = quit.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <conio.h>
#include <stdio.h>
#include <stdarg.h>
#include <wchar.h>
#include "common.h"
#include "lang.h"

static bool g_console;
static wchar_t g_cfgPath[MAX_PATH];
static FILETIME g_cfgTime;
static bool g_cfgRead;

// Language from gt7ffb.ini ("language"), read again whenever the file changes, as the plugin does.
static void RefreshLanguage() {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    FILETIME ft = {};
    if (GetFileAttributesExW(g_cfgPath, GetFileExInfoStandard, &fa)) ft = fa.ftLastWriteTime;
    if (g_cfgRead && CompareFileTime(&ft, &g_cfgTime) == 0) return;
    g_cfgRead = true;
    g_cfgTime = ft;
    g_english = LanguageIsEnglish(ReadLanguageSetting(g_cfgPath));
    SetConsoleTitleW(TR(L"GT7 力反馈重构 gt7ffb", L"gt7ffb - rebuilt force feedback for GT7"));
}

static void Out(const wchar_t* fmt, ...) {
    wchar_t buf[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _TRUNCATE, fmt, ap);
    va_end(ap);
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w;
    if (g_console) {
        WriteConsoleW(h, buf, (DWORD)wcslen(buf), &w, NULL);
    } else {
        char u8[8192];
        int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, u8, sizeof u8, NULL, NULL);
        if (n > 1) WriteFile(h, u8, n - 1, &w, NULL);
    }
}

static DWORD FindProc(const wchar_t* name) {
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe = {sizeof pe};
    DWORD pid = 0;
    for (BOOL ok = Process32FirstW(s, &pe); ok; ok = Process32NextW(s, &pe))
        if (!_wcsicmp(pe.szExeFile, name)) { pid = pe.th32ProcessID; break; }
    CloseHandle(s);
    return pid;
}

// The game's executable as RyGT-based launchers name it, unless one is given on the command line.
static const wchar_t* const kDefaultTargets[] = {L"GT7.exe", L"RyGT7.exe"};

static DWORD FindGame(const wchar_t* given, const wchar_t** found) {
    if (given) {
        *found = given;
        return FindProc(given);
    }
    for (const wchar_t* t : kDefaultTargets)
        if (DWORD pid = FindProc(t)) {
            *found = t;
            return pid;
        }
    return 0;
}

static bool HasModule(DWORD pid, const wchar_t* name) {
    for (int tries = 0; tries < 5; tries++) {
        HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (s == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_BAD_LENGTH) continue;
            return false;
        }
        MODULEENTRY32W me = {sizeof me};
        bool found = false;
        for (BOOL ok = Module32FirstW(s, &me); ok; ok = Module32NextW(s, &me))
            if (!_wcsicmp(me.szModule, name)) { found = true; break; }
        CloseHandle(s);
        return found;
    }
    return false;
}

static DWORD Inject(DWORD pid, const wchar_t* dll) {
    HANDLE hp = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                                PROCESS_VM_WRITE | PROCESS_VM_READ,
                            FALSE, pid);
    if (!hp) return GetLastError();
    SIZE_T size = (wcslen(dll) + 1) * sizeof(wchar_t);
    void* mem = VirtualAllocEx(hp, NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD err = 0;
    if (!mem || !WriteProcessMemory(hp, mem, dll, size, NULL)) {
        err = GetLastError();
    } else {
        auto load = (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
        HANDLE th = CreateRemoteThread(hp, NULL, 0, load, mem, 0, NULL);
        if (!th) {
            err = GetLastError();
        } else {
            WaitForSingleObject(th, 15000);
            DWORD code = 0;
            GetExitCodeThread(th, &code);
            if (!code) err = ERROR_MOD_NOT_FOUND;
            CloseHandle(th);
        }
    }
    if (mem) VirtualFreeEx(hp, mem, 0, MEM_RELEASE);
    CloseHandle(hp);
    return err;
}

static int ReadKey() {
    if (!g_console || !_kbhit()) return 0;
    int ch = _getwch();
    if (ch == 0 || ch == 0xE0) { _getwch(); return 0; }
    return towlower((wint_t)ch);
}

int wmain(int argc, wchar_t** argv) {
    DWORD mode;
    g_console = GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode) != 0;

    const wchar_t* given = NULL;  // NULL = GT7.exe or RyGT7.exe
    double seconds = 0;
    for (int i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--seconds") && i + 1 < argc) seconds = _wtof(argv[++i]);
        else given = argv[i];
    }
    wchar_t dll[MAX_PATH];
    GetModuleFileNameW(NULL, dll, MAX_PATH);
    wchar_t* sl = wcsrchr(dll, L'\\');
    if (sl) sl[1] = 0;
    // the plugin's config: GT7FFB_CONFIG, or gt7ffb.ini next to gt7ffb.dll
    DWORD envLen = GetEnvironmentVariableW(L"GT7FFB_CONFIG", g_cfgPath, MAX_PATH);
    if (!envLen || envLen >= MAX_PATH) {
        wcscpy_s(g_cfgPath, dll);
        wcscat_s(g_cfgPath, L"gt7ffb.ini");
    }
    RefreshLanguage();
    wcscat_s(dll, L"gt7ffb.dll");
    if (GetFileAttributesW(dll) == INVALID_FILE_ATTRIBUTES) {
        Out(TR(L"找不到 %s\n", L"Cannot find %s\n"), dll);
        return 1;
    }

    Out(TR(L"GT7 力反馈重构 gt7ffb\n", L"gt7ffb - rebuilt force feedback for GT7\n"));
    Out(TR(L"按键: B = 切换 重构/原版   L = 延迟补偿 开/关   R = 重新加载 gt7ffb.ini   Q = 退出\n\n",
           L"Keys: B = rebuilt / original FFB   L = latency compensation on/off   R = reload gt7ffb.ini   Q = quit\n\n"));
    ULONGLONG start = GetTickCount64();
    auto timeUp = [&]() { return seconds > 0 && (GetTickCount64() - start) / 1000.0 > seconds; };

    for (;;) {
        Out(TR(L"等待 %s 启动…（可以先开着本窗口再从启动器开游戏）\n",
               L"Waiting for %s... (leave this window open and start the game from the launcher)\n"),
            given ? given : L"GT7.exe / RyGT7.exe");
        DWORD pid = 0;
        const wchar_t* target = NULL;
        while (!(pid = FindGame(given, &target))) {
            if (timeUp() || ReadKey() == 'q') return 0;
            Sleep(500);
        }
        Out(TR(L"找到 %s (PID %u)，等待手柄模块加载…\n", L"Found %s (PID %u), waiting for the pad module to load...\n"),
            target, pid);
        HANDLE hp = OpenProcess(SYNCHRONIZE, FALSE, pid);
        for (int i = 0; i < 240 && !HasModule(pid, L"libScePad.prx"); i++) {
            if (hp && WaitForSingleObject(hp, 0) == WAIT_OBJECT_0) break;
            if (timeUp() || ReadKey() == 'q') return 0;
            Sleep(500);
        }
        if (hp && WaitForSingleObject(hp, 0) == WAIT_OBJECT_0) {
            Out(TR(L"游戏已退出。\n", L"The game has exited.\n"));
            CloseHandle(hp);
            continue;
        }
        if (HasModule(pid, L"gt7ffb.dll")) {
            Out(TR(L"gt7ffb.dll 已经在游戏里，直接显示状态。\n", L"gt7ffb.dll is already in the game, showing its status.\n"));
        } else {
            DWORD err = Inject(pid, dll);
            if (err) {
                Out(TR(L"注入失败，错误 %lu。", L"Injection failed, error %lu. "), err);
                if (err == ERROR_ACCESS_DENIED)
                    Out(TR(L"游戏可能是以管理员身份运行的：请右键本程序“以管理员身份运行”。",
                           L"The game may be running as administrator: right-click gt7ffb.exe and choose \"Run as administrator\"."));
                Out(L"\n");
                if (hp) {
                    while (WaitForSingleObject(hp, 500) == WAIT_TIMEOUT)
                        if (timeUp() || ReadKey() == 'q') return 1;
                    CloseHandle(hp);
                }
                continue;
            }
            Out(TR(L"已注入。\n", L"Injected.\n"));
        }

        HANDLE map = NULL;
        Gt7FfbStatus* st = NULL;
        wchar_t lastMsg[200] = L"";
        ULONGLONG lastPrint = 0;
        for (;;) {
            if (hp && WaitForSingleObject(hp, 0) == WAIT_OBJECT_0) {
                Out(TR(L"\n游戏已退出。\n", L"\nThe game has exited.\n"));
                break;
            }
            RefreshLanguage();
            if (!st) {
                map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, GT7FFB_SHM_NAME);
                if (map) st = (Gt7FfbStatus*)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Gt7FfbStatus));
            }
            int key = ReadKey();
            if (key == 'q') return 0;
            if (st && st->magic == GT7FFB_MAGIC && st->pid == pid) {
                if (key == 'b') {
                    LONG nb = st->bypass ? 0 : 1;
                    InterlockedExchange(&st->bypass, nb);
                    Out(TR(L"\n>>> 现在是 %s 力反馈\n", L"\n>>> Force feedback is now %s\n"),
                        nb ? TR(L"【原版】", L"[ORIGINAL]") : TR(L"【重构】", L"[REBUILT]"));
                }
                if (key == 'r') InterlockedExchange(&st->reload, 1);
                if (key == 'l') {
                    LONG nl = st->latOff ? 0 : 1;
                    InterlockedExchange(&st->latOff, nl);
                    Out(TR(L"\n>>> 延迟补偿 %s\n", L"\n>>> Latency compensation %s\n"),
                        nl ? TR(L"【关】", L"[OFF]") : TR(L"【开】", L"[ON]"));
                }
                if (wcscmp(lastMsg, st->msg) != 0) {
                    wcscpy_s(lastMsg, st->msg);
                    Out(L"\n%s\n", lastMsg);
                }
                ULONGLONG now = GetTickCount64();
                if (now - lastPrint >= (g_console ? 250u : 2000u)) {
                    lastPrint = now;
                    wchar_t tel[96];
                    if (st->telFormat)
                        swprintf_s(tel, TR(L"遥测%c %2.0fHz %3.0fkm/h 路面%.3f 震动%.3f", L"tel %c %2.0fHz %3.0fkm/h road %.3f vib %.3f"),
                                   (wchar_t)st->telFormat, st->telRate, st->speedKmh, st->kick, st->vib);
                    else
                        swprintf_s(tel, TR(L"遥测 无数据", L"tel: no data"));
                    wchar_t lat[96];
                    if (!st->wheelOk && st->wheelAuto)
                        swprintf_s(lat, TR(L"补偿:识别方向盘中(开起来转几个弯)", L"comp: finding the wheel (drive, take a few corners)"));
                    else if (!st->wheelOk)
                        swprintf_s(lat, TR(L"补偿:读不到方向盘", L"comp: cannot read the wheel"));
                    else if (st->latOff)
                        swprintf_s(lat, TR(L"补偿:关", L"comp: off"));
                    else if (!st->latValid)
                        swprintf_s(lat, TR(L"补偿:学习中", L"comp: learning"));
                    else
                        swprintf_s(lat, TR(L"补偿:开 延迟%3.0fms R²%.2f", L"comp: on lag %3.0fms R²%.2f"), st->latMs, st->latR2);
                    Out(TR(L"%s[%s] %s 输入%3.0fHz 输出%4.0fHz 力 原%3.0f%%→出%3.0f%% 峰值%3.0f%% 限幅%4.1f%% %s %s     %s",
                           L"%s[%s] %s in %3.0fHz out %4.0fHz force %3.0f%%→%3.0f%% peak %3.0f%% clip %4.1f%% %s %s     %s"),
                        g_console ? L"\r" : L"", st->bypass ? TR(L"原版", L"original") : TR(L"重构", L"rebuilt"),
                        st->hooked ? (st->active ? TR(L"运行中", L"running") : TR(L"等待力反馈", L"waiting for FFB"))
                                   : TR(L"未挂钩", L"not hooked"),
                        st->inRate, st->outRate, st->rawLevel, st->outLevel, st->peakOut, st->clipPct, tel, lat,
                        g_console ? L"" : L"\n");
                }
            }
            if (timeUp()) return 0;
            Sleep(50);
        }
        if (st) UnmapViewOfFile(st);
        if (map) CloseHandle(map);
        if (hp) CloseHandle(hp);
    }
}
