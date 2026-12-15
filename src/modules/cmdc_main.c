/*
 * CommandCore (cmdc)
 * Module: cmdc_main.c - Process Entry Point, Console Hooks & REPL Loop
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_core.h"
#include "cmdc_core_utils.h"
#include "cmdc_dispatcher.h"
#include "cmdc_script_engine.h"
#include "cmdc_cedit.h"
#include "cmdc_ansi_fallback.h"
#include "cmdc_selftest.h"
#include "cmdc_worker.h"

/* Safe console signal trap */
BOOL WINAPI ConsoleCtrlHandler(DWORD ctrlType) {
    switch (ctrlType) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT: {
            g_Interrupted = TRUE;
            HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
            DWORD written = 0;
            if (hOut && hOut != INVALID_HANDLE_VALUE) {
                WriteConsoleW(hOut, L"\n^C\n", 4, &written, NULL);
            }
            return TRUE;
        }
        default:
            return FALSE;
    }
}

/* ========================================================================= */
/* ENTRY POINT                                                               */
/* ========================================================================= */

static void EnsureAndRunProfile(void) {
    wchar_t userProfile[MAX_PATH_LEN];
    if (!GetEnvironmentVariableW(L"USERPROFILE", userProfile, _countof(userProfile))) {
        return;
    }

    wchar_t rcPath[MAX_PATH_LEN];
    swprintf_s(rcPath, _countof(rcPath), L"%s\\.cmdcrc", userProfile);

    wchar_t altRcPath[MAX_PATH_LEN];
    swprintf_s(altRcPath, _countof(altRcPath), L"%s\\.cmdrc", userProfile);

    const wchar_t *targetRc = NULL;
    if (GetFileAttributesW(rcPath) != INVALID_FILE_ATTRIBUTES) {
        targetRc = rcPath;
    } else if (GetFileAttributesW(altRcPath) != INVALID_FILE_ATTRIBUTES) {
        targetRc = altRcPath;
    } else {
        /* Create default .cmdcrc upon first launch in user home directory */
        FILE *f = NULL;
        if (_wfopen_s(&f, rcPath, L"w") == 0 && f) {
            fputs("@echo off\n"
                  ":: CommandCore (cmdc) User Configuration & Startup Script\n"
                  ":: Located at: %USERPROFILE%\\.cmdcrc\n"
                  ":: Executed automatically at startup. Use 'cmdc /d' to bypass.\n\n"
                  ":: Ergonomic aliases\n"
                  "alias ll=dir /w\n"
                  "alias la=dir /a\n"
                  "alias c=cls\n"
                  "alias gs=git status\n\n"
                  ":: Environment defaults\n"
                  "set EDITOR=cedit\n"
                  "prompt $P$G\n", f);
            fclose(f);
            targetRc = rcPath;
        }
    }

    if (targetRc) {
        ExecuteScript(targetRc, L"", false);
    }
}

/* Appends src to the string in dst. Returns false instead of overflowing cap. */
static bool AppendBounded(wchar_t *dst, size_t cap, const wchar_t *src) {
    size_t used = wcslen(dst);
    size_t add = wcslen(src);
    if (used + add >= cap) return false;
    wcscpy_s(dst + used, cap - used, src);
    return true;
}

static bool AppendCommandLineArgument(wchar_t *dst, size_t cap,
                                      const wchar_t *argument) {
    if (!argument) return false;
    bool quote = wcspbrk(argument, L" \t\"") != NULL ||
                 argument[0] == L'\0';
    if (!quote) return AppendBounded(dst, cap, argument);
    if (!AppendBounded(dst, cap, L"\"")) return false;

    const wchar_t *cursor = argument;
    while (*cursor) {
        size_t slashes = 0;
        while (cursor[slashes] == L'\\') slashes++;
        if (cursor[slashes] == L'\"') {
            for (size_t i = 0; i < slashes * 2 + 1; i++) {
                if (!AppendBounded(dst, cap, L"\\")) return false;
            }
            if (!AppendBounded(dst, cap, L"\"")) return false;
            cursor += slashes + 1;
        } else if (cursor[slashes] == L'\0') {
            for (size_t i = 0; i < slashes * 2; i++) {
                if (!AppendBounded(dst, cap, L"\\")) return false;
            }
            cursor += slashes;
        } else {
            for (size_t i = 0; i < slashes; i++) {
                if (!AppendBounded(dst, cap, L"\\")) return false;
            }
            wchar_t character[2] = {cursor[slashes], L'\0'};
            if (!AppendBounded(dst, cap, character)) return false;
            cursor += slashes + 1;
        }
    }
    return AppendBounded(dst, cap, L"\"");
}

