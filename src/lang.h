// SPDX-License-Identifier: GPL-2.0-only
// lang.h - language of the status window and the log: English or Chinese.
// gt7ffb.ini: language = auto | en | zh. auto follows the Windows display language
// (Chinese -> Chinese, anything else -> English).
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>

enum { kLangAuto = 0, kLangEn = 1, kLangZh = 2 };

inline volatile bool g_english = false;  // one per module (exe, dll)

// Every text is written in both languages where it is used, so the two cannot drift apart.
// Format strings must take the same arguments in the same order.
#define TR(zh, en) (g_english ? (en) : (zh))

inline int ParseLanguage(const char* v) {
    char s[16] = {};
    for (size_t n = 0; v[n] && n < sizeof s - 1; n++) s[n] = (char)tolower((unsigned char)v[n]);
    if (!strncmp(s, "en", 2)) return kLangEn;
    if (!strncmp(s, "zh", 2) || !strncmp(s, "cn", 2) || !strncmp(s, "ch", 2)) return kLangZh;
    return kLangAuto;
}

inline bool LanguageIsEnglish(int lang) {
    if (lang == kLangEn) return true;
    if (lang == kLangZh) return false;
    return PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_CHINESE;
}

// Only the "language" key of an ini file (gt7ffb.exe does not read the rest).
inline int ReadLanguageSetting(const wchar_t* path) {
    FILE* f = NULL;
    if (_wfopen_s(&f, path, L"rb") || !f) return kLangAuto;
    char line[512];
    int lang = kLangAuto;
    while (fgets(line, sizeof line, f)) {
        char* p = line;
        if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
        while (*p == ' ' || *p == '\t') p++;
        if (_strnicmp(p, "language", 8)) continue;
        p += 8;
        while (*p == ' ' || *p == '\t') p++;
        if (*p != '=') continue;
        p++;
        while (*p == ' ' || *p == '\t') p++;
        lang = ParseLanguage(p);
    }
    fclose(f);
    return lang;
}
