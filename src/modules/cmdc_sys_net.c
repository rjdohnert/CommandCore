/*
 * CommandCore (cmdc)
 * Module: cmdc_sys_net.c - System, Diagnostics, Networking & Extended Utilities
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_sys_net.h"
#include "cmdc_signal_mailbox.h"
#include "cmdc_core_utils.h"
#include "cmdc_script_engine.h"
#include "cmdc_dispatcher.h"
#include "cmdc_terminal.h"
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
            wchar_t escapedExe[MAX_PATH * 2] = {0};
            size_t ej = 0;
            for (size_t ei = 0; pe.szExeFile[ei] && ej + 2 < _countof(escapedExe); ei++) {
                wchar_t c = pe.szExeFile[ei];
                if (c == L'\\' || c == L'"') {
                    escapedExe[ej++] = L'\\';
                }
                escapedExe[ej++] = c;
            }
            escapedExe[ej] = L'\0';
            wprintf(L"  {\"pid\": %lu, \"ppid\": %lu, \"threads\": %lu, \"name\": \"%s\"}",
                    pe.th32ProcessID, pe.th32ParentProcessID, pe.cntThreads, escapedExe);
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

typedef struct {
    int number;
    const wchar_t *name;
    const wchar_t *alias;
} PosixSignal;

static const PosixSignal k_PosixSignals[] = {
    {1, L"HUP", NULL},    {2, L"INT", NULL},     {3, L"QUIT", NULL},
    {4, L"ILL", NULL},    {5, L"TRAP", NULL},    {6, L"ABRT", L"IOT"},
    {7, L"BUS", NULL},    {8, L"FPE", NULL},     {CMDC_SIG_KILL, L"KILL", NULL},
    {10, L"USR1", NULL},  {11, L"SEGV", NULL},   {12, L"USR2", NULL},
    {13, L"PIPE", NULL},  {14, L"ALRM", NULL},   {CMDC_SIG_TERM, L"TERM", NULL},
    {17, L"CHLD", L"CLD"}, {CMDC_SIG_CONT, L"CONT", NULL},
    {CMDC_SIG_STOP, L"STOP", NULL}, {CMDC_SIG_TSTP, L"TSTP", NULL},
    {21, L"TTIN", NULL},   {22, L"TTOU", NULL},
};

static const PosixSignal *FindKillSignal(const wchar_t *text) {
    if (!text || !*text) return NULL;
    if (_wcsnicmp(text, L"SIG", 3) == 0) text += 3;
    if (_wcsicmp(text, L"ABRT") == 0) text = L"ABRT";
    if (_wcsicmp(text, L"EXIT") == 0) {
        static const PosixSignal exitSignal = {0, L"EXIT", NULL};
        return &exitSignal;
    }
    if (iswdigit(*text)) {
        unsigned long long number = 0;
        if (!ParseUnsignedCount(text, &number)) return NULL;
        if (number >= 128ULL) number -= 128ULL;
        if (number == 0) {
            static const PosixSignal zeroSignal = {0, L"EXIT", NULL};
            return &zeroSignal;
        }
        for (size_t i = 0; i < _countof(k_PosixSignals); i++) {
            if ((unsigned long long)k_PosixSignals[i].number == number) return &k_PosixSignals[i];
        }
        return NULL;
    }
    for (size_t i = 0; i < _countof(k_PosixSignals); i++) {
        if (_wcsicmp(text, k_PosixSignals[i].name) == 0 ||
            (k_PosixSignals[i].alias && _wcsicmp(text, k_PosixSignals[i].alias) == 0)) {
            return &k_PosixSignals[i];
        }
    }
    return NULL;
}

static int KillOpenPid(DWORD pid, int signal) {
    if (pid == 0) {
        wprintf(L"kill: PID 0 is not supported on Windows\n");
        return 1;
    }
    if (signal == CMDC_SIG_CONT || signal == CMDC_SIG_STOP ||
        signal == CMDC_SIG_TSTP) {
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snapshot == INVALID_HANDLE_VALUE) {
            wprintf(L"kill: (%lu) - Could not enumerate threads (Error %lu)\n", pid, GetLastError());
            return 1;
        }
        THREADENTRY32 thread = {0};
        thread.dwSize = sizeof(thread);
        DWORD affected = 0;
        if (Thread32First(snapshot, &thread)) {
            do {
                if (thread.th32OwnerProcessID != pid) continue;
                HANDLE hThread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, thread.th32ThreadID);
                if (!hThread) continue;
                if ((signal == CMDC_SIG_CONT ? ResumeThread(hThread) : SuspendThread(hThread)) != (DWORD)-1) affected++;
                CloseHandle(hThread);
            } while (Thread32Next(snapshot, &thread));
        }
        CloseHandle(snapshot);
        if (affected == 0) {
            wprintf(L"kill: (%lu) - No such process or permission denied\n", pid);
            return 1;
        }
        return 0;
    }
    HANDLE process = OpenProcess(signal == CMDC_SIG_CHECK
        ? PROCESS_QUERY_LIMITED_INFORMATION
        : PROCESS_TERMINATE, FALSE, pid);
    if (!process) {
        DWORD error = GetLastError();
        wprintf(L"kill: (%lu) - %s\n", pid,
                error == ERROR_INVALID_PARAMETER ? L"No such process" : L"Permission denied");
        return 1;
    }
    if (signal != CMDC_SIG_CHECK) {
        DWORD exitStatus = (DWORD)CmdcSignalExitStatus((unsigned int)signal);
        if (!TerminateProcess(process, exitStatus)) {
            DWORD error = GetLastError();
            CloseHandle(process);
            wprintf(L"kill: (%lu) - Could not terminate process (Error %lu)\n", pid, error);
            return 1;
        }
    }
    CloseHandle(process);
    return 0;
}

static void JobsLock(void);
static void JobsUnlock(void);
static int ParseJobSpec(wchar_t *args);
static bool JobsNotifySignal(int jobId, int signal);

int Builtin_Kill(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t targets[64][MAX_PATH_LEN];
    size_t targetCount = 0;
    bool listSignals = false;
    bool endOfOptions = false;
    int signal = CMDC_SIG_TERM;

    while (ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
        if (_wcsicmp(token, L"/f") == 0 || _wcsicmp(token, L"-f") == 0 ||
            _wcsicmp(token, L"/im") == 0 || _wcsicmp(token, L"/pid") == 0) {
            continue;
        }
        if (wcscmp(token, L"-l") == 0) {
            listSignals = true;
            continue;
        }
        if (!endOfOptions && wcscmp(token, L"--") == 0) {
            endOfOptions = true;
            continue;
        }
        if (!endOfOptions && _wcsnicmp(token, L"--signal=", 9) == 0) {
            const PosixSignal *found = FindKillSignal(token + 9);
            if (!found) {
                wprintf(L"kill: '%s': invalid signal specification\n", token + 9);
                return 2;
            }
            signal = found->number;
            continue;
        }
        if (!endOfOptions && (wcscmp(token, L"-s") == 0 || wcscmp(token, L"--signal") == 0)) {
            if (!ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
                wprintf(L"kill: option requires an argument -- 's'\n");
                return 2;
            }
            const PosixSignal *found = FindKillSignal(token);
            if (!found) {
                wprintf(L"kill: '%s': invalid signal specification\n", token);
                return 2;
            }
            signal = found->number;
            continue;
        }
        if (!endOfOptions && token[0] == L'-' && token[1]) {
            const PosixSignal *found = FindKillSignal(token + 1);
            if (!found) {
                wprintf(L"kill: '%s': invalid signal specification\n", token + 1);
                return 2;
            }
            signal = found->number;
            continue;
        }
        if (targetCount >= _countof(targets)) {
            wprintf(L"kill: too many process arguments\n");
            return 1;
        }
        wcscpy_s(targets[targetCount++], MAX_PATH_LEN, token);
    }

    if (listSignals) {
        if (targetCount == 0) {
            for (size_t i = 0; i < _countof(k_PosixSignals); i++) {
                if (i) wprintf(L" ");
                wprintf(L"%s", k_PosixSignals[i].name);
            }
            wprintf(L"\n");
            return 0;
        }
        int status = 0;
        for (size_t i = 0; i < targetCount; i++) {
            const PosixSignal *found = FindKillSignal(targets[i]);
            if (!found) {
                wprintf(L"kill: %s: invalid signal specification\n", targets[i]);
                status = 1;
                continue;
            }
            wprintf(L"%s%s", found->name, i + 1 < targetCount ? L" " : L"");
        }
        wprintf(L"\n");
        return status;
    }

    if (targetCount == 0) {
        wprintf(L"Usage: kill [-s signal | -signal] [-l [signal ...]] pid ...\n");
        return 2;
    }

    int status = 0;
    for (size_t i = 0; i < targetCount; i++) {
        if (targets[i][0] == L'%') {
            int jobId = ParseJobSpec(targets[i]);
            JobEntry *job = NULL;
            for (int attempt = 0; attempt < 10 && !job; attempt++) {
                JobsLock();
                job = JobsFind(jobId);
                JobsUnlock();
                if (!job && attempt < 9) Sleep(10);
            }
            if (!job) {
                wprintf(L"kill: %s: no such job\n", targets[i]);
                status = 1;
                continue;
            }
            JobsLock();
            job = JobsFind(jobId);
            if (!job) {
                JobsUnlock();
                wprintf(L"kill: %s: no such job\n", targets[i]);
                status = 1;
                continue;
            }
            DWORD pid = job->pid;
            HANDLE thread = job->hThread;
            bool threadOnly = job->hProcess == NULL;
            JobsUnlock();
            bool delivered = false;
            if (!threadOnly && pid != 0) {
                if (KillOpenPid(pid, signal) == 0) {
                    delivered = true;
                } else {
                    status = 1;
                }
            } else if (signal == CMDC_SIG_CHECK) {
                delivered = thread != NULL;
                if (!delivered) status = 1;
            } else if (signal == CMDC_SIG_CONT && thread) {
                delivered = ResumeThread(thread) != (DWORD)-1;
                if (!delivered) status = 1;
            } else if ((signal == CMDC_SIG_STOP || signal == CMDC_SIG_TSTP) &&
                       thread) {
                delivered = SuspendThread(thread) != (DWORD)-1;
                if (!delivered) status = 1;
            } else if (!thread ||
                       !TerminateThread(
                           thread,
                           (DWORD)CmdcSignalExitStatus((unsigned int)signal))) {
                wprintf(L"kill: %s: could not terminate job\n", targets[i]);
                status = 1;
            } else {
                delivered = true;
            }
            if (delivered && signal != CMDC_SIG_CHECK) {
                JobsNotifySignal(jobId, signal);
            }
            continue;
        }
        unsigned long long pidValue = 0;
        if (ParseUnsignedCount(targets[i], &pidValue)) {
            if (pidValue == 0 || pidValue > 0xFFFFFFFFULL) {
                wprintf(L"kill: (%s) - No such process\n", targets[i]);
                status = 1;
            } else if (KillOpenPid((DWORD)pidValue, signal) != 0) {
                status = 1;
            }
            continue;
        }

        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) {
            wprintf(L"kill: could not enumerate processes (Error %lu)\n", GetLastError());
            status = 1;
            continue;
        }
        PROCESSENTRY32W entry = {0};
        entry.dwSize = sizeof(entry);
        DWORD matched = 0;
        if (Process32FirstW(snap, &entry)) {
            do {
                if (_wcsicmp(entry.szExeFile, targets[i]) == 0) {
                    matched++;
                    if (KillOpenPid(entry.th32ProcessID, signal) != 0) status = 1;
                }
            } while (Process32NextW(snap, &entry));
        }
        CloseHandle(snap);
        if (matched == 0) {
            wprintf(L"kill: %s: No such process\n", targets[i]);
            status = 1;
        }
    }
    return status;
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
    } else {
        DWORD err = GetLastError();
        wprintf(L"Could not enumerate services (error %lu).\n", err);
    }
    bool success = bSuccess && buf;
    free(buf);
    pCloseSC(hScm);
    FreeLibrary(hAdv);
    return success ? 0 : 1;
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

static void JobsDiscardLocked(JobEntry *job) {
    if (!job) return;
    if (job->hProcess) CloseHandle(job->hProcess);
    if (job->hThread) CloseHandle(job->hThread);
    CmdcSignalMailboxDestroy(job->signalMailbox);
    memset(job, 0, sizeof(*job));
}

static bool JobsNotifySignal(int jobId, int signal) {
    if (signal <= 0) return false;
    JobsLock();
    JobEntry *job = JobsFind(jobId);
    if (!job) {
        JobsUnlock();
        return false;
    }

    bool posted = CmdcSignalMailboxPost(job->signalMailbox,
                                        (unsigned int)signal,
                                        CMDC_SIGNAL_COALESCE);
    if (signal == CMDC_SIG_STOP || signal == CMDC_SIG_TSTP) {
        CmdcSignalMailboxDiscard(job->signalMailbox, CMDC_SIG_CONT);
        job->status = JOB_STOPPED;
    } else if (signal == CMDC_SIG_CONT) {
        CmdcSignalMailboxDiscard(job->signalMailbox, CMDC_SIG_STOP);
        CmdcSignalMailboxDiscard(job->signalMailbox, CMDC_SIG_TSTP);
        job->status = JOB_RUNNING;
    } else if (!job->hProcess && signal != CMDC_SIG_CHECK) {
        job->status = JOB_DONE;
        job->exitCode = CmdcSignalExitStatus((unsigned int)signal);
    }
    JobsUnlock();
    return posted;
}

void JobsInit(void) {
    JobsLock();
    for (size_t i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].id != 0) JobsDiscardLocked(&g_Jobs[i]);
    }
    memset(g_Jobs, 0, sizeof(g_Jobs));
    g_JobCount = 0;
    g_CurrentJobId = 0;
    JobsUnlock();
    CmdcTerminalShutdown();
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
                JobsDiscardLocked(&g_Jobs[i]);
                if (g_JobCount > 0) g_JobCount--;
                slot = i;
                break;
            }
        }
    }
    if (slot == MAX_JOBS) {
        JobsUnlock();
        return -1;
    }

    CmdcSignalMailbox *mailbox = CmdcSignalMailboxCreate();
    if (!mailbox) {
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
    g_Jobs[slot].signalMailbox = mailbox;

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

static void JobsRecomputeCurrent(void) {
    int current = 0;
    for (size_t i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].id > current) current = g_Jobs[i].id;
    }
    g_CurrentJobId = current;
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
            CmdcSignalMailboxDestroy(g_Jobs[i].signalMailbox);
            g_Jobs[i].signalMailbox = NULL;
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
            JobsDiscardLocked(&g_Jobs[i]);
        }
    }
    g_JobCount = 0;
    g_CurrentJobId = 0;
    JobsUnlock();
}

int Builtin_Jobs(wchar_t *args) {
    (void)args;
    JobsUpdateStatus();
    JobsLock();
    for (size_t i = 0; i < MAX_JOBS; i++) {
        if (g_Jobs[i].id != 0) {
            wchar_t marker = (g_Jobs[i].id == g_CurrentJobId) ? L'+' : L'-';
            const wchar_t *statusStr = L"Running";
            if (g_Jobs[i].status == JOB_STOPPED) statusStr = L"Stopped";
            else if (g_Jobs[i].status == JOB_DONE) statusStr = L"Done";

            if (g_Jobs[i].status == JOB_DONE) {
                wprintf(L"[%d]%c  Done(%d)       (PID: %lu)  %s\n",
                        g_Jobs[i].id, marker, g_Jobs[i].exitCode, g_Jobs[i].pid, g_Jobs[i].command);
            } else {
                wprintf(L"[%d]%c  %-10s (PID: %lu)  %s\n",
                        g_Jobs[i].id, marker, statusStr, g_Jobs[i].pid, g_Jobs[i].command);
            }
            if (g_Jobs[i].status == JOB_DONE) {
                g_Jobs[i].notified = true;
                if (g_Jobs[i].hProcess) { CloseHandle(g_Jobs[i].hProcess); g_Jobs[i].hProcess = NULL; }
                if (g_Jobs[i].hThread) { CloseHandle(g_Jobs[i].hThread); g_Jobs[i].hThread = NULL; }
                CmdcSignalMailboxDestroy(g_Jobs[i].signalMailbox);
                g_Jobs[i].signalMailbox = NULL;
            }
        }
    }
    JobsUnlock();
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
    JobsLock();
    int targetId = ParseJobSpec(args);
    if (targetId <= 0) {
        JobsUnlock();
        wprintf(L"fg: no current job\n");
        return 1;
    }
    JobEntry *job = JobsFind(targetId);
    if (!job) {
        JobsUnlock();
        wprintf(L"fg: %d: no such job\n", targetId);
        return 1;
    }

    if (job->status == JOB_DONE) {
        wprintf(L"[%d] Done (%d)  %s\n", job->id, job->exitCode, job->command);
        job->notified = true;
        int ec = job->exitCode;
        JobsDiscardLocked(job);
        if (g_JobCount > 0) g_JobCount--;
        JobsRecomputeCurrent();
        JobsUnlock();
        g_LastExitCode = ec;
        return ec;
    }

    /* Print job command to console just like bash fg */
    wprintf(L"%s\n", job->command);
    CmdcTerminalForeground(job->pid);

    /* If stopped, resume its thread */
    if (job->status == JOB_STOPPED) {
        bool resumed = false;
        if (job->hProcess) {
            resumed = KillOpenPid(job->pid, CMDC_SIG_CONT) == 0;
        } else if (job->hThread) {
            resumed = ResumeThread(job->hThread) != (DWORD)-1;
        }
        if (!resumed) {
            JobsUnlock();
            wprintf(L"fg: %d: could not resume job\n", targetId);
            return 1;
        }
        job->status = JOB_RUNNING;
        CmdcSignalMailboxClear(job->signalMailbox);
    }

    /* Bring to foreground and wait (release lock while blocking) */
    g_Interrupted = FALSE;
    DWORD exitCode = 0;
    HANDLE hProc = job->hProcess;
    HANDLE hThr = job->hThread;
    HANDLE waitHandle = hProc ? hProc : hThr;
    CmdcSignalMailbox *mailbox = job->signalMailbox;
    bool keepStoppedJob = false;
    JobsUnlock();

    for (;;) {
        unsigned int deliveredSignal = 0;
        CmdcSignalWaitResult waitResult = CmdcSignalMailboxWait(
            mailbox, waitHandle, &g_Interrupted, INFINITE, &deliveredSignal);
        if (waitResult == CMDC_SIGNAL_WAIT_COMPLETE) {
            if (hProc) GetExitCodeProcess(hProc, &exitCode);
            else if (hThr) GetExitCodeThread(hThr, &exitCode);
            break;
        }
        if (waitResult == CMDC_SIGNAL_WAIT_INTERRUPTED) {
            g_Interrupted = TRUE;
            break;
        }
        if (waitResult == CMDC_SIGNAL_WAIT_SIGNAL) {
            if (deliveredSignal == CMDC_SIG_STOP ||
                deliveredSignal == CMDC_SIG_TSTP) {
                exitCode = (DWORD)CmdcSignalExitStatus(deliveredSignal);
                keepStoppedJob = true;
                break;
            }
            if (deliveredSignal == CMDC_SIG_CONT) continue;
            continue;
        }
        if (waitResult == CMDC_SIGNAL_WAIT_ERROR) {
            exitCode = 1;
            break;
        }
    }

    if (g_Interrupted && (hProc || hThr)) {
        /* Ctrl+C sends interrupt to process */
        if (hProc) TerminateProcess(hProc, 130);
        else TerminateThread(hThr, 130);
        exitCode = 130;
    }

    JobsLock();
    job = JobsFind(targetId);
    if (job) {
        if (keepStoppedJob) {
            job->status = JOB_STOPPED;
            job->exitCode = 0;
        } else {
            JobsDiscardLocked(job);
            if (g_JobCount > 0) g_JobCount--;
            JobsRecomputeCurrent();
        }
    }
    JobsUnlock();

    int retCode = (int)exitCode;
    g_LastExitCode = retCode;
    return retCode;
}

