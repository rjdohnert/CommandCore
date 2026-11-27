/*
 * CommandCore (cmdc)
 * Module: cmdc_ansi_fallback.c - Console ANSI Terminal & Legacy Color Fallback
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_ansi_fallback.h"
#include <stdarg.h>

bool g_AnsiVtEnabled = false;
static WORD s_DefaultConsoleAttr = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;

void CmdcInitConsole(void) {
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    if (hIn != INVALID_HANDLE_VALUE && hIn != NULL) {
        DWORD inMode = 0;
        if (GetConsoleMode(hIn, &inMode)) {
            /* Prefer classic scancode input; the line editor also accepts
               VT escape sequences as a fallback if a terminal forces this on */
            SetConsoleMode(hIn, inMode & ~0x0200u /* ENABLE_VIRTUAL_TERMINAL_INPUT */);
        }
    }

    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut == INVALID_HANDLE_VALUE || hOut == NULL) return;

    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (GetConsoleScreenBufferInfo(hOut, &csbi)) {
        s_DefaultConsoleAttr = csbi.wAttributes;
    }

    DWORD mode = 0;
    if (GetConsoleMode(hOut, &mode)) {
        /* Attempt to enable modern Virtual Terminal Processing */
        if (SetConsoleMode(hOut, mode | 0x0004 /* ENABLE_VIRTUAL_TERMINAL_PROCESSING */)) {
            g_AnsiVtEnabled = true;
        } else {
            g_AnsiVtEnabled = false;
        }
    } else {
        g_AnsiVtEnabled = false;
    }
}

void CmdcStripAnsiEscapes(wchar_t *str) {
    if (!str) return;
    wchar_t *src = str;
    wchar_t *dst = str;
    while (*src) {
        if (*src == L'\x1b' && *(src + 1) == L'[') {
            src += 2;
            while (*src && !(*src >= 0x40 && *src <= 0x7E)) {
                src++;
            }
            if (*src) src++;
        } else {
            *dst++ = *src++;
        }
    }
    *dst = L'\0';
}

static WORD AnsiCodeToColor(int code, WORD currentAttr, bool isBg) {
    WORD color = 0;
    if (code >= 30 && code <= 37) {
        int idx = code - 30;
        if (idx & 1) color |= FOREGROUND_RED;
        if (idx & 2) color |= FOREGROUND_GREEN;
        if (idx & 4) color |= FOREGROUND_BLUE;
        return (currentAttr & 0xFFF0) | color;
    }
    if (code >= 90 && code <= 97) {
        int idx = code - 90;
        color = FOREGROUND_INTENSITY;
        if (idx & 1) color |= FOREGROUND_RED;
        if (idx & 2) color |= FOREGROUND_GREEN;
        if (idx & 4) color |= FOREGROUND_BLUE;
        return (currentAttr & 0xFFF0) | color;
    }
    if (code >= 40 && code <= 47) {
        int idx = code - 40;
        if (idx & 1) color |= BACKGROUND_RED;
        if (idx & 2) color |= BACKGROUND_GREEN;
        if (idx & 4) color |= BACKGROUND_BLUE;
        return (currentAttr & 0xFF0F) | color;
    }
    if (code >= 100 && code <= 107) {
        int idx = code - 100;
        color = BACKGROUND_INTENSITY;
        if (idx & 1) color |= BACKGROUND_RED;
        if (idx & 2) color |= BACKGROUND_GREEN;
        if (idx & 4) color |= BACKGROUND_BLUE;
        return (currentAttr & 0xFF0F) | color;
    }
    (void)isBg;
    return currentAttr;
}

void CmdcWriteConsoleAnsi(const wchar_t *text) {
    if (!text || !*text) return;
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);

    /* If stdout is redirected to file or pipe, strip escape sequences */
    if (!_isatty(_fileno(stdout)) || hOut == INVALID_HANDLE_VALUE || hOut == NULL) {
        wchar_t *copy = _wcsdup(text);
        if (copy) {
            CmdcStripAnsiEscapes(copy);
            fputws(copy, stdout);
            free(copy);
        } else {
            fputws(text, stdout);
        }
        return;
    }

    /* Modern terminal with native VT support */
    if (g_AnsiVtEnabled) {
        size_t remaining = wcslen(text);
        const wchar_t *q = text;
        while (remaining > 0) {
            DWORD chunk = remaining > 0x100000 ? 0x100000 : (DWORD)remaining;
            DWORD written = 0;
            WriteConsoleW(hOut, q, chunk, &written, NULL);
            q += chunk;
            remaining -= chunk;
        }
        return;
    }

    /* Legacy console fallback: parse SGR codes and invoke SetConsoleTextAttribute */
    WORD curAttr = s_DefaultConsoleAttr;
    const wchar_t *p = text;
    const wchar_t *segStart = text;

    while (*p) {
        if (*p == L'\x1b' && *(p + 1) == L'[') {
            if (p > segStart) {
                DWORD written = 0;
                WriteConsoleW(hOut, segStart, (DWORD)(p - segStart), &written, NULL);
            }
            p += 2;
            int codes[8] = {0};
            int codeCount = 0;
            int curVal = 0;
            bool hasVal = false;

            while (*p && !(*p >= 0x40 && *p <= 0x7E)) {
                if (*p >= L'0' && *p <= L'9') {
                    if (curVal <= 100000) curVal = curVal * 10 + (*p - L'0');
                    hasVal = true;
                } else if (*p == L';') {
                    if (codeCount < 8) codes[codeCount++] = curVal;
                    curVal = 0;
                    hasVal = false;
                }
                p++;
            }
            wchar_t finalChar = *p;
            if (hasVal && codeCount < 8) codes[codeCount++] = curVal;
            if (finalChar) p++;

            if (finalChar == L'm') {
                if (codeCount == 0) {
                    curAttr = s_DefaultConsoleAttr;
                } else {
                    for (int i = 0; i < codeCount; i++) {
                        int c = codes[i];
                        if (c == 0) curAttr = s_DefaultConsoleAttr;
                        else if (c == 1) curAttr |= FOREGROUND_INTENSITY;
                        else if (c == 2) curAttr &= ~FOREGROUND_INTENSITY;
                        else if (c == 39) curAttr = (curAttr & 0xFFF0) | (s_DefaultConsoleAttr & 0x000F);
                        else if (c == 49) curAttr = (curAttr & 0xFF0F) | (s_DefaultConsoleAttr & 0x00F0);
                        else curAttr = AnsiCodeToColor(c, curAttr, false);
                    }
                }
                SetConsoleTextAttribute(hOut, curAttr);
            }
            segStart = p;
        } else {
            p++;
        }
    }

    if (p > segStart) {
        DWORD written = 0;
        WriteConsoleW(hOut, segStart, (DWORD)(p - segStart), &written, NULL);
    }
}

