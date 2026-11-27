/*
 * CommandCore (cmdc)
 * Module: cmdc_sys_net.c - System, Diagnostics, Networking & Extended Utilities
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_sys_net.h"
#include "cmdc_core_utils.h"
#include "cmdc_script_engine.h"
#include "cmdc_dispatcher.h"
#include <conio.h>

static bool g_KeysOn = true;

static const wchar_t *GetWindowsProductName(const OSVERSIONINFOEXW *version) {
    if (version->dwMajorVersion == 10) {
        if (version->wProductType != VER_NT_WORKSTATION) return L"Windows Server";
        return version->dwBuildNumber >= 22000 ? L"Windows 11" : L"Windows 10";
    }
    if (version->dwMajorVersion == 6) {
        if (version->wProductType != VER_NT_WORKSTATION) {
            switch (version->dwMinorVersion) {
                case 0: return L"Windows Server 2008";
                case 1: return L"Windows Server 2008 R2";
                case 2: return L"Windows Server 2012";
                case 3: return L"Windows Server 2012 R2";
            }
        } else {
            switch (version->dwMinorVersion) {
                case 0: return L"Windows Vista";
                case 1: return L"Windows 7";
                case 2: return L"Windows 8";
                case 3: return L"Windows 8.1";
            }
        }
    }
    if (version->dwMajorVersion == 5) {
        if (version->dwMinorVersion == 0) return L"Windows 2000";
        if (version->dwMinorVersion == 1) return L"Windows XP";
        if (version->dwMinorVersion == 2) {
            return version->wProductType == VER_NT_WORKSTATION
                ? L"Windows XP Professional x64 Edition"
                : L"Windows Server 2003";
        }
    }
    if (version->dwMajorVersion == 4) return L"Windows NT 4.0";
    return L"Windows NT";
}

static void GetWindowsDisplayVersion(wchar_t *outVer, size_t outSize) {
    outVer[0] = L'\0';
    HKEY hKey = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                      0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        DWORD type = 0;
        DWORD bytes = (DWORD)(outSize * sizeof(wchar_t));
        if (RegQueryValueExW(hKey, L"DisplayVersion", NULL, &type, (LPBYTE)outVer, &bytes) != ERROR_SUCCESS || !outVer[0]) {
            bytes = (DWORD)(outSize * sizeof(wchar_t));
            if (RegQueryValueExW(hKey, L"ReleaseId", NULL, &type, (LPBYTE)outVer, &bytes) != ERROR_SUCCESS) {
                outVer[0] = L'\0';
            }
        }
        RegCloseKey(hKey);
    }
}

int Builtin_Osver(void) {
    typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOW *);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    RtlGetVersionFn rtlGetVersion = ntdll
        ? (RtlGetVersionFn)GetProcAddress(ntdll, "RtlGetVersion")
        : NULL;
    OSVERSIONINFOEXW version = {0};
    if (!rtlGetVersion) {
        wprintf(L"Could not query the Windows kernel version.\n");
        return 1;
    }
    version.dwOSVersionInfoSize = sizeof(version);
    if (rtlGetVersion((OSVERSIONINFOW *)&version) != 0) {
        wprintf(L"Could not query the Windows kernel version.\n");
        return 1;
    }

    SYSTEM_INFO systemInfo;
    GetNativeSystemInfo(&systemInfo);
    const wchar_t *architecture = L"Unknown";
    switch (systemInfo.wProcessorArchitecture) {
        case PROCESSOR_ARCHITECTURE_INTEL: architecture = L"x86"; break;
        case PROCESSOR_ARCHITECTURE_AMD64: architecture = L"x64"; break;
#ifdef PROCESSOR_ARCHITECTURE_ARM64
        case PROCESSOR_ARCHITECTURE_ARM64: architecture = L"ARM64"; break;
#endif
    }

    const wchar_t *productType = L"Unknown";
    if (version.wProductType == VER_NT_WORKSTATION) productType = L"Workstation";
    else if (version.wProductType == VER_NT_SERVER) productType = L"Server";
    else if (version.wProductType == VER_NT_DOMAIN_CONTROLLER) productType = L"Domain controller";

    DWORD productSku = 0;
    BOOL hasProductSku = GetProductInfo(
        version.dwMajorVersion, version.dwMinorVersion,
        version.wServicePackMajor, version.wServicePackMinor, &productSku);

    wprintf(L"Windows: %s\n", GetWindowsProductName(&version));
    wprintf(L"Kernel: Windows NT\n");
    wprintf(L"Kernel version: %lu.%lu.%lu\n",
            version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber);
    wprintf(L"Build: %lu\n", version.dwBuildNumber);
    wchar_t osVersion[64] = {0};
    GetWindowsDisplayVersion(osVersion, _countof(osVersion));
    wprintf(L"OS version: %s\n", osVersion[0] ? osVersion : L"N/A");
    wprintf(L"Product type: %s\n", productType);
    if (hasProductSku) wprintf(L"Product SKU: 0x%08lX\n", (unsigned long)productSku);
    else wprintf(L"Product SKU: unavailable\n");
    wprintf(L"Architecture: %s\n", architecture);
    return 0;
}

int Builtin_Pause(void) {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode;
    wprintf(L"Press any key to continue . . . ");
    fflush(stdout);
    if (GetConsoleMode(input, &mode)) {
        int key = _getwch();
        if (key == 0 || key == 0xE0) _getwch();
        wprintf(L"\n");
        return key == WEOF ? 1 : 0;
    }

    wchar_t line[MAX_CMD_LEN];
    if (!fgetws(line, MAX_CMD_LEN, stdin)) return 1;
    return 0;
}

int Builtin_Cls(void) {
    HANDLE hStdout = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    DWORD count, cellCount;
    COORD homeCoords = { 0, 0 };

    if (!GetConsoleScreenBufferInfo(hStdout, &csbi)) return 1;
    cellCount = csbi.dwSize.X * csbi.dwSize.Y;

    if (!FillConsoleOutputCharacterW(hStdout, L' ', cellCount, homeCoords, &count) ||
        !FillConsoleOutputAttribute(hStdout, csbi.wAttributes, cellCount, homeCoords, &count) ||
        !SetConsoleCursorPosition(hStdout, homeCoords)) return 1;
    return 0;
}

int Builtin_Sleep(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t secondsText[64];
    if (!ReadPathToken(&cursor, secondsText, _countof(secondsText))) {
        wprintf(L"Usage: sleep <seconds>\n");
        return 2;
    }
    while (iswspace(*cursor)) cursor++;

    /* Accepts "N" or "N.F" (digits only); fractions are kept to millisecond precision. */
    unsigned long long wholeSeconds = 0;
    unsigned long long millis = 0;
    int fractionDigits = 0;
    bool sawDigit = false;
    bool sawDot = false;
    bool valid = true;
    for (const wchar_t *p = secondsText; *p && valid; p++) {
        if (iswdigit(*p)) {
            sawDigit = true;
            if (!sawDot) {
                wholeSeconds = wholeSeconds * 10 + (unsigned long long)(*p - L'0');
                if (wholeSeconds > MAXDWORD / 1000ULL) valid = false;
            } else if (fractionDigits < 3) {
                millis = millis * 10 + (unsigned long long)(*p - L'0');
                fractionDigits++;
            }
        } else if (*p == L'.' && !sawDot) {
            sawDot = true;
        } else {
            valid = false;
        }
    }
    if (!valid || !sawDigit || *cursor) {
        wprintf(L"Usage: sleep <seconds>\n");
        return 2;
    }
    while (fractionDigits < 3) {
        millis *= 10;
        fractionDigits++;
    }
    unsigned long long total = wholeSeconds * 1000ULL + millis;
    if (total > MAXDWORD) {
        wprintf(L"Sleep duration must be between 0 and %lu seconds.\n", MAXDWORD / 1000);
        return 2;
    }
    Sleep((DWORD)total);
    return 0;
}

int Builtin_Ps(wchar_t *args) {
    bool jsonOutput = false;
    wchar_t filter[MAX_PATH_LEN] = {0};
    if (args && *TrimWhitespace(args)) {
        wchar_t cleaned[MAX_CMD_LEN];
        wcscpy_s(cleaned, _countof(cleaned), args);
        wchar_t *jpos = wcsstr(cleaned, L"--json");
        if (jpos) {
            jsonOutput = true;
            wmemmove(jpos, jpos + 6, wcslen(jpos + 6) + 1);
        }
        wchar_t *trimmedCleaned = TrimWhitespace(cleaned);
        if (*trimmedCleaned) {
            ParseSinglePath(trimmedCleaned, filter, MAX_PATH_LEN);
        }
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        if (jsonOutput) wprintf(L"[]\n");
        else wprintf(L"Could not enumerate running processes.\n");
        return 1;
    }
    PROCESSENTRY32W pe = {0};
    pe.dwSize = sizeof(pe);
    if (!Process32FirstW(snap, &pe)) {
        CloseHandle(snap);
        if (jsonOutput) wprintf(L"[]\n");
        return 1;
    }
    if (jsonOutput) {
        wprintf(L"[\n");
        bool first = true;
        do {
            if (filter[0] && !ContainsSubstring(pe.szExeFile, filter, true)) continue;
            if (!first) wprintf(L",\n");
            wprintf(L"  {\"pid\": %lu, \"ppid\": %lu, \"threads\": %lu, \"name\": \"%s\"}",
                    pe.th32ProcessID, pe.th32ParentProcessID, pe.cntThreads, pe.szExeFile);
            first = false;
        } while (Process32NextW(snap, &pe));
        wprintf(L"\n]\n");
    } else {
        wprintf(L"%8s  %8s  %7s  %s\n", L"PID", L"PPID", L"THREADS", L"IMAGE NAME");
        wprintf(L"--------  --------  -------  ------------------------------\n");
        do {
            if (filter[0] && !ContainsSubstring(pe.szExeFile, filter, true)) continue;
            wprintf(L"%8lu  %8lu  %7lu  %s\n",
                    pe.th32ProcessID, pe.th32ParentProcessID, pe.cntThreads, pe.szExeFile);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return 0;
}

/* Windows has no signal delivery; TERM and KILL both map to TerminateProcess. */
static bool IsKillSignalSupported(const wchar_t *name) {
    if (_wcsnicmp(name, L"SIG", 3) == 0) name += 3;
    return _wcsicmp(name, L"TERM") == 0 || _wcsicmp(name, L"KILL") == 0 ||
           wcscmp(name, L"15") == 0 || wcscmp(name, L"9") == 0;
}

int Builtin_Kill(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t target[MAX_PATH_LEN] = {0};
    bool listSignals = false;

    while (ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
        if (_wcsicmp(token, L"/f") == 0 || _wcsicmp(token, L"-f") == 0 ||
            _wcsicmp(token, L"/im") == 0 || _wcsicmp(token, L"/pid") == 0) {
            continue;
        }
        if (wcscmp(token, L"-l") == 0) {
            listSignals = true;
            continue;
        }
        if (wcscmp(token, L"-s") == 0) {
            if (!ReadPathToken(&cursor, token, MAX_PATH_LEN) || !IsKillSignalSupported(token)) {
                wprintf(L"kill: -s requires TERM or KILL on Windows.\n");
                return 1;
            }
            continue;
        }
        if (token[0] == L'-' && token[1]) {
            if (!IsKillSignalSupported(token + 1)) {
                wprintf(L"kill: signal '%s' is not supported on Windows (use TERM or KILL).\n", token + 1);
                return 1;
            }
            continue;
        }
        wcscpy_s(target, MAX_PATH_LEN, token);
    }

    if (listSignals) {
        if (!target[0]) {
            wprintf(L"KILL TERM\n");
            return 0;
        }
        if (wcscmp(target, L"9") == 0) {
            wprintf(L"KILL\n");
            return 0;
        }
        if (wcscmp(target, L"15") == 0) {
            wprintf(L"TERM\n");
            return 0;
        }
        wprintf(L"kill: unsupported signal number '%s' on Windows.\n", target);
        return 1;
    }

    if (!target[0]) {
        wprintf(L"Usage: kill [-l] [-s TERM|KILL | -TERM | -KILL | -9] <pid | process_name>\n");
        return 1;
    }

    unsigned long long pidVal = 0;
    if (ParseUnsignedCount(target, &pidVal)) {
        HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pidVal);
        if (!hProc) {
            wprintf(L"Could not open process PID %llu (Error %lu).\n", pidVal, GetLastError());
            return 1;
        }
        BOOL ok = TerminateProcess(hProc, 1);
        CloseHandle(hProc);
        if (!ok) {
            wprintf(L"Could not terminate PID %llu (Error %lu).\n", pidVal, GetLastError());
            return 1;
        }
        wprintf(L"Terminated process PID %llu.\n", pidVal);
        return 0;
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 1;
    PROCESSENTRY32W pe = {0};
    pe.dwSize = sizeof(pe);
    DWORD killed = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, target) == 0) {
                HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (hProc) {
                    if (TerminateProcess(hProc, 1)) killed++;
                    CloseHandle(hProc);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (killed == 0) {
        wprintf(L"No matching process '%s' could be terminated.\n", target);
        return 1;
    }
    wprintf(L"Terminated %lu instance(s) of %s.\n", killed, target);
    return 0;
}

int Builtin_Whoami(void) {
    wchar_t domain[256] = {0};
    wchar_t user[256] = {0};
    GetEnvironmentVariableW(L"USERDOMAIN", domain, _countof(domain));
    if (!GetEnvironmentVariableW(L"USERNAME", user, _countof(user)) || !user[0]) {
        typedef BOOL (WINAPI *GetUserNameWFn)(LPWSTR, LPDWORD);
        HMODULE adv = LoadLibraryW(L"advapi32.dll");
        if (adv) {
            GetUserNameWFn fn = (GetUserNameWFn)GetProcAddress(adv, "GetUserNameW");
            DWORD sz = _countof(user);
            if (fn) fn(user, &sz);
            FreeLibrary(adv);
        }
    }
    if (!user[0]) return 1;
    if (domain[0]) wprintf(L"%s\\%s\n", domain, user);
    else wprintf(L"%s\n", user);
    return 0;
}

int Builtin_Hostname(void) {
    wchar_t name[256] = {0};
    DWORD sz = _countof(name);
    if (!GetComputerNameW(name, &sz)) {
        if (!GetEnvironmentVariableW(L"COMPUTERNAME", name, _countof(name))) return 1;
    }
    wprintf(L"%s\n", name);
    return 0;
}

int Builtin_Date(wchar_t *args) {
    bool printOnly = false;
    if (args) {
        wchar_t *tr = TrimWhitespace(args);
        if (_wcsicmp(tr, L"/t") == 0 || _wcsicmp(tr, L"-t") == 0) {
            printOnly = true;
        }
    }

    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t dayName[16] = {0};
    GetDateFormatW(LOCALE_USER_DEFAULT, 0, &st, L"ddd", dayName, _countof(dayName));
    wchar_t dateStr[64] = {0};
    GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, NULL, dateStr, _countof(dateStr));

    if (printOnly) {
        if (dayName[0]) {
            wprintf(L"%s %s \n", dayName, dateStr);
        } else {
            wprintf(L"%s \n", dateStr);
        }
        return 0;
    }

    if (dayName[0]) {
        wprintf(L"The current date is: %s %s\n", dayName, dateStr);
    } else {
        wprintf(L"The current date is: %s\n", dateStr);
    }
    wprintf(L"Enter the new date: (dd-mm-yy) ");
    fflush(stdout);

    if (_isatty(_fileno(stdin))) {
        wchar_t line[128];
        if (fgetws(line, _countof(line), stdin)) {
            /* no change needed */
        }
    } else {
        wprintf(L"\n");
    }
    return 0;
}

int Builtin_Time(wchar_t *args) {
    bool printOnly = false;
    if (args) {
        wchar_t *tr = TrimWhitespace(args);
        if (_wcsicmp(tr, L"/t") == 0 || _wcsicmp(tr, L"-t") == 0) {
            printOnly = true;
        }
    }

    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t timeStr[64] = {0};
    GetTimeFormatW(LOCALE_USER_DEFAULT, TIME_NOSECONDS, &st, NULL, timeStr, _countof(timeStr));

    if (printOnly) {
        wprintf(L"%s\n", timeStr);
        return 0;
    }

    wprintf(L"The current time is: %02u:%02u:%02u.%02u\n",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds / 10);
    wprintf(L"Enter the new time: ");
    fflush(stdout);

    if (_isatty(_fileno(stdin))) {
        wchar_t line[128];
        if (fgetws(line, _countof(line), stdin)) {
            /* no change needed */
        }
    } else {
        wprintf(L"\n");
    }
    return 0;
}

int Builtin_Sysinfo(void) {
    MEMORYSTATUSEX mem = {0};
    mem.dwLength = sizeof(mem);
    SYSTEM_INFO si = {0};
    GetNativeSystemInfo(&si);
    ULONGLONG ticks = GetTickCount64() / 1000ULL;
    ULONGLONG days = ticks / 86400ULL;
    ULONGLONG hours = (ticks % 86400ULL) / 3600ULL;
    ULONGLONG mins = (ticks % 3600ULL) / 60ULL;
    ULONGLONG secs = ticks % 60ULL;

    wprintf(L"Logical processors: %lu\n", si.dwNumberOfProcessors);
    if (GlobalMemoryStatusEx(&mem)) {
        unsigned long long totalMB = mem.ullTotalPhys / (1024ULL * 1024ULL);
        unsigned long long availMB = mem.ullAvailPhys / (1024ULL * 1024ULL);
        unsigned long long usedMB = totalMB >= availMB ? totalMB - availMB : 0;
        wprintf(L"Physical memory:    %llu MB used / %llu MB total (%llu MB free, %lu%% load)\n",
                usedMB, totalMB, availMB, mem.dwMemoryLoad);
    }
    wprintf(L"System uptime:      %llu day(s), %02llu:%02llu:%02llu\n", days, hours, mins, secs);
    return 0;
}

typedef BOOL (WINAPI *PFN_OpenClipboard)(HWND);
typedef BOOL (WINAPI *PFN_CloseClipboard)(void);
typedef BOOL (WINAPI *PFN_EmptyClipboard)(void);
typedef HANDLE (WINAPI *PFN_SetClipboardData)(UINT, HANDLE);
typedef HANDLE (WINAPI *PFN_GetClipboardData)(UINT);

int Builtin_Clip(wchar_t *args) {
    wchar_t filePath[MAX_PATH_LEN] = {0};
    if (args && *args) {
        ParseSinglePath(args, filePath, _countof(filePath));
    }

    FILE *f = stdin;
    if (filePath[0]) {
        if (_wfopen_s(&f, filePath, L"rt, ccs=UTF-8") != 0 || !f) {
            wprintf(L"Could not open %s.\n", filePath);
            return 1;
        }
    }

    size_t cap = 4096;
    size_t len = 0;
    wchar_t *buf = calloc(cap, sizeof(wchar_t));
    wchar_t *line = calloc(MAX_CMD_LEN, sizeof(wchar_t));
    if (!buf || !line) {
        free(buf);
        free(line);
        if (f != stdin) fclose(f);
        return 1;
    }

    while (!g_Interrupted && fgetws(line, MAX_CMD_LEN, f)) {
        size_t n = wcslen(line);
        if (len + n + 2 >= cap) {
            size_t nextCap = (cap + n + 1024) * 2;
            wchar_t *next = realloc(buf, nextCap * sizeof(wchar_t));
            if (!next) break;
            buf = next;
            cap = nextCap;
        }
        wcscpy_s(buf + len, cap - len, line);
        len += n;
    }
    free(line);
    if (f != stdin) fclose(f);

    HMODULE hUser32 = LoadLibraryW(L"user32.dll");
    if (!hUser32) {
        free(buf);
        return 1;
    }
    PFN_OpenClipboard pOpen = (PFN_OpenClipboard)(void *)GetProcAddress(hUser32, "OpenClipboard");
    PFN_CloseClipboard pClose = (PFN_CloseClipboard)(void *)GetProcAddress(hUser32, "CloseClipboard");
    PFN_EmptyClipboard pEmpty = (PFN_EmptyClipboard)(void *)GetProcAddress(hUser32, "EmptyClipboard");
    PFN_SetClipboardData pSet = (PFN_SetClipboardData)(void *)GetProcAddress(hUser32, "SetClipboardData");

    int rc = 1;
    if (pOpen && pClose && pEmpty && pSet && pOpen(NULL)) {
        pEmpty();
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, (len + 1) * sizeof(wchar_t));
        if (hMem) {
            wchar_t *dst = (wchar_t *)GlobalLock(hMem);
            if (dst) {
                memcpy(dst, buf, (len + 1) * sizeof(wchar_t));
                GlobalUnlock(hMem);
                if (pSet(CF_UNICODETEXT, hMem)) rc = 0;
                else GlobalFree(hMem);
            } else {
                GlobalFree(hMem);
            }
        }
        pClose();
    }
    FreeLibrary(hUser32);
    free(buf);
    return rc;
}

int Builtin_Paste(void) {
    HMODULE hUser32 = LoadLibraryW(L"user32.dll");
    if (!hUser32) return 1;
    PFN_OpenClipboard pOpen = (PFN_OpenClipboard)(void *)GetProcAddress(hUser32, "OpenClipboard");
    PFN_CloseClipboard pClose = (PFN_CloseClipboard)(void *)GetProcAddress(hUser32, "CloseClipboard");
    PFN_GetClipboardData pGet = (PFN_GetClipboardData)(void *)GetProcAddress(hUser32, "GetClipboardData");

    int rc = 1;
    if (pOpen && pClose && pGet && pOpen(NULL)) {
        HANDLE hData = pGet(CF_UNICODETEXT);
        if (hData) {
            const wchar_t *text = (const wchar_t *)GlobalLock(hData);
            if (text) {
                wprintf(L"%s\n", text);
                GlobalUnlock(hData);
                rc = 0;
            }
        }
        pClose();
    }
    FreeLibrary(hUser32);
    return rc;
}

int Builtin_Color(wchar_t *args) {
    if (args) {
        wchar_t *tr = TrimWhitespace(args);
        if (_wcsicmp(tr, L"/?") == 0 || _wcsicmp(tr, L"-?") == 0 || _wcsicmp(tr, L"--help") == 0) {
            wprintf(L"Sets the default console foreground and background colors.\n\nCOLOR [attr]\n\n  attr        Specifies color attribute of console output (e.g. 0A)\n");
            return 0;
        }
    }
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!args || !*args) {
        SetConsoleTextAttribute(hOut, FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE);
        return 0;
    }
    wchar_t *end = NULL;
    unsigned long attr = wcstoul(args, &end, 16);
    if (end == args || *TrimWhitespace(end) != L'\0' || attr > 0xFF) {
        wprintf(L"Usage: color [hex_attr] (e.g. color 0a)\n");
        return 1;
    }
    if (((attr >> 4) & 0xF) == (attr & 0xF)) return 1;
    return SetConsoleTextAttribute(hOut, (WORD)attr) ? 0 : 1;
}

int Builtin_Beep(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t fStr[32], dStr[32];
    DWORD freq = 750, dur = 200;
    if (ReadTokenEx(&cursor, fStr, _countof(fStr), true)) {
        freq = (DWORD)_wtoll(fStr);
        if (ReadTokenEx(&cursor, dStr, _countof(dStr), true)) {
            dur = (DWORD)_wtoll(dStr);
        }
    }
    return Beep(freq, dur) ? 0 : 1;
}

int Builtin_Timeit(wchar_t *args) {
    wchar_t *cmd = TrimWhitespace(args);
    if (!*cmd) {
        wprintf(L"Usage: timeit <command ...>\n");
        return 1;
    }
    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    int rc = ExecuteCommand(cmd);
    QueryPerformanceCounter(&t1);
    double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    wprintf(L"\n[timeit] Elapsed: %.3f ms (exit code %d)\n", ms, rc);
    return rc;
}

int Builtin_Watch(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[64];
    DWORD intervalMs = 2000;
    bool noTitle = false;

    for (;;) {
        wchar_t *saved = cursor;
        if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
            cursor = saved;
            break;
        }
        if (wcscmp(token, L"-n") == 0) {
            wchar_t secStr[32];
            if (!ReadTokenEx(&cursor, secStr, _countof(secStr), true)) return 1;
            long long secs = _wtoll(secStr);
            if (secs < 1) secs = 1;
            intervalMs = (DWORD)(secs * 1000);
        } else if (wcscmp(token, L"-t") == 0) {
            noTitle = true;
        } else {
            cursor = saved;
            break;
        }
    }

    wchar_t *cmd = TrimWhitespace(cursor);
    if (!*cmd) {
        wprintf(L"Usage: watch [-n seconds] [-t] <command ...>\n");
        return 1;
    }

    g_Interrupted = FALSE;
    while (!g_Interrupted) {
        Builtin_Cls();
        if (!noTitle) wprintf(L"Every %lu.0s: %s   (Press Ctrl+C to stop)\n\n", intervalMs / 1000, cmd);
        wchar_t copyCmd[MAX_CMD_LEN];
        wcscpy_s(copyCmd, _countof(copyCmd), cmd);
        ExecuteCommand(copyCmd);
        for (DWORD waited = 0; waited < intervalMs && !g_Interrupted; waited += 100) {
            Sleep(100);
        }
    }
    return 0;
}

typedef LPVOID (WINAPI *PFN_InternetOpenW)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
typedef LPVOID (WINAPI *PFN_InternetConnectW)(LPVOID, LPCWSTR, WORD, LPCWSTR, LPCWSTR, DWORD, DWORD, DWORD_PTR);
typedef LPVOID (WINAPI *PFN_HttpOpenRequestW)(LPVOID, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR *, DWORD, DWORD_PTR);
typedef BOOL   (WINAPI *PFN_HttpSendRequestW)(LPVOID, LPCWSTR, DWORD, LPVOID, DWORD);
typedef BOOL   (WINAPI *PFN_HttpQueryInfoW)(LPVOID, DWORD, LPVOID, LPDWORD, LPDWORD);
typedef BOOL   (WINAPI *PFN_InternetSetOptionW)(LPVOID, DWORD, LPVOID, DWORD);
typedef BOOL   (WINAPI *PFN_InternetReadFile)(LPVOID, LPVOID, DWORD, LPDWORD);
typedef BOOL   (WINAPI *PFN_InternetCloseHandle)(LPVOID);



/* Rejects names that could escape the target directory or address a Windows device. */
static bool IsSafeRemoteFileName(const wchar_t *name) {
    if (name[0] == L'\0' || name[0] == L'.' || wcspbrk(name, L"/\\:")) {
        return false;
    }
    wchar_t baseCheck[16] = {0};
    size_t bi = 0;
    while (name[bi] && name[bi] != L'.' && bi < 15) {
        baseCheck[bi] = (wchar_t)towupper(name[bi]);
        bi++;
    }
    static const wchar_t *reserved[] = { L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"COM2", L"COM3", L"COM4",
                                         L"COM5", L"COM6", L"COM7", L"COM8", L"COM9", L"LPT1", L"LPT2",
                                         L"LPT3", L"LPT4", L"LPT5", L"LPT6", L"LPT7", L"LPT8", L"LPT9" };
    for (size_t r = 0; r < _countof(reserved); r++) {
        if (wcscmp(baseCheck, reserved[r]) == 0) {
            return false;
        }
    }
    return true;
}