int Builtin_Suspend(wchar_t *args) {
    JobsUpdateStatus();
    JobsLock();
    int targetId = ParseJobSpec(args);
    if (targetId <= 0) {
        JobsUnlock();
        wprintf(L"suspend: no current job\n");
        return 1;
    }
    JobEntry *job = JobsFind(targetId);
    if (!job || job->status == JOB_DONE) {
        JobsUnlock();
        wprintf(L"suspend: %d: no such active job\n", targetId);
        return 1;
    }
    bool suspended = false;
    if (job->hProcess) {
        suspended = KillOpenPid(job->pid, CMDC_SIG_STOP) == 0;
    } else if (job->hThread) {
        suspended = SuspendThread(job->hThread) != (DWORD)-1;
    }
    if (!suspended) {
        JobsUnlock();
        wprintf(L"suspend: %d: could not stop job\n", targetId);
        return 1;
    }
    job->status = JOB_STOPPED;
    CmdcTerminalBackground(job->pid);
    CmdcSignalMailboxPost(job->signalMailbox, CMDC_SIG_STOP,
                          CMDC_SIGNAL_COALESCE);
    wprintf(L"[%d]+ Stopped  %s\n", job->id, job->command);
    JobsUnlock();
    return 0;
}

int Builtin_Bg(wchar_t *args) {
    JobsUpdateStatus();
    JobsLock();
    int targetId = ParseJobSpec(args);
    if (targetId <= 0) {
        JobsUnlock();
        wprintf(L"bg: no current job\n");
        return 1;
    }
    JobEntry *job = JobsFind(targetId);
    if (!job) {
        JobsUnlock();
        wprintf(L"bg: %d: no such job\n", targetId);
        return 1;
    }

    if (job->status == JOB_DONE) {
        JobsUnlock();
        wprintf(L"bg: job has already completed\n");
        return 1;
    }
    CmdcTerminalBackground(job->pid);

    if (job->status == JOB_STOPPED) {
        bool resumed = false;
        if (job->hProcess) {
            resumed = KillOpenPid(job->pid, CMDC_SIG_CONT) == 0;
        } else if (job->hThread) {
            resumed = ResumeThread(job->hThread) != (DWORD)-1;
        }
        if (!resumed) {
            JobsUnlock();
            wprintf(L"bg: %d: could not resume job\n", targetId);
            return 1;
        }
        job->status = JOB_RUNNING;
        CmdcSignalMailboxClear(job->signalMailbox);
        CmdcSignalMailboxPost(job->signalMailbox, CMDC_SIG_CONT,
                              CMDC_SIGNAL_COALESCE);
    }

    wprintf(L"[%d]+ %s &\n", job->id, job->command);
    JobsUnlock();
    return 0;
}