void CmdcPrintfAnsi(const wchar_t *fmt, ...) {
    wchar_t buf[MAX_CMD_LEN];
    va_list args;
    va_start(args, fmt);
    vswprintf_s(buf, _countof(buf), fmt, args);
    va_end(args);
    CmdcWriteConsoleAnsi(buf);
}

int Builtin_Cursor(wchar_t *args) {
    if (args) {
        wchar_t *cursorCheck = args;
        wchar_t tokCheck[64];
        if (ReadTokenEx(&cursorCheck, tokCheck, _countof(tokCheck), true)) {
            if (_wcsicmp(tokCheck, L"/?") == 0 || _wcsicmp(tokCheck, L"-h") == 0 || _wcsicmp(tokCheck, L"--help") == 0) {
                wprintf(L"CommandCore CURSOR Utility\n\n"
                        L"CURSOR [BLOCK | UNDERLINE | LINE | ON | OFF | SIZE <1-100>]\n\n"
                        L"   BLOCK        Sets a full block cursor (100%%).\n"
                        L"   UNDERLINE    Sets an underline cursor (25%%).\n"
                        L"   LINE         Sets a thin line cursor (10%%).\n"
                        L"   ON           Enables cursor visibility.\n"
                        L"   OFF          Hides the cursor.\n"
                        L"   SIZE <n>     Sets cursor height percentage (1 to 100).\n");
                return 0;
            }
        }
    }

    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE hCon = hOut;
    CONSOLE_CURSOR_INFO cci = {25, TRUE};
    bool conOpened = false;

    if (!hCon || hCon == INVALID_HANDLE_VALUE || !GetConsoleCursorInfo(hCon, &cci)) {
        hCon = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (hCon != INVALID_HANDLE_VALUE) {
            conOpened = true;
            if (!GetConsoleCursorInfo(hCon, &cci)) {
                cci.dwSize = 25;
                cci.bVisible = TRUE;
            }
        } else {
            cci.dwSize = 25;
            cci.bVisible = TRUE;
        }
    }

    if (!args || !*TrimWhitespace(args)) {
        const wchar_t *shape = L"Underline";
        if (cci.dwSize >= 80) shape = L"Block";
        else if (cci.dwSize >= 40) shape = L"Half-Block";
        wprintf(L"Cursor: Visible=%s, Size=%lu%% (%s)\n",
                cci.bVisible ? L"ON" : L"OFF", cci.dwSize, shape);
        if (conOpened) CloseHandle(hCon);
        return 0;
    }

    wchar_t *cursor = args;
    wchar_t tok[64];
    while (ReadTokenEx(&cursor, tok, _countof(tok), true)) {
        if (_wcsicmp(tok, L"block") == 0) {
            cci.dwSize = 100;
            cci.bVisible = TRUE;
        } else if (_wcsicmp(tok, L"underline") == 0) {
            cci.dwSize = 25;
            cci.bVisible = TRUE;
        } else if (_wcsicmp(tok, L"line") == 0) {
            cci.dwSize = 10;
            cci.bVisible = TRUE;
        } else if (_wcsicmp(tok, L"on") == 0) {
            cci.bVisible = TRUE;
        } else if (_wcsicmp(tok, L"off") == 0) {
            cci.bVisible = FALSE;
        } else if (_wcsicmp(tok, L"size") == 0) {
            wchar_t szTok[32];
            if (ReadTokenEx(&cursor, szTok, _countof(szTok), true)) {
                int sz = _wtoi(szTok);
                if (sz >= 1 && sz <= 100) {
                    cci.dwSize = (DWORD)sz;
                } else {
                    wprintf(L"cursor: size must be between 1 and 100.\n");
                    if (conOpened) CloseHandle(hCon);
                    return 1;
                }
            }
        } else {
            wprintf(L"cursor: unknown option '%s'. Type 'cursor /?' for help.\n", tok);
            if (conOpened) CloseHandle(hCon);
            return 1;
        }
    }

    if (hCon && hCon != INVALID_HANDLE_VALUE) {
        SetConsoleCursorInfo(hCon, &cci);
    }
    if (conOpened) CloseHandle(hCon);
    return 0;
}
