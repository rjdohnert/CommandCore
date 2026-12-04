/*
 * CommandCore (cmdc)
 * Module: cmdc_selftest.c - Built-in Regression Self-Test Runner
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_selftest.h"
#include "cmdc_core_utils.h"
#include "cmdc_dispatcher.h"
#include "cmdc_script_engine.h"
#include "cmdc_archive.h"
#include "cmdc_ansi_fallback.h"

static int s_Passed = 0;
static int s_Failed = 0;

static void Check(bool ok, const wchar_t *name) {
    if (ok) {
        s_Passed++;
    } else {
        s_Failed++;
        wprintf(L"[FAIL] %s\n", name);
    }
}

static void TestStringHelpers(void) {
    wchar_t buf[64];

    wcscpy_s(buf, _countof(buf), L"  abc  ");
    Check(wcscmp(TrimWhitespace(buf), L"abc") == 0, L"TrimWhitespace strips surrounding spaces");

    Check(ContainsSubstring(L"Hello", L"ell", false), L"ContainsSubstring finds exact-case match");
    Check(!ContainsSubstring(L"Hello", L"ELL", false), L"ContainsSubstring is case-sensitive by default");
    Check(ContainsSubstring(L"Hello", L"ELL", true), L"ContainsSubstring honors ignoreCase");
    Check(!ContainsSubstring(L"Hello", L"xyz", true), L"ContainsSubstring rejects missing substring");
}

static void TestNumberParsing(void) {
    long long s = 0;
    unsigned long long u = 0;

    Check(ParseSignedInteger(L"-42", &s) && s == -42, L"ParseSignedInteger parses negative value");
    Check(!ParseSignedInteger(L"12x", &s), L"ParseSignedInteger rejects trailing garbage");
    Check(ParseUnsignedCount(L"7", &u) && u == 7, L"ParseUnsignedCount parses plain digits");
}

static void TestWildcard(void) {
    Check(MatchWildcard(L"*.txt", L"notes.txt"), L"MatchWildcard matches extension pattern");
    Check(!MatchWildcard(L"*.txt", L"notes.bin"), L"MatchWildcard rejects non-matching name");
    Check(MatchWildcard(L"a?c", L"abc"), L"MatchWildcard matches single-character wildcard");
}

static void TestUtf8RoundTrip(void) {
    /* "héllo" as UTF-8 bytes: h, C3 A9 (é), l, l, o */
    const char *utf8 = "h\xC3\xA9llo";
    wchar_t wide[16];
    char back[32];

    Check(CmdcUtf8ToWide(utf8, wide, _countof(wide)) && wcscmp(wide, L"h\u00E9llo") == 0,
          L"CmdcUtf8ToWide decodes multibyte text");
    Check(CmdcWideToUtf8(wide, back, sizeof(back)) && strcmp(back, utf8) == 0,
          L"CmdcWideToUtf8 re-encodes to the original bytes");
}

static void TestStringBuilder(void) {
    CmdcStringBuilder sb;
    CmdcSbInit(&sb, 4);
    CmdcSbAppend(&sb, L"ab");
    CmdcSbAppendChar(&sb, L'c');
    CmdcSbAppendN(&sb, L"defg", 2);
    Check(sb.data && wcscmp(sb.data, L"abcde") == 0, L"CmdcStringBuilder appends grow correctly");
    CmdcSbFree(&sb);
}

static void TestDispatchExitCodes(void) {
    wchar_t cmd[MAX_CMD_LEN];

    wcscpy_s(cmd, _countof(cmd), L"true");
    ExecuteCommand(cmd);
    Check(g_LastExitCode == 0, L"built-in 'true' sets exit code 0");

    wcscpy_s(cmd, _countof(cmd), L"false");
    ExecuteCommand(cmd);
    Check(g_LastExitCode != 0, L"built-in 'false' sets non-zero exit code");

    /* 800 chained definitions recurse 800 levels; this used to overflow the stack and crash the shell. */
    wcscpy_s(cmd, _countof(cmd), L"");
    for (int i = 0; i < 800; i++) {
        wcscat_s(cmd, _countof(cmd), L"f(){ rem} ");
    }
    int rc = ExecuteCommand(cmd);
    Check(rc != 0, L"deeply nested definition chain is rejected instead of overflowing the stack");
}