int Builtin_Wait(wchar_t *args) {
    JobsUpdateStatus();
    if (!args || !*TrimWhitespace(args)) {
        /* POSIX wait without operands waits for all current jobs and succeeds. */
        while (1) {
            HANDLE hWait = NULL;
            bool isProc = false;
            int waitId = 0;
            CmdcSignalMailbox *mailbox = NULL;
            JobsLock();
            for (size_t i = 0; i < MAX_JOBS; i++) {
                if (g_Jobs[i].id != 0 && g_Jobs[i].status == JOB_RUNNING &&
                    (g_Jobs[i].hProcess || g_Jobs[i].hThread)) {
                    hWait = g_Jobs[i].hProcess ? g_Jobs[i].hProcess : g_Jobs[i].hThread;
                    isProc = (g_Jobs[i].hProcess != NULL);
                    waitId = g_Jobs[i].id;
                    mailbox = g_Jobs[i].signalMailbox;
                    break;
                }
            }
            JobsUnlock();
            if (!hWait) break;

            DWORD ec = 0;
            unsigned int deliveredSignal = 0;
            CmdcSignalWaitResult waitResult = CmdcSignalMailboxWait(
                mailbox, hWait, &g_Interrupted, INFINITE, &deliveredSignal);
            if (waitResult == CMDC_SIGNAL_WAIT_INTERRUPTED) {
                g_LastExitCode = 130;
                return 130;
            }
            if (waitResult == CMDC_SIGNAL_WAIT_SIGNAL) continue;
            if (waitResult != CMDC_SIGNAL_WAIT_COMPLETE) {
                g_LastExitCode = 1;
                return 1;
            }
            if (isProc) GetExitCodeProcess(hWait, &ec);
            else GetExitCodeThread(hWait, &ec);
            JobsLock();
            JobEntry *j = JobsFind(waitId);
            if (j) {
                j->status = JOB_DONE;
                j->exitCode = (int)ec;
                j->notified = true;
            }
            JobsUnlock();
        }
        JobsLock();
        for (size_t i = 0; i < MAX_JOBS; i++) {
            if (g_Jobs[i].id == 0) continue;
            if (g_Jobs[i].status == JOB_DONE) {
                JobsDiscardLocked(&g_Jobs[i]);
                if (g_JobCount > 0) g_JobCount--;
            }
        }
        JobsRecomputeCurrent();
        JobsUnlock();
        g_LastExitCode = 0;
        return 0;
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

        if (targetId > 0) {
            for (int attempt = 0; attempt < 10; attempt++) {
                JobsLock();
                bool found = JobsFind(targetId) != NULL;
                JobsUnlock();
                if (found) break;
                if (attempt < 9) Sleep(10);
            }
        }

        JobsLock();
        JobEntry *job = NULL;
        if (targetId > 0) job = JobsFind(targetId);
        else if (targetPid > 0) job = JobsFindByPid(targetPid);

        if (job) {
            if (job->status != JOB_DONE) {
                HANDLE hWait = job->hProcess ? job->hProcess : job->hThread;
                bool isProc = (job->hProcess != NULL);
                int jid = job->id;
                CmdcSignalMailbox *mailbox = job->signalMailbox;
                JobsUnlock();
                if (hWait) {
                    DWORD ec = 0;
                    unsigned int deliveredSignal = 0;
                    CmdcSignalWaitResult waitResult = CMDC_SIGNAL_WAIT_SIGNAL;
                    while (waitResult == CMDC_SIGNAL_WAIT_SIGNAL &&
                           deliveredSignal != CMDC_SIG_STOP &&
                           deliveredSignal != CMDC_SIG_TSTP) {
                        deliveredSignal = 0;
                        waitResult = CmdcSignalMailboxWait(
                            mailbox, hWait, &g_Interrupted, INFINITE,
                            &deliveredSignal);
                    }
                    if (waitResult == CMDC_SIGNAL_WAIT_INTERRUPTED) {
                        lastRet = 130;
                        continue;
                    }
                    if (waitResult == CMDC_SIGNAL_WAIT_SIGNAL) {
                        lastRet = CmdcSignalExitStatus(deliveredSignal);
                        continue;
                    }
                    if (waitResult != CMDC_SIGNAL_WAIT_COMPLETE) {
                        lastRet = 1;
                        continue;
                    }
                    if (isProc) GetExitCodeProcess(hWait, &ec);
                    else GetExitCodeThread(hWait, &ec);
                    JobsLock();
                    JobEntry *j2 = JobsFind(jid);
                    if (j2) {
                        j2->status = JOB_DONE;
                        j2->exitCode = (int)ec;
                    }
                    JobsUnlock();
                    lastRet = (int)ec;
                    JobsLock();
                    JobEntry *done = JobsFind(jid);
                    if (done) {
                        JobsDiscardLocked(done);
                        if (g_JobCount > 0) g_JobCount--;
                        if (g_CurrentJobId == jid) JobsRecomputeCurrent();
                    }
                    JobsUnlock();
                } else {
                    lastRet = 127;
                }
            } else {
                lastRet = job->exitCode;
                int jid = job->id;
                JobsDiscardLocked(job);
                if (g_JobCount > 0) g_JobCount--;
                if (g_CurrentJobId == jid) JobsRecomputeCurrent();
                JobsUnlock();
            }
        } else {
            JobsUnlock();
            if (targetPid > 0) {
                wprintf(L"wait: pid %lu is not a child of this shell\n", targetPid);
                lastRet = 127;
            } else {
                wprintf(L"wait: %s: no such job\n", token);
                lastRet = 127;
            }
        }
    }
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
    HMODULE hPsapi = NULL;
    PFN_GetProcessMemoryInfo pGetMemInfo = (PFN_GetProcessMemoryInfo)GetProcAddress(hK32, "K32GetProcessMemoryInfo");
    if (!pGetMemInfo) {
        hPsapi = LoadLibraryW(L"psapi.dll");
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

    if (hPsapi) FreeLibrary(hPsapi);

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

    typedef int (WINAPI *PFN_MessageBoxW)(HWND, LPCWSTR, LPCWSTR, UINT);
    HMODULE hUser32 = LoadLibraryW(L"user32.dll");
    PFN_MessageBoxW pMessageBoxW = hUser32 ? (PFN_MessageBoxW)(void *)GetProcAddress(hUser32, "MessageBoxW") : NULL;
    if (!pMessageBoxW) {
        if (hUser32) FreeLibrary(hUser32);
        wprintf(L"[%s] %s\n", title, msg);
        g_LastExitCode = IDOK;
        return IDOK;
    }
    HWND hWnd = GetConsoleWindow();
    int btn = pMessageBoxW(hWnd, msg, title, uType | MB_TASKMODAL);
    FreeLibrary(hUser32);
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
            if (swprintf_s(safeCmd, _countof(safeCmd), L"\"%s\" %s", resolvedPath, p + ti) < 0) {
                wprintf(L"detach: command line too long.\n");
                return 1;
            }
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
                    if (written != memSize) {
                        wprintf(L"Error: short write (%zu of %zu bytes) to %s\n", written, memSize, targetFile);
                    } else {
                        wprintf(L"Writing %zu bytes to %s\n", written, targetFile);
                    }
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
        if (swprintf_s(params, _countof(params),
                       L"/d --privileged /c %s", cmd) < 0) {
            wprintf(L"sudo: command line too long.\n");
            return 1;
        }
    } else {
        wcscpy_s(params, _countof(params), L"/d --privileged");
    }

    typedef BOOL (WINAPI *PFN_ShellExecuteExW)(SHELLEXECUTEINFOW *);
    HMODULE hShell32 = LoadLibraryW(L"shell32.dll");
    PFN_ShellExecuteExW pShellExecEx = hShell32 ? (PFN_ShellExecuteExW)(void *)GetProcAddress(hShell32, "ShellExecuteExW") : NULL;
    if (!pShellExecEx) {
        if (hShell32) FreeLibrary(hShell32);
        wprintf(L"sudo: shell32.dll is not available in this headless environment.\n");
        return 1;
    }

    SHELLEXECUTEINFOW sei = {0};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"runas";
    sei.lpFile = cmdcExe;
    sei.lpParameters = params;
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.nShow = SW_SHOWNORMAL;

    if (!pShellExecEx(&sei)) {
        DWORD err = GetLastError();
        if (err == ERROR_CANCELLED) {
            wprintf(L"sudo: elevation canceled by user.\n");
        } else {
            wprintf(L"sudo: failed to elevate (error %lu).\n", err);
        }
        FreeLibrary(hShell32);
        return 1;
    }

    DWORD exitCode = 0;
    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, INFINITE);
        GetExitCodeProcess(sei.hProcess, &exitCode);
        CloseHandle(sei.hProcess);
    }
    FreeLibrary(hShell32);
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

    typedef HINSTANCE (WINAPI *PFN_ShellExecuteW)(HWND, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, INT);
    HMODULE hShell32 = LoadLibraryW(L"shell32.dll");
    PFN_ShellExecuteW pShellExec = hShell32 ? (PFN_ShellExecuteW)(void *)GetProcAddress(hShell32, "ShellExecuteW") : NULL;
    if (!pShellExec) {
        if (hShell32) FreeLibrary(hShell32);
        wprintf(L"open: shell32.dll is not available in this headless environment.\n");
        return 1;
    }

    HINSTANCE hInst = pShellExec(NULL, L"open", target, NULL, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)hInst <= 32) {
        /* Fallback to explore if directory or folder */
        hInst = pShellExec(NULL, L"explore", target, NULL, NULL, SW_SHOWNORMAL);
        if ((INT_PTR)hInst <= 32) {
            wprintf(L"open: cannot open '%s' (code %Id)\n", target, (INT_PTR)hInst);
            FreeLibrary(hShell32);
            return 1;
        }
    }
    FreeLibrary(hShell32);
    return 0;
}

/* ========================================================================= */
/* TASKLIST & TASKKILL - Windows CMD-Compatible Process Management           */
/* ========================================================================= */

typedef enum {
    TF_STATUS = 0,
    TF_IMAGENAME,
    TF_PID,
    TF_SESSION,
    TF_SESSIONNAME,
    TF_CPUTIME,
    TF_MEMUSAGE,
    TF_USERNAME,
    TF_SERVICES,
    TF_WINDOWTITLE,
    TF_MODULES
} TaskFilterField;

typedef enum {
    TO_EQ = 0,
    TO_NE,
    TO_GT,
    TO_LT,
    TO_GE,
    TO_LE
} TaskFilterOp;

typedef struct TaskFilter {
    TaskFilterField field;
    TaskFilterOp op;
    wchar_t valueStr[256];
    unsigned long long valueNum;
} TaskFilter;

#define MAX_TASK_FILTERS 32
#define TASK_NEED_MEM      0x01u
#define TASK_NEED_TIME     0x02u
#define TASK_NEED_USER     0x04u
#define TASK_NEED_WINDOW   0x08u
#define TASK_NEED_SERVICES 0x10u
#define TASK_NEED_MODULES  0x20u

typedef struct TaskFilterSet {
    TaskFilter items[MAX_TASK_FILTERS];
    size_t count;
    unsigned int needFlags;
} TaskFilterSet;

typedef struct TaskProcEntry {
    DWORD pid;
    DWORD ppid;
    DWORD sessionId;
    wchar_t imageName[MAX_PATH];
    wchar_t sessionName[64];
    unsigned long long memUsageKB;
    bool memValid;
    unsigned long long cpuTimeSec;
    bool cpuValid;
    wchar_t status[32];
    wchar_t userName[256];
    wchar_t windowTitle[256];
    bool hasWindow;
    wchar_t *services;
    wchar_t *modules;
    bool treeVisited;
} TaskProcEntry;

typedef struct TaskSvcItem {
    DWORD pid;
    wchar_t name[256];
} TaskSvcItem;

typedef struct TaskWinItem {
    DWORD pid;
    HWND hwnd;
    bool isHung;
    wchar_t title[256];
} TaskWinItem;

typedef struct TaskWinEnumCtx {
    TaskWinItem *items;
    size_t count;
    size_t capacity;
    BOOL (WINAPI *pIsHungAppWindow)(HWND);
} TaskWinEnumCtx;