static int CommandLineTooLong(void) {
    wprintf(L"cmdc: command line too long (limit is %d characters)\n", MAX_CMD_LEN - 1);
    return 1;
}

static const wchar_t *ExtractCommandAfterSwitch(const wchar_t *cmdLine);

static bool CollectSwitchCommand(wchar_t *out, size_t cap, int argc, wchar_t **argv, int *argIdx) {
    const wchar_t *raw = ExtractCommandAfterSwitch(GetCommandLineW());
    if (raw && *raw) return AppendBounded(out, cap, raw);
    if (*argIdx < argc && argc - *argIdx == 1) return AppendBounded(out, cap, argv[*argIdx]);
    for (; *argIdx < argc; (*argIdx)++) {
        if (out[0] && !AppendBounded(out, cap, L" ")) return false;
        if (!AppendBounded(out, cap, argv[*argIdx])) return false;
    }
    return true;
}

static const wchar_t *ExtractCommandAfterSwitch(const wchar_t *cmdLine) {
    if (!cmdLine) return NULL;
    const wchar_t *p = cmdLine;
    bool inQuote = false;
    while (*p) {
        if (*p == L'"') {
            inQuote = !inQuote;
            p++;
            continue;
        }
        if (!inQuote && (*p == L'/' || *p == L'-')) {
            wchar_t sw = towlower(*(p + 1));
            if ((sw == L'c' || sw == L'k') && (iswspace(*(p + 2)) || *(p + 2) == L'\0')) {
                p += 2;
                while (*p && iswspace(*p)) p++;
                return p;
            }
        }
        p++;
    }
    return NULL;
}

static int RegisterShellContextMenu(bool unregister) {
    const wchar_t *keys[] = {
        L"Software\\Classes\\Directory\\Background\\shell\\CommandCore",
        L"Software\\Classes\\Directory\\shell\\CommandCore",
        L"Software\\Classes\\Drive\\shell\\CommandCore"
    };

    if (unregister) {
        for (int i = 0; i < 3; i++) {
            RegDeleteTreeW(HKEY_CURRENT_USER, keys[i]);
        }
        wprintf(L"[CommandCore] Successfully unregistered Windows Explorer context menu.\n");
        return 0;
    }

    wchar_t exePath[MAX_PATH_LEN] = {0};
    GetModuleFileNameW(NULL, exePath, MAX_PATH_LEN);

    wchar_t cmdStr[MAX_PATH_LEN + 16];
    swprintf_s(cmdStr, _countof(cmdStr), L"\"%s\"", exePath);

    for (int i = 0; i < 3; i++) {
        HKEY hKey = NULL;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, keys[i], 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) == ERROR_SUCCESS) {
            const wchar_t *title = L"Open CommandCore Here";
            RegSetValueExW(hKey, NULL, 0, REG_SZ, (const BYTE *)title, (DWORD)((wcslen(title) + 1) * sizeof(wchar_t)));
            RegSetValueExW(hKey, L"Icon", 0, REG_SZ, (const BYTE *)exePath, (DWORD)((wcslen(exePath) + 1) * sizeof(wchar_t)));
            
            HKEY hCmd = NULL;
            if (RegCreateKeyExW(hKey, L"command", 0, NULL, 0, KEY_WRITE, NULL, &hCmd, NULL) == ERROR_SUCCESS) {
                RegSetValueExW(hCmd, NULL, 0, REG_SZ, (const BYTE *)cmdStr, (DWORD)((wcslen(cmdStr) + 1) * sizeof(wchar_t)));
                RegCloseKey(hCmd);
            }
            RegCloseKey(hKey);
        }
    }
    wprintf(L"[CommandCore] Successfully registered Windows Explorer context menu ('Open CommandCore Here').\n");
    return 0;
}