/* Sums the bytes of busy blocks on the process heap, the same heap CRT malloc uses. */
static size_t ProcessHeapBusyBytes(void) {
    HANDLE heap = GetProcessHeap();
    PROCESS_HEAP_ENTRY entry;
    size_t total = 0;

    ZeroMemory(&entry, sizeof(entry));
    if (!HeapLock(heap)) {
        return 0;
    }
    while (HeapWalk(heap, &entry)) {
        if (entry.wFlags & PROCESS_HEAP_ENTRY_BUSY) {
            total += entry.cbData;
        }
    }
    HeapUnlock(heap);
    return total;
}

/* Repeats silent builtins that allocate and free state, then checks heap and handle counts did not grow. */
static void TestLeaks(void) {
    enum { WarmupIterations = 200, LeakIterations = 5000 };
    const size_t maxHeapGrowthBytes = 64 * 1024;
    static const wchar_t *probes[] = { L"true", L"false", L"set LEAKPROBE=1", L"unset LEAKPROBE" };
    static wchar_t cmd[MAX_CMD_LEN];

    for (int i = 0; i < WarmupIterations; i++) {
        wcscpy_s(cmd, _countof(cmd), probes[i % _countof(probes)]);
        ExecuteCommand(cmd);
    }

    size_t heapBefore = ProcessHeapBusyBytes();
    DWORD handlesBefore = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handlesBefore);

    for (int i = 0; i < LeakIterations; i++) {
        wcscpy_s(cmd, _countof(cmd), probes[i % _countof(probes)]);
        ExecuteCommand(cmd);
    }

    size_t heapAfter = ProcessHeapBusyBytes();
    DWORD handlesAfter = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handlesAfter);

    long long heapGrowth = (long long)heapAfter - (long long)heapBefore;
    long long handleGrowth = (long long)handlesAfter - (long long)handlesBefore;
    wprintf(L"[CommandCore] Leak check: heap %+lld bytes, handles %+lld over %d iterations.\n",
            heapGrowth, handleGrowth, LeakIterations);

    Check(heapGrowth <= (long long)maxHeapGrowthBytes, L"repeated builtins do not grow heap usage");
    Check(handleGrowth <= 0, L"repeated builtins do not leak OS handles");
}