static void EnableDebugPrivilegeBestEffort(void) {
    typedef BOOL (WINAPI *PFN_OpenProcessToken)(HANDLE, DWORD, PHANDLE);
    typedef BOOL (WINAPI *PFN_LookupPrivilegeValueW)(LPCWSTR, LPCWSTR, PLUID);
    typedef BOOL (WINAPI *PFN_AdjustTokenPrivileges)(HANDLE, BOOL, PTOKEN_PRIVILEGES, DWORD, PTOKEN_PRIVILEGES, PDWORD);

    HMODULE hAdv = LoadLibraryW(L"advapi32.dll");
    if (!hAdv) return;
    PFN_OpenProcessToken pOpenTok = (PFN_OpenProcessToken)(void *)GetProcAddress(hAdv, "OpenProcessToken");
    PFN_LookupPrivilegeValueW pLookupPriv = (PFN_LookupPrivilegeValueW)(void *)GetProcAddress(hAdv, "LookupPrivilegeValueW");
    PFN_AdjustTokenPrivileges pAdjustPriv = (PFN_AdjustTokenPrivileges)(void *)GetProcAddress(hAdv, "AdjustTokenPrivileges");

    if (pOpenTok && pLookupPriv && pAdjustPriv) {
        HANDLE hToken = NULL;
        if (pOpenTok(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken)) {
            LUID luid;
            if (pLookupPriv(NULL, L"SeDebugPrivilege", &luid)) {
                TOKEN_PRIVILEGES tp;
                tp.PrivilegeCount = 1;
                tp.Privileges[0].Luid = luid;
                tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
                pAdjustPriv(hToken, FALSE, &tp, sizeof(tp), NULL, NULL);
            }
            CloseHandle(hToken);
        }
    }
    FreeLibrary(hAdv);
}

static bool IsLocalSystemName(const wchar_t *sys) {
    if (!sys || !*sys) return true;
    if (wcscmp(sys, L".") == 0 || _wcsicmp(sys, L"localhost") == 0 ||
        wcscmp(sys, L"127.0.0.1") == 0) {
        return true;
    }
    wchar_t compName[256] = {0};
    DWORD sz = _countof(compName);
    if (GetComputerNameW(compName, &sz) && _wcsicmp(sys, compName) == 0) {
        return true;
    }
    return false;
}

static bool ParseCpuTimeString(const wchar_t *str, unsigned long long *outSec) {
    if (!str || !*str) return false;
    unsigned long long parts[3] = {0, 0, 0};
    size_t count = 0;
    const wchar_t *p = str;
    while (*p && count < 3) {
        if (!iswdigit(*p)) return false;
        unsigned long long val = 0;
        while (iswdigit(*p)) {
            val = val * 10 + (unsigned long long)(*p - L'0');
            p++;
        }
        parts[count++] = val;
        if (*p == L':') {
            p++;
            if (!*p) return false;
        } else if (*p != L'\0') {
            return false;
        }
    }
    if (*p != L'\0') return false;
    if (count == 3) {
        if (parts[1] >= 60 || parts[2] >= 60) return false;
        *outSec = parts[0] * 3600ULL + parts[1] * 60ULL + parts[2];
        return true;
    }
    if (count == 2) {
        if (parts[1] >= 60) return false;
        *outSec = parts[0] * 60ULL + parts[1];
        return true;
    }
    if (count == 1) {
        *outSec = parts[0];
        return true;
    }
    return false;
}

static bool ParseTaskFilter(const wchar_t *expr, TaskFilterSet *set, wchar_t *errBuf, size_t errSize) {
    if (set->count >= MAX_TASK_FILTERS) {
        swprintf_s(errBuf, errSize, L"ERROR: Too many /FI filters specified (maximum %d).", MAX_TASK_FILTERS);
        return false;
    }
    wchar_t buf[512];
    wcsncpy_s(buf, _countof(buf), expr, _TRUNCATE);
    wchar_t *p = TrimWhitespace(buf);
    if (!*p) {
        swprintf_s(errBuf, errSize, L"ERROR: The search filter cannot be recognized.");
        return false;
    }

    /* Extract field name */
    wchar_t fieldTok[64] = {0};
    size_t fi = 0;
    while (*p && !iswspace(*p) && fi + 1 < _countof(fieldTok)) {
        fieldTok[fi++] = *p++;
    }
    fieldTok[fi] = L'\0';
    while (*p && iswspace(*p)) p++;

    /* Extract operator */
    wchar_t opTok[16] = {0};
    size_t oi = 0;
    while (*p && !iswspace(*p) && oi + 1 < _countof(opTok)) {
        opTok[oi++] = *p++;
    }
    opTok[oi] = L'\0';
    while (*p && iswspace(*p)) p++;

    wchar_t *valTok = TrimWhitespace(p);
    if (!fieldTok[0] || !opTok[0] || !valTok[0]) {
        swprintf_s(errBuf, errSize, L"ERROR: The search filter cannot be recognized.");
        return false;
    }

    TaskFilter f;
    memset(&f, 0, sizeof(f));

    if (_wcsicmp(opTok, L"eq") == 0) f.op = TO_EQ;
    else if (_wcsicmp(opTok, L"ne") == 0) f.op = TO_NE;
    else if (_wcsicmp(opTok, L"gt") == 0) f.op = TO_GT;
    else if (_wcsicmp(opTok, L"lt") == 0) f.op = TO_LT;
    else if (_wcsicmp(opTok, L"ge") == 0) f.op = TO_GE;
    else if (_wcsicmp(opTok, L"le") == 0) f.op = TO_LE;
    else {
        swprintf_s(errBuf, errSize, L"ERROR: The search filter cannot be recognized.");
        return false;
    }

    bool stringOnly = false;
    if (_wcsicmp(fieldTok, L"STATUS") == 0) {
        f.field = TF_STATUS;
        stringOnly = true;
        set->needFlags |= TASK_NEED_WINDOW;
    } else if (_wcsicmp(fieldTok, L"IMAGENAME") == 0) {
        f.field = TF_IMAGENAME;
        stringOnly = true;
    } else if (_wcsicmp(fieldTok, L"PID") == 0) {
        f.field = TF_PID;
        if (!ParseUnsignedCount(valTok, &f.valueNum)) {
            swprintf_s(errBuf, errSize, L"ERROR: Invalid filter value '%s' for PID.", valTok);
            return false;
        }
    } else if (_wcsicmp(fieldTok, L"SESSION") == 0) {
        f.field = TF_SESSION;
        if (!ParseUnsignedCount(valTok, &f.valueNum)) {
            swprintf_s(errBuf, errSize, L"ERROR: Invalid filter value '%s' for SESSION.", valTok);
            return false;
        }
    } else if (_wcsicmp(fieldTok, L"SESSIONNAME") == 0) {
        f.field = TF_SESSIONNAME;
        stringOnly = true;
    } else if (_wcsicmp(fieldTok, L"CPUTIME") == 0) {
        f.field = TF_CPUTIME;
        if (!ParseCpuTimeString(valTok, &f.valueNum)) {
            swprintf_s(errBuf, errSize, L"ERROR: Invalid CPUTIME filter value '%s' (expected hh:mm:ss).", valTok);
            return false;
        }
        set->needFlags |= TASK_NEED_TIME;
    } else if (_wcsicmp(fieldTok, L"MEMUSAGE") == 0) {
        f.field = TF_MEMUSAGE;
        wchar_t memBuf[64];
        wcsncpy_s(memBuf, _countof(memBuf), valTok, _TRUNCATE);
        size_t ml = wcslen(memBuf);
        if (ml > 1 && (memBuf[ml - 1] == L'K' || memBuf[ml - 1] == L'k')) {
            memBuf[ml - 1] = L'\0';
            TrimWhitespace(memBuf);
        }
        if (!ParseUnsignedCount(TrimWhitespace(memBuf), &f.valueNum)) {
            swprintf_s(errBuf, errSize, L"ERROR: Invalid MEMUSAGE filter value '%s'.", valTok);
            return false;
        }
        set->needFlags |= TASK_NEED_MEM;
    } else if (_wcsicmp(fieldTok, L"USERNAME") == 0) {
        f.field = TF_USERNAME;
        stringOnly = true;
        set->needFlags |= TASK_NEED_USER;
    } else if (_wcsicmp(fieldTok, L"SERVICES") == 0) {
        f.field = TF_SERVICES;
        stringOnly = true;
        set->needFlags |= TASK_NEED_SERVICES;
    } else if (_wcsicmp(fieldTok, L"WINDOWTITLE") == 0) {
        f.field = TF_WINDOWTITLE;
        stringOnly = true;
        set->needFlags |= TASK_NEED_WINDOW;
    } else if (_wcsicmp(fieldTok, L"MODULES") == 0) {
        f.field = TF_MODULES;
        stringOnly = true;
        set->needFlags |= TASK_NEED_MODULES;
    } else {
        swprintf_s(errBuf, errSize, L"ERROR: The search filter cannot be recognized.");
        return false;
    }

    if (stringOnly && f.op != TO_EQ && f.op != TO_NE) {
        swprintf_s(errBuf, errSize, L"ERROR: Invalid operator '%s' for filter '%s'.", opTok, fieldTok);
        return false;
    }

    wcsncpy_s(f.valueStr, _countof(f.valueStr), valTok, _TRUNCATE);
    set->items[set->count++] = f;
    return true;
}

static bool CompareNumericFilter(unsigned long long actual, TaskFilterOp op, unsigned long long target) {
    switch (op) {
        case TO_EQ: return actual == target;
        case TO_NE: return actual != target;
        case TO_GT: return actual > target;
        case TO_LT: return actual < target;
        case TO_GE: return actual >= target;
        case TO_LE: return actual <= target;
    }
    return false;
}

static bool MatchCommaListWildcard(const wchar_t *commaList, const wchar_t *pattern) {
    if (!commaList || !*commaList) {
        return MatchWildcard(pattern, L"N/A");
    }
    const wchar_t *p = commaList;
    while (*p) {
        while (*p == L',' || *p == L' ') p++;
        if (!*p) break;
        const wchar_t *start = p;
        while (*p && *p != L',') p++;
        size_t len = (size_t)(p - start);
        while (len > 0 && start[len - 1] == L' ') len--;
        wchar_t item[256];
        if (len >= _countof(item)) len = _countof(item) - 1;
        wcsncpy_s(item, _countof(item), start, len);
        item[len] = L'\0';
        if (MatchWildcard(pattern, item)) return true;
    }
    return false;
}

static bool TaskMatchesFilters(const TaskProcEntry *proc, const TaskFilterSet *set) {
    for (size_t i = 0; i < set->count; i++) {
        const TaskFilter *f = &set->items[i];
        bool match = false;
        switch (f->field) {
            case TF_STATUS:
                match = MatchWildcard(f->valueStr, proc->status);
                if (f->op == TO_NE) match = !match;
                break;
            case TF_IMAGENAME:
                match = MatchWildcard(f->valueStr, proc->imageName);
                if (f->op == TO_NE) match = !match;
                break;
            case TF_PID:
                match = CompareNumericFilter(proc->pid, f->op, f->valueNum);
                break;
            case TF_SESSION:
                match = CompareNumericFilter(proc->sessionId, f->op, f->valueNum);
                break;
            case TF_SESSIONNAME:
                match = MatchWildcard(f->valueStr, proc->sessionName);
                if (f->op == TO_NE) match = !match;
                break;
            case TF_CPUTIME:
                if (!proc->cpuValid) { match = false; break; }
                match = CompareNumericFilter(proc->cpuTimeSec, f->op, f->valueNum);
                break;
            case TF_MEMUSAGE:
                if (!proc->memValid) { match = false; break; }
                match = CompareNumericFilter(proc->memUsageKB, f->op, f->valueNum);
                break;
            case TF_USERNAME:
                match = MatchWildcard(f->valueStr, proc->userName);
                if (f->op == TO_NE) match = !match;
                break;
            case TF_SERVICES:
                match = MatchCommaListWildcard(proc->services, f->valueStr);
                if (f->op == TO_NE) match = !match;
                break;
            case TF_WINDOWTITLE:
                match = MatchWildcard(f->valueStr, proc->windowTitle);
                if (f->op == TO_NE) match = !match;
                break;
            case TF_MODULES:
                match = MatchCommaListWildcard(proc->modules, f->valueStr);
                if (f->op == TO_NE) match = !match;
                break;
        }
        if (!match) return false;
    }
    return true;
}