static int RegisterWindowsTerminalProfile(void) {
    wchar_t exePath[MAX_PATH_LEN] = {0};
    GetModuleFileNameW(NULL, exePath, MAX_PATH_LEN);

    wchar_t localAppData[MAX_PATH_LEN] = {0};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, _countof(localAppData))) {
        wprintf(L"[CommandCore] Unable to query LOCALAPPDATA environment variable.\n");
        return 1;
    }

    wchar_t wtSearch[MAX_PATH_LEN];
    swprintf_s(wtSearch, _countof(wtSearch), L"%s\\Packages\\Microsoft.WindowsTerminal_*", localAppData);

    WIN32_FIND_DATAW wfd;
    HANDLE hFind = FindFirstFileW(wtSearch, &wfd);
    wchar_t settingsPath[MAX_PATH_LEN] = {0};

    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (wfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                wchar_t candidate[MAX_PATH_LEN];
                swprintf_s(candidate, _countof(candidate), L"%s\\Packages\\%s\\LocalState\\settings.json", localAppData, wfd.cFileName);
                if (GetFileAttributesW(candidate) != INVALID_FILE_ATTRIBUTES) {
                    wcscpy_s(settingsPath, _countof(settingsPath), candidate);
                    break;
                }
            }
        } while (FindNextFileW(hFind, &wfd));
        FindClose(hFind);
    }

    if (!settingsPath[0]) {
        wchar_t candidate[MAX_PATH_LEN];
        swprintf_s(candidate, _countof(candidate), L"%s\\Microsoft\\Windows Terminal\\settings.json", localAppData);
        if (GetFileAttributesW(candidate) != INVALID_FILE_ATTRIBUTES) {
            wcscpy_s(settingsPath, _countof(settingsPath), candidate);
        }
    }

    wprintf(L"[CommandCore] Windows Terminal Profile Registration:\n");
    wprintf(L"  Executable   : %s\n", exePath);
    wprintf(L"  Profile Name : CommandCore\n");
    if (settingsPath[0]) {
        wprintf(L"  Settings File: %s\n", settingsPath);
    } else {
        wprintf(L"  Settings File: (Default Windows Terminal location not found)\n");
    }
    wprintf(L"\nTo enable CommandCore in Windows Terminal, add this profile to your 'profiles.list':\n\n");

    wchar_t jsonExePath[MAX_PATH_LEN * 2];
    size_t j = 0;
    for (size_t i = 0; exePath[i] && j + 2 < _countof(jsonExePath); i++) {
        if (exePath[i] == L'\\') {
            jsonExePath[j++] = L'\\';
            jsonExePath[j++] = L'\\';
        } else {
            jsonExePath[j++] = exePath[i];
        }
    }
    jsonExePath[j] = L'\0';

    wprintf(L"    {\n");
    wprintf(L"      \"guid\": \"{a12c8b09-7832-4742-b7e5-1a2d3e4f5060}\",\n");
    wprintf(L"      \"name\": \"CommandCore\",\n");
    wprintf(L"      \"commandline\": \"%s\",\n", jsonExePath);
    wprintf(L"      \"icon\": \"%s\",\n", jsonExePath);
    wprintf(L"      \"startingDirectory\": \"%%USERPROFILE%%\"\n");
    wprintf(L"    }\n\n");
    return 0;
}

static void CmdcInvalidParameterHandler(const wchar_t *expression,
                                        const wchar_t *function,
                                        const wchar_t *file,
                                        unsigned int line,
                                        uintptr_t pReserved) {
    (void)expression;
    (void)function;
    (void)file;
    (void)line;
    (void)pReserved;
    /* Prevent process termination; set thread-local errno so CRT functions fail gracefully */
    errno = EINVAL;
}

static void CmdcPureCallHandler(void) {
    /* Pure virtual call handler fallback */
}