/* Runs "cmdc.exe /c <command>" in a child process and captures stdout to a temp file. */
static bool RunCmdcCapture(const wchar_t *command, const wchar_t *cwd, wchar_t *outBuf, size_t outCount,
                           DWORD *exitCode) {
    wchar_t exePath[MAX_PATH_LEN];
    if (!GetModuleFileNameW(NULL, exePath, _countof(exePath))) return false;

    wchar_t tempDir[MAX_PATH_LEN], tempFile[MAX_PATH_LEN];
    if (!GetTempPathW(_countof(tempDir), tempDir)) return false;
    if (!GetTempFileNameW(tempDir, L"cst", 0, tempFile)) return false;

    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE hOut = CreateFileW(tempFile, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) {
        DeleteFileW(tempFile);
        return false;
    }

    wchar_t cmdLine[MAX_CMD_LEN];
    swprintf_s(cmdLine, _countof(cmdLine), L"\"%s\" /d /c %s", exePath, command);

    STARTUPINFOW si = {0};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hOut;
    si.hStdError = hOut;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi = {0};
    bool ok = CreateProcessW(NULL, cmdLine, NULL, NULL, TRUE, 0, NULL, cwd, &si, &pi);
    if (ok) {
        WaitForSingleObject(pi.hProcess, 30000);
        GetExitCodeProcess(pi.hProcess, exitCode);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    CloseHandle(hOut);

    if (ok) {
        FILE *f = NULL;
        ok = _wfopen_s(&f, tempFile, L"rb") == 0 && f;
        if (ok) {
            static char utf8[MAX_CMD_LEN * 4];
            size_t n = fread(utf8, 1, sizeof(utf8) - 1, f);
            utf8[n] = '\0';
            fclose(f);
            ok = CmdcUtf8ToWide(utf8, outBuf, outCount);
        }
    }
    DeleteFileW(tempFile);
    return ok;
}

/* How the captured stdout is verified. */
typedef enum OutputMatch {
    MatchContains,   /* output contains expected text */
    MatchExact,      /* output (minus trailing newlines) equals expected text */
    MatchEmpty,      /* output is empty */
    MatchCwd,        /* output equals the current directory */
    MatchHostname,   /* output equals the computer name */
    MatchUuid        /* output is a 36-char lowercase/uppercase hex GUID with dashes */
} OutputMatch;

typedef struct EndToEndCase {
    const wchar_t *command;
    const wchar_t *expected;
    OutputMatch match;
    DWORD expectedExitCode;
} EndToEndCase;

static const EndToEndCase s_EndToEndCases[] = {
    { L"ver",                       L"CommandCore Shell",  MatchContains, 0 },
    { L"echo hello",                L"hello",              MatchExact,    0 },
    { L"echo abc",                  L"abc",                MatchExact,    0 },
    { L"expr 2 + 3",                L"5",                  MatchExact,    0 },
    { L"expr 10 - 4",               L"6",                  MatchExact,    0 },
    { L"calc 2+2",                  L"4",                  MatchExact,    0 },
    { L"seq 1 3",                   L"1\r\n2\r\n3",        MatchExact,    0 },
    { L"basename C:\\a\\b.txt",     L"b.txt",              MatchExact,    0 },
    { L"basename a/b.txt",          L"b.txt",              MatchExact,    0 },
    { L"dirname C:\\a\\b.txt",      L"C:\\a",              MatchExact,    0 },
    { L"pwd",                       L"",                   MatchCwd,      0 },
    { L"where cmd",                 L"cmd.EXE",            MatchContains, 0 },
    { L"uuidgen",                   L"",                   MatchUuid,     0 },
    { L"hostname",                  L"",                   MatchHostname, 0 },
    { L"sleep 0",                   L"",                   MatchEmpty,    0 },
    { L"test 1 -eq 1",              L"",                   MatchEmpty,    0 },
    { L"test 1 -eq 2",              L"",                   MatchEmpty,    1 },
    { L"test abc = abc",            L"",                   MatchEmpty,    0 },
    { L"test abc = xyz",            L"",                   MatchEmpty,    1 },
    { L"type <(echo psub)",         L"psub",               MatchExact,    0 },
    { L"true",                      L"",                   MatchEmpty,    0 },
    { L"false",                     L"",                   MatchEmpty,    1 },

    /* The cases below run in order inside one scratch directory; later cases use files from earlier ones. */
    { L"echo hello world > f.txt",  L"",                   MatchEmpty,    0 },
    { L"type f.txt",                L"hello world",        MatchContains, 0 },
    { L"wc -l f.txt",               L"1 f.txt",            MatchContains, 0 },
    { L"head -n 1 f.txt",           L"hello world",        MatchContains, 0 },
    { L"copy f.txt g.txt",          L"1 file(s) copied",   MatchContains, 0 },
    { L"move g.txt h.txt",          L"1 file(s) moved",    MatchContains, 0 },
    { L"test -f h.txt",             L"",                   MatchEmpty,    0 },
    { L"test -f g.txt",             L"",                   MatchEmpty,    1 },
    { L"del h.txt",                 L"",                   MatchEmpty,    0 },
    { L"test -f h.txt",             L"",                   MatchEmpty,    1 },
    { L"md d1",                     L"",                   MatchEmpty,    0 },
    { L"test -d d1",                L"",                   MatchEmpty,    0 },
    { L"rd d1",                     L"",                   MatchEmpty,    0 },
    { L"test -d d1",                L"",                   MatchEmpty,    1 },
    { L"touch a.txt",               L"",                   MatchEmpty,    0 },
    { L"rm a.txt",                  L"",                   MatchEmpty,    0 },
    { L"test -f a.txt",             L"",                   MatchEmpty,    1 },
    { L"sha256 f.txt",              L"572a95fee9c0f320030789e4883707affe12482fbb1ea04b3ea8267c87a890fb",
                                                                           MatchContains, 0 },
    { L"md5 f.txt",                 L"a0f2a3c1dcd5b1cac71bf0c03f2ff1bd",   MatchContains, 0 },
    { L"crc32 f.txt",               L"38e6c41a",           MatchContains, 0 },
    { L"base64 f.txt",              L"aGVsbG8gd29ybGQNCg==", MatchContains, 0 },
    { L"xxd f.txt",                 L"6865 6c6c 6f20",     MatchContains, 0 },
    { L"diff f.txt f.txt",          L"no differences",     MatchContains, 0 },
    { L"cmp f.txt f.txt",           L"no differences",     MatchContains, 0 },
    { L"find . -name f.txt",        L"f.txt",              MatchContains, 0 },
    { L"seq 1 3 | wc -l",           L"3",                  MatchExact,    0 },
    { L"seq 1 5 | tail -n 1",       L"5",                  MatchExact,    0 },
    { L"echo abc | tr a-z A-Z",     L"ABC",                MatchExact,    0 },
    { L"echo a,b,c | cut -d, -f2",  L"b",                  MatchExact,    0 },
    { L"seq 1 3 | sort -r",         L"3\r\n2\r\n1",        MatchExact,    0 },
    { L"echo x | findstr x",        L"x",                  MatchExact,    0 },
    { L"echo hi | rev",             L"ih",                 MatchExact,    0 },
    { L"echo abc | sed s/b/X/",     L"aXc",                MatchExact,    0 },
    { L"echo abc | grep b",         L"abc",                MatchExact,    0 },
    { L"echo abc123 | findstr /R \"[0-9][0-9]*\"", L"abc123", MatchExact,    0 },
    { L"echo aabbcc | tr -ds a b",  L"bcc",                MatchExact,    0 },
    { L"echo x | awk \"{print 10 - 3 + 2}\"", L"9",        MatchExact,    0 },
    { L"if 1 == 1 echo yes",        L"yes",                MatchExact,    0 },
    { L"true && echo ok",           L"ok",                 MatchExact,    0 },
    { L"false || echo fb",          L"fb",                 MatchExact,    0 },
    { L"gzip f.txt",                L"",                   MatchEmpty,    0 },
    { L"test -f f.txt.gz",          L"",                   MatchEmpty,    0 },
    { L"test -f f.txt",             L"",                   MatchEmpty,    1 },
    { L"gunzip f.txt.gz",           L"",                   MatchEmpty,    0 },
    { L"cat f.txt",                 L"hello world",        MatchContains, 0 },
    { L"tar -cf t.tar f.txt",       L"",                   MatchEmpty,    0 },
    { L"tar -tf t.tar",             L"f.txt",              MatchContains, 0 },
    { L"zip z.zip f.txt",           L"adding: f.txt",      MatchContains, 0 },
    { L"unzip -l z.zip",            L"f.txt",              MatchContains, 0 },
    { L"source s.sh",               L"value=hi\r\ndone",   MatchExact,    0 },
    { L"source s.bat",              L"value=hi\r\ndone",   MatchExact,    0 },

    /* Shell health: exit-code propagation, unknown commands, quoting, sequencing, and bad scripts. */
    { L"exit 7",                    L"",                   MatchEmpty,    7 },
    { L"nosuchcmd_xyz",             L"is not recognized",  MatchContains, 2 },
    { L"echo \"a b\"",              L"\"a b\"",            MatchExact,    0 },
    { L"echo a & echo b",           L"a\r\nb",             MatchExact,    0 },
    { L"set LEAK=1",                L"",                   MatchEmpty,    0 },
    { L"nonexist_file.bat",         L"Error opening script file", MatchContains, 1 },
    { L"",                          L"",                   MatchEmpty,    0 },

    /* xdir / xdel: extended listing and secure delete on scratch files. */
    { L"echo one > x1.txt",         L"",                   MatchEmpty,    0 },
    { L"echo two > x2.txt",         L"",                   MatchEmpty,    0 },
    { L"xdir .",                    L"x2.txt",             MatchContains, 0 },
    { L"xdir *.txt",                L"x1.txt",             MatchContains, 0 },
    { L"xdel x1.txt",               L"1 file(s) deleted.", MatchContains, 0 },
    { L"test -f x1.txt",            L"",                   MatchEmpty,    1 },

    /* find -exec: runs per match, and skips paths containing shell metacharacters. */
    { L"find . -name x2.txt -exec type {} \\;", L"two",    MatchContains, 0 },
    { L"echo z > \"a&b.txt\"",      L"",                   MatchEmpty,    0 },
    { L"find . -name \"a&b.txt\" -exec type {} \\;", L"skipping path with shell metacharacters", MatchContains, 0 },

    /* xargs: builds a command from piped tokens; rejects tokens with quotes or metacharacters. */
    { L"echo x2.txt | xargs type",  L"two",                MatchContains, 0 },
    { L"echo x2.txt | xargs echo",  L"\"x2.txt\"",         MatchContains, 0 },
    { L"echo \"a&b.txt\" | xargs type", L"skipping argument with quotes", MatchContains, 0 },

    /* Job control: a background job is announced and reaped by wait. */
    { L"sleep 1 & wait",            L"Done(0)",            MatchContains, 0 },

    /* filesync and robocopy: copy a file between two scratch directories. */
    { L"md src",                    L"",                   MatchEmpty,    0 },
    { L"md dst",                    L"",                   MatchEmpty,    0 },
    { L"echo hi > src\\f.txt",      L"",                   MatchEmpty,    0 },
    { L"filesync src dst",          L"SUCCESS",            MatchContains, 0 },
    { L"test -f dst\\f.txt",        L"",                   MatchEmpty,    0 },
    { L"robocopy src dst",          L"Dest : dst",         MatchContains, 0 },

    /* tar --max-size: an entry over the budget is rejected before any file is created; the default budget allows it. */
    { L"seq 1 1000 > big.txt",      L"",                   MatchEmpty,    0 },
    { L"tar -cf big.tar big.txt",   L"",                   MatchEmpty,    0 },
    { L"md out",                    L"",                   MatchEmpty,    0 },
    { L"md out2",                   L"",                   MatchEmpty,    0 },
    { L"tar -xf big.tar -C out --max-size 100", L"exceeds 100 byte limit", MatchContains, 1 },
    { L"test -f out\\big.txt",      L"",                   MatchEmpty,    1 },
    { L"tar -xf big.tar -C out2",   L"",                   MatchEmpty,    0 },
    { L"test -f out2\\big.txt",     L"",                   MatchEmpty,    0 },
};

/* Strips trailing CR/LF characters in place. */
static void TrimTrailingNewlines(wchar_t *s) {
    size_t len = wcslen(s);
    while (len > 0 && (s[len - 1] == L'\r' || s[len - 1] == L'\n')) s[--len] = L'\0';
}

static bool IsUuidText(const wchar_t *s) {
    if (wcslen(s) != 36) return false;
    for (size_t i = 0; i < 36; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s[i] != L'-') return false;
        } else if (!wcschr(L"0123456789abcdefABCDEF", s[i]) || s[i] == L'\0') {
            return false;
        }
    }
    return true;
}