static BOOL CALLBACK TaskEnumWindowsProc(HWND hwnd, LPARAM lParam) {
    TaskWinEnumCtx *ctx = (TaskWinEnumCtx *)lParam;
    typedef BOOL (WINAPI *PFN_IsWindowVisible)(HWND);
    typedef DWORD (WINAPI *PFN_GetWindowThreadProcessId)(HWND, LPDWORD);
    typedef int (WINAPI *PFN_GetWindowTextW)(HWND, LPWSTR, int);
    typedef HWND (WINAPI *PFN_GetWindow)(HWND, UINT);

    HMODULE hU32 = GetModuleHandleW(L"user32.dll");
    if (!hU32) return FALSE;
    PFN_GetWindowThreadProcessId pGetPid = (PFN_GetWindowThreadProcessId)(void *)GetProcAddress(hU32, "GetWindowThreadProcessId");
    PFN_IsWindowVisible pIsVis = (PFN_IsWindowVisible)(void *)GetProcAddress(hU32, "IsWindowVisible");
    PFN_GetWindowTextW pGetText = (PFN_GetWindowTextW)(void *)GetProcAddress(hU32, "GetWindowTextW");
    PFN_GetWindow pGetWin = (PFN_GetWindow)(void *)GetProcAddress(hU32, "GetWindow");
    if (!pGetPid || !pIsVis || !pGetText || !pGetWin) return FALSE;

    if (!pIsVis(hwnd)) return TRUE;
    if (pGetWin(hwnd, 4 /* GW_OWNER */) != NULL) return TRUE;

    DWORD pid = 0;
    pGetPid(hwnd, &pid);
    if (pid == 0) return TRUE;

    if (ctx->count >= ctx->capacity) {
        size_t newCap = ctx->capacity == 0 ? 128 : ctx->capacity * 2;
        TaskWinItem *newItems = (TaskWinItem *)realloc(ctx->items, newCap * sizeof(TaskWinItem));
        if (!newItems) return TRUE;
        ctx->items = newItems;
        ctx->capacity = newCap;
    }

    TaskWinItem *item = &ctx->items[ctx->count++];
    item->pid = pid;
    item->hwnd = hwnd;
    item->isHung = (ctx->pIsHungAppWindow && ctx->pIsHungAppWindow(hwnd)) ? true : false;
    item->title[0] = L'\0';
    pGetText(hwnd, item->title, _countof(item->title));
    return TRUE;
}

static void CollectTaskServices(TaskSvcItem **outItems, size_t *outCount) {
    *outItems = NULL;
    *outCount = 0;

    HMODULE hAdv = LoadLibraryW(L"advapi32.dll");
    if (!hAdv) return;
    PFN_OpenSCManagerW pOpenSC = (PFN_OpenSCManagerW)(void *)GetProcAddress(hAdv, "OpenSCManagerW");
    PFN_EnumServicesStatusExW pEnumSC = (PFN_EnumServicesStatusExW)(void *)GetProcAddress(hAdv, "EnumServicesStatusExW");
    PFN_CloseServiceHandle pCloseSC = (PFN_CloseServiceHandle)(void *)GetProcAddress(hAdv, "CloseServiceHandle");
    if (!pOpenSC || !pEnumSC || !pCloseSC) {
        FreeLibrary(hAdv);
        return;
    }

    LPVOID hScm = pOpenSC(NULL, NULL, 0x0004 /* SC_MANAGER_ENUMERATE_SERVICE */);
    if (!hScm) {
        FreeLibrary(hAdv);
        return;
    }

    DWORD bytesNeeded = 0, servicesReturned = 0, resumeHandle = 0;
    pEnumSC(hScm, 0, 0x30 /* SERVICE_WIN32 */, 0x01 /* SERVICE_ACTIVE */,
            NULL, 0, &bytesNeeded, &servicesReturned, &resumeHandle, NULL);
    if (bytesNeeded > 0) {
        uint8_t *buf = NULL;
        DWORD bufSize = 0;
        BOOL ok = FALSE;
        for (int retry = 0; retry < 4; retry++) {
            bufSize = bytesNeeded + 4096;
            free(buf);
            buf = (uint8_t *)malloc(bufSize);
            if (!buf) break;
            resumeHandle = 0;
            servicesReturned = 0;
            ok = pEnumSC(hScm, 0, 0x30, 0x01, buf, bufSize, &bytesNeeded, &servicesReturned, &resumeHandle, NULL);
            if (ok || GetLastError() != ERROR_MORE_DATA) break;
        }
        if (ok && buf && servicesReturned > 0) {
            TaskSvcItem *arr = (TaskSvcItem *)calloc(servicesReturned, sizeof(TaskSvcItem));
            if (arr) {
                MinEnumServiceStatusProcessW *entries = (MinEnumServiceStatusProcessW *)buf;
                size_t cnt = 0;
                for (DWORD i = 0; i < servicesReturned; i++) {
                    if (entries[i].ServiceStatusProcess.dwProcessId != 0 && entries[i].lpServiceName) {
                        arr[cnt].pid = entries[i].ServiceStatusProcess.dwProcessId;
                        wcsncpy_s(arr[cnt].name, _countof(arr[cnt].name), entries[i].lpServiceName, _TRUNCATE);
                        cnt++;
                    }
                }
                *outItems = arr;
                *outCount = cnt;
            }
        }
        free(buf);
    }

    pCloseSC(hScm);
    FreeLibrary(hAdv);
}

static void QueryProcessModulesList(DWORD pid, const wchar_t *modPattern, wchar_t **outStr) {
    *outStr = NULL;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return;

    MODULEENTRY32W me;
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        CmdcStringBuilder sb;
        CmdcSbInit(&sb, 256);
        bool first = true;
        do {
            if (modPattern && *modPattern && !MatchWildcard(modPattern, me.szModule)) {
                continue;
            }
            if (!first) CmdcSbAppend(&sb, L", ");
            CmdcSbAppend(&sb, me.szModule);
            first = false;
        } while (Module32NextW(snap, &me));
        if (!first && sb.data && sb.data[0]) {
            *outStr = _wcsdup(sb.data);
        }
        CmdcSbFree(&sb);
    }
    CloseHandle(snap);
}

static void FreeTaskProcList(TaskProcEntry *procs, size_t count) {
    if (!procs) return;
    for (size_t i = 0; i < count; i++) {
        free(procs[i].services);
        free(procs[i].modules);
    }
    free(procs);
}

static bool CollectTaskProcesses(unsigned int needFlags, const wchar_t *modulePattern,
                                 TaskProcEntry **outProcs, size_t *outCount,
                                 TaskWinItem **outWindows, size_t *outWinCount) {
    *outProcs = NULL;
    *outCount = 0;
    if (outWindows) *outWindows = NULL;
    if (outWinCount) *outWinCount = 0;

    EnableDebugPrivilegeBestEffort();

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    size_t cap = 256;
    size_t count = 0;
    TaskProcEntry *procs = (TaskProcEntry *)calloc(cap, sizeof(TaskProcEntry));
    if (!procs) {
        CloseHandle(snap);
        return false;
    }

    /* Optional dynamic APIs */
    HMODULE hK32 = GetModuleHandleW(L"kernel32.dll");
    HMODULE hPsapi = NULL;
    PFN_GetProcessMemoryInfo pGetMemInfo = hK32 ? (PFN_GetProcessMemoryInfo)(void *)GetProcAddress(hK32, "K32GetProcessMemoryInfo") : NULL;
    if (!pGetMemInfo) {
        hPsapi = LoadLibraryW(L"psapi.dll");
        if (hPsapi) pGetMemInfo = (PFN_GetProcessMemoryInfo)(void *)GetProcAddress(hPsapi, "GetProcessMemoryInfo");
    }
    typedef BOOL (WINAPI *PFN_ProcessIdToSessionId)(DWORD, DWORD *);
    PFN_ProcessIdToSessionId pPidToSess = hK32 ? (PFN_ProcessIdToSessionId)(void *)GetProcAddress(hK32, "ProcessIdToSessionId") : NULL;

    typedef BOOL (WINAPI *PFN_WTSQuerySessionInformationW)(HANDLE, DWORD, int, LPWSTR *, DWORD *);
    typedef void (WINAPI *PFN_WTSFreeMemory)(PVOID);
    HMODULE hWts = LoadLibraryW(L"wtsapi32.dll");
    PFN_WTSQuerySessionInformationW pWtsQuery = hWts ? (PFN_WTSQuerySessionInformationW)(void *)GetProcAddress(hWts, "WTSQuerySessionInformationW") : NULL;
    PFN_WTSFreeMemory pWtsFree = hWts ? (PFN_WTSFreeMemory)(void *)GetProcAddress(hWts, "WTSFreeMemory") : NULL;

    HMODULE hAdv = NULL;
    typedef BOOL (WINAPI *PFN_OpenProcessToken)(HANDLE, DWORD, PHANDLE);
    typedef BOOL (WINAPI *PFN_GetTokenInformation)(HANDLE, TOKEN_INFORMATION_CLASS, LPVOID, DWORD, PDWORD);
    typedef BOOL (WINAPI *PFN_LookupAccountSidW)(LPCWSTR, PSID, LPWSTR, LPDWORD, LPWSTR, LPDWORD, PSID_NAME_USE);
    PFN_OpenProcessToken pOpenTok = NULL;
    PFN_GetTokenInformation pGetTokInfo = NULL;
    PFN_LookupAccountSidW pLookupSid = NULL;
    if (needFlags & TASK_NEED_USER) {
        hAdv = LoadLibraryW(L"advapi32.dll");
        if (hAdv) {
            pOpenTok = (PFN_OpenProcessToken)(void *)GetProcAddress(hAdv, "OpenProcessToken");
            pGetTokInfo = (PFN_GetTokenInformation)(void *)GetProcAddress(hAdv, "GetTokenInformation");
            pLookupSid = (PFN_LookupAccountSidW)(void *)GetProcAddress(hAdv, "LookupAccountSidW");
        }
    }

    TaskSvcItem *svcItems = NULL;
    size_t svcCount = 0;
    if (needFlags & TASK_NEED_SERVICES) {
        CollectTaskServices(&svcItems, &svcCount);
    }

    TaskWinEnumCtx winCtx = {0};
    HMODULE hU32 = NULL;
    if (needFlags & TASK_NEED_WINDOW) {
        hU32 = LoadLibraryW(L"user32.dll");
        if (hU32) {
            typedef BOOL (WINAPI *PFN_EnumWindows)(WNDENUMPROC, LPARAM);
            typedef BOOL (WINAPI *PFN_IsHungAppWindow)(HWND);
            PFN_EnumWindows pEnumWin = (PFN_EnumWindows)(void *)GetProcAddress(hU32, "EnumWindows");
            winCtx.pIsHungAppWindow = (PFN_IsHungAppWindow)(void *)GetProcAddress(hU32, "IsHungAppWindow");
            if (pEnumWin) {
                pEnumWin(TaskEnumWindowsProc, (LPARAM)&winCtx);
            }
        }
    }

    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (count >= cap) {
                size_t newCap = cap * 2;
                TaskProcEntry *newArr = (TaskProcEntry *)realloc(procs, newCap * sizeof(TaskProcEntry));
                if (!newArr) break;
                memset(newArr + cap, 0, (newCap - cap) * sizeof(TaskProcEntry));
                procs = newArr;
                cap = newCap;
            }
            TaskProcEntry *e = &procs[count++];
            memset(e, 0, sizeof(*e));
            e->pid = pe.th32ProcessID;
            e->ppid = pe.th32ParentProcessID;

            if (pe.th32ProcessID == 0) {
                wcscpy_s(e->imageName, _countof(e->imageName), L"System Idle Process");
            } else {
                wcsncpy_s(e->imageName, _countof(e->imageName), pe.szExeFile, _TRUNCATE);
            }

            DWORD sessId = 0;
            if (pPidToSess && pPidToSess(e->pid, &sessId)) {
                e->sessionId = sessId;
            } else {
                e->sessionId = 0;
            }

            bool gotSessName = false;
            if (pWtsQuery && pWtsFree) {
                LPWSTR wtsName = NULL;
                DWORD wtsBytes = 0;
                if (pWtsQuery(NULL, e->sessionId, 6 /* WTSWinStationName */, &wtsName, &wtsBytes) && wtsName) {
                    if (wtsName[0]) {
                        wcsncpy_s(e->sessionName, _countof(e->sessionName), wtsName, _TRUNCATE);
                        gotSessName = true;
                    }
                    pWtsFree(wtsName);
                }
            }
            if (!gotSessName) {
                wcscpy_s(e->sessionName, _countof(e->sessionName), e->sessionId == 0 ? L"Services" : L"Console");
            }

            wcscpy_s(e->status, _countof(e->status), L"Running");
            wcscpy_s(e->userName, _countof(e->userName), L"N/A");
            wcscpy_s(e->windowTitle, _countof(e->windowTitle), L"N/A");

            if (needFlags & (TASK_NEED_MEM | TASK_NEED_TIME | TASK_NEED_USER)) {
                HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, e->pid);
                if (!hProc) {
                    hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e->pid);
                }
                if (hProc) {
                    if ((needFlags & TASK_NEED_MEM) && pGetMemInfo) {
                        PROCESS_MEMORY_COUNTERS_LOCAL pmc;
                        memset(&pmc, 0, sizeof(pmc));
                        pmc.cb = sizeof(pmc);
                        if (pGetMemInfo(hProc, &pmc, sizeof(pmc))) {
                            e->memUsageKB = (unsigned long long)(pmc.WorkingSetSize / 1024);
                            e->memValid = true;
                        }
                    }
                    if (needFlags & TASK_NEED_TIME) {
                        FILETIME ftCreate, ftExit, ftKernel, ftUser;
                        if (GetProcessTimes(hProc, &ftCreate, &ftExit, &ftKernel, &ftUser)) {
                            ULARGE_INTEGER k, u;
                            k.LowPart = ftKernel.dwLowDateTime;
                            k.HighPart = ftKernel.dwHighDateTime;
                            u.LowPart = ftUser.dwLowDateTime;
                            u.HighPart = ftUser.dwHighDateTime;
                            e->cpuTimeSec = (k.QuadPart + u.QuadPart) / 10000000ULL;
                            e->cpuValid = true;
                        }
                    }
                    if ((needFlags & TASK_NEED_USER) && pOpenTok && pGetTokInfo && pLookupSid) {
                        HANDLE hTok = NULL;
                        if (pOpenTok(hProc, TOKEN_QUERY, &hTok)) {
                            BYTE tokBuf[512];
                            DWORD tokLen = 0;
                            if (pGetTokInfo(hTok, TokenUser, tokBuf, sizeof(tokBuf), &tokLen)) {
                                TOKEN_USER *tu = (TOKEN_USER *)tokBuf;
                                wchar_t acct[128] = {0}, dom[128] = {0};
                                DWORD acctLen = _countof(acct), domLen = _countof(dom);
                                SID_NAME_USE snu;
                                if (pLookupSid(NULL, tu->User.Sid, acct, &acctLen, dom, &domLen, &snu)) {
                                    if (dom[0]) {
                                        swprintf_s(e->userName, _countof(e->userName), L"%s\\%s", dom, acct);
                                    } else {
                                        wcsncpy_s(e->userName, _countof(e->userName), acct, _TRUNCATE);
                                    }
                                }
                            }
                            CloseHandle(hTok);
                        }
                    }
                    CloseHandle(hProc);
                }
            }

            if (needFlags & TASK_NEED_WINDOW) {
                bool anyHung = false;
                bool pickedTitle = false;
                for (size_t wi = 0; wi < winCtx.count; wi++) {
                    if (winCtx.items[wi].pid == e->pid) {
                        e->hasWindow = true;
                        if (winCtx.items[wi].isHung) anyHung = true;
                        if (!pickedTitle && winCtx.items[wi].title[0]) {
                            wcsncpy_s(e->windowTitle, _countof(e->windowTitle), winCtx.items[wi].title, _TRUNCATE);
                            pickedTitle = true;
                        }
                    }
                }
                if (anyHung) {
                    wcscpy_s(e->status, _countof(e->status), L"Not Responding");
                }
            }

            if ((needFlags & TASK_NEED_SERVICES) && svcItems) {
                CmdcStringBuilder sb;
                CmdcSbInit(&sb, 128);
                bool first = true;
                for (size_t si = 0; si < svcCount; si++) {
                    if (svcItems[si].pid == e->pid) {
                        if (!first) CmdcSbAppend(&sb, L", ");
                        CmdcSbAppend(&sb, svcItems[si].name);
                        first = false;
                    }
                }
                if (!first && sb.data && sb.data[0]) {
                    e->services = _wcsdup(sb.data);
                }
                CmdcSbFree(&sb);
            }

            if (needFlags & TASK_NEED_MODULES) {
                QueryProcessModulesList(e->pid, modulePattern, &e->modules);
            }
        } while (Process32NextW(snap, &pe));
    }

    CloseHandle(snap);
    free(svcItems);
    if (hPsapi) FreeLibrary(hPsapi);
    if (hWts) FreeLibrary(hWts);
    if (hAdv) FreeLibrary(hAdv);
    if (hU32) FreeLibrary(hU32);

    if (outWindows && outWinCount) {
        *outWindows = winCtx.items;
        *outWinCount = winCtx.count;
    } else {
        free(winCtx.items);
    }

    *outProcs = procs;
    *outCount = count;
    return true;
}