int Builtin_Http(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_CMD_LEN];
    wchar_t url[2048] = {0};
    wchar_t outPath[MAX_PATH_LEN] = {0};
    wchar_t method[32] = L"GET";
    wchar_t userAgent[256] = L"CommandCore-curl/1.0";
    wchar_t customHeaders[4096] = {0};
    wchar_t postDataW[MAX_CMD_LEN] = {0};
    bool hasPostData = false;
    bool headOnly = false;
    bool includeHeaders = false;
    bool silent = false;
    bool insecure = false;
    bool autoOutName = false;
    bool methodExplicit = false;
    bool verbose = false;
    bool showProgress = false;
    bool failOnError = false; /* -f: fail fast on HTTP errors */
    bool showError = false;   /* -S: show error even in silent mode */
    bool followRedirects = true; /* -L: follow redirects (default true for WinINet) */
    bool remoteTime = false;  /* -R: set remote file time */
    bool remoteHeaderName = false; /* -J: use header-provided filename */
    long maxTime = 0;         /* -m: max transfer time in seconds */
    long connectTimeout = 0;  /* --connect-timeout */
    wchar_t cookieJar[MAX_PATH_LEN] = {0}; /* -c: save cookies */
    wchar_t cookieData[4096] = {0};        /* -b: send cookies */
    wchar_t dumpHeader[MAX_PATH_LEN] = {0}; /* -D: dump headers to file */
    wchar_t referer[2048] = {0};           /* -e: referer URL */
    wchar_t range[256] = {0};              /* -r: byte range */
    wchar_t userPass[512] = {0};           /* -u: user:password */
    wchar_t proxy[2048] = {0};             /* -x: proxy */
    wchar_t proxyUser[512] = {0};          /* -U: proxy user:pass */
    bool useGet = false;                   /* -G: put post data in URL */
    bool appendMode = false;               /* -a: append to file */
    wchar_t uploadFile[MAX_PATH_LEN] = {0}; /* -T: upload file */
    bool listOnly = false;                 /* -l: list only (FTP) */
    bool useAscii = false;                 /* -B: ASCII transfer */
    wchar_t timeCond[256] = {0};           /* -z: time condition */
    long speedLimit = 0;                   /* -Y: speed limit */
    long speedTime = 0;                    /* -y: speed time */
    bool noBuffer = false;                 /* -N: no buffering */
    bool globOff = false;                  /* -g: disable globbing */
    bool disableCurlrc = false;            /* -q: disable .curlrc */
    bool junkSessionCookies = false;       /* -j: ignore session cookies */
    bool createDirs = false;               /* --create-dirs */
    bool compressed = false;               /* --compressed */
    bool anyAuth = false;                  /* --anyauth */
    bool basicAuth = false;                /* --basic */
    bool digestAuth = false;               /* --digest */
    bool ntlmAuth = false;                 /* --ntlm */
    bool negotiateAuth = false;            /* --negotiate */
    wchar_t caCert[MAX_PATH_LEN] = {0};    /* --cacert */
    wchar_t caPath[MAX_PATH_LEN] = {0};    /* --capath */
    wchar_t clientCert[MAX_PATH_LEN] = {0}; /* -E: client cert */
    wchar_t certType[64] = {0};            /* --cert-type */
    wchar_t ciphers[512] = {0};            /* --ciphers */
    wchar_t curves[512] = {0};             /* --curves */
    bool certStatus = false;               /* --cert-status */
    bool falseStart = false;               /* --false-start */
    bool tlsv1 = false, tlsv11 = false, tlsv12 = false, tlsv13 = false; /* TLS versions */
    bool sslv2 = false, sslv3 = false;     /* SSL versions (insecure) */
    wchar_t writeOut[1024] = {0};          /* -w: write-out format */
    bool versionOnly = false;              /* -V: show version */
    bool helpOnly = false;                 /* -h: show help */
    wchar_t helpSubject[256] = {0};        /* -h subject */
    bool manual = false;                   /* -M: manual */
    bool netrc = false;                    /* -n: read .netrc */
    bool proxyTunnel = false;              /* -p: proxy tunnel */
    wchar_t quoteCmd[1024] = {0};          /* -Q: quote command */
    wchar_t telnetOpt[512] = {0};          /* -t: telnet option */
    bool parallel = false;                 /* -Z: parallel transfers */
    long parallelMax = 0;                  /* --parallel-max */
    bool happyEyeballs = false;            /* --happy-eyeballs-timeout-ms */
    long happyEyeballsTimeout = 0;
    wchar_t dnsInterface[256] = {0};       /* --dns-interface */
    wchar_t dnsIpv4[64] = {0};             /* --dns-ipv4-addr */
    wchar_t dnsIpv6[64] = {0};             /* --dns-ipv6-addr */
    wchar_t dnsServers[512] = {0};         /* --dns-servers */
    bool dohInsecure = false;              /* --doh-insecure */
    wchar_t dohUrl[2048] = {0};            /* --doh-url */
    bool disallowUsernameInUrl = false;    /* --disallow-username-in-url */
    bool ftpSkipPasvIp = false;            /* --ftp-skip-pasv-ip */
    bool ftpSslCcc = false;                /* --ftp-ssl-ccc */
    wchar_t ftpSslCccMode[64] = {0};       /* --ftp-ssl-ccc-mode */
    bool ftpSslControl = false;            /* --ftp-ssl-control */
    wchar_t ftpAccount[256] = {0};         /* --ftp-account */
    wchar_t ftpAlternativeToUser[256] = {0}; /* --ftp-alternative-to-user */
    bool ftpCreateDirs = false;            /* --ftp-create-dirs */
    wchar_t ftpMethod[64] = {0};           /* --ftp-method */
    bool ftpPasv = false;                  /* --ftp-pasv */
    wchar_t ftpPort[256] = {0};            /* -P: ftp port */
    bool ftpPret = false;                  /* --ftp-pret */
    wchar_t engine[256] = {0};             /* --engine */
    wchar_t egdFile[MAX_PATH_LEN] = {0};   /* --egd-file */
    wchar_t crlFile[MAX_PATH_LEN] = {0};   /* --crlfile */
    bool crlf = false;                     /* --crlf */
    wchar_t configFile[MAX_PATH_LEN] = {0}; /* -K: config file */
    wchar_t connectTo[512] = {0};          /* --connect-to */
    long continueAt = 0;                   /* -C: continue-at */
    bool createFileMode = false;           /* --create-file-mode */
    long createFileModeVal = 0;
    wchar_t dataAscii[MAX_CMD_LEN] = {0};  /* --data-ascii */
    wchar_t dataBinary[MAX_CMD_LEN] = {0}; /* --data-binary */
    wchar_t dataUrlencode[MAX_CMD_LEN] = {0}; /* --data-urlencode */
    wchar_t delegation[64] = {0};          /* --delegation */
    bool disableEprt = false;              /* --disable-eprt */
    bool disableEpsv = false;              /* --disable-epsv */
    wchar_t etagCompare[MAX_PATH_LEN] = {0}; /* --etag-compare */
    wchar_t etagSave[MAX_PATH_LEN] = {0};  /* --etag-save */
    long expect100Timeout = 0;             /* --expect100-timeout */
    bool failEarly = false;                /* --fail-early */
    bool failWithBody = false;             /* --fail-with-body */
    bool followSpec = false;               /* --follow */
    wchar_t form[MAX_CMD_LEN] = {0};       /* -F: form data */
    bool formEscape = false;               /* --form-escape */
    wchar_t formString[MAX_CMD_LEN] = {0}; /* --form-string */
    wchar_t haproxyClientip[64] = {0};     /* --haproxy-clientip */
    bool haproxyProtocol = false;          /* --haproxy-protocol */
    wchar_t hostpubmd5[64] = {0};          /* --hostpubmd5 */
    wchar_t interface[256] = {0};          /* --interface */
    bool ipv4 = false, ipv6 = false;       /* -4, -6 */
    bool keepalive = false;                /* --keepalive */
    long keepaliveTime = 0;                /* --keepalive-time */
    wchar_t key[MAX_PATH_LEN] = {0};       /* --key */
    wchar_t keyType[64] = {0};             /* --key-type */
    bool krb4 = false;                     /* --krb4 */
    wchar_t krb4Level[64] = {0};
    bool libcurl = false;                  /* --libcurl */
    wchar_t libcurlFile[MAX_PATH_LEN] = {0};
    bool limitRate = false;                /* --limit-rate */
    long limitRateVal = 0;
    wchar_t localPort[64] = {0};           /* --local-port */
    bool locationTrusted = false;          /* --location-trusted */
    long maxFilesize = 0;                  /* --max-filesize */
    long maxRedirs = 0;                    /* --max-redirs */
    wchar_t metalink[MAX_PATH_LEN] = {0};  /* --metalink */
    bool negotiate = false;                /* --negotiate */
    bool netrcOptional = false;            /* --netrc-optional */
    wchar_t netrcFile[MAX_PATH_LEN] = {0}; /* --netrc-file */
    bool next = false;                     /* --next */
    bool noAlpn = false;                   /* --no-alpn */
    bool noKeepalive = false;              /* --no-keepalive */
    bool noNpn = false;                    /* --no-npn */
    bool noSessionid = false;              /* --no-sessionid */
    bool noproxy = false;                  /* --noproxy */
    wchar_t noproxyList[1024] = {0};
    bool oauth2Bearer = false;             /* --oauth2-bearer */
    wchar_t oauth2Token[512] = {0};
    wchar_t outputDir[MAX_PATH_LEN] = {0}; /* --output-dir */
    bool pathAsIs = false;                 /* --path-as-is */
    bool pinnedpubkey = false;             /* --pinnedpubkey */
    wchar_t pinnedpubkeyList[512] = {0};
    bool post301 = false, post302 = false, post303 = false; /* --post301/2/3 */
    bool preproxy = false;                 /* --preproxy */
    wchar_t preproxyUrl[2048] = {0};
    bool progressBar = false;              /* -#: progress bar */
    bool proto = false;                    /* --proto */
    wchar_t protoList[512] = {0};
    bool protoDefault = false;             /* --proto-default */
    wchar_t protoDefaultList[512] = {0};
    bool protoRedir = false;               /* --proto-redir */
    wchar_t protoRedirList[512] = {0};
    bool proxyAnyauth = false;             /* --proxy-anyauth */
    bool proxyBasic = false;               /* --proxy-basic */
    bool proxyDigest = false;              /* --proxy-digest */
    bool proxyNegotiate = false;           /* --proxy-negotiate */
    bool proxyNtlm = false;                /* --proxy-ntlm */
    wchar_t proxyCacert[MAX_PATH_LEN] = {0}; /* --proxy-cacert */
    wchar_t proxyCapath[MAX_PATH_LEN] = {0}; /* --proxy-capath */
    wchar_t proxyCert[MAX_PATH_LEN] = {0}; /* --proxy-cert */
    wchar_t proxyCertType[64] = {0};       /* --proxy-cert-type */
    wchar_t proxyCiphers[512] = {0};       /* --proxy-ciphers */
    wchar_t proxyCrlfile[MAX_PATH_LEN] = {0}; /* --proxy-crlfile */
    bool proxyInsecure = false;            /* --proxy-insecure */
    wchar_t proxyKey[MAX_PATH_LEN] = {0};  /* --proxy-key */
    wchar_t proxyKeyType[64] = {0};        /* --proxy-key-type */
    wchar_t proxyPass[512] = {0};          /* --proxy-pass */
    wchar_t proxyPinnedpubkey[512] = {0};  /* --proxy-pinnedpubkey */
    wchar_t proxyServiceName[256] = {0};   /* --proxy-service-name */
    bool proxySslAllowBeast = false;       /* --proxy-ssl-allow-beast */
    bool proxySslAutoClientCert = false;   /* --proxy-ssl-auto-client-cert */
    wchar_t proxyTls13Ciphers[512] = {0};  /* --proxy-tls13-ciphers */
    wchar_t proxyTlsauthtype[64] = {0};    /* --proxy-tlsauthtype */
    wchar_t proxyTlspassword[512] = {0};   /* --proxy-tlspassword */
    wchar_t proxyTlsuser[256] = {0};       /* --proxy-tlsuser */
    bool proxyTlsv1 = false;               /* --proxy-tlsv1 */
    bool proxyTlsv11 = false;              /* --proxy-tlsv1.1 */
    bool proxyTlsv12 = false;              /* --proxy-tlsv1.2 */
    bool proxyTlsv13 = false;              /* --proxy-tlsv1.3 */
    wchar_t proxyUserPwd[512] = {0};       /* --proxy-user */
    bool proxy1 = false;                   /* --proxy1.0 */
    wchar_t proxy1Url[2048] = {0};
    bool randomFile = false;               /* --random-file */
    wchar_t randomFilePath[MAX_PATH_LEN] = {0};
    bool raw = false;                      /* --raw */
    bool remoteNameAll = false;            /* --remote-name-all */
    bool requestTarget = false;            /* --request-target */
    wchar_t requestTargetPath[2048] = {0};
    bool resolve = false;                  /* --resolve */
    wchar_t resolveList[1024] = {0};
    bool retry = false;                    /* --retry */
    long retryCount = 0;
    long retryDelay = 0;                   /* --retry-delay */
    long retryMaxTime = 0;                 /* --retry-max-time */
    bool saslAuthzid = false;              /* --sasl-authzid */
    wchar_t saslAuthzidVal[256] = {0};
    bool saslIr = false;                   /* --sasl-ir */
    bool serviceName = false;              /* --service-name */
    wchar_t serviceNameVal[256] = {0};
    bool socks4 = false, socks4a = false, socks5 = false, socks5Hostname = false; /* SOCKS */
    wchar_t socksProxy[2048] = {0};
    bool socks5Basic = false;              /* --socks5-basic */
    bool socks5Gssapi = false;             /* --socks5-gssapi */
    wchar_t socks5GssapiNec[64] = {0};     /* --socks5-gssapi-nec */
    wchar_t socks5GssapiService[256] = {0}; /* --socks5-gssapi-service */
    bool ssl = false;                      /* --ssl */
    bool sslAllowBeast = false;            /* --ssl-allow-beast */
    bool sslAutoClientCert = false;        /* --ssl-auto-client-cert */
    bool sslNoRevoke = false;              /* --ssl-no-revoke */
    bool sslRevokeBestEffort = false;      /* --ssl-revoke-best-effort */
    bool sslv2_ = false, sslv3_ = false;   /* --sslv2, --sslv3 */
    bool stderrRedirect = false;             /* --stderr */
    wchar_t stderrFile[MAX_PATH_LEN] = {0};
    bool styledOutput = false;             /* --styled-output */
    bool suppressConnectHeaders = false;   /* --suppress-connect-headers */
    bool tcpFastopen = false;              /* --tcp-fastopen */
    bool tcpNodelay = false;               /* --tcp-nodelay */
    bool telnet = false;                   /* --telnet */
    wchar_t telnetOptions[512] = {0};
    bool tftpBlksize = false;              /* --tftp-blksize */
    long tftpBlksizeVal = 0;
    bool tftpNoOptions = false;            /* --tftp-no-options */
    bool timeCond_ = false;                /* --time-cond */
    wchar_t timeCondVal[256] = {0};
    bool tlsMax = false;                   /* --tls-max */
    wchar_t tlsMaxVersion[64] = {0};
    bool tls13Ciphers = false;             /* --tls13-ciphers */
    wchar_t tls13CiphersList[512] = {0};
    bool tlsauthtype = false;              /* --tlsauthtype */
    wchar_t tlsauthtypeVal[64] = {0};
    bool tlspassword = false;              /* --tlspassword */
    wchar_t tlspasswordVal[512] = {0};
    bool tlsuser = false;                  /* --tlsuser */
    wchar_t tlsuserVal[256] = {0};
    bool tlsv1_ = false, tlsv11_ = false, tlsv12_ = false, tlsv13_ = false; /* TLS */
    bool trEncoding = false;               /* --tr-encoding */
    bool trace = false;                    /* --trace */
    wchar_t traceFile[MAX_PATH_LEN] = {0};
    bool traceAscii = false;               /* --trace-ascii */
    wchar_t traceAsciiFile[MAX_PATH_LEN] = {0};
    bool traceTime = false;                /* --trace-time */
    bool unixSocket = false;               /* --unix-socket */
    wchar_t unixSocketPath[MAX_PATH_LEN] = {0};
    bool upload = false;                   /* --upload */
    wchar_t uploadFlags[256] = {0};
    bool urlFlag = false;                    /* --url */
    wchar_t urlVal[2048] = {0};
    bool useAscii_ = false;                  /* --use-ascii */
    bool userFlag = false;                   /* --user */
    wchar_t userVal[512] = {0};
    bool userAgentFlag = false;              /* --user-agent */
    wchar_t userAgentVal[512] = {0};
    bool verbose_ = false;                   /* --verbose */
    bool version = false;                    /* --version */
    bool writeOut_ = false;                  /* --write-out */
    wchar_t writeOutVal[1024] = {0};
    bool xattr = false;                      /* --xattr */
    bool xml = false;                        /* --xml */

    /* Suppress unused variable warnings for parsed-but-not-yet-implemented options */
    (void)anyAuth; (void)basicAuth; (void)certStatus; (void)continueAt; (void)createFileMode;
    (void)createFileModeVal; (void)crlf; (void)digestAuth; (void)disableCurlrc; (void)disableEprt;
    (void)disableEpsv; (void)disallowUsernameInUrl; (void)dohInsecure; (void)expect100Timeout;
    (void)failEarly; (void)failWithBody; (void)falseStart; (void)followRedirects; (void)followSpec;
    (void)formEscape; (void)ftpCreateDirs; (void)ftpPasv; (void)ftpPret; (void)ftpSkipPasvIp;
    (void)ftpSslCcc; (void)ftpSslControl; (void)globOff; (void)happyEyeballs; (void)happyEyeballsTimeout;
    (void)haproxyProtocol; (void)helpOnly; (void)ipv4; (void)ipv6; (void)junkSessionCookies;
    (void)keepalive; (void)keepaliveTime; (void)krb4; (void)libcurl; (void)limitRate;
    (void)limitRateVal; (void)listOnly; (void)locationTrusted; (void)manual; (void)maxFilesize;
    (void)maxRedirs; (void)negotiate; (void)negotiateAuth; (void)netrc; (void)netrcOptional;
    (void)next; (void)noAlpn; (void)noBuffer; (void)noKeepalive; (void)noNpn; (void)noproxy;
    (void)noSessionid; (void)ntlmAuth; (void)oauth2Bearer; (void)parallel; (void)parallelMax;
    (void)pathAsIs; (void)pinnedpubkey; (void)post301; (void)post302; (void)post303;
    (void)preproxy; (void)progressBar; (void)proto; (void)protoDefault; (void)protoRedir;
    (void)proxy1; (void)proxyAnyauth; (void)proxyBasic; (void)proxyDigest; (void)proxyInsecure;
    (void)proxyNegotiate; (void)proxyNtlm; (void)proxySslAllowBeast; (void)proxySslAutoClientCert;
    (void)proxyTlsv1; (void)proxyTlsv11; (void)proxyTlsv12; (void)proxyTlsv13; (void)proxyTunnel;
    (void)randomFile; (void)raw; (void)remoteNameAll; (void)requestTarget; (void)resolve;
    (void)retry; (void)retryCount; (void)retryDelay; (void)retryMaxTime; (void)saslAuthzid;
    (void)saslIr; (void)serviceName; (void)socks4; (void)socks4a; (void)socks5; (void)socks5Basic;
    (void)socks5Gssapi; (void)socks5Hostname; (void)speedLimit; (void)speedTime; (void)ssl;
    (void)sslAllowBeast; (void)sslAutoClientCert; (void)sslNoRevoke; (void)sslRevokeBestEffort;
    (void)sslv2; (void)sslv2_; (void)sslv3; (void)sslv3_; (void)stderrRedirect; (void)styledOutput;
    (void)suppressConnectHeaders; (void)tcpFastopen; (void)tcpNodelay; (void)telnet; (void)tftpBlksize;
    (void)tftpBlksizeVal; (void)tftpNoOptions; (void)timeCond_; (void)tls13Ciphers; (void)tlsauthtype;
    (void)tlsMax; (void)tlspassword; (void)tlsuser; (void)tlsv1; (void)tlsv1_; (void)tlsv11;
    (void)tlsv11_; (void)tlsv12; (void)tlsv12_; (void)tlsv13; (void)tlsv13_; (void)trace;
    (void)traceAscii; (void)traceTime; (void)trEncoding; (void)unixSocket; (void)upload;
    (void)urlFlag; (void)useAscii; (void)useAscii_; (void)useGet; (void)userFlag; (void)verbose_;
    (void)version; (void)versionOnly; (void)writeOut_; (void)xattr; (void)xml;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (wcscmp(token, L"-o") == 0 || wcscmp(token, L"--output") == 0) {
            if (!ReadTokenEx(&cursor, outPath, _countof(outPath), true)) {
                wprintf(L"Error: -o requires an output filename.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-O") == 0 || wcscmp(token, L"--remote-name") == 0) {
            autoOutName = true;
        } else if (wcscmp(token, L"-X") == 0 || wcscmp(token, L"--request") == 0) {
            if (!ReadTokenEx(&cursor, method, _countof(method), true)) {
                wprintf(L"Error: -X requires an HTTP method.\n");
                return 1;
            }
            /* WinINet requires uppercase HTTP verbs */
            for (wchar_t *m = method; *m; m++) *m = (wchar_t)towupper(*m);
            methodExplicit = true;
        } else if (wcscmp(token, L"-d") == 0 || wcscmp(token, L"--data") == 0 || wcscmp(token, L"--data-raw") == 0) {
            if (!ReadTokenEx(&cursor, postDataW, _countof(postDataW), true)) {
                wprintf(L"Error: -d requires request body data.\n");
                return 1;
            }
            hasPostData = true;
            if (!methodExplicit) wcscpy_s(method, _countof(method), L"POST");
        } else if (wcscmp(token, L"-H") == 0 || wcscmp(token, L"--header") == 0) {
            wchar_t hdr[1024];
            if (!ReadTokenEx(&cursor, hdr, _countof(hdr), true)) {
                wprintf(L"Error: -H requires a header string.\n");
                return 1;
            }
            if (wcslen(customHeaders) + wcslen(hdr) + 3 < _countof(customHeaders)) {
                wcscat_s(customHeaders, _countof(customHeaders), hdr);
                wcscat_s(customHeaders, _countof(customHeaders), L"\r\n");
            }
        } else if (wcscmp(token, L"-I") == 0 || wcscmp(token, L"--head") == 0) {
            headOnly = true;
            includeHeaders = true;
            if (!methodExplicit) wcscpy_s(method, _countof(method), L"HEAD");
        } else if (wcscmp(token, L"-i") == 0 || wcscmp(token, L"--include") == 0) {
            includeHeaders = true;
        } else if (wcscmp(token, L"-s") == 0 || wcscmp(token, L"--silent") == 0 || wcscmp(token, L"-sS") == 0) {
            silent = true;
            showProgress = false;
        } else if (wcscmp(token, L"-v") == 0 || wcscmp(token, L"--verbose") == 0) {
            verbose = true;
        } else if (wcscmp(token, L"--no-progress") == 0) {
            showProgress = false;
            showProgress = false;
        } else if (wcscmp(token, L"-k") == 0 || wcscmp(token, L"--insecure") == 0) {
            insecure = true;
        } else if (wcscmp(token, L"-L") == 0 || wcscmp(token, L"--location") == 0) {
            followRedirects = true;
            /* WinINet only follows redirects within the same protocol scheme.
               For HTTP->HTTPS or HTTPS->HTTP, we must handle manually. */
        } else if (wcscmp(token, L"-f") == 0 || wcscmp(token, L"--fail") == 0) {
            failOnError = true;
        } else if (wcscmp(token, L"-S") == 0 || wcscmp(token, L"--show-error") == 0) {
            showError = true;
        } else if (wcscmp(token, L"-R") == 0 || wcscmp(token, L"--remote-time") == 0) {
            remoteTime = true;
        } else if (wcscmp(token, L"-J") == 0 || wcscmp(token, L"--remote-header-name") == 0) {
            remoteHeaderName = true;
        } else if (wcscmp(token, L"-m") == 0 || wcscmp(token, L"--max-time") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: -m requires a timeout in seconds.\n");
                return 1;
            }
            maxTime = _wtol(token);
        } else if (wcscmp(token, L"--connect-timeout") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --connect-timeout requires a timeout in seconds.\n");
                return 1;
            }
            connectTimeout = _wtol(token);
        } else if (wcscmp(token, L"-c") == 0 || wcscmp(token, L"--cookie-jar") == 0) {
            if (!ReadTokenEx(&cursor, cookieJar, _countof(cookieJar), true)) {
                wprintf(L"Error: -c requires a cookie jar filename.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-b") == 0 || wcscmp(token, L"--cookie") == 0) {
            if (!ReadTokenEx(&cursor, cookieData, _countof(cookieData), true)) {
                wprintf(L"Error: -b requires cookie data or filename.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-D") == 0 || wcscmp(token, L"--dump-header") == 0) {
            if (!ReadTokenEx(&cursor, dumpHeader, _countof(dumpHeader), true)) {
                wprintf(L"Error: -D requires a header dump filename.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-e") == 0 || wcscmp(token, L"--referer") == 0) {
            if (!ReadTokenEx(&cursor, referer, _countof(referer), true)) {
                wprintf(L"Error: -e requires a referer URL.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-C") == 0 || wcscmp(token, L"--continue-at") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: -C requires offset or '-' for auto resume.\n");
                return 1;
            }
            if (wcscmp(token, L"-") == 0) {
                continueAt = -1;
            } else {
                continueAt = _wtoi64(token);
            }
        } else if (wcscmp(token, L"-r") == 0 || wcscmp(token, L"--range") == 0) {
            if (!ReadTokenEx(&cursor, range, _countof(range), true)) {
                wprintf(L"Error: -r requires a byte range (e.g. 0-1023).\n");
                return 1;
            }
        } else if (wcscmp(token, L"-u") == 0 || wcscmp(token, L"--user") == 0) {
            if (!ReadTokenEx(&cursor, userPass, _countof(userPass), true)) {
                wprintf(L"Error: -u requires user:password.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-x") == 0 || wcscmp(token, L"--proxy") == 0) {
            if (!ReadTokenEx(&cursor, proxy, _countof(proxy), true)) {
                wprintf(L"Error: -x requires a proxy URL.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-U") == 0 || wcscmp(token, L"--proxy-user") == 0) {
            if (!ReadTokenEx(&cursor, proxyUser, _countof(proxyUser), true)) {
                wprintf(L"Error: -U requires proxy user:password.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-G") == 0 || wcscmp(token, L"--get") == 0) {
            useGet = true;
        } else if (wcscmp(token, L"-a") == 0 || wcscmp(token, L"--append") == 0) {
            appendMode = true;
        } else if (wcscmp(token, L"-T") == 0 || wcscmp(token, L"--upload-file") == 0) {
            if (!ReadTokenEx(&cursor, uploadFile, _countof(uploadFile), true)) {
                wprintf(L"Error: -T requires an upload filename.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-l") == 0 || wcscmp(token, L"--list-only") == 0) {
            listOnly = true;
        } else if (wcscmp(token, L"-B") == 0 || wcscmp(token, L"--use-ascii") == 0) {
            useAscii = true;
        } else if (wcscmp(token, L"-z") == 0 || wcscmp(token, L"--time-cond") == 0) {
            if (!ReadTokenEx(&cursor, timeCond, _countof(timeCond), true)) {
                wprintf(L"Error: -z requires a time condition.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-Y") == 0 || wcscmp(token, L"--speed-limit") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: -Y requires a speed limit.\n");
                return 1;
            }
            speedLimit = _wtol(token);
        } else if (wcscmp(token, L"-y") == 0 || wcscmp(token, L"--speed-time") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: -y requires a speed time.\n");
                return 1;
            }
            speedTime = _wtol(token);
        } else if (wcscmp(token, L"-N") == 0 || wcscmp(token, L"--no-buffer") == 0) {
            noBuffer = true;
        } else if (wcscmp(token, L"-g") == 0 || wcscmp(token, L"--globoff") == 0) {
            globOff = true;
        } else if (wcscmp(token, L"-q") == 0 || wcscmp(token, L"--disable") == 0) {
            disableCurlrc = true;
        } else if (wcscmp(token, L"-j") == 0 || wcscmp(token, L"--junk-session-cookies") == 0) {
            junkSessionCookies = true;
        } else if (wcscmp(token, L"--create-dirs") == 0) {
            createDirs = true;
        } else if (wcscmp(token, L"--compressed") == 0) {
            compressed = true;
        } else if (wcscmp(token, L"--anyauth") == 0) {
            anyAuth = true;
        } else if (wcscmp(token, L"--basic") == 0) {
            basicAuth = true;
        } else if (wcscmp(token, L"--digest") == 0) {
            digestAuth = true;
        } else if (wcscmp(token, L"--ntlm") == 0) {
            ntlmAuth = true;
        } else if (wcscmp(token, L"--negotiate") == 0) {
            negotiateAuth = true;
        } else if (wcscmp(token, L"--cacert") == 0) {
            if (!ReadTokenEx(&cursor, caCert, _countof(caCert), true)) {
                wprintf(L"Error: --cacert requires a CA certificate file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--capath") == 0) {
            if (!ReadTokenEx(&cursor, caPath, _countof(caPath), true)) {
                wprintf(L"Error: --capath requires a CA directory.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-E") == 0 || wcscmp(token, L"--cert") == 0) {
            if (!ReadTokenEx(&cursor, clientCert, _countof(clientCert), true)) {
                wprintf(L"Error: -E requires a client certificate file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--cert-type") == 0) {
            if (!ReadTokenEx(&cursor, certType, _countof(certType), true)) {
                wprintf(L"Error: --cert-type requires a certificate type.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ciphers") == 0) {
            if (!ReadTokenEx(&cursor, ciphers, _countof(ciphers), true)) {
                wprintf(L"Error: --ciphers requires a cipher list.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--curves") == 0) {
            if (!ReadTokenEx(&cursor, curves, _countof(curves), true)) {
                wprintf(L"Error: --curves requires a curve list.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--cert-status") == 0) {
            certStatus = true;
        } else if (wcscmp(token, L"--false-start") == 0) {
            falseStart = true;
        } else if (wcscmp(token, L"--tlsv1") == 0) {
            tlsv1 = true;
        } else if (wcscmp(token, L"--tlsv1.1") == 0) {
            tlsv11 = true;
        } else if (wcscmp(token, L"--tlsv1.2") == 0) {
            tlsv12 = true;
        } else if (wcscmp(token, L"--tlsv1.3") == 0) {
            tlsv13 = true;
        } else if (wcscmp(token, L"--sslv2") == 0) {
            sslv2 = true;
        } else if (wcscmp(token, L"--sslv3") == 0) {
            sslv3 = true;
        } else if (wcscmp(token, L"-w") == 0 || wcscmp(token, L"--write-out") == 0) {
            if (!ReadTokenEx(&cursor, writeOut, _countof(writeOut), true)) {
                wprintf(L"Error: -w requires a write-out format.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-V") == 0 || wcscmp(token, L"--version") == 0) {
            versionOnly = true;
        } else if (wcscmp(token, L"-h") == 0) {
            helpOnly = true;
            helpSubject[0] = L'\0';
        } else if (wcscmp(token, L"--help") == 0) {
            helpOnly = true;
            helpSubject[0] = L'\0';
            wchar_t *peek = cursor;
            wchar_t subj[256];
            if (ReadTokenEx(&peek, subj, _countof(subj), true) && subj[0] != L'-') {
                ReadTokenEx(&cursor, helpSubject, _countof(helpSubject), true);
            }
        } else if (wcscmp(token, L"-M") == 0 || wcscmp(token, L"--manual") == 0) {
            manual = true;
        } else if (wcscmp(token, L"-n") == 0 || wcscmp(token, L"--netrc") == 0) {
            netrc = true;
        } else if (wcscmp(token, L"-p") == 0 || wcscmp(token, L"--proxytunnel") == 0) {
            proxyTunnel = true;
        } else if (wcscmp(token, L"-Q") == 0 || wcscmp(token, L"--quote") == 0) {
            if (!ReadTokenEx(&cursor, quoteCmd, _countof(quoteCmd), true)) {
                wprintf(L"Error: -Q requires a quote command.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-t") == 0 || wcscmp(token, L"--telnet-option") == 0) {
            if (!ReadTokenEx(&cursor, telnetOpt, _countof(telnetOpt), true)) {
                wprintf(L"Error: -t requires a telnet option.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-Z") == 0 || wcscmp(token, L"--parallel") == 0) {
            parallel = true;
        } else if (wcscmp(token, L"--parallel-max") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --parallel-max requires a number.\n");
                return 1;
            }
            parallelMax = _wtol(token);
        } else if (wcscmp(token, L"--happy-eyeballs-timeout-ms") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --happy-eyeballs-timeout-ms requires a timeout.\n");
                return 1;
            }
            happyEyeballsTimeout = _wtol(token);
            happyEyeballs = true;
        } else if (wcscmp(token, L"--dns-interface") == 0) {
            if (!ReadTokenEx(&cursor, dnsInterface, _countof(dnsInterface), true)) {
                wprintf(L"Error: --dns-interface requires an interface.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--dns-ipv4-addr") == 0) {
            if (!ReadTokenEx(&cursor, dnsIpv4, _countof(dnsIpv4), true)) {
                wprintf(L"Error: --dns-ipv4-addr requires an IPv4 address.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--dns-ipv6-addr") == 0) {
            if (!ReadTokenEx(&cursor, dnsIpv6, _countof(dnsIpv6), true)) {
                wprintf(L"Error: --dns-ipv6-addr requires an IPv6 address.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--dns-servers") == 0) {
            if (!ReadTokenEx(&cursor, dnsServers, _countof(dnsServers), true)) {
                wprintf(L"Error: --dns-servers requires DNS server addresses.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--doh-insecure") == 0) {
            dohInsecure = true;
        } else if (wcscmp(token, L"--doh-url") == 0) {
            if (!ReadTokenEx(&cursor, dohUrl, _countof(dohUrl), true)) {
                wprintf(L"Error: --doh-url requires a DoH URL.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--disallow-username-in-url") == 0) {
            disallowUsernameInUrl = true;
        } else if (wcscmp(token, L"--ftp-skip-pasv-ip") == 0) {
            ftpSkipPasvIp = true;
        } else if (wcscmp(token, L"--ftp-ssl-ccc") == 0) {
            ftpSslCcc = true;
        } else if (wcscmp(token, L"--ftp-ssl-ccc-mode") == 0) {
            if (!ReadTokenEx(&cursor, ftpSslCccMode, _countof(ftpSslCccMode), true)) {
                wprintf(L"Error: --ftp-ssl-ccc-mode requires a mode.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ftp-ssl-control") == 0) {
            ftpSslControl = true;
        } else if (wcscmp(token, L"--ftp-account") == 0) {
            if (!ReadTokenEx(&cursor, ftpAccount, _countof(ftpAccount), true)) {
                wprintf(L"Error: --ftp-account requires an account.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ftp-alternative-to-user") == 0) {
            if (!ReadTokenEx(&cursor, ftpAlternativeToUser, _countof(ftpAlternativeToUser), true)) {
                wprintf(L"Error: --ftp-alternative-to-user requires a command.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ftp-create-dirs") == 0) {
            ftpCreateDirs = true;
        } else if (wcscmp(token, L"--ftp-method") == 0) {
            if (!ReadTokenEx(&cursor, ftpMethod, _countof(ftpMethod), true)) {
                wprintf(L"Error: --ftp-method requires a method.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ftp-pasv") == 0) {
            ftpPasv = true;
        } else if (wcscmp(token, L"-P") == 0 || wcscmp(token, L"--ftp-port") == 0) {
            if (!ReadTokenEx(&cursor, ftpPort, _countof(ftpPort), true)) {
                wprintf(L"Error: -P requires an FTP port address.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ftp-pret") == 0) {
            ftpPret = true;
        } else if (wcscmp(token, L"--engine") == 0) {
            if (!ReadTokenEx(&cursor, engine, _countof(engine), true)) {
                wprintf(L"Error: --engine requires a crypto engine.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--egd-file") == 0) {
            if (!ReadTokenEx(&cursor, egdFile, _countof(egdFile), true)) {
                wprintf(L"Error: --egd-file requires an EGD socket path.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--crlfile") == 0) {
            if (!ReadTokenEx(&cursor, crlFile, _countof(crlFile), true)) {
                wprintf(L"Error: --crlfile requires a CRL file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--crlf") == 0) {
            crlf = true;
        } else if (wcscmp(token, L"-K") == 0 || wcscmp(token, L"--config") == 0) {
            if (!ReadTokenEx(&cursor, configFile, _countof(configFile), true)) {
                wprintf(L"Error: -K requires a config file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--connect-to") == 0) {
            if (!ReadTokenEx(&cursor, connectTo, _countof(connectTo), true)) {
                wprintf(L"Error: --connect-to requires a host mapping.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-C") == 0 || wcscmp(token, L"--continue-at") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: -C requires an offset.\n");
                return 1;
            }
            continueAt = _wtol(token);
        } else if (wcscmp(token, L"--create-file-mode") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --create-file-mode requires a mode.\n");
                return 1;
            }
            createFileModeVal = _wtol(token);
            createFileMode = true;
        } else if (wcscmp(token, L"--data-ascii") == 0) {
            if (!ReadTokenEx(&cursor, dataAscii, _countof(dataAscii), true)) {
                wprintf(L"Error: --data-ascii requires data.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--data-binary") == 0) {
            if (!ReadTokenEx(&cursor, dataBinary, _countof(dataBinary), true)) {
                wprintf(L"Error: --data-binary requires data.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--data-urlencode") == 0) {
            if (!ReadTokenEx(&cursor, dataUrlencode, _countof(dataUrlencode), true)) {
                wprintf(L"Error: --data-urlencode requires data.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--delegation") == 0) {
            if (!ReadTokenEx(&cursor, delegation, _countof(delegation), true)) {
                wprintf(L"Error: --delegation requires a level.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--disable-eprt") == 0) {
            disableEprt = true;
        } else if (wcscmp(token, L"--disable-epsv") == 0) {
            disableEpsv = true;
        } else if (wcscmp(token, L"--etag-compare") == 0) {
            if (!ReadTokenEx(&cursor, etagCompare, _countof(etagCompare), true)) {
                wprintf(L"Error: --etag-compare requires a file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--etag-save") == 0) {
            if (!ReadTokenEx(&cursor, etagSave, _countof(etagSave), true)) {
                wprintf(L"Error: --etag-save requires a file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--expect100-timeout") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --expect100-timeout requires a timeout.\n");
                return 1;
            }
            expect100Timeout = _wtol(token);
        } else if (wcscmp(token, L"--fail-early") == 0) {
            failEarly = true;
        } else if (wcscmp(token, L"--fail-with-body") == 0) {
            failWithBody = true;
        } else if (wcscmp(token, L"--follow") == 0) {
            followSpec = true;
        } else if (wcscmp(token, L"-F") == 0 || wcscmp(token, L"--form") == 0) {
            if (!ReadTokenEx(&cursor, form, _countof(form), true)) {
                wprintf(L"Error: -F requires form data.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--form-escape") == 0) {
            formEscape = true;
        } else if (wcscmp(token, L"--form-string") == 0) {
            if (!ReadTokenEx(&cursor, formString, _countof(formString), true)) {
                wprintf(L"Error: --form-string requires form data.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--haproxy-clientip") == 0) {
            if (!ReadTokenEx(&cursor, haproxyClientip, _countof(haproxyClientip), true)) {
                wprintf(L"Error: --haproxy-clientip requires an IP.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--haproxy-protocol") == 0) {
            haproxyProtocol = true;
        } else if (wcscmp(token, L"--hostpubmd5") == 0) {
            if (!ReadTokenEx(&cursor, hostpubmd5, _countof(hostpubmd5), true)) {
                wprintf(L"Error: --hostpubmd5 requires an MD5 hash.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--interface") == 0) {
            if (!ReadTokenEx(&cursor, interface, _countof(interface), true)) {
                wprintf(L"Error: --interface requires an interface.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-4") == 0 || wcscmp(token, L"--ipv4") == 0) {
            ipv4 = true;
        } else if (wcscmp(token, L"-6") == 0 || wcscmp(token, L"--ipv6") == 0) {
            ipv6 = true;
        } else if (wcscmp(token, L"--keepalive") == 0) {
            keepalive = true;
        } else if (wcscmp(token, L"--keepalive-time") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --keepalive-time requires a time.\n");
                return 1;
            }
            keepaliveTime = _wtol(token);
        } else if (wcscmp(token, L"--key") == 0) {
            if (!ReadTokenEx(&cursor, key, _countof(key), true)) {
                wprintf(L"Error: --key requires a key file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--key-type") == 0) {
            if (!ReadTokenEx(&cursor, keyType, _countof(keyType), true)) {
                wprintf(L"Error: --key-type requires a key type.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--krb4") == 0) {
            if (!ReadTokenEx(&cursor, krb4Level, _countof(krb4Level), true)) {
                wprintf(L"Error: --krb4 requires a level.\n");
                return 1;
            }
            krb4 = true;
        } else if (wcscmp(token, L"--libcurl") == 0) {
            if (!ReadTokenEx(&cursor, libcurlFile, _countof(libcurlFile), true)) {
                wprintf(L"Error: --libcurl requires a file.\n");
                return 1;
            }
            libcurl = true;
        } else if (wcscmp(token, L"--limit-rate") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --limit-rate requires a rate.\n");
                return 1;
            }
            limitRateVal = _wtol(token);
            limitRate = true;
        } else if (wcscmp(token, L"--local-port") == 0) {
            if (!ReadTokenEx(&cursor, localPort, _countof(localPort), true)) {
                wprintf(L"Error: --local-port requires a port.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--location-trusted") == 0) {
            locationTrusted = true;
        } else if (wcscmp(token, L"--max-filesize") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --max-filesize requires a size.\n");
                return 1;
            }
            maxFilesize = _wtol(token);
        } else if (wcscmp(token, L"--max-redirs") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --max-redirs requires a number.\n");
                return 1;
            }
            maxRedirs = _wtol(token);
        } else if (wcscmp(token, L"--metalink") == 0) {
            if (!ReadTokenEx(&cursor, metalink, _countof(metalink), true)) {
                wprintf(L"Error: --metalink requires a file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--negotiate") == 0) {
            negotiate = true;
        } else if (wcscmp(token, L"--netrc-optional") == 0) {
            netrcOptional = true;
        } else if (wcscmp(token, L"--netrc-file") == 0) {
            if (!ReadTokenEx(&cursor, netrcFile, _countof(netrcFile), true)) {
                wprintf(L"Error: --netrc-file requires a file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--next") == 0) {
            next = true;
        } else if (wcscmp(token, L"--no-alpn") == 0) {
            noAlpn = true;
        } else if (wcscmp(token, L"--no-keepalive") == 0) {
            noKeepalive = true;
        } else if (wcscmp(token, L"--no-npn") == 0) {
            noNpn = true;
        } else if (wcscmp(token, L"--no-sessionid") == 0) {
            noSessionid = true;
        } else if (wcscmp(token, L"--noproxy") == 0) {
            if (!ReadTokenEx(&cursor, noproxyList, _countof(noproxyList), true)) {
                wprintf(L"Error: --noproxy requires a no-proxy list.\n");
                return 1;
            }
            noproxy = true;
        } else if (wcscmp(token, L"--oauth2-bearer") == 0) {
            if (!ReadTokenEx(&cursor, oauth2Token, _countof(oauth2Token), true)) {
                wprintf(L"Error: --oauth2-bearer requires a token.\n");
                return 1;
            }
            oauth2Bearer = true;
        } else if (wcscmp(token, L"--output-dir") == 0) {
            if (!ReadTokenEx(&cursor, outputDir, _countof(outputDir), true)) {
                wprintf(L"Error: --output-dir requires a directory.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--path-as-is") == 0) {
            pathAsIs = true;
        } else if (wcscmp(token, L"--pinnedpubkey") == 0) {
            if (!ReadTokenEx(&cursor, pinnedpubkeyList, _countof(pinnedpubkeyList), true)) {
                wprintf(L"Error: --pinnedpubkey requires a public key.\n");
                return 1;
            }
            pinnedpubkey = true;
        } else if (wcscmp(token, L"--post301") == 0) {
            post301 = true;
        } else if (wcscmp(token, L"--post302") == 0) {
            post302 = true;
        } else if (wcscmp(token, L"--post303") == 0) {
            post303 = true;
        } else if (wcscmp(token, L"--preproxy") == 0) {
            if (!ReadTokenEx(&cursor, preproxyUrl, _countof(preproxyUrl), true)) {
                wprintf(L"Error: --preproxy requires a proxy URL.\n");
                return 1;
            }
            preproxy = true;
        } else if (wcscmp(token, L"-#") == 0 || wcscmp(token, L"--progress-bar") == 0) {
            progressBar = true;
        } else if (wcscmp(token, L"--proto") == 0) {
            if (!ReadTokenEx(&cursor, protoList, _countof(protoList), true)) {
                wprintf(L"Error: --proto requires a protocol list.\n");
                return 1;
            }
            proto = true;
        } else if (wcscmp(token, L"--proto-default") == 0) {
            if (!ReadTokenEx(&cursor, protoDefaultList, _countof(protoDefaultList), true)) {
                wprintf(L"Error: --proto-default requires a protocol list.\n");
                return 1;
            }
            protoDefault = true;
        } else if (wcscmp(token, L"--proto-redir") == 0) {
            if (!ReadTokenEx(&cursor, protoRedirList, _countof(protoRedirList), true)) {
                wprintf(L"Error: --proto-redir requires a protocol list.\n");
                return 1;
            }
            protoRedir = true;
        } else if (wcscmp(token, L"--proxy-anyauth") == 0) {
            proxyAnyauth = true;
        } else if (wcscmp(token, L"--proxy-basic") == 0) {
            proxyBasic = true;
        } else if (wcscmp(token, L"--proxy-digest") == 0) {
            proxyDigest = true;
        } else if (wcscmp(token, L"--proxy-negotiate") == 0) {
            proxyNegotiate = true;
        } else if (wcscmp(token, L"--proxy-ntlm") == 0) {
            proxyNtlm = true;
        } else if (wcscmp(token, L"--proxy-cacert") == 0) {
            if (!ReadTokenEx(&cursor, proxyCacert, _countof(proxyCacert), true)) {
                wprintf(L"Error: --proxy-cacert requires a CA certificate file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-capath") == 0) {
            if (!ReadTokenEx(&cursor, proxyCapath, _countof(proxyCapath), true)) {
                wprintf(L"Error: --proxy-capath requires a CA directory.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-cert") == 0) {
            if (!ReadTokenEx(&cursor, proxyCert, _countof(proxyCert), true)) {
                wprintf(L"Error: --proxy-cert requires a client certificate file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-cert-type") == 0) {
            if (!ReadTokenEx(&cursor, proxyCertType, _countof(proxyCertType), true)) {
                wprintf(L"Error: --proxy-cert-type requires a certificate type.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-ciphers") == 0) {
            if (!ReadTokenEx(&cursor, proxyCiphers, _countof(proxyCiphers), true)) {
                wprintf(L"Error: --proxy-ciphers requires a cipher list.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-crlfile") == 0) {
            if (!ReadTokenEx(&cursor, proxyCrlfile, _countof(proxyCrlfile), true)) {
                wprintf(L"Error: --proxy-crlfile requires a CRL file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-insecure") == 0) {
            proxyInsecure = true;
        } else if (wcscmp(token, L"--proxy-key") == 0) {
            if (!ReadTokenEx(&cursor, proxyKey, _countof(proxyKey), true)) {
                wprintf(L"Error: --proxy-key requires a key file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-key-type") == 0) {
            if (!ReadTokenEx(&cursor, proxyKeyType, _countof(proxyKeyType), true)) {
                wprintf(L"Error: --proxy-key-type requires a key type.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-pass") == 0) {
            if (!ReadTokenEx(&cursor, proxyPass, _countof(proxyPass), true)) {
                wprintf(L"Error: --proxy-pass requires a password.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-pinnedpubkey") == 0) {
            if (!ReadTokenEx(&cursor, proxyPinnedpubkey, _countof(proxyPinnedpubkey), true)) {
                wprintf(L"Error: --proxy-pinnedpubkey requires a public key.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-service-name") == 0) {
            if (!ReadTokenEx(&cursor, proxyServiceName, _countof(proxyServiceName), true)) {
                wprintf(L"Error: --proxy-service-name requires a service name.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-ssl-allow-beast") == 0) {
            proxySslAllowBeast = true;
        } else if (wcscmp(token, L"--proxy-ssl-auto-client-cert") == 0) {
            proxySslAutoClientCert = true;
        } else if (wcscmp(token, L"--proxy-tls13-ciphers") == 0) {
            if (!ReadTokenEx(&cursor, proxyTls13Ciphers, _countof(proxyTls13Ciphers), true)) {
                wprintf(L"Error: --proxy-tls13-ciphers requires a cipher list.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-tlsauthtype") == 0) {
            if (!ReadTokenEx(&cursor, proxyTlsauthtype, _countof(proxyTlsauthtype), true)) {
                wprintf(L"Error: --proxy-tlsauthtype requires an auth type.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-tlspassword") == 0) {
            if (!ReadTokenEx(&cursor, proxyTlspassword, _countof(proxyTlspassword), true)) {
                wprintf(L"Error: --proxy-tlspassword requires a password.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-tlsuser") == 0) {
            if (!ReadTokenEx(&cursor, proxyTlsuser, _countof(proxyTlsuser), true)) {
                wprintf(L"Error: --proxy-tlsuser requires a user.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-tlsv1") == 0) {
            proxyTlsv1 = true;
        } else if (wcscmp(token, L"--proxy-tlsv1.1") == 0) {
            proxyTlsv11 = true;
        } else if (wcscmp(token, L"--proxy-tlsv1.2") == 0) {
            proxyTlsv12 = true;
        } else if (wcscmp(token, L"--proxy-tlsv1.3") == 0) {
            proxyTlsv13 = true;
        } else if (wcscmp(token, L"--proxy-user") == 0) {
            if (!ReadTokenEx(&cursor, proxyUserPwd, _countof(proxyUserPwd), true)) {
                wprintf(L"Error: --proxy-user requires user:password.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy1.0") == 0) {
            if (!ReadTokenEx(&cursor, proxy1Url, _countof(proxy1Url), true)) {
                wprintf(L"Error: --proxy1.0 requires a proxy URL.\n");
                return 1;
            }
            proxy1 = true;
        } else if (wcscmp(token, L"--random-file") == 0) {
            if (!ReadTokenEx(&cursor, randomFilePath, _countof(randomFilePath), true)) {
                wprintf(L"Error: --random-file requires a file.\n");
                return 1;
            }
            randomFile = true;
        } else if (wcscmp(token, L"--raw") == 0) {
            raw = true;
        } else if (wcscmp(token, L"--remote-name-all") == 0) {
            remoteNameAll = true;
        } else if (wcscmp(token, L"--request-target") == 0) {
            if (!ReadTokenEx(&cursor, requestTargetPath, _countof(requestTargetPath), true)) {
                wprintf(L"Error: --request-target requires a path.\n");
                return 1;
            }
            requestTarget = true;
        } else if (wcscmp(token, L"--resolve") == 0) {
            if (!ReadTokenEx(&cursor, resolveList, _countof(resolveList), true)) {
                wprintf(L"Error: --resolve requires a host:port:address list.\n");
                return 1;
            }
            resolve = true;
        } else if (wcscmp(token, L"--retry") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --retry requires a retry count.\n");
                return 1;
            }
            retryCount = _wtol(token);
            retry = true;
        } else if (wcscmp(token, L"--retry-delay") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --retry-delay requires a delay.\n");
                return 1;
            }
            retryDelay = _wtol(token);
        } else if (wcscmp(token, L"--retry-max-time") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --retry-max-time requires a time.\n");
                return 1;
            }
            retryMaxTime = _wtol(token);
        } else if (wcscmp(token, L"--sasl-authzid") == 0) {
            if (!ReadTokenEx(&cursor, saslAuthzidVal, _countof(saslAuthzidVal), true)) {
                wprintf(L"Error: --sasl-authzid requires an authzid.\n");
                return 1;
            }
            saslAuthzid = true;
        } else if (wcscmp(token, L"--sasl-ir") == 0) {
            saslIr = true;
        } else if (wcscmp(token, L"--service-name") == 0) {
            if (!ReadTokenEx(&cursor, serviceNameVal, _countof(serviceNameVal), true)) {
                wprintf(L"Error: --service-name requires a service name.\n");
                return 1;
            }
            serviceName = true;
        } else if (wcscmp(token, L"--socks4") == 0) {
            if (!ReadTokenEx(&cursor, socksProxy, _countof(socksProxy), true)) {
                wprintf(L"Error: --socks4 requires a proxy.\n");
                return 1;
            }
            socks4 = true;
        } else if (wcscmp(token, L"--socks4a") == 0) {
            if (!ReadTokenEx(&cursor, socksProxy, _countof(socksProxy), true)) {
                wprintf(L"Error: --socks4a requires a proxy.\n");
                return 1;
            }
            socks4a = true;
        } else if (wcscmp(token, L"--socks5") == 0) {
            if (!ReadTokenEx(&cursor, socksProxy, _countof(socksProxy), true)) {
                wprintf(L"Error: --socks5 requires a proxy.\n");
                return 1;
            }
            socks5 = true;
        } else if (wcscmp(token, L"--socks5-hostname") == 0) {
            if (!ReadTokenEx(&cursor, socksProxy, _countof(socksProxy), true)) {
                wprintf(L"Error: --socks5-hostname requires a proxy.\n");
                return 1;
            }
            socks5Hostname = true;
        } else if (wcscmp(token, L"--socks5-basic") == 0) {
            socks5Basic = true;
        } else if (wcscmp(token, L"--socks5-gssapi") == 0) {
            socks5Gssapi = true;
        } else if (wcscmp(token, L"--socks5-gssapi-nec") == 0) {
            if (!ReadTokenEx(&cursor, socks5GssapiNec, _countof(socks5GssapiNec), true)) {
                wprintf(L"Error: --socks5-gssapi-nec requires a NEC mode.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--socks5-gssapi-service") == 0) {
            if (!ReadTokenEx(&cursor, socks5GssapiService, _countof(socks5GssapiService), true)) {
                wprintf(L"Error: --socks5-gssapi-service requires a service name.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ssl") == 0) {
            ssl = true;
        } else if (wcscmp(token, L"--ssl-allow-beast") == 0) {
            sslAllowBeast = true;
        } else if (wcscmp(token, L"--ssl-auto-client-cert") == 0) {
            sslAutoClientCert = true;
        } else if (wcscmp(token, L"--ssl-no-revoke") == 0) {
            sslNoRevoke = true;
        } else if (wcscmp(token, L"--ssl-revoke-best-effort") == 0) {
            sslRevokeBestEffort = true;
        } else if (wcscmp(token, L"--sslv2") == 0) {
            sslv2_ = true;
        } else if (wcscmp(token, L"--sslv3") == 0) {
            sslv3_ = true;
        } else if (wcscmp(token, L"--stderr") == 0) {
            if (!ReadTokenEx(&cursor, stderrFile, _countof(stderrFile), true)) {
                wprintf(L"Error: --stderr requires a file.\n");
                return 1;
            }
            stderrRedirect = true;
        } else if (wcscmp(token, L"--styled-output") == 0) {
            styledOutput = true;
        } else if (wcscmp(token, L"--suppress-connect-headers") == 0) {
            suppressConnectHeaders = true;
        } else if (wcscmp(token, L"--tcp-fastopen") == 0) {
            tcpFastopen = true;
        } else if (wcscmp(token, L"--tcp-nodelay") == 0) {
            tcpNodelay = true;
        } else if (wcscmp(token, L"--telnet") == 0) {
            if (!ReadTokenEx(&cursor, telnetOptions, _countof(telnetOptions), true)) {
                wprintf(L"Error: --telnet requires options.\n");
                return 1;
            }
            telnet = true;
        } else if (wcscmp(token, L"--tftp-blksize") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --tftp-blksize requires a block size.\n");
                return 1;
            }
            tftpBlksizeVal = _wtol(token);
            tftpBlksize = true;
        } else if (wcscmp(token, L"--tftp-no-options") == 0) {
            tftpNoOptions = true;
        } else if (wcscmp(token, L"--time-cond") == 0) {
            if (!ReadTokenEx(&cursor, timeCondVal, _countof(timeCondVal), true)) {
                wprintf(L"Error: --time-cond requires a time condition.\n");
                return 1;
            }
            timeCond_ = true;
        } else if (wcscmp(token, L"--tls-max") == 0) {
            if (!ReadTokenEx(&cursor, tlsMaxVersion, _countof(tlsMaxVersion), true)) {
                wprintf(L"Error: --tls-max requires a TLS version.\n");
                return 1;
            }
            tlsMax = true;
        } else if (wcscmp(token, L"--tls13-ciphers") == 0) {
            if (!ReadTokenEx(&cursor, tls13CiphersList, _countof(tls13CiphersList), true)) {
                wprintf(L"Error: --tls13-ciphers requires a cipher list.\n");
                return 1;
            }
            tls13Ciphers = true;
        } else if (wcscmp(token, L"--tlsauthtype") == 0) {
            if (!ReadTokenEx(&cursor, tlsauthtypeVal, _countof(tlsauthtypeVal), true)) {
                wprintf(L"Error: --tlsauthtype requires an auth type.\n");
                return 1;
            }
            tlsauthtype = true;
        } else if (wcscmp(token, L"--tlspassword") == 0) {
            if (!ReadTokenEx(&cursor, tlspasswordVal, _countof(tlspasswordVal), true)) {
                wprintf(L"Error: --tlspassword requires a password.\n");
                return 1;
            }
            tlspassword = true;
        } else if (wcscmp(token, L"--tlsuser") == 0) {
            if (!ReadTokenEx(&cursor, tlsuserVal, _countof(tlsuserVal), true)) {
                wprintf(L"Error: --tlsuser requires a user.\n");
                return 1;
            }
            tlsuser = true;
        } else if (wcscmp(token, L"--tlsv1") == 0) {
            tlsv1_ = true;
        } else if (wcscmp(token, L"--tlsv1.1") == 0) {
            tlsv11_ = true;
        } else if (wcscmp(token, L"--tlsv1.2") == 0) {
            tlsv12_ = true;
        } else if (wcscmp(token, L"--tlsv1.3") == 0) {
            tlsv13_ = true;
        } else if (wcscmp(token, L"--tr-encoding") == 0) {
            trEncoding = true;
        } else if (wcscmp(token, L"--trace") == 0) {
            if (!ReadTokenEx(&cursor, traceFile, _countof(traceFile), true)) {
                wprintf(L"Error: --trace requires a file.\n");
                return 1;
            }
            trace = true;
        } else if (wcscmp(token, L"--trace-ascii") == 0) {
            if (!ReadTokenEx(&cursor, traceAsciiFile, _countof(traceAsciiFile), true)) {
                wprintf(L"Error: --trace-ascii requires a file.\n");
                return 1;
            }
            traceAscii = true;
        } else if (wcscmp(token, L"--trace-time") == 0) {
            traceTime = true;
        } else if (wcscmp(token, L"--unix-socket") == 0) {
            if (!ReadTokenEx(&cursor, unixSocketPath, _countof(unixSocketPath), true)) {
                wprintf(L"Error: --unix-socket requires a socket path.\n");
                return 1;
            }
            unixSocket = true;
        } else if (wcscmp(token, L"--upload") == 0) {
            if (!ReadTokenEx(&cursor, uploadFlags, _countof(uploadFlags), true)) {
                wprintf(L"Error: --upload requires flags.\n");
                return 1;
            }
            upload = true;
        } else if (wcscmp(token, L"--url") == 0) {
            if (!ReadTokenEx(&cursor, urlVal, _countof(urlVal), true)) {
                wprintf(L"Error: --url requires a URL.\n");
                return 1;
            }
            urlFlag = true;
        } else if (wcscmp(token, L"--use-ascii") == 0) {
            useAscii_ = true;
        } else if (wcscmp(token, L"--user") == 0) {
            if (!ReadTokenEx(&cursor, userVal, _countof(userVal), true)) {
                wprintf(L"Error: --user requires user:password.\n");
                return 1;
            }
            userFlag = true;
        } else if (wcscmp(token, L"--user-agent") == 0) {
            if (!ReadTokenEx(&cursor, userAgentVal, _countof(userAgentVal), true)) {
                wprintf(L"Error: --user-agent requires a user agent.\n");
                return 1;
            }
            userAgentFlag = true;
        } else if (wcscmp(token, L"--verbose") == 0) {
            verbose_ = true;
        } else if (wcscmp(token, L"--version") == 0) {
            version = true;
        } else if (wcscmp(token, L"--write-out") == 0) {
            if (!ReadTokenEx(&cursor, writeOutVal, _countof(writeOutVal), true)) {
                wprintf(L"Error: --write-out requires a format.\n");
                return 1;
            }
            writeOut_ = true;
        } else if (wcscmp(token, L"--xattr") == 0) {
            xattr = true;
        } else if (wcscmp(token, L"--xml") == 0) {
            xml = true;
        } else if (!url[0]) {
            wcscpy_s(url, _countof(url), token);
        }
    }

    if (versionOnly || version) {
        wprintf(L"curl 8.4.0 (Windows) libcurl/8.4.0 Schannel zlib/1.3 WinIDN\n"
                L"Release-Date: 2023-10-11\n"
                L"Protocols: dict file ftp ftps http https imap imaps pop3 pop3s smtp smtps telnet tftp\n"
                L"Features: AsynchDNS HSTS HTTPS-proxy IDN IPv6 Largefile SSPI SSL threadsafe Unicode\n");
        return 0;
    }

    if (helpOnly) {
        if (helpSubject[0] && _wcsicmp(helpSubject, L"all") == 0) {
            wprintf(L"Usage: curl [options...] <url>\n"
                    L"Options:\n"
                    L"  -X, --request <method>   Specify request method to use\n"
                    L"  -d, --data <data>        HTTP POST data\n"
                    L"  -H, --header <header>    Pass custom header(s) to server\n"
                    L"  -I, --head               Show document info only\n"
                    L"  -i, --include            Include protocol response headers in the output\n"
                    L"  -o, --output <file>      Write to file instead of stdout\n"
                    L"  -O, --remote-name        Write output to file named as remote file\n"
                    L"  -s, --silent             Silent mode\n"
                    L"  -v, --verbose            Make the operation more talkative\n"
                    L"  --no-progress            Suppress progress bar\n"
                    L"  -k, --insecure           Allow insecure server connections\n"
                    L"  -A, --user-agent <name>  Send User-Agent <name> to server\n"
                    L"  -f, --fail               Fail fast on HTTP errors\n"
                    L"  -S, --show-error         Show error even in silent mode\n"
                    L"  -L, --location           Follow redirects\n"
                    L"  -R, --remote-time        Set remote file time on local output\n"
                    L"  -J, --remote-header-name Use header-provided filename\n"
                    L"  -m, --max-time <sec>     Maximum transfer time\n"
                    L"  --connect-timeout <sec>  Maximum connection time\n"
                    L"  -c, --cookie-jar <file>  Save cookies to file\n"
                    L"  -b, --cookie <data>      Send cookies from string/file\n"
                    L"  -D, --dump-header <file> Write headers to file\n"
                    L"  -e, --referer <URL>      Set Referer header\n"
                    L"  -r, --range <range>      Retrieve byte range\n"
                    L"  -u, --user <user:pass>   Server authentication\n"
                    L"  -x, --proxy <url>        Use proxy\n"
                    L"  -U, --proxy-user <u:p>   Proxy authentication\n"
                    L"  -G, --get                Put post data in URL and use GET\n"
                    L"  -a, --append             Append to target file when uploading\n"
                    L"  -T, --upload-file <file> Transfer local FILE to destination\n"
                    L"  -#, --progress-bar       Show progress bar\n"
                    L"  -w, --write-out <fmt>    Output format after completion\n"
                    L"  -V, --version            Show version number and quit\n"
                    L"  -h, --help <subject>     Get help for commands\n");
        } else {
            wprintf(L"Usage: curl [options...] <url>\n"
                    L" -d, --data <data>            HTTP POST data\n"
                    L" -f, --fail                   Fail fast with no output on HTTP errors\n"
                    L" -h, --help <subject>         Get help for commands\n"
                    L" -H, --header <header/@file>  Pass custom header(s) to server\n"
                    L" -I, --head                   Show document info only\n"
                    L" -i, --include                Include protocol response headers in the output\n"
                    L" -k, --insecure               Allow insecure server connections\n"
                    L" -L, --location               Follow redirects\n"
                    L" -o, --output <file>          Write to file instead of stdout\n"
                    L" -O, --remote-name            Write output to file named as remote file\n"
                    L" -s, --silent                 Silent mode\n"
                    L" -u, --user <user:password>   Server user and password\n"
                    L" -A, --user-agent <name>      Send User-Agent <name> to server\n"
                    L" -v, --verbose                Make the operation more talkative\n"
                    L" -V, --version                Show version number and quit\n\n"
                    L"This is not the full help; this menu shows common options.\n"
                    L"Use 'curl --help all' to list all supported options.\n");
        }
        return 0;
    }

    if (manual) {
        wprintf(L"Manual not available in this build. Use --help for option list.\n");
        return 0;
    }

    if (!url[0]) {
        fwprintf(stderr, L"curl: try 'curl --help' for more information\n");
        return 2;
    }

    bool isHttps = false;
    const wchar_t *p = url;
    if (_wcsnicmp(p, L"https://", 8) == 0) {
        isHttps = true;
        p += 8;
    } else if (_wcsnicmp(p, L"http://", 7) == 0) {
        isHttps = false;
        p += 7;
    }

    wchar_t host[512] = {0};
    WORD port = isHttps ? 443 : 80;
    wchar_t urlPath[2048] = L"/";

    const wchar_t *slash = wcschr(p, L'/');
    size_t hostPortLen = slash ? (size_t)(slash - p) : wcslen(p);
    if (slash) {
        wcscpy_s(urlPath, _countof(urlPath), slash);
    }

    wchar_t hostPort[512] = {0};
    wcsncpy_s(hostPort, _countof(hostPort), p, hostPortLen < _countof(hostPort) ? hostPortLen : _countof(hostPort) - 1);
    wchar_t *colon = wcschr(hostPort, L':');
    if (colon) {
        *colon = L'\0';
        port = (WORD)_wtoi(colon + 1);
    }
    wcscpy_s(host, _countof(host), hostPort);

    if (autoOutName && !outPath[0]) {
        const wchar_t *lastSlash = wcsrchr(urlPath, L'/');
        if (lastSlash && *(lastSlash + 1)) {
            wcscpy_s(outPath, _countof(outPath), lastSlash + 1);
            wchar_t *q = wcschr(outPath, L'?');
            if (q) *q = L'\0';
            wchar_t *h = wcschr(outPath, L'#');
            if (h) *h = L'\0';
        }
        if (!IsSafeRemoteFileName(outPath)) wcscpy_s(outPath, _countof(outPath), L"index.html");
    }

    HMODULE hInet = LoadLibraryW(L"wininet.dll");
    if (!hInet) {
        wprintf(L"Could not load wininet.dll.\n");
        return 1;
    }
    PFN_InternetOpenW pOpen = (PFN_InternetOpenW)(void *)GetProcAddress(hInet, "InternetOpenW");
    PFN_InternetConnectW pConnect = (PFN_InternetConnectW)(void *)GetProcAddress(hInet, "InternetConnectW");
    PFN_HttpOpenRequestW pOpenReq = (PFN_HttpOpenRequestW)(void *)GetProcAddress(hInet, "HttpOpenRequestW");
    PFN_HttpSendRequestW pSendReq = (PFN_HttpSendRequestW)(void *)GetProcAddress(hInet, "HttpSendRequestW");
    PFN_HttpQueryInfoW pQueryInfo = (PFN_HttpQueryInfoW)(void *)GetProcAddress(hInet, "HttpQueryInfoW");
    PFN_InternetSetOptionW pSetOpt = (PFN_InternetSetOptionW)(void *)GetProcAddress(hInet, "InternetSetOptionW");
    PFN_InternetReadFile pRead = (PFN_InternetReadFile)(void *)GetProcAddress(hInet, "InternetReadFile");
    PFN_InternetCloseHandle pClose = (PFN_InternetCloseHandle)(void *)GetProcAddress(hInet, "InternetCloseHandle");

    if (!pOpen || !pConnect || !pOpenReq || !pSendReq || !pRead || !pClose) {
        FreeLibrary(hInet);
        return 1;
    }

    if (!proxy[0]) {
        if (proxy1Url[0]) {
            wcscpy_s(proxy, _countof(proxy), proxy1Url);
        } else {
            const wchar_t *envProxy = _wgetenv(isHttps ? L"https_proxy" : L"http_proxy");
            if (!envProxy) envProxy = _wgetenv(isHttps ? L"HTTPS_PROXY" : L"HTTP_PROXY");
            if (!envProxy) envProxy = _wgetenv(L"ALL_PROXY");
            if (!envProxy) envProxy = _wgetenv(L"all_proxy");
            if (envProxy) {
                wcscpy_s(proxy, _countof(proxy), envProxy);
            }
        }
    }

    if (socksProxy[0]) {
        const wchar_t *sp = socksProxy;
        if (_wcsnicmp(sp, L"socks5://", 9) == 0) sp += 9;
        else if (_wcsnicmp(sp, L"socks4://", 9) == 0) sp += 9;
        else if (_wcsnicmp(sp, L"socks://", 8) == 0) sp += 8;
        swprintf_s(proxy, _countof(proxy), L"socks=%s", sp);
    } else if (_wcsnicmp(proxy, L"socks5://", 9) == 0) {
        wchar_t tmp[2048];
        wcscpy_s(tmp, _countof(tmp), proxy + 9);
        swprintf_s(proxy, _countof(proxy), L"socks=%s", tmp);
    } else if (_wcsnicmp(proxy, L"socks://", 8) == 0) {
        wchar_t tmp[2048];
        wcscpy_s(tmp, _countof(tmp), proxy + 8);
        swprintf_s(proxy, _countof(proxy), L"socks=%s", tmp);
    }

    DWORD accessType = proxy[0] ? 3 /* INTERNET_OPEN_TYPE_PROXY */ : 0 /* INTERNET_OPEN_TYPE_PRECONFIG */;
    LPVOID hSession = pOpen(userAgent, accessType, proxy[0] ? proxy : NULL, NULL, 0);
    if (!hSession) {
        FreeLibrary(hInet);
        if (!silent) wprintf(L"Failed to initialize HTTP session.\n");
        return 1;
    }

    if (verbose) {
        wprintf(L"* Host %s:%u was resolved.\n", host, port);
        wprintf(L"*   Trying %s:%u...\n", host, port);
    }

    LPVOID hConnect = pConnect(hSession, host, port, NULL, NULL, 3, 0, 0);
    if (!hConnect) {
        DWORD err = GetLastError();
        pClose(hSession);
        FreeLibrary(hInet);
        if (!silent || showError) {
            if (err == 12007) {
                fwprintf(stderr, L"curl: (6) Could not resolve host: %s\n", host);
            } else if (err == 12029) {
                fwprintf(stderr, L"curl: (7) Failed to connect to %s port %u: Connection refused\n", host, port);
            } else {
                fwprintf(stderr, L"curl: (7) Failed to connect to host: %s (Error %lu)\n", host, err);
            }
        }
        return (err == 12007) ? 6 : 7;
    }

    if (verbose) {
        wprintf(L"* Established connection to %s port %u\n", host, port);
    }

    DWORD reqFlags = 0x80000000u | 0x04000000u;
    if (isHttps) {
        reqFlags |= 0x00800000u;
        if (insecure) {
            reqFlags |= 0x00001000u | 0x00002000u;
        }
    }

    LPVOID hReq = pOpenReq(hConnect, method, urlPath, NULL, NULL, NULL, reqFlags, 0);
    if (!hReq) {
        pClose(hConnect);
        pClose(hSession);
        FreeLibrary(hInet);
        if (!silent || showError) fwprintf(stderr, L"curl: (2) Failed to create HTTP request.\n");
        return 2;
    }

    if (verbose) {
        wprintf(L"> %s %s HTTP/1.1\n", method, urlPath);
        wprintf(L"> Host: %s\n", host);
        wprintf(L"> User-Agent: %s\n", userAgent);
        wprintf(L"> Accept: */*\n");
        if (customHeaders[0]) {
            wprintf(L"> %s", customHeaders);
        }
        wprintf(L"> \n");
    }

    if (isHttps && insecure && pSetOpt) {
        DWORD secFlags = 0x00000100u | 0x00001000u | 0x00002000u | 0x00000080u;
        pSetOpt(hReq, 31, &secFlags, sizeof(secFlags));
    }

    if (pSetOpt) {
        /* WinINet sends "Accept-Encoding: gzip, deflate" by default but only
           decodes the response when INTERNET_OPTION_HTTP_DECODING (65) is set. */
        BOOL httpDecoding = TRUE;
        pSetOpt(hReq, 65, &httpDecoding, sizeof(httpDecoding));

        /* Disable automatic redirects so we can handle cross-protocol redirects manually */
        if (followRedirects) {
            DWORD redirectPolicy = 1; /* INTERNET_OPTION_REDIRECT_POLICY_NEVER */
            pSetOpt(hReq, 88, &redirectPolicy, sizeof(redirectPolicy));
        }

        /* Set timeouts if specified */
        if (connectTimeout > 0) {
            DWORD timeoutMs = (DWORD)(connectTimeout * 1000);
            pSetOpt(hSession, 2, &timeoutMs, sizeof(timeoutMs)); /* INTERNET_OPTION_CONNECT_TIMEOUT */
        }
        if (maxTime > 0) {
            DWORD timeoutMs = (DWORD)(maxTime * 1000);
            pSetOpt(hSession, 3, &timeoutMs, sizeof(timeoutMs)); /* INTERNET_OPTION_SEND_TIMEOUT */
            pSetOpt(hSession, 4, &timeoutMs, sizeof(timeoutMs)); /* INTERNET_OPTION_RECEIVE_TIMEOUT */
        }

        /* Set proxy auth if specified */
        if (proxyUser[0]) {
            pSetOpt(hSession, 43, proxyUser, (DWORD)(wcslen(proxyUser) + 1) * sizeof(wchar_t)); /* INTERNET_OPTION_PROXY_USERNAME */
        }

        /* Set authentication if specified */
        if (userPass[0]) {
            wchar_t *colon = wcschr(userPass, L':');
            if (colon) {
                *colon = L'\0';
                pSetOpt(hSession, 40, userPass, (DWORD)(wcslen(userPass) + 1) * sizeof(wchar_t)); /* INTERNET_OPTION_USERNAME */
                pSetOpt(hSession, 41, colon + 1, (DWORD)(wcslen(colon + 1) + 1) * sizeof(wchar_t)); /* INTERNET_OPTION_PASSWORD */
                *colon = L':'; /* Restore */
            }
        }
    }

    /* Build request headers */
    if (referer[0] && wcslen(customHeaders) + wcslen(referer) + 12 < _countof(customHeaders)) {
        wcscat_s(customHeaders, _countof(customHeaders), L"Referer: ");
        wcscat_s(customHeaders, _countof(customHeaders), referer);
        wcscat_s(customHeaders, _countof(customHeaders), L"\r\n");
    }

    if (continueAt == -1 && outPath[0]) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(outPath, GetFileExInfoStandard, &fad)) {
            LARGE_INTEGER sz;
            sz.HighPart = (LONG)fad.nFileSizeHigh;
            sz.LowPart = fad.nFileSizeLow;
            continueAt = sz.QuadPart;
        } else {
            continueAt = 0;
        }
    }
    if (continueAt > 0 && !range[0]) {
        wchar_t rangeHdr[128];
        swprintf_s(rangeHdr, _countof(rangeHdr), L"Range: bytes=%lld-\r\n", continueAt);
        if (wcslen(customHeaders) + wcslen(rangeHdr) + 1 < _countof(customHeaders)) {
            wcscat_s(customHeaders, _countof(customHeaders), rangeHdr);
            appendMode = true;
        }
    }

    if (range[0] && wcslen(customHeaders) + wcslen(range) + 17 < _countof(customHeaders)) {
        wcscat_s(customHeaders, _countof(customHeaders), L"Range: bytes=");
        wcscat_s(customHeaders, _countof(customHeaders), range);
        wcscat_s(customHeaders, _countof(customHeaders), L"\r\n");
    }
    if (cookieData[0] && wcslen(customHeaders) + wcslen(cookieData) + 12 < _countof(customHeaders)) {
        wcscat_s(customHeaders, _countof(customHeaders), L"Cookie: ");
        wcscat_s(customHeaders, _countof(customHeaders), cookieData);
        wcscat_s(customHeaders, _countof(customHeaders), L"\r\n");
    }
    if (compressed && wcslen(customHeaders) + 36 < _countof(customHeaders)) {
        wcscat_s(customHeaders, _countof(customHeaders), L"Accept-Encoding: gzip, deflate, br\r\n");
    }
    if (userAgentFlag && userAgentVal[0]) {
        wcscpy_s(userAgent, _countof(userAgent), userAgentVal);
    }

    char *utf8Body = NULL;
    DWORD bodyLen = 0;
    if (hasPostData) {
        int needed = WideCharToMultiByte(CP_UTF8, 0, postDataW, -1, NULL, 0, NULL, NULL);
        if (needed > 1) {
            utf8Body = (char *)malloc((size_t)needed);
            if (utf8Body) {
                WideCharToMultiByte(CP_UTF8, 0, postDataW, -1, utf8Body, needed, NULL, NULL);
                bodyLen = (DWORD)(needed - 1);
            }
        }
        if (wcsstr(customHeaders, L"Content-Type:") == NULL && wcsstr(customHeaders, L"content-type:") == NULL) {
            if (postDataW[0] == L'{' || postDataW[0] == L'[') {
                if (wcslen(customHeaders) + 33 < _countof(customHeaders)) {
                    wcscat_s(customHeaders, _countof(customHeaders), L"Content-Type: application/json\r\n");
                }
            } else {
                if (wcslen(customHeaders) + 49 < _countof(customHeaders)) {
                    wcscat_s(customHeaders, _countof(customHeaders), L"Content-Type: application/x-www-form-urlencoded\r\n");
                }
            }
        }
    }

    LPCWSTR hdrPtr = customHeaders[0] ? customHeaders : NULL;
    DWORD hdrLen = customHeaders[0] ? (DWORD)wcslen(customHeaders) : 0;

    /* Handle redirects manually for cross-protocol support */
    int redirectCount = 0;
    const int maxRedirects = 50;
    wchar_t currentUrl[2048];
    wcscpy_s(currentUrl, _countof(currentUrl), url);

redirect_loop:
    if (redirectCount > 0) {
        /* Parse the new URL */
        p = currentUrl;
        if (_wcsnicmp(p, L"https://", 8) == 0) {
            isHttps = true;
            p += 8;
        } else if (_wcsnicmp(p, L"http://", 7) == 0) {
            isHttps = false;
            p += 7;
        }

        slash = wcschr(p, L'/');
        hostPortLen = slash ? (size_t)(slash - p) : wcslen(p);
        if (slash) {
            wcscpy_s(urlPath, _countof(urlPath), slash);
        } else {
            wcscpy_s(urlPath, _countof(urlPath), L"/");
        }

        wcsncpy_s(hostPort, _countof(hostPort), p, hostPortLen < _countof(hostPort) ? hostPortLen : _countof(hostPort) - 1);
        colon = wcschr(hostPort, L':');
        if (colon) {
            *colon = L'\0';
            port = (WORD)_wtoi(colon + 1);
        } else {
            port = isHttps ? 443 : 80;
        }
        wcscpy_s(host, _countof(host), hostPort);

        /* Close old connection and create new one */
        if (hReq) { pClose(hReq); hReq = NULL; }
        if (hConnect) { pClose(hConnect); hConnect = NULL; }

        hConnect = pConnect(hSession, host, port, NULL, NULL, 3, 0, 0);
        if (!hConnect) {
            DWORD err = GetLastError();
            free(utf8Body);
            utf8Body = NULL;
            pClose(hSession);
            FreeLibrary(hInet);
            if (!silent || showError) {
                if (err == 12007) {
                    fwprintf(stderr, L"curl: (6) Could not resolve host: %s\n", host);
                } else if (err == 12029) {
                    fwprintf(stderr, L"curl: (7) Failed to connect to %s port %u: Connection refused\n", host, port);
                } else {
                    fwprintf(stderr, L"curl: (7) Failed to connect to host: %s (Error %lu)\n", host, err);
                }
            }
            return (err == 12007) ? 6 : 7;
        }

        reqFlags = 0x80000000u | 0x04000000u;
        if (isHttps) {
            reqFlags |= 0x00800000u;
            if (insecure) {
                reqFlags |= 0x00001000u | 0x00002000u;
            }
        }

        hReq = pOpenReq(hConnect, method, urlPath, NULL, NULL, NULL, reqFlags, 0);
        if (!hReq) {
            free(utf8Body);
            utf8Body = NULL;
            pClose(hConnect);
            pClose(hSession);
            FreeLibrary(hInet);
            if (!silent || showError) fwprintf(stderr, L"curl: (2) Failed to create HTTP request.\n");
            return 2;
        }

        if (isHttps && insecure && pSetOpt) {
            DWORD secFlags = 0x00000100u | 0x00001000u | 0x00002000u | 0x00000080u;
            pSetOpt(hReq, 31, &secFlags, sizeof(secFlags));
        }

        if (pSetOpt) {
            BOOL httpDecoding = TRUE;
            pSetOpt(hReq, 65, &httpDecoding, sizeof(httpDecoding));
            DWORD redirectPolicy = 1; /* INTERNET_OPTION_REDIRECT_POLICY_NEVER */
            pSetOpt(hReq, 88, &redirectPolicy, sizeof(redirectPolicy));
        }
    }

    if (!pSendReq(hReq, hdrPtr, hdrLen, utf8Body, bodyLen)) {
        DWORD err = GetLastError();
        free(utf8Body);
        utf8Body = NULL;
        pClose(hReq);
        pClose(hConnect);
        pClose(hSession);
        FreeLibrary(hInet);
        if (!silent || showError) {
            if (err == 12007) {
                fwprintf(stderr, L"curl: (6) Could not resolve host: %s\n", host);
            } else if (err == 12029) {
                fwprintf(stderr, L"curl: (7) Failed to connect to %s port %u: Connection refused\n", host, port);
            } else {
                fwprintf(stderr, L"curl: (35) Failed to send request to %s (Error %lu)\n", currentUrl, err);
            }
        }
        return (err == 12007) ? 6 : (err == 12029 ? 7 : 35);
    }
    free(utf8Body);
    utf8Body = NULL;
    bodyLen = 0;

    /* Check for redirect */
    if (followRedirects && pQueryInfo) {
        wchar_t statusBuf[64] = {0};
        DWORD statusLen = sizeof(statusBuf);
        if (pQueryInfo(hReq, 19, statusBuf, &statusLen, NULL)) { /* HTTP_QUERY_STATUS_CODE */
            int statusCode = _wtoi(statusBuf);
            if (statusCode == 301 || statusCode == 302 || statusCode == 303 || statusCode == 307 || statusCode == 308) {
                wchar_t location[2048] = {0};
                DWORD locLen = sizeof(location);
                if (pQueryInfo(hReq, 33, location, &locLen, NULL)) { /* HTTP_QUERY_LOCATION */
                    if (redirectCount >= maxRedirects) {
                        pClose(hReq);
                        pClose(hConnect);
                        pClose(hSession);
                        FreeLibrary(hInet);
                        if (!silent) wprintf(L"curl: Too many redirects (%d)\n", maxRedirects);
                        return 47; /* curl's too many redirects exit code */
                    }
                    redirectCount++;
                    wcscpy_s(currentUrl, _countof(currentUrl), location);
                    if (verbose) {
                        wprintf(L"* Redirecting to %s\n", currentUrl);
                    }
                    goto redirect_loop;
                }
            }
        }
    }

    if (includeHeaders && pQueryInfo) {
        wchar_t rawHdrs[8192] = {0};
        DWORD rawLen = sizeof(rawHdrs);
        if (pQueryInfo(hReq, 22, rawHdrs, &rawLen, NULL)) {
            wprintf(L"%s", rawHdrs);
        }
    }

    if (verbose && pQueryInfo) {
        wchar_t statusBuf[256] = {0};
        DWORD statusLen = sizeof(statusBuf);
        if (pQueryInfo(hReq, 19, statusBuf, &statusLen, NULL)) { /* HTTP_QUERY_STATUS_TEXT */
            wprintf(L"< HTTP/1.1 %s\n", statusBuf);
        }
        wchar_t rawHdrs[8192] = {0};
        DWORD rawLen = sizeof(rawHdrs);
        if (pQueryInfo(hReq, 22, rawHdrs, &rawLen, NULL)) {
            /* Print each header line with < prefix */
            wchar_t *line = rawHdrs;
            while (*line) {
                wchar_t *eol = wcschr(line, L'\n');
                if (eol) *eol = L'\0';
                if (wcslen(line) > 0) wprintf(L"< %s\n", line);
                if (!eol) break;
                line = eol + 1;
            }
        }
        wprintf(L"< \n");
    }

    if (headOnly) {
        pClose(hReq);
        pClose(hConnect);
        pClose(hSession);
        FreeLibrary(hInet);
        return 0;
    }

    /* Check HTTP status code for -f (fail fast) */
    if (failOnError && pQueryInfo) {
        wchar_t statusBuf[64] = {0};
        DWORD statusLen = sizeof(statusBuf);
        if (pQueryInfo(hReq, 19, statusBuf, &statusLen, NULL)) { /* HTTP_QUERY_STATUS_CODE */
            int statusCode = _wtoi(statusBuf);
            if (statusCode >= 400) {
                pClose(hReq);
                pClose(hConnect);
                pClose(hSession);
                FreeLibrary(hInet);
                if (!silent || showError) {
                    fwprintf(stderr, L"curl: (22) The requested URL returned error: %d\n", statusCode);
                }
                return 22; /* curl's HTTP error exit code */
            }
        }
    }

    /* Dump headers to file if -D specified */
    if (dumpHeader[0] && pQueryInfo) {
        FILE *hdrFile = NULL;
        if (_wfopen_s(&hdrFile, dumpHeader, L"wt, ccs=UTF-8") == 0 && hdrFile) {
            wchar_t rawHdrs[8192] = {0};
            DWORD rawLen = sizeof(rawHdrs);
            if (pQueryInfo(hReq, 22, rawHdrs, &rawLen, NULL)) {
                fputws(rawHdrs, hdrFile);
            }
            fclose(hdrFile);
        }
    }

    /* Get content length for progress calculation */
    size_t contentLength = 0;
    if (pQueryInfo) {
        wchar_t clBuf[64] = {0};
        DWORD clLen = sizeof(clBuf);
        if (pQueryInfo(hReq, 5, clBuf, &clLen, NULL)) { /* HTTP_QUERY_CONTENT_LENGTH */
            contentLength = (size_t)_wtoi64(clBuf);
        }
    }

    /* Get remote filename from Content-Disposition if -J specified */
    if (remoteHeaderName && !outPath[0] && pQueryInfo) {
        wchar_t cdBuf[1024] = {0};
        DWORD cdLen = sizeof(cdBuf);
        if (pQueryInfo(hReq, 0x20000000, cdBuf, &cdLen, NULL)) { /* HTTP_QUERY_CONTENT_DISPOSITION */
            wchar_t *fn = wcsstr(cdBuf, L"filename=");
            if (fn) {
                fn += 9;
                if (*fn == L'\"') fn++;
                wchar_t *end = wcschr(fn, L'\"');
                if (!end) end = fn + wcslen(fn);
                size_t fnLen = (size_t)(end - fn);
                if (fnLen > 0 && fnLen < _countof(outPath)) {
                    wcsncpy_s(outPath, _countof(outPath), fn, fnLen);
                    if (!IsSafeRemoteFileName(outPath)) wcscpy_s(outPath, _countof(outPath), L"index.html");
                }
            }
        }
    }

    FILE *outFile = NULL;
    if (outPath[0]) {
        /* Create directories if --create-dirs specified */
        if (createDirs) {
            EnsureParentDirectories(outPath);
        }
        if (_wfopen_s(&outFile, outPath, appendMode ? L"ab" : L"wb") != 0 || !outFile) {
            pClose(hReq);
            pClose(hConnect);
            pClose(hSession);
            FreeLibrary(hInet);
            if (!silent || showError) fwprintf(stderr, L"curl: (23) Failed writing received data to disk/application: %s\n", outPath);
            return 23;
        }
    }

    /* Progress bar state */
    DWORD startTime = GetTickCount();
    DWORD lastProgressTime = 0;

    uint8_t buf[4096];
    uint8_t carry[4] = {0};
    size_t carryLen = 0;
    DWORD bytesRead = 0;
    size_t totalBytes = 0;
    while (!g_Interrupted && pRead(hReq, buf + carryLen, (DWORD)(sizeof(buf) - 1 - carryLen), &bytesRead) && bytesRead > 0) {
        totalBytes += bytesRead;
        if (outFile) {
            fwrite(buf + carryLen, 1, bytesRead, outFile);
        } else {
            /* Write raw bytes to stdout without transcoding - binary safe */
            if (carryLen > 0) {
                memcpy(buf, carry, carryLen);
            }
            size_t validLen = carryLen + bytesRead;
            carryLen = 0;

            /* Check for incomplete multi-byte UTF-8 sequence at end of chunk */
            size_t back = 0;
            while (back < 3 && back < validLen && (buf[validLen - 1 - back] & 0xC0) == 0x80) {
                back++;
            }
            if (back < validLen && (buf[validLen - 1 - back] & 0x80) != 0) {
                uint8_t lead = buf[validLen - 1 - back];
                size_t expected = 0;
                if ((lead & 0xE0) == 0xC0) expected = 2;
                else if ((lead & 0xF0) == 0xE0) expected = 3;
                else if ((lead & 0xF8) == 0xF0) expected = 4;
                if (expected > 0 && back + 1 < expected) {
                    carryLen = back + 1;
                    memcpy(carry, &buf[validLen - carryLen], carryLen);
                    validLen -= carryLen;
                }
            }

            if (validLen > 0) {
                /* Write raw bytes directly to stdout - no UTF-8 transcoding */
                fwrite(buf, 1, validLen, stdout);
            }
        }

        /* Show progress bar like real curl */
        if (showProgress && !silent) {
            DWORD now = GetTickCount();
            /* Only update if 100ms elapsed OR download is complete (totalBytes > 0 and no more data) */
            bool shouldUpdate = (now - lastProgressTime >= 100) || (contentLength > 0 && totalBytes >= contentLength);
            if (shouldUpdate) {
                DWORD elapsed = now - startTime;
                if (elapsed == 0) elapsed = 1;
                size_t speed = (size_t)((totalBytes * 1000ULL) / elapsed);

                if (contentLength > 0) {
                    int pct = (int)((totalBytes * 100) / contentLength);
                    fwprintf(stderr, L"\r  %3d%% %10zu  %10zu  %8zu/s  %02d:%02d",
                            pct, totalBytes, contentLength, speed,
                            (int)(elapsed / 60000), (int)((elapsed % 60000) / 1000));
                } else {
                    fwprintf(stderr, L"\r  %10zu bytes  %8zu/s  %02d:%02d",
                            totalBytes, speed,
                            (int)(elapsed / 60000), (int)((elapsed % 60000) / 1000));
                }
                fflush(stderr);
                lastProgressTime = now;
            }
        }
    }
    if (!outFile && carryLen > 0) {
        /* Write remaining raw bytes without transcoding */
        fwrite(carry, 1, carryLen, stdout);
    }

    /* Final progress update */
    if (showProgress && !silent && totalBytes > 0) {
        DWORD elapsed = GetTickCount() - startTime;
        if (elapsed == 0) elapsed = 1;
        size_t speed = (size_t)((totalBytes * 1000ULL) / elapsed);
        if (contentLength > 0) {
            fwprintf(stderr, L"\r  100%% %10zu  %10zu  %8zu/s  %02d:%02d\n",
                    totalBytes, contentLength, speed,
                    (int)(elapsed / 60000), (int)((elapsed % 60000) / 1000));
        } else {
            fwprintf(stderr, L"\r  %10zu bytes  %8zu/s  %02d:%02d\n",
                    totalBytes, speed,
                    (int)(elapsed / 60000), (int)((elapsed % 60000) / 1000));
        }
        fflush(stderr);
    }

    if (outFile) {
        fclose(outFile);

        /* Set remote file time if -R specified */
        if (remoteTime && pQueryInfo) {
            wchar_t dateBuf[256] = {0};
            DWORD dateLen = sizeof(dateBuf);
            if (pQueryInfo(hReq, 9, dateBuf, &dateLen, NULL)) { /* HTTP_QUERY_DATE */
                /* Parse HTTP date and set file time */
                SYSTEMTIME st = {0};
                wchar_t monthStr[16] = {0};
                /* Simple HTTP date parsing: "Thu, 29 Oct 2026 21:30:37 GMT" */
                if (swscanf_s(dateBuf, L"%*[^,], %d %15s %d %d:%d:%d",
                              &st.wDay, monthStr, (unsigned)_countof(monthStr), &st.wYear,
                              &st.wHour, &st.wMinute, &st.wSecond) >= 6) {
                    /* Convert month name to number */
                    const wchar_t *months[] = { L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
                                                L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec" };
                    for (int m = 0; m < 12; m++) {
                        if (_wcsnicmp(monthStr, months[m], 3) == 0) {
                            st.wMonth = (WORD)(m + 1);
                            break;
                        }
                    }
                    FILETIME ft;
                    if (SystemTimeToFileTime(&st, &ft)) {
                        HANDLE hFile = CreateFileW(outPath, FILE_WRITE_ATTRIBUTES, 0, NULL,
                                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                        if (hFile != INVALID_HANDLE_VALUE) {
                            SetFileTime(hFile, NULL, NULL, &ft);
                            CloseHandle(hFile);
                        }
                    }
                }
            }
        }

    }

    /* Save cookies to jar if -c specified */
    if (cookieJar[0] && pQueryInfo) {
        FILE *jarFile = NULL;
        if (_wfopen_s(&jarFile, cookieJar, L"at, ccs=UTF-8") == 0 && jarFile) {
            wchar_t cookieBuf[4096] = {0};
            DWORD cookieLen = sizeof(cookieBuf);
            if (pQueryInfo(hReq, 0x20000001, cookieBuf, &cookieLen, NULL)) { /* HTTP_QUERY_SET_COOKIE */
                fputws(cookieBuf, jarFile);
                fputwc(L'\n', jarFile);
            }
            fclose(jarFile);
        }
    }

    /* Write-out format if -w specified */
    if (writeOut[0]) {
        DWORD elapsed = GetTickCount() - startTime;
        if (elapsed == 0) elapsed = 1;
        size_t speed = (size_t)((totalBytes * 1000ULL) / elapsed);

        /* Simple variable substitution for common curl write-out variables */
        wchar_t outBuf[4096] = {0};
        const wchar_t *src = writeOut;
        wchar_t *dst = outBuf;
        while (*src && (dst - outBuf) < (ptrdiff_t)(_countof(outBuf) - 64)) {
            if (*src == L'%' && *(src + 1) == L'{') {
                const wchar_t *end = wcschr(src + 2, L'}');
                if (end) {
                    wchar_t var[64] = {0};
                    wcsncpy_s(var, _countof(var), src + 2, (size_t)(end - src - 2));
                    if (wcscmp(var, L"http_code") == 0) {
                        wchar_t statusBuf[64] = {0};
                        DWORD statusLen = sizeof(statusBuf);
                        if (pQueryInfo && pQueryInfo(hReq, 19, statusBuf, &statusLen, NULL)) {
                            dst += swprintf_s(dst, _countof(outBuf) - (dst - outBuf), L"%s", statusBuf);
                        }
                    } else if (wcscmp(var, L"size_download") == 0) {
                        dst += swprintf_s(dst, _countof(outBuf) - (dst - outBuf), L"%zu", totalBytes);
                    } else if (wcscmp(var, L"speed_download") == 0) {
                        dst += swprintf_s(dst, _countof(outBuf) - (dst - outBuf), L"%zu", speed);
                    } else if (wcscmp(var, L"time_total") == 0) {
                        dst += swprintf_s(dst, _countof(outBuf) - (dst - outBuf), L"%.3f", elapsed / 1000.0);
                    } else if (wcscmp(var, L"url_effective") == 0) {
                        dst += swprintf_s(dst, _countof(outBuf) - (dst - outBuf), L"%s", url);
                    }
                    src = end + 1;
                    continue;
                }
            }
            *dst++ = *src++;
        }
        *dst = L'\0';
        wprintf(L"%s", outBuf);
    }

    pClose(hReq);
    pClose(hConnect);
    pClose(hSession);
    FreeLibrary(hInet);
    return 0;
}

typedef struct MinAddrInfoW {
    int ai_flags;
    int ai_family;
    int ai_socktype;
    int ai_protocol;
    size_t ai_addrlen;
    wchar_t *ai_canonname;
    void *ai_addr;
    struct MinAddrInfoW *ai_next;
} MinAddrInfoW;

typedef int  (WINAPI *PFN_WSAStartup)(WORD, void *);
typedef int  (WINAPI *PFN_WSACleanup)(void);
typedef int  (WINAPI *PFN_GetAddrInfoW)(PCWSTR, PCWSTR, const MinAddrInfoW *, MinAddrInfoW **);
typedef void (WINAPI *PFN_FreeAddrInfoW)(MinAddrInfoW *);
typedef INT  (WINAPI *PFN_WSAAddressToStringW)(void *, DWORD, void *, LPWSTR, LPDWORD);
typedef uintptr_t (WINAPI *PFN_socket)(int, int, int);
typedef int  (WINAPI *PFN_connect)(uintptr_t, const void *, int);
typedef int  (WINAPI *PFN_closesocket)(uintptr_t);

int Builtin_Dns(wchar_t *args) {
    wchar_t host[256];
    if (!ParseSinglePath(args, host, _countof(host))) {
        wprintf(L"Usage: dns <hostname>\n");
        return 1;
    }

    HMODULE hWs2 = LoadLibraryW(L"ws2_32.dll");
    if (!hWs2) return 1;
    PFN_WSAStartup pStartup = (PFN_WSAStartup)(void *)GetProcAddress(hWs2, "WSAStartup");
    PFN_WSACleanup pCleanup = (PFN_WSACleanup)(void *)GetProcAddress(hWs2, "WSACleanup");
    PFN_GetAddrInfoW pGetAddr = (PFN_GetAddrInfoW)(void *)GetProcAddress(hWs2, "GetAddrInfoW");
    PFN_FreeAddrInfoW pFreeAddr = (PFN_FreeAddrInfoW)(void *)GetProcAddress(hWs2, "FreeAddrInfoW");
    PFN_WSAAddressToStringW pAddrToStr = (PFN_WSAAddressToStringW)(void *)GetProcAddress(hWs2, "WSAAddressToStringW");

    uint8_t wsaData[512];
    if (!pStartup || !pCleanup || !pGetAddr || !pFreeAddr || !pAddrToStr || pStartup(0x0202, wsaData) != 0) {
        FreeLibrary(hWs2);
        return 1;
    }

    MinAddrInfoW hints = {0};
    hints.ai_socktype = 1;
    MinAddrInfoW *res = NULL;
    int rc = pGetAddr(host, NULL, &hints, &res);
    if (rc != 0 || !res) {
        wprintf(L"Could not resolve %s (WSA error %d).\n", host, rc);
        pCleanup();
        FreeLibrary(hWs2);
        return 1;
    }

    wprintf(L"Name:    %s\n", host);
    for (MinAddrInfoW *p = res; p; p = p->ai_next) {
        wchar_t addrStr[128] = {0};
        DWORD addrLen = _countof(addrStr);
        if (pAddrToStr(p->ai_addr, (DWORD)p->ai_addrlen, NULL, addrStr, &addrLen) == 0) {
            wprintf(L"Address: %s\n", addrStr);
        }
    }

    pFreeAddr(res);
    pCleanup();
    FreeLibrary(hWs2);
    return 0;
}

#define GAA_FLAG_INCLUDE_PREFIX   0x0010
#define GAA_FLAG_INCLUDE_GATEWAYS 0x0080

typedef struct _MIN_SOCKET_ADDRESS {
    void *lpSockaddr;
    INT iSockaddrLength;
} MIN_SOCKET_ADDRESS;

typedef struct _MIN_IP_ADAPTER_UNICAST_ADDRESS {
    union {
        ULONGLONG Alignment;
        struct {
            ULONG Length;
            DWORD Flags;
        };
    };
    struct _MIN_IP_ADAPTER_UNICAST_ADDRESS *Next;
    MIN_SOCKET_ADDRESS Address;
    int PrefixOrigin;
    int SuffixOrigin;
    int DadState;
    ULONG ValidLifetime;
    ULONG PreferredLifetime;
    ULONG LeaseLifetime;
    UINT8 OnLinkPrefixLength;
} MIN_IP_ADAPTER_UNICAST_ADDRESS;

typedef struct _MIN_IP_ADAPTER_GATEWAY_ADDRESS {
    union {
        ULONGLONG Alignment;
        struct {
            ULONG Length;
            DWORD Reserved;
        };
    };
    struct _MIN_IP_ADAPTER_GATEWAY_ADDRESS *Next;
    MIN_SOCKET_ADDRESS Address;
} MIN_IP_ADAPTER_GATEWAY_ADDRESS;

typedef struct _MIN_IP_ADAPTER_DNS_SERVER_ADDRESS {
    union {
        ULONGLONG Alignment;
        struct {
            ULONG Length;
            DWORD Reserved;
        };
    };
    struct _MIN_IP_ADAPTER_DNS_SERVER_ADDRESS *Next;
    MIN_SOCKET_ADDRESS Address;
} MIN_IP_ADAPTER_DNS_SERVER_ADDRESS;

typedef struct _MIN_IP_ADAPTER_PREFIX {
    union {
        ULONGLONG Alignment;
        struct {
            ULONG Length;
            DWORD Flags;
        };
    };
    struct _MIN_IP_ADAPTER_PREFIX *Next;
    MIN_SOCKET_ADDRESS Address;
    ULONG PrefixLength;
} MIN_IP_ADAPTER_PREFIX;

typedef struct _MIN_IP_ADAPTER_ADDRESSES {
    union {
        ULONGLONG Alignment;
        struct {
            ULONG Length;
            DWORD IfIndex;
        };
    };
    struct _MIN_IP_ADAPTER_ADDRESSES *Next;
    PCHAR AdapterName;
    MIN_IP_ADAPTER_UNICAST_ADDRESS *FirstUnicastAddress;
    void *FirstAnycastAddress;
    void *FirstMulticastAddress;
    MIN_IP_ADAPTER_DNS_SERVER_ADDRESS *FirstDnsServerAddress;
    PWCHAR DnsSuffix;
    PWCHAR Description;
    PWCHAR FriendlyName;
    BYTE PhysicalAddress[8];
    DWORD PhysicalAddressLength;
    ULONG Flags;
    DWORD Mtu;
    DWORD IfType;
    int OperStatus;
    DWORD Ipv6IfIndex;
    DWORD ZoneIndices[16];
    MIN_IP_ADAPTER_PREFIX *FirstPrefix;
    ULONG64 TransmitLinkSpeed;
    ULONG64 ReceiveLinkSpeed;
    void *FirstWinsServerAddress;
    MIN_IP_ADAPTER_GATEWAY_ADDRESS *FirstGatewayAddress;
    ULONG Ipv4Metric;
    ULONG Ipv6Metric;
    ULONG64 Luid;
    MIN_SOCKET_ADDRESS Dhcpv4Server;
} MIN_IP_ADAPTER_ADDRESSES;

typedef ULONG (WINAPI *PFN_GetAdaptersAddresses)(ULONG, ULONG, PVOID, MIN_IP_ADAPTER_ADDRESSES *, PULONG);

typedef struct _MIN_IP_ADDR_STRING {
    struct _MIN_IP_ADDR_STRING *Next;
    char IpAddress[16];
    char IpMask[16];
    DWORD Context;
} MIN_IP_ADDR_STRING;

typedef struct _MIN_FIXED_INFO {
    char HostName[128 + 4];
    char DomainName[128 + 4];
    MIN_IP_ADDR_STRING *CurrentDnsServer;
    MIN_IP_ADDR_STRING DnsServerList;
    UINT NodeType;
    char ScopeId[256 + 4];
    UINT EnableRouting;
    UINT EnableProxy;
    UINT EnableDns;
} MIN_FIXED_INFO;

typedef DWORD (WINAPI *PFN_GetNetworkParams)(void *, PULONG);
typedef PWSTR (NTAPI *PFN_RtlIpv6AddressToStringW)(const void *, PWSTR);
typedef BOOL  (WINAPI *PFN_DnsFlushResolverCache)(void);

static void PrintIpconfigField(const wchar_t *label, const wchar_t *val) {
    wchar_t leader[40];
    if (wcscmp(label, L"Connection-specific DNS Suffix") == 0) {
        wcscpy_s(leader, _countof(leader), L"Connection-specific DNS Suffix  . ");
    } else if (wcscmp(label, L"Primary Dns Suffix") == 0) {
        wcscpy_s(leader, _countof(leader), L"Primary Dns Suffix  . . . . . . . ");
    } else {
        size_t labelLen = wcslen(label);
        if (labelLen > 34) labelLen = 34;
        wcsncpy_s(leader, _countof(leader), label, labelLen);
        size_t pos = labelLen;
        while (pos < 34) {
            leader[pos] = (pos % 2 == 1) ? L' ' : L'.';
            pos++;
        }
        leader[pos] = L'\0';
    }
    wprintf(L"   %s: %s\n", leader, val ? val : L"");
}

static void PrefixLengthToSubnetMask(UINT8 prefixLen, wchar_t *outMask, size_t maxLen) {
    if (prefixLen > 32) prefixLen = 32;
    uint32_t mask = prefixLen ? (~0U << (32 - prefixLen)) : 0;
    swprintf_s(outMask, maxLen, L"%u.%u.%u.%u",
               (mask >> 24) & 0xFF,
               (mask >> 16) & 0xFF,
               (mask >> 8) & 0xFF,
               mask & 0xFF);
}

static bool FormatIpAddress(const MIN_SOCKET_ADDRESS *sa, wchar_t *outBuf, size_t maxLen,
                            PFN_RtlIpv6AddressToStringW pRtl6, PFN_WSAAddressToStringW pAddrToStr) {
    if (!sa || !sa->lpSockaddr) return false;
    short family = *(const short *)sa->lpSockaddr;
    if (family == 2) { /* AF_INET */
        const uint8_t *b = (const uint8_t *)sa->lpSockaddr + 4;
        swprintf_s(outBuf, maxLen, L"%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
        return true;
    } else if (family == 23) { /* AF_INET6 */
        const uint8_t *ip6 = (const uint8_t *)sa->lpSockaddr + 8;
        unsigned long scopeId = *(const unsigned long *)((const uint8_t *)sa->lpSockaddr + 24);
        if (pRtl6) {
            pRtl6(ip6, outBuf);
            if (scopeId > 0) {
                size_t l = wcslen(outBuf);
                swprintf_s(outBuf + l, maxLen - l, L"%%%lu", (unsigned long)scopeId);
            }
            return true;
        } else if (pAddrToStr) {
            DWORD len = (DWORD)maxLen;
            if (pAddrToStr(sa->lpSockaddr, (DWORD)sa->iSockaddrLength, NULL, outBuf, &len) == 0) {
                return true;
            }
        }
        swprintf_s(outBuf, maxLen, L"%x:%x:%x:%x:%x:%x:%x:%x",
                   (ip6[0] << 8) | ip6[1], (ip6[2] << 8) | ip6[3],
                   (ip6[4] << 8) | ip6[5], (ip6[6] << 8) | ip6[7],
                   (ip6[8] << 8) | ip6[9], (ip6[10] << 8) | ip6[11],
                   (ip6[12] << 8) | ip6[13], (ip6[14] << 8) | ip6[15]);
        if (scopeId > 0) {
            size_t l = wcslen(outBuf);
            swprintf_s(outBuf + l, maxLen - l, L"%%%lu", (unsigned long)scopeId);
        }
        return true;
    }
    return false;
}

static const wchar_t *GetAdapterTypePrefix(DWORD ifType, const wchar_t *friendly, const wchar_t *desc) {
    if (ifType == 71) { /* IF_TYPE_IEEE80211 */
        return L"Wireless LAN adapter";
    }
    if (ifType == 131) { /* IF_TYPE_TUNNEL */
        return L"Tunnel adapter";
    }
    if ((friendly && (wcsstr(friendly, L"Wi-Fi") || wcsstr(friendly, L"Wireless") || wcsstr(friendly, L"WLAN"))) ||
        (desc && (wcsstr(desc, L"Wi-Fi") || wcsstr(desc, L"Wireless") || wcsstr(desc, L"WLAN") || wcsstr(desc, L"802.11")))) {
        return L"Wireless LAN adapter";
    }
    return L"Ethernet adapter";
}

int Builtin_Ipconfig(wchar_t *args) {
    bool showAll = false;
    bool doFlushDns = false;
    bool doDisplayDns = false;
    wchar_t adapterFilter[MAX_PATH_LEN] = {0};

    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-?") == 0 ||
            _wcsicmp(token, L"-help") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"\nUSAGE:\n");
            wprintf(L"    ipconfig [/allcompartments] [/? | /all |\n");
            wprintf(L"                                 /renew [adapter] | /release [adapter] |\n");
            wprintf(L"                                 /renew6 [adapter] | /release6 [adapter] |\n");
            wprintf(L"                                 /flushdns | /displaydns | /registerdns |\n");
            wprintf(L"                                 /showclassid adapter |\n");
            wprintf(L"                                 /setclassid adapter [classid] |\n");
            wprintf(L"                                 /showclassid6 adapter |\n");
            wprintf(L"                                 /setclassid6 adapter [classid] ]\n\n");
            wprintf(L"where\n");
            wprintf(L"    adapter             Connection name\n");
            wprintf(L"                       (wildcard characters * and ? allowed, see examples)\n\n");
            wprintf(L"    Options:\n");
            wprintf(L"       /?               Display this help message\n");
            wprintf(L"       /all             Display full configuration information.\n");
            wprintf(L"       /release         Release the IPv4 address for the specified adapter.\n");
            wprintf(L"       /release6        Release the IPv6 address for the specified adapter.\n");
            wprintf(L"       /renew           Renew the IPv4 address for the specified adapter.\n");
            wprintf(L"       /renew6          Renew the IPv6 address for the specified adapter.\n");
            wprintf(L"       /flushdns        Purges the DNS Resolver cache.\n");
            wprintf(L"       /registerdns     Refreshes all DHCP leases and re-registers DNS names\n");
            wprintf(L"       /displaydns      Display the contents of the DNS Resolver Cache.\n");
            wprintf(L"       /showclassid     Displays all the dhcp class IDs allowed for adapter.\n");
            wprintf(L"       /setclassid      Modifies the dhcp class id.\n");
            wprintf(L"       /showclassid6    Displays all the IPv6 DHCP class IDs allowed for adapter.\n");
            wprintf(L"       /setclassid6     Modifies the IPv6 DHCP class id.\n\n");
            return 0;
        }
        if (_wcsicmp(token, L"/all") == 0 || _wcsicmp(token, L"-all") == 0 || _wcsicmp(token, L"-a") == 0) {
            showAll = true;
            continue;
        }
        if (_wcsicmp(token, L"/flushdns") == 0 || _wcsicmp(token, L"-flushdns") == 0) {
            doFlushDns = true;
            continue;
        }
        if (_wcsicmp(token, L"/displaydns") == 0 || _wcsicmp(token, L"-displaydns") == 0) {
            doDisplayDns = true;
            continue;
        }
        if (_wcsicmp(token, L"/allcompartments") == 0) {
            continue;
        }
        if (adapterFilter[0] == L'\0') {
            wcscpy_s(adapterFilter, _countof(adapterFilter), token);
        }
    }

    if (doFlushDns) {
        wprintf(L"\nCommandCore IP Configuration\n\n");
        HMODULE hDns = LoadLibraryW(L"dnsapi.dll");
        if (hDns) {
            PFN_DnsFlushResolverCache pFlush = (PFN_DnsFlushResolverCache)(void *)GetProcAddress(hDns, "DnsFlushResolverCache");
            if (pFlush && pFlush()) {
                wprintf(L"Successfully flushed the DNS Resolver Cache.\n");
                FreeLibrary(hDns);
                return 0;
            }
            FreeLibrary(hDns);
        }
        wprintf(L"Could not flush the DNS Resolver Cache: Function failed during execution.\n");
        return 1;
    }

    if (doDisplayDns) {
        wprintf(L"\nCommandCore IP Configuration\n\n");
        wprintf(L"Could not display the DNS Resolver Cache.\n");
        return 1;
    }

    HMODULE hIphlp = LoadLibraryW(L"iphlpapi.dll");
    if (!hIphlp) {
        fwprintf(stderr, L"ipconfig: failed to load iphlpapi.dll\n");
        return 1;
    }
    PFN_GetAdaptersAddresses pGetAdapters = (PFN_GetAdaptersAddresses)(void *)GetProcAddress(hIphlp, "GetAdaptersAddresses");
    PFN_GetNetworkParams pGetNetParams = (PFN_GetNetworkParams)(void *)GetProcAddress(hIphlp, "GetNetworkParams");
    if (!pGetAdapters) {
        FreeLibrary(hIphlp);
        return 1;
    }

    HMODULE hWs2 = LoadLibraryW(L"ws2_32.dll");
    PFN_WSAAddressToStringW pAddrToStr = hWs2 ? (PFN_WSAAddressToStringW)(void *)GetProcAddress(hWs2, "WSAAddressToStringW") : NULL;

    HMODULE hNt = GetModuleHandleW(L"ntdll.dll");
    PFN_RtlIpv6AddressToStringW pRtl6 = hNt ? (PFN_RtlIpv6AddressToStringW)(void *)GetProcAddress(hNt, "RtlIpv6AddressToStringW") : NULL;

    wprintf(L"\nCommandCore IP Configuration\n\n");

    if (showAll) {
        wchar_t hostName[256] = {0};
        wchar_t domainName[256] = {0};
        DWORD hostLen = _countof(hostName);
        GetComputerNameW(hostName, &hostLen);
        for (wchar_t *p = hostName; *p; p++) *p = (wchar_t)towlower(*p);

        const wchar_t *nodeTypeStr = L"Hybrid";
        bool ipRouting = false, winsProxy = false;

        if (pGetNetParams) {
            ULONG fixedLen = sizeof(MIN_FIXED_INFO);
            MIN_FIXED_INFO *pFixed = (MIN_FIXED_INFO *)malloc(fixedLen);
            if (pFixed) {
                if (pGetNetParams(pFixed, &fixedLen) == ERROR_BUFFER_OVERFLOW) {
                    free(pFixed);
                    pFixed = (MIN_FIXED_INFO *)malloc(fixedLen);
                }
                if (pFixed && pGetNetParams(pFixed, &fixedLen) == 0) {
                    if (pFixed->HostName[0]) {
                        MultiByteToWideChar(CP_ACP, 0, pFixed->HostName, -1, hostName, _countof(hostName));
                        for (wchar_t *p = hostName; *p; p++) *p = (wchar_t)towlower(*p);
                    }
                    if (pFixed->DomainName[0]) {
                        MultiByteToWideChar(CP_ACP, 0, pFixed->DomainName, -1, domainName, _countof(domainName));
                    }
                    switch (pFixed->NodeType) {
                        case 1: nodeTypeStr = L"Broadcast"; break;
                        case 2: nodeTypeStr = L"Peer-Peer"; break;
                        case 4: nodeTypeStr = L"Mixed"; break;
                        case 8: nodeTypeStr = L"Hybrid"; break;
                    }
                    ipRouting = (pFixed->EnableRouting != 0);
                    winsProxy = (pFixed->EnableProxy != 0);
                }
                if (pFixed) free(pFixed);
            }
        }

        PrintIpconfigField(L"Host Name", hostName);
        PrintIpconfigField(L"Primary Dns Suffix", domainName);
        PrintIpconfigField(L"Node Type", nodeTypeStr);
        PrintIpconfigField(L"IP Routing Enabled", ipRouting ? L"Yes" : L"No");
        PrintIpconfigField(L"WINS Proxy Enabled", winsProxy ? L"Yes" : L"No");
        wprintf(L"\n");
    }

    ULONG bufLen = 15000;
    MIN_IP_ADAPTER_ADDRESSES *pAddresses = (MIN_IP_ADAPTER_ADDRESSES *)malloc(bufLen);
    ULONG flags = GAA_FLAG_INCLUDE_PREFIX | GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG ret = pGetAdapters(0, flags, NULL, pAddresses, &bufLen);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        free(pAddresses);
        pAddresses = (MIN_IP_ADAPTER_ADDRESSES *)malloc(bufLen);
        if (pAddresses) {
            ret = pGetAdapters(0, flags, NULL, pAddresses, &bufLen);
        }
    }

    if (ret == 0 && pAddresses) {
        for (MIN_IP_ADAPTER_ADDRESSES *adapter = pAddresses; adapter; adapter = adapter->Next) {
            if (adapter->IfType == 24) { /* Skip loopback */
                continue;
            }
            if (adapterFilter[0] != L'\0') {
                if (adapter->FriendlyName &&
                    !MatchWildcard(adapterFilter, adapter->FriendlyName) &&
                    _wcsicmp(adapterFilter, adapter->FriendlyName) != 0) {
                    continue;
                }
            }

            const wchar_t *typePrefix = GetAdapterTypePrefix(adapter->IfType, adapter->FriendlyName, adapter->Description);
            wprintf(L"%s %s:\n\n", typePrefix, adapter->FriendlyName ? adapter->FriendlyName : L"");

            bool isDisconnected = (adapter->OperStatus != 1) || (adapter->FirstUnicastAddress == NULL);

            if (isDisconnected) {
                PrintIpconfigField(L"Media State", L"Media disconnected");
                PrintIpconfigField(L"Connection-specific DNS Suffix", adapter->DnsSuffix ? adapter->DnsSuffix : L"");
                if (showAll) {
                    if (adapter->Description) {
                        PrintIpconfigField(L"Description", adapter->Description);
                    }
                    if (adapter->PhysicalAddressLength > 0) {
                        wchar_t mac[64] = {0};
                        for (DWORD i = 0; i < adapter->PhysicalAddressLength && i < 8; i++) {
                            if (i > 0) wcscat_s(mac, _countof(mac), L"-");
                            wchar_t bStr[8];
                            swprintf_s(bStr, _countof(bStr), L"%02X", adapter->PhysicalAddress[i]);
                            wcscat_s(mac, _countof(mac), bStr);
                        }
                        PrintIpconfigField(L"Physical Address", mac);
                    }
                    bool dhcpOn = (adapter->Flags & 0x0004) != 0;
                    PrintIpconfigField(L"DHCP Enabled", dhcpOn ? L"Yes" : L"No");
                    PrintIpconfigField(L"Autoconfiguration Enabled", L"Yes");
                }
                wprintf(L"\n");
                continue;
            }

            PrintIpconfigField(L"Connection-specific DNS Suffix", adapter->DnsSuffix ? adapter->DnsSuffix : L"");

            if (showAll) {
                if (adapter->Description) {
                    PrintIpconfigField(L"Description", adapter->Description);
                }
                if (adapter->PhysicalAddressLength > 0) {
                    wchar_t mac[64] = {0};
                    for (DWORD i = 0; i < adapter->PhysicalAddressLength && i < 8; i++) {
                        if (i > 0) wcscat_s(mac, _countof(mac), L"-");
                        wchar_t bStr[8];
                        swprintf_s(bStr, _countof(bStr), L"%02X", adapter->PhysicalAddress[i]);
                        wcscat_s(mac, _countof(mac), bStr);
                    }
                    PrintIpconfigField(L"Physical Address", mac);
                }
                bool dhcpOn = (adapter->Flags & 0x0004) != 0;
                PrintIpconfigField(L"DHCP Enabled", dhcpOn ? L"Yes" : L"No");
                PrintIpconfigField(L"Autoconfiguration Enabled", L"Yes");
            }

            /* Unicast addresses */
            for (MIN_IP_ADAPTER_UNICAST_ADDRESS *u = adapter->FirstUnicastAddress; u; u = u->Next) {
                if (!u->Address.lpSockaddr) continue;
                short family = *(const short *)u->Address.lpSockaddr;
                wchar_t addrStr[128] = {0};
                if (!FormatIpAddress(&u->Address, addrStr, _countof(addrStr), pRtl6, pAddrToStr)) continue;

                if (family == 2) { /* IPv4 */
                    if (showAll) {
                        wcscat_s(addrStr, _countof(addrStr), L"(Preferred)");
                    }
                    PrintIpconfigField(L"IPv4 Address", addrStr);

                    wchar_t maskStr[32] = {0};
                    PrefixLengthToSubnetMask(u->OnLinkPrefixLength, maskStr, _countof(maskStr));
                    PrintIpconfigField(L"Subnet Mask", maskStr);
                } else if (family == 23) { /* IPv6 */
                    const uint8_t *ip6 = (const uint8_t *)u->Address.lpSockaddr + 8;
                    const wchar_t *lbl = L"IPv6 Address";
                    if (ip6[0] == 0xFE && (ip6[1] & 0xC0) == 0x80) {
                        lbl = L"Link-local IPv6 Address";
                    } else if (u->SuffixOrigin == 3) {
                        lbl = L"Temporary IPv6 Address";
                    }
                    if (showAll) {
                        wcscat_s(addrStr, _countof(addrStr), L"(Preferred)");
                    }
                    PrintIpconfigField(lbl, addrStr);
                }
            }

            /* Gateways */
            bool firstGw = true;
            for (MIN_IP_ADAPTER_GATEWAY_ADDRESS *g = adapter->FirstGatewayAddress; g; g = g->Next) {
                wchar_t gwStr[128] = {0};
                if (FormatIpAddress(&g->Address, gwStr, _countof(gwStr), pRtl6, pAddrToStr)) {
                    if (firstGw) {
                        PrintIpconfigField(L"Default Gateway", gwStr);
                        firstGw = false;
                    } else {
                        wprintf(L"                                       %s\n", gwStr);
                    }
                }
            }
            if (firstGw) {
                PrintIpconfigField(L"Default Gateway", L"");
            }

            if (showAll) {
                /* DHCP Server */
                if (adapter->Dhcpv4Server.lpSockaddr) {
                    wchar_t dhcpStr[128] = {0};
                    if (FormatIpAddress(&adapter->Dhcpv4Server, dhcpStr, _countof(dhcpStr), pRtl6, pAddrToStr)) {
                        PrintIpconfigField(L"DHCP Server", dhcpStr);
                    }
                }

                /* DNS Servers */
                bool firstDns = true;
                for (MIN_IP_ADAPTER_DNS_SERVER_ADDRESS *d = adapter->FirstDnsServerAddress; d; d = d->Next) {
                    wchar_t dnsStr[128] = {0};
                    if (FormatIpAddress(&d->Address, dnsStr, _countof(dnsStr), pRtl6, pAddrToStr)) {
                        if (firstDns) {
                            PrintIpconfigField(L"DNS Servers", dnsStr);
                            firstDns = false;
                        } else {
                            wprintf(L"                                       %s\n", dnsStr);
                        }
                    }
                }

                PrintIpconfigField(L"NetBIOS over Tcpip", L"Enabled");
            }

            wprintf(L"\n");
        }
    }

    if (pAddresses) free(pAddresses);
    if (hWs2) FreeLibrary(hWs2);
    FreeLibrary(hIphlp);
    return 0;
}

int Builtin_Testport(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t host[256] = {0}, port[32] = {0};
    if (!ReadTokenEx(&cursor, host, _countof(host), true) ||
        !ReadTokenEx(&cursor, port, _countof(port), true)) {
        wprintf(L"Usage: testport <host> <port>\n");
        return 1;
    }

    HMODULE hWs2 = LoadLibraryW(L"ws2_32.dll");
    if (!hWs2) return 1;
    PFN_WSAStartup pStartup = (PFN_WSAStartup)(void *)GetProcAddress(hWs2, "WSAStartup");
    PFN_WSACleanup pCleanup = (PFN_WSACleanup)(void *)GetProcAddress(hWs2, "WSACleanup");
    PFN_GetAddrInfoW pGetAddr = (PFN_GetAddrInfoW)(void *)GetProcAddress(hWs2, "GetAddrInfoW");
    PFN_FreeAddrInfoW pFreeAddr = (PFN_FreeAddrInfoW)(void *)GetProcAddress(hWs2, "FreeAddrInfoW");
    PFN_socket pSocket = (PFN_socket)(void *)GetProcAddress(hWs2, "socket");
    PFN_connect pConnect = (PFN_connect)(void *)GetProcAddress(hWs2, "connect");
    PFN_closesocket pCloseSock = (PFN_closesocket)(void *)GetProcAddress(hWs2, "closesocket");

    uint8_t wsaData[512];
    if (!pStartup || !pCleanup || !pGetAddr || !pFreeAddr || !pSocket || !pConnect || !pCloseSock ||
        pStartup(0x0202, wsaData) != 0) {
        FreeLibrary(hWs2);
        return 1;
    }

    MinAddrInfoW hints = {0};
    hints.ai_socktype = 1;
    hints.ai_protocol = 6;
    MinAddrInfoW *res = NULL;
    if (pGetAddr(host, port, &hints, &res) != 0 || !res) {
        wprintf(L"Could not resolve %s:%s\n", host, port);
        pCleanup();
        FreeLibrary(hWs2);
        return 1;
    }

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    bool connected = false;
    for (MinAddrInfoW *p = res; p; p = p->ai_next) {
        uintptr_t s = pSocket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == (uintptr_t)(~0ULL)) continue;
        if (pConnect(s, p->ai_addr, (int)p->ai_addrlen) == 0) {
            pCloseSock(s);
            connected = true;
            break;
        }
        pCloseSock(s);
    }

    QueryPerformanceCounter(&t1);
    double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;

    pFreeAddr(res);
    pCleanup();
    FreeLibrary(hWs2);

    if (connected) {
        wprintf(L"TCP %s:%s -> OPEN (%.2f ms)\n", host, port, ms);
        return 0;
    } else {
        wprintf(L"TCP %s:%s -> CLOSED/UNREACHABLE\n", host, port);
        return 1;
    }
}

typedef LSTATUS (WINAPI *PFN_RegOpenKeyExW)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY);
typedef LSTATUS (WINAPI *PFN_RegCreateKeyExW)(HKEY, LPCWSTR, DWORD, LPWSTR, DWORD, REGSAM, LPSECURITY_ATTRIBUTES, PHKEY, LPDWORD);
typedef LSTATUS (WINAPI *PFN_RegQueryValueExW)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LSTATUS (WINAPI *PFN_RegSetValueExW)(HKEY, LPCWSTR, DWORD, DWORD, const BYTE *, DWORD);
typedef LSTATUS (WINAPI *PFN_RegDeleteValueW)(HKEY, LPCWSTR);
typedef LSTATUS (WINAPI *PFN_RegEnumValueW)(HKEY, DWORD, LPWSTR, LPDWORD, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LSTATUS (WINAPI *PFN_RegEnumKeyExW)(HKEY, DWORD, LPWSTR, LPDWORD, LPDWORD, LPWSTR, LPDWORD, PFILETIME);
typedef LSTATUS (WINAPI *PFN_RegDeleteKeyW)(HKEY, LPCWSTR);
typedef LSTATUS (WINAPI *PFN_RegCloseKey)(HKEY);

static bool ParseRootRegistryKey(const wchar_t *fullKey, HKEY *outRoot, const wchar_t **outSubKey) {
    const wchar_t *slash = wcschr(fullKey, L'\\');
    size_t rootLen = slash ? (size_t)(slash - fullKey) : wcslen(fullKey);
    *outSubKey = slash ? (slash + 1) : L"";

    if (_wcsnicmp(fullKey, L"HKLM", rootLen) == 0 || _wcsnicmp(fullKey, L"HKEY_LOCAL_MACHINE", rootLen) == 0) {
        *outRoot = HKEY_LOCAL_MACHINE;
        return true;
    }
    if (_wcsnicmp(fullKey, L"HKCU", rootLen) == 0 || _wcsnicmp(fullKey, L"HKEY_CURRENT_USER", rootLen) == 0) {
        *outRoot = HKEY_CURRENT_USER;
        return true;
    }
    if (_wcsnicmp(fullKey, L"HKCR", rootLen) == 0 || _wcsnicmp(fullKey, L"HKEY_CLASSES_ROOT", rootLen) == 0) {
        *outRoot = HKEY_CLASSES_ROOT;
        return true;
    }
    if (_wcsnicmp(fullKey, L"HKU", rootLen) == 0 || _wcsnicmp(fullKey, L"HKEY_USERS", rootLen) == 0) {
        *outRoot = HKEY_USERS;
        return true;
    }
    return false;
}

int Builtin_Reg(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t op[32] = {0}, keyPath[512] = {0}, valName[256] = {0}, valData[1024] = {0};
    if (!ReadTokenEx(&cursor, op, _countof(op), true) ||
        !ReadTokenEx(&cursor, keyPath, _countof(keyPath), true)) {
        wprintf(L"Usage: reg <query|set|delete> <HKCU\\SubKey> [value] [data]\n");
        return 1;
    }
    ReadTokenEx(&cursor, valName, _countof(valName), true);
    ReadTokenEx(&cursor, valData, _countof(valData), true);

    HKEY root = NULL;
    const wchar_t *subKey = NULL;
    if (!ParseRootRegistryKey(keyPath, &root, &subKey)) {
        wprintf(L"Invalid root key in '%s' (use HKCU, HKLM, HKCR, or HKU).\n", keyPath);
        return 1;
    }

    HMODULE hAdv = LoadLibraryW(L"advapi32.dll");
    if (!hAdv) return 1;
    PFN_RegOpenKeyExW pOpen = (PFN_RegOpenKeyExW)(void *)GetProcAddress(hAdv, "RegOpenKeyExW");
    PFN_RegCreateKeyExW pCreate = (PFN_RegCreateKeyExW)(void *)GetProcAddress(hAdv, "RegCreateKeyExW");
    PFN_RegQueryValueExW pQuery = (PFN_RegQueryValueExW)(void *)GetProcAddress(hAdv, "RegQueryValueExW");
    PFN_RegSetValueExW pSet = (PFN_RegSetValueExW)(void *)GetProcAddress(hAdv, "RegSetValueExW");
    PFN_RegDeleteValueW pDelVal = (PFN_RegDeleteValueW)(void *)GetProcAddress(hAdv, "RegDeleteValueW");
    PFN_RegDeleteKeyW pDelKey = (PFN_RegDeleteKeyW)(void *)GetProcAddress(hAdv, "RegDeleteKeyW");
    PFN_RegEnumValueW pEnumVal = (PFN_RegEnumValueW)(void *)GetProcAddress(hAdv, "RegEnumValueW");
    PFN_RegCloseKey pClose = (PFN_RegCloseKey)(void *)GetProcAddress(hAdv, "RegCloseKey");

    int rc = 1;
    if (_wcsicmp(op, L"query") == 0 && pOpen && pQuery && pEnumVal && pClose) {
        HKEY hKey = NULL;
        if (pOpen(root, subKey, 0, KEY_READ, &hKey) == 0) {
            if (valName[0]) {
                DWORD type = 0;
                uint8_t data[2048] = {0};
                DWORD dataSize = sizeof(data) - 2;
                if (pQuery(hKey, valName, NULL, &type, data, &dataSize) == 0) {
                    if (type == REG_SZ || type == REG_EXPAND_SZ) {
                        wprintf(L"    %s    REG_SZ    %s\n", valName, (const wchar_t *)data);
                    } else if (type == REG_DWORD && dataSize >= sizeof(DWORD)) {
                        DWORD d = 0;
                        memcpy(&d, data, sizeof(DWORD));
                        wprintf(L"    %s    REG_DWORD    0x%lx (%lu)\n", valName, d, d);
                    }
                    rc = 0;
                } else {
                    wprintf(L"ERROR: The system was unable to find the specified registry value.\n");
                }
            } else {
                wprintf(L"\n%s\n", keyPath);
                for (DWORD idx = 0; ; idx++) {
                    wchar_t vName[256] = {0};
                    DWORD vNameLen = _countof(vName);
                    DWORD type = 0;
                    uint8_t data[2048] = {0};
                    DWORD dataSize = sizeof(data) - 2;
                    if (pEnumVal(hKey, idx, vName, &vNameLen, NULL, &type, data, &dataSize) != 0) break;
                    if (type == REG_SZ || type == REG_EXPAND_SZ) {
                        wprintf(L"    %s    REG_SZ    %s\n", vName[0] ? vName : L"(Default)", (const wchar_t *)data);
                    } else if (type == REG_DWORD && dataSize >= sizeof(DWORD)) {
                        DWORD d = 0;
                        memcpy(&d, data, sizeof(DWORD));
                        wprintf(L"    %s    REG_DWORD    0x%lx (%lu)\n", vName[0] ? vName : L"(Default)", d, d);
                    }
                }
                rc = 0;
            }
            pClose(hKey);
        } else {
            wprintf(L"ERROR: The system was unable to find the specified registry key.\n");
        }
    } else if ((_wcsicmp(op, L"set") == 0 || _wcsicmp(op, L"add") == 0) && pCreate && pSet && pClose) {
        if (!valName[0]) {
            wprintf(L"Usage: reg set <key> <value> <data>\n");
        } else {
            HKEY hKey = NULL;
            if (pCreate(root, subKey, 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) == 0) {
                DWORD byteLen = (DWORD)((wcslen(valData) + 1) * sizeof(wchar_t));
                if (pSet(hKey, valName, 0, REG_SZ, (const BYTE *)valData, byteLen) == 0) {
                    wprintf(L"The operation completed successfully.\n");
                    rc = 0;
                }
                pClose(hKey);
            }
        }
    } else if (_wcsicmp(op, L"delete") == 0) {
        if (valName[0] && pOpen && pDelVal && pClose) {
            HKEY hKey = NULL;
            if (pOpen(root, subKey, 0, KEY_SET_VALUE, &hKey) == 0) {
                if (pDelVal(hKey, valName) == 0) {
                    wprintf(L"The operation completed successfully.\n");
                    rc = 0;
                } else {
                    wprintf(L"ERROR: The system was unable to find the specified registry value.\n");
                }
                pClose(hKey);
            } else {
                wprintf(L"ERROR: The system was unable to find the specified registry key.\n");
            }
        } else if (!valName[0] && pDelKey) {
            if (pDelKey(root, subKey) == 0) {
                wprintf(L"The operation completed successfully.\n");
                rc = 0;
            } else {
                wprintf(L"ERROR: The system was unable to find or delete the specified registry key.\n");
            }
        }
    }

    FreeLibrary(hAdv);
    return rc;
}

typedef struct MinServiceStatusProcess {
    DWORD dwServiceType;
    DWORD dwCurrentState;
    DWORD dwControlsAccepted;
    DWORD dwWin32ExitCode;
    DWORD dwServiceSpecificExitCode;
    DWORD dwCheckPoint;
    DWORD dwWaitHint;
    DWORD dwProcessId;
    DWORD dwServiceFlags;
} MinServiceStatusProcess;

typedef struct MinEnumServiceStatusProcessW {
    LPWSTR lpServiceName;
    LPWSTR lpDisplayName;
    MinServiceStatusProcess ServiceStatusProcess;
} MinEnumServiceStatusProcessW;

typedef LPVOID (WINAPI *PFN_OpenSCManagerW)(LPCWSTR, LPCWSTR, DWORD);
typedef BOOL   (WINAPI *PFN_EnumServicesStatusExW)(LPVOID, int, DWORD, DWORD, LPBYTE, DWORD, LPDWORD, LPDWORD, LPDWORD, LPCWSTR);
typedef BOOL   (WINAPI *PFN_CloseServiceHandle)(LPVOID);

int Builtin_Services(wchar_t *args) {
    wchar_t filter[256] = {0};
    if (args && *args) ParseSinglePath(args, filter, _countof(filter));

    HMODULE hAdv = LoadLibraryW(L"advapi32.dll");
    if (!hAdv) return 1;
    PFN_OpenSCManagerW pOpenSC = (PFN_OpenSCManagerW)(void *)GetProcAddress(hAdv, "OpenSCManagerW");
    PFN_EnumServicesStatusExW pEnumSC = (PFN_EnumServicesStatusExW)(void *)GetProcAddress(hAdv, "EnumServicesStatusExW");
    PFN_CloseServiceHandle pCloseSC = (PFN_CloseServiceHandle)(void *)GetProcAddress(hAdv, "CloseServiceHandle");

    if (!pOpenSC || !pEnumSC || !pCloseSC) {
        FreeLibrary(hAdv);
        return 1;
    }

    LPVOID hScm = pOpenSC(NULL, NULL, 0x0004);
    if (!hScm) {
        FreeLibrary(hAdv);
        wprintf(L"Could not open Service Control Manager.\n");
        return 1;
    }

    DWORD bytesNeeded = 0, servicesReturned = 0, resumeHandle = 0;
    pEnumSC(hScm, 0, 0x30, 0x03, NULL, 0, &bytesNeeded, &servicesReturned, &resumeHandle, NULL);
    if (bytesNeeded == 0) {
        pCloseSC(hScm);
        FreeLibrary(hAdv);
        return 1;
    }

    uint8_t *buf = NULL;
    DWORD bufSize = 0;
    BOOL bSuccess = FALSE;

    for (int retry = 0; retry < 5; retry++) {
        bufSize = bytesNeeded + 8192;
        free(buf);
        buf = (uint8_t *)malloc(bufSize);
        if (!buf) break;
        resumeHandle = 0;
        servicesReturned = 0;
        bSuccess = pEnumSC(hScm, 0, 0x30, 0x03, buf, bufSize, &bytesNeeded, &servicesReturned, &resumeHandle, NULL);
        if (bSuccess || GetLastError() != ERROR_MORE_DATA) break;
    }

    if (bSuccess && buf) {
        wprintf(L"%-10s  %-8s  %-28s  %s\n", L"STATE", L"PID", L"SERVICE NAME", L"DISPLAY NAME");
        wprintf(L"----------  --------  ----------------------------  --------------------------------\n");
        MinEnumServiceStatusProcessW *entries = (MinEnumServiceStatusProcessW *)buf;
        for (DWORD i = 0; i < servicesReturned; i++) {
            if (filter[0] &&
                !FindSubstringI(entries[i].lpServiceName, filter) &&
                !FindSubstringI(entries[i].lpDisplayName, filter)) {
                continue;
            }
            const wchar_t *stateStr = L"OTHER";
            switch (entries[i].ServiceStatusProcess.dwCurrentState) {
                case 1: stateStr = L"STOPPED"; break;
                case 2: stateStr = L"START_PND"; break;
                case 3: stateStr = L"STOP_PND"; break;
                case 4: stateStr = L"RUNNING"; break;
                case 7: stateStr = L"PAUSED"; break;
            }
            wprintf(L"%-10s  %-8lu  %-28.28s  %s\n",
                    stateStr,
                    entries[i].ServiceStatusProcess.dwProcessId,
                    entries[i].lpServiceName,
                    entries[i].lpDisplayName);
        }
    }
    free(buf);
    pCloseSC(hScm);
    FreeLibrary(hAdv);
    return 0;
}

int Builtin_Read(wchar_t *args) {
    wchar_t *cursor = args ? args : L"";
    wchar_t token[256] = {0};
    wchar_t prompt[256] = {0};
    wchar_t vars[32][256] = {{0}};
    int varCount = 0;
    bool rawMode = false;
    int maxChars = -1;
    wchar_t delimChar = L'\n';

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (token[0] == L'-' && token[1] != L'\0' && varCount == 0) {
            if (wcscmp(token, L"-r") == 0) {
                rawMode = true;
            } else if (wcscmp(token, L"-s") == 0) {
                /* silent */
            } else if (wcscmp(token, L"-p") == 0) {
                ReadTokenEx(&cursor, prompt, _countof(prompt), true);
            } else if (wcscmp(token, L"-n") == 0) {
                wchar_t nTok[32] = {0};
                if (ReadTokenEx(&cursor, nTok, _countof(nTok), true)) {
                    maxChars = _wtoi(nTok);
                }
            } else if (wcscmp(token, L"-d") == 0) {
                wchar_t dTok[32] = {0};
                if (ReadTokenEx(&cursor, dTok, _countof(dTok), true)) {
                    delimChar = dTok[0];
                }
            } else {
                for (size_t fi = 1; token[fi]; fi++) {
                    if (token[fi] == L'r') rawMode = true;
                }
            }
        } else if (varCount < 32) {
            wcscpy_s(vars[varCount++], 256, token);
        }
    }
    if (varCount == 0) {
        wcscpy_s(vars[varCount++], 256, L"REPLY");
    }
    for (int i = 0; i < varCount; i++) {
        if (IsReadonlyVar(vars[i])) {
            wprintf(L"sh: %s: readonly variable\n", vars[i]);
            return 1;
        }
    }
    if (prompt[0]) {
        wprintf(L"%s", prompt);
        fflush(stdout);
    }

    wchar_t rawBuf[MAX_CMD_LEN] = {0};
    if (maxChars > 0 || delimChar != L'\n') {
        size_t pos = 0;
        wint_t ch;
        bool gotAny = false;
        while ((maxChars < 0 || (int)pos < maxChars) && pos + 1 < _countof(rawBuf)) {
            ch = fgetwc(stdin);
            if (ch == WEOF) break;
            gotAny = true;
            if ((wchar_t)ch == delimChar) break;
            if (delimChar == L'\n' && (wchar_t)ch == L'\r') continue;
            rawBuf[pos++] = (wchar_t)ch;
        }
        rawBuf[pos] = L'\0';
        if (!gotAny) return 1;
    } else {
        if (!fgetws(rawBuf, _countof(rawBuf), stdin)) return 1;
        size_t len = wcslen(rawBuf);
        while (len > 0 && (rawBuf[len - 1] == L'\n' || rawBuf[len - 1] == L'\r')) rawBuf[--len] = L'\0';
    }

    wchar_t buf[MAX_CMD_LEN] = {0};
    if (!rawMode) {
        size_t di = 0;
        for (size_t si = 0; rawBuf[si] && di + 1 < _countof(buf); si++) {
            if (rawBuf[si] == L'\\' && rawBuf[si + 1] != L'\0') {
                si++;
            }
            buf[di++] = rawBuf[si];
        }
        buf[di] = L'\0';
    } else {
        wcscpy_s(buf, _countof(buf), rawBuf);
    }

    wchar_t ifs[64] = L" \t\n";
    SetLastError(0);
    DWORD ifsLen = GetEnvironmentVariableW(L"IFS", ifs, _countof(ifs));
    if (ifsLen == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND) {
        wcscpy_s(ifs, _countof(ifs), L" \t\n");
    } else if (ifsLen == 0) {
        ifs[0] = L'\0';
    }

    if (ifs[0] == L'\0') {
        SetEnvironmentVariableW(vars[0], buf);
        for (int i = 1; i < varCount; i++) SetEnvironmentVariableW(vars[i], L"");
        return 0;
    }

    const wchar_t *p = buf;
    for (int vi = 0; vi < varCount; vi++) {
        while (*p && (*p == L' ' || *p == L'\t' || *p == L'\n') && wcschr(ifs, *p) != NULL) p++;
        if (vi == varCount - 1) {
            wchar_t tail[MAX_CMD_LEN] = {0};
            wcscpy_s(tail, _countof(tail), p);
            size_t tl = wcslen(tail);
            while (tl > 0 && (tail[tl - 1] == L' ' || tail[tl - 1] == L'\t' || tail[tl - 1] == L'\n') && wcschr(ifs, tail[tl - 1]) != NULL) {
                tail[--tl] = L'\0';
            }
            SetEnvironmentVariableW(vars[vi], tail);
            break;
        }
        wchar_t field[MAX_CMD_LEN] = {0};
        size_t fi = 0;
        while (*p && wcschr(ifs, *p) == NULL && fi + 1 < _countof(field)) {
            field[fi++] = *p++;
        }
        field[fi] = L'\0';
        SetEnvironmentVariableW(vars[vi], field);
        while (*p && (*p == L' ' || *p == L'\t' || *p == L'\n') && wcschr(ifs, *p) != NULL) p++;
        if (*p && wcschr(ifs, *p) != NULL && *p != L' ' && *p != L'\t' && *p != L'\n') {
            p++;
        }
    }
    return 0;
}

int Builtin_Mktemp(wchar_t *args) {
    bool makeDir = false;
    bool quiet = false;
    wchar_t baseDir[MAX_PATH_LEN] = {0};
    wchar_t tmpl[MAX_PATH_LEN] = {0};
    wchar_t *cursor = args ? args : L"";
    wchar_t token[MAX_PATH_LEN] = {0};

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (wcscmp(token, L"-d") == 0 || wcscmp(token, L"--directory") == 0) {
            makeDir = true;
        } else if (wcscmp(token, L"-q") == 0 || wcscmp(token, L"--quiet") == 0) {
            quiet = true;
        } else if (wcscmp(token, L"-t") == 0) {
            /* use temp dir */
        } else if (wcscmp(token, L"-p") == 0 || wcscmp(token, L"--tmpdir") == 0) {
            ReadPathToken(&cursor, baseDir, _countof(baseDir));
        } else if (wcsncmp(token, L"--tmpdir=", 9) == 0) {
            wcscpy_s(baseDir, _countof(baseDir), token + 9);
        } else if (token[0] != L'-' && !tmpl[0]) {
            wcscpy_s(tmpl, _countof(tmpl), token);
        }
    }

    if (!baseDir[0]) {
        GetTempPathW(_countof(baseDir), baseDir);
    }
    size_t bl = wcslen(baseDir);
    while (bl > 0 && (baseDir[bl - 1] == L'\\' || baseDir[bl - 1] == L'/')) baseDir[--bl] = L'\0';

    if (!tmpl[0]) {
        wcscpy_s(tmpl, _countof(tmpl), L"tmp.XXXXXX");
    }

    wchar_t fullTmpl[MAX_PATH_LEN] = {0};
    if (wcschr(tmpl, L'\\') || wcschr(tmpl, L'/')) {
        NormalizePosixPath(tmpl, fullTmpl, _countof(fullTmpl));
    } else {
        swprintf_s(fullTmpl, _countof(fullTmpl), L"%s\\%s", baseDir, tmpl);
    }

    static const wchar_t kChars[] = L"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    LARGE_INTEGER qpc;
    QueryPerformanceCounter(&qpc);
    unsigned int seed = (unsigned int)(qpc.LowPart ^ GetTickCount() ^ GetCurrentProcessId());

    for (int attempt = 0; attempt < 64; attempt++) {
        wchar_t candidate[MAX_PATH_LEN];
        wcscpy_s(candidate, _countof(candidate), fullTmpl);
        size_t cl = wcslen(candidate);
        size_t xi = cl;
        while (xi > 0 && candidate[xi - 1] == L'X') {
            seed = seed * 1664525u + 1013904223u + (unsigned int)attempt;
            candidate[xi - 1] = kChars[seed % 62];
            xi--;
        }
        if (xi == cl) {
            seed = seed * 1664525u + 1013904223u;
            swprintf_s(candidate, _countof(candidate), L"%s.%06u", fullTmpl, seed % 1000000u);
        }

        if (makeDir) {
            if (CreateDirectoryW(candidate, NULL)) {
                wprintf(L"%s\n", candidate);
                return 0;
            }
        } else {
            HANDLE h = CreateFileW(candidate, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                CloseHandle(h);
                wprintf(L"%s\n", candidate);
                return 0;
            }
        }
    }

    if (!quiet) wprintf(L"mktemp: failed to create temporary %s\n", makeDir ? L"directory" : L"file");
    return 1;
}

int Builtin_Xargs(wchar_t *args) {
    const wchar_t *baseCmd = (args && *args) ? args : L"echo";
    wchar_t *fullCmd = calloc(MAX_CMD_LEN, sizeof(wchar_t));
    wchar_t *line = calloc(MAX_CMD_LEN, sizeof(wchar_t));
    if (!fullCmd || !line) {
        free(fullCmd);
        free(line);
        return 1;
    }

    wcscpy_s(fullCmd, MAX_CMD_LEN, baseCmd);
    size_t itemCount = 0;
    while (fgetws(line, MAX_CMD_LEN, stdin)) {
        size_t lineLen = wcslen(line);
        while (lineLen > 0 && (line[lineLen - 1] == L'\r' || line[lineLen - 1] == L'\n')) line[--lineLen] = L'\0';
        wchar_t *cursor = line;
        wchar_t tok[MAX_PATH_LEN];
        while (ReadTokenEx(&cursor, tok, _countof(tok), true)) {
            if (wcspbrk(tok, L"\"`$%&|;^<>!()\r\n") != NULL) {
                fwprintf(stderr, L"xargs: skipping argument with quotes or shell metacharacters: %s\n", tok);
                continue;
            }
            size_t cmdLen = wcslen(fullCmd);
            size_t tokLen = wcslen(tok);
            if (cmdLen + tokLen + 4 >= MAX_CMD_LEN) {
                if (itemCount > 0) {
                    ExecuteCommand(fullCmd);
                    wcscpy_s(fullCmd, MAX_CMD_LEN, baseCmd);
                    itemCount = 0;
                    cmdLen = wcslen(fullCmd);
                }
            }
            if (cmdLen + tokLen + 4 < MAX_CMD_LEN) {
                wcscat_s(fullCmd, MAX_CMD_LEN, L" \"");
                wcscat_s(fullCmd, MAX_CMD_LEN, tok);
                wcscat_s(fullCmd, MAX_CMD_LEN, L"\"");
                itemCount++;
            } else {
                fwprintf(stderr, L"xargs: argument too long: %s\n", tok);
            }
        }
    }

    int rc = 0;
    if (itemCount > 0) {
        rc = ExecuteCommand(fullCmd);
    }
    free(fullCmd);
    free(line);
    return rc;
}

static const wchar_t *JsonSkipWs(const wchar_t *p) {
    while (*p && iswspace(*p)) p++;
    return p;
}

static const wchar_t *JsonSkipValue(const wchar_t *p) {
    p = JsonSkipWs(p);
    if (*p == L'"') {
        p++;
        while (*p) {
            if (*p == L'\\' && p[1]) { p += 2; continue; }
            if (*p == L'"') return p + 1;
            p++;
        }
        return p;
    }
    if (*p == L'{' || *p == L'[') {
        wchar_t stack[512];
        int top = 0;
        stack[top++] = (*p == L'{') ? L'}' : L']';
        p++;
        while (*p && top > 0) {
            if (*p == L'"') {
                p = JsonSkipValue(p);
                continue;
            }
            if (*p == L'{') {
                if (top < (int)_countof(stack)) stack[top++] = L'}';
            } else if (*p == L'[') {
                if (top < (int)_countof(stack)) stack[top++] = L']';
            } else if (*p == L'}' || *p == L']') {
                if (top > 0) top--;
            }
            p++;
        }
        return p;
    }
    while (*p && !iswspace(*p) && *p != L',' && *p != L'}' && *p != L']') p++;
    return p;
}

int Builtin_Json(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t keyPath[256] = {0};
    wchar_t filePath[MAX_PATH_LEN] = {0};

    if (!ReadTokenEx(&cursor, keyPath, _countof(keyPath), true)) {
        wprintf(L"Usage: json <key.path> [file]\n");
        return 1;
    }
    ReadPathToken(&cursor, filePath, _countof(filePath));

    FILE *f = stdin;
    if (filePath[0]) {
        if (_wfopen_s(&f, filePath, L"rt, ccs=UTF-8") != 0 || !f) {
            wprintf(L"json: cannot open %s\n", filePath);
            return 1;
        }
    }

    size_t cap = 65536, len = 0;
    wchar_t *doc = (wchar_t *)calloc(cap, sizeof(wchar_t));
    wchar_t line[2048];
    if (!doc) {
        if (f != stdin) fclose(f);
        return 1;
    }
    while (fgetws(line, _countof(line), f)) {
        size_t l = wcslen(line);
        if (len + l + 2 >= cap) {
            size_t newCap = cap * 2;
            if (newCap < len + l + 2) newCap = len + l + 65536;
            wchar_t *newDoc = (wchar_t *)realloc(doc, newCap * sizeof(wchar_t));
            if (!newDoc) break;
            doc = newDoc;
            cap = newCap;
        }
        wcscpy_s(doc + len, cap - len, line);
        len += l;
    }
    if (f != stdin) fclose(f);

    const wchar_t *cur = JsonSkipWs(doc);
    wchar_t pathCopy[256];
    wcscpy_s(pathCopy, _countof(pathCopy), keyPath);
    wchar_t *pPath = pathCopy;
    if (*pPath == L'.') pPath++;

    wchar_t *ctx = NULL;
    for (wchar_t *seg = wcstok_s(pPath, L".[]", &ctx); seg && *seg; seg = wcstok_s(NULL, L".[]", &ctx)) {
        cur = JsonSkipWs(cur);
        if (wcscmp(seg, L"length") == 0) {
            if (*cur == L'[') {
                cur++;
                int count = 0;
                while (*cur) {
                    cur = JsonSkipWs(cur);
                    if (*cur == L']' || !*cur) break;
                    if (*cur == L',') { cur++; continue; }
                    count++;
                    cur = JsonSkipValue(cur);
                }
                wprintf(L"%d\n", count);
                free(doc);
                return 0;
            } else if (*cur == L'"') {
                const wchar_t *end = JsonSkipValue(cur);
                int strLen = (end > cur + 2) ? (int)(end - cur - 2) : 0;
                wprintf(L"%d\n", strLen);
                free(doc);
                return 0;
            }
        }
        if (*cur == L'{') {
            cur++;
            bool foundKey = false;
            while (*cur) {
                cur = JsonSkipWs(cur);
                if (*cur == L'}') break;
                if (*cur == L',') { cur++; continue; }
                const wchar_t *kStart = NULL;
                const wchar_t *kEnd = NULL;
                size_t kLen = 0;
                if (*cur == L'"') {
                    kStart = cur + 1;
                    kEnd = JsonSkipValue(cur);
                    kLen = (kEnd > kStart + 1) ? (size_t)(kEnd - kStart - 1) : 0;
                } else {
                    kStart = cur;
                    kEnd = cur;
                    while (*kEnd && !iswspace(*kEnd) && *kEnd != L':' && *kEnd != L',' && *kEnd != L'}') kEnd++;
                    kLen = (size_t)(kEnd - kStart);
                }
                cur = JsonSkipWs(kEnd);
                if (*cur != L':') break;
                cur = JsonSkipWs(cur + 1);
                if (wcslen(seg) == kLen && wcsncmp(kStart, seg, kLen) == 0) {
                    foundKey = true;
                    break;
                }
                cur = JsonSkipValue(cur);
            }
            if (!foundKey) {
                free(doc);
                return 1;
            }
        } else if (*cur == L'[') {
            int targetIdx = _wtoi(seg);
            cur++;
            int idx = 0;
            bool foundIdx = false;
            while (*cur) {
                cur = JsonSkipWs(cur);
                if (*cur == L']') break;
                if (*cur == L',') { cur++; continue; }
                if (idx == targetIdx) {
                    foundIdx = true;
                    break;
                }
                cur = JsonSkipValue(cur);
                idx++;
            }
            if (!foundIdx) {
                free(doc);
                return 1;
            }
        } else {
            free(doc);
            return 1;
        }
    }

    cur = JsonSkipWs(cur);
    const wchar_t *valEnd = JsonSkipValue(cur);
    if (*cur == L'"' && valEnd > cur + 1) {
        wprintf(L"%.*s\n", (int)(valEnd - cur - 2), cur + 1);
    } else if (valEnd > cur) {
        wprintf(L"%.*s\n", (int)(valEnd - cur), cur);
    }
    free(doc);
    return 0;
}

int Builtin_Ini(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t op[32] = {0}, file[MAX_PATH_LEN] = {0}, section[128] = {0}, key[128] = {0}, val[512] = {0};
    if (!ReadTokenEx(&cursor, op, _countof(op), true) ||
        !ReadPathToken(&cursor, file, _countof(file)) ||
        !ReadTokenEx(&cursor, section, _countof(section), true) ||
        !ReadTokenEx(&cursor, key, _countof(key), true)) {
        wprintf(L"Usage: ini <get|set> <file.ini> <section> <key> [value]\n");
        return 1;
    }

    wchar_t fullPath[MAX_PATH_LEN] = {0};
    if (!GetFullPathNameW(file, _countof(fullPath), fullPath, NULL)) {
        wcscpy_s(fullPath, _countof(fullPath), file);
    }

    if (_wcsicmp(op, L"get") == 0) {
        wchar_t out[1024] = {0};
        DWORD n = GetPrivateProfileStringW(section, key, L"", out, _countof(out), fullPath);
        if (n == 0 && GetLastError() != 0) return 1;
        wprintf(L"%s\n", out);
        return 0;
    } else if (_wcsicmp(op, L"set") == 0) {
        ReadTokenEx(&cursor, val, _countof(val), true);
        if (!WritePrivateProfileStringW(section, key, val, fullPath)) {
            wprintf(L"ini: could not write to %s\n", fullPath);
            return 1;
        }
        return 0;
    }
    wprintf(L"Usage: ini <get|set> <file.ini> <section> <key> [value]\n");
    return 1;
}

typedef struct IpOptionInformation {
    uint8_t  Ttl;
    uint8_t  Tos;
    uint8_t  Flags;
    uint8_t  OptionsSize;
    uint8_t *OptionsData;
} IpOptionInformation;

typedef struct IcmpEchoReply {
    uint32_t Address;
    uint32_t Status;
    uint32_t RoundTripTime;
    uint16_t DataSize;
    uint16_t Reserved;
    void    *Data;
    IpOptionInformation Options;
} IcmpEchoReply;

typedef HANDLE (WINAPI *PFN_IcmpCreateFile)(void);
typedef BOOL   (WINAPI *PFN_IcmpCloseHandle)(HANDLE);
typedef DWORD  (WINAPI *PFN_IcmpSendEcho)(HANDLE, uint32_t, void *, uint16_t,
                                          IpOptionInformation *, void *, DWORD, DWORD);

int Builtin_Ping(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t host[256] = {0};
    int count = 4;
    bool continuous = false;
    DWORD timeoutMs = 2000;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (wcscmp(token, L"-n") == 0) {
            wchar_t nstr[32];
            if (ReadTokenEx(&cursor, nstr, _countof(nstr), true)) {
                count = _wtoi(nstr);
                if (count < 1) count = 1;
                if (count > 100) count = 100;
            }
        } else if (wcscmp(token, L"-t") == 0) {
            continuous = true;
        } else if (wcscmp(token, L"-w") == 0) {
            wchar_t wstr[32];
            unsigned long long wms = 0;
            if (!ReadTokenEx(&cursor, wstr, _countof(wstr), true) ||
                !ParseUnsignedCount(wstr, &wms) || wms < 1 || wms > MAXDWORD) {
                wprintf(L"Bad value for option -w.\n");
                return 1;
            }
            timeoutMs = (DWORD)wms;
        } else if (token[0] == L'-' && token[1]) {
            wprintf(L"Unsupported option '%s' (ping supports -n, -t, -w).\n", token);
            return 1;
        } else if (!host[0]) {
            wcscpy_s(host, _countof(host), token);
        }
    }

    if (!host[0]) {
        wprintf(L"Usage: ping [-t] [-n count] [-w timeout_ms] <hostname_or_ip>\n");
        return 1;
    }

    HMODULE hWs2 = LoadLibraryW(L"ws2_32.dll");
    HMODULE hIcmp = LoadLibraryW(L"iphlpapi.dll");
    if (!hWs2 || !hIcmp) {
        if (hWs2) FreeLibrary(hWs2);
        if (hIcmp) FreeLibrary(hIcmp);
        return 1;
    }

    PFN_WSAStartup pStartup = (PFN_WSAStartup)(void *)GetProcAddress(hWs2, "WSAStartup");
    PFN_WSACleanup pCleanup = (PFN_WSACleanup)(void *)GetProcAddress(hWs2, "WSACleanup");
    PFN_GetAddrInfoW pGetAddr = (PFN_GetAddrInfoW)(void *)GetProcAddress(hWs2, "GetAddrInfoW");
    PFN_FreeAddrInfoW pFreeAddr = (PFN_FreeAddrInfoW)(void *)GetProcAddress(hWs2, "FreeAddrInfoW");
    PFN_IcmpCreateFile pIcmpCreate = (PFN_IcmpCreateFile)(void *)GetProcAddress(hIcmp, "IcmpCreateFile");
    PFN_IcmpCloseHandle pIcmpClose = (PFN_IcmpCloseHandle)(void *)GetProcAddress(hIcmp, "IcmpCloseHandle");
    PFN_IcmpSendEcho pIcmpSend = (PFN_IcmpSendEcho)(void *)GetProcAddress(hIcmp, "IcmpSendEcho");

    uint8_t wsaData[512];
    if (!pStartup || !pCleanup || !pGetAddr || !pFreeAddr || !pIcmpCreate || !pIcmpClose || !pIcmpSend ||
        pStartup(0x0202, wsaData) != 0) {
        FreeLibrary(hWs2);
        FreeLibrary(hIcmp);
        return 1;
    }

    MinAddrInfoW hints = {0};
    hints.ai_family = 2;
    MinAddrInfoW *res = NULL;
    if (pGetAddr(host, NULL, &hints, &res) != 0 || !res || !res->ai_addr) {
        wprintf(L"Ping request could not find host %s.\n", host);
        pCleanup();
        FreeLibrary(hWs2);
        FreeLibrary(hIcmp);
        return 1;
    }

    const uint8_t *sa = (const uint8_t *)res->ai_addr;
    uint32_t destIp = 0;
    memcpy(&destIp, sa + 4, 4);
    pFreeAddr(res);

    uint8_t *ipBytes = (uint8_t *)&destIp;
    wprintf(L"\nPinging %s [%u.%u.%u.%u] with 32 bytes of data:\n",
            host, ipBytes[0], ipBytes[1], ipBytes[2], ipBytes[3]);

    HANDLE hFile = pIcmpCreate();
    if (hFile == INVALID_HANDLE_VALUE || !hFile) {
        wprintf(L"Ping: unable to create ICMP handle (error %lu).\n", GetLastError());
        pCleanup();
        FreeLibrary(hWs2);
        FreeLibrary(hIcmp);
        return 1;
    }
    char sendBuf[32] = "CommandCore Self-Contained Ping";
    uint8_t replyBuf[256];
    int received = 0;
    uint32_t minRtt = 0xFFFFFFFFu, maxRtt = 0, sumRtt = 0;

    int sent = 0;
    for (sent = 0; (continuous || sent < count) && !g_Interrupted; sent++) {
        DWORD replies = pIcmpSend(hFile, destIp, sendBuf, sizeof(sendBuf),
                                  NULL, replyBuf, sizeof(replyBuf), timeoutMs);

        if (replies > 0) {
            IcmpEchoReply *rep = (IcmpEchoReply *)replyBuf;
            if (rep->Status == 0) {
                uint8_t *rIp = (uint8_t *)&rep->Address;
                wprintf(L"Reply from %u.%u.%u.%u: bytes=%u time=%lums TTL=%u\n",
                        rIp[0], rIp[1], rIp[2], rIp[3],
                        rep->DataSize, (unsigned long)rep->RoundTripTime, rep->Options.Ttl);
                received++;
                if (rep->RoundTripTime < minRtt) minRtt = rep->RoundTripTime;
                if (rep->RoundTripTime > maxRtt) maxRtt = rep->RoundTripTime;
                sumRtt += rep->RoundTripTime;
            } else {
                wprintf(L"Request timed out (status %lu).\n", (unsigned long)rep->Status);
            }
        } else {
            wprintf(L"Request timed out.\n");
        }
        if ((continuous || sent + 1 < count) && !g_Interrupted) Sleep(500);
    }

    pIcmpClose(hFile);
    pCleanup();
    FreeLibrary(hWs2);
    FreeLibrary(hIcmp);

    wprintf(L"\nPing statistics for %u.%u.%u.%u:\n", ipBytes[0], ipBytes[1], ipBytes[2], ipBytes[3]);
    int lost = sent - received;
    wprintf(L"    Packets: Sent = %d, Received = %d, Lost = %d (%d%% loss),\n",
            sent, received, lost, sent > 0 ? (lost * 100) / sent : 0);
    if (received > 0) {
        wprintf(L"Approximate round trip times in milli-seconds:\n");
        wprintf(L"    Minimum = %lums, Maximum = %lums, Average = %lums\n",
                (unsigned long)minRtt, (unsigned long)maxRtt, (unsigned long)(sumRtt / (uint32_t)received));
    }
    return received > 0 ? 0 : 1;
}

typedef struct MibTcpRowOwnerPid {
    DWORD dwState;
    DWORD dwLocalAddr;
    DWORD dwLocalPort;
    DWORD dwRemoteAddr;
    DWORD dwRemotePort;
    DWORD dwOwningPid;
} MibTcpRowOwnerPid;

typedef struct MibUdpRowOwnerPid {
    DWORD dwLocalAddr;
    DWORD dwLocalPort;
    DWORD dwOwningPid;
} MibUdpRowOwnerPid;

typedef DWORD (WINAPI *PFN_GetExtendedTcpTable)(PVOID, PDWORD, BOOL, ULONG, int, ULONG);
typedef DWORD (WINAPI *PFN_GetExtendedUdpTable)(PVOID, PDWORD, BOOL, ULONG, int, ULONG);

static const wchar_t *TcpStateName(DWORD state) {
    switch (state) {
        case 1:  return L"CLOSED";
        case 2:  return L"LISTENING";
        case 3:  return L"SYN_SENT";
        case 4:  return L"SYN_RCVD";
        case 5:  return L"ESTABLISHED";
        case 6:  return L"FIN_WAIT1";
        case 7:  return L"FIN_WAIT2";
        case 8:  return L"CLOSE_WAIT";
        case 9:  return L"CLOSING";
        case 10: return L"LAST_ACK";
        case 11: return L"TIME_WAIT";
        case 12: return L"DELETE_TCB";
        default: return L"UNKNOWN";
    }
}

static uint16_t NetToHost16(DWORD netPort) {
    uint16_t p = (uint16_t)(netPort & 0xFFFFu);
    return (uint16_t)((p >> 8) | (p << 8));
}

int Builtin_Netstat(wchar_t *args) {
    (void)args;
    HMODULE hIphlp = LoadLibraryW(L"iphlpapi.dll");
    if (!hIphlp) return 1;

    PFN_GetExtendedTcpTable pGetTcp = (PFN_GetExtendedTcpTable)(void *)GetProcAddress(hIphlp, "GetExtendedTcpTable");
    PFN_GetExtendedUdpTable pGetUdp = (PFN_GetExtendedUdpTable)(void *)GetProcAddress(hIphlp, "GetExtendedUdpTable");

    wprintf(L"%-6s  %-22s  %-22s  %-13s  %s\n", L"Proto", L"Local Address", L"Foreign Address", L"State", L"PID");
    wprintf(L"------  ----------------------  ----------------------  -------------  ------\n");

    if (pGetTcp) {
        DWORD sz = 0;
        pGetTcp(NULL, &sz, TRUE, 2, 5, 0);
        if (sz > 0) {
            uint8_t *buf = (uint8_t *)malloc(sz);
            if (buf && pGetTcp(buf, &sz, TRUE, 2, 5, 0) == 0) {
                DWORD numEntries = *(DWORD *)buf;
                MibTcpRowOwnerPid *rows = (MibTcpRowOwnerPid *)(buf + sizeof(DWORD));
                for (DWORD i = 0; i < numEntries; i++) {
                    uint8_t *la = (uint8_t *)&rows[i].dwLocalAddr;
                    uint8_t *ra = (uint8_t *)&rows[i].dwRemoteAddr;
                    wchar_t localStr[32], remStr[32];
                    swprintf_s(localStr, _countof(localStr), L"%u.%u.%u.%u:%u",
                               la[0], la[1], la[2], la[3], NetToHost16(rows[i].dwLocalPort));
                    swprintf_s(remStr, _countof(remStr), L"%u.%u.%u.%u:%u",
                               ra[0], ra[1], ra[2], ra[3], NetToHost16(rows[i].dwRemotePort));
                    wprintf(L"%-6s  %-22s  %-22s  %-13s  %lu\n",
                            L"TCP", localStr, remStr, TcpStateName(rows[i].dwState), rows[i].dwOwningPid);
                }
            }
            free(buf);
        }
    }

    if (pGetUdp) {
        DWORD sz = 0;
        pGetUdp(NULL, &sz, TRUE, 2, 1, 0);
        if (sz > 0) {
            uint8_t *buf = (uint8_t *)malloc(sz);
            if (buf && pGetUdp(buf, &sz, TRUE, 2, 1, 0) == 0) {
                DWORD numEntries = *(DWORD *)buf;
                MibUdpRowOwnerPid *rows = (MibUdpRowOwnerPid *)(buf + sizeof(DWORD));
                for (DWORD i = 0; i < numEntries; i++) {
                    uint8_t *la = (uint8_t *)&rows[i].dwLocalAddr;
                    wchar_t localStr[32];
                    swprintf_s(localStr, _countof(localStr), L"%u.%u.%u.%u:%u",
                               la[0], la[1], la[2], la[3], NetToHost16(rows[i].dwLocalPort));
                    wprintf(L"%-6s  %-22s  %-22s  %-13s  %lu\n",
                            L"UDP", localStr, L"*:*", L"", rows[i].dwOwningPid);
                }
            }
            free(buf);
        }
    }

    FreeLibrary(hIphlp);
    return 0;
}

typedef struct MibIpNetRow {
    DWORD   dwIndex;
    DWORD   dwPhysAddrLen;
    uint8_t bPhysAddr[8];
    DWORD   dwAddr;
    DWORD   dwType;
} MibIpNetRow;

typedef DWORD (WINAPI *PFN_GetIpNetTable)(PVOID, PULONG, BOOL);

int Builtin_Arp(wchar_t *args) {
    (void)args;
    HMODULE hIphlp = LoadLibraryW(L"iphlpapi.dll");
    if (!hIphlp) return 1;

    PFN_GetIpNetTable pGetArp = (PFN_GetIpNetTable)(void *)GetProcAddress(hIphlp, "GetIpNetTable");
    if (!pGetArp) {
        FreeLibrary(hIphlp);
        return 1;
    }

    ULONG sz = 0;
    pGetArp(NULL, &sz, TRUE);
    if (sz > 0) {
        uint8_t *buf = (uint8_t *)malloc(sz);
        if (buf && pGetArp(buf, &sz, TRUE) == 0) {
            DWORD numEntries = *(DWORD *)buf;
            MibIpNetRow *rows = (MibIpNetRow *)(buf + sizeof(DWORD));
            wprintf(L"%-20s  %-20s  %s\n", L"Internet Address", L"Physical Address", L"Type");
            wprintf(L"--------------------  --------------------  --------\n");
            for (DWORD i = 0; i < numEntries; i++) {
                if (rows[i].dwType == 2) continue;
                uint8_t *ip = (uint8_t *)&rows[i].dwAddr;
                wchar_t ipStr[32], macStr[32];
                swprintf_s(ipStr, _countof(ipStr), L"%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
                swprintf_s(macStr, _countof(macStr), L"%02x-%02x-%02x-%02x-%02x-%02x",
                           rows[i].bPhysAddr[0], rows[i].bPhysAddr[1], rows[i].bPhysAddr[2],
                           rows[i].bPhysAddr[3], rows[i].bPhysAddr[4], rows[i].bPhysAddr[5]);
                const wchar_t *typeStr = (rows[i].dwType == 4) ? L"static" : L"dynamic";
                wprintf(L"%-20s  %-20s  %s\n", ipStr, macStr, typeStr);
            }
        }
        free(buf);
    }

    FreeLibrary(hIphlp);
    return 0;
}

typedef struct MinShellExecuteInfoW {
    DWORD     cbSize;
    ULONG     fMask;
    HWND      hwnd;
    LPCWSTR   lpVerb;
    LPCWSTR   lpFile;
    LPCWSTR   lpParameters;
    LPCWSTR   lpDirectory;
    int       nShow;
    HINSTANCE hInstApp;
    void     *lpIDList;
    LPCWSTR   lpClass;
    HKEY      hkeyClass;
    DWORD     dwHotKey;
    union {
        HANDLE hIcon;
        HANDLE hMonitor;
    } DUMMYUNIONNAME;
    HANDLE    hProcess;
} MinShellExecuteInfoW;

typedef BOOL (WINAPI *pfnShellExecuteExW)(MinShellExecuteInfoW *pExecInfo);

int Builtin_Start(wchar_t *args) {
    if (!args) args = L"";
    args = TrimWhitespace(args);

    wchar_t *cursor = args;
    wchar_t token[MAX_CMD_LEN];
    wchar_t title[MAX_CMD_LEN] = {0};
    int showCmd = SW_SHOWNORMAL;
    bool wait = false;
    bool noNewWindow = false;
    wchar_t dir[MAX_PATH_LEN] = {0};

    while (*cursor) {
        wchar_t *save = cursor;
        if (!ReadTokenEx(&cursor, token, _countof(token), false)) break;

        if (token[0] == L'"' && title[0] == L'\0' && (showCmd == SW_SHOWNORMAL && !wait && !noNewWindow && dir[0] == L'\0')) {
            wcsncpy_s(title, _countof(title), token + 1, _countof(title) - 1);
            size_t tlen = wcslen(title);
            if (tlen > 0 && title[tlen - 1] == L'"') title[tlen - 1] = L'\0';
            continue;
        }

        if (token[0] != L'"' && _wcsicmp(token, L"/min") == 0) {
            showCmd = SW_SHOWMINIMIZED;
        } else if (token[0] != L'"' && _wcsicmp(token, L"/max") == 0) {
            showCmd = SW_SHOWMAXIMIZED;
        } else if (token[0] != L'"' && (_wcsicmp(token, L"/b") == 0 || _wcsicmp(token, L"-b") == 0)) {
            noNewWindow = true;
            continue;
        } else if (token[0] != L'"' && (_wcsicmp(token, L"/wait") == 0 || _wcsicmp(token, L"/w") == 0)) {
            wait = true;
        } else if (token[0] != L'"' && _wcsicmp(token, L"/d") == 0) {
            if (!ReadTokenEx(&cursor, dir, _countof(dir), true)) {
                wprintf(L"Error: /d requires a directory path.\n");
                return 1;
            }
            if (dir[0] == L'"') {
                size_t dlen = wcslen(dir);
                if (dlen > 1 && dir[dlen - 1] == L'"') dir[dlen - 1] = L'\0';
                memmove(dir, dir + 1, (wcslen(dir) + 1) * sizeof(wchar_t));
            }
        } else {
            cursor = save;
            break;
        }
    }

    cursor = TrimWhitespace(cursor);
    if (!*cursor) {
        wchar_t myPath[MAX_PATH_LEN];
        GetModuleFileNameW(NULL, myPath, _countof(myPath));
        STARTUPINFOW si;
        ZeroMemory(&si, sizeof(si));
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi;
        ZeroMemory(&pi, sizeof(pi));
        si.wShowWindow = (WORD)showCmd;
        si.dwFlags |= STARTF_USESHOWWINDOW;
        if (CreateProcessW(myPath, NULL, NULL, NULL, FALSE, noNewWindow ? 0 : CREATE_NEW_CONSOLE, NULL, dir[0] ? dir : NULL, &si, &pi)) {
            if (wait) WaitForSingleObject(pi.hProcess, INFINITE);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            return 0;
        }
        return 1;
    }

    wchar_t target[MAX_CMD_LEN] = {0};
    if (!ReadTokenEx(&cursor, target, _countof(target), true)) return 1;
    if (target[0] == L'"') {
        size_t tlen = wcslen(target);
        if (tlen > 1 && target[tlen - 1] == L'"') target[tlen - 1] = L'\0';
        memmove(target, target + 1, (wcslen(target) + 1) * sizeof(wchar_t));
    }
    wchar_t *params = TrimWhitespace(cursor);

    HMODULE hShell = LoadLibraryW(L"shell32.dll");
    if (!hShell) {
        wprintf(L"start: Failed to load shell32.dll\n");
        return 1;
    }

    pfnShellExecuteExW pShellExec = (pfnShellExecuteExW)GetProcAddress(hShell, "ShellExecuteExW");
    if (!pShellExec) {
        FreeLibrary(hShell);
        wprintf(L"start: ShellExecuteExW not available\n");
        return 1;
    }

    MinShellExecuteInfoW sei;
    ZeroMemory(&sei, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask = 0x00000040 | (noNewWindow ? 0x00008000 : 0); /* SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NO_CONSOLE */
    sei.lpFile = target;
    sei.lpParameters = (params && *params) ? params : NULL;
    sei.lpDirectory = dir[0] ? dir : NULL;
    sei.nShow = showCmd;

    BOOL ok = pShellExec(&sei);
    if (!ok) {
        wprintf(L"The system cannot find the file %s.\n", target);
        FreeLibrary(hShell);
        return 1;
    }

    if (wait && sei.hProcess) {
        WaitForSingleObject(sei.hProcess, INFINITE);
    }
    if (sei.hProcess) CloseHandle(sei.hProcess);

    FreeLibrary(hShell);
    return 0;
}

int Builtin_Keys(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"KEYS is %s.\n", g_KeysOn ? L"ON" : L"OFF");
        return 0;
    }
    args = TrimWhitespace(args);
    if (_wcsicmp(args, L"on") == 0) {
        g_KeysOn = true;
    } else if (_wcsicmp(args, L"off") == 0) {
        g_KeysOn = false;
    } else {
        wprintf(L"Must specify ON or OFF.\n");
        return 1;
    }
    return 0;
}

int Builtin_Chcp(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"Active code page: %u\n", GetConsoleCP());
        return 0;
    }
    UINT cp = (UINT)_wtoi(TrimWhitespace(args));
    if (cp == 0) {
        wprintf(L"Invalid code page\n");
        return 1;
    }
    if (SetConsoleCP(cp) && SetConsoleOutputCP(cp)) {
        wprintf(L"Active code page: %u\n", cp);
        return 0;
    }
    wprintf(L"Invalid code page: %u\n", cp);
    return 1;
}

int Builtin_Choice(wchar_t *args) {
    wchar_t choices[256] = L"YN";
    wchar_t promptText[MAX_CMD_LEN] = {0};
    bool caseSensitive = false;
    bool hideChoices = false;
    bool defaultSet = false;
    wchar_t defChoice = L'\0';
    int timeoutSec = -1;

    wchar_t *cursor = args ? args : L"";
    wchar_t token[MAX_CMD_LEN];

    while (*cursor) {
        wchar_t *save = cursor;
        if (!ReadTokenEx(&cursor, token, _countof(token), true)) break;

        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"Waits for the user to choose one of a set of choices.\n\n");
            wprintf(L"CHOICE [/C choices] [/N] [/CS] [/T timeout /D choice] [/M \"text\"]\n\n");
            wprintf(L"  /C choices  Allowable keys. Default is YN.\n");
            wprintf(L"  /N          Hides the choices in the prompt.\n");
            wprintf(L"  /CS         Treats choice keys as case-sensitive.\n");
            wprintf(L"  /T timeout  Seconds to wait before choosing the default (0-99).\n");
            wprintf(L"  /D choice   Default choice used when /T expires.\n");
            wprintf(L"  /M \"text\"   Message to display before the choices.\n\n");
            wprintf(L"ERRORLEVEL is set to the index of the key pressed (1 for the first choice).\n");
            return 0;
        }

        if (_wcsicmp(token, L"/cs") == 0 || _wcsicmp(token, L"-cs") == 0) {
            caseSensitive = true;
        } else if (_wcsicmp(token, L"/n") == 0 || _wcsicmp(token, L"-n") == 0) {
            hideChoices = true;
        } else if (_wcsnicmp(token, L"/c", 2) == 0 || _wcsnicmp(token, L"-c", 2) == 0) {
            wchar_t *val = token + 2;
            if (*val == L':') val++;
            if (*val) {
                wcsncpy_s(choices, _countof(choices), val, _countof(choices) - 1);
            } else if (ReadTokenEx(&cursor, choices, _countof(choices), true)) {
                /* consumed */
            }
        } else if (_wcsnicmp(token, L"/m", 2) == 0 || _wcsnicmp(token, L"-m", 2) == 0) {
            wchar_t *val = token + 2;
            if (*val == L':') val++;
            if (*val) {
                wcsncpy_s(promptText, _countof(promptText), val, _countof(promptText) - 1);
            } else if (ReadTokenEx(&cursor, promptText, _countof(promptText), true)) {
                /* consumed */
            }
        } else if (_wcsnicmp(token, L"/d", 2) == 0 || _wcsnicmp(token, L"-d", 2) == 0) {
            wchar_t *val = token + 2;
            if (*val == L':') val++;
            if (*val) {
                defChoice = *val;
                defaultSet = true;
            } else {
                wchar_t temp[32];
                if (ReadTokenEx(&cursor, temp, _countof(temp), true)) {
                    defChoice = temp[0];
                    defaultSet = true;
                }
            }
        } else if (_wcsnicmp(token, L"/t", 2) == 0 || _wcsnicmp(token, L"-t", 2) == 0) {
            wchar_t *val = token + 2;
            if (*val == L':') val++;
            if (*val) {
                timeoutSec = _wtoi(val);
            } else {
                wchar_t temp[32];
                if (ReadTokenEx(&cursor, temp, _countof(temp), true)) {
                    timeoutSec = _wtoi(temp);
                }
            }
        } else {
            cursor = save;
            break;
        }
    }

    if (promptText[0]) {
        wprintf(L"%s", promptText);
        if (!hideChoices) wprintf(L" ");
    }
    if (!hideChoices) {
        wchar_t listed[512];
        size_t n = wcslen(choices);
        size_t pos = 0;
        for (size_t i = 0; i < n && pos + 2 < _countof(listed); i++) {
            if (i > 0) listed[pos++] = L',';
            listed[pos++] = choices[i];
        }
        listed[pos] = L'\0';
        wprintf(L"[%s]? ", listed);
    }
    fflush(stdout);

    size_t numChoices = wcslen(choices);
    DWORD startTick = GetTickCount();

    while (1) {
        if (timeoutSec >= 0 && defaultSet) {
            DWORD elapsed = (GetTickCount() - startTick) / 1000;
            if ((int)elapsed >= timeoutSec) {
                for (size_t i = 0; i < numChoices; i++) {
                    if (choices[i] == defChoice || (!caseSensitive && towupper(choices[i]) == towupper(defChoice))) {
                        wprintf(L"%c\n", defChoice);
                        return (int)(i + 1);
                    }
                }
                return 1;
            }
        }

        if (_kbhit()) {
            int ch = _getch();
            if (ch == 3) {
                return 0;
            }
            wchar_t wch = (wchar_t)ch;
            for (size_t i = 0; i < numChoices; i++) {
                bool match = caseSensitive ? (choices[i] == wch) : (towupper(choices[i]) == towupper(wch));
                if (match) {
                    wprintf(L"%c\n", wch);
                    return (int)(i + 1);
                }
            }
        }
        Sleep(50);
    }
}

int Builtin_Timeout(wchar_t *args) {
    int seconds = 10;
    bool noBreak = false;

    wchar_t *cursor = args ? args : L"";
    wchar_t token[MAX_PATH_LEN];

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
            Builtin_Help(L"timeout");
            return 0;
        }
        if (_wcsicmp(token, L"/nobreak") == 0 || _wcsicmp(token, L"-nobreak") == 0) {
            noBreak = true;
        } else if (_wcsnicmp(token, L"/t", 2) == 0 || _wcsnicmp(token, L"-t", 2) == 0) {
            wchar_t *val = token + 2;
            if (*val == L':') val++;
            if (*val) {
                seconds = _wtoi(val);
            } else if (ReadTokenEx(&cursor, token, _countof(token), true)) {
                seconds = _wtoi(token);
            }
        } else if (iswdigit(token[0]) || token[0] == L'-') {
            seconds = _wtoi(token);
        }
    }

    if (seconds == 0) return 0;
    if (seconds < -1) seconds = -1;

    for (int rem = seconds; rem >= 0 || seconds == -1; rem--) {
        if (seconds == -1) {
            wprintf(L"\rWaiting for %s, press CTRL+C to quit ...", noBreak ? L"CTRL+C" : L"any key");
        } else {
            wprintf(L"\rWaiting for %d seconds, press %s to continue ...   ", rem, noBreak ? L"CTRL+C" : L"any key");
        }
        fflush(stdout);

        for (int ms = 0; ms < 1000; ms += 50) {
            if (_kbhit()) {
                int ch = _getch();
                if (ch == 3) {
                    wprintf(L"\n");
                    return 0;
                }
                if (!noBreak) {
                    wprintf(L"\n");
                    return 0;
                }
            }
            Sleep(50);
        }
        if (seconds == -1) rem = 0;
    }

    wprintf(L"\n");
    return 0;
}

int Builtin_Assoc(wchar_t *args) {
    HMODULE hAdv = LoadLibraryW(L"advapi32.dll");
    if (!hAdv) {
        wprintf(L"assoc: Failed to load advapi32.dll\n");
        return 1;
    }
    PFN_RegOpenKeyExW pOpen = (PFN_RegOpenKeyExW)(void *)GetProcAddress(hAdv, "RegOpenKeyExW");
    PFN_RegCreateKeyExW pCreate = (PFN_RegCreateKeyExW)(void *)GetProcAddress(hAdv, "RegCreateKeyExW");
    PFN_RegQueryValueExW pQuery = (PFN_RegQueryValueExW)(void *)GetProcAddress(hAdv, "RegQueryValueExW");
    PFN_RegSetValueExW pSet = (PFN_RegSetValueExW)(void *)GetProcAddress(hAdv, "RegSetValueExW");
    PFN_RegEnumKeyExW pEnumKey = (PFN_RegEnumKeyExW)(void *)GetProcAddress(hAdv, "RegEnumKeyExW");
    PFN_RegDeleteKeyW pDelKey = (PFN_RegDeleteKeyW)(void *)GetProcAddress(hAdv, "RegDeleteKeyW");
    PFN_RegCloseKey pClose = (PFN_RegCloseKey)(void *)GetProcAddress(hAdv, "RegCloseKey");

    if (!pOpen || !pClose) {
        FreeLibrary(hAdv);
        return 1;
    }

    if (!args || !*TrimWhitespace(args)) {
        if (!pEnumKey || !pQuery) { FreeLibrary(hAdv); return 1; }
        HKEY hKey = NULL;
        if (pOpen(HKEY_CLASSES_ROOT, L"", 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
            FreeLibrary(hAdv);
            return 1;
        }

        DWORD index = 0;
        wchar_t subkey[256];
        DWORD subkeyLen = _countof(subkey);

        while (pEnumKey(hKey, index++, subkey, &subkeyLen, NULL, NULL, NULL, NULL) == ERROR_SUCCESS) {
            if (subkey[0] == L'.') {
                HKEY hSub = NULL;
                if (pOpen(hKey, subkey, 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
                    wchar_t val[MAX_CMD_LEN] = {0};
                    DWORD valBytes = sizeof(val);
                    DWORD type = 0;
                    if (pQuery(hSub, NULL, NULL, &type, (LPBYTE)val, &valBytes) == ERROR_SUCCESS && val[0]) {
                        wprintf(L"%s=%s\n", subkey, val);
                    }
                    pClose(hSub);
                }
            }
            subkeyLen = _countof(subkey);
        }
        pClose(hKey);
        FreeLibrary(hAdv);
        return 0;
    }

    wchar_t *eq = wcschr(args, L'=');
    if (eq) {
        wchar_t ext[256] = {0};
        size_t elen = (size_t)(eq - args);
        if (elen >= _countof(ext)) elen = _countof(ext) - 1;
        wcsncpy_s(ext, _countof(ext), args, elen);
        wchar_t *fileType = TrimWhitespace(eq + 1);

        if (!*fileType) {
            int ret = (pDelKey && pDelKey(HKEY_CLASSES_ROOT, ext) == ERROR_SUCCESS) ? 0 : 1;
            FreeLibrary(hAdv);
            return ret;
        }

        if (pCreate && pSet) {
            HKEY hSub = NULL;
            if (pCreate(HKEY_CLASSES_ROOT, ext, 0, NULL, 0, KEY_SET_VALUE, NULL, &hSub, NULL) == ERROR_SUCCESS) {
                pSet(hSub, NULL, 0, REG_SZ, (const BYTE *)fileType, (DWORD)((wcslen(fileType) + 1) * sizeof(wchar_t)));
                pClose(hSub);
                wprintf(L"%s=%s\n", ext, fileType);
                FreeLibrary(hAdv);
                return 0;
            }
        }
        wprintf(L"assoc: Access is denied.\n");
        FreeLibrary(hAdv);
        return 1;
    }

    wchar_t ext[256] = {0};
    wcsncpy_s(ext, _countof(ext), TrimWhitespace(args), _countof(ext) - 1);
    if (pQuery) {
        HKEY hSub = NULL;
        if (pOpen(HKEY_CLASSES_ROOT, ext, 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
            wchar_t val[MAX_CMD_LEN] = {0};
            DWORD valBytes = sizeof(val);
            DWORD type = 0;
            if (pQuery(hSub, NULL, NULL, &type, (LPBYTE)val, &valBytes) == ERROR_SUCCESS && val[0]) {
                wprintf(L"%s=%s\n", ext, val);
                pClose(hSub);
                FreeLibrary(hAdv);
                return 0;
            }
            pClose(hSub);
        }
    }
    wprintf(L"File association not found for extension %s\n", ext);
    FreeLibrary(hAdv);
    return 1;
}

int Builtin_Ftype(wchar_t *args) {
    HMODULE hAdv = LoadLibraryW(L"advapi32.dll");
    if (!hAdv) {
        wprintf(L"ftype: Failed to load advapi32.dll\n");
        return 1;
    }
    PFN_RegOpenKeyExW pOpen = (PFN_RegOpenKeyExW)(void *)GetProcAddress(hAdv, "RegOpenKeyExW");
    PFN_RegCreateKeyExW pCreate = (PFN_RegCreateKeyExW)(void *)GetProcAddress(hAdv, "RegCreateKeyExW");
    PFN_RegQueryValueExW pQuery = (PFN_RegQueryValueExW)(void *)GetProcAddress(hAdv, "RegQueryValueExW");
    PFN_RegSetValueExW pSet = (PFN_RegSetValueExW)(void *)GetProcAddress(hAdv, "RegSetValueExW");
    PFN_RegEnumKeyExW pEnumKey = (PFN_RegEnumKeyExW)(void *)GetProcAddress(hAdv, "RegEnumKeyExW");
    PFN_RegDeleteKeyW pDelKey = (PFN_RegDeleteKeyW)(void *)GetProcAddress(hAdv, "RegDeleteKeyW");
    PFN_RegCloseKey pClose = (PFN_RegCloseKey)(void *)GetProcAddress(hAdv, "RegCloseKey");

    if (!pOpen || !pClose) {
        FreeLibrary(hAdv);
        return 1;
    }

    if (!args || !*TrimWhitespace(args)) {
        if (!pEnumKey || !pQuery) { FreeLibrary(hAdv); return 1; }
        HKEY hKey = NULL;
        if (pOpen(HKEY_CLASSES_ROOT, L"", 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
            FreeLibrary(hAdv);
            return 1;
        }

        DWORD index = 0;
        wchar_t subkey[256];
        DWORD subkeyLen = _countof(subkey);

        while (pEnumKey(hKey, index++, subkey, &subkeyLen, NULL, NULL, NULL, NULL) == ERROR_SUCCESS) {
            if (subkey[0] != L'.') {
                wchar_t shellOpen[512];
                swprintf_s(shellOpen, _countof(shellOpen), L"%s\\shell\\open\\command", subkey);
                HKEY hCmd = NULL;
                if (pOpen(hKey, shellOpen, 0, KEY_READ, &hCmd) == ERROR_SUCCESS) {
                    wchar_t val[MAX_CMD_LEN] = {0};
                    DWORD valBytes = sizeof(val);
                    DWORD type = 0;
                    if (pQuery(hCmd, NULL, NULL, &type, (LPBYTE)val, &valBytes) == ERROR_SUCCESS && val[0]) {
                        wprintf(L"%s=%s\n", subkey, val);
                    }
                    pClose(hCmd);
                }
            }
            subkeyLen = _countof(subkey);
        }
        pClose(hKey);
        FreeLibrary(hAdv);
        return 0;
    }

    wchar_t *eq = wcschr(args, L'=');
    if (eq) {
        wchar_t ftype[256] = {0};
        size_t flen = (size_t)(eq - args);
        if (flen >= _countof(ftype)) flen = _countof(ftype) - 1;
        wcsncpy_s(ftype, _countof(ftype), args, flen);
        wchar_t *openCmd = TrimWhitespace(eq + 1);

        wchar_t shellOpen[512];
        swprintf_s(shellOpen, _countof(shellOpen), L"%s\\shell\\open\\command", ftype);

        if (!*openCmd) {
            int ret = (pDelKey && pDelKey(HKEY_CLASSES_ROOT, shellOpen) == ERROR_SUCCESS) ? 0 : 1;
            FreeLibrary(hAdv);
            return ret;
        }

        if (pCreate && pSet) {
            HKEY hSub = NULL;
            if (pCreate(HKEY_CLASSES_ROOT, shellOpen, 0, NULL, 0, KEY_SET_VALUE, NULL, &hSub, NULL) == ERROR_SUCCESS) {
                pSet(hSub, NULL, 0, REG_SZ, (const BYTE *)openCmd, (DWORD)((wcslen(openCmd) + 1) * sizeof(wchar_t)));
                pClose(hSub);
                wprintf(L"%s=%s\n", ftype, openCmd);
                FreeLibrary(hAdv);
                return 0;
            }
        }
        wprintf(L"ftype: Access is denied.\n");
        FreeLibrary(hAdv);
        return 1;
    }

    wchar_t ftype[256] = {0};
    wcsncpy_s(ftype, _countof(ftype), TrimWhitespace(args), _countof(ftype) - 1);
    wchar_t shellOpen[512];
    swprintf_s(shellOpen, _countof(shellOpen), L"%s\\shell\\open\\command", ftype);
    if (pQuery) {
        HKEY hSub = NULL;
        if (pOpen(HKEY_CLASSES_ROOT, shellOpen, 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
            wchar_t val[MAX_CMD_LEN] = {0};
            DWORD valBytes = sizeof(val);
            DWORD type = 0;
            if (pQuery(hSub, NULL, NULL, &type, (LPBYTE)val, &valBytes) == ERROR_SUCCESS && val[0]) {
                wprintf(L"%s=%s\n", ftype, val);
                pClose(hSub);
                FreeLibrary(hAdv);
                return 0;
            }
            pClose(hSub);
        }
    }
    wprintf(L"File type '%s' not found or no open command associated with it.\n", ftype);
    FreeLibrary(hAdv);
    return 1;
}

static bool EnableShutdownPrivilege(void) {
    HMODULE hAdv = LoadLibraryW(L"advapi32.dll");
    if (!hAdv) return false;
    typedef BOOL (WINAPI *PFN_OpenProcessToken)(HANDLE, DWORD, PHANDLE);
    typedef BOOL (WINAPI *PFN_LookupPrivilegeValueW)(LPCWSTR, LPCWSTR, PLUID);
    typedef BOOL (WINAPI *PFN_AdjustTokenPrivileges)(HANDLE, BOOL, PTOKEN_PRIVILEGES, DWORD, PTOKEN_PRIVILEGES, PDWORD);

    PFN_OpenProcessToken pOpen = (PFN_OpenProcessToken)(void *)GetProcAddress(hAdv, "OpenProcessToken");
    PFN_LookupPrivilegeValueW pLookup = (PFN_LookupPrivilegeValueW)(void *)GetProcAddress(hAdv, "LookupPrivilegeValueW");
    PFN_AdjustTokenPrivileges pAdjust = (PFN_AdjustTokenPrivileges)(void *)GetProcAddress(hAdv, "AdjustTokenPrivileges");

    bool success = false;
    if (pOpen && pLookup && pAdjust) {
        HANDLE hToken = NULL;
        if (pOpen(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken)) {
            TOKEN_PRIVILEGES tp;
            tp.PrivilegeCount = 1;
            tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            if (pLookup(NULL, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid)) {
                if (pAdjust(hToken, FALSE, &tp, sizeof(tp), NULL, NULL)) {
                    success = (GetLastError() == ERROR_SUCCESS);
                }
            }
            CloseHandle(hToken);
        }
    }
    FreeLibrary(hAdv);
    return success;
}

int Builtin_Shutdown(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"Usage: SHUTDOWN [/s | /r | /l | /a | /h | /p] [/f] [/t <seconds>] [/c \"comment\"]\n\n");
        wprintf(L"  /s           Shuts down the local computer.\n");
        wprintf(L"  /r           Restarts the local computer.\n");
        wprintf(L"  /l           Logs off the current user.\n");
        wprintf(L"  /a           Aborts a scheduled system shutdown.\n");
        wprintf(L"  /h           Puts the local computer into hibernation.\n");
        wprintf(L"  /p           Turns off the local computer with no timeout or warning.\n");
        wprintf(L"  /f           Forces running applications to close without warning.\n");
        wprintf(L"  /t <seconds> Sets the time-out period before shutdown to <seconds> (default: 30).\n");
        wprintf(L"  /c \"comment\" Specifies a reason for the restart or shutdown.\n");
        return 1;
    }

    bool isShutdown = false;
    bool isRestart = false;
    bool isLogoff = false;
    bool isAbort = false;
    bool isHibernate = false;
    bool force = false;
    bool powerOff = false;
    DWORD timeout = 30;
    wchar_t comment[512] = {0};

    wchar_t *cursor = args;
    wchar_t token[MAX_CMD_LEN];

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"/s") == 0 || _wcsicmp(token, L"-s") == 0) {
            isShutdown = true;
        } else if (_wcsicmp(token, L"/r") == 0 || _wcsicmp(token, L"-r") == 0) {
            isShutdown = true;
            isRestart = true;
        } else if (_wcsicmp(token, L"/l") == 0 || _wcsicmp(token, L"-l") == 0) {
            isLogoff = true;
        } else if (_wcsicmp(token, L"/a") == 0 || _wcsicmp(token, L"-a") == 0) {
            isAbort = true;
        } else if (_wcsicmp(token, L"/h") == 0 || _wcsicmp(token, L"-h") == 0) {
            isHibernate = true;
        } else if (_wcsicmp(token, L"/f") == 0 || _wcsicmp(token, L"-f") == 0) {
            force = true;
        } else if (_wcsicmp(token, L"/p") == 0 || _wcsicmp(token, L"-p") == 0) {
            isShutdown = true;
            powerOff = true;
        } else if (_wcsicmp(token, L"/t") == 0 || _wcsicmp(token, L"-t") == 0) {
            if (ReadTokenEx(&cursor, token, _countof(token), true)) {
                timeout = (DWORD)_wtoi(token);
            }
        } else if (_wcsicmp(token, L"/c") == 0 || _wcsicmp(token, L"-c") == 0) {
            if (ReadTokenEx(&cursor, token, _countof(token), true)) {
                wcscpy_s(comment, _countof(comment), token);
            }
        }
    }
    if (powerOff) timeout = 0;

    if (isAbort) {
        EnableShutdownPrivilege();
        HMODULE hAdv = LoadLibraryW(L"advapi32.dll");
        if (hAdv) {
            typedef BOOL (WINAPI *PFN_AbortSystemShutdownW)(LPWSTR);
            PFN_AbortSystemShutdownW pAbort = (PFN_AbortSystemShutdownW)(void *)GetProcAddress(hAdv, "AbortSystemShutdownW");
            if (pAbort && pAbort(NULL)) {
                wprintf(L"A scheduled shutdown has been cancelled.\n");
                FreeLibrary(hAdv);
                return 0;
            }
            DWORD err = GetLastError();
            FreeLibrary(hAdv);
            if (err == 1116) {
                wprintf(L"The system shutdown cannot be cancelled because no shutdown was in progress.\n");
            } else {
                wprintf(L"Unable to abort shutdown (Error: %lu).\n", err);
            }
            return 1;
        }
        return 1;
    }

    if (isLogoff) {
        HMODULE hUser = LoadLibraryW(L"user32.dll");
        if (hUser) {
            typedef BOOL (WINAPI *PFN_ExitWindowsEx)(UINT, DWORD);
            PFN_ExitWindowsEx pExit = (PFN_ExitWindowsEx)(void *)GetProcAddress(hUser, "ExitWindowsEx");
            if (pExit) {
                #ifndef EWX_LOGOFF
                #define EWX_LOGOFF 0
                #endif
                #ifndef EWX_FORCE
                #define EWX_FORCE 0x00000004
                #endif
                UINT uFlags = EWX_LOGOFF | (force ? EWX_FORCE : 0);
                BOOL ok = pExit(uFlags, 0);
                FreeLibrary(hUser);
                return ok ? 0 : 1;
            }
            FreeLibrary(hUser);
        }
        return 1;
    }

    if (isHibernate) {
        EnableShutdownPrivilege();
        HMODULE hPowr = LoadLibraryW(L"powrprof.dll");
        if (hPowr) {
            typedef BOOLEAN (WINAPI *PFN_SetSuspendState)(BOOLEAN, BOOLEAN, BOOLEAN);
            PFN_SetSuspendState pSuspend = (PFN_SetSuspendState)(void *)GetProcAddress(hPowr, "SetSuspendState");
            if (pSuspend) {
                BOOLEAN ok = pSuspend(TRUE, force ? TRUE : FALSE, FALSE);
                FreeLibrary(hPowr);
                return ok ? 0 : 1;
            }
            FreeLibrary(hPowr);
        }
        return 1;
    }

    if (isShutdown) {
        EnableShutdownPrivilege();
        HMODULE hAdv = LoadLibraryW(L"advapi32.dll");
        if (hAdv) {
            typedef BOOL (WINAPI *PFN_InitiateSystemShutdownExW)(LPWSTR, LPWSTR, DWORD, BOOL, BOOL, DWORD);
            PFN_InitiateSystemShutdownExW pInit = (PFN_InitiateSystemShutdownExW)(void *)GetProcAddress(hAdv, "InitiateSystemShutdownExW");
            if (pInit) {
                #ifndef SHTDN_REASON_FLAG_PLANNED
                #define SHTDN_REASON_FLAG_PLANNED 0x80000000
                #endif
                BOOL ok = pInit(NULL, comment[0] ? comment : NULL, timeout, force ? TRUE : FALSE, isRestart ? TRUE : FALSE, SHTDN_REASON_FLAG_PLANNED);
                if (!ok) {
                    DWORD err = GetLastError();
                    wprintf(L"Failed to initiate %s (Error: %lu).\n", isRestart ? L"restart" : L"shutdown", err);
                    FreeLibrary(hAdv);
                    return 1;
                }
                wprintf(L"System %s initiated (%lu seconds).\n", isRestart ? L"restart" : L"shutdown", timeout);
                FreeLibrary(hAdv);
                return 0;
            }
            FreeLibrary(hAdv);
        }
        return 1;
    }

    wprintf(L"Usage: SHUTDOWN [/s | /r | /l | /a | /h | /p] [/f] [/t <seconds>] [/c \"comment\"]\n");
    return 1;
}

/* ========================================================================= */
/* JOB CONTROL ENGINE (jobs, fg, bg, wait)                                    */
/* ========================================================================= */

static SRWLOCK g_JobsLock = SRWLOCK_INIT;

static void JobsLock(void) {
    AcquireSRWLockExclusive(&g_JobsLock);
}

static void JobsUnlock(void) {
    ReleaseSRWLockExclusive(&g_JobsLock);
}

void JobsInit(void) {
    JobsLock();
    memset(g_Jobs, 0, sizeof(g_Jobs));
    g_JobCount = 0;
    g_CurrentJobId = 0;
    JobsUnlock();
}

int JobsAdd(DWORD pid, HANDLE hProcess, HANDLE hThread, const wchar_t *cmd, JobStatus status) {
    JobsLock();
    int nextId = 1;
    for (size_t i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].id >= nextId) nextId = g_Jobs[i].id + 1;
    }

    size_t slot = MAX_JOBS;
    for (size_t i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].id == 0) {
            slot = i;
            break;
        }
    }
    if (slot == MAX_JOBS) {
        /* Evict any completed job that has been notified */
        for (size_t i = 0; i < MAX_JOBS; i++) {
            if (g_Jobs[i].status == JOB_DONE && g_Jobs[i].notified) {
                if (g_Jobs[i].hProcess) CloseHandle(g_Jobs[i].hProcess);
                if (g_Jobs[i].hThread) CloseHandle(g_Jobs[i].hThread);
                memset(&g_Jobs[i], 0, sizeof(JobEntry));
                slot = i;
                break;
            }
        }
    }
    if (slot == MAX_JOBS) {
        JobsUnlock();
        return -1;
    }

    g_Jobs[slot].id = nextId;
    g_Jobs[slot].pid = pid;
    g_Jobs[slot].hProcess = hProcess;
    g_Jobs[slot].hThread = hThread;
    wcsncpy_s(g_Jobs[slot].command, _countof(g_Jobs[slot].command), cmd ? cmd : L"", _TRUNCATE);
    g_Jobs[slot].status = status;
    g_Jobs[slot].exitCode = 0;
    g_Jobs[slot].notified = false;

    g_JobCount++;
    g_CurrentJobId = nextId;
    JobsUnlock();
    return nextId;
}

void JobsSetStatus(int id, JobStatus status, int exitCode) {
    JobsLock();
    for (size_t i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].id == id) {
            g_Jobs[i].status = status;
            g_Jobs[i].exitCode = exitCode;
            break;
        }
    }
    JobsUnlock();
}

JobEntry *JobsFind(int id) {
    for (size_t i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].id == id) return &g_Jobs[i];
    }
    return NULL;
}

JobEntry *JobsFindByPid(DWORD pid) {
    for (size_t i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].id != 0 && g_Jobs[i].pid == pid) return &g_Jobs[i];
    }
    return NULL;
}

void JobsUpdateStatus(void) {
    JobsLock();
    for (size_t i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].id != 0 && g_Jobs[i].status != JOB_DONE) {
            if (g_Jobs[i].hProcess) {
                DWORD code = 0;
                if (GetExitCodeProcess(g_Jobs[i].hProcess, &code)) {
                    if (code != STILL_ACTIVE) {
                        g_Jobs[i].status = JOB_DONE;
                        g_Jobs[i].exitCode = (int)code;
                    }
                } else {
                    g_Jobs[i].status = JOB_DONE;
                    g_Jobs[i].exitCode = 1;
                }
            } else if (g_Jobs[i].hThread) {
                DWORD code = 0;
                if (GetExitCodeThread(g_Jobs[i].hThread, &code)) {
                    if (code != STILL_ACTIVE) {
                        g_Jobs[i].status = JOB_DONE;
                        g_Jobs[i].exitCode = (int)code;
                    }
                } else {
                    g_Jobs[i].status = JOB_DONE;
                    g_Jobs[i].exitCode = 1;
                }
            }
        }
    }
    JobsUnlock();
}

void JobsNotifyDone(void) {
    JobsUpdateStatus();
    JobsLock();
    for (size_t i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].id != 0 && g_Jobs[i].status == JOB_DONE && !g_Jobs[i].notified) {
            wprintf(L"[%d]+  Done(%d)                 %s\n", g_Jobs[i].id, g_Jobs[i].exitCode, g_Jobs[i].command);
            g_Jobs[i].notified = true;
            if (g_Jobs[i].hProcess) {
                CloseHandle(g_Jobs[i].hProcess);
                g_Jobs[i].hProcess = NULL;
            }
            if (g_Jobs[i].hThread) {
                CloseHandle(g_Jobs[i].hThread);
                g_Jobs[i].hThread = NULL;
            }
            memset(&g_Jobs[i], 0, sizeof(JobEntry));
            if (g_JobCount > 0) g_JobCount--;
        }
    }
    JobsUnlock();
}

void JobsCleanup(void) {
    JobsLock();
    for (size_t i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].id != 0) {
            if (g_Jobs[i].status != JOB_DONE && g_Jobs[i].hProcess) {
                TerminateProcess(g_Jobs[i].hProcess, 1);
            }
            if (g_Jobs[i].hProcess) CloseHandle(g_Jobs[i].hProcess);
            if (g_Jobs[i].hThread) CloseHandle(g_Jobs[i].hThread);
            memset(&g_Jobs[i], 0, sizeof(JobEntry));
        }
    }
    g_JobCount = 0;
    g_CurrentJobId = 0;
    JobsUnlock();
}

int Builtin_Jobs(wchar_t *args) {
    (void)args;
    JobsUpdateStatus();
    for (size_t i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].id != 0) {
            wchar_t marker = (g_Jobs[i].id == g_CurrentJobId) ? L'+' : L'-';
            const wchar_t *statusStr = L"Running";
            if (g_Jobs[i].status == JOB_STOPPED) statusStr = L"Stopped";
            else if (g_Jobs[i].status == JOB_DONE) statusStr = L"Done";

            wprintf(L"[%d]%c  %-10s (PID: %lu)  %s\n",
                    g_Jobs[i].id, marker, statusStr, g_Jobs[i].pid, g_Jobs[i].command);
            if (g_Jobs[i].status == JOB_DONE) {
                g_Jobs[i].notified = true;
                if (g_Jobs[i].hProcess) { CloseHandle(g_Jobs[i].hProcess); g_Jobs[i].hProcess = NULL; }
                if (g_Jobs[i].hThread) { CloseHandle(g_Jobs[i].hThread); g_Jobs[i].hThread = NULL; }
                memset(&g_Jobs[i], 0, sizeof(JobEntry));
                if (g_JobCount > 0) g_JobCount--;
            }
        }
    }
    return 0;
}

static int ParseJobSpec(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        return g_CurrentJobId;
    }
    wchar_t *p = TrimWhitespace(args);
    if (*p == L'%') p++;
    if (*p == L'+' || *p == L'\0') return g_CurrentJobId;
    if (*p == L'-') {
        int prevId = 0;
        for (size_t i = 0; i < MAX_JOBS; i++) {
            if (g_Jobs[i].id != 0 && g_Jobs[i].id != g_CurrentJobId && g_Jobs[i].id > prevId) {
                prevId = g_Jobs[i].id;
            }
        }
        return prevId > 0 ? prevId : g_CurrentJobId;
    }
    if (iswdigit(*p)) {
        return _wtoi(p);
    }
    return -1;
}

int Builtin_Fg(wchar_t *args) {
    JobsUpdateStatus();
    int targetId = ParseJobSpec(args);
    if (targetId <= 0) {
        wprintf(L"fg: no current job\n");
        return 1;
    }
    JobEntry *job = JobsFind(targetId);
    if (!job) {
        wprintf(L"fg: %d: no such job\n", targetId);
        return 1;
    }

    if (job->status == JOB_DONE) {
        wprintf(L"[%d] Done (%d)  %s\n", job->id, job->exitCode, job->command);
        job->notified = true;
        if (job->hProcess) CloseHandle(job->hProcess);
        if (job->hThread) CloseHandle(job->hThread);
        int ec = job->exitCode;
        memset(job, 0, sizeof(JobEntry));
        if (g_JobCount > 0) g_JobCount--;
        g_LastExitCode = ec;
        return ec;
    }

    /* Print job command to console just like bash fg */
    wprintf(L"%s\n", job->command);

    /* If stopped, resume its thread */
    if (job->status == JOB_STOPPED && job->hThread) {
        ResumeThread(job->hThread);
        job->status = JOB_RUNNING;
    }

    /* Bring to foreground and wait */
    g_Interrupted = FALSE;
    DWORD exitCode = 0;
    HANDLE waitHandle = job->hProcess ? job->hProcess : job->hThread;
    while (!g_Interrupted) {
        DWORD waitRes = WaitForSingleObject(waitHandle, 100);
        if (waitRes == WAIT_OBJECT_0) {
            if (job->hProcess) GetExitCodeProcess(job->hProcess, &exitCode);
            else if (job->hThread) GetExitCodeThread(job->hThread, &exitCode);
            break;
        }
    }

    if (g_Interrupted) {
        /* Ctrl+C sends interrupt to process */
        if (job->hProcess) TerminateProcess(job->hProcess, 1);
        exitCode = 1;
    }

    if (job->hProcess) CloseHandle(job->hProcess);
    if (job->hThread) CloseHandle(job->hThread);
    job->hProcess = NULL;
    job->hThread = NULL;
    int retCode = (int)exitCode;
    memset(job, 0, sizeof(JobEntry));
    if (g_JobCount > 0) g_JobCount--;

    g_LastExitCode = retCode;
    return retCode;
}

int Builtin_Suspend(wchar_t *args) {
    JobsUpdateStatus();
    int targetId = ParseJobSpec(args);
    if (targetId <= 0) {
        wprintf(L"suspend: no current job\n");
        return 1;
    }
    JobEntry *job = JobsFind(targetId);
    if (!job || job->status == JOB_DONE) {
        wprintf(L"suspend: %d: no such active job\n", targetId);
        return 1;
    }
    if (job->hThread) {
        SuspendThread(job->hThread);
    }
    job->status = JOB_STOPPED;
    wprintf(L"[%d]+ Stopped  %s\n", job->id, job->command);
    return 0;
}

int Builtin_Bg(wchar_t *args) {
    JobsUpdateStatus();
    int targetId = ParseJobSpec(args);
    if (targetId <= 0) {
        wprintf(L"bg: no current job\n");
        return 1;
    }
    JobEntry *job = JobsFind(targetId);
    if (!job) {
        wprintf(L"bg: %d: no such job\n", targetId);
        return 1;
    }

    if (job->status == JOB_DONE) {
        wprintf(L"bg: job has already completed\n");
        return 1;
    }

    if (job->status == JOB_STOPPED && job->hThread) {
        ResumeThread(job->hThread);
        job->status = JOB_RUNNING;
    }

    wprintf(L"[%d]+ %s &\n", job->id, job->command);
    return 0;
}

int Builtin_Wait(wchar_t *args) {
    JobsUpdateStatus();
    if (!args || !*TrimWhitespace(args)) {
        /* Wait for all active background jobs */
        for (size_t i = 0; i < MAX_JOBS; i++) {
            if (g_Jobs[i].id != 0 && g_Jobs[i].status == JOB_RUNNING) {
                HANDLE hWait = g_Jobs[i].hProcess ? g_Jobs[i].hProcess : g_Jobs[i].hThread;
                if (hWait) {
                    DWORD ec = 0;
                    WaitForSingleObject(hWait, INFINITE);
                    if (g_Jobs[i].hProcess) GetExitCodeProcess(g_Jobs[i].hProcess, &ec);
                    else if (g_Jobs[i].hThread) GetExitCodeThread(g_Jobs[i].hThread, &ec);
                    g_Jobs[i].status = JOB_DONE;
                    g_Jobs[i].exitCode = (int)ec;
                    g_LastExitCode = (int)ec;
                }
            }
        }
        JobsNotifyDone();
        return g_LastExitCode;
    }

    wchar_t *cursor = args;
    wchar_t token[64];
    int lastRet = 0;
    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        int targetId = -1;
        DWORD targetPid = 0;
        if (token[0] == L'%') {
            targetId = _wtoi(token + 1);
        } else if (iswdigit(token[0])) {
            targetPid = (DWORD)_wtoll(token);
        }

        JobEntry *job = NULL;
        if (targetId > 0) job = JobsFind(targetId);
        else if (targetPid > 0) job = JobsFindByPid(targetPid);

        if (job) {
            if (job->status == JOB_RUNNING) {
                HANDLE hWait = job->hProcess ? job->hProcess : job->hThread;
                if (hWait) {
                    DWORD ec = 0;
                    WaitForSingleObject(hWait, INFINITE);
                    if (job->hProcess) GetExitCodeProcess(job->hProcess, &ec);
                    else if (job->hThread) GetExitCodeThread(job->hThread, &ec);
                    job->status = JOB_DONE;
                    job->exitCode = (int)ec;
                    lastRet = (int)ec;
                }
            } else {
                lastRet = job->exitCode;
            }
        } else if (targetPid > 0) {
            HANDLE hProc = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, targetPid);
            if (hProc) {
                WaitForSingleObject(hProc, INFINITE);
                DWORD ec = 0;
                GetExitCodeProcess(hProc, &ec);
                CloseHandle(hProc);
                lastRet = (int)ec;
            } else {
                wprintf(L"wait: pid %lu is not a child of this shell\n", targetPid);
                lastRet = 127;
            }
        } else {
            wprintf(L"wait: %s: no such job\n", token);
            lastRet = 127;
        }
    }
    JobsNotifyDone();
    g_LastExitCode = lastRet;
    return lastRet;
}

int Builtin_Mode(wchar_t *args) {
    HANDLE hOut = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    bool openedConout = (hOut != INVALID_HANDLE_VALUE);
    if (!openedConout) {
        hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    }
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    BOOL hasCsbi = (hOut && hOut != INVALID_HANDLE_VALUE) ? GetConsoleScreenBufferInfo(hOut, &csbi) : FALSE;

    if (!args || !*TrimWhitespace(args)) {
        UINT cp = GetConsoleOutputCP();
        wprintf(L"\nStatus for device CON:\n");
        wprintf(L"----------------------\n");
        if (hasCsbi) {
            int cols = csbi.srWindow.Right - csbi.srWindow.Left + 1;
            int lines = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
            wprintf(L"    Columns:       %d\n", cols);
            wprintf(L"    Lines:          %d\n", lines);
        } else {
            wprintf(L"    Columns:       (redirected)\n");
            wprintf(L"    Lines:          (redirected)\n");
        }
        wprintf(L"    Code page:   %u\n\n", cp);
        if (openedConout) CloseHandle(hOut);
        return 0;
    }

    wchar_t *cursor = args;
    wchar_t token[MAX_CMD_LEN];
    int setCols = 0;
    int setLines = 0;
    UINT setCp = 0;
    bool isStatus = false;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"con") == 0 || _wcsicmp(token, L"con:") == 0) {
            continue;
        } else if (_wcsicmp(token, L"/status") == 0 || _wcsicmp(token, L"status") == 0) {
            isStatus = true;
        } else if (_wcsnicmp(token, L"cols=", 5) == 0) {
            setCols = _wtoi(token + 5);
        } else if (_wcsnicmp(token, L"lines=", 6) == 0) {
            setLines = _wtoi(token + 6);
        } else if (_wcsnicmp(token, L"cp select=", 10) == 0) {
            setCp = (UINT)_wtoi(token + 10);
        } else if (_wcsicmp(token, L"cp") == 0) {
            wchar_t subTok[64];
            if (ReadTokenEx(&cursor, subTok, _countof(subTok), true)) {
                if (_wcsnicmp(subTok, L"select=", 7) == 0) {
                    setCp = (UINT)_wtoi(subTok + 7);
                }
            }
        }
    }

    if (isStatus || (setCols == 0 && setLines == 0 && setCp == 0)) {
        UINT cp = GetConsoleOutputCP();
        wprintf(L"\nStatus for device CON:\n");
        wprintf(L"----------------------\n");
        if (hasCsbi) {
            int cols = csbi.srWindow.Right - csbi.srWindow.Left + 1;
            int lines = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
            wprintf(L"    Columns:       %d\n", cols);
            wprintf(L"    Lines:          %d\n", lines);
        } else {
            wprintf(L"    Columns:       (redirected)\n");
            wprintf(L"    Lines:          (redirected)\n");
        }
        wprintf(L"    Code page:   %u\n\n", cp);
        if (openedConout) CloseHandle(hOut);
        return 0;
    }

    if (setCp > 0) {
        if (SetConsoleOutputCP(setCp) && SetConsoleCP(setCp)) {
            wprintf(L"Code page %u set.\n", setCp);
        } else {
            wprintf(L"Invalid code page: %u\n", setCp);
            if (openedConout) CloseHandle(hOut);
            return 1;
        }
    }

    if (setCols > 0 || setLines > 0) {
        if (!hasCsbi) {
            wprintf(L"Cannot resize non-console output.\n");
            if (openedConout) CloseHandle(hOut);
            return 1;
        }
        SHORT targetCols = setCols > 0 ? (SHORT)setCols : (SHORT)(csbi.srWindow.Right - csbi.srWindow.Left + 1);
        SHORT targetLines = setLines > 0 ? (SHORT)setLines : (SHORT)(csbi.srWindow.Bottom - csbi.srWindow.Top + 1);

        if (targetCols < 10) targetCols = 10;
        if (targetLines < 4) targetLines = 4;

        SMALL_RECT minWindow = { 0, 0, 0, 0 };
        SetConsoleWindowInfo(hOut, TRUE, &minWindow);

        COORD newBufSize = { targetCols, targetLines > csbi.dwSize.Y ? targetLines : csbi.dwSize.Y };
        SetConsoleScreenBufferSize(hOut, newBufSize);

        SMALL_RECT newWindow = { 0, 0, (SHORT)(targetCols - 1), (SHORT)(targetLines - 1) };
        if (!SetConsoleWindowInfo(hOut, TRUE, &newWindow)) {
            wprintf(L"Failed to set console dimensions to %d x %d.\n", targetCols, targetLines);
            if (openedConout) CloseHandle(hOut);
            return 1;
        }
    }

    if (openedConout) CloseHandle(hOut);
    return 0;
}

typedef struct _PROCESS_MEMORY_COUNTERS_LOCAL {
    DWORD cb;
    DWORD PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
} PROCESS_MEMORY_COUNTERS_LOCAL;

typedef BOOL (WINAPI *PFN_GetProcessMemoryInfo)(HANDLE, void *, DWORD);

int Builtin_Mem(wchar_t *args) {
    if (args && (_wcsicmp(TrimWhitespace(args), L"/?") == 0 || _wcsicmp(TrimWhitespace(args), L"-h") == 0 ||
                 _wcsicmp(TrimWhitespace(args), L"--help") == 0)) {
        wprintf(L"Displays system physical RAM, pagefile, and virtual memory usage,\n");
        wprintf(L"plus this shell's process telemetry.\n\n");
        wprintf(L"MEM [--json]\n");
        return 0;
    }
    bool jsonOutput = (args && wcsstr(args, L"--json") != NULL);
    MEMORYSTATUSEX ms = {0};
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) {
        if (jsonOutput) wprintf(L"{}\n");
        else wprintf(L"Unable to retrieve system memory status.\n");
        return 1;
    }

    /* Convert to megabytes */
    unsigned long long totalPhysMB = ms.ullTotalPhys / (1024 * 1024);
    unsigned long long freePhysMB = ms.ullAvailPhys / (1024 * 1024);
    unsigned long long usedPhysMB = (ms.ullTotalPhys > ms.ullAvailPhys) ? (ms.ullTotalPhys - ms.ullAvailPhys) / (1024 * 1024) : 0;

    unsigned long long totalPageMB = ms.ullTotalPageFile / (1024 * 1024);
    unsigned long long freePageMB = ms.ullAvailPageFile / (1024 * 1024);
    unsigned long long usedPageMB = (ms.ullTotalPageFile > ms.ullAvailPageFile) ? (ms.ullTotalPageFile - ms.ullAvailPageFile) / (1024 * 1024) : 0;

    unsigned long long totalVirtMB = ms.ullTotalVirtual / (1024 * 1024);
    unsigned long long freeVirtMB = ms.ullAvailVirtual / (1024 * 1024);
    unsigned long long usedVirtMB = (ms.ullTotalVirtual > ms.ullAvailVirtual) ? (ms.ullTotalVirtual - ms.ullAvailVirtual) / (1024 * 1024) : 0;

    if (jsonOutput) {
        wprintf(L"{\n");
        wprintf(L"  \"physical_ram\": {\"total_mb\": %llu, \"used_mb\": %llu, \"free_mb\": %llu},\n",
                totalPhysMB, usedPhysMB, freePhysMB);
        wprintf(L"  \"pagefile\": {\"total_mb\": %llu, \"used_mb\": %llu, \"free_mb\": %llu},\n",
                totalPageMB, usedPageMB, freePageMB);
        wprintf(L"  \"virtual_memory\": {\"total_mb\": %llu, \"used_mb\": %llu, \"free_mb\": %llu}\n",
                totalVirtMB, usedVirtMB, freeVirtMB);
        wprintf(L"}\n");
        return 0;
    }

    wprintf(L"\n");
    wprintf(L"Memory Type           Total        Used        Free\n");
    wprintf(L"----------------  ----------- ----------- -----------\n");
    wprintf(L"Physical RAM      %10lluM %10lluM %10lluM\n", totalPhysMB, usedPhysMB, freePhysMB);
    wprintf(L"Pagefile / Commit %10lluM %10lluM %10lluM\n", totalPageMB, usedPageMB, freePageMB);
    wprintf(L"Virtual Memory    %10lluM %10lluM %10lluM\n", totalVirtMB, usedVirtMB, freeVirtMB);
    wprintf(L"----------------  ----------- ----------- -----------\n");
    wprintf(L"Total Available   %10lluM %10lluM %10lluM\n\n",
            totalPhysMB + totalPageMB, usedPhysMB + usedPageMB, freePhysMB + freePageMB);

    /* Process Telemetry */
    HMODULE hK32 = GetModuleHandleW(L"kernel32.dll");
    PFN_GetProcessMemoryInfo pGetMemInfo = (PFN_GetProcessMemoryInfo)GetProcAddress(hK32, "K32GetProcessMemoryInfo");
    if (!pGetMemInfo) {
        HMODULE hPsapi = LoadLibraryW(L"psapi.dll");
        if (hPsapi) pGetMemInfo = (PFN_GetProcessMemoryInfo)GetProcAddress(hPsapi, "GetProcessMemoryInfo");
    }

    if (pGetMemInfo) {
        PROCESS_MEMORY_COUNTERS_LOCAL pmc = {0};
        pmc.cb = sizeof(pmc);
        if (pGetMemInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
            DWORD handleCount = 0;
            GetProcessHandleCount(GetCurrentProcess(), &handleCount);

            double wsMB = (double)pmc.WorkingSetSize / (1024.0 * 1024.0);
            double peakWsMB = (double)pmc.PeakWorkingSetSize / (1024.0 * 1024.0);
            double pfMB = (double)pmc.PagefileUsage / (1024.0 * 1024.0);

            wprintf(L"CommandCore Shell Process Telemetry:\n");
            wprintf(L"  Working Set:     %.2f MB (Peak: %.2f MB)\n", wsMB, peakWsMB);
            wprintf(L"  Commit Charge:   %.2f MB\n", pfMB);
            wprintf(L"  Open Handles:    %lu\n\n", (unsigned long)handleCount);
        }
    }

    return 0;
}

int Builtin_Msgbox(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"Usage: msgbox [\"title\"] \"message\" [/ok|/okcancel|/yesno|/yesnocancel|/retrycancel] [/icon:info|warn|error|question]\n");
        return 1;
    }

    wchar_t *cursor = args;
    wchar_t token[MAX_CMD_LEN];
    wchar_t text1[MAX_CMD_LEN] = {0};
    wchar_t text2[MAX_CMD_LEN] = {0};
    UINT uType = MB_OK;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"/ok") == 0) {
            uType = (uType & ~MB_TYPEMASK) | MB_OK;
        } else if (_wcsicmp(token, L"/okcancel") == 0) {
            uType = (uType & ~MB_TYPEMASK) | MB_OKCANCEL;
        } else if (_wcsicmp(token, L"/yesno") == 0) {
            uType = (uType & ~MB_TYPEMASK) | MB_YESNO;
        } else if (_wcsicmp(token, L"/yesnocancel") == 0) {
            uType = (uType & ~MB_TYPEMASK) | MB_YESNOCANCEL;
        } else if (_wcsicmp(token, L"/retrycancel") == 0) {
            uType = (uType & ~MB_TYPEMASK) | MB_RETRYCANCEL;
        } else if (_wcsicmp(token, L"/icon:info") == 0 || _wcsicmp(token, L"/icon:information") == 0) {
            uType = (uType & ~MB_ICONMASK) | MB_ICONINFORMATION;
        } else if (_wcsicmp(token, L"/icon:warn") == 0 || _wcsicmp(token, L"/icon:warning") == 0) {
            uType = (uType & ~MB_ICONMASK) | MB_ICONWARNING;
        } else if (_wcsicmp(token, L"/icon:error") == 0 || _wcsicmp(token, L"/icon:stop") == 0) {
            uType = (uType & ~MB_ICONMASK) | MB_ICONERROR;
        } else if (_wcsicmp(token, L"/icon:question") == 0) {
            uType = (uType & ~MB_ICONMASK) | MB_ICONQUESTION;
        } else if (!text1[0]) {
            wcscpy_s(text1, _countof(text1), token);
        } else if (!text2[0]) {
            wcscpy_s(text2, _countof(text2), token);
        }
    }

    const wchar_t *title = L"CommandCore";
    const wchar_t *msg = text1;
    if (text2[0]) {
        title = text1;
        msg = text2;
    }

    HWND hWnd = GetConsoleWindow();
    int btn = MessageBoxW(hWnd, msg, title, uType | MB_TASKMODAL);
    g_LastExitCode = btn;
    return btn;
}

typedef struct CmdcTimer {
    LARGE_INTEGER start;
    LARGE_INTEGER stop;
    bool running;
    bool valid;
} CmdcTimer;
static CmdcTimer s_Timers[10] = {0};

int Builtin_Timer(wchar_t *args) {
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);

    int id = 1;
    wchar_t action[64] = L"status";

    if (args && *TrimWhitespace(args)) {
        wchar_t *cursor = args;
        wchar_t tok[64];
        while (ReadTokenEx(&cursor, tok, _countof(tok), true)) {
            if (iswdigit(tok[0])) {
                id = _wtoi(tok);
                if (id < 0 || id > 9) id = 1;
            } else {
                wcscpy_s(action, _countof(action), tok);
            }
        }
    }

    if (_wcsicmp(action, L"on") == 0 || _wcsicmp(action, L"start") == 0) {
        QueryPerformanceCounter(&s_Timers[id].start);
        s_Timers[id].running = true;
        s_Timers[id].valid = true;
        wprintf(L"Timer %d: Started\n", id);
        return 0;
    } else if (_wcsicmp(action, L"off") == 0 || _wcsicmp(action, L"stop") == 0) {
        if (!s_Timers[id].running && !s_Timers[id].valid) {
            wprintf(L"Timer %d is not running.\n", id);
            return 1;
        }
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        s_Timers[id].stop = now;
        s_Timers[id].running = false;
        double sec = (double)(now.QuadPart - s_Timers[id].start.QuadPart) / (double)freq.QuadPart;
        int hours = (int)(sec / 3600);
        int mins = (int)((sec - hours * 3600) / 60);
        double remSec = sec - (hours * 3600 + mins * 60);
        wprintf(L"Timer %d: %02d:%02d:%06.3f (%.0f ms)\n", id, hours, mins, remSec, sec * 1000.0);
        return 0;
    } else if (_wcsicmp(action, L"reset") == 0) {
        memset(&s_Timers[id], 0, sizeof(CmdcTimer));
        wprintf(L"Timer %d: Reset\n", id);
        return 0;
    } else {
        if (s_Timers[id].running) {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            double sec = (double)(now.QuadPart - s_Timers[id].start.QuadPart) / (double)freq.QuadPart;
            int hours = (int)(sec / 3600);
            int mins = (int)((sec - hours * 3600) / 60);
            double remSec = sec - (hours * 3600 + mins * 60);
            wprintf(L"Timer %d [Running]: %02d:%02d:%06.3f (%.0f ms)\n", id, hours, mins, remSec, sec * 1000.0);
        } else if (s_Timers[id].valid) {
            double sec = (double)(s_Timers[id].stop.QuadPart - s_Timers[id].start.QuadPart) / (double)freq.QuadPart;
            int hours = (int)(sec / 3600);
            int mins = (int)((sec - hours * 3600) / 60);
            double remSec = sec - (hours * 3600 + mins * 60);
            wprintf(L"Timer %d [Stopped]: %02d:%02d:%06.3f (%.0f ms)\n", id, hours, mins, remSec, sec * 1000.0);
        } else {
            wprintf(L"Timer %d is not set. Use 'timer %d on' to start.\n", id, id);
        }
        return 0;
    }
}

int Builtin_Detach(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"Usage: detach <command ...>\n");
        wprintf(L"Launches an autonomous process detached from the current console.\n");
        return 1;
    }

    wchar_t cmdLine[MAX_CMD_LEN];
    wcscpy_s(cmdLine, _countof(cmdLine), TrimWhitespace(args));

    wchar_t safeCmd[MAX_CMD_LEN] = {0};
    wchar_t *pCmd = cmdLine;
    wchar_t *p = cmdLine;
    while (*p == L' ' || *p == L'\t') p++;
    if (*p != L'\"') {
        wchar_t firstTok[MAX_PATH_LEN] = {0};
        size_t ti = 0;
        while (p[ti] && !iswspace(p[ti]) && ti < MAX_PATH_LEN - 1) {
            firstTok[ti] = p[ti];
            ti++;
        }
        firstTok[ti] = L'\0';
        wchar_t resolvedPath[MAX_PATH_LEN] = {0};
        DWORD spRet = SearchPathW(NULL, firstTok, L".exe", _countof(resolvedPath), resolvedPath, NULL);
        if (spRet > 0 && spRet < _countof(resolvedPath)) {
            swprintf_s(safeCmd, _countof(safeCmd), L"\"%s\" %s", resolvedPath, p + ti);
            pCmd = safeCmd;
        }
    }

    STARTUPINFOW si = { 0 };
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = { 0 };

    DWORD flags = CREATE_NO_WINDOW | DETACHED_PROCESS;

    if (!CreateProcessW(NULL, pCmd, NULL, NULL, FALSE, flags, NULL, NULL, &si, &pi)) {
        DWORD err = GetLastError();
        wprintf(L"detach: failed to spawn '%s' (error %lu)\n", cmdLine, err);
        return (int)err;
    }

    wprintf(L"[detached] %lu: %s\n", pi.dwProcessId, cmdLine);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return 0;
}

int Builtin_Debug(wchar_t *args) {
    wchar_t filename[MAX_PATH_LEN] = {0};
    if (args && *TrimWhitespace(args)) {
        wchar_t *cursor = args;
        ReadPathToken(&cursor, filename, _countof(filename));
        if (_wcsicmp(filename, L"/?") == 0 || _wcsicmp(filename, L"-h") == 0 || _wcsicmp(filename, L"--help") == 0) {
            wprintf(L"CommandCore Machine Debugger Utility\n\n"
                    L"DEBUG [filename]\n\n"
                    L"Commands:\n"
                    L"   d [offset] [length]   Dump memory/file in hex and ASCII (default 128 bytes)\n"
                    L"   e <offset> <hex ...>  Enter/edit bytes at offset (e.g. e 100 4D 5A 90)\n"
                    L"   f <offset> <len> <b>  Fill memory range with byte value\n"
                    L"   s <offset> <len> <p>  Search range for byte pattern or string\n"
                    L"   r                     Display system architecture and register stats\n"
                    L"   w [filename]          Write memory buffer to file\n"
                    L"   ? or h                Display command help\n"
                    L"   q                     Quit DEBUG\n");
            return 0;
        }
    }

    size_t memCap = 65536;
    size_t memSize = 0;
    uint8_t *mem = (uint8_t *)calloc(memCap, 1);
    if (!mem) return 1;

    if (filename[0]) {
        FILE *f = NULL;
        if (_wfopen_s(&f, filename, L"rb") == 0 && f) {
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (sz > 0) {
                if (sz > 16 * 1024 * 1024) {
                    wprintf(L"File size exceeds 16MB limit. Loading first 16MB.\n");
                    sz = 16 * 1024 * 1024;
                }
                if ((size_t)sz > memCap) {
                    uint8_t *newMem = (uint8_t *)realloc(mem, (size_t)sz + 1024);
                    if (newMem) {
                        memset(newMem + memCap, 0, (size_t)sz + 1024 - memCap);
                        mem = newMem;
                        memCap = (size_t)sz + 1024;
                    }
                }
                memSize = fread(mem, 1, memCap, f);
            }
            fclose(f);
            wprintf(L"Loaded %zu bytes from %s\n", memSize, filename);
        } else {
            wprintf(L"File not found. Initialized 64KB empty buffer.\n");
            memSize = 65536;
        }
    } else {
        memSize = 65536;
    }

    size_t curDumpOffset = 0;
    wchar_t line[512];

    while (!g_Interrupted) {
        wprintf(L"-");
        fflush(stdout);
        if (!fgetws(line, _countof(line), stdin)) break;
        wchar_t *p = TrimWhitespace(line);
        if (!*p) continue;

        wchar_t cmd = towlower(p[0]);
        if (cmd == L'q') {
            break;
        } else if (cmd == L'?' || cmd == L'h') {
            wprintf(L"DEBUG Commands:\n"
                    L"  d [offset] [length]   Dump hex and ASCII\n"
                    L"  e <offset> <hex ...>  Enter bytes (e.g. e 100 4D 5A)\n"
                    L"  f <offset> <len> <b>  Fill range with byte\n"
                    L"  s <offset> <len> <p>  Search for bytes or string\n"
                    L"  r                     Display CPU / system status\n"
                    L"  w [filename]          Write to disk\n"
                    L"  q                     Quit\n");
        } else if (cmd == L'd') {
            size_t off = curDumpOffset;
            size_t len = 128;
            wchar_t *dCursor = p + 1;
            wchar_t t1[64] = {0}, t2[64] = {0};
            if (ReadTokenEx(&dCursor, t1, _countof(t1), true)) {
                wchar_t *endp = NULL;
                off = (size_t)wcstoul(t1, &endp, 16);
                if (ReadTokenEx(&dCursor, t2, _countof(t2), true)) {
                    len = (size_t)wcstoul(t2, &endp, 16);
                }
            }
            if (off >= memSize) off = (memSize > 0) ? (memSize - 1) : 0;
            if (len > memSize - off) len = memSize - off;

            for (size_t row = 0; row < len && !g_Interrupted; row += 16) {
                size_t rowOff = off + row;
                wprintf(L"%04zX:%04zX  ", (rowOff >> 16) & 0xFFFF, rowOff & 0xFFFF);
                size_t rowBytes = (len - row < 16) ? (len - row) : 16;
                for (size_t b = 0; b < 16; b++) {
                    if (b == 8) wprintf(L"-");
                    else if (b > 0) wprintf(L" ");
                    if (b < rowBytes) wprintf(L"%02X", mem[rowOff + b]);
                    else wprintf(L"  ");
                }
                wprintf(L"  ");
                for (size_t b = 0; b < rowBytes; b++) {
                    uint8_t ch = mem[rowOff + b];
                    wprintf(L"%c", (ch >= 32 && ch <= 126) ? ch : L'.');
                }
                wprintf(L"\n");
            }
            curDumpOffset = off + len;
        } else if (cmd == L'e') {
            wchar_t *eCursor = p + 1;
            wchar_t offTok[64];
            if (ReadTokenEx(&eCursor, offTok, _countof(offTok), true)) {
                wchar_t *endp = NULL;
                size_t off = (size_t)wcstoul(offTok, &endp, 16);
                if (off > 16 * 1024 * 1024) {
                    wprintf(L"Offset exceeds maximum supported buffer size (16MB).\n");
                } else {
                    wchar_t byteTok[32];
                    while (ReadTokenEx(&eCursor, byteTok, _countof(byteTok), true)) {
                        uint8_t byteVal = (uint8_t)wcstoul(byteTok, &endp, 16);
                        if (off >= memCap) {
                            if (off >= 16 * 1024 * 1024) {
                                wprintf(L"Write exceeds maximum supported buffer size (16MB).\n");
                                break;
                            }
                            size_t newCap = (off + 1024 > memCap * 2) ? (off + 1024) : (memCap * 2 + 1024);
                            if (newCap > 16 * 1024 * 1024) newCap = 16 * 1024 * 1024;
                            uint8_t *newMem = (uint8_t *)realloc(mem, newCap);
                            if (!newMem) break;
                            memset(newMem + memCap, 0, newCap - memCap);
                            mem = newMem;
                            memCap = newCap;
                        }
                        mem[off++] = byteVal;
                        if (off > memSize) memSize = off;
                    }
                }
            } else {
                wprintf(L"Syntax: e <offset> <hex_bytes ...>\n");
            }
        } else if (cmd == L'f') {
            wchar_t *fCursor = p + 1;
            wchar_t offTok[64], lenTok[64], valTok[64];
            if (ReadTokenEx(&fCursor, offTok, _countof(offTok), true) &&
                ReadTokenEx(&fCursor, lenTok, _countof(lenTok), true) &&
                ReadTokenEx(&fCursor, valTok, _countof(valTok), true)) {
                wchar_t *endp = NULL;
                size_t off = (size_t)wcstoul(offTok, &endp, 16);
                size_t len = (size_t)wcstoul(lenTok, &endp, 16);
                uint8_t val = (uint8_t)wcstoul(valTok, &endp, 16);
                if (off > 16 * 1024 * 1024 || len > 16 * 1024 * 1024 || off + len > 16 * 1024 * 1024) {
                    wprintf(L"Range exceeds maximum buffer limit (16MB).\n");
                } else {
                    if (off + len > memCap) {
                        size_t newCap = off + len + 1024;
                        uint8_t *newMem = (uint8_t *)realloc(mem, newCap);
                        if (newMem) {
                            memset(newMem + memCap, 0, newCap - memCap);
                            mem = newMem;
                            memCap = newCap;
                        }
                    }
                    if (off + len <= memCap) {
                        memset(mem + off, val, len);
                        if (off + len > memSize) memSize = off + len;
                    }
                }
            } else {
                wprintf(L"Syntax: f <offset> <length> <byte>\n");
            }
        } else if (cmd == L's') {
            wchar_t *sCursor = p + 1;
            wchar_t offTok[64], lenTok[64], patTok[256];
            if (ReadTokenEx(&sCursor, offTok, _countof(offTok), true) &&
                ReadTokenEx(&sCursor, lenTok, _countof(lenTok), true) &&
                ReadTokenEx(&sCursor, patTok, _countof(patTok), true)) {
                wchar_t *endp = NULL;
                size_t off = (size_t)wcstoul(offTok, &endp, 16);
                size_t len = (size_t)wcstoul(lenTok, &endp, 16);
                char narrowPat[256] = {0};
                WideCharToMultiByte(CP_ACP, 0, patTok, -1, narrowPat, sizeof(narrowPat), NULL, NULL);
                size_t patLen = strlen(narrowPat);
                if (off >= memSize) off = (memSize > 0) ? (memSize - 1) : 0;
                if (len > memSize - off) len = memSize - off;
                bool found = false;
                if (patLen > 0 && len >= patLen) {
                    for (size_t i = off; i <= off + len - patLen && !g_Interrupted; i++) {
                        if (memcmp(mem + i, narrowPat, patLen) == 0) {
                            wprintf(L"%04zX:%04zX\n", (i >> 16) & 0xFFFF, i & 0xFFFF);
                            found = true;
                        }
                    }
                }
                if (!found) wprintf(L"Pattern not found.\n");
            } else {
                wprintf(L"Syntax: s <offset> <length> <pattern>\n");
            }
        } else if (cmd == L'r') {
            SYSTEM_INFO si;
            GetNativeSystemInfo(&si);
            const wchar_t *arch = L"Unknown";
            if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64) arch = L"x86_64 (AMD64)";
            else if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) arch = L"ARM64";
            else if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL) arch = L"x86 (IA32)";
            wprintf(L"Architecture: %s, Processors: %u, PageSize: %lu bytes\n",
                    arch, si.dwNumberOfProcessors, si.dwPageSize);
            Builtin_Mem(NULL);
        } else if (cmd == L'w') {
            wchar_t *wCursor = p + 1;
            wchar_t targetFile[MAX_PATH_LEN] = {0};
            if (!ReadTokenEx(&wCursor, targetFile, _countof(targetFile), true)) {
                wcscpy_s(targetFile, _countof(targetFile), filename);
            }
            if (!targetFile[0]) {
                wprintf(L"Error: no filename specified for writing.\n");
            } else {
                FILE *f = NULL;
                if (_wfopen_s(&f, targetFile, L"wb") == 0 && f) {
                    size_t written = fwrite(mem, 1, memSize, f);
                    fclose(f);
                    wprintf(L"Writing %zu bytes to %s\n", written, targetFile);
                } else {
                    wprintf(L"Error: could not write to %s.\n", targetFile);
                }
            }
        } else {
            wprintf(L"^ Error\n");
        }
    }

    free(mem);
    return 0;
}

/* ========================================================================= */
/* SUDO / ELEVATE - UAC Privilege Escalation                                 */
/* ========================================================================= */

int Builtin_Sudo(wchar_t *args) {
    wchar_t *cmd = TrimWhitespace(args);

    if (wcscmp(cmd, L"/?") == 0 || wcscmp(cmd, L"--help") == 0 || wcscmp(cmd, L"-h") == 0) {
        wprintf(L"Usage: sudo [command ...]\n"
                L"       elevate [command ...]\n"
                L"  Execute a command with elevated Administrator privileges via UAC prompt.\n"
                L"  If no command is provided, an elevated shell console is launched.\n");
        return 0;
    }

    wchar_t cmdcExe[MAX_PATH_LEN] = {0};
    if (!GetModuleFileNameW(NULL, cmdcExe, _countof(cmdcExe))) {
        wcscpy_s(cmdcExe, _countof(cmdcExe), L"cmdc.exe");
    }

    wchar_t params[MAX_CMD_LEN * 2] = {0};
    if (*cmd) {
        swprintf_s(params, _countof(params), L"/c %s", cmd);
    }

    SHELLEXECUTEINFOW sei = {0};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"runas";
    sei.lpFile = cmdcExe;
    sei.lpParameters = *cmd ? params : NULL;
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.nShow = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&sei)) {
        DWORD err = GetLastError();
        if (err == ERROR_CANCELLED) {
            wprintf(L"sudo: elevation canceled by user.\n");
        } else {
            wprintf(L"sudo: failed to elevate (error %lu).\n", err);
        }
        return 1;
    }

    DWORD exitCode = 0;
    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, INFINITE);
        GetExitCodeProcess(sei.hProcess, &exitCode);
        CloseHandle(sei.hProcess);
    }
    return (int)exitCode;
}