static wchar_t s_ScratchDir[MAX_PATH_LEN];

static bool OutputMatches(const EndToEndCase *tc, wchar_t *output) {
    TrimTrailingNewlines(output);
    switch (tc->match) {
    case MatchContains: return wcsstr(output, tc->expected) != NULL;
    case MatchExact:    return wcscmp(output, tc->expected) == 0;
    case MatchEmpty:    return output[0] == L'\0';
    case MatchCwd: {
        wchar_t longDir[MAX_PATH_LEN];
        if (_wcsicmp(output, s_ScratchDir) == 0) return true;
        return GetLongPathNameW(s_ScratchDir, longDir, _countof(longDir)) != 0 &&
               _wcsicmp(output, longDir) == 0;
    }
    case MatchHostname: {
        wchar_t name[MAX_PATH_LEN];
        DWORD len = _countof(name);
        return GetComputerNameW(name, &len) && _wcsicmp(output, name) == 0;
    }
    case MatchUuid:     return IsUuidText(output);
    }
    return false;
}

static bool WriteScratchFile(const wchar_t *name, const char *content) {
    wchar_t path[MAX_PATH_LEN];
    swprintf_s(path, _countof(path), L"%s\\%s", s_ScratchDir, name);
    FILE *f = NULL;
    if (_wfopen_s(&f, path, L"wb") != 0 || !f) return false;
    fputs(content, f);
    fclose(f);
    return true;
}