static void TaskFormatNumberWithCommas(unsigned long long val, wchar_t *out, size_t outSize) {
    wchar_t raw[64];
    swprintf_s(raw, _countof(raw), L"%llu", val);
    size_t len = wcslen(raw);
    size_t commas = (len > 0) ? (len - 1) / 3 : 0;
    size_t total = len + commas;
    if (total >= outSize) {
        wcsncpy_s(out, outSize, raw, _TRUNCATE);
        return;
    }
    out[total] = L'\0';
    size_t dst = total;
    size_t digits = 0;
    for (size_t i = len; i > 0; i--) {
        if (digits > 0 && (digits % 3) == 0) {
            out[--dst] = L',';
        }
        out[--dst] = raw[i - 1];
        digits++;
    }
}

static void FormatMemUsageK(unsigned long long kb, bool valid, wchar_t *out, size_t outSize) {
    if (!valid) {
        wcsncpy_s(out, outSize, L"N/A", _TRUNCATE);
        return;
    }
    wchar_t num[64];
    TaskFormatNumberWithCommas(kb, num, _countof(num));
    swprintf_s(out, outSize, L"%s K", num);
}

static void FormatCpuTime(unsigned long long sec, bool valid, wchar_t *out, size_t outSize) {
    if (!valid) {
        wcsncpy_s(out, outSize, L"0:00:00", _TRUNCATE);
        return;
    }
    unsigned long long h = sec / 3600ULL;
    unsigned long long m = (sec % 3600ULL) / 60ULL;
    unsigned long long s = sec % 60ULL;
    swprintf_s(out, outSize, L"%llu:%02llu:%02llu", h, m, s);
}

static void PrintCsvField(const wchar_t *val, bool trailingComma) {
    wprintf(L"\"");
    if (val) {
        for (const wchar_t *p = val; *p; p++) {
            if (*p == L'"') wprintf(L"\"\"");
            else putwchar(*p);
        }
    }
    wprintf(L"\"%s", trailingComma ? L"," : L"\n");
}

static void PrintWrappedTableList(const wchar_t *imageName, DWORD pid, const wchar_t *listStr) {
    const wchar_t *text = (listStr && *listStr) ? listStr : L"N/A";
    size_t len = wcslen(text);
    const size_t maxCol = 44;
    if (len <= maxCol) {
        wprintf(L"%-25.25s %8lu %-44s\n", imageName, pid, text);
        return;
    }
    size_t pos = 0;
    bool first = true;
    while (pos < len) {
        size_t chunk = len - pos;
        if (chunk > maxCol) {
            size_t split = maxCol;
            while (split > 0 && text[pos + split] != L',') split--;
            if (split > 0) chunk = split + 1;
            else chunk = maxCol;
        }
        wchar_t line[64];
        if (chunk >= _countof(line)) chunk = _countof(line) - 1;
        wcsncpy_s(line, _countof(line), text + pos, chunk);
        line[chunk] = L'\0';
        wchar_t *trimmed = TrimWhitespace(line);
        if (first) {
            wprintf(L"%-25.25s %8lu %s\n", imageName, pid, trimmed);
            first = false;
        } else {
            wprintf(L"%-25s %8s %s\n", L"", L"", trimmed);
        }
        pos += chunk;
        while (pos < len && (text[pos] == L' ' || text[pos] == L',')) pos++;
    }
}

static void PrintTasklistHelp(void) {
    wprintf(
        L"\nTASKLIST [/S system [/U username [/P [password]]]]\n"
        L"         [/M [module] | /SVC | /V] [/FI filter] [/FO format] [/NH]\n\n"
        L"Description:\n"
        L"    This tool displays a list of currently running processes on\n"
        L"    either a local or remote machine.\n\n"
        L"Parameter List:\n"
        L"   /S     system           Specifies the remote system to connect to.\n"
        L"   /U     [domain\\]user    Specifies the user context under which\n"
        L"                           the command should execute.\n"
        L"   /P     [password]       Specifies the password for the given\n"
        L"                           user context.\n"
        L"   /M     [module]         Lists all tasks currently using the given\n"
        L"                           exe/dll name. If the module name is not\n"
        L"                           specified all loaded modules are displayed.\n"
        L"   /SVC                    Displays services hosted in each process.\n"
        L"   /V                      Displays verbose task information.\n"
        L"   /FI    filter           Displays a set of tasks that match a\n"
        L"                           given criteria specified by the filter.\n"
        L"   /FO    format           Specifies the output format.\n"
        L"                           Valid values: \"TABLE\", \"LIST\", \"CSV\".\n"
        L"   /NH                     Specifies that the \"Column Header\" should\n"
        L"                           not be displayed in the output.\n"
        L"                           Valid only for \"TABLE\" and \"CSV\" formats.\n"
        L"   /?                      Displays this help message.\n\n"
        L"Filters:\n"
        L"    Filter Name     Valid Operators           Valid Value(s)\n"
        L"    -----------     ---------------           --------------------------\n"
        L"    STATUS          eq, ne                    RUNNING | SUSPENDED |\n"
        L"                                              NOT RESPONDING | UNKNOWN\n"
        L"    IMAGENAME       eq, ne                    Image name\n"
        L"    PID             eq, ne, gt, lt, ge, le    PID value\n"
        L"    SESSION         eq, ne, gt, lt, ge, le    Session number\n"
        L"    SESSIONNAME     eq, ne                    Session name\n"
        L"    CPUTIME         eq, ne, gt, lt, ge, le    CPU time (hh:mm:ss)\n"
        L"    MEMUSAGE        eq, ne, gt, lt, ge, le    Memory usage in KB\n"
        L"    USERNAME        eq, ne                    [domain\\]user\n"
        L"    SERVICES        eq, ne                    Service name\n"
        L"    WINDOWTITLE     eq, ne                    Window title\n"
        L"    MODULES         eq, ne                    DLL name\n\n"
        L"Examples:\n"
        L"    TASKLIST\n"
        L"    TASKLIST /M\n"
        L"    TASKLIST /V /FO CSV\n"
        L"    TASKLIST /SVC /FO LIST\n"
        L"    TASKLIST /M ntdll*\n"
        L"    TASKLIST /FI \"USERNAME ne NT AUTHORITY\\SYSTEM\" /FI \"STATUS eq running\"\n");
}