/* ========================================================================= */
/* OPEN / EXPLORE - Shell Executive Shortcut                                 */
/* ========================================================================= */

int Builtin_Open(wchar_t *args) {
    wchar_t *target = TrimWhitespace(args);
    if (!*target) {
        target = L".";
    }

    /* Handle help */
    if (wcscmp(target, L"/?") == 0 || wcscmp(target, L"--help") == 0) {
        wprintf(L"Usage: open [file | directory | url]\n"
                L"       explore [directory]\n"
                L"  Opens a file, directory, or URL with default associated application.\n");
        return 0;
    }

    /* Unquote if enclosed in quotes */
    wchar_t unquoted[MAX_PATH_LEN] = {0};
    if (target[0] == L'"') {
        size_t l = wcslen(target);
        if (l > 1 && target[l - 1] == L'"') {
            size_t copyLen = l - 2;
            if (copyLen >= _countof(unquoted)) copyLen = _countof(unquoted) - 1;
            wcsncpy_s(unquoted, _countof(unquoted), target + 1, copyLen);
            target = unquoted;
        }
    }

    HINSTANCE hInst = ShellExecuteW(NULL, L"open", target, NULL, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)hInst <= 32) {
        /* Fallback to explore if directory or folder */
        hInst = ShellExecuteW(NULL, L"explore", target, NULL, NULL, SW_SHOWNORMAL);
        if ((INT_PTR)hInst <= 32) {
            wprintf(L"open: cannot open '%s' (code %Id)\n", target, (INT_PTR)hInst);
            return 1;
        }
    }
    return 0;
}