static void TestEndToEnd(void) {
    wchar_t tempRoot[MAX_PATH_LEN];
    if (!GetTempPathW(_countof(tempRoot), tempRoot)) {
        Check(false, L"temp directory is available for end-to-end tests");
        return;
    }
    swprintf_s(s_ScratchDir, _countof(s_ScratchDir), L"%scmdc_selftest_%llu", tempRoot,
               (unsigned long long)GetTickCount64());
    if (!CreateDirectoryW(s_ScratchDir, NULL)) {
        Check(false, L"scratch directory is created for end-to-end tests");
        return;
    }
    bool seeded = WriteScratchFile(L"s.sh", "X=hi\r\necho value=$X\r\ngoto end\r\necho skipped\r\n:end\r\necho done\r\n") &&
                  WriteScratchFile(L"s.bat", "set X=hi\r\necho value=%X%\r\ngoto end\r\necho skipped\r\n:end\r\necho done\r\n");
    Check(seeded, L"script fixtures are written for end-to-end tests");

    static wchar_t output[MAX_CMD_LEN];
    for (size_t i = 0; i < _countof(s_EndToEndCases); i++) {
        const EndToEndCase *tc = &s_EndToEndCases[i];
        DWORD rc = 0;
        bool ran = RunCmdcCapture(tc->command, s_ScratchDir, output, _countof(output), &rc);
        wchar_t label[256];
        swprintf_s(label, _countof(label), L"'%s' runs and exits %lu", tc->command,
                   (unsigned long)tc->expectedExitCode);
        Check(ran && rc == tc->expectedExitCode, label);
        if (ran) {
            swprintf_s(label, _countof(label), L"'%s' output is correct", tc->command);
            Check(OutputMatches(tc, output), label);
        }
    }

    /* sleep must actually wait, so verify the elapsed time, not just the exit code. */
    static wchar_t sleepOut[MAX_CMD_LEN];
    DWORD sleepRc = 0;
    ULONGLONG start = GetTickCount64();
    bool sleepRan = RunCmdcCapture(L"sleep 1", s_ScratchDir, sleepOut, _countof(sleepOut), &sleepRc);
    ULONGLONG elapsed = GetTickCount64() - start;
    Check(sleepRan && sleepRc == 0 && elapsed >= 900, L"'sleep 1' waits about one second");

    static const wchar_t *leftovers[] = { L"f.txt", L"s.sh", L"s.bat", L"t.tar", L"z.zip" };
    for (size_t i = 0; i < _countof(leftovers); i++) {
        wchar_t path[MAX_PATH_LEN];
        swprintf_s(path, _countof(path), L"%s\\%s", s_ScratchDir, leftovers[i]);
        DeleteFileW(path);
    }
    RemoveDirectoryW(s_ScratchDir);
}