int Builtin_Tasklist(wchar_t *args) {
    typedef enum { TL_FMT_TABLE = 0, TL_FMT_LIST, TL_FMT_CSV } TasklistFmt;
    typedef enum { TL_MODE_DEFAULT = 0, TL_MODE_MOD, TL_MODE_SVC, TL_MODE_VERBOSE } TasklistMode;

    TasklistFmt fmt = TL_FMT_TABLE;
    TasklistMode mode = TL_MODE_DEFAULT;
    bool noHeader = false;
    bool hasModPattern = false;
    wchar_t modPattern[MAX_PATH] = {0};
    wchar_t remoteSys[256] = {0};
    TaskFilterSet filters;
    memset(&filters, 0, sizeof(filters));
    filters.needFlags = TASK_NEED_MEM;

    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    while (ReadPathToken(&cursor, token, _countof(token))) {
        if (wcscmp(token, L"/?") == 0 || _wcsicmp(token, L"-?") == 0) {
            PrintTasklistHelp();
            return 0;
        }
        if (_wcsicmp(token, L"/S") == 0) {
            if (!ReadPathToken(&cursor, remoteSys, _countof(remoteSys))) {
                wprintf(L"ERROR: Invalid syntax. Value expected for '/S'.\n");
                return 1;
            }
        } else if (_wcsicmp(token, L"/U") == 0) {
            wchar_t dummy[256];
            if (!ReadPathToken(&cursor, dummy, _countof(dummy))) {
                wprintf(L"ERROR: Invalid syntax. Value expected for '/U'.\n");
                return 1;
            }
        } else if (_wcsicmp(token, L"/P") == 0) {
            wchar_t *saved = cursor;
            wchar_t nextTok[256];
            if (ReadPathToken(&cursor, nextTok, _countof(nextTok))) {
                if (nextTok[0] == L'/') {
                    cursor = saved;
                }
            }
        } else if (_wcsicmp(token, L"/M") == 0) {
            if (mode != TL_MODE_DEFAULT) {
                wprintf(L"ERROR: Invalid syntax. /M, /SVC, /V cannot be used together.\n");
                return 1;
            }
            mode = TL_MODE_MOD;
            filters.needFlags |= TASK_NEED_MODULES;
            wchar_t *saved = cursor;
            wchar_t nextTok[MAX_PATH];
            if (ReadPathToken(&cursor, nextTok, _countof(nextTok))) {
                if (nextTok[0] == L'/') {
                    cursor = saved;
                } else {
                    wcsncpy_s(modPattern, _countof(modPattern), nextTok, _TRUNCATE);
                    hasModPattern = true;
                }
            }
        } else if (_wcsicmp(token, L"/SVC") == 0) {
            if (mode != TL_MODE_DEFAULT) {
                wprintf(L"ERROR: Invalid syntax. /M, /SVC, /V cannot be used together.\n");
                return 1;
            }
            mode = TL_MODE_SVC;
            filters.needFlags |= TASK_NEED_SERVICES;
        } else if (_wcsicmp(token, L"/V") == 0) {
            if (mode != TL_MODE_DEFAULT) {
                wprintf(L"ERROR: Invalid syntax. /M, /SVC, /V cannot be used together.\n");
                return 1;
            }
            mode = TL_MODE_VERBOSE;
            filters.needFlags |= (TASK_NEED_MEM | TASK_NEED_TIME | TASK_NEED_USER | TASK_NEED_WINDOW);
        } else if (_wcsicmp(token, L"/NH") == 0) {
            noHeader = true;
        } else if (_wcsicmp(token, L"/FO") == 0) {
            wchar_t fmtTok[64];
            if (!ReadPathToken(&cursor, fmtTok, _countof(fmtTok))) {
                wprintf(L"ERROR: Invalid syntax. Value expected for '/FO'.\n");
                return 1;
            }
            if (_wcsicmp(fmtTok, L"TABLE") == 0) fmt = TL_FMT_TABLE;
            else if (_wcsicmp(fmtTok, L"LIST") == 0) fmt = TL_FMT_LIST;
            else if (_wcsicmp(fmtTok, L"CSV") == 0) fmt = TL_FMT_CSV;
            else {
                wprintf(L"ERROR: Invalid value for /FO. Valid values are \"TABLE\", \"LIST\", \"CSV\".\n");
                return 1;
            }
        } else if (_wcsicmp(token, L"/FI") == 0) {
            wchar_t fiTok[512];
            if (!ReadPathToken(&cursor, fiTok, _countof(fiTok))) {
                wprintf(L"ERROR: Invalid syntax. Value expected for '/FI'.\n");
                return 1;
            }
            wchar_t errBuf[256] = {0};
            if (!ParseTaskFilter(fiTok, &filters, errBuf, _countof(errBuf))) {
                wprintf(L"%s\n", errBuf);
                return 1;
            }
        } else {
            wprintf(L"ERROR: Invalid argument/option - '%s'.\nType \"TASKLIST /?\" for usage.\n", token);
            return 1;
        }
    }

    if (noHeader && fmt == TL_FMT_LIST) {
        wprintf(L"ERROR: The /NH switch cannot be used with the LIST format.\n");
        return 1;
    }

    if (remoteSys[0] && !IsLocalSystemName(remoteSys)) {
        wprintf(L"ERROR: Remote system queries (/S %s) are not supported.\n", remoteSys);
        return 1;
    }

    TaskProcEntry *procs = NULL;
    size_t procCount = 0;
    if (!CollectTaskProcesses(filters.needFlags, hasModPattern ? modPattern : NULL, &procs, &procCount, NULL, NULL)) {
        wprintf(L"ERROR: Unable to enumerate running processes.\n");
        return 1;
    }

    size_t matchCount = 0;
    for (size_t i = 0; i < procCount; i++) {
        if (!TaskMatchesFilters(&procs[i], &filters)) continue;
        if (mode == TL_MODE_MOD && hasModPattern && (!procs[i].modules || !procs[i].modules[0])) {
            continue;
        }
        matchCount++;
    }

    if (matchCount == 0) {
        wprintf(L"INFO: No tasks are running which match the specified criteria.\n");
        FreeTaskProcList(procs, procCount);
        return 0;
    }

    if (fmt == TL_FMT_TABLE) {
        if (!noHeader) {
            wprintf(L"\n");
            if (mode == TL_MODE_DEFAULT) {
                wprintf(L"%-25s %8s %-16s %11s %12s\n", L"Image Name", L"PID", L"Session Name", L"Session#", L"Mem Usage");
                wprintf(L"========================= ======== ================ =========== ============\n");
            } else if (mode == TL_MODE_SVC) {
                wprintf(L"%-25s %8s %-44s\n", L"Image Name", L"PID", L"Services");
                wprintf(L"========================= ======== ============================================\n");
            } else if (mode == TL_MODE_MOD) {
                wprintf(L"%-25s %8s %-44s\n", L"Image Name", L"PID", L"Modules");
                wprintf(L"========================= ======== ============================================\n");
            } else {
                wprintf(L"%-25s %8s %-16s %11s %12s %-15s %-30s %12s %s\n",
                        L"Image Name", L"PID", L"Session Name", L"Session#", L"Mem Usage",
                        L"Status", L"User Name", L"CPU Time", L"Window Title");
                wprintf(L"========================= ======== ================ =========== ============ =============== ============================== ============ ========================================\n");
            }
        }
    } else if (fmt == TL_FMT_CSV && !noHeader) {
        if (mode == TL_MODE_DEFAULT) {
            wprintf(L"\"Image Name\",\"PID\",\"Session Name\",\"Session#\",\"Mem Usage\"\n");
        } else if (mode == TL_MODE_SVC) {
            wprintf(L"\"Image Name\",\"PID\",\"Services\"\n");
        } else if (mode == TL_MODE_MOD) {
            wprintf(L"\"Image Name\",\"PID\",\"Modules\"\n");
        } else {
            wprintf(L"\"Image Name\",\"PID\",\"Session Name\",\"Session#\",\"Mem Usage\",\"Status\",\"User Name\",\"CPU Time\",\"Window Title\"\n");
        }
    }

    for (size_t i = 0; i < procCount; i++) {
        const TaskProcEntry *p = &procs[i];
        if (!TaskMatchesFilters(p, &filters)) continue;
        if (mode == TL_MODE_MOD && hasModPattern && (!p->modules || !p->modules[0])) {
            continue;
        }

        wchar_t memStr[64], cpuStr[32], pidStr[32], sessStr[32];
        FormatMemUsageK(p->memUsageKB, p->memValid, memStr, _countof(memStr));
        FormatCpuTime(p->cpuTimeSec, p->cpuValid, cpuStr, _countof(cpuStr));
        swprintf_s(pidStr, _countof(pidStr), L"%lu", p->pid);
        swprintf_s(sessStr, _countof(sessStr), L"%lu", p->sessionId);

        if (fmt == TL_FMT_TABLE) {
            if (mode == TL_MODE_DEFAULT) {
                wprintf(L"%-25.25s %8lu %-16.16s %11lu %12s\n",
                        p->imageName, p->pid, p->sessionName, p->sessionId, memStr);
            } else if (mode == TL_MODE_SVC) {
                PrintWrappedTableList(p->imageName, p->pid, p->services);
            } else if (mode == TL_MODE_MOD) {
                PrintWrappedTableList(p->imageName, p->pid, p->modules);
            } else {
                wprintf(L"%-25.25s %8lu %-16.16s %11lu %12s %-15.15s %-30.30s %12s %s\n",
                        p->imageName, p->pid, p->sessionName, p->sessionId, memStr,
                        p->status, p->userName, cpuStr, p->windowTitle);
            }
        } else if (fmt == TL_FMT_CSV) {
            PrintCsvField(p->imageName, true);
            PrintCsvField(pidStr, true);
            if (mode == TL_MODE_SVC) {
                PrintCsvField(p->services ? p->services : L"N/A", false);
            } else if (mode == TL_MODE_MOD) {
                PrintCsvField(p->modules ? p->modules : L"N/A", false);
            } else if (mode == TL_MODE_DEFAULT) {
                PrintCsvField(p->sessionName, true);
                PrintCsvField(sessStr, true);
                PrintCsvField(memStr, false);
            } else {
                PrintCsvField(p->sessionName, true);
                PrintCsvField(sessStr, true);
                PrintCsvField(memStr, true);
                PrintCsvField(p->status, true);
                PrintCsvField(p->userName, true);
                PrintCsvField(cpuStr, true);
                PrintCsvField(p->windowTitle, false);
            }
        } else {
            wprintf(L"\n");
            wprintf(L"Image Name:   %s\n", p->imageName);
            wprintf(L"PID:          %lu\n", p->pid);
            if (mode == TL_MODE_SVC) {
                wprintf(L"Services:     %s\n", p->services ? p->services : L"N/A");
            } else if (mode == TL_MODE_MOD) {
                wprintf(L"Modules:      %s\n", p->modules ? p->modules : L"N/A");
            } else {
                wprintf(L"Session Name: %s\n", p->sessionName);
                wprintf(L"Session#:     %lu\n", p->sessionId);
                wprintf(L"Mem Usage:    %s\n", memStr);
                if (mode == TL_MODE_VERBOSE) {
                    wprintf(L"Status:       %s\n", p->status);
                    wprintf(L"User Name:    %s\n", p->userName);
                    wprintf(L"CPU Time:     %s\n", cpuStr);
                    wprintf(L"Window Title: %s\n", p->windowTitle);
                }
            }
        }
    }

    FreeTaskProcList(procs, procCount);
    return 0;
}