#ifndef CMDC_NO_MAIN
int wmain(int argc, wchar_t *argv[]) {
    if (argc == 2 && wcscmp(argv[1], L"--internal-worker") == 0) {
        setlocale(LC_ALL, ".UTF-8");
        setvbuf(stdin, NULL, _IONBF, 0);
        setvbuf(stdout, NULL, _IONBF, 0);
        setvbuf(stderr, NULL, _IONBF, 0);
        return CmdcWorkerMain();
    }

    /* Register resilient CRT error handlers to prevent DoS aborts on malformed input */
    _set_invalid_parameter_handler(CmdcInvalidParameterHandler);
    _set_purecall_handler(CmdcPureCallHandler);

    /* Security hardening: restrict DLL search order to System32 and enable permanent safe search path */
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT);

    /* Initialize UTF-8 locale and console output/input */
    setlocale(LC_ALL, ".UTF-8");
    SetConsoleOutputCP(65001);
    SetConsoleCP(65001);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    /* Initialize ANSI VT color detection and Win32 attribute fallback */
    CmdcInitConsole();

    /* Setup console hooks for enterprise-grade control */
    SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);
    SetConsoleTitleW(L"CommandCore Shell (cmdc.exe)");
    JobsInit();

    bool runAndExit = false;
    bool runAndKeep = false;
    bool disableAutoRun = false;
    bool quietMode = false;
    wchar_t commandToRun[MAX_CMD_LEN] = {0};
    wchar_t scriptTarget[MAX_PATH_LEN] = {0};
    wchar_t scriptArgs[MAX_CMD_LEN] = {0};

    int argIdx = 1;
    while (argIdx < argc) {
        wchar_t *arg = argv[argIdx];
        if (_wcsicmp(arg, L"/c") == 0 || _wcsicmp(arg, L"-c") == 0) {
            runAndExit = true;
            argIdx++;
            if (!CollectSwitchCommand(commandToRun, MAX_CMD_LEN, argc, argv, &argIdx)) return CommandLineTooLong();
            size_t cmdLen = wcslen(commandToRun);
            if (cmdLen > 1 && commandToRun[0] == L'"' && commandToRun[cmdLen - 1] == L'"') {
                wchar_t unquoted[MAX_PATH_LEN] = {0};
                if (cmdLen - 2 < MAX_PATH_LEN) {
                    wcsncpy_s(unquoted, MAX_PATH_LEN, commandToRun + 1, cmdLen - 2);
                }
                if (GetFileAttributesW(unquoted) == INVALID_FILE_ATTRIBUTES) {
                    memmove(commandToRun, commandToRun + 1, (cmdLen - 2) * sizeof(wchar_t));
                    commandToRun[cmdLen - 2] = L'\0';
                }
            }
            break;
        } else if (_wcsicmp(arg, L"/k") == 0 || _wcsicmp(arg, L"-k") == 0) {
            runAndKeep = true;
            argIdx++;
            if (!CollectSwitchCommand(commandToRun, MAX_CMD_LEN, argc, argv, &argIdx)) return CommandLineTooLong();
            size_t cmdLen = wcslen(commandToRun);
            if (cmdLen > 1 && commandToRun[0] == L'"' && commandToRun[cmdLen - 1] == L'"') {
                wchar_t unquoted[MAX_PATH_LEN] = {0};
                if (cmdLen - 2 < MAX_PATH_LEN) {
                    wcsncpy_s(unquoted, MAX_PATH_LEN, commandToRun + 1, cmdLen - 2);
                }
                if (GetFileAttributesW(unquoted) == INVALID_FILE_ATTRIBUTES) {
                    memmove(commandToRun, commandToRun + 1, (cmdLen - 2) * sizeof(wchar_t));
                    commandToRun[cmdLen - 2] = L'\0';
                }
            }
            break;
        } else if (_wcsicmp(arg, L"/q") == 0 || _wcsicmp(arg, L"-q") == 0) {
            quietMode = true;
            g_EchoOn = FALSE;
            argIdx++;
        } else if (_wcsicmp(arg, L"/d") == 0 || _wcsicmp(arg, L"-d") == 0) {
            disableAutoRun = true;
            argIdx++;
        } else if (_wcsicmp(arg, L"--privileged") == 0) {
            g_PrivilegedMode = true;
            disableAutoRun = true;
            argIdx++;
        } else if (_wcsicmp(arg, L"/s") == 0 || _wcsicmp(arg, L"-s") == 0) {
            argIdx++;
        } else if (_wcsicmp(arg, L"/v:on") == 0 || _wcsicmp(arg, L"-v:on") == 0) {
            g_DelayedExpansion = true;
            argIdx++;
        } else if (_wcsicmp(arg, L"/v:off") == 0 || _wcsicmp(arg, L"-v:off") == 0) {
            g_DelayedExpansion = false;
            argIdx++;
        } else if (_wcsicmp(arg, L"/e:on") == 0 || _wcsicmp(arg, L"-e:on") == 0 ||
                   _wcsicmp(arg, L"/e:off") == 0 || _wcsicmp(arg, L"-e:off") == 0) {
            argIdx++;
        } else if (_wcsicmp(arg, L"--selftest") == 0) {
            return RunRegressionSelfTests();
        } else if (_wcsicmp(arg, L"--register-shell") == 0) {
            return RegisterShellContextMenu(false);
        } else if (_wcsicmp(arg, L"--unregister-shell") == 0) {
            return RegisterShellContextMenu(true);
        } else if (_wcsicmp(arg, L"--register-wt") == 0) {
            return RegisterWindowsTerminalProfile();
        } else if (!scriptTarget[0]) {
            if (!AppendBounded(scriptTarget, _countof(scriptTarget), arg)) return CommandLineTooLong();
            argIdx++;
            for (; argIdx < argc; argIdx++) {
                if ((scriptArgs[0] && !AppendBounded(scriptArgs, MAX_CMD_LEN, L" ")) ||
                    !AppendCommandLineArgument(scriptArgs, MAX_CMD_LEN,
                                               argv[argIdx])) {
                    return CommandLineTooLong();
                }
            }
            break;
        } else {
            argIdx++;
        }
    }

    if (runAndExit) {
        if (!disableAutoRun && !g_PrivilegedMode) {
            EnsureAndRunProfile();
        }
        int exitCode = ExecuteCommand(commandToRun);
        CmdcWorkerShutdown();
        JobsCleanup();
        return exitCode;
    }

    if (scriptTarget[0]) {
        DWORD attrs = GetFileAttributesW(scriptTarget);
        size_t len = wcslen(scriptTarget);
        bool hasScriptExt = (len > 4 && (_wcsicmp(&scriptTarget[len - 4], L".bat") == 0 ||
                                         _wcsicmp(&scriptTarget[len - 4], L".cmd") == 0)) ||
                            (len > 3 && _wcsicmp(&scriptTarget[len - 3], L".sh") == 0);

        if ((attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) || hasScriptExt) {
            int rc = 0;
            if (len > 3 && _wcsicmp(&scriptTarget[len - 3], L".sh") == 0) {
                rc = ExecuteScript(scriptTarget, scriptArgs, true);
            } else {
                rc = ExecuteScript(scriptTarget, scriptArgs, false);
            }
            JobsCleanup();
            CmdcWorkerShutdown();
            return rc;
        }

        /* Not a script file on disk: execute as direct shell command (e.g. "cmdc cedit file.txt", "cmdc ver") */
        wchar_t directCmd[MAX_CMD_LEN] = {0};
        if (!AppendBounded(directCmd, MAX_CMD_LEN, scriptTarget) ||
            (scriptArgs[0] && (!AppendBounded(directCmd, MAX_CMD_LEN, L" ") ||
                               !AppendBounded(directCmd, MAX_CMD_LEN, scriptArgs)))) {
            return CommandLineTooLong();
        }
        int exitCode = ExecuteCommand(directCmd);
        CmdcWorkerShutdown();
        JobsCleanup();
        return exitCode;
    }

    /* Interactive mode / /K mode */
    LoadHistoryFile();

    if (!disableAutoRun) {
        EnsureAndRunProfile();
    }

    if (!quietMode) {
        Builtin_Ver();
        wprintf(L"Type 'help' for command listing.\n\n");
    }

    if (runAndKeep && commandToRun[0]) {
        ExecuteCommand(commandToRun);
    }

    wchar_t rawInput[MAX_CMD_LEN];

    /* Main interactive REPL */
    while (1) {
        JobsNotifyDone();
        RenderShellPrompt();
        fflush(stdout);

        if (!ReadInteractiveLine(rawInput, MAX_CMD_LEN)) {
            break;
        }

        AddHistoryEntry(rawInput);
        SaveHistoryFile();
        ExecuteCommand(rawInput);
    }

    JobsCleanup();
    CmdcWorkerShutdown();
    SaveHistoryFile();
    HistoryCleanup();
    return g_LastExitCode;
}
#endif /* !CMDC_NO_MAIN */