static void TestProcSubPipeDacl(void) {
    wchar_t pipePath[MAX_PATH_LEN] = {0};
    bool started = StartProcessSubstitution(L"echo dacl", pipePath, _countof(pipePath));
    Check(started, L"procsub: pipe created");
    if (!started) return;

    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    DWORD rc = ProcSubPipeGetDacl(pipePath, &dacl, &sd);
    Check(rc == ERROR_SUCCESS && dacl != NULL, L"procsub: pipe DACL readable");

    HANDLE hToken = NULL;
    bool haveToken = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken) != FALSE;
    BYTE userBuf[256] = {0};
    PTOKEN_USER tu = (PTOKEN_USER)userBuf;
    DWORD tuLen = 0;
    bool haveUser = haveToken && GetTokenInformation(hToken, TokenUser, tu, sizeof(userBuf), &tuLen);

    if (dacl && haveUser) {
        ACL_SIZE_INFORMATION info = {0};
        bool ok = GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation) && info.AceCount == 1;
        Check(ok, L"procsub: pipe DACL has exactly one ACE");
        if (ok) {
            ACCESS_ALLOWED_ACE *ace = NULL;
            ok = GetAce(dacl, 0, (LPVOID *)&ace) && ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE;
            Check(ok, L"procsub: pipe ACE is an allow entry");
            if (ok) {
                /* SDDL "OW" is the OWNER RIGHTS SID (S-1-3-4), which applies only to the pipe owner. */
                PSID aceSid = (PSID)&ace->SidStart;
                PSID ownerRights = NULL;
                bool haveOw = ConvertStringSidToSidW(L"S-1-3-4", &ownerRights) != FALSE;
                Check(haveOw && EqualSid(aceSid, ownerRights), L"procsub: pipe ACE grants only the owner");
                if (ownerRights) LocalFree(ownerRights);
            }
        }
    }

    if (hToken) CloseHandle(hToken);
    if (sd) LocalFree(sd);
    CleanupProcessSubstitutions();
}