static void PrintTaskkillHelp(void) {
    wprintf(
        L"\nTASKKILL [/S system [/U username [/P [password]]]]\n"
        L"         { [/FI filter] [/PID processid | /IM imagename] } [/T] [/F]\n\n"
        L"Description:\n"
        L"    This tool is used to terminate tasks by process id (PID) or image name.\n\n"
        L"Parameter List:\n"
        L"    /S    system           Specifies the remote system to connect to.\n"
        L"    /U    [domain\\]user    Specifies the user context under which\n"
        L"                           the command should execute.\n"
        L"    /P    [password]       Specifies the password for the given\n"
        L"                           user context.\n"
        L"    /FI   filter           Applies a filter to select a set of tasks.\n"
        L"                           Allows \"*\" to be used. ex. imagename eq acme*\n"
        L"    /PID  processid        Specifies the PID of the process to be terminated.\n"
        L"    /IM   imagename        Specifies the image name of the process\n"
        L"                           to be terminated. Wildcard '*' can be used\n"
        L"                           to specify all tasks or image names.\n"
        L"    /T                     Terminates the specified process and any\n"
        L"                           child processes which were started by it.\n"
        L"    /F                     Specifies to forcefully terminate the process(es).\n"
        L"    /?                     Displays this help message.\n\n"
        L"NOTE:\n"
        L"    1) Wildcard '*' for /IM switch is accepted only when a filter is applied.\n\n"
        L"Examples:\n"
        L"    TASKKILL /IM notepad.exe\n"
        L"    TASKKILL /PID 1230 /PID 1241 /PID 1253 /T\n"
        L"    TASKKILL /F /IM cmd.exe /T\n"
        L"    TASKKILL /F /FI \"PID ge 1000\" /FI \"WINDOWTITLE ne untitle*\"\n");
}

static bool TerminateSingleTask(TaskProcEntry *proc, bool force, bool byIm, DWORD parentPid,
                                const TaskWinItem *windows, size_t winCount,
                                BOOL (WINAPI *pPostMessageW)(HWND, UINT, WPARAM, LPARAM)) {
    if (force) {
        HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, proc->pid);
        if (!hProc) {
            wprintf(L"ERROR: The process \"%s\" with PID %lu could not be terminated.\n",
                    proc->imageName, proc->pid);
            wprintf(L"Reason: Access is denied or process cannot be opened (Error %lu).\n", GetLastError());
            return false;
        }
        BOOL ok = TerminateProcess(hProc, 1);
        DWORD err = ok ? 0 : GetLastError();
        CloseHandle(hProc);
        if (!ok) {
            wprintf(L"ERROR: The process \"%s\" with PID %lu could not be terminated.\n",
                    proc->imageName, proc->pid);
            wprintf(L"Reason: Win32 error %lu.\n", err);
            return false;
        }
        if (parentPid != 0) {
            wprintf(L"SUCCESS: The process with PID %lu (child of PID %lu) has been terminated.\n",
                    proc->pid, parentPid);
        } else if (byIm) {
            wprintf(L"SUCCESS: The process \"%s\" with PID %lu has been terminated.\n",
                    proc->imageName, proc->pid);
        } else {
            wprintf(L"SUCCESS: The process with PID %lu has been terminated.\n", proc->pid);
        }
        return true;
    }

    /* Graceful termination: post WM_CLOSE to top-level windows belonging to this PID */
    size_t sent = 0;
    if (pPostMessageW && windows) {
        for (size_t i = 0; i < winCount; i++) {
            if (windows[i].pid == proc->pid) {
                if (pPostMessageW(windows[i].hwnd, 0x0010 /* WM_CLOSE */, 0, 0)) {
                    sent++;
                }
            }
        }
    }
    if (sent == 0) {
        wprintf(L"ERROR: The process \"%s\" with PID %lu could not be terminated.\n",
                proc->imageName, proc->pid);
        wprintf(L"Reason: This process can only be terminated forcefully (with /F option).\n");
        return false;
    }
    if (parentPid != 0) {
        wprintf(L"SUCCESS: Sent termination signal to process with PID %lu (child of PID %lu).\n",
                proc->pid, parentPid);
    } else if (byIm) {
        wprintf(L"SUCCESS: Sent termination signal to the process \"%s\" with PID %lu.\n",
                proc->imageName, proc->pid);
    } else {
        wprintf(L"SUCCESS: Sent termination signal to the process with PID %lu.\n", proc->pid);
    }
    return true;
}

static bool TerminateTaskTree(TaskProcEntry *procs, size_t procCount, size_t idx, DWORD parentPid,
                              bool tree, bool force, bool byIm,
                              const TaskWinItem *windows, size_t winCount,
                              BOOL (WINAPI *pPostMessageW)(HWND, UINT, WPARAM, LPARAM)) {
    if (procs[idx].treeVisited) return true;
    procs[idx].treeVisited = true;
    bool allOk = true;

    if (tree) {
        for (size_t i = 0; i < procCount; i++) {
            if (!procs[i].treeVisited && procs[i].ppid == procs[idx].pid && procs[i].pid != 0) {
                if (!TerminateTaskTree(procs, procCount, i, procs[idx].pid, tree, force, byIm,
                                       windows, winCount, pPostMessageW)) {
                    allOk = false;
                }
            }
        }
    }

    if (!TerminateSingleTask(&procs[idx], force, byIm, parentPid, windows, winCount, pPostMessageW)) {
        allOk = false;
    }
    return allOk;
}

int Builtin_Taskkill(wchar_t *args) {
    bool force = false;
    bool tree = false;
    wchar_t remoteSys[256] = {0};
    TaskFilterSet filters;
    memset(&filters, 0, sizeof(filters));

    DWORD pids[64];
    size_t pidCount = 0;
    wchar_t images[64][MAX_PATH];
    size_t imageCount = 0;

    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    while (ReadPathToken(&cursor, token, _countof(token))) {
        if (wcscmp(token, L"/?") == 0 || _wcsicmp(token, L"-?") == 0) {
            PrintTaskkillHelp();
            return 0;
        }
        if (_wcsicmp(token, L"/F") == 0) {
            force = true;
        } else if (_wcsicmp(token, L"/T") == 0) {
            tree = true;
        } else if (_wcsicmp(token, L"/S") == 0) {
            if (!ReadPathToken(&cursor, remoteSys, _countof(remoteSys))) {
                wprintf(L"ERROR: Invalid syntax. Value expected for '/S'.\n");
                return 1;
            }
        } else if (_wcsicmp(token, L"/U") == 0) {
            wchar_t dummy[256];
            if (!ReadPathToken(&cursor, dummy, _countof(dummy))) {
                wprintf(L"ERROR: Invalid syntax. Value expected for '/U'.\n");
                return 1;
            }
        } else if (_wcsicmp(token, L"/P") == 0) {
            wchar_t *saved = cursor;
            wchar_t nextTok[256];
            if (ReadPathToken(&cursor, nextTok, _countof(nextTok))) {
                if (nextTok[0] == L'/') cursor = saved;
            }
        } else if (_wcsicmp(token, L"/PID") == 0) {
            wchar_t pidTok[64];
            if (!ReadPathToken(&cursor, pidTok, _countof(pidTok))) {
                wprintf(L"ERROR: Invalid syntax. Value expected for '/PID'.\n");
                return 1;
            }
            unsigned long long pidVal = 0;
            if (!ParseUnsignedCount(pidTok, &pidVal) || pidVal > 0xFFFFFFFFULL) {
                wprintf(L"ERROR: Invalid argument/option - '%s'.\n", pidTok);
                return 1;
            }
            if (pidCount < _countof(pids)) {
                pids[pidCount++] = (DWORD)pidVal;
            }
        } else if (_wcsicmp(token, L"/IM") == 0) {
            wchar_t imTok[MAX_PATH];
            if (!ReadPathToken(&cursor, imTok, _countof(imTok))) {
                wprintf(L"ERROR: Invalid syntax. Value expected for '/IM'.\n");
                return 1;
            }
            if (imageCount < _countof(images)) {
                wcsncpy_s(images[imageCount++], MAX_PATH, imTok, _TRUNCATE);
            }
        } else if (_wcsicmp(token, L"/FI") == 0) {
            wchar_t fiTok[512];
            if (!ReadPathToken(&cursor, fiTok, _countof(fiTok))) {
                wprintf(L"ERROR: Invalid syntax. Value expected for '/FI'.\n");
                return 1;
            }
            wchar_t errBuf[256] = {0};
            if (!ParseTaskFilter(fiTok, &filters, errBuf, _countof(errBuf))) {
                wprintf(L"%s\n", errBuf);
                return 1;
            }
        } else {
            wprintf(L"ERROR: Invalid argument/option - '%s'.\nType \"TASKKILL /?\" for usage.\n", token);
            return 1;
        }
    }

    if (pidCount > 0 && imageCount > 0) {
        wprintf(L"ERROR: Invalid syntax. '/PID' and '/IM' options cannot be used together.\n");
        return 1;
    }

    if (pidCount == 0 && imageCount == 0 && filters.count == 0) {
        wprintf(L"ERROR: Invalid syntax. Neither /PID nor /IM was specified.\nType \"TASKKILL /?\" for usage.\n");
        return 1;
    }

    for (size_t i = 0; i < imageCount; i++) {
        if (wcscmp(images[i], L"*") == 0 && filters.count == 0) {
            wprintf(L"ERROR: Invalid syntax. Wildcard '*' for /IM switch is accepted only when a filter is applied.\n");
            return 1;
        }
    }

    if (remoteSys[0] && !IsLocalSystemName(remoteSys)) {
        wprintf(L"ERROR: Remote system termination (/S %s) is not supported.\n", remoteSys);
        return 1;
    }

    unsigned int needFlags = filters.needFlags;
    if (!force) needFlags |= TASK_NEED_WINDOW;

    TaskProcEntry *procs = NULL;
    size_t procCount = 0;
    TaskWinItem *windows = NULL;
    size_t winCount = 0;
    if (!CollectTaskProcesses(needFlags, NULL, &procs, &procCount, &windows, &winCount)) {
        wprintf(L"ERROR: Unable to enumerate running processes.\n");
        return 1;
    }

    HMODULE hU32 = NULL;
    typedef BOOL (WINAPI *PFN_PostMessageW)(HWND, UINT, WPARAM, LPARAM);
    PFN_PostMessageW pPostMessageW = NULL;
    if (!force) {
        hU32 = LoadLibraryW(L"user32.dll");
        if (hU32) pPostMessageW = (PFN_PostMessageW)(void *)GetProcAddress(hU32, "PostMessageW");
    }

    DWORD selfPid = GetCurrentProcessId();
    bool anyFailed = false;
    size_t totalMatched = 0;

    if (pidCount > 0) {
        for (size_t k = 0; k < pidCount; k++) {
            bool found = false;
            for (size_t i = 0; i < procCount; i++) {
                if (procs[i].pid == pids[k] && TaskMatchesFilters(&procs[i], &filters)) {
                    found = true;
                    totalMatched++;
                    if (!TerminateTaskTree(procs, procCount, i, 0, tree, force, false,
                                           windows, winCount, pPostMessageW)) {
                        anyFailed = true;
                    }
                    break;
                }
            }
            if (!found) {
                wprintf(L"ERROR: The process \"%lu\" not found.\n", pids[k]);
                anyFailed = true;
            }
        }
    } else if (imageCount > 0) {
        for (size_t k = 0; k < imageCount; k++) {
            bool found = false;
            for (size_t i = 0; i < procCount; i++) {
                if (procs[i].pid == selfPid && wcscmp(images[k], L"*") == 0) continue;
                if (MatchWildcard(images[k], procs[i].imageName) && TaskMatchesFilters(&procs[i], &filters)) {
                    found = true;
                    totalMatched++;
                    if (!TerminateTaskTree(procs, procCount, i, 0, tree, force, true,
                                           windows, winCount, pPostMessageW)) {
                        anyFailed = true;
                    }
                }
            }
            if (!found) {
                wprintf(L"ERROR: The process \"%s\" not found.\n", images[k]);
                anyFailed = true;
            }
        }
    } else {
        for (size_t i = 0; i < procCount; i++) {
            if (procs[i].pid == selfPid) continue;
            if (TaskMatchesFilters(&procs[i], &filters)) {
                totalMatched++;
                if (!TerminateTaskTree(procs, procCount, i, 0, tree, force, true,
                                       windows, winCount, pPostMessageW)) {
                    anyFailed = true;
                }
            }
        }
        if (totalMatched == 0) {
            wprintf(L"INFO: No tasks running with the specified criteria.\n");
        }
    }

    if (hU32) FreeLibrary(hU32);
    free(windows);
    FreeTaskProcList(procs, procCount);
    return anyFailed ? 1 : 0;
}