static void TestSecurityAndRobustness(void) {
    /* 1. Path Traversal & DOS Device Extraction Protection */
    Check(!IsPathSafeForExtraction(L"C:\\out", L"CON"), L"IsPathSafeForExtraction rejects DOS device CON");
    Check(!IsPathSafeForExtraction(L"C:\\out", L"aux.txt"), L"IsPathSafeForExtraction rejects DOS device AUX.txt");
    Check(!IsPathSafeForExtraction(L"C:\\out", L"sub\\nul"), L"IsPathSafeForExtraction rejects DOS device NUL in subfolder");
    Check(!IsPathSafeForExtraction(L"C:\\out", L"com1.dat"), L"IsPathSafeForExtraction rejects DOS device COM1");
    Check(!IsPathSafeForExtraction(L"C:\\out", L"lpt9.log"), L"IsPathSafeForExtraction rejects DOS device LPT9");
    Check(!IsPathSafeForExtraction(L"C:\\out", L"..\\evil.txt"), L"IsPathSafeForExtraction rejects parent traversal");
    Check(IsPathSafeForExtraction(L"C:\\out", L"safe\\file.txt"), L"IsPathSafeForExtraction accepts legitimate relative path");

    /* 2. xargs, touch, and wc command robustness without memory leak / crash */
    wchar_t cmd[MAX_CMD_LEN];
    wcscpy_s(cmd, _countof(cmd), L"touch foo.tmp -invalidOption");
    ExecuteCommand(cmd);
    Check(g_LastExitCode != 0, L"touch rejects invalid option after operand without crashing");

    wcscpy_s(cmd, _countof(cmd), L"wc -l foo.tmp -invalidOption");
    ExecuteCommand(cmd);
    Check(g_LastExitCode != 0, L"wc rejects invalid option after operand without crashing");

    /* 3. Arithmetic Parser robust against divide-by-zero and LLONG_MIN overflow */
    long long mathRes = 0;
    Check(!EvaluateMathExpr(L"9223372036854775807 / 0", &mathRes), L"EvaluateMathExpr rejects division by zero");
    Check(!EvaluateMathExpr(L"(-9223372036854775807 - 1) / -1", &mathRes), L"EvaluateMathExpr handles LLONG_MIN / -1 without SIGFPE");
    Check(EvaluateMathExpr(L"10 + 20 * 3", &mathRes) && mathRes == 70, L"EvaluateMathExpr handles valid arithmetic");

    /* 4. Line ending conversion resilience */
    wcscpy_s(cmd, _countof(cmd), L"dos2unix -invalid_flag");
    ExecuteCommand(cmd);
    Check(g_LastExitCode != 0, L"dos2unix handles invalid flag cleanly");

    /* 5. Archive and compression robustness on non-existent or invalid archive files */
    wcscpy_s(cmd, _countof(cmd), L"unzip non_existent_file_12345.zip");
    ExecuteCommand(cmd);
    Check(g_LastExitCode != 0, L"unzip handles missing archive safely");

    wcscpy_s(cmd, _countof(cmd), L"tar -tf non_existent_file_12345.tar");
    ExecuteCommand(cmd);
    Check(g_LastExitCode != 0, L"tar handles missing archive safely");

    /* 6. ANSI sequence stripping robustness across CSI commands */
    wchar_t ansiTest[128] = L"\x1b[31;1mRedText\x1b[0m \x1b[2ACursorUp \x1b[2JClear";
    CmdcStripAnsiEscapes(ansiTest);
    Check(wcscmp(ansiTest, L"RedText CursorUp Clear") == 0, L"CmdcStripAnsiEscapes strips non-SGR CSI escape sequences without swallowing text");

    /* 7. Script loop parsing resilience against long / malformed blocks */
    wcscpy_s(cmd, _countof(cmd), L"while [ 0 -eq 1 ]; do echo hi; done");
    ExecuteCommand(cmd);
    Check(g_LastExitCode == 0, L"while loop executes correctly");

    wcscpy_s(cmd, _countof(cmd), L"for x in a b c; do rem; done");
    ExecuteCommand(cmd);
    Check(g_LastExitCode == 0, L"for loop executes correctly");
}

int RunRegressionSelfTests(void) {
    s_Passed = 0;
    s_Failed = 0;

    TestStringHelpers();
    TestNumberParsing();
    TestWildcard();
    TestUtf8RoundTrip();
    TestStringBuilder();
    TestDispatchExitCodes();
    TestLeaks();
    TestProcSubPipeDacl();
    TestSecurityAndRobustness();
    TestEndToEnd();

    wprintf(L"[CommandCore] Self-tests complete: %d passed, %d failed.\n", s_Passed, s_Failed);
    return s_Failed == 0 ? 0 : 1;
}
