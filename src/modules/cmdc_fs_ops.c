/*
 * CommandCore (cmdc)
 * Module: cmdc_fs_ops.c - File System, Directory Stack & Robocopy Engine
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_fs_ops.h"
#include "cmdc_core_utils.h"
#include "cmdc_dispatcher.h"

wchar_t XdelReadChoice(void) {
    if (_isatty(_fileno(stdin))) {
        int ch = _getwch();
        if (ch == 0 || ch == 0xE0) {
            _getwch();
            return 0;
        }
        wprintf(L"%c\n", (wchar_t)ch);
        return (wchar_t)ch;
    } else {
        wchar_t line[64] = {0};
        if (fgetws(line, _countof(line), stdin)) {
            wchar_t *p = line;
            while (*p == L' ' || *p == L'\t') p++;
            wchar_t ch = (*p && *p != L'\r' && *p != L'\n') ? *p : L'n';
            wprintf(L"%c\n", ch);
            return ch;
        }
        wprintf(L"c\n");
        return L'c';
    }
}

static void SanitizeAuditField(wchar_t *str) {
    if (!str) return;
    for (wchar_t *p = str; *p; p++) {
        if (*p == L'\r' || *p == L'\n' || *p < 0x20) {
            *p = L' ';
        }
    }
}

static bool IsMassWildcardPattern(const wchar_t *filePat) {
    if (!filePat || !filePat[0]) return true;
    bool hasStar = false;
    for (const wchar_t *p = filePat; *p; p++) {
        if (*p == L'*') {
            hasStar = true;
        } else if (*p != L'?' && *p != L'.') {
            return false;
        }
    }
    return hasStar;
}

bool XdelIsProtectedSystemPath(const wchar_t *dirPath, const wchar_t *filePat, bool recursive) {
    (void)recursive;
    if (!dirPath || !dirPath[0]) return true;
    bool isMassWild = IsMassWildcardPattern(filePat);
    const wchar_t *normDir = dirPath;
    if (wcsncmp(normDir, L"\\\\?\\", 4) == 0 || wcsncmp(normDir, L"\\\\.\\", 4) == 0) {
        normDir += 4;
    }
    /* Block bare drive specifiers (e.g. "C:" or "C:\") on mass wildcards before GetFullPathNameW expands "C:" to CWD */
    if (isMassWild && iswalpha(normDir[0]) && normDir[1] == L':' &&
        (normDir[2] == L'\0' || ((normDir[2] == L'\\' || normDir[2] == L'/') && normDir[3] == L'\0'))) {
        return true;
    }
    wchar_t canon[MAX_PATH_LEN] = {0};
    DWORD gfp = GetFullPathNameW(normDir, _countof(canon), canon, NULL);
    if (gfp == 0 || gfp >= _countof(canon)) {
        return true; /* Fail closed on unresolvable or overlong paths */
    }
    if (wcsncmp(canon, L"\\\\?\\", 4) == 0 || wcsncmp(canon, L"\\\\.\\", 4) == 0) {
        memmove(canon, canon + 4, (wcslen(canon + 4) + 1) * sizeof(wchar_t));
    }
    size_t len = wcslen(canon);
    while (len > 3 && (canon[len - 1] == L'\\' || canon[len - 1] == L'/')) {
        canon[--len] = L'\0';
    }
    /* Block mass deletion on drive roots (e.g., C:\) whether recursive or not */
    if (isMassWild && len <= 3 && len >= 2 && canon[1] == L':') {
        return true;
    }
    /* Block deletion on Windows SystemRoot, System32, or SysWOW64 */
    wchar_t winDir[MAX_PATH_LEN] = {0};
    DWORD winLen = GetWindowsDirectoryW(winDir, _countof(winDir));
    if (winLen > 0 && winLen < _countof(winDir)) {
        while (winLen > 3 && (winDir[winLen - 1] == L'\\' || winDir[winLen - 1] == L'/')) {
            winDir[--winLen] = L'\0';
        }
        if (_wcsicmp(canon, winDir) == 0) {
            return true;
        }
        if (_wcsnicmp(canon, winDir, winLen) == 0 && (canon[winLen] == L'\\' || canon[winLen] == L'/')) {
            const wchar_t *sub = canon + winLen + 1;
            if (!wcschr(sub, L'\\') && !wcschr(sub, L'/') && _wcsicmp(sub, L"Temp") != 0) {
                return true;
            }
        }
        wchar_t sys32[MAX_PATH_LEN] = {0};
        swprintf_s(sys32, _countof(sys32), L"%s\\System32", winDir);
        size_t s32Len = wcslen(sys32);
        if (_wcsnicmp(canon, sys32, s32Len) == 0 &&
            (canon[s32Len] == L'\\' || canon[s32Len] == L'/' || canon[s32Len] == L'\0')) {
            return true;
        }
        wchar_t sysWow[MAX_PATH_LEN] = {0};
        swprintf_s(sysWow, _countof(sysWow), L"%s\\SysWOW64", winDir);
        size_t swLen = wcslen(sysWow);
        if (_wcsnicmp(canon, sysWow, swLen) == 0 &&
            (canon[swLen] == L'\\' || canon[swLen] == L'/' || canon[swLen] == L'\0')) {
            return true;
        }
    }

    /* Block mass deletion on Program Files, ProgramData, and system roots */
    if (isMassWild) {
        const wchar_t *envVars[] = { L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramW6432", L"ProgramData" };
        for (size_t ei = 0; ei < _countof(envVars); ei++) {
            wchar_t pDir[MAX_PATH_LEN] = {0};
            if (GetEnvironmentVariableW(envVars[ei], pDir, _countof(pDir)) > 0) {
                size_t pLen = wcslen(pDir);
                while (pLen > 3 && (pDir[pLen - 1] == L'\\' || pDir[pLen - 1] == L'/')) pDir[--pLen] = L'\0';
                if (_wcsicmp(canon, pDir) == 0) return true;
            }
        }
    }
    return false;
}

void CmdcWriteAuditLog(const wchar_t *cmd, const wchar_t *action, const wchar_t *targetPath) {
    wchar_t logPath[MAX_PATH_LEN] = {0};
    DWORD envLen = GetEnvironmentVariableW(L"CMDC_AUDIT_LOG", logPath, _countof(logPath));
    if (envLen == 0 || envLen >= _countof(logPath) || !logPath[0]) {
        return;
    }
    FILE *fp = NULL;
    if (_wfopen_s(&fp, logPath, L"a, ccs=UTF-8") != 0 || !fp) {
        return;
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t user[128] = L"unknown";
    DWORD uLen = GetEnvironmentVariableW(L"USERNAME", user, _countof(user));
    if (uLen == 0 || uLen >= _countof(user)) {
        wcscpy_s(user, _countof(user), L"unknown");
    }
    wchar_t fullTarget[MAX_PATH_LEN] = {0};
    DWORD gfp = targetPath ? GetFullPathNameW(targetPath, _countof(fullTarget), fullTarget, NULL) : 0;
    if (gfp == 0 || gfp >= _countof(fullTarget)) {
        wcsncpy_s(fullTarget, _countof(fullTarget), targetPath ? targetPath : L"", _TRUNCATE);
    }
    wchar_t safeCmd[64] = {0};
    wchar_t safeAct[64] = {0};
    wcsncpy_s(safeCmd, _countof(safeCmd), cmd ? cmd : L"cmdc", _TRUNCATE);
    wcsncpy_s(safeAct, _countof(safeAct), action ? action : L"DELETE", _TRUNCATE);
    SanitizeAuditField(user);
    SanitizeAuditField(safeCmd);
    SanitizeAuditField(safeAct);
    SanitizeAuditField(fullTarget);
    fwprintf(fp, L"[%04u-%02u-%02uT%02u:%02u:%02u] [user=%s] [cmd=%s] [action=%s] %s\n",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
             user, safeCmd, safeAct, fullTarget);
    fclose(fp);
}

static bool RemoveDirectoryRecursiveW(const wchar_t *dirPath);

bool CmdcRecycleFileOrDir(const wchar_t *path) {
    if (!path || !path[0]) return false;
    wchar_t dblNull[MAX_PATH_LEN + 2] = {0};
    DWORD gfp = GetFullPathNameW(path, MAX_PATH_LEN, dblNull, NULL);
    if (gfp == 0 || gfp >= MAX_PATH_LEN) {
        wcsncpy_s(dblNull, MAX_PATH_LEN, path, _TRUNCATE);
    }
    size_t len = wcslen(dblNull);
    dblNull[len] = L'\0';
    dblNull[len + 1] = L'\0';

    SHFILEOPSTRUCTW op;
    ZeroMemory(&op, sizeof(op));
    op.wFunc = FO_DELETE;
    op.pFrom = dblNull;
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    int rc = SHFileOperationW(&op);
    if (rc == 0 && !op.fAnyOperationsAborted && GetFileAttributesW(dblNull) == INVALID_FILE_ATTRIBUTES) {
        return true;
    }
    /* Fallback in headless/sandboxed environments without Shell Recycle Bin service */
    DWORD attr = GetFileAttributesW(dblNull);
    if (attr == INVALID_FILE_ATTRIBUTES) return false;
    if (attr & FILE_ATTRIBUTE_READONLY) {
        SetFileAttributesW(dblNull, attr & ~FILE_ATTRIBUTE_READONLY);
    }
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        return RemoveDirectoryRecursiveW(dblNull);
    }
    return DeleteFileW(dblNull) != FALSE;
}

static bool CheckOverwritePermission(const wchar_t *targetFile, bool promptOverwrite, bool noClobber,
                                     bool dryRun, bool *autoAll, bool *cancelled) {
    DWORD attr = GetFileAttributesW(targetFile);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return true;
    }
    if (noClobber) {
        return false;
    }
    if (promptOverwrite && !dryRun && !(autoAll && *autoAll)) {
        wprintf(L"Overwrite %s? [Y]es, [N]o, [A]ll, [C]ancel: ", targetFile);
        fflush(stdout);
        wchar_t ch = XdelReadChoice();
        if (ch == L'c' || ch == L'C' || ch == L'q' || ch == L'Q') {
            if (cancelled) *cancelled = true;
            return false;
        }
        if (ch == L'a' || ch == L'A') {
            if (autoAll) *autoAll = true;
            return true;
        }
        if (ch != L'y' && ch != L'Y') {
            return false;
        }
    }
    return true;
}

typedef struct {
    bool asciiMode;  /* /A: stop source at Ctrl+Z and append Ctrl+Z to destination */
    bool verify;     /* /V: compare destination with source after copying */
    bool confirm;    /* /C: ask before copying each file */
    bool restart;    /* /Z: retry failed copies */
    bool verbose;    /* cp -v: report each file copied */
    bool update;     /* cp -u: skip when the destination is at least as new as the source */
    bool noTargetDir; /* cp -T: destination is always the target file, never a directory */
} CopyOptions;

static CopyOptions g_CopyOpts;

/* True when the destination exists and its mtime is not older than the source's. */
static bool TimestampNotOlder(const wchar_t *src, const wchar_t *dst) {
    WIN32_FILE_ATTRIBUTE_DATA sa, da;
    if (!GetFileAttributesExW(src, GetFileExInfoStandard, &sa)) return false;
    if (!GetFileAttributesExW(dst, GetFileExInfoStandard, &da)) return false;
    return CompareFileTime(&sa.ftLastWriteTime, &da.ftLastWriteTime) <= 0;
}

/* cp -u: skip when the destination is at least as new as the source. */
static bool UnixUpdateSkips(const wchar_t *src, const wchar_t *dst) {
    return g_CopyOpts.update && TimestampNotOlder(src, dst);
}

static bool ConfirmCopy(const wchar_t *name) {
    if (!g_CopyOpts.confirm) return true;
    wprintf(L"Copy %s? [Y]es, [N]o: ", name);
    fflush(stdout);
    wchar_t ch = XdelReadChoice();
    return ch == L'y' || ch == L'Y';
}

static bool StreamTextCopy(const wchar_t *src, const wchar_t *dst) {
    FILE *in = NULL, *out = NULL;
    if (_wfopen_s(&in, src, L"rb") != 0 || !in) return false;
    if (_wfopen_s(&out, dst, L"wb") != 0 || !out) {
        fclose(in);
        return false;
    }
    unsigned char buf[8192];
    bool ok = true;
    bool stop = false;
    while (!stop) {
        size_t n = fread(buf, 1, sizeof(buf), in);
        if (n == 0) break;
        size_t w = n;
        for (size_t i = 0; i < n; i++) {
            if (buf[i] == 0x1A) { w = i; stop = true; break; }
        }
        if (w > 0 && fwrite(buf, 1, w, out) != w) { ok = false; break; }
    }
    if (ok && fputc(0x1A, out) == EOF) ok = false;
    if (fclose(out) != 0) ok = false;
    fclose(in);
    return ok;
}

static bool CompareFileBytes(const wchar_t *a, const wchar_t *b) {
    FILE *fa = NULL, *fb = NULL;
    if (_wfopen_s(&fa, a, L"rb") != 0 || !fa) return false;
    if (_wfopen_s(&fb, b, L"rb") != 0 || !fb) {
        fclose(fa);
        return false;
    }
    unsigned char ba[8192], bb[8192];
    bool equal = true;
    for (;;) {
        size_t na = fread(ba, 1, sizeof(ba), fa);
        size_t nb = fread(bb, 1, sizeof(bb), fb);
        if (na != nb || memcmp(ba, bb, na) != 0) { equal = false; break; }
        if (na == 0) break;
    }
    fclose(fa);
    fclose(fb);
    return equal;
}

static bool VerifyCopiedFile(const wchar_t *src, const wchar_t *dst) {
    if (!g_CopyOpts.asciiMode) return CompareFileBytes(src, dst);
    wchar_t tmpDir[MAX_PATH_LEN], tmp[MAX_PATH_LEN];
    if (!GetTempPathW(MAX_PATH_LEN, tmpDir) || !GetTempFileNameW(tmpDir, L"ccv", 0, tmp)) return false;
    bool ok = StreamTextCopy(src, tmp) && CompareFileBytes(tmp, dst);
    DeleteFileW(tmp);
    return ok;
}

static bool RemoveDirectoryRecursiveDepthW(const wchar_t *dirPath, int depth) {
    if (depth > 64) return false;
    DWORD rootAttr = GetFileAttributesW(dirPath);
    if (rootAttr != INVALID_FILE_ATTRIBUTES && (rootAttr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        if (rootAttr & FILE_ATTRIBUTE_READONLY) {
            SetFileAttributesW(dirPath, rootAttr & ~FILE_ATTRIBUTE_READONLY);
        }
        return RemoveDirectoryW(dirPath) != FALSE;
    }
    wchar_t searchPattern[MAX_PATH_LEN];
    if (swprintf_s(searchPattern, MAX_PATH_LEN, L"%s\\*", dirPath) < 0) return false;

    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(searchPattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) return false;

    bool ok = true;
    do {
        if (g_Interrupted) { ok = false; break; }
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        wchar_t childPath[MAX_PATH_LEN];
        if (swprintf_s(childPath, MAX_PATH_LEN, L"%s\\%s", dirPath, fd.cFileName) < 0) {
            ok = false;
            break;
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) {
            SetFileAttributesW(childPath, fd.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            /* Reparse point / junction: do not recurse into target, unlink only */
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!RemoveDirectoryW(childPath)) ok = false;
            } else {
                if (!DeleteFileW(childPath)) ok = false;
            }
        } else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!RemoveDirectoryRecursiveDepthW(childPath, depth + 1)) ok = false;
        } else {
            if (!DeleteFileW(childPath)) ok = false;
        }
    } while (FindNextFileW(hFind, &fd));

    FindClose(hFind);
    if (g_Interrupted) return false;
    DWORD dirAttr = GetFileAttributesW(dirPath);
    if (dirAttr != INVALID_FILE_ATTRIBUTES && (dirAttr & FILE_ATTRIBUTE_READONLY)) {
        SetFileAttributesW(dirPath, dirAttr & ~FILE_ATTRIBUTE_READONLY);
    }
    if (!RemoveDirectoryW(dirPath)) ok = false;
    return ok;
}

static bool RemoveDirectoryRecursiveW(const wchar_t *dirPath) {
    return RemoveDirectoryRecursiveDepthW(dirPath, 0);
}

static bool CreateDirectoryRecursiveW(const wchar_t *dirPath) {
    wchar_t temp[MAX_PATH_LEN];
    if (wcscpy_s(temp, MAX_PATH_LEN, dirPath) != 0) return false;
    size_t len = wcslen(temp);
    if (len == 0) return false;
    if (len > 1 && (temp[len - 1] == L'\\' || temp[len - 1] == L'/')) {
        temp[len - 1] = L'\0';
    }
    for (wchar_t *p = temp + 1; *p; p++) {
        if (*p == L'\\' || *p == L'/') {
            if (p > temp && p[-1] == L':') continue;
            wchar_t saved = *p;
            *p = L'\0';
            CreateDirectoryW(temp, NULL);
            *p = saved;
        }
    }
    if (CreateDirectoryW(temp, NULL)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

static bool ResolveDestinationPath(const wchar_t *src, const wchar_t *dst, wchar_t *outPath, size_t outSize) {
    DWORD attr = GetFileAttributesW(dst);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        const wchar_t *srcFileName = wcsrchr(src, L'\\');
        const wchar_t *fwdSlash = wcsrchr(src, L'/');
        if (fwdSlash > srcFileName) srcFileName = fwdSlash;
        srcFileName = srcFileName ? srcFileName + 1 : src;

        size_t dlen = wcslen(dst);
        if (dlen > 0 && (dst[dlen - 1] == L'\\' || dst[dlen - 1] == L'/')) {
            return swprintf_s(outPath, outSize, L"%s%s", dst, srcFileName) > 0;
        } else {
            return swprintf_s(outPath, outSize, L"%s\\%s", dst, srcFileName) > 0;
        }
    }
    return wcscpy_s(outPath, outSize, dst) == 0;
}

typedef struct TransferProgressContext {
    const wchar_t *verb;       /* L"Copying", L"Moving", L"Syncing" */
    const wchar_t *fileName;   /* Current file display name */
    size_t fileIndex;          /* 1-based current file index */
    size_t totalFiles;         /* Total files in batch */
    uint64_t baseDoneBytes;    /* Bytes completed in previous files */
    uint64_t grandTotalBytes;  /* Total bytes across all files in batch */
    uint64_t currentFileBytes; /* Size of current file */
    DWORD startTick;           /* GetTickCount() at start of batch */
    DWORD lastRenderTick;      /* Throttle in-place console updates */
    bool isTty;                /* Interactive console output */
    bool showProgress;         /* Whether progress display is enabled */
    bool renderedLine;         /* Whether an in-place line is active */
} TransferProgressContext;

static void FormatTransferBytes(uint64_t bytes, wchar_t *out, size_t outSize) {
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        swprintf_s(out, outSize, L"%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        swprintf_s(out, outSize, L"%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        swprintf_s(out, outSize, L"%.1f KB", (double)bytes / 1024.0);
    } else {
        swprintf_s(out, outSize, L"%llu B", (unsigned long long)bytes);
    }
}

static void RenderTransferProgress(TransferProgressContext *ctx, uint64_t fileDone, uint64_t fileTotal, bool isFinal) {
    if (!ctx || !ctx->showProgress) return;

    DWORD now = GetTickCount();
    if (!isFinal) {
        if (!ctx->isTty) return;
        if (ctx->lastRenderTick != 0 && (now - ctx->lastRenderTick) < 40) return;
    }
    ctx->lastRenderTick = now;

    uint64_t totalDone = ctx->baseDoneBytes + fileDone;
    uint64_t totalTarget = ctx->grandTotalBytes;
    if (totalTarget < ctx->baseDoneBytes + fileTotal) {
        totalTarget = ctx->baseDoneBytes + fileTotal;
    }
    if (isFinal && totalTarget > 0) {
        totalDone = (ctx->fileIndex >= ctx->totalFiles && ctx->grandTotalBytes > 0)
                    ? totalTarget
                    : (ctx->baseDoneBytes + fileTotal);
    }

    int pct = 100;
    if (totalTarget > 0) {
        pct = (int)((totalDone * 100ULL) / totalTarget);
        if (pct > 100) pct = 100;
        if (pct < 0) pct = 0;
    }

    const int barWidth = 26;
    int filled = (pct * barWidth) / 100;
    if (filled > barWidth) filled = barWidth;

    wchar_t bar[32];
    bar[0] = L'[';
    for (int i = 0; i < barWidth; i++) {
        bar[i + 1] = (i < filled) ? L'\x2588' : L'\x2591';
    }
    bar[barWidth + 1] = L']';
    bar[barWidth + 2] = L'\0';

    wchar_t doneStr[32], totalStr[32], rateStr[64];
    FormatTransferBytes(totalDone, doneStr, _countof(doneStr));
    FormatTransferBytes(totalTarget, totalStr, _countof(totalStr));

    DWORD elapsedMs = (now >= ctx->startTick) ? (now - ctx->startTick) : 0;
    if (isFinal && pct == 100) {
        swprintf_s(rateStr, _countof(rateStr), L"Done in %.1fs", (double)elapsedMs / 1000.0);
    } else if (elapsedMs > 50 && totalDone > 0) {
        double bytesPerSec = ((double)totalDone * 1000.0) / (double)elapsedMs;
        wchar_t spd[32];
        FormatTransferBytes((uint64_t)bytesPerSec, spd, _countof(spd));
        uint64_t remBytes = (totalTarget > totalDone) ? (totalTarget - totalDone) : 0;
        unsigned int etaSec = (bytesPerSec > 1.0) ? (unsigned int)((double)remBytes / bytesPerSec) : 0;
        swprintf_s(rateStr, _countof(rateStr), L"%s/s  ETA %02u:%02u", spd, etaSec / 60, etaSec % 60);
    } else {
        wcscpy_s(rateStr, _countof(rateStr), L"-- MB/s  ETA --:--");
    }

    if (ctx->isTty) {
        wprintf(L"\r  %s %3d%%  %s/%s  %-22s", bar, pct, doneStr, totalStr, rateStr);
        fflush(stdout);
        ctx->renderedLine = true;
        if (isFinal && ctx->fileIndex >= ctx->totalFiles) {
            wprintf(L"\n");
            ctx->renderedLine = false;
        }
    } else if (isFinal && ctx->fileIndex >= ctx->totalFiles) {
        wprintf(L"  %s %3d%%  %s/%s  %s\n", bar, pct, doneStr, totalStr, rateStr);
    }
}

static DWORD CALLBACK Win32TransferProgressRoutine(
    LARGE_INTEGER TotalFileSize,
    LARGE_INTEGER TotalBytesTransferred,
    LARGE_INTEGER StreamSize,
    LARGE_INTEGER StreamBytesTransferred,
    DWORD dwStreamNumber,
    DWORD dwCallbackReason,
    HANDLE hSourceFile,
    HANDLE hDestinationFile,
    LPVOID lpData) {
    (void)StreamSize;
    (void)StreamBytesTransferred;
    (void)dwStreamNumber;
    (void)dwCallbackReason;
    (void)hSourceFile;
    (void)hDestinationFile;

    if (g_Interrupted) return PROGRESS_CANCEL;
    TransferProgressContext *ctx = (TransferProgressContext *)lpData;
    if (ctx && ctx->showProgress) {
        uint64_t fTotal = (uint64_t)TotalFileSize.QuadPart;
        uint64_t fDone = (uint64_t)TotalBytesTransferred.QuadPart;
        ctx->currentFileBytes = fTotal;
        RenderTransferProgress(ctx, fDone, fTotal, false);
    }
    return PROGRESS_CONTINUE;
}

static uint64_t QuerySingleFileSize(const wchar_t *path) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &fad) &&
        !(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        ULARGE_INTEGER sz;
        sz.HighPart = fad.nFileSizeHigh;
        sz.LowPart = fad.nFileSizeLow;
        return sz.QuadPart;
    }
    return 0;
}

static void ScanDirectoryTransferTotals(const wchar_t *srcDir, size_t *pFiles, uint64_t *pBytes, int depth) {
    if (depth > 32 || g_Interrupted) return;
    wchar_t search[MAX_PATH_LEN];
    swprintf_s(search, MAX_PATH_LEN, L"%s\\*", srcDir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(search, &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (g_Interrupted) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            wchar_t sPath[MAX_PATH_LEN];
            swprintf_s(sPath, MAX_PATH_LEN, L"%s\\%s", srcDir, fd.cFileName);
            ScanDirectoryTransferTotals(sPath, pFiles, pBytes, depth + 1);
        } else {
            (*pFiles)++;
            ULARGE_INTEGER sz;
            sz.HighPart = fd.nFileSizeHigh;
            sz.LowPart = fd.nFileSizeLow;
            *pBytes += sz.QuadPart;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

/* Returns true when the file was copied (and verified, if requested). Reports failures. */
static bool CopyOneFile(const wchar_t *src, const wchar_t *dst, TransferProgressContext *progCtx) {
    bool ok = false;
    DWORD err = 0;
    if (g_CopyOpts.asciiMode) {
        ok = StreamTextCopy(src, dst);
        if (!ok) err = GetLastError();
    } else {
        int attempts = g_CopyOpts.restart ? 3 : 1;
        for (int a = 0; a < attempts && !ok && !g_Interrupted; a++) {
            BOOL cancelFlag = FALSE;
            ok = CopyFileExW(src, dst, Win32TransferProgressRoutine, progCtx, &cancelFlag, 0) != FALSE;
            if (!ok) err = GetLastError();
        }
    }
    if (ok && g_CopyOpts.verify && !VerifyCopiedFile(src, dst)) {
        wprintf(L"copy: verification failed for %s\n", dst);
        return false;
    }
    if (!ok) {
        wprintf(L"copy: cannot copy %s to %s (error %lu)\n", src, dst, (unsigned long)err);
    } else if (g_CopyOpts.verbose) {
        wprintf(L"%s -> %s\n", src, dst);
    }
    return ok;
}

static bool CopyDirectoryRecursive(const wchar_t *srcDir, const wchar_t *dstDir, size_t *pCopiedCount,
                                   TransferProgressContext *progCtx, bool promptOverwrite, bool noClobber,
                                   bool dryRun, bool *autoAll, bool *cancelled, int depth) {
    if (depth > 32 || g_Interrupted || (cancelled && *cancelled)) return false;
    if (!dryRun) {
        CreateDirectoryRecursiveW(dstDir);
    }
    wchar_t search[MAX_PATH_LEN];
    swprintf_s(search, MAX_PATH_LEN, L"%s\\*", srcDir);

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(search, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;

    bool allOk = true;
    do {
        if (g_Interrupted || (cancelled && *cancelled)) { allOk = false; break; }
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        wchar_t sPath[MAX_PATH_LEN], dPath[MAX_PATH_LEN];
        swprintf_s(sPath, MAX_PATH_LEN, L"%s\\%s", srcDir, fd.cFileName);
        swprintf_s(dPath, MAX_PATH_LEN, L"%s\\%s", dstDir, fd.cFileName);

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            /* Skip descending into directory junctions to prevent circular link loops */
            continue;
        } else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!CopyDirectoryRecursive(sPath, dPath, pCopiedCount, progCtx, promptOverwrite, noClobber, dryRun, autoAll, cancelled, depth + 1)) allOk = false;
        } else {
            if (UnixUpdateSkips(sPath, dPath)) continue;
            if (!CheckOverwritePermission(dPath, promptOverwrite, noClobber, dryRun, autoAll, cancelled)) {
                if (cancelled && *cancelled) { allOk = false; break; }
                continue;
            }
            if (dryRun) {
                wprintf(L"  [DRY-RUN] Would copy: %s -> %s\n", sPath, dPath);
                if (pCopiedCount) (*pCopiedCount)++;
                continue;
            }
            if (!ConfirmCopy(sPath)) continue;
            ULARGE_INTEGER fsz;
            fsz.HighPart = fd.nFileSizeHigh;
            fsz.LowPart = fd.nFileSizeLow;
            if (progCtx) {
                progCtx->fileIndex++;
                progCtx->fileName = fd.cFileName;
                progCtx->currentFileBytes = fsz.QuadPart;
                if (progCtx->showProgress && progCtx->isTty) {
                    if (progCtx->renderedLine) { wprintf(L"\r%-76s\r", L""); progCtx->renderedLine = false; }
                    wprintf(L"  Copying %s (%zu/%zu)\n", fd.cFileName, progCtx->fileIndex, progCtx->totalFiles);
                }
            }
            if (CopyOneFile(sPath, dPath, progCtx)) {
                if (pCopiedCount) (*pCopiedCount)++;
                if (progCtx) {
                    RenderTransferProgress(progCtx, fsz.QuadPart, fsz.QuadPart, true);
                    progCtx->baseDoneBytes += fsz.QuadPart;
                }
            } else {
                allOk = false;
            }
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);
    return allOk;
}

int Builtin_Cd(wchar_t *path) {
    if (!path || wcslen(path) == 0) {
        wchar_t cur[MAX_PATH_LEN];
        if (!GetCurrentDirectoryW(MAX_PATH_LEN, cur)) return 1;
        wprintf(L"%s\n", cur);
        return 0;
    }
    wchar_t *p = TrimWhitespace(path);
    if (!*p) {
        wchar_t cur[MAX_PATH_LEN];
        if (!GetCurrentDirectoryW(MAX_PATH_LEN, cur)) return 1;
        wprintf(L"%s\n", cur);
        return 0;
    }
    bool hasD = false;
    if ((_wcsnicmp(p, L"/d ", 3) == 0 || _wcsnicmp(p, L"-d ", 3) == 0 ||
         _wcsnicmp(p, L"/d\t", 3) == 0 || _wcsnicmp(p, L"-d\t", 3) == 0)) {
        hasD = true;
        p = TrimWhitespace(p + 3);
        if (!*p) {
            wprintf(L"The filename, directory name, or volume label syntax is incorrect.\n");
            return 1;
        }
    }
    wchar_t normBuf[MAX_PATH_LEN] = {0};
    NormalizePosixPath(p, normBuf, _countof(normBuf));
    if (normBuf[0]) {
        p = normBuf;
    }
    wchar_t target[MAX_PATH_LEN];
    if (!ParseSinglePath(p, target, MAX_PATH_LEN)) {
        wprintf(L"The system cannot find the path specified.\n");
        return 1;
    }
    /* Check for trailing /d or -d switch */
    size_t tLen = wcslen(target);
    if (!hasD && tLen >= 3 && iswspace(target[tLen - 3]) && (target[tLen - 2] == L'/' || target[tLen - 2] == L'-') && towlower(target[tLen - 1]) == L'd') {
        hasD = true;
        target[tLen - 3] = L'\0';
        TrimWhitespace(target);
    }
    /* Normalize bare drive letter e.g. C: -> C:\ (or previously saved directory on drive C:) */
    if (iswalpha(target[0]) && target[1] == L':' && target[2] == L'\0') {
        wchar_t driveEnv[8] = { L'=', (wchar_t)towupper(target[0]), L':', L'\0' };
        wchar_t driveDir[MAX_PATH_LEN] = {0};
        if (GetEnvironmentVariableW(driveEnv, driveDir, MAX_PATH_LEN) > 0 && driveDir[0]) {
            wcscpy_s(target, _countof(target), driveDir);
        } else {
            target[2] = L'\\';
            target[3] = L'\0';
        }
    }
    if ((target[0] == L'\\' || target[0] == L'/') && target[1] != L'\\') {
        wchar_t cur[MAX_PATH_LEN];
        if (GetCurrentDirectoryW(MAX_PATH_LEN, cur) && cur[1] == L':') {
            wchar_t resolved[MAX_PATH_LEN];
            swprintf_s(resolved, _countof(resolved), L"%c:%s", cur[0], target);
            wcscpy_s(target, _countof(target), resolved);
        }
    }
    if (!SetCurrentDirectoryW(target)) {
        DWORD err = GetLastError();
        if (err == ERROR_ACCESS_DENIED) {
            wprintf(L"Access is denied.\n");
        } else {
            wprintf(L"The system cannot find the path specified.\n");
        }
        return 1;
    }
    if (iswalpha(target[0]) && target[1] == L':') {
        wchar_t driveEnv[8] = { L'=', (wchar_t)towupper(target[0]), L':', L'\0' };
        wchar_t fullTgt[MAX_PATH_LEN] = {0};
        if (GetCurrentDirectoryW(MAX_PATH_LEN, fullTgt)) {
            SetEnvironmentVariableW(driveEnv, fullTgt);
        }
    }
    return 0;
}

int Builtin_Pwd(void) {
    return Builtin_Cd(L"");
}

static void FormatNumberWithCommas(uint64_t val, wchar_t *out, size_t outLen) {
    wchar_t raw[32];
    swprintf_s(raw, _countof(raw), L"%llu", (unsigned long long)val);
    size_t len = wcslen(raw);
    size_t commaCount = (len > 0) ? (len - 1) / 3 : 0;
    size_t totalLen = len + commaCount;
    if (totalLen >= outLen) {
        wcscpy_s(out, outLen, raw);
        return;
    }
    out[totalLen] = L'\0';
    size_t r = len;
    size_t w = totalLen;
    size_t digits = 0;
    while (r > 0) {
        if (digits > 0 && digits % 3 == 0) {
            out[--w] = L',';
        }
        out[--w] = raw[--r];
        digits++;
    }
}

static int GetConsoleWidth(void) {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut != INVALID_HANDLE_VALUE && hOut != NULL) {
        CONSOLE_SCREEN_BUFFER_INFO csbi;
        if (GetConsoleScreenBufferInfo(hOut, &csbi)) {
            int w = csbi.srWindow.Right - csbi.srWindow.Left + 1;
            if (w >= 40 && w <= 500) return w;
        }
    }
    return 80;
}

static int GetConsoleHeight(void) {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut != INVALID_HANDLE_VALUE && hOut != NULL) {
        CONSOLE_SCREEN_BUFFER_INFO csbi;
        if (GetConsoleScreenBufferInfo(hOut, &csbi)) {
            int h = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
            if (h >= 10 && h <= 500) return h;
        }
    }
    return 25;
}

typedef struct DirPager {
    bool enabled;
    int screenHeight;
    int linesPrinted;
} DirPager;

static bool DirPagerLine(DirPager *pager) {
    if (!pager || !pager->enabled) return true;
    pager->linesPrinted++;
    if (pager->linesPrinted >= pager->screenHeight - 1) {
        wprintf(L"Press any key to continue . . . ");
        fflush(stdout);
        int ch = _getwch();
        if (ch == 0 || ch == 0xE0) {
            _getwch();
        }
        wprintf(L"\n");
        if (ch == 3 || ch == 27 || ch == 'q' || ch == 'Q') {
            return false;
        }
        pager->linesPrinted = 0;
    }
    return true;
}

/* Reads a security descriptor for the given parts; the caller frees the result. */
static PSECURITY_DESCRIPTOR LsReadSecurity(const wchar_t *fullPath, SECURITY_INFORMATION info) {
    DWORD needed = 0;
    GetFileSecurityW(fullPath, info, NULL, 0, &needed);
    if (needed == 0) return NULL;
    PSECURITY_DESCRIPTOR pSD = malloc(needed);
    if (!pSD) return NULL;
    if (!GetFileSecurityW(fullPath, info, pSD, needed, &needed)) {
        free(pSD);
        return NULL;
    }
    return pSD;
}

/* Owner or primary group of a file; numeric uses the SID string instead of the account name. */
static void QueryFileOwnerEx(const wchar_t *fullPath, bool group, bool numeric, wchar_t *outOwner, size_t maxLen) {
    outOwner[0] = L'\0';
    PSECURITY_DESCRIPTOR pSD = LsReadSecurity(fullPath, group ? GROUP_SECURITY_INFORMATION : OWNER_SECURITY_INFORMATION);
    if (pSD) {
        PSID pSid = NULL;
        BOOL defaulted = FALSE;
        BOOL have = group ? GetSecurityDescriptorGroup(pSD, &pSid, &defaulted)
                          : GetSecurityDescriptorOwner(pSD, &pSid, &defaulted);
        if (have && pSid) {
            if (numeric) {
                LPWSTR sidStr = NULL;
                if (ConvertSidToStringSidW(pSid, &sidStr)) {
                    wcsncpy(outOwner, sidStr, maxLen - 1);
                    outOwner[maxLen - 1] = L'\0';
                    LocalFree(sidStr);
                }
            } else {
                wchar_t name[128] = {0};
                wchar_t domain[128] = {0};
                DWORD nameLen = _countof(name);
                DWORD domainLen = _countof(domain);
                SID_NAME_USE sidType;
                if (LookupAccountSidW(NULL, pSid, name, &nameLen, domain, &domainLen, &sidType)) {
                    if (domain[0] != L'\0') {
                        _snwprintf(outOwner, maxLen, L"%s\\%s", domain, name);
                        outOwner[maxLen - 1] = L'\0';
                    } else {
                        wcsncpy(outOwner, name, maxLen - 1);
                        outOwner[maxLen - 1] = L'\0';
                    }
                }
            }
        }
        free(pSD);
    }
    if (outOwner[0] == L'\0') {
        wcsncpy(outOwner, L"...", maxLen - 1);
        outOwner[maxLen - 1] = L'\0';
    }
}

static void QueryFileOwner(const wchar_t *fullPath, wchar_t *outOwner, size_t maxLen) {
    QueryFileOwnerEx(fullPath, false, false, outOwner, maxLen);
}

typedef enum _CMDC_STREAM_INFO_LEVELS {
    CmdcFindStreamInfoStandard = 0
} CMDC_STREAM_INFO_LEVELS;

typedef struct _CMDC_WIN32_FIND_STREAM_DATA {
    LARGE_INTEGER StreamSize;
    WCHAR cStreamName[MAX_PATH + 36];
} CMDC_WIN32_FIND_STREAM_DATA;

typedef HANDLE (WINAPI *pfnFindFirstStreamW)(LPCWSTR, CMDC_STREAM_INFO_LEVELS, LPVOID, DWORD);
typedef BOOL (WINAPI *pfnFindNextStreamW)(HANDLE, LPVOID);

static pfnFindFirstStreamW s_pfnFindFirstStreamW = NULL;
static pfnFindNextStreamW s_pfnFindNextStreamW = NULL;
static bool s_streamsInitialized = false;

static void InitStreamAPIs(void) {
    if (!s_streamsInitialized) {
        HMODULE hKernel = GetModuleHandleW(L"kernel32.dll");
        if (hKernel) {
            s_pfnFindFirstStreamW = (pfnFindFirstStreamW)GetProcAddress(hKernel, "FindFirstStreamW");
            s_pfnFindNextStreamW = (pfnFindNextStreamW)GetProcAddress(hKernel, "FindNextStreamW");
        }
        s_streamsInitialized = true;
    }
}

typedef struct DirEntry {
    wchar_t name[MAX_PATH_LEN];
    wchar_t shortName[16];
    DWORD attributes;
    ULARGE_INTEGER fileSize;
    FILETIME displayTime;
    wchar_t owner[128];
} DirEntry;

typedef struct DirOptions {
    bool bareFormat;
    bool wideFormat;
    bool recursive;
    bool lowercase;
    bool showHidden;
    bool filterDirsOnly;
    bool filterFilesOnly;
    bool filterReadOnly;
    bool filterNotReadOnly;
    bool filterSystem;
    bool filterNotSystem;
    bool sortActive;
    bool sortGroupDirs;
    bool sortReverse;
    wchar_t sortKey; /* 'N', 'S', 'E', 'D' */
    wchar_t timeField; /* 'W', 'C', 'A' */
    bool showOwner; /* /Q */
    bool showStreams; /* /R */
    bool paginate; /* /P */
    bool shortNames; /* /X */
    bool noThousands; /* /-C */
} DirOptions;

static void FormatDirNumber(const DirOptions *opts, uint64_t val, wchar_t *out, size_t outLen) {
    if (opts && opts->noThousands) {
        swprintf_s(out, outLen, L"%llu", (unsigned long long)val);
    } else {
        FormatNumberWithCommas(val, out, outLen);
    }
}

static DirOptions *s_CurrentDirOpts = NULL;

static int CompareDirEntries(const void *a, const void *b) {
    const DirEntry *ea = (const DirEntry *)a;
    const DirEntry *eb = (const DirEntry *)b;
    DirOptions *opts = s_CurrentDirOpts;
    if (!opts) return 0;

    bool aIsDir = (ea->attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    bool bIsDir = (eb->attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

    bool aIsDot = (wcscmp(ea->name, L".") == 0 || wcscmp(ea->name, L"..") == 0);
    bool bIsDot = (wcscmp(eb->name, L".") == 0 || wcscmp(eb->name, L"..") == 0);
    if (aIsDot && !bIsDot) return -1;
    if (!aIsDot && bIsDot) return 1;
    if (aIsDot && bIsDot) return _wcsicmp(ea->name, eb->name);

    if (opts->sortGroupDirs) {
        if (aIsDir && !bIsDir) return -1;
        if (!aIsDir && bIsDir) return 1;
    }

    int cmp = 0;
    switch (opts->sortKey) {
        case L'S': {
            if (ea->fileSize.QuadPart < eb->fileSize.QuadPart) cmp = -1;
            else if (ea->fileSize.QuadPart > eb->fileSize.QuadPart) cmp = 1;
            else cmp = _wcsicmp(ea->name, eb->name);
            break;
        }
        case L'E': {
            const wchar_t *extA = wcsrchr(ea->name, L'.');
            const wchar_t *extB = wcsrchr(eb->name, L'.');
            if (!extA) extA = L"";
            if (!extB) extB = L"";
            cmp = _wcsicmp(extA, extB);
            if (cmp == 0) cmp = _wcsicmp(ea->name, eb->name);
            break;
        }
        case L'D': {
            LONG res = CompareFileTime(&ea->displayTime, &eb->displayTime);
            if (res < 0) cmp = -1;
            else if (res > 0) cmp = 1;
            else cmp = _wcsicmp(ea->name, eb->name);
            break;
        }
        case L'N':
        default: {
            cmp = _wcsicmp(ea->name, eb->name);
            break;
        }
    }

    if (opts->sortReverse) {
        cmp = -cmp;
    }
    return cmp;
}

static bool DirEntryMatchesFilter(const WIN32_FIND_DATAW *pFd, const DirOptions *opts) {
    bool isDot = (wcscmp(pFd->cFileName, L".") == 0 || wcscmp(pFd->cFileName, L"..") == 0);
    bool isDir = (pFd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    bool isHidden = (pFd->dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0 || (!isDot && pFd->cFileName[0] == L'.');
    bool isSys = (pFd->dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) != 0;
    bool isRO = (pFd->dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;

    if (opts->bareFormat && isDot) return false;

    if (opts->filterDirsOnly && !isDir) return false;
    if (opts->filterFilesOnly && isDir) return false;

    if (opts->filterReadOnly && !isRO) return false;
    if (opts->filterNotReadOnly && isRO) return false;

    if (opts->filterSystem && !isSys) return false;
    if (opts->filterNotSystem && isSys) return false;

    if (!opts->showHidden && isHidden) return false;

    return true;
}

static void PrintVolumeHeader(const wchar_t *displayDir, DirPager *pager) {
    if (displayDir[0] && displayDir[1] == L':') {
        wchar_t root[4] = { (wchar_t)towupper(displayDir[0]), L':', L'\\', L'\0' };
        wchar_t volName[MAX_PATH] = {0};
        DWORD volSerial = 0;
        if (GetVolumeInformationW(root, volName, _countof(volName), &volSerial, NULL, NULL, NULL, 0)) {
            if (volName[0]) {
                wprintf(L" Volume in drive %c is %s\n", root[0], volName);
            } else {
                wprintf(L" Volume in drive %c has no label.\n", root[0]);
            }
            DirPagerLine(pager);
            wprintf(L" Volume Serial Number is %04X-%04X\n\n",
                    (unsigned int)((volSerial >> 16) & 0xFFFF),
                    (unsigned int)(volSerial & 0xFFFF));
            DirPagerLine(pager);
            DirPagerLine(pager);
        }
    }
}

static bool PrintWideEntries(const DirEntry *entries, size_t count, bool lowercase, DirPager *pager) {
    size_t maxLen = 0;
    for (size_t i = 0; i < count; i++) {
        size_t l = wcslen(entries[i].name);
        if ((entries[i].attributes & FILE_ATTRIBUTE_DIRECTORY) &&
            wcscmp(entries[i].name, L".") != 0 && wcscmp(entries[i].name, L"..") != 0) {
            l += 2;
        }
        if (l > maxLen) maxLen = l;
    }
    size_t colWidth = maxLen + 2;
    if (colWidth < 16) colWidth = 16;
    int screenWidth = GetConsoleWidth();
    int cols = screenWidth / (int)colWidth;
    if (cols < 1) cols = 1;
    if (cols > 5) cols = 5;

    int curCol = 0;
    for (size_t i = 0; i < count; i++) {
        wchar_t formatted[MAX_PATH_LEN];
        bool isDir = (entries[i].attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        bool isDot = (wcscmp(entries[i].name, L".") == 0 || wcscmp(entries[i].name, L"..") == 0);
        if (isDir && !isDot) {
            swprintf_s(formatted, _countof(formatted), L"[%s]", entries[i].name);
        } else {
            wcscpy_s(formatted, _countof(formatted), entries[i].name);
        }
        if (lowercase) {
            for (wchar_t *p = formatted; *p; p++) *p = (wchar_t)towlower(*p);
        }

        wprintf(L"%-*s", (int)colWidth, formatted);
        curCol++;
        if (curCol >= cols) {
            wprintf(L"\n");
            if (!DirPagerLine(pager)) return false;
            curCol = 0;
        }
    }
    if (curCol > 0) {
        wprintf(L"\n");
        if (!DirPagerLine(pager)) return false;
    }
    return true;
}

static bool ProcessOneDirectory(const wchar_t *dir, const wchar_t *pattern, const DirOptions *opts,
                                ULARGE_INTEGER *pTotalFiles, ULARGE_INTEGER *pTotalBytes,
                                ULARGE_INTEGER *pTotalDirs, bool isRecursive, DirPager *pager) {
    wchar_t searchPath[MAX_PATH_LEN];
    swprintf_s(searchPath, _countof(searchPath), L"%s\\%s", dir, pattern);

    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(searchPath, &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        if (!isRecursive) {
            fwprintf(stderr, L"File Not Found.\n");
            return false;
        }
        return true;
    }

    size_t entryCap = 64;
    size_t entryCount = 0;
    DirEntry *entries = (DirEntry *)calloc(entryCap, sizeof(DirEntry));
    if (!entries) {
        FindClose(hFind);
        return false;
    }

    do {
        if (!DirEntryMatchesFilter(&fd, opts)) continue;

        if (entryCount >= entryCap) {
            size_t newCap = entryCap * 2;
            DirEntry *newEntries = (DirEntry *)realloc(entries, newCap * sizeof(DirEntry));
            if (!newEntries) break;
            entries = newEntries;
            entryCap = newCap;
        }

        wcscpy_s(entries[entryCount].name, _countof(entries[entryCount].name), fd.cFileName);
        wcscpy_s(entries[entryCount].shortName, _countof(entries[entryCount].shortName), fd.cAlternateFileName);
        entries[entryCount].attributes = fd.dwFileAttributes;
        entries[entryCount].fileSize.LowPart = fd.nFileSizeLow;
        entries[entryCount].fileSize.HighPart = fd.nFileSizeHigh;

        if (opts->timeField == L'C') {
            entries[entryCount].displayTime = fd.ftCreationTime;
        } else if (opts->timeField == L'A') {
            entries[entryCount].displayTime = fd.ftLastAccessTime;
        } else {
            entries[entryCount].displayTime = fd.ftLastWriteTime;
        }

        if (opts->showOwner) {
            wchar_t itemPath[MAX_PATH_LEN];
            size_t dLen = wcslen(dir);
            if (dLen > 0 && (dir[dLen - 1] == L'\\' || dir[dLen - 1] == L'/')) {
                swprintf_s(itemPath, _countof(itemPath), L"%s%s", dir, fd.cFileName);
            } else {
                swprintf_s(itemPath, _countof(itemPath), L"%s\\%s", dir, fd.cFileName);
            }
            QueryFileOwner(itemPath, entries[entryCount].owner, _countof(entries[entryCount].owner));
        }

        entryCount++;
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    if (opts->sortActive && entryCount > 1) {
        s_CurrentDirOpts = (DirOptions *)opts;
        qsort(entries, entryCount, sizeof(DirEntry), CompareDirEntries);
    }

    if (opts->bareFormat) {
        for (size_t i = 0; i < entryCount; i++) {
            wchar_t displayName[MAX_PATH_LEN];
            if (opts->recursive) {
                swprintf_s(displayName, _countof(displayName), L"%s\\%s", dir, entries[i].name);
            } else {
                wcscpy_s(displayName, _countof(displayName), entries[i].name);
            }
            if (opts->lowercase) {
                for (wchar_t *p = displayName; *p; p++) *p = (wchar_t)towlower(*p);
            }
            wprintf(L"%s\n", displayName);
            if (!DirPagerLine(pager)) {
                free(entries);
                return false;
            }

            if (entries[i].attributes & FILE_ATTRIBUTE_DIRECTORY) {
                pTotalDirs->QuadPart++;
            } else {
                pTotalFiles->QuadPart++;
                pTotalBytes->QuadPart += entries[i].fileSize.QuadPart;
            }
        }
        free(entries);
        return true;
    }

    /* Normal or wide format output */
    if (!isRecursive || entryCount > 0) {
        wprintf(L" Directory of %s\n\n", dir);
        if (!DirPagerLine(pager) || !DirPagerLine(pager)) {
            free(entries);
            return false;
        }

        DWORD localFiles = 0;
        DWORD localDirs = 0;
        ULARGE_INTEGER localBytes = {0};

        if (opts->wideFormat) {
            if (!PrintWideEntries(entries, entryCount, opts->lowercase, pager)) {
                free(entries);
                return false;
            }
            for (size_t i = 0; i < entryCount; i++) {
                if (entries[i].attributes & FILE_ATTRIBUTE_DIRECTORY) {
                    localDirs++;
                    pTotalDirs->QuadPart++;
                } else {
                    localFiles++;
                    localBytes.QuadPart += entries[i].fileSize.QuadPart;
                    pTotalFiles->QuadPart++;
                    pTotalBytes->QuadPart += entries[i].fileSize.QuadPart;
                }
            }
        } else {
            for (size_t i = 0; i < entryCount; i++) {
                FILETIME localFt;
                SYSTEMTIME st = {0};
                if (FileTimeToLocalFileTime(&entries[i].displayTime, &localFt)) {
                    FileTimeToSystemTime(&localFt, &st);
                } else {
                    FileTimeToSystemTime(&entries[i].displayTime, &st);
                }

                wprintf(L"%02d/%02d/%04d  %02d:%02d %s    ",
                        st.wMonth, st.wDay, st.wYear,
                        (st.wHour % 12 == 0) ? 12 : st.wHour % 12,
                        st.wMinute,
                        (st.wHour >= 12) ? L"PM" : L"AM");

                if (entries[i].attributes & FILE_ATTRIBUTE_DIRECTORY) {
                    wprintf(L"<DIR>          ");
                    localDirs++;
                    pTotalDirs->QuadPart++;
                } else {
                    wchar_t szStr[32] = {0};
                    FormatDirNumber(opts, entries[i].fileSize.QuadPart, szStr, _countof(szStr));
                    wprintf(L"%14s ", szStr);
                    localFiles++;
                    localBytes.QuadPart += entries[i].fileSize.QuadPart;
                    pTotalFiles->QuadPart++;
                    pTotalBytes->QuadPart += entries[i].fileSize.QuadPart;
                }

                if (opts->showOwner) {
                    wprintf(L"%-22ls ", entries[i].owner);
                }

                wchar_t outName[MAX_PATH_LEN];
                if (opts->shortNames) {
                    /* Fall back to the long name when no 8.3 alias exists */
                    wcscpy_s(outName, _countof(outName),
                             entries[i].shortName[0] ? entries[i].shortName : entries[i].name);
                    wprintf(L"%-12s ", outName);
                }
                wcscpy_s(outName, _countof(outName), entries[i].name);
                if (opts->lowercase) {
                    for (wchar_t *p = outName; *p; p++) *p = (wchar_t)towlower(*p);
                }
                wprintf(L"%s\n", outName);

                if (!DirPagerLine(pager)) {
                    free(entries);
                    return false;
                }

                if (opts->showStreams) {
                    InitStreamAPIs();
                    if (s_pfnFindFirstStreamW && s_pfnFindNextStreamW) {
                        wchar_t fullFilePath[MAX_PATH_LEN];
                        size_t dLen = wcslen(dir);
                        if (dLen > 0 && (dir[dLen - 1] == L'\\' || dir[dLen - 1] == L'/')) {
                            swprintf_s(fullFilePath, _countof(fullFilePath), L"%s%s", dir, entries[i].name);
                        } else {
                            swprintf_s(fullFilePath, _countof(fullFilePath), L"%s\\%s", dir, entries[i].name);
                        }

                        CMDC_WIN32_FIND_STREAM_DATA streamData;
                        ZeroMemory(&streamData, sizeof(streamData));
                        HANDLE hFindStream = s_pfnFindFirstStreamW(fullFilePath, CmdcFindStreamInfoStandard, &streamData, 0);
                        if (hFindStream != INVALID_HANDLE_VALUE) {
                            do {
                                if (_wcsicmp(streamData.cStreamName, L"::$DATA") == 0) continue;
                                wchar_t szStreamSize[32] = {0};
                                FormatNumberWithCommas(streamData.StreamSize.QuadPart, szStreamSize, _countof(szStreamSize));

                                wprintf(L"                        %14s ", szStreamSize);
                                if (opts->showOwner) {
                                    wprintf(L"                       ");
                                }
                                wprintf(L"%s%s\n", outName, streamData.cStreamName);

                                if (!DirPagerLine(pager)) {
                                    FindClose(hFindStream);
                                    free(entries);
                                    return false;
                                }
                            } while (s_pfnFindNextStreamW(hFindStream, &streamData));
                            FindClose(hFindStream);
                        }
                    }
                }
            }
        }

        wchar_t totalStr[32] = {0};
        FormatDirNumber(opts, localBytes.QuadPart, totalStr, _countof(totalStr));
        wprintf(L"%16lu File(s) %14s bytes\n", localFiles, totalStr);
        if (!DirPagerLine(pager)) {
            free(entries);
            return false;
        }

        ULARGE_INTEGER freeBytesAvail = {0}, totalSpace = {0}, totalFree = {0};
        BOOL gotFree = GetDiskFreeSpaceExW(dir, &freeBytesAvail, &totalSpace, &totalFree);
        if (!gotFree) gotFree = GetDiskFreeSpaceExW(NULL, &freeBytesAvail, &totalSpace, &totalFree);
        if (gotFree) {
            wchar_t freeStr[32] = {0};
            FormatNumberWithCommas(freeBytesAvail.QuadPart, freeStr, _countof(freeStr));
            wprintf(L"%16lu Dir(s)  %14s bytes free\n\n", localDirs, freeStr);
        } else {
            wprintf(L"%16lu Dir(s)\n\n", localDirs);
        }
        if (!DirPagerLine(pager) || !DirPagerLine(pager)) {
            free(entries);
            return false;
        }
    }

    free(entries);
    return true;
}

static void DirWalkRecursive(const wchar_t *dir, const wchar_t *pattern, const DirOptions *opts,
                             ULARGE_INTEGER *pTotalFiles, ULARGE_INTEGER *pTotalBytes,
                             ULARGE_INTEGER *pTotalDirs, int depth, DirPager *pager) {
    if (depth > 64 || g_Interrupted) return;

    if (!ProcessOneDirectory(dir, pattern, opts, pTotalFiles, pTotalBytes, pTotalDirs, true, pager)) {
        return;
    }

    wchar_t subSearch[MAX_PATH_LEN];
    swprintf_s(subSearch, _countof(subSearch), L"%s\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(subSearch, &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (g_Interrupted) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (!opts->showHidden && ((fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) || fd.cFileName[0] == L'.')) continue;

        wchar_t nextDir[MAX_PATH_LEN];
        swprintf_s(nextDir, _countof(nextDir), L"%s\\%s", dir, fd.cFileName);
        DirWalkRecursive(nextDir, pattern, opts, pTotalFiles, pTotalBytes, pTotalDirs, depth + 1, pager);
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

int Builtin_Dir(wchar_t *target) {
    DirOptions opts;
    ZeroMemory(&opts, sizeof(opts));

    wchar_t rawTarget[MAX_PATH_LEN] = {0};
    wchar_t token[MAX_PATH_LEN];
    wchar_t *cursor = target;

    while (ReadTokenEx(&cursor, token, MAX_PATH_LEN, true)) {
        if (token[0] == L'/' || token[0] == L'-') {
            const wchar_t *f = token + 1;
            if (_wcsicmp(f, L"?") == 0 || _wcsicmp(f, L"-help") == 0 || _wcsicmp(f, L"help") == 0) {
                wprintf(L"Displays a list of files and subdirectories in a directory.\n\n");
                wprintf(L"DIR [drive:][path][filename] [/A[[:]attributes]] [/B] [/L] [/O[[:]sortorder]]\n");
                wprintf(L"    [/P] [/Q] [/R] [/S] [/T[[:]timefield]] [/W] [/X] [/C] [/-C]\n\n");
                wprintf(L"  [drive:][path][filename]\n");
                wprintf(L"              Specifies drive, directory, and/or files to list.\n\n");
                wprintf(L"  /A          Displays files with specified attributes.\n");
                wprintf(L"              attributes   D  Directories          R  Read-only files\n");
                wprintf(L"                           H  Hidden files         S  System files\n");
                wprintf(L"                           -  Prefix meaning not\n");
                wprintf(L"  /B          Uses bare format (no heading information or summary).\n");
                wprintf(L"  /L          Uses lowercase.\n");
                wprintf(L"  /O          List by files in sorted order.\n");
                wprintf(L"              sortorder    N  By name (alphabetic)       S  By size (smallest first)\n");
                wprintf(L"                           E  By extension (alphabetic)  D  By date/time (oldest first)\n");
                wprintf(L"                           G  Group directories first    -  Prefix to reverse order\n");
                wprintf(L"  /P          Pauses after each screenful of information.\n");
                wprintf(L"  /Q          Display the owner of the file.\n");
                wprintf(L"  /R          Display alternate data streams of the file.\n");
                wprintf(L"  /S          Displays files in specified directory and all subdirectories.\n");
                wprintf(L"  /T          Controls which time field displayed or used for sorting\n");
                wprintf(L"              timefield    C  Creation\n");
                wprintf(L"                           A  Last Access\n");
                wprintf(L"                           W  Last Written (default)\n");
                wprintf(L"  /W          Uses wide list format.\n");
                return 0;
            }
            if (_wcsicmp(f, L"b") == 0) {
                opts.bareFormat = true;
                continue;
            }
            if (_wcsicmp(f, L"w") == 0) {
                opts.wideFormat = true;
                continue;
            }
            if (_wcsicmp(f, L"s") == 0) {
                opts.recursive = true;
                continue;
            }
            if (_wcsicmp(f, L"l") == 0) {
                opts.lowercase = true;
                continue;
            }
            if (_wcsicmp(f, L"q") == 0) {
                opts.showOwner = true;
                continue;
            }
            if (_wcsicmp(f, L"r") == 0) {
                opts.showStreams = true;
                continue;
            }
            if (_wcsicmp(f, L"p") == 0) {
                opts.paginate = true;
                continue;
            }
            if (_wcsicmp(f, L"x") == 0) {
                opts.shortNames = true;
                continue;
            }
            if (_wcsicmp(f, L"c") == 0) {
                opts.noThousands = false;
                continue;
            }
            if (_wcsicmp(f, L"-c") == 0) {
                opts.noThousands = true;
                continue;
            }
            if (_wcsicmp(f, L"n") == 0 || _wcsicmp(f, L"4") == 0) {
                continue;
            }
            if (f[0] == L't' || f[0] == L'T') {
                const wchar_t *p = f + 1;
                if (*p == L':') p++;
                if (*p) {
                    opts.timeField = (wchar_t)towupper(*p);
                } else {
                    opts.timeField = L'W';
                }
                continue;
            }
            if (f[0] == L'h' || f[0] == L'H' || _wcsicmp(f, L"-hidden") == 0) {
                opts.showHidden = true;
                continue;
            }
            if (f[0] == L'a' || f[0] == L'A') {
                const wchar_t *p = f + 1;
                if (*p == L':') p++;
                if (!*p) {
                    opts.showHidden = true;
                } else {
                    while (*p) {
                        bool negate = false;
                        if (*p == L'-') {
                            negate = true;
                            p++;
                            if (!*p) break;
                        }
                        wchar_t attrChar = (wchar_t)towupper(*p);
                        if (attrChar == L'D') {
                            if (negate) opts.filterFilesOnly = true;
                            else opts.filterDirsOnly = true;
                        } else if (attrChar == L'H') {
                            if (negate) opts.showHidden = false;
                            else opts.showHidden = true;
                        } else if (attrChar == L'R') {
                            if (negate) opts.filterNotReadOnly = true;
                            else opts.filterReadOnly = true;
                        } else if (attrChar == L'S') {
                            if (negate) opts.filterNotSystem = true;
                            else opts.filterSystem = true;
                        }
                        p++;
                    }
                }
                continue;
            }
            if (f[0] == L'o' || f[0] == L'O') {
                const wchar_t *p = f + 1;
                if (*p == L':') p++;
                opts.sortActive = true;
                while (*p) {
                    if (*p == L'-') {
                        opts.sortReverse = true;
                        p++;
                        if (!*p) break;
                    }
                    wchar_t sk = (wchar_t)towupper(*p);
                    if (sk == L'G') {
                        opts.sortGroupDirs = true;
                    } else if (sk == L'N' || sk == L'S' || sk == L'E' || sk == L'D') {
                        opts.sortKey = sk;
                    }
                    p++;
                }
                if (opts.sortKey == 0) opts.sortKey = L'N';
                continue;
            }
        }
        if (token[0] == L'/') {
            wprintf(L"Invalid switch - \"%s\".\n", token);
            return 1;
        }
        if (rawTarget[0] == L'\0') {
            wcscpy_s(rawTarget, MAX_PATH_LEN, token);
        }
    }

    wchar_t displayDir[MAX_PATH_LEN] = {0};
    wchar_t pattern[MAX_PATH_LEN] = {0};

    if (rawTarget[0] == L'\0') {
        if (!GetCurrentDirectoryW(MAX_PATH_LEN, displayDir)) return 1;
        wcscpy_s(pattern, MAX_PATH_LEN, L"*");
    } else {
        wchar_t cleanTarget[MAX_PATH_LEN];
        if (!ParseSinglePath(rawTarget, cleanTarget, MAX_PATH_LEN)) {
            fwprintf(stderr, L"File Not Found.\n");
            return 1;
        }
        bool hasWildcard = (wcspbrk(cleanTarget, L"*?") != NULL);
        DWORD attr = hasWildcard ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(cleanTarget);
        if (!hasWildcard && attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            if (!GetFullPathNameW(cleanTarget, MAX_PATH_LEN, displayDir, NULL)) {
                wcscpy_s(displayDir, MAX_PATH_LEN, cleanTarget);
            }
            wcscpy_s(pattern, MAX_PATH_LEN, L"*");
        } else {
            wchar_t fullPath[MAX_PATH_LEN];
            wchar_t *filePart = NULL;
            if (GetFullPathNameW(cleanTarget, MAX_PATH_LEN, fullPath, &filePart) && filePart) {
                wcscpy_s(pattern, MAX_PATH_LEN, filePart);
                if (filePart > fullPath + 3 && (filePart[-1] == L'\\' || filePart[-1] == L'/')) {
                    filePart[-1] = L'\0';
                    wcscpy_s(displayDir, MAX_PATH_LEN, fullPath);
                } else if (filePart == fullPath + 3 && fullPath[1] == L':') {
                    fullPath[3] = L'\0';
                    wcscpy_s(displayDir, MAX_PATH_LEN, fullPath);
                } else {
                    *filePart = L'\0';
                    wcscpy_s(displayDir, MAX_PATH_LEN, fullPath);
                }
            } else {
                if (!GetCurrentDirectoryW(MAX_PATH_LEN, displayDir)) return 1;
                wcscpy_s(pattern, MAX_PATH_LEN, cleanTarget);
            }
        }
    }

    ULARGE_INTEGER totalFiles = {0};
    ULARGE_INTEGER totalBytes = {0};
    ULARGE_INTEGER totalDirs = {0};

    DirPager pager;
    pager.enabled = opts.paginate && (_isatty(_fileno(stdout)) != 0);
    pager.screenHeight = GetConsoleHeight();
    pager.linesPrinted = 0;

    if (opts.recursive) {
        if (!opts.bareFormat) {
            PrintVolumeHeader(displayDir, &pager);
        }
        DirWalkRecursive(displayDir, pattern, &opts, &totalFiles, &totalBytes, &totalDirs, 0, &pager);
        if (!opts.bareFormat) {
            wprintf(L"     Total Files Listed:\n");
            DirPagerLine(&pager);
            wchar_t grandFileStr[32] = {0};
            FormatDirNumber(&opts, totalBytes.QuadPart, grandFileStr, _countof(grandFileStr));
            wprintf(L"%16llu File(s) %14s bytes\n", (unsigned long long)totalFiles.QuadPart, grandFileStr);
            DirPagerLine(&pager);

            ULARGE_INTEGER freeBytesAvail = {0}, totalSpace = {0}, totalFree = {0};
            BOOL gotFree = GetDiskFreeSpaceExW(displayDir, &freeBytesAvail, &totalSpace, &totalFree);
            if (!gotFree) gotFree = GetDiskFreeSpaceExW(NULL, &freeBytesAvail, &totalSpace, &totalFree);
            if (gotFree) {
                wchar_t freeStr[32] = {0};
                FormatDirNumber(&opts, freeBytesAvail.QuadPart, freeStr, _countof(freeStr));
                wprintf(L"%16llu Dir(s)  %14s bytes free\n", (unsigned long long)totalDirs.QuadPart, freeStr);
            } else {
                wprintf(L"%16llu Dir(s)\n", (unsigned long long)totalDirs.QuadPart);
            }
            DirPagerLine(&pager);
        }
        return 0;
    } else {
        if (!opts.bareFormat) {
            PrintVolumeHeader(displayDir, &pager);
        }
        bool ok = ProcessOneDirectory(displayDir, pattern, &opts, &totalFiles, &totalBytes, &totalDirs, false, &pager);
        return ok ? 0 : 1;
    }
}

typedef enum LsSortKey { LS_SORT_NAME, LS_SORT_SIZE, LS_SORT_TIME } LsSortKey;
typedef enum LsLayout { LS_LAYOUT_AUTO, LS_LAYOUT_COLUMNS, LS_LAYOUT_ACROSS, LS_LAYOUT_ONE } LsLayout;

typedef enum LsNameMode { LS_NAME_RAW, LS_NAME_QMARK, LS_NAME_OCTAL, LS_NAME_CESC } LsNameMode;
typedef enum LsTimeKey { LS_TIME_MOD, LS_TIME_ACCESS, LS_TIME_CHANGE } LsTimeKey;
typedef enum LsFollow { LS_FOLLOW_NONE, LS_FOLLOW_CMDLINE, LS_FOLLOW_ALL } LsFollow;

typedef struct LsOptions {
    bool showAll;       /* -a */
    bool showAlmostAll; /* -A */
    bool listDirAsFile; /* -d */
    bool longFormat;    /* -l */
    bool recursive;     /* -R */
    bool reverse;       /* -r */
    bool humanSize;     /* -h */
    bool classify;      /* -F */
    bool slashDirs;     /* -p */
    bool noSort;        /* -f */
    bool stream;        /* -m */
    bool showInode;     /* -i */
    bool showBlocks;    /* -s */
    bool blockKb;       /* -k */
    bool fullTime;      /* -T */
    bool showGroup;     /* -g */
    bool numericIds;    /* -n */
    bool showFlags;     /* -o */
    bool showAcl;       /* -e */
    LsFollow follow;    /* -H, -L, -P */
    LsNameMode nameMode; /* -q, -w, -B, -b */
    LsTimeKey timeKey;   /* -u, -c */
    LsSortKey sortKey;
    LsLayout layout;
} LsOptions;

typedef struct LsEntry {
    wchar_t *name;
    wchar_t *fullPath;
    DWORD attributes;
    uint64_t size;
    FILETIME mtime;
    FILETIME atime;
    FILETIME ctime;
    uint64_t inode;
    bool wasLink;       /* Entry was a symlink or junction before any -H/-L following */
} LsEntry;

typedef struct LsOperands {
    LsEntry *files;
    size_t fileCount;
    size_t fileCap;
    LsEntry *dirs;
    size_t dirCount;
    size_t dirCap;
    int rc;
} LsOperands;

static const LsOptions *s_LsSortOpts = NULL;
static bool s_LsNeedBlank = false;

static void LsPrintUsage(FILE *stream) {
    fwprintf(stream, L"usage: ls [-1ABCFHLPRSTWabcdefghiklmnopqrstuwx] [file ...]\n");
}

static void LsPrintHelp(void) {
    wprintf(L"ls [-1ABCFHLPRSTWabcdefghiklmnopqrstuwx] [file ...]  Lists files and directories with Unix switches.\n\n");
    wprintf(L"  -1  One entry per line          -A  Dotfiles except . and ..\n");
    wprintf(L"  -a  Dotfiles including . and .. -B  Non-printables as octal escapes\n");
    wprintf(L"  -b  Non-printables as C escapes -C  Columns (default on a terminal)\n");
    wprintf(L"  -c  Use change time             -d  Directories as entries\n");
    wprintf(L"  -e  Mark explicit ACLs with +   -f  Unsorted, implies -a\n");
    wprintf(L"  -F  Append / * @ type indicators -g  Group instead of owner with -l\n");
    wprintf(L"  -H  Follow command-line links   -h  Human sizes with -l\n");
    wprintf(L"  -i  Show file index (inode)     -k  Block sizes in 1K units\n");
    wprintf(L"  -L  Follow all symlinks         -l  Long format (mode, size, date, name)\n");
    wprintf(L"  -m  Comma-separated stream      -n  Numeric owner and group IDs\n");
    wprintf(L"  -o  File flags with -l          -P  Do not follow symlinks (default)\n");
    wprintf(L"  -p  Append / to directories     -q  Non-printables as ?\n");
    wprintf(L"  -R  Recurse into subdirectories -r  Reverse sort order\n");
    wprintf(L"  -S  Sort by size, largest first -s  Show block counts\n");
    wprintf(L"  -T  Full date and time with -l  -t  Sort by time, newest first\n");
    wprintf(L"  -u  Use access time             -W  Accepted; no whiteouts on Windows\n");
    wprintf(L"  -w  Raw non-printables          -x  Columns sorted across rows\n");
}

static void LsFreeEntries(LsEntry *entries, size_t count) {
    for (size_t i = 0; i < count; i++) {
        free(entries[i].name);
        free(entries[i].fullPath);
    }
    free(entries);
}

static wchar_t *LsJoinPath(const wchar_t *dir, const wchar_t *name) {
    size_t dLen = wcslen(dir);
    bool needSep = dLen > 0 && dir[dLen - 1] != L'\\' && dir[dLen - 1] != L'/';
    size_t total = dLen + (needSep ? 1 : 0) + wcslen(name) + 1;
    wchar_t *out = (wchar_t *)malloc(total * sizeof(wchar_t));
    if (!out) return NULL;
    swprintf_s(out, total, L"%s%s%s", dir, needSep ? L"\\" : L"", name);
    return out;
}

static bool LsAddEntry(LsEntry **entries, size_t *count, size_t *cap, const wchar_t *name,
                       const wchar_t *fullPath, const WIN32_FILE_ATTRIBUTE_DATA *info) {
    if (*count >= *cap) {
        size_t newCap = *cap ? *cap * 2 : 64;
        LsEntry *grown = (LsEntry *)realloc(*entries, newCap * sizeof(LsEntry));
        if (!grown) return false;
        *entries = grown;
        *cap = newCap;
    }
    LsEntry *e = &(*entries)[*count];
    e->name = _wcsdup(name);
    e->fullPath = _wcsdup(fullPath);
    if (!e->name || !e->fullPath) {
        free(e->name);
        free(e->fullPath);
        return false;
    }
    e->attributes = info->dwFileAttributes;
    e->size = ((uint64_t)info->nFileSizeHigh << 32) | info->nFileSizeLow;
    e->mtime = info->ftLastWriteTime;
    e->atime = info->ftLastAccessTime;
    e->ctime = info->ftLastWriteTime;
    e->inode = 0;
    e->wasLink = false;
    (*count)++;
    return true;
}

static void LsInfoFromFind(const WIN32_FIND_DATAW *fd, WIN32_FILE_ATTRIBUTE_DATA *info) {
    info->dwFileAttributes = fd->dwFileAttributes;
    info->ftCreationTime = fd->ftCreationTime;
    info->ftLastAccessTime = fd->ftLastAccessTime;
    info->ftLastWriteTime = fd->ftLastWriteTime;
    info->nFileSizeHigh = fd->nFileSizeHigh;
    info->nFileSizeLow = fd->nFileSizeLow;
}

/* Replaces link attributes with those of the target (-H, -L). Returns false for dangling links. */
static bool LsFollowInfo(const wchar_t *fullPath, WIN32_FILE_ATTRIBUTE_DATA *info) {
    HANDLE h = CreateFileW(fullPath, FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION bhfi;
    bool ok = GetFileInformationByHandle(h, &bhfi) != 0;
    CloseHandle(h);
    if (!ok) return false;
    info->dwFileAttributes = bhfi.dwFileAttributes;
    info->ftCreationTime = bhfi.ftCreationTime;
    info->ftLastAccessTime = bhfi.ftLastAccessTime;
    info->ftLastWriteTime = bhfi.ftLastWriteTime;
    info->nFileSizeHigh = bhfi.nFileSizeHigh;
    info->nFileSizeLow = bhfi.nFileSizeLow;
    return true;
}

static const FILETIME *LsSortTime(const LsEntry *e, const LsOptions *o) {
    if (o->timeKey == LS_TIME_ACCESS) return &e->atime;
    if (o->timeKey == LS_TIME_CHANGE) return &e->ctime;
    return &e->mtime;
}

static int CompareLsEntries(const void *a, const void *b) {
    const LsEntry *ea = (const LsEntry *)a;
    const LsEntry *eb = (const LsEntry *)b;
    const LsOptions *o = s_LsSortOpts;
    int cmp = 0;
    if (o->sortKey == LS_SORT_SIZE) {
        cmp = (ea->size > eb->size) ? -1 : (ea->size < eb->size) ? 1 : 0;
    } else if (o->sortKey == LS_SORT_TIME) {
        cmp = CompareFileTime(LsSortTime(eb, o), LsSortTime(ea, o));
    }
    if (cmp == 0) cmp = wcscmp(ea->name, eb->name);
    return o->reverse ? -cmp : cmp;
}

static void LsSort(LsEntry *entries, size_t count, const LsOptions *o) {
    if (count < 2 || o->noSort) return;
    s_LsSortOpts = o;
    qsort(entries, count, sizeof(LsEntry), CompareLsEntries);
}

static bool LsIsDirectory(const LsEntry *e) { return (e->attributes & FILE_ATTRIBUTE_DIRECTORY) != 0; }

static bool LsIsLink(const LsEntry *e) { return (e->attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0; }

static bool LsIsExecutableName(const wchar_t *name) {
    const wchar_t *dot = wcsrchr(name, L'.');
    if (!dot) return false;
    return _wcsicmp(dot, L".exe") == 0 || _wcsicmp(dot, L".com") == 0 || _wcsicmp(dot, L".bat") == 0 ||
           _wcsicmp(dot, L".cmd") == 0 || _wcsicmp(dot, L".ps1") == 0;
}

static wchar_t LsSuffixChar(const LsEntry *e, const LsOptions *o) {
    if (o->classify) {
        if (LsIsDirectory(e)) return L'/';
        if (LsIsLink(e)) return L'@';
        if (LsIsExecutableName(e->name)) return L'*';
        return L'\0';
    }
    if (o->slashDirs && LsIsDirectory(e)) return L'/';
    return L'\0';
}

static bool LsNeedsHandle(const LsOptions *o) { return o->showInode || o->timeKey == LS_TIME_CHANGE; }

static void LsFillHandleData(LsEntry *e, const LsOptions *o) {
    HANDLE h = CreateFileW(e->fullPath, FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    if (o->showInode) {
        BY_HANDLE_FILE_INFORMATION bhfi;
        if (GetFileInformationByHandle(h, &bhfi)) {
            e->inode = ((uint64_t)bhfi.nFileIndexHigh << 32) | bhfi.nFileIndexLow;
        }
    }
    if (o->timeKey == LS_TIME_CHANGE) {
        FILE_BASIC_INFO fbi;
        if (GetFileInformationByHandleEx(h, FileBasicInfo, &fbi, sizeof(fbi))) {
            ULARGE_INTEGER t;
            t.QuadPart = (ULONGLONG)fbi.ChangeTime.QuadPart;
            e->ctime.dwLowDateTime = t.LowPart;
            e->ctime.dwHighDateTime = t.HighPart;
        }
    }
    CloseHandle(h);
}

static uint64_t LsBlocksKb(const LsEntry *e) {
    if (LsIsDirectory(e)) return 4;
    return ((e->size + 4095) / 4096) * 4;
}

static void LsFormatPrefix(const LsEntry *e, const LsOptions *o, wchar_t *out, size_t outLen) {
    out[0] = L'\0';
    if (o->showInode) swprintf_s(out, outLen, L"%llu ", (unsigned long long)e->inode);
    if (o->showBlocks) {
        size_t used = wcslen(out);
        swprintf_s(out + used, outLen - used, L"%llu ", (unsigned long long)LsBlocksKb(e));
    }
}

/* Escapes non-printable characters in the name (-q, -b, -B) and appends the suffix. */
static void LsDisplayName(const LsEntry *e, const LsOptions *o, wchar_t *out, size_t outLen) {
    size_t n = 0;
    for (const wchar_t *p = e->name; *p && n + 6 < outLen; p++) {
        wchar_t c = *p;
        bool nonPrintable = c < 0x20 || c == 0x7f;
        if (!nonPrintable || o->nameMode == LS_NAME_RAW) {
            out[n++] = c;
        } else if (o->nameMode == LS_NAME_QMARK) {
            out[n++] = L'?';
        } else {
            const wchar_t *cstyle = NULL;
            if (o->nameMode == LS_NAME_CESC) {
                switch (c) {
                    case 7: cstyle = L"\\a"; break;
                    case 8: cstyle = L"\\b"; break;
                    case 9: cstyle = L"\\t"; break;
                    case 10: cstyle = L"\\n"; break;
                    case 11: cstyle = L"\\v"; break;
                    case 12: cstyle = L"\\f"; break;
                    case 13: cstyle = L"\\r"; break;
                    default: break;
                }
            }
            if (cstyle) {
                n += swprintf_s(out + n, outLen - n, L"%s", cstyle);
            } else {
                n += swprintf_s(out + n, outLen - n, L"\\%03o", (unsigned)c);
            }
        }
    }
    wchar_t suffix = LsSuffixChar(e, o);
    if (suffix && n + 1 < outLen) out[n++] = suffix;
    out[n] = L'\0';
}

static size_t LsDisplayLength(const LsEntry *e, const LsOptions *o) {
    wchar_t prefix[64];
    wchar_t name[1100];
    LsFormatPrefix(e, o, prefix, _countof(prefix));
    LsDisplayName(e, o, name, _countof(name));
    return wcslen(prefix) + wcslen(name);
}

static void LsPrintName(const LsEntry *e, const LsOptions *o) {
    wchar_t name[1100];
    LsDisplayName(e, o, name, _countof(name));
    wprintf(L"%s", name);
}

static void LsPrintEntry(const LsEntry *e, const LsOptions *o) {
    wchar_t prefix[64];
    LsFormatPrefix(e, o, prefix, _countof(prefix));
    wprintf(L"%s", prefix);
    LsPrintName(e, o);
}


static void LsHumanSize(uint64_t bytes, wchar_t *out, size_t outLen) {
    static const wchar_t *suffixes[] = {L"", L"K", L"M", L"G", L"T", L"P"};
    double value = (double)bytes;
    size_t idx = 0;
    while (value >= 1024.0 && idx < _countof(suffixes) - 1) {
        value /= 1024.0;
        idx++;
    }
    if (idx == 0) {
        swprintf_s(out, outLen, L"%llu", (unsigned long long)bytes);
    } else if (value < 10.0) {
        swprintf_s(out, outLen, L"%.1f%s", value, suffixes[idx]);
    } else {
        swprintf_s(out, outLen, L"%.0f%s", value, suffixes[idx]);
    }
}

/* True when the DACL has at least one ACE that is not inherited from a parent (-e). */
static bool LsHasExplicitAcl(const wchar_t *fullPath) {
    PSECURITY_DESCRIPTOR pSD = LsReadSecurity(fullPath, DACL_SECURITY_INFORMATION);
    if (!pSD) return false;
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = NULL;
    bool explicitAce = false;
    if (GetSecurityDescriptorDacl(pSD, &present, &dacl, &defaulted) && present && dacl) {
        for (DWORD i = 0; i < dacl->AceCount && !explicitAce; i++) {
            LPVOID ace = NULL;
            if (GetAce(dacl, i, &ace) && !(((ACE_HEADER *)ace)->AceFlags & INHERITED_ACE)) explicitAce = true;
        }
    }
    free(pSD);
    return explicitAce;
}

/* Windows attributes shown as BSD-style file flags (-o). */
static void LsFlagsString(DWORD attributes, wchar_t *out, size_t outLen) {
    out[0] = L'\0';
    static const struct { DWORD bit; const wchar_t *name; } flagNames[] = {
        {FILE_ATTRIBUTE_HIDDEN, L"hidden"},
        {FILE_ATTRIBUTE_SYSTEM, L"system"},
        {FILE_ATTRIBUTE_READONLY, L"rdonly"},
    };
    for (size_t i = 0; i < _countof(flagNames); i++) {
        if (!(attributes & flagNames[i].bit)) continue;
        if (out[0]) wcscat_s(out, outLen, L",");
        wcscat_s(out, outLen, flagNames[i].name);
    }
    if (out[0] == L'\0') wcscpy_s(out, outLen, L"-");
}

static void LsPrintLong(const LsEntry *e, const LsOptions *o) {
    static const wchar_t *months[] = {L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
                                      L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
    wchar_t owner[128] = L"";
    QueryFileOwnerEx(e->fullPath, o->showGroup, o->numericIds, owner, _countof(owner));

    bool isDir = LsIsDirectory(e);
    bool exec = isDir || LsIsExecutableName(e->name);
    bool readOnly = (e->attributes & FILE_ATTRIBUTE_READONLY) != 0;
    wchar_t mode[12];
    mode[0] = isDir ? L'd' : (LsIsLink(e) ? L'l' : L'-');
    for (int t = 0; t < 3; t++) {
        mode[1 + t * 3] = L'r';
        mode[2 + t * 3] = readOnly ? L'-' : L'w';
        mode[3 + t * 3] = exec ? L'x' : L'-';
    }
    size_t modeLen = 10;
    if (o->showAcl) {
        mode[modeLen++] = LsHasExplicitAcl(e->fullPath) ? L'+' : L' ';
    }
    mode[modeLen] = L'\0';

    wchar_t flags[64] = L"";
    if (o->showFlags) LsFlagsString(e->attributes, flags, _countof(flags));

    wchar_t sizeStr[32];
    if (o->humanSize) {
        LsHumanSize(e->size, sizeStr, _countof(sizeStr));
    } else {
        swprintf_s(sizeStr, _countof(sizeStr), L"%llu", (unsigned long long)e->size);
    }

    FILETIME local;
    SYSTEMTIME st;
    FileTimeToLocalFileTime(LsSortTime(e, o), &local);
    FileTimeToSystemTime(&local, &st);

    wchar_t prefix[64];
    LsFormatPrefix(e, o, prefix, _countof(prefix));
    wprintf(L"%s%s 1 %-8s %s%8s %s %2u ", prefix, mode, owner[0] ? owner : L"-", flags[0] ? flags : L"",
            sizeStr, months[(st.wMonth + 11) % 12], (unsigned)st.wDay);
    if (o->fullTime) {
        wprintf(L"%02u:%02u:%02u %u ", (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
                (unsigned)st.wYear);
    } else {
        wprintf(L"%02u:%02u ", (unsigned)st.wHour, (unsigned)st.wMinute);
    }
    LsPrintName(e, o);
    wprintf(L"\n");
}

static size_t LsConsoleWidth(void) {
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &csbi)) {
        int width = csbi.srWindow.Right - csbi.srWindow.Left + 1;
        if (width > 0) return (size_t)width;
    }
    return 80;
}

static void LsPrintStream(const LsEntry *entries, size_t count, const LsOptions *o) {
    size_t width = LsConsoleWidth();
    size_t col = 0;
    for (size_t i = 0; i < count; i++) {
        size_t len = LsDisplayLength(&entries[i], o);
        if (i > 0) {
            if (col + 2 + len >= width) {
                wprintf(L",\n");
                col = 0;
            } else {
                wprintf(L", ");
                col += 2;
            }
        }
        LsPrintEntry(&entries[i], o);
        col += len;
    }
    if (count) wprintf(L"\n");
}

static void LsPrintEntries(const LsEntry *entries, size_t count, const LsOptions *o, bool printTotal, bool toTty) {
    if (count == 0) return;

    if (o->longFormat) {
        if (printTotal) {
            unsigned long long blocks = 0;
            for (size_t i = 0; i < count; i++) blocks += LsBlocksKb(&entries[i]);
            wprintf(L"total %llu\n", blocks);
        }
        for (size_t i = 0; i < count; i++) LsPrintLong(&entries[i], o);
        return;
    }

    if (o->stream) {
        LsPrintStream(entries, count, o);
        return;
    }

    bool across = o->layout == LS_LAYOUT_ACROSS;
    bool columns = o->layout == LS_LAYOUT_COLUMNS || (o->layout == LS_LAYOUT_AUTO && toTty);
    if (!across && !columns) {
        for (size_t i = 0; i < count; i++) {
            LsPrintEntry(&entries[i], o);
            wprintf(L"\n");
        }
        return;
    }

    size_t maxLen = 0;
    for (size_t i = 0; i < count; i++) {
        size_t len = LsDisplayLength(&entries[i], o);
        if (len > maxLen) maxLen = len;
    }
    size_t colWidth = maxLen + 2;
    size_t width = LsConsoleWidth();
    size_t cols = (width > 1 ? width - 1 : width) / colWidth;
    if (cols < 1) cols = 1;
    size_t rows = (count + cols - 1) / cols;

    for (size_t r = 0; r < rows; r++) {
        for (size_t c = 0; c < cols; c++) {
            size_t idx = across ? r * cols + c : c * rows + r;
            if (idx >= count) break;
            LsPrintEntry(&entries[idx], o);
            size_t next = across ? idx + 1 : idx + rows;
            bool more = (c + 1 < cols) && next < count;
            if (more) {
                for (size_t pad = LsDisplayLength(&entries[idx], o); pad < colWidth; pad++) putwchar(L' ');
            }
        }
        wprintf(L"\n");
    }
}

static bool LsCollectDirectory(const wchar_t *dirPath, const LsOptions *o, LsEntry **outEntries, size_t *outCount) {
    *outEntries = NULL;
    *outCount = 0;
    wchar_t *pattern = LsJoinPath(dirPath, L"*");
    if (!pattern) return false;

    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(pattern, &fd);
    free(pattern);
    if (hFind == INVALID_HANDLE_VALUE) return false;

    size_t cap = 0;
    bool ok = true;
    do {
        bool isDot = wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0;
        if (isDot) {
            if (!o->showAll) continue;
        } else if (fd.cFileName[0] == L'.' && !o->showAll && !o->showAlmostAll) {
            continue;
        }

        WIN32_FILE_ATTRIBUTE_DATA info;
        LsInfoFromFind(&fd, &info);
        wchar_t *full = LsJoinPath(dirPath, fd.cFileName);
        if (!full) {
            ok = false;
            break;
        }
        bool linkEntry = (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        if (linkEntry && o->follow == LS_FOLLOW_ALL) LsFollowInfo(full, &info);
        ok = LsAddEntry(outEntries, outCount, &cap, fd.cFileName, full, &info);
        if (ok) (*outEntries)[*outCount - 1].wasLink = linkEntry;
        if (ok && LsNeedsHandle(o)) LsFillHandleData(&(*outEntries)[*outCount - 1], o);
        free(full);
        if (!ok) break;
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    if (!ok) {
        LsFreeEntries(*outEntries, *outCount);
        *outEntries = NULL;
        *outCount = 0;
        return false;
    }
    LsSort(*outEntries, *outCount, o);
    return true;
}

static int LsWalkDirectory(const wchar_t *dirPath, const wchar_t *header, const LsOptions *o, bool showHeader,
                           bool toTty) {
    LsEntry *entries = NULL;
    size_t count = 0;
    if (!LsCollectDirectory(dirPath, o, &entries, &count)) {
        fwprintf(stderr, L"ls: %s: Cannot access directory\n", header);
        return 1;
    }

    if (showHeader) {
        if (s_LsNeedBlank) wprintf(L"\n");
        wprintf(L"%s:\n", header);
    }
    LsPrintEntries(entries, count, o, true, toTty);
    if (count) s_LsNeedBlank = true;

    int rc = 0;
    if (o->recursive) {
        for (size_t i = 0; i < count; i++) {
            const LsEntry *e = &entries[i];
            if (!LsIsDirectory(e) || e->wasLink) continue;
            if (wcscmp(e->name, L".") == 0 || wcscmp(e->name, L"..") == 0) continue;
            if (LsWalkDirectory(e->fullPath, e->fullPath, o, true, toTty) != 0) rc = 1;
        }
    }
    LsFreeEntries(entries, count);
    return rc;
}

static bool LsAddOperandEntry(LsOperands *ops, const LsOptions *o, const wchar_t *display, const wchar_t *fullPath,
                              const WIN32_FILE_ATTRIBUTE_DATA *info) {
    WIN32_FILE_ATTRIBUTE_DATA followed;
    bool linkEntry = (info->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    if (linkEntry && o->follow != LS_FOLLOW_NONE && LsFollowInfo(fullPath, &followed)) info = &followed;
    bool isDir = (info->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    bool toDirs = isDir && !o->listDirAsFile;
    LsEntry **list = toDirs ? &ops->dirs : &ops->files;
    size_t *count = toDirs ? &ops->dirCount : &ops->fileCount;
    size_t *cap = toDirs ? &ops->dirCap : &ops->fileCap;
    if (!LsAddEntry(list, count, cap, display, fullPath, info)) return false;
    (*list)[*count - 1].wasLink = linkEntry;
    if (LsNeedsHandle(o)) LsFillHandleData(&(*list)[*count - 1], o);
    return true;
}

static void LsAddPlainOperand(LsOperands *ops, const LsOptions *o, const wchar_t *operand) {
    wchar_t fullPath[MAX_PATH_LEN];
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!GetFullPathNameW(operand, MAX_PATH_LEN, fullPath, NULL) ||
        !GetFileAttributesExW(fullPath, GetFileExInfoStandard, &info)) {
        fwprintf(stderr, L"ls: %s: No such file or directory\n", operand);
        ops->rc = 1;
        return;
    }
    if (!LsAddOperandEntry(ops, o, operand, fullPath, &info)) ops->rc = 1;
}

static void LsAddWildcardOperand(LsOperands *ops, const LsOptions *o, const wchar_t *operand) {
    wchar_t fullPattern[MAX_PATH_LEN];
    if (!GetFullPathNameW(operand, MAX_PATH_LEN, fullPattern, NULL)) {
        ops->rc = 1;
        return;
    }
    wchar_t *lastBackslash = wcsrchr(fullPattern, L'\\');
    wchar_t *lastSlash = wcsrchr(fullPattern, L'/');
    if (!lastBackslash || (lastSlash && lastSlash > lastBackslash)) lastBackslash = lastSlash;
    if (!lastBackslash) {
        ops->rc = 1;
        return;
    }

    wchar_t parent[MAX_PATH_LEN];
    size_t parentLen = (size_t)(lastBackslash - fullPattern);
    wcsncpy_s(parent, MAX_PATH_LEN, fullPattern, parentLen);
    if (parentLen == 2 && parent[1] == L':') wcscat_s(parent, MAX_PATH_LEN, L"\\");

    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(fullPattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        fwprintf(stderr, L"ls: %s: No such file or directory\n", operand);
        ops->rc = 1;
        return;
    }
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.cFileName[0] == L'.' && !o->showAll && !o->showAlmostAll) continue;

        WIN32_FILE_ATTRIBUTE_DATA info;
        LsInfoFromFind(&fd, &info);
        wchar_t *full = LsJoinPath(parent, fd.cFileName);
        if (!full) {
            ops->rc = 1;
            break;
        }
        bool added = LsAddOperandEntry(ops, o, fd.cFileName, full, &info);
        free(full);
        if (!added) {
            ops->rc = 1;
            break;
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
}

int Builtin_Ls(wchar_t *args) {
    LsOptions o;
    LsOperands ops;
    wchar_t token[MAX_PATH_LEN];
    wchar_t *cursor = args;
    bool endOfOptions = false;
    bool sawOperand = false;
    bool toTty = _isatty(_fileno(stdout)) != 0;

    ZeroMemory(&o, sizeof(o));
    ZeroMemory(&ops, sizeof(ops));
    o.sortKey = LS_SORT_NAME;
    o.layout = LS_LAYOUT_AUTO;
    s_LsNeedBlank = false;

    while (ReadTokenEx(&cursor, token, MAX_PATH_LEN, true)) {
        if (!endOfOptions && wcscmp(token, L"--") == 0) {
            endOfOptions = true;
            continue;
        }
        if (!endOfOptions && (wcscmp(token, L"/?") == 0 || wcscmp(token, L"--help") == 0)) {
            LsPrintHelp();
            return 0;
        }
        if (!endOfOptions && token[0] == L'-' && token[1] != L'\0') {
            for (const wchar_t *p = token + 1; *p; p++) {
                switch (*p) {
                    case L'a': o.showAll = true; break;
                    case L'A': o.showAlmostAll = true; break;
                    case L'd': o.listDirAsFile = true; break;
                    case L'l': o.longFormat = true; break;
                    case L'R': o.recursive = true; break;
                    case L'r': o.reverse = true; break;
                    case L'h': o.humanSize = true; break;
                    case L'F': o.classify = true; break;
                    case L'p': o.slashDirs = true; break;
                    case L'S': o.sortKey = LS_SORT_SIZE; break;
                    case L't': o.sortKey = LS_SORT_TIME; break;
                    case L'1': o.layout = LS_LAYOUT_ONE; break;
                    case L'C': o.layout = LS_LAYOUT_COLUMNS; break;
                    case L'x': o.layout = LS_LAYOUT_ACROSS; break;
                    case L'f': o.noSort = true; o.showAll = true; break;
                    case L'm': o.stream = true; break;
                    case L'i': o.showInode = true; break;
                    case L's': o.showBlocks = true; break;
                    case L'k': o.blockKb = true; break;
                    case L'T': o.fullTime = true; break;
                    case L'q': o.nameMode = LS_NAME_QMARK; break;
                    case L'b': o.nameMode = LS_NAME_CESC; break;
                    case L'B': o.nameMode = LS_NAME_OCTAL; break;
                    case L'w': o.nameMode = LS_NAME_RAW; break;
                    case L'u': o.timeKey = LS_TIME_ACCESS; break;
                    case L'c': o.timeKey = LS_TIME_CHANGE; break;
                    case L'e': o.showAcl = true; break;
                    case L'g': o.showGroup = true; break;
                    case L'n': o.numericIds = true; break;
                    case L'o': o.showFlags = true; break;
                    case L'H': o.follow = LS_FOLLOW_CMDLINE; break;
                    case L'L': o.follow = LS_FOLLOW_ALL; break;
                    case L'P': o.follow = LS_FOLLOW_NONE; break;
                    case L'W': break; /* Windows has no whiteout entries */
                    default:
                        fwprintf(stderr, L"ls: illegal option -- %c\n", *p);
                        LsPrintUsage(stderr);
                        LsFreeEntries(ops.files, ops.fileCount);
                        LsFreeEntries(ops.dirs, ops.dirCount);
                        return 1;
                }
            }
            continue;
        }

        sawOperand = true;
        if (wcspbrk(token, L"*?")) {
            LsAddWildcardOperand(&ops, &o, token);
        } else {
            LsAddPlainOperand(&ops, &o, token);
        }
    }

    if (!sawOperand) LsAddPlainOperand(&ops, &o, L".");

    LsSort(ops.files, ops.fileCount, &o);
    LsSort(ops.dirs, ops.dirCount, &o);
    LsPrintEntries(ops.files, ops.fileCount, &o, false, toTty);
    if (ops.fileCount) s_LsNeedBlank = true;

    bool showHeaders = o.recursive || ops.dirCount > 1;
    for (size_t i = 0; i < ops.dirCount; i++) {
        if (LsWalkDirectory(ops.dirs[i].fullPath, ops.dirs[i].name, &o, showHeaders, toTty) != 0) ops.rc = 1;
    }

    LsFreeEntries(ops.files, ops.fileCount);
    LsFreeEntries(ops.dirs, ops.dirCount);
    return ops.rc;
}

#define MAX_COPY_OPERANDS 512

static int CopyOperand(const wchar_t *srcArg, const wchar_t *dstArg, bool recursive, bool showProgress,
                       bool promptOverwrite, bool noClobber, bool dryRun, bool *autoAll, bool *cancelled);

static bool g_CopyUnixStyle = false;

int Builtin_Copy(wchar_t *args, bool defaultRecursive) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t *operands[MAX_COPY_OPERANDS];
    size_t operandCount = 0;
    wchar_t *targetDir = NULL;
    const wchar_t *dstPath = NULL;
    size_t srcCount = 0;
    bool recursive = defaultRecursive;
    bool showProgress = true;
    bool promptOverwrite = false;
    bool noClobber = false;
    bool dryRun = false;
    bool autoAll = false;
    bool cancelled = false;
    int rc = 1;
    g_CopyOpts = (CopyOptions){0};

    wchar_t copyCmdEnv[64] = {0};
    if (GetEnvironmentVariableW(L"COPYCMD", copyCmdEnv, _countof(copyCmdEnv)) > 0) {
        if (_wcsicmp(copyCmdEnv, L"/-y") == 0 || _wcsicmp(copyCmdEnv, L"-i") == 0) {
            promptOverwrite = true;
        }
    }

    while (ReadTokenEx(&cursor, token, MAX_PATH_LEN, true)) {
        if (g_CopyUnixStyle && wcscmp(token, L"-t") == 0) {
            if (!ReadTokenEx(&cursor, token, MAX_PATH_LEN, true)) {
                wprintf(L"cp: option requires an argument -- 't'\n");
                goto cleanup;
            }
            free(targetDir);
            targetDir = _wcsdup(token);
            if (!targetDir) goto cleanup;
            continue;
        }
        if (g_CopyUnixStyle && wcscmp(token, L"-T") == 0) { g_CopyOpts.noTargetDir = true; continue; }
        if (g_CopyUnixStyle && wcscmp(token, L"-v") == 0) { g_CopyOpts.verbose = true; continue; }
        if (g_CopyUnixStyle && wcscmp(token, L"-u") == 0) { g_CopyOpts.update = true; continue; }
        if (_wcsicmp(token, L"-r") == 0 || _wcsicmp(token, L"-R") == 0 ||
            _wcsicmp(token, L"/s") == 0 || _wcsicmp(token, L"/e") == 0) {
            recursive = true;
            continue;
        }
        if (_wcsicmp(token, L"/y") == 0 || _wcsicmp(token, L"-f") == 0 || _wcsicmp(token, L"--force") == 0) {
            promptOverwrite = false;
            noClobber = false;
            continue;
        }
        if (_wcsicmp(token, L"/-y") == 0 || _wcsicmp(token, L"-i") == 0 ||
            _wcsicmp(token, L"/p") == 0 || _wcsicmp(token, L"/confirm") == 0 ||
            _wcsicmp(token, L"--confirm") == 0) {
            promptOverwrite = true;
            continue;
        }
        if (_wcsicmp(token, L"-n") == 0 || _wcsicmp(token, L"/n") == 0 ||
            _wcsicmp(token, L"--no-clobber") == 0) {
            noClobber = true;
            continue;
        }
        if (_wcsicmp(token, L"/dryrun") == 0 || _wcsicmp(token, L"--dry-run") == 0 ||
            _wcsicmp(token, L"/whatif") == 0 || _wcsicmp(token, L"--what-if") == 0) {
            dryRun = true;
            continue;
        }
        if (_wcsicmp(token, L"-q") == 0 || _wcsicmp(token, L"/q") == 0 ||
            _wcsicmp(token, L"--quiet") == 0 || _wcsicmp(token, L"--no-progress") == 0) {
            showProgress = false;
            continue;
        }
        if (_wcsicmp(token, L"-P") == 0 || _wcsicmp(token, L"--progress") == 0 ||
            _wcsicmp(token, L"/progress") == 0) {
            showProgress = true;
            continue;
        }
        if (_wcsicmp(token, L"/a") == 0) { g_CopyOpts.asciiMode = true; continue; }
        if (_wcsicmp(token, L"/b") == 0) { g_CopyOpts.asciiMode = false; continue; }
        if (_wcsicmp(token, L"/v") == 0) { g_CopyOpts.verify = true; continue; }
        if (_wcsicmp(token, L"/c") == 0) { g_CopyOpts.confirm = true; continue; }
        if (_wcsicmp(token, L"/z") == 0) { g_CopyOpts.restart = true; continue; }
        if (operandCount >= MAX_COPY_OPERANDS) {
            wprintf(L"The syntax of the command is incorrect.\n");
            goto cleanup;
        }
        wchar_t *operand = _wcsdup(token);
        if (!operand) goto cleanup;
        operands[operandCount++] = operand;
    }

    if (!g_CopyUnixStyle && operandCount != 2) {
        if (operandCount > 2) {
            wprintf(L"The syntax of the command is incorrect.\n");
        } else {
            wprintf(L"Usage: copy [-r] [/A|/B] [/V] [/C] [/Z] [/-y|-i|-n] [/dryrun] [--progress|-q] <source> <destination>\n");
        }
        goto cleanup;
    }
    if (g_CopyUnixStyle && targetDir == NULL && operandCount < 2) {
        wprintf(L"Usage: cp [-r] [-v] [-u] [-n] [-i] [-f] [-T | -t DIR] <source>... <destination>\n");
        goto cleanup;
    }
    if (g_CopyUnixStyle && targetDir != NULL && g_CopyOpts.noTargetDir) {
        wprintf(L"cp: cannot combine -t and -T\n");
        goto cleanup;
    }
    dstPath = targetDir ? targetDir : operands[operandCount - 1];
    srcCount = targetDir ? operandCount : operandCount - 1;
    if (g_CopyOpts.noTargetDir && srcCount != 1) {
        wprintf(L"cp: extra operand '%s'\n", operands[2]);
        goto cleanup;
    }
    if (g_CopyUnixStyle && !g_CopyOpts.noTargetDir && (srcCount > 1 || targetDir != NULL)) {
        DWORD dstAttr = GetFileAttributesW(dstPath);
        if (dstAttr == INVALID_FILE_ATTRIBUTES || !(dstAttr & FILE_ATTRIBUTE_DIRECTORY)) {
            wprintf(L"cp: target '%s' is not a directory\n", dstPath);
            goto cleanup;
        }
    }

    rc = 0;
    for (size_t i = 0; i < srcCount; i++) {
        if (CopyOperand(operands[i], dstPath, recursive, showProgress, promptOverwrite, noClobber, dryRun,
                        &autoAll, &cancelled) != 0) {
            rc = 1;
        }
        if (cancelled || g_Interrupted) {
            rc = 1;
            break;
        }
    }

cleanup:
    for (size_t i = 0; i < operandCount; i++) free(operands[i]);
    free(targetDir);
    return rc;
}

static int CopyOperand(const wchar_t *srcArg, const wchar_t *dstArg, bool recursive, bool showProgress,
                       bool promptOverwrite, bool noClobber, bool dryRun, bool *autoAll, bool *cancelled) {
    wchar_t src[MAX_PATH_LEN] = {0}, dst[MAX_PATH_LEN] = {0}, finalDst[MAX_PATH_LEN] = {0};
    wcscpy_s(src, MAX_PATH_LEN, srcArg);
    wcscpy_s(dst, MAX_PATH_LEN, dstArg);

    TransferProgressContext progCtx;
    ZeroMemory(&progCtx, sizeof(progCtx));
    progCtx.verb = L"Copying";
    progCtx.startTick = GetTickCount();
    progCtx.isTty = (_isatty(_fileno(stdout)) != 0);
    progCtx.showProgress = showProgress && !dryRun;

    if (wcspbrk(src, L"*?") != NULL) {
        WIN32_FIND_DATAW fd;
        HANDLE hScan = FindFirstFileW(src, &fd);
        if (hScan == INVALID_HANDLE_VALUE) {
            wprintf(L"The system cannot find the file specified.\n");
            return 1;
        }
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            progCtx.totalFiles++;
            ULARGE_INTEGER sz;
            sz.HighPart = fd.nFileSizeHigh;
            sz.LowPart = fd.nFileSizeLow;
            progCtx.grandTotalBytes += sz.QuadPart;
        } while (FindNextFileW(hScan, &fd));
        FindClose(hScan);

        HANDLE hFind = FindFirstFileW(src, &fd);
        if (hFind == INVALID_HANDLE_VALUE) {
            wprintf(L"The system cannot find the file specified.\n");
            return 1;
        }
        wchar_t srcDir[MAX_PATH_LEN] = {0};
        const wchar_t *lastSlash = wcsrchr(src, L'\\');
        const wchar_t *fwdSlash = wcsrchr(src, L'/');
        if (fwdSlash > lastSlash) lastSlash = fwdSlash;
        if (lastSlash) {
            wcsncpy_s(srcDir, _countof(srcDir), src, (size_t)(lastSlash - src + 1));
        }

        size_t copied = 0;
        size_t failed = 0;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            wchar_t sourceFile[MAX_PATH_LEN];
            swprintf_s(sourceFile, MAX_PATH_LEN, L"%s%s", srcDir, fd.cFileName);
            wchar_t targetFile[MAX_PATH_LEN];
            if (!ResolveDestinationPath(sourceFile, dst, targetFile, MAX_PATH_LEN)) {
                size_t dlen = wcslen(dst);
                if (dlen > 0 && (dst[dlen - 1] == L'\\' || dst[dlen - 1] == L'/')) {
                    swprintf_s(targetFile, MAX_PATH_LEN, L"%s%s", dst, fd.cFileName);
                } else {
                    swprintf_s(targetFile, MAX_PATH_LEN, L"%s\\%s", dst, fd.cFileName);
                }
            }
            if (UnixUpdateSkips(sourceFile, targetFile)) continue;
            if (!CheckOverwritePermission(targetFile, promptOverwrite, noClobber, dryRun, autoAll, cancelled)) {
                if (*cancelled) break;
                continue;
            }
            if (dryRun) {
                wprintf(L"  [DRY-RUN] Would copy: %s -> %s\n", sourceFile, targetFile);
                copied++;
                continue;
            }
            if (!ConfirmCopy(sourceFile)) continue;
            if (progCtx.isTty && progCtx.renderedLine) {
                wprintf(L"\r%-76s\r", L"");
                progCtx.renderedLine = false;
            }
            wprintf(L"%s\n", fd.cFileName);
            ULARGE_INTEGER fsz;
            fsz.HighPart = fd.nFileSizeHigh;
            fsz.LowPart = fd.nFileSizeLow;
            progCtx.fileIndex++;
            progCtx.fileName = fd.cFileName;
            progCtx.currentFileBytes = fsz.QuadPart;

            if (CopyOneFile(sourceFile, targetFile, &progCtx)) {
                copied++;
                RenderTransferProgress(&progCtx, fsz.QuadPart, fsz.QuadPart, true);
                progCtx.baseDoneBytes += fsz.QuadPart;
            } else {
                failed++;
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);

        if (*cancelled || g_Interrupted) {
            wprintf(L"copy: Operation cancelled.\n");
            return 1;
        }
        wprintf(L"        %zu file(s) copied.\n", copied);
        return (copied > 0 && failed == 0) ? 0 : 1;
    }

    DWORD srcAttr = GetFileAttributesW(src);
    if (srcAttr != INVALID_FILE_ATTRIBUTES && (srcAttr & FILE_ATTRIBUTE_DIRECTORY)) {
        if (!recursive) {
            wprintf(L"%s is a directory (use -r or /s to copy recursively).\n", src);
            return 1;
        }
        DWORD dstAttr = GetFileAttributesW(dst);
        if (dstAttr != INVALID_FILE_ATTRIBUTES && (dstAttr & FILE_ATTRIBUTE_DIRECTORY)) {
            ResolveDestinationPath(src, dst, finalDst, MAX_PATH_LEN);
        } else {
            wcscpy_s(finalDst, MAX_PATH_LEN, dst);
        }
        ScanDirectoryTransferTotals(src, &progCtx.totalFiles, &progCtx.grandTotalBytes, 0);
        size_t copied = 0;
        bool ok = CopyDirectoryRecursive(src, finalDst, &copied, &progCtx, promptOverwrite, noClobber, dryRun, autoAll, cancelled, 0);
        if (*cancelled || g_Interrupted) {
            wprintf(L"copy: Operation cancelled.\n");
            return 1;
        }
        wprintf(L"        %zu file(s) copied.\n", copied);
        return ok ? 0 : 1;
    }

    if (g_CopyOpts.noTargetDir) {
        wcscpy_s(finalDst, MAX_PATH_LEN, dst);
    } else if (!ResolveDestinationPath(src, dst, finalDst, MAX_PATH_LEN)) {
        wprintf(L"The syntax of the command is incorrect.\n");
        return 1;
    }

    if (UnixUpdateSkips(src, finalDst)) {
        wprintf(L"        0 file(s) copied.\n");
        return 0;
    }
    if (!CheckOverwritePermission(finalDst, promptOverwrite, noClobber, dryRun, autoAll, cancelled)) {
        if (*cancelled) {
            wprintf(L"copy: Operation cancelled.\n");
            return 1;
        }
        wprintf(L"        0 file(s) copied.\n");
        return 0;
    }

    if (dryRun) {
        wprintf(L"  [DRY-RUN] Would copy: %s -> %s\n", src, finalDst);
        wprintf(L"        1 file(s) copied.\n");
        return 0;
    }

    if (!ConfirmCopy(src)) {
        wprintf(L"        0 file(s) copied.\n");
        return 0;
    }

    uint64_t fsz = QuerySingleFileSize(src);
    progCtx.totalFiles = 1;
    progCtx.fileIndex = 1;
    progCtx.grandTotalBytes = fsz;
    progCtx.currentFileBytes = fsz;
    progCtx.fileName = src;
    if (progCtx.showProgress && progCtx.isTty) {
        wprintf(L"  Copying %s -> %s\n", src, finalDst);
    }

    if (CopyOneFile(src, finalDst, &progCtx)) {
        RenderTransferProgress(&progCtx, fsz, fsz, true);
        wprintf(L"        1 file(s) copied.\n");
        return 0;
    }
    return 1;
}

int Builtin_Cp(wchar_t *args) {
    g_CopyUnixStyle = true;
    int rc = Builtin_Copy(args, false);
    g_CopyUnixStyle = false;
    return rc;
}

static void PrintRenUsage(void) {
    wprintf(L"Usage: ren [/C] [/H] <source> <destination>\n");
    wprintf(L"  /C  Confirm each rename.\n");
    wprintf(L"  /H  Accepted for DR-DOS compatibility; hidden files are always matched.\n");
}

static bool SplitRenameName(const wchar_t *name, wchar_t *base, size_t baseCount, wchar_t *ext, size_t extCount) {
    const wchar_t *dot = wcsrchr(name, L'.');
    if (!dot) {
        wcscpy_s(base, baseCount, name);
        ext[0] = L'\0';
        return false;
    }
    wcsncpy_s(base, baseCount, name, (size_t)(dot - name));
    wcscpy_s(ext, extCount, dot + 1);
    return true;
}

static void ExpandRenamePart(const wchar_t *pattern, const wchar_t *src, wchar_t *out, size_t outCount) {
    size_t o = 0, s = 0;
    for (size_t p = 0; pattern[p] != L'\0' && o + 1 < outCount; p++) {
        if (pattern[p] == L'*') {
            while (src[s] != L'\0' && o + 1 < outCount) out[o++] = src[s++];
        } else if (pattern[p] == L'?') {
            if (src[s] != L'\0') out[o++] = src[s++];
        } else {
            out[o++] = pattern[p];
        }
    }
    out[o] = L'\0';
}

static bool BuildRenameTarget(const wchar_t *srcName, const wchar_t *pattern, wchar_t *out, size_t outCount) {
    if (wcspbrk(pattern, L"*?") == NULL) {
        return wcscpy_s(out, outCount, pattern) == 0;
    }
    wchar_t sBase[MAX_PATH_LEN], sExt[MAX_PATH_LEN];
    wchar_t pBase[MAX_PATH_LEN], pExt[MAX_PATH_LEN];
    wchar_t outBase[MAX_PATH_LEN], outExt[MAX_PATH_LEN];
    bool sHasExt = SplitRenameName(srcName, sBase, MAX_PATH_LEN, sExt, MAX_PATH_LEN);
    bool pHasExt = SplitRenameName(pattern, pBase, MAX_PATH_LEN, pExt, MAX_PATH_LEN);
    ExpandRenamePart(pBase, sBase, outBase, MAX_PATH_LEN);
    bool outHasExt = pHasExt || sHasExt;
    if (pHasExt) {
        ExpandRenamePart(pExt, sExt, outExt, MAX_PATH_LEN);
    } else {
        wcscpy_s(outExt, MAX_PATH_LEN, sExt);
    }
    if (outHasExt) {
        swprintf_s(out, outCount, L"%s.%s", outBase, outExt);
    } else {
        swprintf_s(out, outCount, L"%s", outBase);
    }
    return true;
}

static int RenameFiles(wchar_t *args) {
    wchar_t source[MAX_PATH_LEN] = {0};
    wchar_t destination[MAX_PATH_LEN] = {0};
    bool confirm = false;
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    int pathIdx = 0;

    while (ReadTokenEx(&cursor, token, MAX_PATH_LEN, true)) {
        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
            PrintRenUsage();
            return 0;
        }
        if (_wcsicmp(token, L"/C") == 0) { confirm = true; continue; }
        if (_wcsicmp(token, L"/H") == 0) continue;
        if (pathIdx == 0) {
            wcscpy_s(source, MAX_PATH_LEN, token);
        } else if (pathIdx == 1) {
            wcscpy_s(destination, MAX_PATH_LEN, token);
        } else {
            PrintRenUsage();
            return 1;
        }
        pathIdx++;
    }
    if (pathIdx != 2) {
        PrintRenUsage();
        return 1;
    }

    wchar_t srcDir[MAX_PATH_LEN] = {0};
    wchar_t destDir[MAX_PATH_LEN] = {0};
    const wchar_t *srcSlash = wcsrchr(source, L'\\');
    const wchar_t *srcFwd = wcsrchr(source, L'/');
    if (srcFwd > srcSlash) srcSlash = srcFwd;
    if (srcSlash) wcsncpy_s(srcDir, MAX_PATH_LEN, source, (size_t)(srcSlash - source + 1));
    const wchar_t *destSlash = wcsrchr(destination, L'\\');
    const wchar_t *destFwd = wcsrchr(destination, L'/');
    if (destFwd > destSlash) destSlash = destFwd;
    const wchar_t *destLeaf = destination;
    if (destSlash) {
        wcsncpy_s(destDir, MAX_PATH_LEN, destination, (size_t)(destSlash - destination + 1));
        destLeaf = destSlash + 1;
    }

    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(source, &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        wprintf(L"The system cannot find the file specified.\n");
        return 1;
    }

    size_t renamed = 0;
    int status = 0;
    do {
        if (g_Interrupted) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

        wchar_t targetName[MAX_PATH_LEN];
        if (!BuildRenameTarget(fd.cFileName, destLeaf, targetName, MAX_PATH_LEN)) continue;

        wchar_t from[MAX_PATH_LEN], to[MAX_PATH_LEN];
        swprintf_s(from, MAX_PATH_LEN, L"%s%s", srcDir, fd.cFileName);
        if (destDir[0] != L'\0') {
            swprintf_s(to, MAX_PATH_LEN, L"%s%s", destDir, targetName);
        } else {
            swprintf_s(to, MAX_PATH_LEN, L"%s%s", srcDir, targetName);
        }

        if (wcscmp(from, to) == 0) {
            renamed++;
            continue;
        }
        if (confirm) {
            wprintf(L"Rename %s to %s? [Y]es, [N]o: ", from, to);
            fflush(stdout);
            wchar_t ch = XdelReadChoice();
            if (ch != L'y' && ch != L'Y') continue;
        }

        wchar_t fromLong[MAX_PATH_LEN], toLong[MAX_PATH_LEN];
        wcscpy_s(fromLong, MAX_PATH_LEN, from);
        wcscpy_s(toLong, MAX_PATH_LEN, to);
        EnsureExtendedPathPrefix(fromLong, MAX_PATH_LEN);
        EnsureExtendedPathPrefix(toLong, MAX_PATH_LEN);
        if (MoveFileW(fromLong, toLong)) {
            renamed++;
            continue;
        }
        DWORD err = GetLastError();
        if (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS) {
            wprintf(L"A duplicate file name exists: %s\n", to);
        } else {
            wprintf(L"The system cannot find the file specified: %s\n", from);
        }
        status = 1;
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    if (g_Interrupted) {
        wprintf(L"ren: Operation cancelled.\n");
        return 1;
    }
    if (renamed == 0 && status == 0) return 1;
    return status;
}

typedef struct {
    bool promptOverwrite;
    bool noClobber;
    bool dryRun;
    bool showProgress;
    bool verbose;     /* mv -v: report each file moved */
    bool update;      /* mv -u: move only when the source is newer than the destination */
    bool noTargetDir; /* mv -T: destination is always the target, never a directory */
} MoveOptions;

static MoveOptions g_MoveOpts;
static bool g_MoveUnixStyle = false;

static int MoveOperand(wchar_t *source, wchar_t *destination, bool *autoAll, bool *cancelled) {
    wchar_t finalDest[MAX_PATH_LEN] = {0};
    bool showProgress = g_MoveOpts.showProgress;
    bool promptOverwrite = g_MoveOpts.promptOverwrite;
    bool noClobber = g_MoveOpts.noClobber;
    bool dryRun = g_MoveOpts.dryRun;

    TransferProgressContext progCtx;
    ZeroMemory(&progCtx, sizeof(progCtx));
    progCtx.verb = L"Moving";
    progCtx.startTick = GetTickCount();
    progCtx.isTty = (_isatty(_fileno(stdout)) != 0);
    progCtx.showProgress = showProgress && !dryRun;

    if (wcspbrk(source, L"*?") != NULL) {
        WIN32_FIND_DATAW fd;
        HANDLE hScan = FindFirstFileW(source, &fd);
        if (hScan == INVALID_HANDLE_VALUE) {
            wprintf(L"The system cannot find the file specified.\n");
            return 1;
        }
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            progCtx.totalFiles++;
            ULARGE_INTEGER sz;
            sz.HighPart = fd.nFileSizeHigh;
            sz.LowPart = fd.nFileSizeLow;
            progCtx.grandTotalBytes += sz.QuadPart;
        } while (FindNextFileW(hScan, &fd));
        FindClose(hScan);

        HANDLE hFind = FindFirstFileW(source, &fd);
        if (hFind == INVALID_HANDLE_VALUE) {
            wprintf(L"The system cannot find the file specified.\n");
            return 1;
        }
        wchar_t srcDir[MAX_PATH_LEN] = {0};
        const wchar_t *lastSlash = wcsrchr(source, L'\\');
        const wchar_t *fwdSlash = wcsrchr(source, L'/');
        if (fwdSlash > lastSlash) lastSlash = fwdSlash;
        if (lastSlash) {
            wcsncpy_s(srcDir, _countof(srcDir), source, (size_t)(lastSlash - source + 1));
        }

        size_t moved = 0;
        do {
            if (g_Interrupted || *cancelled) break;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            wchar_t sourceFile[MAX_PATH_LEN];

            swprintf_s(sourceFile, MAX_PATH_LEN, L"%s%s", srcDir, fd.cFileName);
            wchar_t targetFile[MAX_PATH_LEN];
            if (!ResolveDestinationPath(sourceFile, destination, targetFile, MAX_PATH_LEN)) {
                size_t dlen = wcslen(destination);
                if (dlen > 0 && (destination[dlen - 1] == L'\\' || destination[dlen - 1] == L'/')) {
                    swprintf_s(targetFile, MAX_PATH_LEN, L"%s%s", destination, fd.cFileName);
                } else {
                    swprintf_s(targetFile, MAX_PATH_LEN, L"%s\\%s", destination, fd.cFileName);
                }
            }
            if (g_MoveOpts.update && TimestampNotOlder(sourceFile, targetFile)) continue;
            if (!CheckOverwritePermission(targetFile, promptOverwrite, noClobber, dryRun, autoAll, cancelled)) {
                if (*cancelled) break;
                continue;
            }
            if (dryRun) {
                wprintf(L"  [DRY-RUN] Would move: %s -> %s\n", sourceFile, targetFile);
                moved++;
                continue;
            }
            wchar_t fullSrc[MAX_PATH_LEN];
            if (GetFullPathNameW(sourceFile, MAX_PATH_LEN, fullSrc, NULL) == 0) {
                wcscpy_s(fullSrc, MAX_PATH_LEN, sourceFile);
            }
            if (progCtx.isTty && progCtx.renderedLine) {
                wprintf(L"\r%-76s\r", L"");
                progCtx.renderedLine = false;
            }
            wprintf(L"%s\n", fullSrc);

            ULARGE_INTEGER fsz;
            fsz.HighPart = fd.nFileSizeHigh;
            fsz.LowPart = fd.nFileSizeLow;
            progCtx.fileIndex++;
            progCtx.fileName = fd.cFileName;
            progCtx.currentFileBytes = fsz.QuadPart;

            if (MoveFileWithProgressW(sourceFile, targetFile, Win32TransferProgressRoutine, &progCtx,
                                      MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING)) {
                moved++;
                RenderTransferProgress(&progCtx, fsz.QuadPart, fsz.QuadPart, true);
                progCtx.baseDoneBytes += fsz.QuadPart;
                if (g_MoveOpts.verbose) wprintf(L"%s -> %s\n", sourceFile, targetFile);
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);

        if (*cancelled || g_Interrupted) return 1;
        wprintf(L"        %zu file(s) moved.\n", moved);
        return moved > 0 ? 0 : 1;
    }

    if (g_MoveOpts.noTargetDir) {
        wcscpy_s(finalDest, MAX_PATH_LEN, destination);
    } else if (!ResolveDestinationPath(source, destination, finalDest, MAX_PATH_LEN)) {
        wprintf(L"The system cannot find the file specified.\n");
        return 1;
    }

    if (g_MoveOpts.update && TimestampNotOlder(source, finalDest)) {
        wprintf(L"        0 file(s) moved.\n");
        return 0;
    }

    if (!CheckOverwritePermission(finalDest, promptOverwrite, noClobber, dryRun, autoAll, cancelled)) {
        if (*cancelled) return 1;
        wprintf(L"        0 file(s) moved.\n");
        return 0;
    }

    if (dryRun) {
        wprintf(L"  [DRY-RUN] Would move: %s -> %s\n", source, finalDest);
        wprintf(L"        1 file(s) moved.\n");
        return 0;
    }

    uint64_t fsz = QuerySingleFileSize(source);
    progCtx.totalFiles = 1;
    progCtx.fileIndex = 1;
    progCtx.grandTotalBytes = fsz;
    progCtx.currentFileBytes = fsz;
    progCtx.fileName = source;
    if (progCtx.showProgress && progCtx.isTty) {
        wprintf(L"  Moving %s -> %s\n", source, finalDest);
    }

    if (!MoveFileWithProgressW(source, finalDest, Win32TransferProgressRoutine, &progCtx,
                               MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING)) {
        wprintf(L"The system cannot find the file specified.\n");
        return 1;
    }
    RenderTransferProgress(&progCtx, fsz, fsz, true);
    if (g_MoveOpts.verbose) wprintf(L"%s -> %s\n", source, finalDest);
    wprintf(L"        1 file(s) moved.\n");
    return 0;
}

int Builtin_Mv(wchar_t *args) {
    g_MoveUnixStyle = true;
    int rc = Builtin_Move(args, false);
    g_MoveUnixStyle = false;
    return rc;
}

int Builtin_Move(wchar_t *args, bool renameOnly) {
    if (renameOnly) return RenameFiles(args);

    memset(&g_MoveOpts, 0, sizeof(g_MoveOpts));
    g_MoveOpts.showProgress = true;
    wchar_t copyCmdEnv[64] = {0};
    if (GetEnvironmentVariableW(L"COPYCMD", copyCmdEnv, _countof(copyCmdEnv)) > 0) {
        if (_wcsicmp(copyCmdEnv, L"/-y") == 0 || _wcsicmp(copyCmdEnv, L"-i") == 0) {
            g_MoveOpts.promptOverwrite = true;
        }
    }

    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t tDirToken[MAX_PATH_LEN];
    wchar_t *operands[MAX_COPY_OPERANDS];
    size_t operandCount = 0;
    wchar_t *targetDir = NULL;
    wchar_t *destArg = NULL;
    size_t srcCount = 0;
    bool autoAll = false;
    bool cancelled = false;
    int rc = 0;

    while (ReadTokenEx(&cursor, token, MAX_PATH_LEN, true)) {
        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"Usage: move [/Y|/-Y] [-n] [/dryrun] [-q|--progress] <source> <destination>\n");
            wprintf(L"  /Y  Overwrite without prompting.  /-Y  Prompt before overwriting.\n");
            wprintf(L"  /?  Show this help.\n");
            goto cleanup;
        }
        if (_wcsicmp(token, L"/y") == 0 || _wcsicmp(token, L"-f") == 0 || _wcsicmp(token, L"--force") == 0) {
            g_MoveOpts.promptOverwrite = false;
            g_MoveOpts.noClobber = false;
            continue;
        }
        if (_wcsicmp(token, L"/-y") == 0 || _wcsicmp(token, L"-i") == 0 ||
            _wcsicmp(token, L"/p") == 0 || _wcsicmp(token, L"/confirm") == 0 ||
            _wcsicmp(token, L"--confirm") == 0) {
            g_MoveOpts.promptOverwrite = true;
            continue;
        }
        if (_wcsicmp(token, L"-n") == 0 || _wcsicmp(token, L"/n") == 0 ||
            _wcsicmp(token, L"--no-clobber") == 0) {
            g_MoveOpts.noClobber = true;
            continue;
        }
        if (_wcsicmp(token, L"/dryrun") == 0 || _wcsicmp(token, L"--dry-run") == 0 ||
            _wcsicmp(token, L"/whatif") == 0 || _wcsicmp(token, L"--what-if") == 0) {
            g_MoveOpts.dryRun = true;
            continue;
        }
        if (_wcsicmp(token, L"-q") == 0 || _wcsicmp(token, L"/q") == 0 ||
            _wcsicmp(token, L"--quiet") == 0 || _wcsicmp(token, L"--no-progress") == 0) {
            g_MoveOpts.showProgress = false;
            continue;
        }
        if (_wcsicmp(token, L"-P") == 0 || _wcsicmp(token, L"--progress") == 0 ||
            _wcsicmp(token, L"/progress") == 0) {
            g_MoveOpts.showProgress = true;
            continue;
        }
        if (g_MoveUnixStyle) {
            if (wcscmp(token, L"-v") == 0) { g_MoveOpts.verbose = true; continue; }
            if (wcscmp(token, L"-u") == 0) { g_MoveOpts.update = true; continue; }
            if (wcscmp(token, L"-T") == 0) { g_MoveOpts.noTargetDir = true; continue; }
            if (wcscmp(token, L"-t") == 0) {
                if (!ReadTokenEx(&cursor, tDirToken, MAX_PATH_LEN, true)) {
                    wprintf(L"mv: option requires an argument -- 't'\n");
                    rc = 1;
                    goto cleanup;
                }
                free(targetDir);
                targetDir = _wcsdup(tDirToken);
                if (!targetDir) { rc = 1; goto cleanup; }
                continue;
            }
        }
        if (operandCount >= MAX_COPY_OPERANDS) {
            wprintf(L"Usage: move [/-y|-i|-n] [/dryrun] [--progress|-q] <source> <destination>\n");
            rc = 1;
            goto cleanup;
        }
        operands[operandCount] = _wcsdup(token);
        if (!operands[operandCount]) { rc = 1; goto cleanup; }
        operandCount++;
    }

    if (!g_MoveUnixStyle && operandCount != 2) {
        wprintf(L"Usage: move <source> <destination>\n");
        rc = 1;
        goto cleanup;
    }

    if (targetDir && g_MoveOpts.noTargetDir) {
        wprintf(L"mv: cannot combine -t and -T\n");
        rc = 1;
        goto cleanup;
    }

    if (targetDir) {
        destArg = targetDir;
        srcCount = operandCount;
    } else if (operandCount >= 2) {
        destArg = operands[operandCount - 1];
        srcCount = operandCount - 1;
    }

    if (srcCount == 0) {
        wprintf(L"Usage: move <source> <destination>\n");
        rc = 1;
        goto cleanup;
    }

    if (g_MoveOpts.noTargetDir && srcCount > 1) {
        wprintf(L"mv: extra operand '%s'\n", operands[operandCount - 1]);
        rc = 1;
        goto cleanup;
    }

    if (g_MoveOpts.noTargetDir && wcspbrk(operands[0], L"*?") != NULL) {
        wprintf(L"mv: -T cannot be used with a wildcard source\n");
        rc = 1;
        goto cleanup;
    }

    if (!g_MoveOpts.noTargetDir && (srcCount > 1 || targetDir)) {
        DWORD destAttr = GetFileAttributesW(destArg);
        if (destAttr == INVALID_FILE_ATTRIBUTES || !(destAttr & FILE_ATTRIBUTE_DIRECTORY)) {
            wprintf(L"mv: target '%s' is not a directory\n", destArg);
            rc = 1;
            goto cleanup;
        }
    }

    for (size_t i = 0; i < srcCount; i++) {
        if (g_Interrupted || cancelled) break;
        if (MoveOperand(operands[i], destArg, &autoAll, &cancelled) != 0) rc = 1;
    }
    if (cancelled || g_Interrupted) {
        wprintf(L"move: Operation cancelled.\n");
        rc = 1;
    }

cleanup:
    for (size_t i = 0; i < operandCount; i++) free(operands[i]);
    free(targetDir);
    return rc;
}

static int DeleteWildcardFilesRecursiveDepth(const wchar_t *baseDir, const wchar_t *pattern, bool force, bool recursive, bool prompt, bool *autoAll, bool *cancelled, bool dryRun, bool recycle, int depth) {
    if (depth > 64 || g_Interrupted || (cancelled && *cancelled)) return 0;
    wchar_t searchPath[MAX_PATH_LEN];
    if (baseDir && *baseDir) {
        swprintf_s(searchPath, MAX_PATH_LEN, L"%s\\%s", baseDir, pattern);
    } else {
        wcscpy_s(searchPath, MAX_PATH_LEN, pattern);
    }

    int deleted = 0;
    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(searchPath, &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (g_Interrupted || (cancelled && *cancelled)) break;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            wchar_t fullFile[MAX_PATH_LEN];
            if (baseDir && *baseDir) {
                swprintf_s(fullFile, MAX_PATH_LEN, L"%s\\%s", baseDir, fd.cFileName);
            } else {
                wcscpy_s(fullFile, MAX_PATH_LEN, fd.cFileName);
            }
            if (prompt && !dryRun && !(autoAll && *autoAll)) {
                wprintf(L"Delete %s? [Y]es, [N]o, [A]ll, [C]ancel: ", fullFile);
                fflush(stdout);
                wchar_t ch = XdelReadChoice();
                if (ch == L'c' || ch == L'C' || ch == L'q' || ch == L'Q') {
                    if (cancelled) *cancelled = true;
                    break;
                }
                if (ch == L'a' || ch == L'A') {
                    if (autoAll) *autoAll = true;
                } else if (ch != L'y' && ch != L'Y') {
                    continue;
                }
            }
            if (dryRun) {
                wprintf(L"  [DRY-RUN] Would %s: %s\n", recycle ? L"recycle" : L"delete", fullFile);
                deleted++;
                continue;
            }
            if (force && (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY)) {
                SetFileAttributesW(fullFile, fd.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
            }
            if (recycle) {
                if (CmdcRecycleFileOrDir(fullFile)) {
                    CmdcWriteAuditLog(L"del", L"RECYCLE", fullFile);
                    deleted++;
                }
            } else if (DeleteFileW(fullFile)) {
                CmdcWriteAuditLog(L"del", L"DELETE", fullFile);
                deleted++;
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }

    if (recursive && !g_Interrupted && !(cancelled && *cancelled)) {
        wchar_t dirSearch[MAX_PATH_LEN];
        if (baseDir && *baseDir) {
            swprintf_s(dirSearch, MAX_PATH_LEN, L"%s\\*", baseDir);
        } else {
            wcscpy_s(dirSearch, MAX_PATH_LEN, L"*");
        }
        HANDLE hDir = FindFirstFileW(dirSearch, &fd);
        if (hDir != INVALID_HANDLE_VALUE) {
            do {
                if (g_Interrupted || (cancelled && *cancelled)) break;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                wchar_t subDir[MAX_PATH_LEN];
                if (baseDir && *baseDir) {
                    swprintf_s(subDir, MAX_PATH_LEN, L"%s\\%s", baseDir, fd.cFileName);
                } else {
                    wcscpy_s(subDir, MAX_PATH_LEN, fd.cFileName);
                }
                deleted += DeleteWildcardFilesRecursiveDepth(subDir, pattern, force, true, prompt, autoAll, cancelled, dryRun, recycle, depth + 1);
            } while (FindNextFileW(hDir, &fd));
            FindClose(hDir);
        }
    }
    return deleted;
}

static bool IsDelOptionToken(const wchar_t *token, bool *recursive, bool *force, bool *prompt, bool *confirm, bool *dryRun, bool *recycle) {
    if (_wcsicmp(token, L"-r") == 0 || _wcsicmp(token, L"-R") == 0 || _wcsicmp(token, L"/s") == 0) {
        if (recursive) *recursive = true;
        return true;
    }
    if (_wcsicmp(token, L"-f") == 0 || _wcsicmp(token, L"/f") == 0 ||
        _wcsicmp(token, L"/q") == 0 || _wcsicmp(token, L"-q") == 0 ||
        _wcsicmp(token, L"/y") == 0 || _wcsicmp(token, L"-y") == 0) {
        if (force) *force = true;
        return true;
    }
    if (_wcsicmp(token, L"-rf") == 0 || _wcsicmp(token, L"-fr") == 0) {
        if (recursive) *recursive = true;
        if (force) *force = true;
        return true;
    }
    if (_wcsicmp(token, L"/p") == 0 || _wcsicmp(token, L"-i") == 0) {
        if (prompt) *prompt = true;
        return true;
    }
    if (_wcsicmp(token, L"/confirm") == 0 || _wcsicmp(token, L"--confirm") == 0 || _wcsicmp(token, L"/c") == 0) {
        if (confirm) *confirm = true;
        return true;
    }
    if (_wcsicmp(token, L"/dryrun") == 0 || _wcsicmp(token, L"--dry-run") == 0 ||
        _wcsicmp(token, L"/whatif") == 0 || _wcsicmp(token, L"--what-if") == 0) {
        if (dryRun) *dryRun = true;
        return true;
    }
    if (_wcsicmp(token, L"/recycle") == 0 || _wcsicmp(token, L"--recycle") == 0 ||
        _wcsicmp(token, L"/trash") == 0 || _wcsicmp(token, L"--trash") == 0) {
        if (recycle) *recycle = true;
        return true;
    }
    return false;
}

static int DelRun(wchar_t *args, bool unixMode);

int Builtin_Del(wchar_t *args) {
    return DelRun(args, false);
}

int Builtin_Rm(wchar_t *args) {
    return DelRun(args, true);
}

static int DelRun(wchar_t *args, bool unixMode) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    bool recursive = false;
    bool force = false;
    bool prompt = false;
    bool confirm = false;
    bool dryRun = false;
    bool recycle = false;
    bool autoAll = false;
    bool cancelled = false;
    bool verbose = false;
    bool dirOnly = false;
    bool endOpts = false;
    size_t targetCount = 0;
    int status = 0;

    while (ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
        if (!endOpts && (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"/h") == 0 || _wcsicmp(token, L"-h") == 0 ||
            _wcsicmp(token, L"--help") == 0)) {
            wprintf(L"Usage: del [-r|/s] [-f|/y] [-d] [-v] [/p|-i] [/c|/confirm] [/dryrun] [/recycle] <file or wildcard>...\n");
            return 0;
        }
        if (!endOpts && wcscmp(token, L"--") == 0) { endOpts = true; continue; }
        if (!endOpts && _wcsicmp(token, L"-v") == 0) { verbose = true; continue; }
        if (!endOpts && _wcsicmp(token, L"-d") == 0) { dirOnly = true; continue; }
        if (!endOpts && IsDelOptionToken(token, &recursive, &force, &prompt, &confirm, &dryRun, &recycle)) {
            continue;
        }
        targetCount++;
    }

    if (targetCount == 0) {
        wprintf(L"The syntax of the command is incorrect.\n");
        return 1;
    }

    cursor = args;
    endOpts = false;
    while (!g_Interrupted && !cancelled && ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
        if (!endOpts && wcscmp(token, L"--") == 0) { endOpts = true; continue; }
        if (!endOpts && (_wcsicmp(token, L"-v") == 0 || _wcsicmp(token, L"-d") == 0)) continue;
        if (!endOpts && IsDelOptionToken(token, NULL, NULL, NULL, NULL, NULL, NULL)) {
            continue;
        }

        if (wcspbrk(token, L"*?") != NULL) {
            wchar_t dirPart[MAX_PATH_LEN] = {0};
            wchar_t patPart[MAX_PATH_LEN] = {0};
            const wchar_t *lastSlash = wcsrchr(token, L'\\');
            const wchar_t *fwdSlash = wcsrchr(token, L'/');
            if (fwdSlash > lastSlash) lastSlash = fwdSlash;
            if (lastSlash) {
                size_t dLen = (size_t)(lastSlash - token);
                if (dLen == 0) {
                    wcscpy_s(dirPart, _countof(dirPart), L"\\");
                } else if (dLen == 2 && token[1] == L':') {
                    wcsncpy_s(dirPart, _countof(dirPart), token, 3);
                    dirPart[3] = L'\0';
                } else {
                    wcsncpy_s(dirPart, _countof(dirPart), token, dLen);
                    dirPart[dLen] = L'\0';
                }
                wcscpy_s(patPart, _countof(patPart), lastSlash + 1);
            } else if (iswalpha(token[0]) && token[1] == L':') {
                wcsncpy_s(dirPart, _countof(dirPart), token, 2);
                dirPart[2] = L'\0';
                wcscpy_s(patPart, _countof(patPart), token + 2);
            } else {
                wcscpy_s(patPart, _countof(patPart), token);
            }

            const wchar_t *checkDir = dirPart[0] ? dirPart : L".";
            if (XdelIsProtectedSystemPath(checkDir, patPart, recursive)) {
                wprintf(L"del: Security guard blocked mass deletion on protected path '%s'.\n", checkDir);
                status = 1;
                continue;
            }

            if (confirm && !force && !dryRun && !autoAll) {
                wprintf(L"Confirm deletion of '%s'%s? [Y]es, [N]o, [C]ancel: ", token, recursive ? L" (recursive)" : L"");
                fflush(stdout);
                wchar_t ch = XdelReadChoice();
                if (ch == L'c' || ch == L'C' || ch == L'q' || ch == L'Q') {
                    cancelled = true;
                    break;
                }
                if (ch != L'y' && ch != L'Y') {
                    continue;
                }
            }

            int count = DeleteWildcardFilesRecursiveDepth(dirPart[0] ? dirPart : NULL, patPart, force, recursive, prompt, &autoAll, &cancelled, dryRun, recycle, 0);
            if (cancelled) break;
            if (count == 0 && !force) {
                wprintf(L"Could Not Find %s\n", token);
                status = 1;
            }
            continue;
        }

        if (XdelIsProtectedSystemPath(token, L"*", true)) {
            wprintf(L"del: Security guard blocked deletion on protected path '%s'.\n", token);
            status = 1;
            continue;
        }

        DWORD attr = GetFileAttributesW(token);
        if (attr == INVALID_FILE_ATTRIBUTES) {
            if (!force) {
                wprintf(L"Could Not Find %s\n", token);
                status = 1;
            }
            continue;
        }

        if ((confirm || prompt) && !force && !dryRun && !autoAll) {
            wprintf(L"Delete %s? [Y]es, [N]o, [A]ll, [C]ancel: ", token);
            fflush(stdout);
            wchar_t ch = XdelReadChoice();
            if (ch == L'c' || ch == L'C' || ch == L'q' || ch == L'Q') {
                cancelled = true;
                break;
            }
            if (ch == L'a' || ch == L'A') {
                autoAll = true;
            } else if (ch != L'y' && ch != L'Y') {
                continue;
            }
        }

        if (attr & FILE_ATTRIBUTE_DIRECTORY) {
            if (!recursive && dirOnly) {
                if (dryRun) {
                    wprintf(L"  [DRY-RUN] Would remove directory: %s\n", token);
                } else if (RemoveDirectoryW(token)) {
                    CmdcWriteAuditLog(L"del", L"DELETE_DIR", token);
                    if (verbose) wprintf(L"removed directory '%s'\n", token);
                } else {
                    if (GetLastError() == ERROR_DIR_NOT_EMPTY) {
                        fwprintf(stderr, L"rm: %s: Directory not empty\n", token);
                    } else {
                        wprintf(L"Could not remove directory %s\n", token);
                    }
                    status = 1;
                }
            } else if (!recursive) {
                if (unixMode) {
                    fwprintf(stderr, L"rm: %s: is a directory\n", token);
                } else {
                    wprintf(L"Could not remove directory %s\n", token);
                }
                status = 1;
            } else if (dryRun) {
                wprintf(L"  [DRY-RUN] Would %s directory tree: %s\n", recycle ? L"recycle" : L"remove", token);
            } else if (recycle ? CmdcRecycleFileOrDir(token) : RemoveDirectoryRecursiveW(token)) {
                CmdcWriteAuditLog(L"del", recycle ? L"RECYCLE_DIR" : L"DELETE_DIR", token);
                if (verbose) wprintf(L"removed directory '%s'\n", token);
            } else {
                wprintf(L"Could not remove directory %s\n", token);
                status = 1;
            }
        } else {
            if (dryRun) {
                wprintf(L"  [DRY-RUN] Would %s: %s\n", recycle ? L"recycle" : L"delete", token);
            } else {
                if (force && (attr & FILE_ATTRIBUTE_READONLY)) {
                    SetFileAttributesW(token, attr & ~FILE_ATTRIBUTE_READONLY);
                }
                if (recycle ? CmdcRecycleFileOrDir(token) : (DeleteFileW(token) != FALSE)) {
                    CmdcWriteAuditLog(L"del", recycle ? L"RECYCLE" : L"DELETE", token);
                    if (verbose) wprintf(L"removed '%s'\n", token);
                } else {
                    wprintf(L"Could Not Delete %s (Error %lu)\n", token, GetLastError());
                    status = 1;
                }
            }
        }
    }

    if (cancelled || g_Interrupted) {
        wprintf(L"del: Operation cancelled.\n");
        return 1;
    }
    return status;
}

int Builtin_Ren(wchar_t *args) {
    return Builtin_Move(args, true);
}

int Builtin_Md(wchar_t *path) {
    wchar_t *cursor = path;
    wchar_t token[MAX_PATH_LEN];
    size_t count = 0;
    bool verbose = false;
    int status = 0;

    while (ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"/h") == 0 ||
            _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"Usage: md [drive:]path [...]\n");
            wprintf(L"Creates the named directories, including any missing parents.\n");
            wprintf(L"  /?  Show this help.  /H  Same as /?.\n");
            return 0;
        }
        if (wcscmp(token, L"-p") == 0 || _wcsicmp(token, L"/p") == 0) {
            continue;
        }
        if (wcscmp(token, L"-v") == 0) {
            verbose = true;
            continue;
        }
        count++;
        DWORD attr = GetFileAttributesW(token);
        if (attr != INVALID_FILE_ATTRIBUTES) {
            wprintf(L"A subdirectory or file %s already exists.\n", token);
            status = 1;
            continue;
        }
        bool ok = CreateDirectoryRecursiveW(token);
        if (!ok) {
            wprintf(L"A subdirectory or file %s already exists or path is invalid.\n", token);
            status = 1;
        } else if (verbose) {
            wprintf(L"mkdir: created directory '%s'\n", token);
        }
    }
    if (count == 0) {
        wprintf(L"The syntax of the command is incorrect.\n");
        return 1;
    }
    return status;
}

static bool IsRdOptionToken(const wchar_t *token, bool *recursive, bool *quiet, bool *confirm, bool *dryRun) {
    if (_wcsicmp(token, L"/s") == 0 || _wcsicmp(token, L"-r") == 0) {
        if (recursive) *recursive = true;
        return true;
    }
    if (_wcsicmp(token, L"-rf") == 0 || _wcsicmp(token, L"/s/q") == 0 || _wcsicmp(token, L"/q/s") == 0) {
        if (recursive) *recursive = true;
        if (quiet) *quiet = true;
        return true;
    }
    if (_wcsicmp(token, L"/q") == 0 || _wcsicmp(token, L"-q") == 0 ||
        _wcsicmp(token, L"/y") == 0 || _wcsicmp(token, L"-y") == 0) {
        if (quiet) *quiet = true;
        return true;
    }
    if (_wcsicmp(token, L"/confirm") == 0 || _wcsicmp(token, L"--confirm") == 0 ||
        _wcsicmp(token, L"/c") == 0 || _wcsicmp(token, L"/p") == 0 || _wcsicmp(token, L"-i") == 0) {
        if (confirm) *confirm = true;
        return true;
    }
    if (_wcsicmp(token, L"/dryrun") == 0 || _wcsicmp(token, L"--dry-run") == 0 ||
        _wcsicmp(token, L"/whatif") == 0 || _wcsicmp(token, L"--what-if") == 0) {
        if (dryRun) *dryRun = true;
        return true;
    }
    return false;
}

static int RemoveDirAndParents(const wchar_t *path, bool verbose) {
    wchar_t cur[MAX_PATH_LEN];
    wcscpy_s(cur, MAX_PATH_LEN, path);
    size_t len = wcslen(cur);
    while (len > 1 && (cur[len - 1] == L'\\' || cur[len - 1] == L'/')) cur[--len] = L'\0';
    for (;;) {
        if (verbose) wprintf(L"rmdir: removing directory, '%s'\n", cur);
        if (!RemoveDirectoryW(cur)) {
            DWORD err = GetLastError();
            if (err == ERROR_DIR_NOT_EMPTY) {
                wprintf(L"rmdir: failed to remove '%s': Directory not empty\n", cur);
            } else if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
                wprintf(L"rmdir: failed to remove '%s': No such file or directory\n", cur);
            } else {
                wprintf(L"rmdir: failed to remove '%s': Error %lu\n", cur, err);
            }
            return 1;
        }
        wchar_t *slash = wcsrchr(cur, L'\\');
        wchar_t *fwd = wcsrchr(cur, L'/');
        if (fwd > slash) slash = fwd;
        if (!slash || slash == cur) return 0;
        *slash = L'\0';
    }
}

int Builtin_Rd(wchar_t *path) {
    wchar_t *cursor = path;
    wchar_t token[MAX_PATH_LEN];
    bool recursive = false;
    bool parents = false;
    bool verbose = false;
    bool quiet = false;
    bool confirm = false;
    bool dryRun = false;
    size_t count = 0;
    int status = 0;

    while (ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"/h") == 0 ||
            _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"Usage: rd [/S] [/Q] [drive:]path [...]\n");
            wprintf(L"  /S  Remove the directory tree, including files and subdirectories.\n");
            wprintf(L"  /Q  Quiet mode; do not ask for confirmation.\n");
            wprintf(L"  /?  Show this help.  /H  Same as /?.\n");
            return 0;
        }
        if (wcscmp(token, L"-p") == 0) { parents = true; continue; }
        if (wcscmp(token, L"-v") == 0) { verbose = true; continue; }
        if (IsRdOptionToken(token, &recursive, &quiet, &confirm, &dryRun)) continue;
        count++;
    }
    if (count == 0) {
        wprintf(L"The syntax of the command is incorrect.\n");
        return 1;
    }

    cursor = path;
    while (!g_Interrupted && ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
        if (wcscmp(token, L"-p") == 0 || wcscmp(token, L"-v") == 0) continue;
        if (IsRdOptionToken(token, NULL, NULL, NULL, NULL)) continue;

        if (XdelIsProtectedSystemPath(token, L"*", true)) {
            wprintf(L"rmdir: Security guard blocked removal of protected path '%s'.\n", token);
            status = 1;
            continue;
        }

        if (confirm && !quiet && !dryRun) {
            wprintf(L"Remove directory '%s'%s? [Y]es, [N]o, [C]ancel: ", token, recursive ? L" and all subdirectories" : L"");
            fflush(stdout);
            wchar_t ch = XdelReadChoice();
            if (ch == L'c' || ch == L'C' || ch == L'q' || ch == L'Q') {
                wprintf(L"rmdir: Operation cancelled.\n");
                return 1;
            }
            if (ch != L'y' && ch != L'Y') {
                continue;
            }
        }

        if (dryRun) {
            DWORD attr = GetFileAttributesW(token);
            if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
                wprintf(L"The system cannot find the path specified: %s\n", token);
                status = 1;
            } else {
                wprintf(L"  [DRY-RUN] Would remove directory%s: %s\n", recursive ? L" tree" : L"", token);
            }
            continue;
        }

        if (parents && !recursive) {
            status |= RemoveDirAndParents(token, verbose);
            continue;
        }
        if (verbose) wprintf(L"rmdir: removing directory, '%s'\n", token);
        bool ok = recursive ? RemoveDirectoryRecursiveW(token) : (RemoveDirectoryW(token) != 0);
        if (ok) {
            CmdcWriteAuditLog(L"rmdir", recursive ? L"REMOVE_TREE" : L"REMOVE_DIR", token);
        } else {
            wprintf(L"The system cannot remove the directory %s.\n", token);
            status = 1;
        }
    }
    return status;
}

static void StatPrintFormat(const wchar_t *fmt, const wchar_t *path, const WIN32_FILE_ATTRIBUTE_DATA *fad) {
    ULARGE_INTEGER sz;
    sz.HighPart = fad->nFileSizeHigh;
    sz.LowPart = fad->nFileSizeLow;
    FILETIME lft;
    SYSTEMTIME st;
    FileTimeToLocalFileTime(&fad->ftLastWriteTime, &lft);
    FileTimeToSystemTime(&lft, &st);
    ULARGE_INTEGER ft;
    ft.HighPart = fad->ftLastWriteTime.dwHighDateTime;
    ft.LowPart = fad->ftLastWriteTime.dwLowDateTime;
    unsigned long long epoch = (ft.QuadPart - 116444736000000000ULL) / 10000000ULL;
    bool isDir = (fad->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

    for (const wchar_t *p = fmt; *p; p++) {
        if (*p == L'\\' && p[1]) {
            p++;
            switch (*p) {
            case L'n': putwchar(L'\n'); break;
            case L't': putwchar(L'\t'); break;
            case L'\\': putwchar(L'\\'); break;
            default: putwchar(L'\\'); putwchar(*p); break;
            }
        } else if (*p == L'%' && p[1]) {
            p++;
            switch (*p) {
            case L'n': wprintf(L"%s", path); break;
            case L's': wprintf(L"%llu", sz.QuadPart); break;
            case L'F': wprintf(L"%s", isDir ? L"directory" : L"regular file"); break;
            case L'Y': wprintf(L"%llu", epoch); break;
            case L'y':
                wprintf(L"%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
                break;
            case L'%': putwchar(L'%'); break;
            default: putwchar(L'%'); putwchar(*p); break;
            }
        } else {
            putwchar(*p);
        }
    }
}

int Builtin_Stat(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t path[MAX_PATH_LEN] = {0};
    wchar_t format[MAX_PATH_LEN] = {0};
    bool haveFormat = false;
    bool havePath = false;
    bool endOfOptions = false;
    bool usageError = false;

    while (!usageError && ReadTokenEx(&cursor, token, MAX_PATH_LEN, true)) {
        if (!endOfOptions && wcscmp(token, L"--") == 0) {
            endOfOptions = true;
        } else if (!endOfOptions && wcscmp(token, L"-c") == 0) {
            if (!ReadTokenEx(&cursor, format, MAX_PATH_LEN, true)) usageError = true;
            haveFormat = true;
        } else if (!endOfOptions && _wcsnicmp(token, L"--format=", 9) == 0) {
            wcscpy_s(format, MAX_PATH_LEN, token + 9);
            haveFormat = true;
        } else if (havePath) {
            usageError = true;
        } else {
            wcscpy_s(path, MAX_PATH_LEN, token);
            havePath = true;
        }
    }
    if (usageError || !havePath) {
        wprintf(L"Usage: stat [-c FORMAT] <path>\n");
        return 1;
    }
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) {
        wprintf(L"stat: cannot stat '%s': No such file or directory\n", path);
        return 1;
    }
    if (haveFormat) {
        StatPrintFormat(format, path, &fad);
        wprintf(L"\n");
        return 0;
    }
    ULARGE_INTEGER sz;
    sz.HighPart = fad.nFileSizeHigh;
    sz.LowPart = fad.nFileSizeLow;

    FILETIME lft;
    SYSTEMTIME st;
    FileTimeToLocalFileTime(&fad.ftLastWriteTime, &lft);
    FileTimeToSystemTime(&lft, &st);

    wprintf(L"  File: %s\n", path);
    wprintf(L"  Size: %llu bytes\n", sz.QuadPart);
    wprintf(L"  Type: %s\n", (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? L"Directory" : L"Regular File");
    wprintf(L"Modify: %04d-%02d-%02d %02d:%02d:%02d\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    wprintf(L" Access: %s%s%s%s\n",
            (fad.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? L"r--" : L"rw-",
            (fad.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) ? L" (hidden)" : L"",
            (fad.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) ? L" (system)" : L"",
            (fad.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE) ? L" (archive)" : L"");
    return 0;
}

/* Parses a truncate size: optional +/- prefix, digits, optional K/M/G/T suffix (powers of 1024). */
static bool ParseTruncateSize(const wchar_t *text, long long *value, wchar_t *sign) {
    *sign = L'\0';
    if (*text == L'+' || *text == L'-') {
        *sign = *text;
        text++;
    }
    if (!iswdigit(*text)) return false;

    wchar_t *end = NULL;
    errno = 0;
    unsigned long long n = wcstoull(text, &end, 10);
    if (errno == ERANGE) return false;

    unsigned long long mult = 1;
    if (*end) {
        switch (towupper(*end)) {
            case L'K': mult = 1024ULL; break;
            case L'M': mult = 1024ULL * 1024ULL; break;
            case L'G': mult = 1024ULL * 1024ULL * 1024ULL; break;
            case L'T': mult = 1024ULL * 1024ULL * 1024ULL * 1024ULL; break;
            default: return false;
        }
        end++;
        if (*end) return false;
    }
    if (n > 0x7FFFFFFFFFFFFFFFULL / mult) return false;
    *value = (long long)(n * mult);
    return true;
}

static long long TruncateTargetSize(long long current, long long n, wchar_t sign) {
    if (sign == L'+') return current + n;
    if (sign == L'-') return current > n ? current - n : 0;
    return n;
}

int Builtin_Truncate(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t sizeText[64] = {0};
    wchar_t refFile[MAX_PATH_LEN] = {0};
    bool haveSize = false;
    bool haveRef = false;
    bool noCreate = false;
    bool confirm = false;
    bool dryRun = false;
    bool force = false;
    wchar_t **files = NULL;
    size_t fileCount = 0;
    size_t fileCap = 0;
    int rc = 0;

    while (ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
        if (wcscmp(token, L"-s") == 0) {
            ReadPathToken(&cursor, sizeText, _countof(sizeText));
            haveSize = true;
        } else if (wcscmp(token, L"-r") == 0) {
            ReadPathToken(&cursor, refFile, _countof(refFile));
            haveRef = true;
        } else if (wcscmp(token, L"-c") == 0) {
            noCreate = true;
        } else if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"Shrinks or extends each file to a specified size.\n\n"
                    L"TRUNCATE [-c] (-s size | -r rfile) file ...\n\n"
                    L"   -s size   New size in bytes; K, M, G, T suffixes (1024-based).\n"
                    L"             A leading + or - resizes relative to the current size.\n"
                    L"   -r file   Use the size of rfile.\n"
                    L"   -c        Do not create files that do not exist.\n"
                    L"   /confirm  Ask before truncating each file (also /c, /p, -i).\n"
                    L"   /dryrun   Show what would be truncated without changing files.\n"
                    L"   /y, -f    Do not prompt.\n");
            free(files);
            return 0;
        } else if (_wcsicmp(token, L"/confirm") == 0 || _wcsicmp(token, L"--confirm") == 0 ||
                   _wcsicmp(token, L"/c") == 0 || _wcsicmp(token, L"/p") == 0 || _wcsicmp(token, L"-i") == 0) {
            confirm = true;
        } else if (_wcsicmp(token, L"/dryrun") == 0 || _wcsicmp(token, L"--dry-run") == 0 ||
                   _wcsicmp(token, L"/whatif") == 0 || _wcsicmp(token, L"--what-if") == 0) {
            dryRun = true;
        } else if (_wcsicmp(token, L"/y") == 0 || _wcsicmp(token, L"-y") == 0 || _wcsicmp(token, L"-f") == 0) {
            force = true;
        } else if (wcscmp(token, L"-o") == 0) {
            wprintf(L"truncate: -o (I/O blocks) is not supported\n");
            rc = 1;
            break;
        } else {
            if (fileCount == fileCap) {
                size_t newCap = fileCap ? fileCap * 2 : 8;
                wchar_t **grown = (wchar_t **)realloc(files, newCap * sizeof(wchar_t *));
                if (!grown) { rc = 1; break; }
                files = grown;
                fileCap = newCap;
            }
            files[fileCount] = _wcsdup(token);
            if (!files[fileCount]) { rc = 1; break; }
            fileCount++;
        }
    }

    long long n = 0;
    wchar_t sign = L'\0';
    long long refSize = 0;
    bool sizeValid = false;
    if (rc == 0 && haveSize && haveRef) {
        wprintf(L"truncate: -s and -r cannot be used together\n");
        rc = 1;
    } else if (rc == 0 && haveSize) {
        if (!ParseTruncateSize(sizeText, &n, &sign)) {
            wprintf(L"truncate: invalid size '%s'\n", sizeText);
            rc = 1;
        } else {
            sizeValid = true;
        }
    } else if (rc == 0 && haveRef) {
        WIN32_FILE_ATTRIBUTE_DATA refInfo;
        if (!GetFileAttributesExW(refFile, GetFileExInfoStandard, &refInfo)) {
            wprintf(L"truncate: cannot stat '%s'\n", refFile);
            rc = 1;
        } else {
            refSize = (long long)(((ULONGLONG)refInfo.nFileSizeHigh << 32) | refInfo.nFileSizeLow);
            n = refSize;
            sizeValid = true;
        }
    }

    if (rc == 0 && (!sizeValid || fileCount == 0)) {
        wprintf(L"Usage: truncate [-c] (-s size | -r rfile) file ...\n");
        rc = 1;
    }

    bool ready = rc == 0 && sizeValid && fileCount > 0;
    for (size_t i = 0; ready && i < fileCount; i++) {
        const wchar_t *name = files[i];
        if (XdelIsProtectedSystemPath((wchar_t *)name, L"*", true)) {
            wprintf(L"truncate: Security guard blocked truncation on protected path '%s'.\n", name);
            rc = 1;
            continue;
        }

        WIN32_FILE_ATTRIBUTE_DATA info;
        bool exists = GetFileAttributesExW(name, GetFileExInfoStandard, &info);
        if (!exists && noCreate) continue;
        if (exists && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            wprintf(L"truncate: '%s' is a directory\n", name);
            rc = 1;
            continue;
        }
        long long current = exists ? (long long)(((ULONGLONG)info.nFileSizeHigh << 32) | info.nFileSizeLow) : 0;
        long long target = TruncateTargetSize(current, n, sign);

        if (dryRun) {
            wprintf(L"  [DRY-RUN] Would truncate '%s' to %lld bytes\n", name, target);
            continue;
        }
        if (confirm && !force) {
            wprintf(L"Truncate '%s' to %lld bytes? [Y]es, [N]o, [C]ancel: ", name, target);
            fflush(stdout);
            wchar_t ch = XdelReadChoice();
            if (ch != L'y' && ch != L'Y') {
                wprintf(L"truncate: Operation cancelled.\n");
                rc = 1;
                continue;
            }
        }

        HANDLE h = CreateFileW(name, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            wprintf(L"truncate: cannot open '%s'\n", name);
            rc = 1;
            continue;
        }
        LARGE_INTEGER li;
        li.QuadPart = target;
        if (!SetFilePointerEx(h, li, NULL, FILE_BEGIN) || !SetEndOfFile(h)) {
            wprintf(L"truncate: cannot resize '%s'\n", name);
            rc = 1;
        } else {
            CmdcWriteAuditLog(L"truncate", L"TRUNCATE", name);
        }
        CloseHandle(h);
    }

    for (size_t i = 0; i < fileCount; i++) free(files[i]);
    free(files);
    return rc;
}

static int TouchDigits(const wchar_t *s, size_t n) {
    int v = 0;
    for (size_t i = 0; i < n; i++) v = v * 10 + (s[i] - L'0');
    return v;
}

static bool TouchParseStamp(const wchar_t *s, SYSTEMTIME *st) {
    const wchar_t *dot = wcschr(s, L'.');
    size_t core = dot ? (size_t)(dot - s) : wcslen(s);
    if (core != 8 && core != 10 && core != 12) return false;
    for (size_t i = 0; i < core; i++) if (!iswdigit(s[i])) return false;
    if (dot && (wcslen(dot + 1) != 2 || !iswdigit(dot[1]) || !iswdigit(dot[2]))) return false;

    SYSTEMTIME now;
    GetLocalTime(&now);
    size_t p = 0;
    int year = now.wYear;
    if (core == 12) { year = TouchDigits(s, 4); p = 4; }
    else if (core == 10) { int yy = TouchDigits(s, 2); year = yy < 69 ? 2000 + yy : 1900 + yy; p = 2; }

    ZeroMemory(st, sizeof(*st));
    st->wYear = (WORD)year;
    st->wMonth = (WORD)TouchDigits(s + p, 2);
    st->wDay = (WORD)TouchDigits(s + p + 2, 2);
    st->wHour = (WORD)TouchDigits(s + p + 4, 2);
    st->wMinute = (WORD)TouchDigits(s + p + 6, 2);
    st->wSecond = dot ? (WORD)TouchDigits(dot + 1, 2) : 0;
    return st->wMonth >= 1 && st->wMonth <= 12 && st->wDay >= 1 && st->wDay <= 31 &&
           st->wHour <= 23 && st->wMinute <= 59 && st->wSecond <= 60;
}

// Parses YYYY-MM-DDThh:mm[:SS][.frac][Z|+hh:mm|-hhmm]. Fraction digits beyond
// 100ns are dropped; offsetMin is minutes east of UTC when hasOffset is set.
static bool TouchParseIso(const wchar_t *s, SYSTEMTIME *st, ULONGLONG *subTicks, bool *hasOffset, int *offsetMin) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    int n = -1;
    int got = swscanf_s(s, L"%d-%d-%dT%d:%d:%d%n", &y, &mo, &d, &h, &mi, &se, &n);
    if (got < 5) got = swscanf_s(s, L"%d-%d-%d %d:%d:%d%n", &y, &mo, &d, &h, &mi, &se, &n);
    if (got < 5) return false;
    if (got < 6) n = (int)wcslen(s);
    ZeroMemory(st, sizeof(*st));
    st->wYear = (WORD)y;
    st->wMonth = (WORD)mo;
    st->wDay = (WORD)d;
    st->wHour = (WORD)h;
    st->wMinute = (WORD)mi;
    st->wSecond = (WORD)(got >= 6 ? se : 0);

    const wchar_t *p = s + n;
    *subTicks = 0;
    *hasOffset = false;
    *offsetMin = 0;
    if (*p == L'.') {
        p++;
        ULONGLONG frac = 0;
        int digits = 0;
        while (iswdigit(*p)) {
            if (digits < 7) frac = frac * 10 + (ULONGLONG)(*p - L'0');
            digits++;
            p++;
        }
        if (digits == 0) return false;
        for (int k = digits < 7 ? digits : 7; k < 7; k++) frac *= 10;
        st->wMilliseconds = (WORD)(frac / 10000);
        *subTicks = frac % 10000;
    }
    if (*p == L'Z' || *p == L'z') {
        *hasOffset = true;
        p++;
    } else if (*p == L'+' || *p == L'-') {
        int sign = (*p == L'-') ? -1 : 1;
        p++;
        if (!iswdigit(p[0]) || !iswdigit(p[1])) return false;
        int oh = TouchDigits(p, 2);
        p += 2;
        if (*p == L':') p++;
        if (!iswdigit(p[0]) || !iswdigit(p[1])) return false;
        int om = TouchDigits(p, 2);
        p += 2;
        if (oh > 23 || om > 59) return false;
        *hasOffset = true;
        *offsetMin = sign * (oh * 60 + om);
    }
    if (*p != L'\0') return false;
    return mo >= 1 && mo <= 12 && d >= 1 && d <= 31 && h <= 23 && mi <= 59 && st->wSecond <= 60;
}

// Converts a parsed stamp to FILETIME: wall-clock local time unless an explicit offset was given.
static bool TouchStampToFileTime(SYSTEMTIME *st, ULONGLONG subTicks, bool hasOffset, int offsetMin, FILETIME *ft) {
    if (hasOffset) {
        if (!SystemTimeToFileTime(st, ft)) return false;
    } else {
        SYSTEMTIME utc;
        if (!TzSpecificLocalTimeToSystemTime(NULL, st, &utc)) return false;
        if (!SystemTimeToFileTime(&utc, ft)) return false;
    }
    ULONGLONG ticks = ((ULONGLONG)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    if (hasOffset) ticks -= (ULONGLONG)((LONGLONG)offsetMin * 600000000LL);
    ticks += subTicks;
    ft->dwLowDateTime = (DWORD)ticks;
    ft->dwHighDateTime = (DWORD)(ticks >> 32);
    return true;
}

int Builtin_Touch(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t *files[256];
    size_t fileCount = 0;
    bool noCreate = false, atimeOnly = false, mtimeOnly = false;
    bool haveRef = false, haveStamp = false;
    FILETIME refAtime = {0}, refMtime = {0}, stampTime = {0};
    const wchar_t *usage = L"usage: touch [-acm] [-r file] [-t [[CC]YY]MMDDhhmm[.SS] | -d YYYY-MM-DDThh:mm[:SS[.frac]][Z|+hh:mm|-hh:mm]] file ...\n";

    while (ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
        if (token[0] == L'-' && token[1] != L'\0') {
            if (_wcsicmp(token, L"-r") == 0 || _wcsicmp(token, L"-t") == 0 || _wcsicmp(token, L"-d") == 0) {
                wchar_t value[MAX_PATH_LEN];
                if (!ReadPathToken(&cursor, value, MAX_PATH_LEN)) {
                    wprintf(L"%s", usage);
                    for (size_t fi = 0; fi < fileCount; fi++) free(files[fi]);
                    return 1;
                }
                if (token[1] == L'r') {
                    HANDLE h = CreateFileW(value, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
                    if (h == INVALID_HANDLE_VALUE) {
                        wprintf(L"touch: %s: No such file or directory\n", value);
                        for (size_t fi = 0; fi < fileCount; fi++) free(files[fi]);
                        return 1;
                    }
                    GetFileTime(h, NULL, &refAtime, &refMtime);
                    CloseHandle(h);
                    haveRef = true;
                } else {
                    SYSTEMTIME st;
                    ULONGLONG subTicks = 0;
                    bool hasOffset = false;
                    int offsetMin = 0;
                    bool ok = (token[1] == L't')
                                  ? TouchParseStamp(value, &st)
                                  : TouchParseIso(value, &st, &subTicks, &hasOffset, &offsetMin);
                    if (!ok || !TouchStampToFileTime(&st, subTicks, hasOffset, offsetMin, &stampTime)) {
                        wprintf(L"touch: out of range or illegal time specification: %s\n", value);
                        for (size_t fi = 0; fi < fileCount; fi++) free(files[fi]);
                        return 1;
                    }
                    haveStamp = true;
                }
                continue;
            }
            for (size_t i = 1; token[i]; i++) {
                if (token[i] == L'a') atimeOnly = true;
                else if (token[i] == L'm') mtimeOnly = true;
                else if (token[i] == L'c') noCreate = true;
                else {
                    wprintf(L"%s", usage);
                    for (size_t fi = 0; fi < fileCount; fi++) free(files[fi]);
                    return 1;
                }
            }
            continue;
        }
        if (fileCount >= _countof(files)) {
            wprintf(L"touch: too many file operands (max %zu)\n", _countof(files));
            for (size_t i = 0; i < fileCount; i++) free(files[i]);
            return 1;
        }
        files[fileCount] = _wcsdup(token);
        if (!files[fileCount]) {
            for (size_t i = 0; i < fileCount; i++) free(files[i]);
            return 1;
        }
        fileCount++;
    }

    if (fileCount == 0) {
        wprintf(L"%s", usage);
        return 1;
    }

    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    FILETIME atime = haveRef ? refAtime : (haveStamp ? stampTime : now);
    FILETIME mtime = haveRef ? refMtime : (haveStamp ? stampTime : now);
    FILETIME *pAtime = mtimeOnly ? NULL : &atime;
    FILETIME *pMtime = atimeOnly ? NULL : &mtime;

    int status = 0;
    for (size_t i = 0; i < fileCount; i++) {
        HANDLE h = CreateFileW(files[i], FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, noCreate ? OPEN_EXISTING : OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            if (noCreate && GetLastError() == ERROR_FILE_NOT_FOUND) continue;
            wprintf(L"touch: %s: %s\n", files[i], GetLastError() == ERROR_FILE_NOT_FOUND ? L"No such file or directory" : L"Permission denied");
            status = 1;
            continue;
        }
        if (!SetFileTime(h, NULL, pAtime, pMtime)) {
            wprintf(L"touch: %s: Could not set times\n", files[i]);
            status = 1;
        }
        CloseHandle(h);
    }

    for (size_t i = 0; i < fileCount; i++) free(files[i]);
    return status;
}

static bool g_AttribIncludeDirs = false;
static bool g_AttribOnLink = false;
static bool g_AttribVerbose = false;

static bool AttribApply(const wchar_t *path, DWORD attr) {
    if (!g_AttribOnLink) return SetFileAttributesW(path, attr) != 0;
    HANDLE h = CreateFileW(path, FILE_WRITE_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    FILE_BASIC_INFO info;
    ZeroMemory(&info, sizeof(info));
    info.FileAttributes = attr & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN |
                                  FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE);
    if (info.FileAttributes == 0) info.FileAttributes = FILE_ATTRIBUTE_NORMAL;
    BOOL ok = SetFileInformationByHandle(h, FileBasicInfo, &info, sizeof(info));
    CloseHandle(h);
    return ok != 0;
}

static void PrintAttribLine(DWORD attr, const wchar_t *path) {
    wchar_t flags[16] = L"            ";
    if (attr & FILE_ATTRIBUTE_ARCHIVE) flags[0] = L'A';
    if (attr & FILE_ATTRIBUTE_SYSTEM) flags[3] = L'S';
    if (attr & FILE_ATTRIBUTE_HIDDEN) flags[4] = L'H';
    if (attr & FILE_ATTRIBUTE_READONLY) flags[5] = L'R';
    wprintf(L"%s  %s\n", flags, path);
}

static int ProcessAttribWildcardRecursiveDepth(const wchar_t *baseDir, const wchar_t *pattern, DWORD setMask, DWORD clearMask, bool recursive, int depth) {
    if (depth > 64 || g_Interrupted) return 0;
    wchar_t searchPath[MAX_PATH_LEN];
    if (baseDir && *baseDir) {
        swprintf_s(searchPath, MAX_PATH_LEN, L"%s\\%s", baseDir, pattern);
    } else {
        wcscpy_s(searchPath, MAX_PATH_LEN, pattern);
    }

    int count = 0;
    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(searchPath, &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (g_Interrupted) break;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY && !g_AttribIncludeDirs) continue;
            wchar_t fullFile[MAX_PATH_LEN];
            if (baseDir && *baseDir) {
                swprintf_s(fullFile, MAX_PATH_LEN, L"%s\\%s", baseDir, fd.cFileName);
            } else {
                wcscpy_s(fullFile, MAX_PATH_LEN, fd.cFileName);
            }
            wchar_t fullCanonical[MAX_PATH_LEN];
            GetFullPathNameW(fullFile, MAX_PATH_LEN, fullCanonical, NULL);

            if (setMask == 0 && clearMask == 0) {
                PrintAttribLine(fd.dwFileAttributes, fullCanonical);
            } else {
                DWORD nextAttr = (fd.dwFileAttributes | setMask) & ~clearMask;
                if (nextAttr == 0) nextAttr = FILE_ATTRIBUTE_NORMAL;
                if (AttribApply(fullCanonical, nextAttr) && g_AttribVerbose) wprintf(L"%s\n", fullCanonical);
            }
            count++;
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }

    if (recursive && !g_Interrupted) {
        wchar_t dirSearch[MAX_PATH_LEN];
        if (baseDir && *baseDir) {
            swprintf_s(dirSearch, MAX_PATH_LEN, L"%s\\*", baseDir);
        } else {
            wcscpy_s(dirSearch, MAX_PATH_LEN, L"*");
        }
        HANDLE hDir = FindFirstFileW(dirSearch, &fd);
        if (hDir != INVALID_HANDLE_VALUE) {
            do {
                if (g_Interrupted) break;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                wchar_t subDir[MAX_PATH_LEN];
                if (baseDir && *baseDir) {
                    swprintf_s(subDir, MAX_PATH_LEN, L"%s\\%s", baseDir, fd.cFileName);
                } else {
                    wcscpy_s(subDir, MAX_PATH_LEN, fd.cFileName);
                }
                count += ProcessAttribWildcardRecursiveDepth(subDir, pattern, setMask, clearMask, true, depth + 1);
            } while (FindNextFileW(hDir, &fd));
            FindClose(hDir);
        }
    }
    return count;
}

static int ProcessAttribWildcardRecursive(const wchar_t *baseDir, const wchar_t *pattern, DWORD setMask, DWORD clearMask, bool recursive) {
    return ProcessAttribWildcardRecursiveDepth(baseDir, pattern, setMask, clearMask, recursive, 0);
}

int Builtin_Attrib(wchar_t *args, bool isChmod) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t target[MAX_PATH_LEN] = {0};
    DWORD setMask = 0, clearMask = 0;
    bool recursive = false;
    bool chmodRecursive = false;
    bool chmodQuiet = false;
    g_AttribIncludeDirs = false;
    g_AttribOnLink = false;
    g_AttribVerbose = false;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"/s") == 0) {
            recursive = true;
            continue;
        }
        if (_wcsicmp(token, L"/d") == 0) {
            g_AttribIncludeDirs = true;
            continue;
        }
        if (_wcsicmp(token, L"/l") == 0) {
            g_AttribOnLink = true;
            continue;
        }
        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-?") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"Displays or changes file attributes.\n\nATTRIB [+R | -R] [+A | -A] [+S | -S] [+H | -H] [drive:][path][filename] [/S] [/D] [/L]\n");
            wprintf(L"  /S  Process matching files in all subdirectories.\n");
            wprintf(L"  /D  Process directories as well as files.\n");
            wprintf(L"  /L  Change the link itself, not its target.\n");
            return 0;
        }
        if (isChmod && wcscmp(token, L"-R") == 0) {
            chmodRecursive = true;
            recursive = true;
            g_AttribIncludeDirs = true;
            continue;
        }
        if (isChmod && wcscmp(token, L"-f") == 0) {
            chmodQuiet = true;
            continue;
        }
        if (isChmod && wcscmp(token, L"-v") == 0) {
            g_AttribVerbose = true;
            continue;
        }
        if (isChmod && (wcscmp(token, L"-w") == 0 || wcscmp(token, L"444") == 0)) {
            setMask |= FILE_ATTRIBUTE_READONLY;
        } else if (isChmod && (wcscmp(token, L"+w") == 0 || wcscmp(token, L"644") == 0 || wcscmp(token, L"755") == 0)) {
            clearMask |= FILE_ATTRIBUTE_READONLY;
        } else if ((token[0] == L'+' || token[0] == L'-') && token[1] && !token[2]) {
            bool add = (token[0] == L'+');
            DWORD bit = 0;
            switch (towlower(token[1])) {
                case L'r': bit = FILE_ATTRIBUTE_READONLY; break;
                case L'h': bit = FILE_ATTRIBUTE_HIDDEN; break;
                case L's': bit = FILE_ATTRIBUTE_SYSTEM; break;
                case L'a': bit = FILE_ATTRIBUTE_ARCHIVE; break;
            }
            if (bit) {
                if (add) setMask |= bit;
                else clearMask |= bit;
                continue;
            }
        } else if (!target[0]) {
            wcscpy_s(target, _countof(target), token);
        }
    }

    if (!target[0] || wcspbrk(target, L"*?") != NULL) {
        wchar_t dirPart[MAX_PATH_LEN] = {0};
        wchar_t patPart[MAX_PATH_LEN] = L"*";
        if (target[0]) {
            const wchar_t *lastSlash = wcsrchr(target, L'\\');
            const wchar_t *fwdSlash = wcsrchr(target, L'/');
            if (fwdSlash > lastSlash) lastSlash = fwdSlash;
            if (lastSlash) {
                wcsncpy_s(dirPart, _countof(dirPart), target, (size_t)(lastSlash - target));
                wcscpy_s(patPart, _countof(patPart), lastSlash + 1);
            } else {
                wcscpy_s(patPart, _countof(patPart), target);
            }
        }
        int count = ProcessAttribWildcardRecursive(dirPart[0] ? dirPart : NULL, patPart, setMask, clearMask, recursive);
        if (count == 0 && target[0]) {
            if (!chmodQuiet) wprintf(L"File not found - %s\n", target);
            return chmodQuiet ? 0 : 1;
        }
        return 0;
    }

    DWORD attr = GetFileAttributesW(target);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        if (!chmodQuiet) wprintf(L"File not found - %s\n", target);
        return chmodQuiet ? 0 : 1;
    }

    wchar_t fullCanonical[MAX_PATH_LEN];
    GetFullPathNameW(target, MAX_PATH_LEN, fullCanonical, NULL);

    if (setMask == 0 && clearMask == 0) {
        PrintAttribLine(attr, fullCanonical);
        return 0;
    }

    DWORD nextAttr = (attr | setMask) & ~clearMask;
    if (nextAttr == 0) nextAttr = FILE_ATTRIBUTE_NORMAL;
    if (!AttribApply(target, nextAttr)) {
        if (!chmodQuiet) wprintf(L"Unable to change attributes on %s (Error %lu).\n", target, GetLastError());
        return chmodQuiet ? 0 : 1;
    }
    if (g_AttribVerbose) wprintf(L"%s\n", fullCanonical);
    if (chmodRecursive && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        ProcessAttribWildcardRecursive(target, L"*", setMask, clearMask, true);
    }
    return 0;
}

#define MAX_TREE_DEPTH 64

static int CompareTreeNames(const void *a, const void *b) {
    const wchar_t *sa = *(const wchar_t * const *)a;
    const wchar_t *sb = *(const wchar_t * const *)b;
    return _wcsicmp(sa, sb);
}

static bool TreeShouldIgnore(const wchar_t *name, const wchar_t *ignorePattern) {
    if (!ignorePattern || !*ignorePattern) return false;
    wchar_t patBuf[512];
    wcscpy_s(patBuf, _countof(patBuf), ignorePattern);
    wchar_t *ctx = NULL;
    for (wchar_t *tok = wcstok_s(patBuf, L"|,;", &ctx); tok; tok = wcstok_s(NULL, L"|,;", &ctx)) {
        wchar_t *p = TrimWhitespace(tok);
        if (!*p) continue;
        if (MatchWildcard(p, name) || _wcsicmp(p, name) == 0) return true;
    }
    return false;
}

static void PrintTreeHeader(const wchar_t *fullPath) {
    wprintf(L"Folder PATH listing\n");
    DWORD serial = 0;
    wchar_t rootDrive[MAX_PATH_LEN] = {0};
    if (fullPath[0] && fullPath[1] == L':') {
        rootDrive[0] = fullPath[0];
        rootDrive[1] = L':';
        rootDrive[2] = L'\\';
        rootDrive[3] = L'\0';
    } else if (fullPath[0] == L'\\' && fullPath[1] == L'\\') {
        const wchar_t *p = wcschr(fullPath + 2, L'\\');
        if (p) {
            const wchar_t *p2 = wcschr(p + 1, L'\\');
            if (p2) {
                size_t len = p2 - fullPath + 1;
                wcsncpy_s(rootDrive, _countof(rootDrive), fullPath, len);
                rootDrive[len] = L'\0';
            } else {
                swprintf_s(rootDrive, _countof(rootDrive), L"%s\\", fullPath);
            }
        }
    }
    if (rootDrive[0] && GetVolumeInformationW(rootDrive, NULL, 0, &serial, NULL, NULL, NULL, 0)) {
        wprintf(L"Volume serial number is %04X-%04X\n", HIWORD(serial), LOWORD(serial));
    } else {
        wprintf(L"Volume serial number is 0000-0000\n");
    }
    wprintf(L"%s\n", fullPath);
}

static void TreeHelper(const wchar_t *dir, int depth, bool *pLastAtDepth, bool showFiles, bool useAscii, int maxDepth, const wchar_t *ignorePattern) {
    if (g_Interrupted || depth >= MAX_TREE_DEPTH - 1) return;

    /* Heap-allocate path buffers to reduce stack footprint in recursion */
    wchar_t *search = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
    wchar_t *nextDir = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
    if (!search || !nextDir) {
        free(search); free(nextDir);
        return;
    }

    size_t dirLen = wcslen(dir);
    if (dirLen > 0 && (dir[dirLen - 1] == L'\\' || dir[dirLen - 1] == L'/')) {
        swprintf_s(search, MAX_PATH_LEN, L"%s*", dir);
    } else {
        swprintf_s(search, MAX_PATH_LEN, L"%s\\*", dir);
    }

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(search, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        if (depth == 0) {
            wprintf(L"No subfolders exist \n\n");
        }
        free(search); free(nextDir);
        return;
    }

    size_t capFiles = 32, numFiles = 0;
    wchar_t **files = showFiles ? (wchar_t **)malloc(capFiles * sizeof(wchar_t *)) : NULL;

    size_t capDirs = 32, numDirs = 0;
    wchar_t **dirs = (wchar_t **)malloc(capDirs * sizeof(wchar_t *));

    do {
        if (g_Interrupted) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (TreeShouldIgnore(fd.cFileName, ignorePattern)) continue;
        bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (isDir) {
            if (!dirs) continue;
            if (numDirs >= capDirs) {
                size_t newCap = capDirs * 2;
                wchar_t **newDirs = (wchar_t **)realloc(dirs, newCap * sizeof(wchar_t *));
                if (!newDirs) break;
                dirs = newDirs;
                capDirs = newCap;
            }
            dirs[numDirs] = _wcsdup(fd.cFileName);
            if (dirs[numDirs]) numDirs++;
        } else if (showFiles && files) {
            if (numFiles >= capFiles) {
                size_t newCap = capFiles * 2;
                wchar_t **newFiles = (wchar_t **)realloc(files, newCap * sizeof(wchar_t *));
                if (!newFiles) break;
                files = newFiles;
                capFiles = newCap;
            }
            files[numFiles] = _wcsdup(fd.cFileName);
            if (files[numFiles]) numFiles++;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    if (numFiles > 1 && files) {
        qsort(files, numFiles, sizeof(wchar_t *), CompareTreeNames);
    }
    if (numDirs > 1 && dirs) {
        qsort(dirs, numDirs, sizeof(wchar_t *), CompareTreeNames);
    }

    // 1. If showFiles, list files in this directory first
    if (showFiles && numFiles > 0 && files) {
        const wchar_t *fileCont = (numDirs > 0) ? (useAscii ? L"|   " : L"│   ") : L"    ";
        for (size_t i = 0; i < numFiles && !g_Interrupted; i++) {
            for (int d = 0; d < depth; d++) {
                wprintf(pLastAtDepth[d] ? L"    " : (useAscii ? L"|   " : L"│   "));
            }
            wprintf(L"%s%s\n", fileCont, files[i]);
        }
        for (int d = 0; d < depth; d++) {
            wprintf(pLastAtDepth[d] ? L"    " : (useAscii ? L"|   " : L"│   "));
        }
        wprintf(L"%s\n", fileCont);
    }

    // 2. If at root (depth == 0) and no subdirectories exist, print notification
    if (depth == 0 && numDirs == 0) {
        wprintf(L"No subfolders exist \n\n");
    }

    // 3. List subdirectories
    for (size_t i = 0; i < numDirs && !g_Interrupted; i++) {
        bool isLast = (i + 1 == numDirs);
        pLastAtDepth[depth] = isLast;
        for (int d = 0; d < depth; d++) {
            wprintf(pLastAtDepth[d] ? L"    " : (useAscii ? L"|   " : L"│   "));
        }
        if (useAscii) {
            wprintf(isLast ? L"\\---%s\n" : L"+---%s\n", dirs[i]);
        } else {
            wprintf(isLast ? L"└───%s\n" : L"├───%s\n", dirs[i]);
        }

        if (maxDepth < 0 || depth + 1 < maxDepth) {
            if (dirLen > 0 && (dir[dirLen - 1] == L'\\' || dir[dirLen - 1] == L'/')) {
                swprintf_s(nextDir, MAX_PATH_LEN, L"%s%s", dir, dirs[i]);
            } else {
                swprintf_s(nextDir, MAX_PATH_LEN, L"%s\\%s", dir, dirs[i]);
            }
            DWORD subAttr = GetFileAttributesW(nextDir);
            if (subAttr != INVALID_FILE_ATTRIBUTES && !(subAttr & FILE_ATTRIBUTE_REPARSE_POINT)) {
                TreeHelper(nextDir, depth + 1, pLastAtDepth, showFiles, useAscii, maxDepth, ignorePattern);
            }
        }
    }

    free(search); free(nextDir);

    if (files) {
        for (size_t i = 0; i < numFiles; i++) {
            free(files[i]);
        }
        free(files);
    }
    if (dirs) {
        for (size_t i = 0; i < numDirs; i++) {
            free(dirs[i]);
        }
        free(dirs);
    }
}

int Builtin_Tree(wchar_t *args) {
    wchar_t root[MAX_PATH_LEN] = L".";
    bool showFiles = false;
    bool useAscii = false;
    int maxDepth = -1;
    wchar_t ignorePattern[MAX_PATH_LEN] = {0};

    if (args) {
        wchar_t *cursor = args;
        wchar_t token[MAX_PATH_LEN];
        while (ReadTokenEx(&cursor, token, _countof(token), true)) {
            if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
                wprintf(L"Graphically displays the folder structure of a drive or path.\n\n"
                        L"TREE [drive:][path] [/F] [/A] [/L <depth>] [/X <pattern>]\n\n"
                        L"   /F, -f            Display the names of the files in each folder.\n"
                        L"   /A, -a            Use ASCII instead of extended characters.\n"
                        L"   /L, -l, -L <n>    Limit directory recursion depth to <n> levels.\n"
                        L"   /X, -x, -I <pat>  Exclude/ignore matching files or directories (e.g. .git|node_modules).\n");
                return 0;
            } else if (_wcsicmp(token, L"/f") == 0 || _wcsicmp(token, L"-f") == 0) {
                showFiles = true;
            } else if (_wcsicmp(token, L"/a") == 0 || _wcsicmp(token, L"-a") == 0) {
                useAscii = true;
            } else if (_wcsicmp(token, L"/l") == 0 || _wcsicmp(token, L"-l") == 0 || wcscmp(token, L"-L") == 0) {
                wchar_t depthTok[64] = {0};
                if (ReadTokenEx(&cursor, depthTok, _countof(depthTok), true)) {
                    long long dVal = 0;
                    if (ParseSignedInteger(depthTok, &dVal) && dVal >= 0) {
                        maxDepth = (int)dVal;
                    }
                }
            } else if (_wcsnicmp(token, L"/l:", 3) == 0 || _wcsnicmp(token, L"-l:", 3) == 0 || _wcsnicmp(token, L"-L:", 3) == 0) {
                long long dVal = 0;
                if (ParseSignedInteger(token + 3, &dVal) && dVal >= 0) {
                    maxDepth = (int)dVal;
                }
            } else if (_wcsicmp(token, L"/x") == 0 || _wcsicmp(token, L"-x") == 0 || _wcsicmp(token, L"-I") == 0 || _wcsicmp(token, L"--ignore") == 0) {
                wchar_t ignTok[MAX_PATH_LEN] = {0};
                if (ReadTokenEx(&cursor, ignTok, _countof(ignTok), true)) {
                    wcscpy_s(ignorePattern, _countof(ignorePattern), ignTok);
                }
            } else if (_wcsnicmp(token, L"/x:", 3) == 0 || _wcsnicmp(token, L"-x:", 3) == 0 || _wcsnicmp(token, L"-I:", 3) == 0) {
                wcscpy_s(ignorePattern, _countof(ignorePattern), token + 3);
            } else if (token[0] != L'/' && token[0] != L'-') {
                wcscpy_s(root, MAX_PATH_LEN, token);
            }
        }
    }

    wchar_t fullPath[MAX_PATH_LEN] = {0};
    if (!GetFullPathNameW(root, MAX_PATH_LEN, fullPath, NULL)) {
        wcscpy_s(fullPath, MAX_PATH_LEN, root);
    }

    // Strip trailing backslash unless root drive like "C:\"
    size_t fullLen = wcslen(fullPath);
    if (fullLen > 3 && (fullPath[fullLen - 1] == L'\\' || fullPath[fullLen - 1] == L'/')) {
        fullPath[fullLen - 1] = L'\0';
    }

    wchar_t displayPath[MAX_PATH_LEN];
    wcscpy_s(displayPath, MAX_PATH_LEN, fullPath);
    _wcsupr_s(displayPath, MAX_PATH_LEN);

    PrintTreeHeader(displayPath);

    DWORD attr = GetFileAttributesW(fullPath);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        const wchar_t *subPath = (displayPath[0] && displayPath[1] == L':') ? (displayPath + 2) : displayPath;
        wprintf(L"Invalid path - %s\nNo subfolders exist \n\n", subPath);
        return 0;
    }

    bool lastAtDepth[MAX_TREE_DEPTH] = {false};
    TreeHelper(fullPath, 0, lastAtDepth, showFiles, useAscii, maxDepth, ignorePattern);
    return 0;
}

/* Formats a byte count in df -h style: one decimal below 10 (e.g. 1.2G), whole numbers otherwise. */
static void FormatDfHuman(uint64_t bytes, uint64_t base, wchar_t *out, size_t outLen) {
    const wchar_t suffixes[] = L"BKMGTP";
    double v = (double)bytes;
    int idx = 0;
    while (v >= (double)base && idx < 5) {
        v /= (double)base;
        idx++;
    }
    if (idx == 0) {
        swprintf_s(out, outLen, L"%llu", (unsigned long long)bytes);
    } else if (v < 10.0) {
        swprintf_s(out, outLen, L"%.1f%c", ceil(v * 10.0) / 10.0, suffixes[idx]);
    } else {
        swprintf_s(out, outLen, L"%.0f%c", ceil(v), suffixes[idx]);
    }
}

int Builtin_Df(wchar_t *args) {
    bool humanBinary = false;
    bool humanDecimal = false;
    uint64_t divisor = 1024ULL;
    const wchar_t *blockHdr = L"1K-blocks";

    if (args) {
        wchar_t *cursor = args;
        wchar_t token[64];
        while (ReadTokenEx(&cursor, token, _countof(token), true)) {
            if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"--help") == 0) {
                wprintf(L"Displays mounted drives with filesystem type and total, used, and available space.\n\n"
                        L"DF [-b | -h | -H | -k | -m | -P]\n\n"
                        L"   -b   Sizes in 512-byte blocks.\n"
                        L"   -h   Human-readable sizes using powers of 1024 (K, M, G, T).\n"
                        L"   -H   Human-readable sizes using powers of 1000.\n"
                        L"   -k   Sizes in 1024-byte blocks (default).\n"
                        L"   -m   Sizes in 1048576-byte blocks.\n"
                        L"   -P   POSIX output format: sizes in 512-byte blocks.\n");
                return 0;
            } else if (wcscmp(token, L"-h") == 0) {
                humanBinary = true;
            } else if (wcscmp(token, L"-H") == 0) {
                humanDecimal = true;
            } else if (wcscmp(token, L"-b") == 0 || wcscmp(token, L"-P") == 0) {
                divisor = 512ULL;
                blockHdr = L"512-blocks";
            } else if (wcscmp(token, L"-k") == 0) {
                divisor = 1024ULL;
                blockHdr = L"1K-blocks";
            } else if (wcscmp(token, L"-m") == 0) {
                divisor = 1048576ULL;
                blockHdr = L"1M-blocks";
            } else {
                wprintf(L"df: invalid option or operand '%s'\n", token);
                return 1;
            }
        }
    }

    wchar_t drives[512];
    DWORD len = GetLogicalDriveStringsW(_countof(drives), drives);
    if (len == 0) return 1;

    bool human = humanBinary || humanDecimal;
    const wchar_t *sizeHdr = human ? L"Size" : blockHdr;
    const wchar_t *availHdr = human ? L"Avail" : L"Available";
    wprintf(L"%-8s %-12s %14s %14s %14s %6s\n",
            L"Filesystem", L"Type", sizeHdr, L"Used", availHdr, L"Use%");
    wprintf(L"-------- ------------ -------------- -------------- -------------- ------\n");

    for (wchar_t *d = drives; *d; d += wcslen(d) + 1) {
        UINT driveType = GetDriveTypeW(d);
        const wchar_t *typeName = L"Unknown";
        switch (driveType) {
            case DRIVE_FIXED:     typeName = L"NTFS/Fixed"; break;
            case DRIVE_REMOVABLE: typeName = L"Removable"; break;
            case DRIVE_REMOTE:    typeName = L"Network"; break;
            case DRIVE_CDROM:     typeName = L"CD-ROM"; break;
            case DRIVE_RAMDISK:   typeName = L"RAMDisk"; break;
        }

        ULARGE_INTEGER freeBytesAvail, totalBytes, totalFreeBytes;
        if (GetDiskFreeSpaceExW(d, &freeBytesAvail, &totalBytes, &totalFreeBytes)) {
            uint64_t totalB = totalBytes.QuadPart;
            uint64_t availB = freeBytesAvail.QuadPart;
            uint64_t usedB = totalB > availB ? totalB - availB : 0;
            int pct = totalB > 0 ? (int)((usedB * 100ULL) / totalB) : 0;

            wchar_t sizeBuf[32], usedBuf[32], availBuf[32];
            if (human) {
                uint64_t base = humanDecimal ? 1000ULL : 1024ULL;
                FormatDfHuman(totalB, base, sizeBuf, _countof(sizeBuf));
                FormatDfHuman(usedB, base, usedBuf, _countof(usedBuf));
                FormatDfHuman(availB, base, availBuf, _countof(availBuf));
            } else {
                swprintf_s(sizeBuf, _countof(sizeBuf), L"%llu", (unsigned long long)(totalB / divisor));
                swprintf_s(usedBuf, _countof(usedBuf), L"%llu", (unsigned long long)(usedB / divisor));
                swprintf_s(availBuf, _countof(availBuf), L"%llu", (unsigned long long)(availB / divisor));
            }

            wprintf(L"%-8.8s %-12s %14s %14s %14s %5d%%\n",
                    d, typeName, sizeBuf, usedBuf, availBuf, pct);
        }
    }
    return 0;
}

typedef struct DuOptions {
    bool human, summary, all, grandTotal, bytes, megabytes;
    int maxDepth;
} DuOptions;

static void DuPrint(uint64_t size, const wchar_t *name, const DuOptions *o) {
    if (o->bytes) {
        wprintf(L"%llu\t%s\n", size, name);
    } else if (o->human) {
        if (size < 1024) {
            wprintf(L"%llu\t%s\n", size, name);
            return;
        }
        double v = (double)size;
        const wchar_t *units[] = {L"K", L"M", L"G", L"T"};
        int u = -1;
        while (v >= 1024.0 && u < 3) {
            v /= 1024.0;
            u++;
        }
        if (v < 10.0) wprintf(L"%.1f%s\t%s\n", v, units[u], name);
        else wprintf(L"%.0f%s\t%s\n", v, units[u], name);
    } else {
        uint64_t unit = o->megabytes ? 1048576ULL : 1024ULL;
        wprintf(L"%llu\t%s\n", (size + unit - 1) / unit, name);
    }
}

static uint64_t DuDir(const wchar_t *path, int depth, const DuOptions *o) {
    if (depth > 64 || g_Interrupted) return 0;
    uint64_t total = 0;
    wchar_t search[MAX_PATH_LEN];
    if (swprintf_s(search, MAX_PATH_LEN, L"%s\\*", path) < 0) return 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(search, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (g_Interrupted) break;
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
            wchar_t sub[MAX_PATH_LEN];
            if (swprintf_s(sub, MAX_PATH_LEN, L"%s\\%s", path, fd.cFileName) < 0) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                total += DuDir(sub, depth + 1, o);
            } else {
                uint64_t size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                total += size;
                if (o->all && depth + 1 <= o->maxDepth) DuPrint(size, sub, o);
            }
        } while (FindNextFileW(h, &fd) && !g_Interrupted);
        FindClose(h);
    }
    if (depth <= o->maxDepth) DuPrint(total, path, o);
    return total;
}

/* Returns 0 if token is not an option, 1 if it was consumed, -1 on invalid input. */
static int DuParseOption(wchar_t **cursor, const wchar_t *token, DuOptions *o) {
    if (_wcsnicmp(token, L"--max-depth=", 12) == 0) {
        long long d;
        if (!ParseSignedInteger(token + 12, &d) || d < 0) return -1;
        o->maxDepth = (int)d;
        return 1;
    }
    if (token[0] != L'-' || token[1] == L'\0') return 0;
    if (wcscmp(token, L"-d") == 0) {
        wchar_t val[32];
        long long d;
        if (!ReadTokenEx(cursor, val, _countof(val), true) || !ParseSignedInteger(val, &d) || d < 0) return -1;
        o->maxDepth = (int)d;
        return 1;
    }
    for (const wchar_t *p = token + 1; *p; p++) {
        switch (*p) {
        case L'h': o->human = true; break;
        case L's': o->summary = true; break;
        case L'a': o->all = true; break;
        case L'c': o->grandTotal = true; break;
        case L'b': o->bytes = true; break;
        case L'k': o->megabytes = false; break;
        case L'm': o->megabytes = true; break;
        /* Reparse points (junctions, mount points, symlinks) are never descended, so -x is already the behavior. */
        case L'x': break;
        default: return -1;
        }
    }
    return 1;
}

int Builtin_Du(wchar_t *args) {
    DuOptions o = {0};
    o.maxDepth = 0x7FFFFFFF;
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];

    /* Pass 1: apply every option, wherever it appears relative to the paths. */
    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        int r = DuParseOption(&cursor, token, &o);
        if (r < 0) {
            wprintf(L"du: invalid option -- '%s'\n", token);
            return 1;
        }
    }
    if (o.summary) o.maxDepth = 0;

    cursor = args;
    uint64_t grand = 0;
    int status = 0;
    bool anyPath = false;
    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        DuOptions skip = {0};
        if (DuParseOption(&cursor, token, &skip) != 0) continue;
        anyPath = true;
        DWORD attr = GetFileAttributesW(token);
        if (attr == INVALID_FILE_ATTRIBUTES) {
            wprintf(L"du: cannot access '%s': No such file or directory\n", token);
            status = 1;
        } else if (attr & FILE_ATTRIBUTE_DIRECTORY) {
            grand += DuDir(token, 0, &o);
        } else {
            WIN32_FILE_ATTRIBUTE_DATA fad;
            if (GetFileAttributesExW(token, GetFileExInfoStandard, &fad)) {
                uint64_t size = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
                grand += size;
                DuPrint(size, token, &o);
            }
        }
    }
    if (!anyPath) {
        grand = DuDir(L".", 0, &o);
    }
    if (o.grandTotal) DuPrint(grand, L"total", &o);
    return status;
}

int Builtin_Pushd(wchar_t *args) {
    wchar_t target[MAX_PATH_LEN];
    if (args) {
        wchar_t *trim = TrimWhitespace(args);
        if (_wcsicmp(trim, L"/?") == 0 || _wcsicmp(trim, L"-h") == 0 || _wcsicmp(trim, L"--help") == 0) {
            Builtin_Help(L"pushd");
            return 0;
        }
    }
    if (!ParseSinglePath(args, target, MAX_PATH_LEN)) {
        wprintf(L"Usage: pushd <directory>\n");
        return 1;
    }
    if (g_DirStackSize >= _countof(g_DirStack)) {
        wprintf(L"pushd: directory stack full\n");
        return 1;
    }
    wchar_t cur[MAX_PATH_LEN];
    if (!GetCurrentDirectoryW(MAX_PATH_LEN, cur)) return 1;
    if (!SetCurrentDirectoryW(target)) {
        DWORD err = GetLastError();
        if (err == ERROR_ACCESS_DENIED) {
            wprintf(L"Access is denied.\n");
        } else {
            wprintf(L"The system cannot find the path specified.\n");
        }
        return 1;
    }
    wcscpy_s(g_DirStack[g_DirStackSize++], MAX_PATH_LEN, cur);
    return Builtin_Dirs();
}

int Builtin_Popd(wchar_t *args) {
    if (args) {
        wchar_t *trim = TrimWhitespace(args);
        if (_wcsicmp(trim, L"/?") == 0 || _wcsicmp(trim, L"-h") == 0 || _wcsicmp(trim, L"--help") == 0) {
            Builtin_Help(L"popd");
            return 0;
        }
    }
    if (g_DirStackSize == 0) {
        wprintf(L"popd: directory stack empty\n");
        return 1;
    }
    g_DirStackSize--;
    SetCurrentDirectoryW(g_DirStack[g_DirStackSize]);
    return Builtin_Dirs();
}

int Builtin_Dirs(void) {
    wchar_t cur[MAX_PATH_LEN];
    if (GetCurrentDirectoryW(MAX_PATH_LEN, cur)) {
        wprintf(L"0: %s\n", cur);
    }
    for (size_t i = g_DirStackSize; i > 0; i--) {
        wprintf(L"%zu: %s\n", g_DirStackSize - i + 1, g_DirStack[i - 1]);
    }
    return 0;
}

static void EmitNameTerminated(const wchar_t *s, bool nulTerm) {
    wprintf(L"%s", s);
    fputwc(nulTerm ? L'\0' : L'\n', stdout);
}

int Builtin_Dirname(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t path[MAX_PATH_LEN];
    bool nulTerm = false;
    bool any = false;

    while (ReadPathToken(&cursor, path, _countof(path))) {
        if (_wcsicmp(path, L"-z") == 0) {
            nulTerm = true;
            continue;
        }
        if (_wcsicmp(path, L"--") == 0) continue;
        any = true;

        size_t plen = wcslen(path);
        while (plen > 1 && (path[plen - 1] == L'\\' || path[plen - 1] == L'/')) {
            if (plen == 3 && path[1] == L':') break;
            path[--plen] = L'\0';
        }

        wchar_t *lastSlash = wcsrchr(path, L'\\');
        wchar_t *lastFwd = wcsrchr(path, L'/');
        if (lastFwd > lastSlash) lastSlash = lastFwd;
        if (!lastSlash) {
            if (plen == 2 && path[1] == L':') {
                wchar_t drive[3] = { path[0], L':', L'\0' };
                EmitNameTerminated(drive, nulTerm);
            } else if (plen > 2 && path[1] == L':') {
                wchar_t drive[4] = { path[0], L':', L'.', L'\0' };
                EmitNameTerminated(drive, nulTerm);
            } else {
                EmitNameTerminated(L".", nulTerm);
            }
        } else {
            wchar_t *end = lastSlash;
            while (end > path && (end[-1] == L'\\' || end[-1] == L'/')) end--;
            if (end == path) {
                EmitNameTerminated(L"\\", nulTerm);
            } else {
                *end = L'\0';
                if (end - path == 2 && path[1] == L':') wcscat_s(path, _countof(path), L"\\");
                EmitNameTerminated(path, nulTerm);
            }
        }
    }

    if (!any) {
        wprintf(L"Usage: dirname [-z] <path>...\n");
        return 1;
    }
    return 0;
}

int Builtin_Realpath(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t path[MAX_PATH_LEN];
    bool existingAll = false, existingParent = true, quiet = false, nulTerm = false;
    bool any = false, failed = false;

    while (ReadPathToken(&cursor, path, _countof(path))) {
        if (_wcsicmp(path, L"-e") == 0) { existingAll = true; continue; }
        if (_wcsicmp(path, L"-m") == 0) { existingParent = false; existingAll = false; continue; }
        if (_wcsicmp(path, L"-q") == 0) { quiet = true; continue; }
        if (_wcsicmp(path, L"-z") == 0) { nulTerm = true; continue; }
        if (_wcsicmp(path, L"-s") == 0 || _wcsicmp(path, L"--strip") == 0 || _wcsicmp(path, L"--no-symlinks") == 0) {
            /* Symlinks are never expanded (GetFullPathNameW only normalizes), so -s is the default behavior. */
            continue;
        }
        if (_wcsicmp(path, L"--") == 0) continue;
        any = true;

        wchar_t full[MAX_PATH_LEN];
        if (!GetFullPathNameW(path, MAX_PATH_LEN, full, NULL)) {
            if (!quiet) wprintf(L"realpath: %s: cannot resolve path\n", path);
            failed = true;
            continue;
        }

        bool exists = GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES;
        bool parentOk = true;
        if (!exists && existingParent && !existingAll) {
            wchar_t parent[MAX_PATH_LEN];
            wcscpy_s(parent, _countof(parent), full);
            wchar_t *sep = wcsrchr(parent, L'\\');
            if (sep && sep != parent) {
                *sep = L'\0';
                parentOk = GetFileAttributesW(parent) != INVALID_FILE_ATTRIBUTES;
            }
        }
        if ((existingAll && !exists) || (!existingAll && !parentOk && !exists)) {
            if (!quiet) wprintf(L"realpath: %s: No such file or directory\n", path);
            failed = true;
            continue;
        }
        EmitNameTerminated(full, nulTerm);
    }

    if (!any) {
        wprintf(L"Usage: realpath [-e|-m] [-q] [-z] <path>...\n");
        return 1;
    }
    return failed ? 1 : 0;
}

static int LnRun(wchar_t *args, bool dosMessages) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t first[MAX_PATH_LEN] = {0}, second[MAX_PATH_LEN] = {0};
    wchar_t target[MAX_PATH_LEN] = {0}, linkPath[MAX_PATH_LEN] = {0};
    bool symbolic = false, hardRequested = false, force = false, noDeref = false, verbose = false, endOfOpts = false;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (dosMessages) {
            if (_wcsicmp(token, L"/d") == 0) {
                symbolic = true;
            } else if (_wcsicmp(token, L"/h") == 0) {
                hardRequested = true;
            } else if (_wcsicmp(token, L"/j") == 0) {
                wprintf(L"mklink: junctions (/J) are not supported.\n");
                return 1;
            } else if (!first[0]) {
                wcscpy_s(first, _countof(first), token);
            } else if (!second[0]) {
                wcscpy_s(second, _countof(second), token);
            }
            continue;
        }
        if (!endOfOpts && _wcsicmp(token, L"--") == 0) {
            endOfOpts = true;
        } else if (!endOfOpts && token[0] == L'-' && token[1] != L'\0') {
            for (const wchar_t *p = token + 1; *p; p++) {
                switch (*p) {
                case L's': symbolic = true; break;
                case L'f': force = true; break;
                case L'n': noDeref = true; break;
                case L'v': verbose = true; break;
                default:
                    wprintf(L"ln: invalid option -- '%c'\n", *p);
                    return 1;
                }
            }
        } else if (!first[0]) {
            wcscpy_s(first, _countof(first), token);
        } else if (!second[0]) {
            wcscpy_s(second, _countof(second), token);
        }
    }

    if (dosMessages) {
        if (!first[0] || !second[0]) {
            wprintf(L"Usage: mklink [/D | /H] <link> <target>\n");
            return 1;
        }
        wcscpy_s(linkPath, _countof(linkPath), first);
        wcscpy_s(target, _countof(target), second);
        symbolic = !hardRequested;
        noDeref = true;
    } else {
        wcscpy_s(target, _countof(target), first);
        wcscpy_s(linkPath, _countof(linkPath), second);
    }

    if (!target[0] || !linkPath[0]) {
        wprintf(L"Usage: ln [-s] [-f] [-n] [-v] <target> <link>\n");
        return 1;
    }

    wchar_t finalLink[MAX_PATH_LEN];
    wcscpy_s(finalLink, _countof(finalLink), linkPath);
    DWORD linkAttr = GetFileAttributesW(linkPath);
    if (!noDeref && linkAttr != INVALID_FILE_ATTRIBUTES && (linkAttr & FILE_ATTRIBUTE_DIRECTORY)) {
        const wchar_t *tBack = wcsrchr(target, L'\\');
        const wchar_t *tFwd = wcsrchr(target, L'/');
        const wchar_t *tBase = target;
        if (tBack && tBack + 1 > tBase) tBase = tBack + 1;
        if (tFwd && tFwd + 1 > tBase) tBase = tFwd + 1;
        swprintf_s(finalLink, _countof(finalLink), L"%s\\%s", linkPath, tBase);
    }

    if (force) {
        DWORD existing = GetFileAttributesW(finalLink);
        if (existing != INVALID_FILE_ATTRIBUTES) {
            BOOL removed = (existing & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(finalLink) : DeleteFileW(finalLink);
            if (!removed) {
                wprintf(L"ln: cannot remove '%s': Error %lu\n", finalLink, GetLastError());
                return 1;
            }
        }
    }

    if (symbolic) {
        DWORD attr = GetFileAttributesW(target);
        DWORD flags = (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) ? 1 /* SYMBOLIC_LINK_FLAG_DIRECTORY */ : 0;
        flags |= 2 /* SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE */;
        if (CreateSymbolicLinkW(finalLink, target, flags)) {
            if (verbose) wprintf(L"'%s' -> '%s'\n", finalLink, target);
            else if (dosMessages) wprintf(L"Symbolic link created: %s -> %s\n", finalLink, target);
            return 0;
        } else {
            wprintf(L"Failed to create symbolic link (Error %lu). Developer mode or Admin may be required.\n", GetLastError());
            return 1;
        }
    } else {
        if (CreateHardLinkW(finalLink, target, NULL)) {
            if (verbose) wprintf(L"'%s' => '%s'\n", finalLink, target);
            else if (dosMessages) wprintf(L"Hard link created: %s -> %s\n", finalLink, target);
            return 0;
        } else {
            wprintf(L"Failed to create hard link (Error %lu).\n", GetLastError());
            return 1;
        }
    }
}

int Builtin_Ln(wchar_t *args) {
    return LnRun(args, false);
}

int Builtin_Mklink(wchar_t *args) {
    return LnRun(args, true);
}

int Builtin_Vol(wchar_t *args) {
    wchar_t *cursor = args ? args : L"";
    wchar_t token[MAX_PATH_LEN];
    bool hasDrives = false;
    int status = 0;

    {
        wchar_t *scan = cursor;
        wchar_t first[MAX_PATH_LEN];
        if (ReadTokenEx(&scan, first, _countof(first), true) &&
            (_wcsicmp(first, L"/?") == 0 || _wcsicmp(first, L"-h") == 0 || _wcsicmp(first, L"--help") == 0)) {
            wprintf(L"Displays the disk volume label and serial number, if they exist.\n\n");
            wprintf(L"VOL [drive:]\n");
            return 0;
        }
    }

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        wchar_t root[MAX_PATH] = L"C:\\";
        wchar_t d = towupper(token[0]);
        bool isDrive = (token[1] == L'\0' || (token[1] == L':' && token[2] == L'\0'));
        if (!isDrive || d < L'A' || d > L'Z') {
            wprintf(L"Invalid drive specification\n");
            status = 1;
            continue;
        }
        if (d >= L'A' && d <= L'Z') {
            root[0] = d;
            hasDrives = true;
            wchar_t volName[MAX_PATH] = {0};
            DWORD volSerial = 0, maxComponentLen = 0, fsFlags = 0;
            wchar_t fsName[MAX_PATH] = {0};
            if (GetVolumeInformationW(root, volName, _countof(volName), &volSerial,
                                      &maxComponentLen, &fsFlags, fsName, _countof(fsName))) {
                if (volName[0]) {
                    wprintf(L" Volume in drive %c is %s\n", root[0], volName);
                } else {
                    wprintf(L" Volume in drive %c has no label.\n", root[0]);
                }
                wprintf(L" Volume Serial Number is %04X-%04X\n", (volSerial >> 16) & 0xFFFF, volSerial & 0xFFFF);
            } else {
                wprintf(L"The device is not ready.\n");
                status = 1;
            }
        }
    }

    if (status != 0) return status;

    if (!hasDrives) {
        wchar_t root[MAX_PATH] = L"C:\\";
        wchar_t cur[MAX_PATH];
        if (GetCurrentDirectoryW(MAX_PATH, cur) && cur[1] == L':') root[0] = cur[0];
        wchar_t volName[MAX_PATH] = {0};
        DWORD volSerial = 0, maxComponentLen = 0, fsFlags = 0;
        wchar_t fsName[MAX_PATH] = {0};
        if (GetVolumeInformationW(root, volName, _countof(volName), &volSerial,
                                  &maxComponentLen, &fsFlags, fsName, _countof(fsName))) {
            if (volName[0]) {
                wprintf(L" Volume in drive %c is %s\n", root[0], volName);
            } else {
                wprintf(L" Volume in drive %c has no label.\n", root[0]);
            }
            wprintf(L" Volume Serial Number is %04X-%04X\n", (volSerial >> 16) & 0xFFFF, volSerial & 0xFFFF);
            return 0;
        }
        wprintf(L"The device is not ready.\n");
        return 1;
    }
    return status;
}

int Builtin_Label(wchar_t *args) {
    wchar_t root[MAX_PATH] = L"C:\\";
    wchar_t newLabel[MAX_PATH] = {0};
    wchar_t *cursor = args ? args : L"";
    wchar_t token[MAX_PATH_LEN];
    bool hasLabel = false;
    bool mountPoint = false;

    {
        wchar_t cur[MAX_PATH];
        if (GetCurrentDirectoryW(MAX_PATH, cur) && cur[1] == L':') root[0] = towupper(cur[0]);
    }

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"Creates, changes, or deletes the volume label of a disk.\n\n");
            wprintf(L"LABEL [/MP] [volume] [label]\n");
            wprintf(L"  /MP      The volume is a mount point path, not a drive letter.\n");
            wprintf(L"  volume   Drive letter or mount point path.\n");
            wprintf(L"  label    Volume label. If omitted, you are prompted for one.\n");
            return 0;
        }
        if (_wcsicmp(token, L"/MP") == 0) {
            mountPoint = true;
            if (!ReadPathToken(&cursor, root, _countof(root))) {
                wprintf(L"The syntax of the command is incorrect.\n");
                return 1;
            }
            continue;
        }
        bool isDrive = (token[0] != L'\0' && token[1] == L':' &&
                        (token[2] == L'\0' || (token[2] == L'\\' && token[3] == L'\0')));
        if (isDrive) {
            if (!mountPoint) {
                root[0] = towupper(token[0]);
                root[1] = L':';
                root[2] = L'\\';
                root[3] = L'\0';
            }
            continue;
        }
        wcscpy_s(newLabel, _countof(newLabel), token);
        hasLabel = true;
    }

    if (!hasLabel) {
        wchar_t volName[MAX_PATH] = {0};
        DWORD volSerial = 0, maxComponentLen = 0, fsFlags = 0;
        wchar_t fsName[MAX_PATH] = {0};
        if (GetVolumeInformationW(root, volName, _countof(volName), &volSerial,
                                  &maxComponentLen, &fsFlags, fsName, _countof(fsName))) {
            if (mountPoint) {
                wprintf(L"Volume in %s is %s\n", root, volName[0] ? volName : L"(none)");
            } else {
                wprintf(L"Volume in drive %c is %s\n", root[0], volName[0] ? volName : L"(none)");
            }
        }
        wprintf(L"Volume Label (11 characters, ENTER for none)? ");
        wchar_t line[MAX_PATH] = {0};
        if (fgetws(line, _countof(line), stdin)) {
            line[wcscspn(line, L"\r\n")] = L'\0';
            wcscpy_s(newLabel, _countof(newLabel), TrimWhitespace(line));
        }
    }

    if (SetVolumeLabelW(root, newLabel[0] ? newLabel : NULL)) return 0;
    wprintf(L"Could not set volume label (Error %lu).\n", GetLastError());
    return 1;
}

/* ========================================================================= */
/* ROBOCOPY ENGINE                                                           */
/* ========================================================================= */

typedef struct RobocopyStats {
    size_t totalDirs;
    size_t copiedDirs;
    size_t totalFiles;
    size_t copiedFiles;
    size_t skippedFiles;
    size_t failedFiles;
    uint64_t totalBytes;
    uint64_t copiedBytes;
} RobocopyStats;

static void RobocopyRecursiveDepth(const wchar_t *src, const wchar_t *dst,
                                   bool copySubdirs, bool copyEmptySubdirs, bool purgeExtra, bool listOnly,
                                   RobocopyStats *stats, int depth) {
    if (g_Interrupted || depth > 64) return;
    stats->totalDirs++;
    bool dstEnsured = false;
    if (!listOnly && (depth == 0 || copyEmptySubdirs)) {
        if (GetFileAttributesW(dst) == INVALID_FILE_ATTRIBUTES) {
            CreateDirectoryRecursiveW(dst);
            stats->copiedDirs++;
        }
        dstEnsured = true;
    }

    /* Heap-allocate path buffers to reduce stack footprint in recursion */
    wchar_t *srcSearch = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
    wchar_t *sChild = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
    wchar_t *dChild = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
    if (!srcSearch || !sChild || !dChild) {
        free(srcSearch); free(sChild); free(dChild);
        return;
    }

    swprintf_s(srcSearch, MAX_PATH_LEN, L"%s\\*", src);

    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(srcSearch, &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (g_Interrupted) break;
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

            swprintf_s(sChild, MAX_PATH_LEN, L"%s\\%s", src, fd.cFileName);
            swprintf_s(dChild, MAX_PATH_LEN, L"%s\\%s", dst, fd.cFileName);

            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    /* Reparse point directory (junction/symlink) - do not recurse into target to prevent loops */
                    continue;
                }
                if (copySubdirs) {
                    RobocopyRecursiveDepth(sChild, dChild, copySubdirs, copyEmptySubdirs, purgeExtra, listOnly, stats, depth + 1);
                }
            } else {
                stats->totalFiles++;
                ULARGE_INTEGER fsz;
                fsz.HighPart = fd.nFileSizeHigh;
                fsz.LowPart = fd.nFileSizeLow;
                stats->totalBytes += fsz.QuadPart;

                WIN32_FILE_ATTRIBUTE_DATA dfad;
                bool destExists = GetFileAttributesExW(dChild, GetFileExInfoStandard, &dfad) != 0;
                bool needCopy = true;

                if (destExists) {
                    ULARGE_INTEGER dsz;
                    dsz.HighPart = dfad.nFileSizeHigh;
                    dsz.LowPart = dfad.nFileSizeLow;
                    if (dsz.QuadPart == fsz.QuadPart &&
                        CompareFileTime(&dfad.ftLastWriteTime, &fd.ftLastWriteTime) >= 0) {
                        needCopy = false;
                        stats->skippedFiles++;
                    }
                }

                if (needCopy) {
                    if (listOnly) {
                        stats->copiedFiles++;
                        stats->copiedBytes += fsz.QuadPart;
                        wprintf(L"\t[DRY-RUN] *Newer/Copy*\t%10llu\t%s\n", fsz.QuadPart, fd.cFileName);
                    } else {
                        if (!dstEnsured) {
                            if (GetFileAttributesW(dst) == INVALID_FILE_ATTRIBUTES) {
                                CreateDirectoryRecursiveW(dst);
                                stats->copiedDirs++;
                            }
                            dstEnsured = true;
                        }
                        if (CopyFileW(sChild, dChild, FALSE)) {
                            stats->copiedFiles++;
                            stats->copiedBytes += fsz.QuadPart;
                            wprintf(L"\t*Newer/Copy*\t%10llu\t%s\n", fsz.QuadPart, fd.cFileName);
                        } else {
                            stats->failedFiles++;
                            wprintf(L"\t*FAILED*    \t%s\n", fd.cFileName);
                        }
                    }
                }
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }

    if (purgeExtra) {
        wchar_t *dstSearch = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
        wchar_t *sCheck = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
        wchar_t *dCheck = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
        if (dstSearch && sCheck && dCheck) {
            swprintf_s(dstSearch, MAX_PATH_LEN, L"%s\\*", dst);
            HANDLE hPurge = FindFirstFileW(dstSearch, &fd);
            if (hPurge != INVALID_HANDLE_VALUE) {
                do {
                    if (g_Interrupted) break;
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                    swprintf_s(sCheck, MAX_PATH_LEN, L"%s\\%s", src, fd.cFileName);
                    swprintf_s(dCheck, MAX_PATH_LEN, L"%s\\%s", dst, fd.cFileName);

                    if (GetFileAttributesW(sCheck) == INVALID_FILE_ATTRIBUTES) {
                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                            if (!listOnly) {
                                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                                    RemoveDirectoryW(dCheck);
                                } else {
                                    RemoveDirectoryRecursiveW(dCheck);
                                }
                                CmdcWriteAuditLog(L"robocopy", L"PURGE_DIR", dCheck);
                            }
                            wprintf(L"\t%s*EXTRA Dir* \t%s\n", listOnly ? L"[DRY-RUN] " : L"", fd.cFileName);
                        } else {
                            if (!listOnly) {
                                if (DeleteFileW(dCheck)) {
                                    CmdcWriteAuditLog(L"robocopy", L"PURGE_FILE", dCheck);
                                }
                            }
                            wprintf(L"\t%s*EXTRA File*\t%s\n", listOnly ? L"[DRY-RUN] " : L"", fd.cFileName);
                        }
                    }
                } while (FindNextFileW(hPurge, &fd));
                FindClose(hPurge);
            }
        }
        free(dstSearch); free(sCheck); free(dCheck);
    }

    free(srcSearch); free(sChild); free(dChild);
}

int Builtin_Robocopy(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t srcDir[MAX_PATH_LEN] = {0};
    wchar_t dstDir[MAX_PATH_LEN] = {0};

    bool copySubdirs = false;
    bool copyEmptySubdirs = false;
    bool purgeExtra = false;
    bool listOnly = false;
    bool confirm = false;
    int pathIdx = 0;

    while (ReadTokenEx(&cursor, token, MAX_PATH_LEN, true)) {
        if (_wcsicmp(token, L"/S") == 0 || _wcsicmp(token, L"-S") == 0) copySubdirs = true;
        else if (_wcsicmp(token, L"/E") == 0 || _wcsicmp(token, L"-E") == 0) { copySubdirs = true; copyEmptySubdirs = true; }
        else if (_wcsicmp(token, L"/MIR") == 0 || _wcsicmp(token, L"-MIR") == 0) { copySubdirs = true; copyEmptySubdirs = true; purgeExtra = true; }
        else if (_wcsicmp(token, L"/PURGE") == 0 || _wcsicmp(token, L"-PURGE") == 0) purgeExtra = true;
        else if (_wcsicmp(token, L"/L") == 0 || _wcsicmp(token, L"-L") == 0 ||
                 _wcsicmp(token, L"/dryrun") == 0 || _wcsicmp(token, L"--dry-run") == 0 ||
                 _wcsicmp(token, L"/whatif") == 0 || _wcsicmp(token, L"--what-if") == 0) listOnly = true;
        else if (_wcsicmp(token, L"/confirm") == 0 || _wcsicmp(token, L"--confirm") == 0 ||
                 _wcsicmp(token, L"/c") == 0) confirm = true;
        else if (pathIdx == 0) { wcscpy_s(srcDir, MAX_PATH_LEN, token); pathIdx++; }
        else if (pathIdx == 1) { wcscpy_s(dstDir, MAX_PATH_LEN, token); pathIdx++; }
    }

    if (pathIdx < 2) {
        wprintf(L"-------------------------------------------------------------------------------\n");
        wprintf(L"   ROBOCOPY     ::     Robust File Copy for CommandCore\n");
        wprintf(L"-------------------------------------------------------------------------------\n");
        wprintf(L"  Usage :: ROBOCOPY source destination [options]\n\n");
        wprintf(L"             /S :: copy Subdirectories, but not empty ones.\n");
        wprintf(L"             /E :: copy subdirectories, including Empty ones.\n");
        wprintf(L"           /MIR :: MIRror a directory tree (equivalent to /E plus /PURGE).\n");
        wprintf(L"         /PURGE :: delete dest files/dirs that no longer exist in source.\n");
        wprintf(L"             /L :: List only - do not copy, timestamp or delete any files (/DRYRUN).\n");
        wprintf(L"       /CONFIRM :: Prompt for confirmation before executing.\n");
        return 16;
    }

    if (purgeExtra && XdelIsProtectedSystemPath(dstDir, L"*", true)) {
        wprintf(L"robocopy: Security guard blocked purge/mirror on protected destination '%s'.\n", dstDir);
        return 16;
    }

    if (confirm && !listOnly) {
        wprintf(L"robocopy: Confirm operation from '%s' to '%s'%s? [Y]es, [N]o, [C]ancel: ",
                srcDir, dstDir, purgeExtra ? L" (PURGE/MIRROR)" : L"");
        fflush(stdout);
        wchar_t ch = XdelReadChoice();
        if (ch != L'y' && ch != L'Y') {
            wprintf(L"robocopy: Operation cancelled.\n");
            return 16;
        }
    }

    RobocopyStats stats = {0};
    wprintf(L"\n-------------------------------------------------------------------------------\n");
    wprintf(L"   ROBOCOPY     ::     Robust File Copy for CommandCore%s\n", listOnly ? L" (DRY-RUN / LIST ONLY)" : L"");
    wprintf(L"-------------------------------------------------------------------------------\n");
    wprintf(L"   Source : %s\n", srcDir);
    wprintf(L"     Dest : %s\n\n", dstDir);

    RobocopyRecursiveDepth(srcDir, dstDir, copySubdirs, copyEmptySubdirs, purgeExtra, listOnly, &stats, 0);

    wprintf(L"\n-------------------------------------------------------------------------------\n");
    wprintf(L"               Total    Copied   Skipped  Mismatch    FAILED    Extras\n");
    wprintf(L"    Dirs : %9zu %9zu %9d %9d %9d %9d\n", stats.totalDirs, stats.copiedDirs, 0, 0, 0, 0);
    wprintf(L"   Files : %9zu %9zu %9zu %9d %9zu %9d\n", stats.totalFiles, stats.copiedFiles, stats.skippedFiles, 0, stats.failedFiles, 0);
    wprintf(L"   Bytes : %9llu %9llu %9llu\n", stats.totalBytes, stats.copiedBytes, stats.totalBytes - stats.copiedBytes);
    wprintf(L"-------------------------------------------------------------------------------\n");

    if (stats.failedFiles > 0) return 8;
    if (stats.copiedFiles > 0) return 1;
    return 0;
}

static void PrintBaseName(wchar_t *path, const wchar_t *suffix, bool nulTerm) {
    size_t plen = wcslen(path);
    while (plen > 1 && (path[plen - 1] == L'\\' || path[plen - 1] == L'/')) path[--plen] = L'\0';

    const wchar_t *lastBack = wcsrchr(path, L'\\');
    const wchar_t *lastFwd = wcsrchr(path, L'/');
    wchar_t *base = path;
    if (lastBack && lastBack + 1 > base) base = (wchar_t *)(lastBack + 1);
    if (lastFwd && lastFwd + 1 > base) base = (wchar_t *)(lastFwd + 1);

    if (suffix && suffix[0]) {
        size_t blen = wcslen(base);
        size_t slen = wcslen(suffix);
        if (blen > slen && _wcsicmp(base + blen - slen, suffix) == 0) {
            base[blen - slen] = L'\0';
        }
    }
    if (base[0] == L'\0') {
        EmitNameTerminated(L"\\", nulTerm);
        return;
    }
    EmitNameTerminated(base, nulTerm);
}

int Builtin_Basename(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t path[MAX_PATH_LEN], token[MAX_PATH_LEN], suffix[256] = {0};
    bool multiple = false, nulTerm = false;

    while (true) {
        wchar_t *before = cursor;
        if (!ReadPathToken(&cursor, token, _countof(token))) break;
        if (_wcsicmp(token, L"--") == 0) break;
        if (_wcsicmp(token, L"-a") == 0 || _wcsicmp(token, L"--multiple") == 0) {
            multiple = true;
        } else if (_wcsicmp(token, L"-z") == 0 || _wcsicmp(token, L"--zero") == 0) {
            nulTerm = true;
        } else if (_wcsicmp(token, L"-s") == 0 || _wcsicmp(token, L"--suffix") == 0) {
            if (!ReadPathToken(&cursor, suffix, _countof(suffix))) {
                wprintf(L"Usage: basename [-a] [-s SUFFIX] [-z] <path>...\n");
                return 1;
            }
            multiple = true;
        } else {
            cursor = before;
            break;
        }
    }

    if (!multiple) {
        if (!ReadPathToken(&cursor, path, _countof(path))) {
            wprintf(L"Usage: basename <path> [suffix]\n");
            return 1;
        }
        ReadPathToken(&cursor, suffix, _countof(suffix));
        PrintBaseName(path, suffix, nulTerm);
        return 0;
    }

    if (!ReadPathToken(&cursor, path, _countof(path))) {
        wprintf(L"Usage: basename [-a] [-s SUFFIX] [-z] <path>...\n");
        return 1;
    }
    do {
        PrintBaseName(path, suffix, nulTerm);
    } while (ReadPathToken(&cursor, path, _countof(path)));
    return 0;
}

static bool IsBuiltinVerbName(const wchar_t *verb) {
    for (size_t i = 0; i < g_AllBuiltinVerbsCount; i++) {
        if (_wcsicmp(verb, g_AllBuiltinVerbs[i]) == 0) return true;
    }
    return false;
}

typedef struct WhereContext {
    wchar_t printed[64][MAX_PATH_LEN];
    size_t printedCount;
} WhereContext;

static bool PrintWhereResult(const wchar_t *path, WhereContext *ctx, bool quiet) {
    if (!ctx) return false;
    for (size_t i = 0; i < ctx->printedCount; i++) {
        if (_wcsicmp(ctx->printed[i], path) == 0) return true;
    }
    if (ctx->printedCount < 64) {
        wcscpy_s(ctx->printed[ctx->printedCount], MAX_PATH_LEN, path);
        ctx->printedCount++;
    }
    if (!quiet) wprintf(L"%s\n", path);
    return true;
}

int Builtin_Where(const wchar_t *verb, wchar_t *args) {
    bool isWhich = (verb && _wcsicmp(verb, L"which") == 0);
    bool findAll = !isWhich; /* 'where' defaults to multi-match, 'which' defaults to single */
    bool quiet = false;
    wchar_t name[MAX_PATH_LEN] = {0};

    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    while (ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
        if (_wcsicmp(token, L"-a") == 0 || _wcsicmp(token, L"/a") == 0) {
            findAll = true;
        } else if (_wcsicmp(token, L"-q") == 0 || _wcsicmp(token, L"/q") == 0) {
            quiet = true;
        } else if (!name[0]) {
            wcscpy_s(name, MAX_PATH_LEN, token);
        } else {
            wprintf(L"The syntax of the command is incorrect.\n");
            return 1;
        }
    }

    if (!name[0]) {
        wprintf(L"The syntax of the command is incorrect.\n");
        return 1;
    }

    bool foundAny = false;
    for (size_t i = 0; i < _countof(g_Aliases); i++) {
        if (g_Aliases[i].used && _wcsicmp(g_Aliases[i].name, name) == 0) {
            if (!quiet) wprintf(L"%s: aliased to %s\n", g_Aliases[i].name, g_Aliases[i].value);
            foundAny = true;
            if (!findAll) return 0;
            break;
        }
    }
    if (IsBuiltinVerbName(name)) {
        if (!quiet) wprintf(L"%s: CommandCore built-in command\n", name);
        foundAny = true;
        if (!findAll) return 0;
    }

    const wchar_t *lastSlash = wcsrchr(name, L'\\');
    const wchar_t *lastFwdSlash = wcsrchr(name, L'/');
    const wchar_t *base = name;
    if (lastSlash && lastSlash + 1 > base) base = lastSlash + 1;
    if (lastFwdSlash && lastFwdSlash + 1 > base) base = lastFwdSlash + 1;
    bool hasExt = (wcschr(base, L'.') != NULL);
    bool hasDirSep = (lastSlash != NULL || lastFwdSlash != NULL);

    wchar_t pathExt[1024] = {0};
    if (!GetEnvironmentVariableW(L"PATHEXT", pathExt, _countof(pathExt)) || !*pathExt) {
        wcscpy_s(pathExt, _countof(pathExt), L".COM;.EXE;.BAT;.CMD;.SH");
    } else if (!wcsstr(pathExt, L".SH") && !wcsstr(pathExt, L".sh")) {
        wcscat_s(pathExt, _countof(pathExt), L";.SH");
    }

    wchar_t extList[32][32] = {{0}};
    size_t extCount = 0;
    wchar_t extBuf[1024];
    wcscpy_s(extBuf, _countof(extBuf), pathExt);
    wchar_t *pExtCtx = NULL;
    for (wchar_t *ext = wcstok_s(extBuf, L";", &pExtCtx); ext; ext = wcstok_s(NULL, L";", &pExtCtx)) {
        if (*ext && extCount < 32) {
            wcscpy_s(extList[extCount++], 32, ext);
        }
    }

    WhereContext *whereCtx = (WhereContext *)calloc(1, sizeof(WhereContext));
    if (!whereCtx) return 1;

    wchar_t result[MAX_PATH_LEN] = {0};

    /* Check direct / standard search first */
    if (hasExt) {
        if (SearchPathW(NULL, name, NULL, MAX_PATH_LEN, result, NULL)) {
            PrintWhereResult(result, whereCtx, quiet);
            foundAny = true;
            if (!findAll) { free(whereCtx); return 0; }
        }
    } else {
        for (size_t e = 0; e < extCount; e++) {
            if (SearchPathW(NULL, name, extList[e], MAX_PATH_LEN, result, NULL)) {
                PrintWhereResult(result, whereCtx, quiet);
                foundAny = true;
                if (!findAll) { free(whereCtx); return 0; }
            }
        }
    }

    /* If multi-match and not a path with directory separators, search each directory in %PATH% */
    if (findAll && !hasDirSep) {
        wchar_t *envPath = (wchar_t *)malloc(32768 * sizeof(wchar_t));
        if (envPath) {
            envPath[0] = L'\0';
            GetEnvironmentVariableW(L"PATH", envPath, 32768);
            wchar_t *pCtx = NULL;
            for (wchar_t *dir = wcstok_s(envPath, L";", &pCtx); dir; dir = wcstok_s(NULL, L";", &pCtx)) {
                dir = TrimWhitespace(dir);
                size_t dlen = wcslen(dir);
                if (dlen >= 2 && dir[0] == L'"' && dir[dlen - 1] == L'"') {
                    dir[dlen - 1] = L'\0';
                    dir++;
                    dir = TrimWhitespace(dir);
                    dlen = wcslen(dir);
                }
                if (dlen == 0) continue;

                if (hasExt) {
                    if (SearchPathW(dir, name, NULL, MAX_PATH_LEN, result, NULL)) {
                        PrintWhereResult(result, whereCtx, quiet);
                        foundAny = true;
                    }
                } else {
                    for (size_t e = 0; e < extCount; e++) {
                        if (SearchPathW(dir, name, extList[e], MAX_PATH_LEN, result, NULL)) {
                            PrintWhereResult(result, whereCtx, quiet);
                            foundAny = true;
                        }
                    }
                }
            }
            free(envPath);
        }
    }

    free(whereCtx);
    if (foundAny) return 0;
    if (!quiet) wprintf(L"Could not find %s on PATH.\n", name);
    return 1;
}

/* -exec template: "{}" is replaced by the quoted path. In batch (+) mode the quoted paths are collected and run once. */
typedef struct FindExecSpec {
    wchar_t tmpl[MAX_CMD_LEN];
    bool batch;
    wchar_t batchList[MAX_CMD_LEN];
    wchar_t **matches;   /* per-match mode: paths queued during the walk, run after it */
    size_t matchCount;
    size_t matchCap;
} FindExecSpec;

static void FindFreeExecSpec(FindExecSpec *exec) {
    if (!exec) return;
    for (size_t i = 0; i < exec->matchCount; i++) free(exec->matches[i]);
    free(exec->matches);
    free(exec);
}

typedef struct FindWalkOptions {
    const wchar_t *namePat;
    const wchar_t *pathPat;   /* NULL when -path was not given */
    wchar_t typeFilter;
    int minDepth;
    int maxDepth;             /* -1 means unlimited */
    FindExecSpec *exec;       /* NULL when -exec was not given */
} FindWalkOptions;

/* Replaces each "{}" in tmpl with subst, appending subst when tmpl has no placeholder. */
static void FindBuildExecCommand(const wchar_t *tmpl, const wchar_t *subst, wchar_t *out, size_t outSize) {
    size_t n = 0;
    bool placed = false;
    for (const wchar_t *p = tmpl; *p && n + 1 < outSize; ) {
        if (p[0] == L'{' && p[1] == L'}') {
            placed = true;
            for (const wchar_t *s = subst; *s && n + 1 < outSize; s++) out[n++] = *s;
            p += 2;
        } else {
            out[n++] = *p++;
        }
    }
    if (!placed && subst[0]) {
        if (n + 1 < outSize) out[n++] = L' ';
        for (const wchar_t *s = subst; *s && n + 1 < outSize; s++) out[n++] = *s;
    }
    out[n] = L'\0';
}

/* Matched paths are re-parsed as command text, so paths with shell metacharacters are refused. */
static bool FindPathIsExecSafe(const wchar_t *path) {
    return wcspbrk(path, L"\"`$%&|;^<>!()\r\n") == NULL;
}

/* Per-match commands are not executed during the walk: nesting ExecuteCommand inside FindWalkRecursive overflows the stack. */
static void FindHandleMatch(FindExecSpec *exec, const wchar_t *path) {
    if (!FindPathIsExecSafe(path)) {
        fwprintf(stderr, L"find: skipping path with shell metacharacters: %s\n", path);
        return;
    }
    if (exec->batch) {
        wchar_t quoted[MAX_PATH_LEN + 2];
        swprintf_s(quoted, _countof(quoted), L"\"%s\"", path);
        size_t curLen = wcslen(exec->batchList);
        size_t qLen = wcslen(quoted);
        if (curLen + (curLen > 0 ? 1 : 0) + qLen + 1 >= _countof(exec->batchList)) {
            if (curLen > 0) {
                wchar_t cmd[MAX_CMD_LEN];
                FindBuildExecCommand(exec->tmpl, exec->batchList, cmd, _countof(cmd));
                ExecuteCommand(cmd);
                exec->batchList[0] = L'\0';
            }
        }
        if (wcslen(exec->batchList) + (exec->batchList[0] ? 1 : 0) + qLen + 1 < _countof(exec->batchList)) {
            if (exec->batchList[0]) wcscat_s(exec->batchList, _countof(exec->batchList), L" ");
            wcscat_s(exec->batchList, _countof(exec->batchList), quoted);
        }
        return;
    }
    if (exec->matchCount == exec->matchCap) {
        size_t newCap = exec->matchCap ? exec->matchCap * 2 : 16;
        wchar_t **grown = (wchar_t **)realloc(exec->matches, newCap * sizeof(wchar_t *));
        if (!grown) return;
        exec->matches = grown;
        exec->matchCap = newCap;
    }
    wchar_t *copy = _wcsdup(path);
    if (copy) exec->matches[exec->matchCount++] = copy;
}

static void FindRunPerMatch(FindExecSpec *exec) {
    wchar_t *cmd = (wchar_t *)malloc(MAX_CMD_LEN * sizeof(wchar_t));
    if (!cmd) return;
    for (size_t i = 0; i < exec->matchCount && !g_Interrupted; i++) {
        wchar_t quoted[MAX_PATH_LEN + 2];
        swprintf_s(quoted, _countof(quoted), L"\"%s\"", exec->matches[i]);
        FindBuildExecCommand(exec->tmpl, quoted, cmd, MAX_CMD_LEN);
        ExecuteCommand(cmd);
    }
    free(cmd);
}

/* level is the number of directories between the root and dir; entries in dir have depth level+1. */
static void FindWalkRecursive(const wchar_t *dir, const FindWalkOptions *opts, int level) {
    if (level > 32 || g_Interrupted) return;
    wchar_t search[MAX_PATH_LEN];
    if (swprintf_s(search, _countof(search), L"%s\\*", dir) < 0) return;

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(search, &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (g_Interrupted) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        wchar_t full[MAX_PATH_LEN];
        if (swprintf_s(full, _countof(full), L"%s\\%s", dir, fd.cFileName) < 0) continue;
        int entryDepth = level + 1;

        bool typeOk = (opts->typeFilter == 0) || (opts->typeFilter == L'd' && isDir) || (opts->typeFilter == L'f' && !isDir);
        bool nameOk = (!opts->namePat || !*opts->namePat || MatchWildcard(opts->namePat, fd.cFileName));
        bool pathOk = !opts->pathPat || MatchWildcard(opts->pathPat, full);
        bool depthOk = entryDepth >= opts->minDepth && (opts->maxDepth < 0 || entryDepth <= opts->maxDepth);
        if (typeOk && nameOk && pathOk && depthOk) {
            if (opts->exec) {
                FindHandleMatch(opts->exec, full);
            } else {
                wprintf(L"%s\n", full);
            }
        }
        if (isDir && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            (opts->maxDepth < 0 || entryDepth < opts->maxDepth)) {
            FindWalkRecursive(full, opts, level + 1);
        }
    } while (!g_Interrupted && FindNextFileW(h, &fd));

    FindClose(h);
}

static bool ParseFindDepth(wchar_t **cursor, int *out) {
    wchar_t text[32];
    long long v;
    if (!ReadTokenEx(cursor, text, _countof(text), true) || !ParseSignedInteger(text, &v) || v < 0 || v > 1000000) {
        return false;
    }
    *out = (int)v;
    return true;
}

static int Builtin_PosixFind(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t root[MAX_PATH_LEN] = L".";
    wchar_t namePat[MAX_PATH_LEN] = L"*";
    wchar_t pathPat[MAX_PATH_LEN] = {0};
    wchar_t typeFilter = 0;
    int minDepth = 0;
    int maxDepth = -1;
    bool havePath = false;
    bool rootSet = false;
    FindExecSpec *exec = NULL;
    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"-name") == 0 || _wcsicmp(token, L"-iname") == 0) {
            /* Name matching is already case-insensitive, so -iname is an alias of -name. */
            if (!ReadTokenEx(&cursor, namePat, _countof(namePat), true)) {
                wprintf(L"Usage: find [dir] [-name|-iname pattern] [-path pattern] [-type f|d] [-mindepth n] [-maxdepth n] [-print]\n");
                return 1;
            }
        } else if (_wcsicmp(token, L"-path") == 0) {
            if (!ReadTokenEx(&cursor, pathPat, _countof(pathPat), true)) {
                wprintf(L"Usage: find [dir] [-name|-iname pattern] [-path pattern] [-type f|d] [-mindepth n] [-maxdepth n] [-print]\n");
                return 1;
            }
            for (wchar_t *p = pathPat; *p; p++) {
                if (*p == L'/') *p = L'\\';
            }
            havePath = true;
        } else if (_wcsicmp(token, L"-type") == 0) {
            wchar_t t[16];
            if (!ReadTokenEx(&cursor, t, _countof(t), true) || (towlower(t[0]) != L'f' && towlower(t[0]) != L'd')) {
                wprintf(L"Usage: find [dir] [-name|-iname pattern] [-path pattern] [-type f|d] [-mindepth n] [-maxdepth n] [-print]\n");
                return 1;
            }
            typeFilter = (wchar_t)towlower(t[0]);
        } else if (_wcsicmp(token, L"-mindepth") == 0) {
            if (!ParseFindDepth(&cursor, &minDepth)) {
                wprintf(L"find: -mindepth requires a non-negative integer\n");
                return 1;
            }
        } else if (_wcsicmp(token, L"-maxdepth") == 0) {
            if (!ParseFindDepth(&cursor, &maxDepth)) {
                wprintf(L"find: -maxdepth requires a non-negative integer\n");
                return 1;
            }
        } else if (_wcsicmp(token, L"-print") == 0) {
            /* Output is always printed; accepted for compatibility. */
        } else if (_wcsicmp(token, L"-exec") == 0) {
            if (exec) {
                wprintf(L"find: only one -exec is supported\n");
                return 1;
            }
            exec = (FindExecSpec *)calloc(1, sizeof(FindExecSpec));
            if (!exec) return 1;
            bool terminated = false;
            bool lastWasPlaceholder = false;
            wchar_t part[MAX_PATH_LEN];
            while (ReadTokenEx(&cursor, part, _countof(part), false)) {
                if (wcscmp(part, L";") == 0 || wcscmp(part, L"\\;") == 0) {
                    terminated = true;
                    break;
                }
                if (wcscmp(part, L"+") == 0 && lastWasPlaceholder) {
                    exec->batch = true;
                    terminated = true;
                    break;
                }
                lastWasPlaceholder = wcscmp(part, L"{}") == 0;
                if (exec->tmpl[0]) wcscat_s(exec->tmpl, _countof(exec->tmpl), L" ");
                wcscat_s(exec->tmpl, _countof(exec->tmpl), part);
            }
            if (!terminated || !exec->tmpl[0]) {
                wprintf(L"find: -exec requires a command terminated by ';' or '+'\n");
                free(exec);
                return 1;
            }
        } else if (token[0] == L'-') {
            wprintf(L"find: unknown primary or option '%s'\n", token);
            FindFreeExecSpec(exec);
            return 1;
        } else if (!rootSet) {
            wcscpy_s(root, _countof(root), token);
            rootSet = true;
        }
    }

    size_t rlen = wcslen(root);
    while (rlen > 1 && (root[rlen - 1] == L'\\' || root[rlen - 1] == L'/')) {
        root[--rlen] = L'\0';
    }
    FindWalkOptions opts = {namePat, havePath ? pathPat : NULL, typeFilter, minDepth, maxDepth, exec};
    FindWalkRecursive(root, &opts, 0);
    int rc = 0;
    if (exec && exec->batch && exec->batchList[0]) {
        wchar_t cmd[MAX_CMD_LEN];
        FindBuildExecCommand(exec->tmpl, exec->batchList, cmd, _countof(cmd));
        rc = ExecuteCommand(cmd);
    } else if (exec) {
        FindRunPerMatch(exec);
        rc = g_LastExitCode;
    }
    FindFreeExecSpec(exec);
    return rc;
}

static int Builtin_DosFind(wchar_t *args) {
    bool invertMatch = false;
    bool countOnly = false;
    bool showLineNumbers = false;
    bool ignoreCase = false;
    wchar_t searchStr[MAX_CMD_LEN] = {0};
    wchar_t files[64][MAX_PATH_LEN];
    int fileCount = 0;

    wchar_t *cursor = args ? args : L"";
    wchar_t token[MAX_CMD_LEN];

    while (ReadTokenEx(&cursor, token, _countof(token), false)) {
        if (token[0] != L'"' && (_wcsicmp(token, L"/v") == 0 || _wcsicmp(token, L"-v") == 0)) {
            invertMatch = true;
        } else if (token[0] != L'"' && (_wcsicmp(token, L"/c") == 0 || _wcsicmp(token, L"-c") == 0)) {
            countOnly = true;
        } else if (token[0] != L'"' && (_wcsicmp(token, L"/n") == 0 || _wcsicmp(token, L"-n") == 0)) {
            showLineNumbers = true;
        } else if (token[0] != L'"' && (_wcsicmp(token, L"/i") == 0 || _wcsicmp(token, L"-i") == 0)) {
            ignoreCase = true;
        } else if (token[0] != L'"' && _wcsicmp(token, L"/offline") == 0) {
            /* ignore */
        } else if (token[0] != L'"' && (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-?") == 0 || _wcsicmp(token, L"--help") == 0)) {
            wprintf(L"FIND [/V] [/C] [/N] [/I] [/OFF[LINE]] \"string\" [[drive:][path]filename[ ...]]\n\n"
                    L"  /V         Displays all lines NOT containing the specified string.\n"
                    L"  /C         Displays only the count of lines containing the string.\n"
                    L"  /N         Displays line numbers with the displayed lines.\n"
                    L"  /I         Ignores the case of characters when searching for the string.\n"
                    L"  \"string\"   Specifies the text string to find.\n"
                    L"  [filename] Specifies a file or files to search.\n");
            return 0;
        } else if (!searchStr[0]) {
            wchar_t *s = token;
            if (s[0] == L'"') {
                s++;
                size_t sl = wcslen(s);
                if (sl > 0 && s[sl - 1] == L'"') s[sl - 1] = L'\0';
            }
            wcscpy_s(searchStr, _countof(searchStr), s);
        } else {
            if (fileCount < 64) {
                wchar_t *f = token;
                if (f[0] == L'"') {
                    f++;
                    size_t fl = wcslen(f);
                    if (fl > 0 && f[fl - 1] == L'"') f[fl - 1] = L'\0';
                }
                wcscpy_s(files[fileCount++], MAX_PATH_LEN, f);
            }
        }
    }

    if (!searchStr[0]) {
        wprintf(L"FIND: Parameter format not correct\n");
        return 2;
    }

    bool anyMatch = false;

    if (fileCount == 0) {
        wchar_t line[MAX_CMD_LEN];
        int lineNo = 0;
        int matchCount = 0;
        while (fgetws(line, _countof(line), stdin)) {
            lineNo++;
            size_t l = wcslen(line);
            while (l > 0 && (line[l - 1] == L'\n' || line[l - 1] == L'\r')) line[--l] = L'\0';
            bool found = ContainsSubstring(line, searchStr, ignoreCase);
            if (invertMatch) found = !found;
            if (found) {
                matchCount++;
                anyMatch = true;
                if (!countOnly) {
                    if (showLineNumbers) {
                        wprintf(L"[%d]%s\n", lineNo, line);
                    } else {
                        wprintf(L"%s\n", line);
                    }
                }
            }
        }
        if (countOnly) {
            wprintf(L"%d\n", matchCount);
        }
        return anyMatch ? 0 : 1;
    }

    int exitStatus = 1;

    for (int fi = 0; fi < fileCount; fi++) {
        wchar_t *fileSpec = files[fi];
        WIN32_FIND_DATAW fd;
        HANDLE hFind = FindFirstFileW(fileSpec, &fd);
        if (hFind == INVALID_HANDLE_VALUE) {
            wprintf(L"File not found - %s\n", fileSpec);
            continue;
        }

        wchar_t dirPart[MAX_PATH_LEN] = {0};
        const wchar_t *lastSlash = wcsrchr(fileSpec, L'\\');
        const wchar_t *fwdSlash = wcsrchr(fileSpec, L'/');
        if (fwdSlash > lastSlash) lastSlash = fwdSlash;
        if (lastSlash) {
            wcsncpy_s(dirPart, _countof(dirPart), fileSpec, (size_t)(lastSlash - fileSpec + 1));
        }

        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            wchar_t targetPath[MAX_PATH_LEN];
            swprintf_s(targetPath, MAX_PATH_LEN, L"%s%s", dirPart, fd.cFileName);

            FILE *f = NULL;
            if (_wfopen_s(&f, targetPath, L"rt, ccs=UTF-8") != 0 || !f) {
                if (_wfopen_s(&f, targetPath, L"rt") != 0 || !f) {
                    wprintf(L"File not found - %s\n", targetPath);
                    continue;
                }
            }

            wchar_t upperName[MAX_PATH_LEN];
            wcscpy_s(upperName, _countof(upperName), targetPath);
            _wcsupr_s(upperName, _countof(upperName));

            int lineNo = 0;
            int fileMatches = 0;
            wchar_t line[MAX_CMD_LEN];

            if (!countOnly) {
                wprintf(L"\n---------- %s\n", upperName);
            }

            while (fgetws(line, _countof(line), f)) {
                lineNo++;
                size_t l = wcslen(line);
                while (l > 0 && (line[l - 1] == L'\n' || line[l - 1] == L'\r')) line[--l] = L'\0';
                bool found = ContainsSubstring(line, searchStr, ignoreCase);
                if (invertMatch) found = !found;
                if (found) {
                    fileMatches++;
                    anyMatch = true;
                    exitStatus = 0;
                    if (!countOnly) {
                        if (showLineNumbers) {
                            wprintf(L"[%d]%s\n", lineNo, line);
                        } else {
                            wprintf(L"%s\n", line);
                        }
                    }
                }
            }
            fclose(f);

            if (countOnly) {
                wprintf(L"\n---------- %s: %d\n", upperName, fileMatches);
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }

    return exitStatus;
}

int Builtin_Find(wchar_t *args) {
    if (args) {
        wchar_t *cur = args;
        wchar_t tok[MAX_PATH_LEN];
        while (ReadTokenEx(&cur, tok, _countof(tok), false)) {
            if (tok[0] != L'"' && (_wcsicmp(tok, L"-name") == 0 || _wcsicmp(tok, L"-iname") == 0 ||
                                  _wcsicmp(tok, L"-path") == 0 || _wcsicmp(tok, L"-type") == 0 ||
                                  _wcsicmp(tok, L"-mindepth") == 0 || _wcsicmp(tok, L"-maxdepth") == 0 ||
                                  _wcsicmp(tok, L"-print") == 0 || _wcsicmp(tok, L"-exec") == 0)) {
                return Builtin_PosixFind(args);
            }
        }
    }
    return Builtin_DosFind(args);
}

int Builtin_Subst(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        /* List all active SUBST virtual drives */
        wchar_t devName[3] = { L'A', L':', L'\0' };
        wchar_t target[MAX_PATH_LEN] = {0};
        for (wchar_t letter = L'A'; letter <= L'Z'; letter++) {
            devName[0] = letter;
            if (QueryDosDeviceW(devName, target, _countof(target)) > 0) {
                if (wcsncmp(target, L"\\??\\", 4) == 0) {
                    wprintf(L"%s\\: => %s\n", devName, target + 4);
                }
            }
        }
        return 0;
    }

    wchar_t *cursor = args;
    wchar_t tok1[MAX_PATH_LEN] = {0};
    wchar_t tok2[MAX_PATH_LEN] = {0};

    if (!ReadTokenEx(&cursor, tok1, _countof(tok1), true)) {
        wprintf(L"The syntax of the command is incorrect.\n");
        return 1;
    }

    if (_wcsicmp(tok1, L"/?") == 0 || _wcsicmp(tok1, L"-h") == 0 || _wcsicmp(tok1, L"--help") == 0) {
        wprintf(L"Associates a path with a drive letter.\n\n");
        wprintf(L"SUBST [drive1: [drive2:]path]\n");
        wprintf(L"SUBST drive1: /D\n\n");
        wprintf(L"  With no arguments, lists the current virtual drives.\n");
        wprintf(L"  /D       Deletes the virtual drive mapping.\n");
        return 0;
    }

    /* Standardize drive name */
    wchar_t devName[3] = { 0 };
    if (iswalpha(tok1[0]) && (tok1[1] == L':' || tok1[1] == L'\0')) {
        devName[0] = (wchar_t)towupper(tok1[0]);
        devName[1] = L':';
        devName[2] = L'\0';
    } else {
        wprintf(L"Invalid parameter - %s\n", tok1);
        return 1;
    }

    if (!ReadTokenEx(&cursor, tok2, _countof(tok2), true)) {
        wprintf(L"The syntax of the command is incorrect.\n");
        return 1;
    }

    /* Delete mapping */
    if (_wcsicmp(tok2, L"/d") == 0 || _wcsicmp(tok2, L"-d") == 0) {
        if (!DefineDosDeviceW(DDD_REMOVE_DEFINITION | DDD_NO_BROADCAST_SYSTEM, devName, NULL)) {
            wprintf(L"Invalid parameter - %s\n", devName);
            return 1;
        }
        return 0;
    }

    /* Create mapping */
    wchar_t fullPath[MAX_PATH_LEN] = {0};
    if (GetFullPathNameW(tok2, _countof(fullPath), fullPath, NULL) == 0) {
        wprintf(L"Path not found - %s\n", tok2);
        return 1;
    }

    DWORD attr = GetFileAttributesW(fullPath);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        wprintf(L"Path not found - %s\n", tok2);
        return 1;
    }

    wchar_t checkBuf[MAX_PATH_LEN] = {0};
    if (QueryDosDeviceW(devName, checkBuf, _countof(checkBuf)) > 0) {
        wprintf(L"Device already exists - %s\n", devName);
        return 1;
    }

    if (!DefineDosDeviceW(DDD_NO_BROADCAST_SYSTEM, devName, fullPath)) {
        wprintf(L"Failed to create virtual drive %s for %s.\n", devName, fullPath);
        return 1;
    }

    return 0;
}

int Builtin_Truename(wchar_t *args) {
    wchar_t path[MAX_PATH_LEN] = {0};
    if (args && (_wcsicmp(TrimWhitespace(args), L"/?") == 0 || _wcsicmp(TrimWhitespace(args), L"-h") == 0 ||
                 _wcsicmp(TrimWhitespace(args), L"--help") == 0)) {
        wprintf(L"Returns the fully resolved (canonical) name of a path.\n\n");
        wprintf(L"TRUENAME [path]\n");
        wprintf(L"  With no path, uses the current directory.\n");
        return 0;
    }
    if (!args || !*TrimWhitespace(args)) {
        GetCurrentDirectoryW(_countof(path), path);
    } else {
        wchar_t *cursor = args;
        if (!ReadPathToken(&cursor, path, _countof(path))) {
            wprintf(L"The syntax of the command is incorrect.\n");
            return 1;
        }
    }

    wchar_t fullPath[MAX_PATH_LEN] = {0};
    if (GetFullPathNameW(path, _countof(fullPath), fullPath, NULL) == 0) {
        wcsncpy_s(fullPath, _countof(fullPath), path, _TRUNCATE);
    }

    /* If starts with drive letter, check for SUBST mapping */
    if (iswalpha(fullPath[0]) && fullPath[1] == L':') {
        wchar_t devName[3] = { fullPath[0], L':', L'\0' };
        wchar_t devTarget[MAX_PATH_LEN] = {0};
        if (QueryDosDeviceW(devName, devTarget, _countof(devTarget)) > 0) {
            if (wcsncmp(devTarget, L"\\??\\", 4) == 0) {
                wchar_t remapped[MAX_PATH_LEN] = {0};
                swprintf_s(remapped, _countof(remapped), L"%s%s", devTarget + 4, fullPath + 2);
                wcscpy_s(fullPath, _countof(fullPath), remapped);
            }
        }
    }

    /* Resolve symlinks or junctions to final canonical path if available */
    HANDLE h = CreateFileW(fullPath, FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        wchar_t finalPath[MAX_PATH_LEN] = {0};
        DWORD res = GetFinalPathNameByHandleW(h, finalPath, _countof(finalPath), FILE_NAME_NORMALIZED);
        CloseHandle(h);
        if (res > 0 && res < _countof(finalPath)) {
            if (wcsncmp(finalPath, L"\\\\?\\UNC\\", 8) == 0) {
                wprintf(L"\\\\%s\n", finalPath + 8);
                return 0;
            } else if (wcsncmp(finalPath, L"\\\\?\\", 4) == 0) {
                wprintf(L"%s\n", finalPath + 4);
                return 0;
            }
            wprintf(L"%s\n", finalPath);
            return 0;
        }
    }

    wprintf(L"%s\n", fullPath);
    return 0;
}

static bool DeltreeNukeRecursiveDepth(const wchar_t *dirPath, int depth) {
    if (depth > 64) return false;
    wchar_t searchPattern[MAX_PATH_LEN];
    swprintf_s(searchPattern, _countof(searchPattern), L"%s\\*", dirPath);

    WIN32_FIND_DATAW ffd;
    HANDLE hFind = FindFirstFileW(searchPattern, &ffd);
    if (hFind == INVALID_HANDLE_VALUE) {
        SetFileAttributesW(dirPath, FILE_ATTRIBUTE_NORMAL);
        return RemoveDirectoryW(dirPath) != FALSE;
    }

    do {
        if (g_Interrupted) break;
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) {
            continue;
        }

        wchar_t childPath[MAX_PATH_LEN];
        swprintf_s(childPath, _countof(childPath), L"%s\\%s", dirPath, ffd.cFileName);

        SetFileAttributesW(childPath, FILE_ATTRIBUTE_NORMAL);

        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            /* Reparse point / junction: unlink without traversing target */
            if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                RemoveDirectoryW(childPath);
            } else {
                DeleteFileW(childPath);
            }
        } else if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            DeltreeNukeRecursiveDepth(childPath, depth + 1);
            RemoveDirectoryW(childPath);
        } else {
            DeleteFileW(childPath);
        }
    } while (FindNextFileW(hFind, &ffd));

    FindClose(hFind);
    if (g_Interrupted) return false;

    SetFileAttributesW(dirPath, FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryW(dirPath) != FALSE;
}

static bool DeltreeNukeRecursive(const wchar_t *dirPath) {
    return DeltreeNukeRecursiveDepth(dirPath, 0);
}

int Builtin_Deltree(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"Usage: deltree [/y] [/confirm] [/dryrun] <directory_or_file ...>\n");
        return 1;
    }

    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    bool yesToAll = false;
    bool dryRun = false;
    wchar_t targets[16][MAX_PATH_LEN];
    size_t targetCount = 0;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"/y") == 0 || _wcsicmp(token, L"-y") == 0) {
            yesToAll = true;
        } else if (_wcsicmp(token, L"/confirm") == 0 || _wcsicmp(token, L"--confirm") == 0 ||
                   _wcsicmp(token, L"/c") == 0 || _wcsicmp(token, L"/p") == 0) {
            yesToAll = false;
        } else if (_wcsicmp(token, L"/dryrun") == 0 || _wcsicmp(token, L"--dry-run") == 0 ||
                   _wcsicmp(token, L"/whatif") == 0 || _wcsicmp(token, L"--what-if") == 0) {
            dryRun = true;
        } else if (targetCount < _countof(targets)) {
            wcscpy_s(targets[targetCount++], MAX_PATH_LEN, token);
        }
    }

    if (targetCount == 0) {
        wprintf(L"Usage: deltree [/y] [/confirm] [/dryrun] <directory_or_file ...>\n");
        return 1;
    }

    int overallStatus = 0;

    for (size_t i = 0; i < targetCount && !g_Interrupted; i++) {
        wchar_t fullPath[MAX_PATH_LEN] = {0};
        DWORD gfp = GetFullPathNameW(targets[i], _countof(fullPath), fullPath, NULL);
        if (gfp == 0 || gfp >= _countof(fullPath)) {
            wcsncpy_s(fullPath, _countof(fullPath), targets[i], _TRUNCATE);
        }

        /* Prevent accidental nuking of root drives like C:\ or protected Windows paths */
        if (XdelIsProtectedSystemPath(fullPath, L"*", true)) {
            wprintf(L"deltree: Security guard blocked deletion of protected path '%s'.\n", fullPath);
            overallStatus = 1;
            continue;
        }

        DWORD attr = GetFileAttributesW(fullPath);
        if (attr == INVALID_FILE_ATTRIBUTES) {
            wprintf(L"File or directory not found - %s\n", targets[i]);
            overallStatus = 1;
            continue;
        }

        if (!yesToAll && !dryRun) {
            wprintf(L"Delete directory \"%s\" and all its subdirectories? [Y]es, [N]o, [C]ancel: ", fullPath);
            fflush(stdout);
            wchar_t ch = XdelReadChoice();
            if (ch == L'c' || ch == L'C' || ch == L'q' || ch == L'Q') {
                wprintf(L"deltree: Operation cancelled.\n");
                return 1;
            }
            if (ch != L'Y' && ch != L'y') {
                continue;
            }
        }

        if (dryRun) {
            wprintf(L"  [DRY-RUN] Would delete tree: %s\n", fullPath);
            continue;
        }

        wprintf(L"Deleting %s ...\n", fullPath);

        SetFileAttributesW(fullPath, FILE_ATTRIBUTE_NORMAL);

        if (attr & FILE_ATTRIBUTE_DIRECTORY) {
            if (!DeltreeNukeRecursive(fullPath)) {
                wprintf(L"Failed to completely remove %s (error %lu).\n", fullPath, GetLastError());
                overallStatus = 1;
            } else {
                CmdcWriteAuditLog(L"deltree", L"DELETE_TREE", fullPath);
            }
        } else {
            if (!DeleteFileW(fullPath)) {
                wprintf(L"Failed to delete %s (error %lu).\n", fullPath, GetLastError());
                overallStatus = 1;
            } else {
                CmdcWriteAuditLog(L"deltree", L"DELETE", fullPath);
            }
        }
    }

    return overallStatus;
}

int Builtin_Rendir(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"CommandCore RENDIR - Rename Directory\n\n"
                L"RENDIR <old_dir> <new_dir>\n\n"
                L"Renames a directory without risking moving it into an existing directory.\n");
        return 1;
    }
    wchar_t *cursor = args;
    wchar_t oldPath[MAX_PATH_LEN] = {0};
    wchar_t newPath[MAX_PATH_LEN] = {0};
    if (!ReadTokenEx(&cursor, oldPath, _countof(oldPath), true)) {
        wprintf(L"Usage: rendir <old_directory> <new_directory>\n");
        return 1;
    }
    if (_wcsicmp(oldPath, L"/?") == 0 || _wcsicmp(oldPath, L"-h") == 0 || _wcsicmp(oldPath, L"--help") == 0) {
        wprintf(L"CommandCore RENDIR - Rename Directory\n\n"
                L"RENDIR <old_dir> <new_dir>\n\n"
                L"Renames a directory without risking moving it into an existing directory.\n");
        return 0;
    }
    if (!ReadTokenEx(&cursor, newPath, _countof(newPath), true)) {
        wprintf(L"Usage: rendir <old_directory> <new_directory>\n");
        return 1;
    }

    wchar_t fullOld[MAX_PATH_LEN] = {0};
    if (!GetFullPathNameW(oldPath, _countof(fullOld), fullOld, NULL)) {
        wcscpy_s(fullOld, _countof(fullOld), oldPath);
    }
    DWORD oldAttr = GetFileAttributesW(fullOld);
    if (oldAttr == INVALID_FILE_ATTRIBUTES || !(oldAttr & FILE_ATTRIBUTE_DIRECTORY)) {
        wprintf(L"rendir: '%s' is not a directory or does not exist.\n", oldPath);
        return 1;
    }

    wchar_t fullNew[MAX_PATH_LEN] = {0};
    if (!wcschr(newPath, L'\\') && !wcschr(newPath, L'/')) {
        wchar_t parent[MAX_PATH_LEN];
        wcscpy_s(parent, _countof(parent), fullOld);
        wchar_t *lastSep = wcsrchr(parent, L'\\');
        if (lastSep) {
            *lastSep = L'\0';
            swprintf_s(fullNew, _countof(fullNew), L"%s\\%s", parent, newPath);
        } else {
            wcscpy_s(fullNew, _countof(fullNew), newPath);
        }
    } else {
        if (!GetFullPathNameW(newPath, _countof(fullNew), fullNew, NULL)) {
            wcscpy_s(fullNew, _countof(fullNew), newPath);
        }
    }

    DWORD newAttr = GetFileAttributesW(fullNew);
    if (newAttr != INVALID_FILE_ATTRIBUTES) {
        wprintf(L"rendir: target '%s' already exists.\n", newPath);
        return 1;
    }

    if (!MoveFileExW(fullOld, fullNew, MOVEFILE_WRITE_THROUGH)) {
        DWORD err = GetLastError();
        wprintf(L"rendir: failed to rename directory '%s' to '%s' (error %lu).\n", oldPath, newPath, err);
        return 1;
    }

    wprintf(L"Renamed directory '%s' -> '%s'\n", oldPath, newPath);
    return 0;
}

static void DelqScanDir(const wchar_t *dir, const wchar_t *filePat, bool recursive, bool dryRun, bool *deleteAll, bool *cancelled, size_t *deletedCount, int depth) {
    if (depth > 64 || g_Interrupted || (cancelled && *cancelled)) return;
    wchar_t search[MAX_PATH_LEN];
    swprintf_s(search, _countof(search), L"%s\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(search, &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (g_Interrupted || (cancelled && *cancelled)) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (recursive) {
                wchar_t nextDir[MAX_PATH_LEN];
                swprintf_s(nextDir, _countof(nextDir), L"%s\\%s", dir, fd.cFileName);
                DelqScanDir(nextDir, filePat, recursive, dryRun, deleteAll, cancelled, deletedCount, depth + 1);
            }
            continue;
        }
        if (!MatchWildcard(filePat, fd.cFileName)) continue;

        wchar_t fullFile[MAX_PATH_LEN];
        swprintf_s(fullFile, _countof(fullFile), L"%s\\%s", dir, fd.cFileName);

        if (dryRun) {
            wprintf(L"  [DRY-RUN] Would delete: %s\n", fullFile);
            (*deletedCount)++;
            continue;
        }

        bool doDelete = *deleteAll;
        if (!*deleteAll) {
            wprintf(L"Delete %s? (Yes/No/All/Quit) [Y]: ", fullFile);
            fflush(stdout);
            wchar_t resp[32];
            if (!fgetws(resp, _countof(resp), stdin)) {
                if (cancelled) *cancelled = true;
                FindClose(h);
                return;
            }
            wchar_t ch = towupper(resp[0]);
            if (ch == L'Y' || ch == L'\n' || ch == L'\r' || ch == L'\0') {
                doDelete = true;
            } else if (ch == L'A') {
                *deleteAll = true;
                doDelete = true;
            } else if (ch == L'Q' || ch == L'C') {
                if (cancelled) *cancelled = true;
                FindClose(h);
                return;
            } else {
                doDelete = false;
            }
        }

        if (doDelete) {
            SetFileAttributesW(fullFile, FILE_ATTRIBUTE_NORMAL);
            if (DeleteFileW(fullFile)) {
                CmdcWriteAuditLog(L"delq", L"DELETE", fullFile);
                (*deletedCount)++;
            } else {
                wprintf(L"delq: failed to delete %s (error %lu)\n", fullFile, GetLastError());
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

int Builtin_Delq(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"CommandCore DELQ / ERAQ - Query Delete\n\n"
                L"DELQ [/S] [/DRYRUN] <file_pattern ...>\n\n"
                L"Interactively prompts [Y]es, [N]o, [A]ll, [Q]uit/[C]ancel before deleting each file.\n"
                L"   /S       Recurse into subdirectories.\n"
                L"   /DRYRUN  Preview matching files without deleting.\n");
        return 1;
    }

    bool recursive = false;
    bool dryRun = false;
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t patterns[32][MAX_PATH_LEN];
    size_t patternCount = 0;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"CommandCore DELQ / ERAQ - Query Delete\n\n"
                    L"DELQ [/S] [/DRYRUN] <file_pattern ...>\n\n"
                    L"   /S       Recurse into subdirectories.\n"
                    L"   /DRYRUN  Preview matching files without deleting.\n");
            return 0;
        } else if (_wcsicmp(token, L"/s") == 0 || _wcsicmp(token, L"-s") == 0) {
            recursive = true;
        } else if (_wcsicmp(token, L"/dryrun") == 0 || _wcsicmp(token, L"--dry-run") == 0 ||
                   _wcsicmp(token, L"/whatif") == 0 || _wcsicmp(token, L"--what-if") == 0) {
            dryRun = true;
        } else if (token[0] != L'-' && token[0] != L'/') {
            if (patternCount < _countof(patterns)) {
                wcscpy_s(patterns[patternCount++], _countof(patterns[0]), token);
            }
        }
    }

    if (patternCount == 0) {
        wprintf(L"Usage: delq [/s] [/dryrun] <file ...>\n");
        return 1;
    }

    bool deleteAll = false;
    bool cancelled = false;
    size_t deletedCount = 0;

    for (size_t p = 0; p < patternCount && !g_Interrupted && !cancelled; p++) {
        const wchar_t *pat = patterns[p];
        wchar_t dir[MAX_PATH_LEN] = L".";
        wchar_t filePat[MAX_PATH_LEN] = L"*";
        const wchar_t *lastSep = wcsrchr(pat, L'\\');
        const wchar_t *lastFwd = wcsrchr(pat, L'/');
        if (lastFwd && (!lastSep || lastFwd > lastSep)) lastSep = lastFwd;
        if (lastSep) {
            size_t dLen = (size_t)(lastSep - pat);
            if (dLen == 0) {
                wcscpy_s(dir, _countof(dir), L"\\");
            } else if (dLen == 2 && pat[1] == L':') {
                wcsncpy_s(dir, _countof(dir), pat, 3);
                dir[3] = L'\0';
            } else {
                wcsncpy_s(dir, _countof(dir), pat, dLen);
                dir[dLen] = L'\0';
            }
            wcscpy_s(filePat, _countof(filePat), lastSep + 1);
        } else if (iswalpha(pat[0]) && pat[1] == L':') {
            wcsncpy_s(dir, _countof(dir), pat, 2);
            dir[2] = L'\0';
            wcscpy_s(filePat, _countof(filePat), pat + 2);
        } else {
            wcscpy_s(filePat, _countof(filePat), pat);
        }

        if (XdelIsProtectedSystemPath(dir, filePat, recursive)) {
            wprintf(L"delq: Security guard blocked mass deletion on protected path '%s'.\n", dir);
            return 1;
        }

        DelqScanDir(dir, filePat, recursive, dryRun, &deleteAll, &cancelled, &deletedCount, 0);
    }

    if (cancelled || g_Interrupted) {
        wprintf(L"delq: Operation cancelled (%zu file(s) deleted).\n", deletedCount);
        return 1;
    }

    wprintf(L"%s %zu file(s).\n", dryRun ? L"Would delete" : L"Deleted", deletedCount);
    return 0;
}

int Builtin_Vinfo(wchar_t *args) {
    wchar_t root[MAX_PATH_LEN] = {0};
    if (args && *TrimWhitespace(args)) {
        wchar_t *cursor = args;
        wchar_t token[MAX_PATH_LEN];
        ReadTokenEx(&cursor, token, _countof(token), true);
        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"CommandCore VINFO - Volume and Filesystem Telemetry\n\n"
                    L"VINFO [drive:]\n\n"
                    L"Displays comprehensive filesystem metrics, cluster geometry, and feature flags.\n");
            return 0;
        }
        if (token[0] && token[1] == L':') {
            root[0] = towupper(token[0]);
            root[1] = L':';
            root[2] = L'\\';
            root[3] = L'\0';
        } else {
            wcscpy_s(root, _countof(root), token);
        }
    } else {
        wchar_t cur[MAX_PATH_LEN];
        GetCurrentDirectoryW(_countof(cur), cur);
        root[0] = cur[0];
        root[1] = L':';
        root[2] = L'\\';
        root[3] = L'\0';
    }

    wchar_t volName[MAX_PATH] = {0};
    DWORD volSerial = 0;
    DWORD maxCompLen = 0;
    DWORD fsFlags = 0;
    wchar_t fsType[64] = {0};

    if (!GetVolumeInformationW(root, volName, _countof(volName), &volSerial,
                               &maxCompLen, &fsFlags, fsType, _countof(fsType))) {
        wprintf(L"vinfo: cannot query volume information for '%s' (error %lu).\n", root, GetLastError());
        return 1;
    }

    DWORD sectorsPerCluster = 0, bytesPerSector = 0, freeClusters = 0, totalClusters = 0;
    GetDiskFreeSpaceW(root, &sectorsPerCluster, &bytesPerSector, &freeClusters, &totalClusters);
    DWORD clusterSize = sectorsPerCluster * bytesPerSector;
    uint64_t totalBytes = (uint64_t)totalClusters * (uint64_t)clusterSize;
    uint64_t freeBytes = (uint64_t)freeClusters * (uint64_t)clusterSize;
    uint64_t usedBytes = totalBytes > freeBytes ? (totalBytes - freeBytes) : 0;
    double usePct = totalBytes > 0 ? ((double)usedBytes * 100.0 / (double)totalBytes) : 0.0;

    wprintf(L"===============================================================================\n");
    wprintf(L" CommandCore VINFO - Volume & Filesystem Telemetry: %s\n", root);
    wprintf(L"===============================================================================\n");
    wprintf(L" Volume Label        : %s\n", volName[0] ? volName : L"(no label)");
    wprintf(L" Serial Number       : %04X-%04X\n", HIWORD(volSerial), LOWORD(volSerial));
    wprintf(L" Filesystem Type     : %s\n", fsType);
    wprintf(L" Max Component Length: %lu characters\n", maxCompLen);
    wprintf(L"-------------------------------------------------------------------------------\n");
    wprintf(L" Sector Size         : %lu bytes\n", bytesPerSector);
    wprintf(L" Sectors Per Cluster : %lu\n", sectorsPerCluster);
    wprintf(L" Cluster Allocation  : %lu bytes (%lu KB)\n", clusterSize, clusterSize / 1024);
    wprintf(L" Total Clusters      : %lu (%llu MB / %.2f GB)\n",
            totalClusters, totalBytes / (1024 * 1024), (double)totalBytes / (1024.0 * 1024.0 * 1024.0));
    wprintf(L" Free Clusters       : %lu (%llu MB / %.2f GB)\n",
            freeClusters, freeBytes / (1024 * 1024), (double)freeBytes / (1024.0 * 1024.0 * 1024.0));
    wprintf(L" Space In Use        : %.2f%%\n", usePct);
    wprintf(L"-------------------------------------------------------------------------------\n");
    wprintf(L" Filesystem Feature Capabilities:\n");
    wprintf(L"   [ %s ] Case Preserved Names       [ %s ] Persistent ACL Security\n",
            (fsFlags & FILE_CASE_PRESERVED_NAMES) ? L"YES" : L" NO",
            (fsFlags & FILE_PERSISTENT_ACLS) ? L"YES" : L" NO");
    wprintf(L"   [ %s ] Unicode Characters On Disk [ %s ] File Compression\n",
            (fsFlags & FILE_UNICODE_ON_DISK) ? L"YES" : L" NO",
            (fsFlags & FILE_FILE_COMPRESSION) ? L"YES" : L" NO");
    wprintf(L"   [ %s ] Disk Quotas Supported      [ %s ] Sparse Files\n",
            (fsFlags & FILE_VOLUME_QUOTAS) ? L"YES" : L" NO",
            (fsFlags & FILE_SUPPORTS_SPARSE_FILES) ? L"YES" : L" NO");
    wprintf(L"   [ %s ] Reparse Points / Junctions [ %s ] Encrypted File System (EFS)\n",
            (fsFlags & FILE_SUPPORTS_REPARSE_POINTS) ? L"YES" : L" NO",
            (fsFlags & FILE_SUPPORTS_ENCRYPTION) ? L"YES" : L" NO");
    wprintf(L"   [ %s ] Named Streams (NTFS ADS)   [ %s ] Object Identifiers\n",
            (fsFlags & FILE_NAMED_STREAMS) ? L"YES" : L" NO",
            (fsFlags & FILE_SUPPORTS_OBJECT_IDS) ? L"YES" : L" NO");
    wprintf(L"===============================================================================\n");
    return 0;
}

static void ReplaceScanDir(const wchar_t *srcDir, const wchar_t *filePat, const wchar_t *dstDir,
                           bool addOnly, bool updateOnly, bool prompt, bool readOnly, bool dryRun,
                           bool *autoAll, bool *cancelled, size_t *pCount, bool recursive, int depth) {
    if (depth > 32 || g_Interrupted || (cancelled && *cancelled)) return;
    wchar_t search[MAX_PATH_LEN];
    swprintf_s(search, _countof(search), L"%s\\*", srcDir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(search, &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (g_Interrupted || (cancelled && *cancelled)) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (recursive) {
                wchar_t nextSrc[MAX_PATH_LEN], nextDst[MAX_PATH_LEN];
                swprintf_s(nextSrc, _countof(nextSrc), L"%s\\%s", srcDir, fd.cFileName);
                swprintf_s(nextDst, _countof(nextDst), L"%s\\%s", dstDir, fd.cFileName);
                ReplaceScanDir(nextSrc, filePat, nextDst, addOnly, updateOnly, prompt, readOnly, dryRun, autoAll, cancelled, pCount, recursive, depth + 1);
            }
            continue;
        }
        if (!MatchWildcard(filePat, fd.cFileName)) continue;

        wchar_t srcFile[MAX_PATH_LEN], dstFile[MAX_PATH_LEN];
        swprintf_s(srcFile, _countof(srcFile), L"%s\\%s", srcDir, fd.cFileName);
        swprintf_s(dstFile, _countof(dstFile), L"%s\\%s", dstDir, fd.cFileName);

        DWORD dstAttr = GetFileAttributesW(dstFile);
        bool dstExists = (dstAttr != INVALID_FILE_ATTRIBUTES);

        if (addOnly) {
            if (dstExists) continue;
        } else {
            if (!dstExists) continue;
            if (updateOnly) {
                WIN32_FILE_ATTRIBUTE_DATA dstFad;
                if (GetFileAttributesExW(dstFile, GetFileExInfoStandard, &dstFad)) {
                    if (CompareFileTime(&fd.ftLastWriteTime, &dstFad.ftLastWriteTime) <= 0) {
                        continue;
                    }
                }
            }
        }

        if (prompt && !dryRun && !(autoAll && *autoAll)) {
            wprintf(L"%s %s? [Y]es, [N]o, [A]ll, [C]ancel: ", addOnly ? L"Add" : L"Replace", dstFile);
            fflush(stdout);
            wchar_t ch = XdelReadChoice();
            if (ch == L'c' || ch == L'C' || ch == L'q' || ch == L'Q') {
                if (cancelled) *cancelled = true;
                break;
            }
            if (ch == L'a' || ch == L'A') {
                if (autoAll) *autoAll = true;
            } else if (ch != L'y' && ch != L'Y') {
                continue;
            }
        }

        if (dryRun) {
            wprintf(L"  [DRY-RUN] Would %s: %s\n", addOnly ? L"add" : L"replace", dstFile);
            (*pCount)++;
            continue;
        }

        if (dstExists && (dstAttr & FILE_ATTRIBUTE_READONLY)) {
            if (!readOnly) continue;
            SetFileAttributesW(dstFile, dstAttr & ~FILE_ATTRIBUTE_READONLY);
        }

        EnsureParentDirectories(dstFile);
        if (CopyFileW(srcFile, dstFile, FALSE)) {
            wprintf(L"%s %s\n", addOnly ? L"Adding" : L"Replacing", dstFile);
            (*pCount)++;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

int Builtin_Replace(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"MS-DOS / PC-DOS REPLACE - Selective File Replacement\n\n"
                L"REPLACE [source_path] [destination_dir] [/A] [/U] [/P] [/S] [/R] [/W] [/DRYRUN]\n\n"
                L"   /A       Add new files to destination directory. Cannot use with /U.\n"
                L"   /U       Update (replace) only files that are older than source files.\n"
                L"   /P       Prompts for confirmation ([Y]es/[N]o/[A]ll/[C]ancel) before replacing.\n"
                L"   /S       Replaces files in all subdirectories of destination directory.\n"
                L"   /R       Replaces read-only files as well as unprotected files.\n"
                L"   /W       Waits for you to insert a disk before beginning.\n"
                L"   /DRYRUN  Preview files that would be added or replaced.\n");
        return 1;
    }

    bool addOnly = false, updateOnly = false, prompt = false, recursive = false, readOnly = false, waitDisk = false, dryRun = false;
    bool autoAll = false, cancelled = false;
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t srcArg[MAX_PATH_LEN] = {0};
    wchar_t dstArg[MAX_PATH_LEN] = {0};

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"REPLACE [source] [destination] [/A] [/U] [/P] [/S] [/R] [/W] [/DRYRUN]\n\n"
                    L"   /A       Add only new files to destination directory.\n"
                    L"   /U       Update only files older than source files.\n"
                    L"   /P       Prompt for confirmation before replacing each file.\n"
                    L"   /S       Search subdirectories of destination directory.\n"
                    L"   /R       Replace read-only files.\n"
                    L"   /W       Wait for disk before starting.\n"
                    L"   /DRYRUN  Preview files that would be added or replaced.\n");
            return 0;
        } else if (_wcsicmp(token, L"/a") == 0 || _wcsicmp(token, L"-a") == 0 ||
                   _wcsicmp(token, L"-n") == 0 || _wcsicmp(token, L"--no-clobber") == 0) {
            addOnly = true;
        } else if (_wcsicmp(token, L"/u") == 0 || _wcsicmp(token, L"-u") == 0) {
            updateOnly = true;
        } else if (_wcsicmp(token, L"/p") == 0 || _wcsicmp(token, L"-p") == 0 ||
                   _wcsicmp(token, L"-i") == 0 || _wcsicmp(token, L"/confirm") == 0 || _wcsicmp(token, L"--confirm") == 0) {
            prompt = true;
        } else if (_wcsicmp(token, L"/dryrun") == 0 || _wcsicmp(token, L"--dry-run") == 0 ||
                   _wcsicmp(token, L"/whatif") == 0 || _wcsicmp(token, L"--what-if") == 0) {
            dryRun = true;
        } else if (_wcsicmp(token, L"/s") == 0 || _wcsicmp(token, L"-s") == 0) {
            recursive = true;
        } else if (_wcsicmp(token, L"/r") == 0 || _wcsicmp(token, L"-r") == 0) {
            readOnly = true;
        } else if (_wcsicmp(token, L"/w") == 0 || _wcsicmp(token, L"-w") == 0) {
            waitDisk = true;
        } else if (!srcArg[0]) {
            wcscpy_s(srcArg, _countof(srcArg), token);
        } else if (!dstArg[0]) {
            wcscpy_s(dstArg, _countof(dstArg), token);
        }
    }

    if (!srcArg[0]) {
        wprintf(L"replace: missing source file specification.\n");
        return 1;
    }
    if (addOnly && updateOnly) {
        wprintf(L"replace: switches /A and /U are mutually exclusive.\n");
        return 1;
    }
    if (!dstArg[0]) {
        wcscpy_s(dstArg, _countof(dstArg), L".");
    }

    if (waitDisk) {
        wprintf(L"Press any key to begin replacing file(s)...\n");
        _getwch();
    }

    wchar_t srcDir[MAX_PATH_LEN] = L".";
    wchar_t filePat[MAX_PATH_LEN] = L"*";
    const wchar_t *lastSep = wcsrchr(srcArg, L'\\');
    const wchar_t *lastFwd = wcsrchr(srcArg, L'/');
    if (lastFwd && (!lastSep || lastFwd > lastSep)) lastSep = lastFwd;
    if (lastSep) {
        size_t dLen = (size_t)(lastSep - srcArg);
        if (dLen == 0) wcscpy_s(srcDir, _countof(srcDir), L"\\");
        else {
            wcsncpy_s(srcDir, _countof(srcDir), srcArg, dLen);
            srcDir[dLen] = L'\0';
        }
        wcscpy_s(filePat, _countof(filePat), lastSep + 1);
    } else {
        wcscpy_s(filePat, _countof(filePat), srcArg);
    }

    size_t count = 0;
    ReplaceScanDir(srcDir, filePat, dstArg, addOnly, updateOnly, prompt, readOnly, dryRun, &autoAll, &cancelled, &count, recursive, 0);
    if (cancelled || g_Interrupted) {
        wprintf(L"replace: Operation cancelled.\n");
        return 1;
    }

    wprintf(L"%zu file(s) %s.\n", count, addOnly ? L"added" : L"replaced");
    return (count > 0) ? 0 : 2;
}

static void FormatHumanSize(uint64_t bytes, wchar_t *out, size_t outLen) {
    const wchar_t *units[] = { L"B", L"KB", L"MB", L"GB", L"TB" };
    int unitIndex = 0;
    double dBytes = (double)bytes;
    while (dBytes >= 1024.0 && unitIndex < 4) {
        dBytes /= 1024.0;
        unitIndex++;
    }
    if (unitIndex == 0) {
        swprintf_s(out, outLen, L"%llu B", (unsigned long long)bytes);
    } else if (dBytes < 10.0) {
        swprintf_s(out, outLen, L"%.2f %s", dBytes, units[unitIndex]);
    } else if (dBytes < 100.0) {
        swprintf_s(out, outLen, L"%.1f %s", dBytes, units[unitIndex]);
    } else {
        swprintf_s(out, outLen, L"%.0f %s", dBytes, units[unitIndex]);
    }
}

typedef struct {
    wchar_t name[MAX_PATH_LEN];
    DWORD attributes;
    uint64_t fileSize;
    uint64_t allocSize;
    uint64_t slackSize;
    FILETIME lastWriteTime;
    wchar_t targetPath[MAX_PATH_LEN];
} XdirEntry;

typedef struct {
    bool recursive;
    bool showSlack;
    bool bare;
    bool showHidden;
    bool humanReadable;
    bool sortActive;
    wchar_t sortKey;
    bool sortReverse;
    bool sortGroupDirs;
    bool filterDirsOnly;
    bool filterFilesOnly;
    bool filterReadOnly;
    bool filterNotReadOnly;
    bool paginate;
    bool outputJson;
    bool outputCsv;
    wchar_t excludePattern[MAX_PATH_LEN];
    bool filterOlder;
    FILETIME threshOlder;
    bool filterNewer;
    FILETIME threshNewer;
    size_t *jsonCount;
} XdirOptions;

static void AppendExcludePattern(wchar_t *dest, size_t destCap, const wchar_t *pattern) {
    if (!dest || !pattern || !pattern[0]) return;
    size_t curLen = wcslen(dest);
    size_t addLen = wcslen(pattern);
    if (curLen > 0) {
        if (curLen + addLen + 2 >= destCap) return;
        dest[curLen] = L';';
        dest[curLen + 1] = L'\0';
        curLen++;
    }
    if (curLen + addLen + 1 < destCap) {
        wcscat_s(dest, destCap, pattern);
    }
}

static bool MatchesExcludePattern(const wchar_t *fileName, const wchar_t *excludeList) {
    if (!excludeList || !excludeList[0]) return false;
    wchar_t buf[MAX_PATH_LEN];
    wcscpy_s(buf, _countof(buf), excludeList);
    wchar_t *nextTok = NULL;
    wchar_t *pat = wcstok_s(buf, L";", &nextTok);
    while (pat) {
        while (*pat == L' ') pat++;
        if (*pat && MatchWildcard(pat, fileName)) {
            return true;
        }
        pat = wcstok_s(NULL, L";", &nextTok);
    }
    return false;
}

static bool ParseAgeFilter(const wchar_t *str, FILETIME *outThreshold) {
    if (!str || !*str) return false;
    wchar_t *endPtr = NULL;
    long val = wcstol(str, &endPtr, 10);
    if (val <= 0) return false;
    uint64_t mult = 864000000000ULL; /* default: days (100-ns intervals in 24h) */
    if (endPtr && (*endPtr == L'h' || *endPtr == L'H')) {
        mult = 36000000000ULL; /* hours */
    } else if (endPtr && (*endPtr == L'd' || *endPtr == L'D')) {
        mult = 864000000000ULL; /* days */
    }
    FILETIME nowFt;
    GetSystemTimeAsFileTime(&nowFt);
    ULARGE_INTEGER uNow, uSub;
    uNow.LowPart = nowFt.dwLowDateTime;
    uNow.HighPart = nowFt.dwHighDateTime;
    uSub.QuadPart = (uint64_t)val * mult;
    if (uNow.QuadPart > uSub.QuadPart) {
        uNow.QuadPart -= uSub.QuadPart;
    } else {
        uNow.QuadPart = 0;
    }
    outThreshold->dwLowDateTime = uNow.LowPart;
    outThreshold->dwHighDateTime = uNow.HighPart;
    return true;
}

static bool ParseDateFilter(const wchar_t *str, FILETIME *outThreshold, bool endOfDay) {
    if (!str || !*str) return false;
    int y = 0, m = 0, d = 0;
    if (swscanf_s(str, L"%d-%d-%d", &y, &m, &d) != 3) return false;
    if (y < 1601 || m < 1 || m > 12 || d < 1 || d > 31) return false;
    SYSTEMTIME st = {0};
    st.wYear = (WORD)y;
    st.wMonth = (WORD)m;
    st.wDay = (WORD)d;
    if (endOfDay) {
        st.wHour = 23;
        st.wMinute = 59;
        st.wSecond = 59;
    }
    FILETIME ftLocal;
    if (!SystemTimeToFileTime(&st, &ftLocal)) return false;
    if (!LocalFileTimeToFileTime(&ftLocal, outThreshold)) {
        *outThreshold = ftLocal;
    }
    return true;
}

static bool MatchesAgeFilter(const FILETIME *ft, bool filterOlder, const FILETIME *threshOlder,
                             bool filterNewer, const FILETIME *threshNewer) {
    if (filterOlder) {
        if (CompareFileTime(ft, threshOlder) >= 0) {
            return false;
        }
    }
    if (filterNewer) {
        if (CompareFileTime(ft, threshNewer) <= 0) {
            return false;
        }
    }
    return true;
}

static void PrintJsonEscaped(const wchar_t *s) {
    if (!s) return;
    for (const wchar_t *p = s; *p; p++) {
        if (*p == L'\\') wprintf(L"\\\\");
        else if (*p == L'\"') wprintf(L"\\\"");
        else if (*p == L'\n') wprintf(L"\\n");
        else if (*p == L'\r') wprintf(L"\\r");
        else if (*p == L'\t') wprintf(L"\\t");
        else putwchar(*p);
    }
}

static void PrintCsvEscaped(const wchar_t *s) {
    if (!s) return;
    bool needQuote = false;
    for (const wchar_t *p = s; *p; p++) {
        if (*p == L',' || *p == L'\"' || *p == L'\n' || *p == L'\r') {
            needQuote = true;
            break;
        }
    }
    if (!needQuote) {
        wprintf(L"%s", s);
        return;
    }
    putwchar(L'\"');
    for (const wchar_t *p = s; *p; p++) {
        if (*p == L'\"') {
            wprintf(L"\"\"");
        } else {
            putwchar(*p);
        }
    }
    putwchar(L'\"');
}

static XdirOptions *s_CurrentXdirOpts = NULL;

static int CompareXdirEntries(const void *a, const void *b) {
    const XdirEntry *ea = (const XdirEntry *)a;
    const XdirEntry *eb = (const XdirEntry *)b;
    bool aIsDir = (ea->attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    bool bIsDir = (eb->attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

    if (s_CurrentXdirOpts && s_CurrentXdirOpts->sortGroupDirs) {
        if (aIsDir && !bIsDir) return -1;
        if (!aIsDir && bIsDir) return 1;
    }

    int cmp = 0;
    wchar_t key = s_CurrentXdirOpts ? s_CurrentXdirOpts->sortKey : L'N';
    switch (towupper(key)) {
        case L'S':
            if (ea->fileSize < eb->fileSize) cmp = -1;
            else if (ea->fileSize > eb->fileSize) cmp = 1;
            else cmp = _wcsicmp(ea->name, eb->name);
            break;
        case L'W':
            if (ea->slackSize < eb->slackSize) cmp = -1;
            else if (ea->slackSize > eb->slackSize) cmp = 1;
            else cmp = _wcsicmp(ea->name, eb->name);
            break;
        case L'E': {
            const wchar_t *extA = wcsrchr(ea->name, L'.');
            const wchar_t *extB = wcsrchr(eb->name, L'.');
            if (!extA) extA = L"";
            if (!extB) extB = L"";
            cmp = _wcsicmp(extA, extB);
            if (cmp == 0) cmp = _wcsicmp(ea->name, eb->name);
            break;
        }
        case L'D': {
            LONG res = CompareFileTime(&ea->lastWriteTime, &eb->lastWriteTime);
            if (res < 0) cmp = -1;
            else if (res > 0) cmp = 1;
            else cmp = _wcsicmp(ea->name, eb->name);
            break;
        }
        case L'N':
        default:
            cmp = _wcsicmp(ea->name, eb->name);
            break;
    }

    if (s_CurrentXdirOpts && s_CurrentXdirOpts->sortReverse) {
        cmp = -cmp;
    }
    return cmp;
}

typedef struct {
    wchar_t ext[16];
    size_t fileCount;
    uint64_t slackBytes;
} XdirExtSlack;

static void XdirRecordSlack(XdirExtSlack *exts, size_t *extCount, size_t maxExts, const wchar_t *fileName, uint64_t slack) {
    if (slack == 0 || !exts || !extCount) return;
    const wchar_t *dot = wcsrchr(fileName, L'.');
    wchar_t ext[16] = L"(none)";
    if (dot && wcslen(dot) < 16) {
        wcsncpy_s(ext, _countof(ext), dot, _TRUNCATE);
        for (wchar_t *p = ext; *p; p++) *p = (wchar_t)towlower(*p);
    }
    for (size_t i = 0; i < *extCount; i++) {
        if (_wcsicmp(exts[i].ext, ext) == 0) {
            exts[i].fileCount++;
            exts[i].slackBytes += slack;
            return;
        }
    }
    if (*extCount < maxExts) {
        wcsncpy_s(exts[*extCount].ext, _countof(exts[*extCount].ext), ext, _TRUNCATE);
        exts[*extCount].fileCount = 1;
        exts[*extCount].slackBytes = slack;
        (*extCount)++;
    }
}

static bool XdirScanDir(const wchar_t *dir, const wchar_t *filePat, const XdirOptions *opts, DWORD clusterSize,
                        size_t *fileCount, size_t *dirCount, uint64_t *totalFileSize, uint64_t *totalAllocSize,
                        XdirExtSlack *exts, size_t *extCount, DirPager *pager, int depth) {
    if (depth > 64 || g_Interrupted) return true;
    wchar_t search[MAX_PATH_LEN];
    swprintf_s(search, _countof(search), L"%s\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(search, &fd);
    if (h == INVALID_HANDLE_VALUE) return true;

    size_t entryCap = 64;
    size_t count = 0;
    XdirEntry *entries = (XdirEntry *)malloc(entryCap * sizeof(XdirEntry));
    if (!entries) {
        FindClose(h);
        return true;
    }

    do {
        if (g_Interrupted) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (!opts->showHidden && (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) continue;
        bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

        if (opts->filterDirsOnly && !isDir) continue;
        if (opts->filterFilesOnly && isDir) continue;
        if (opts->filterReadOnly && !(fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY)) continue;
        if (opts->filterNotReadOnly && (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY)) continue;

        if (MatchesExcludePattern(fd.cFileName, opts->excludePattern)) {
            continue;
        }

        if (!isDir && !MatchesAgeFilter(&fd.ftLastWriteTime, opts->filterOlder, &opts->threshOlder,
                                        opts->filterNewer, &opts->threshNewer)) {
            continue;
        }

        if (!MatchWildcard(filePat, fd.cFileName)) {
            if (isDir && opts->recursive) {
                // Keep searching subdirs
            } else {
                continue;
            }
        }

        if (count >= entryCap) {
            size_t newCap = entryCap * 2;
            XdirEntry *newEnt = (XdirEntry *)realloc(entries, newCap * sizeof(XdirEntry));
            if (!newEnt) break;
            entries = newEnt;
            entryCap = newCap;
        }

        XdirEntry *e = &entries[count];
        ZeroMemory(e, sizeof(*e));
        wcscpy_s(e->name, _countof(e->name), fd.cFileName);
        e->attributes = fd.dwFileAttributes;
        e->lastWriteTime = fd.ftLastWriteTime;

        wchar_t fullItemPath[MAX_PATH_LEN];
        swprintf_s(fullItemPath, _countof(fullItemPath), L"%s\\%s", dir, fd.cFileName);

        if (isDir) {
            e->fileSize = 0;
            e->allocSize = 0;
            e->slackSize = 0;
        } else {
            ULARGE_INTEGER sz;
            sz.HighPart = fd.nFileSizeHigh;
            sz.LowPart = fd.nFileSizeLow;
            e->fileSize = sz.QuadPart;

            /* Physical storage accuracy via GetCompressedFileSizeW */
            DWORD highPart = 0;
            DWORD lowPart = GetCompressedFileSizeW(fullItemPath, &highPart);
            if (lowPart != INVALID_FILE_SIZE || GetLastError() == NO_ERROR) {
                ULARGE_INTEGER uAlloc;
                uAlloc.LowPart = lowPart;
                uAlloc.HighPart = highPart;
                e->allocSize = uAlloc.QuadPart;
            } else {
                if (sz.QuadPart > 0 && clusterSize > 0) {
                    e->allocSize = ((sz.QuadPart + clusterSize - 1) / clusterSize) * clusterSize;
                } else {
                    e->allocSize = 0;
                }
            }

            if (e->allocSize > e->fileSize) {
                e->slackSize = e->allocSize - e->fileSize;
            } else {
                e->slackSize = 0;
            }

            XdirRecordSlack(exts, extCount, 64, fd.cFileName, e->slackSize);
        }

        /* Reparse Point / Symlink Target Resolution */
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            HANDLE hSym = CreateFileW(fullItemPath, FILE_READ_ATTRIBUTES,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
            if (hSym != INVALID_HANDLE_VALUE) {
                wchar_t finalTarget[MAX_PATH_LEN] = {0};
                DWORD res = GetFinalPathNameByHandleW(hSym, finalTarget, _countof(finalTarget), FILE_NAME_NORMALIZED);
                CloseHandle(hSym);
                if (res > 0 && res < _countof(finalTarget)) {
                    if (wcsncmp(finalTarget, L"\\\\?\\UNC\\", 8) == 0) {
                        swprintf_s(e->targetPath, _countof(e->targetPath), L"\\\\%s", finalTarget + 8);
                    } else if (wcsncmp(finalTarget, L"\\\\?\\", 4) == 0) {
                        wcscpy_s(e->targetPath, _countof(e->targetPath), finalTarget + 4);
                    } else {
                        wcscpy_s(e->targetPath, _countof(e->targetPath), finalTarget);
                    }
                }
            }
        }

        count++;
    } while (FindNextFileW(h, &fd) && !g_Interrupted);
    FindClose(h);

    /* In-memory sorting */
    if (opts->sortActive && count > 1) {
        s_CurrentXdirOpts = (XdirOptions *)opts;
        qsort(entries, count, sizeof(XdirEntry), CompareXdirEntries);
    }

    /* Dynamic column width (minimum 30) */
    size_t nameColWidth = 30;
    if (!opts->bare) {
        for (size_t i = 0; i < count; i++) {
            if (!MatchWildcard(filePat, entries[i].name)) continue;
            size_t len = wcslen(entries[i].name);
            if (entries[i].targetPath[0]) {
                len += 4 + wcslen(entries[i].targetPath); // " -> "
            }
            if (len > nameColWidth) nameColWidth = len;
        }
        if (nameColWidth > 64) nameColWidth = 64; // cap column width to reasonable max
    }

    if (depth > 0 && !opts->bare && !opts->outputJson && !opts->outputCsv && count > 0) {
        wprintf(L"\n Directory of %s\n", dir);
        if (!DirPagerLine(pager)) { free(entries); return false; }
    }

    for (size_t i = 0; i < count; i++) {
        if (g_Interrupted) { free(entries); return false; }
        XdirEntry *e = &entries[i];
        bool isDir = (e->attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!MatchWildcard(filePat, e->name)) continue;

        if (isDir) {
            (*dirCount)++;
        } else {
            (*fileCount)++;
            *totalFileSize += e->fileSize;
            *totalAllocSize += e->allocSize;
        }

        if (opts->outputJson) {
            if (opts->jsonCount && *opts->jsonCount > 0) {
                wprintf(L",\n");
            }
            if (opts->jsonCount) (*opts->jsonCount)++;

            FILETIME lft;
            SYSTEMTIME st;
            FileTimeToLocalFileTime(&e->lastWriteTime, &lft);
            FileTimeToSystemTime(&lft, &st);
            wchar_t timeBuf[32];
            swprintf_s(timeBuf, _countof(timeBuf), L"%04d-%02d-%02d %02d:%02d:%02d",
                       st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

            wchar_t fullItemPath[MAX_PATH_LEN];
            swprintf_s(fullItemPath, _countof(fullItemPath), L"%s\\%s", dir, e->name);

            wprintf(L"  {\n"
                    L"    \"name\": \"");
            PrintJsonEscaped(e->name);
            wprintf(L"\",\n"
                    L"    \"path\": \"");
            PrintJsonEscaped(fullItemPath);
            wprintf(L"\",\n"
                    L"    \"type\": \"%s\",\n"
                    L"    \"size\": %llu,\n"
                    L"    \"allocated_size\": %llu,\n"
                    L"    \"modified\": \"%s\",\n"
                    L"    \"attributes\": \"%s%s%s%s%s%s%s%s\",\n"
                    L"    \"target\": \"",
                    isDir ? L"directory" : L"file",
                    (unsigned long long)e->fileSize,
                    (unsigned long long)e->allocSize,
                    timeBuf,
                    (e->attributes & FILE_ATTRIBUTE_READONLY) ? L"R" : L"",
                    (e->attributes & FILE_ATTRIBUTE_HIDDEN) ? L"H" : L"",
                    (e->attributes & FILE_ATTRIBUTE_SYSTEM) ? L"S" : L"",
                    (e->attributes & FILE_ATTRIBUTE_ARCHIVE) ? L"A" : L"",
                    (e->attributes & FILE_ATTRIBUTE_DIRECTORY) ? L"D" : L"",
                    (e->attributes & FILE_ATTRIBUTE_COMPRESSED) ? L"C" : L"",
                    (e->attributes & FILE_ATTRIBUTE_ENCRYPTED) ? L"E" : L"",
                    (e->attributes & FILE_ATTRIBUTE_REPARSE_POINT) ? L"L" : L"");
            PrintJsonEscaped(e->targetPath);
            wprintf(L"\"\n  }");
        } else if (opts->outputCsv) {
            FILETIME lft;
            SYSTEMTIME st;
            FileTimeToLocalFileTime(&e->lastWriteTime, &lft);
            FileTimeToSystemTime(&lft, &st);
            wchar_t timeBuf[32];
            swprintf_s(timeBuf, _countof(timeBuf), L"%04d-%02d-%02d %02d:%02d:%02d",
                       st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

            wchar_t fullItemPath[MAX_PATH_LEN];
            swprintf_s(fullItemPath, _countof(fullItemPath), L"%s\\%s", dir, e->name);

            wchar_t attrStr[9] = {0};
            size_t ai = 0;
            if (e->attributes & FILE_ATTRIBUTE_READONLY) attrStr[ai++] = L'R';
            if (e->attributes & FILE_ATTRIBUTE_HIDDEN)   attrStr[ai++] = L'H';
            if (e->attributes & FILE_ATTRIBUTE_SYSTEM)   attrStr[ai++] = L'S';
            if (e->attributes & FILE_ATTRIBUTE_ARCHIVE)  attrStr[ai++] = L'A';
            if (e->attributes & FILE_ATTRIBUTE_DIRECTORY) attrStr[ai++] = L'D';
            if (e->attributes & FILE_ATTRIBUTE_COMPRESSED) attrStr[ai++] = L'C';
            if (e->attributes & FILE_ATTRIBUTE_ENCRYPTED)  attrStr[ai++] = L'E';
            if (e->attributes & FILE_ATTRIBUTE_REPARSE_POINT) attrStr[ai++] = L'L';

            PrintCsvEscaped(e->name);
            putwchar(L',');
            PrintCsvEscaped(fullItemPath);
            wprintf(L",%s,%llu,%llu,%s,%s,",
                    isDir ? L"directory" : L"file",
                    (unsigned long long)e->fileSize,
                    (unsigned long long)e->allocSize,
                    timeBuf,
                    attrStr);
            PrintCsvEscaped(e->targetPath);
            wprintf(L"\n");
        } else if (opts->bare) {
            wprintf(L"%s\\%s\n", dir, e->name);
            if (!DirPagerLine(pager)) { free(entries); return false; }
        } else {
            wchar_t attrStr[9] = L"........";
            if (e->attributes & FILE_ATTRIBUTE_READONLY) attrStr[0] = L'R';
            if (e->attributes & FILE_ATTRIBUTE_HIDDEN)   attrStr[1] = L'H';
            if (e->attributes & FILE_ATTRIBUTE_SYSTEM)   attrStr[2] = L'S';
            if (e->attributes & FILE_ATTRIBUTE_ARCHIVE)  attrStr[3] = L'A';
            if (e->attributes & FILE_ATTRIBUTE_DIRECTORY) attrStr[4] = L'D';
            if (e->attributes & FILE_ATTRIBUTE_COMPRESSED) attrStr[5] = L'C';
            if (e->attributes & FILE_ATTRIBUTE_ENCRYPTED)  attrStr[6] = L'E';
            if (e->attributes & FILE_ATTRIBUTE_REPARSE_POINT) attrStr[7] = L'L';

            FILETIME lft;
            SYSTEMTIME st;
            FileTimeToLocalFileTime(&e->lastWriteTime, &lft);
            FileTimeToSystemTime(&lft, &st);
            wchar_t timeBuf[32];
            swprintf_s(timeBuf, _countof(timeBuf), L"%04d-%02d-%02d %02d:%02d:%02d",
                       st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

            wchar_t displayBuf[MAX_PATH_LEN * 2];
            if (e->targetPath[0]) {
                swprintf_s(displayBuf, _countof(displayBuf), L"%s -> %s", e->name, e->targetPath);
            } else {
                wcscpy_s(displayBuf, _countof(displayBuf), e->name);
            }

            wchar_t szStr[32], allocStr[32];
            if (isDir) {
                wcscpy_s(szStr, _countof(szStr), L"<DIR>");
                wcscpy_s(allocStr, _countof(allocStr), L"-");
            } else {
                if (opts->humanReadable) {
                    FormatHumanSize(e->fileSize, szStr, _countof(szStr));
                    FormatHumanSize(e->allocSize, allocStr, _countof(allocStr));
                } else {
                    FormatNumberWithCommas(e->fileSize, szStr, _countof(szStr));
                    FormatNumberWithCommas(e->allocSize, allocStr, _countof(allocStr));
                }
            }

            wprintf(L"%-*s  %-8s  %12s  %12s  %s\n",
                    (int)nameColWidth, displayBuf, attrStr, szStr, allocStr, timeBuf);
            if (!DirPagerLine(pager)) { free(entries); return false; }
        }
    }

    /* Subdirectory recursion */
    if (opts->recursive) {
        for (size_t i = 0; i < count; i++) {
            if (g_Interrupted) { free(entries); return false; }
            if ((entries[i].attributes & FILE_ATTRIBUTE_DIRECTORY) &&
                !(entries[i].attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                wchar_t nextDir[MAX_PATH_LEN];
                swprintf_s(nextDir, _countof(nextDir), L"%s\\%s", dir, entries[i].name);
                if (!XdirScanDir(nextDir, filePat, opts, clusterSize,
                                 fileCount, dirCount, totalFileSize, totalAllocSize,
                                 exts, extCount, pager, depth + 1)) {
                    free(entries);
                    return false;
                }
            }
        }
    }

    free(entries);
    return true;
}

static void XdirParseOptionToken(const wchar_t *token, XdirOptions *opts, wchar_t targets[16][MAX_PATH_LEN], size_t *targetCount) {
    if (_wcsicmp(token, L"/s") == 0 || _wcsicmp(token, L"-s") == 0) {
        opts->recursive = true;
    } else if (_wcsicmp(token, L"/-s") == 0) {
        opts->recursive = false;
    } else if (_wcsicmp(token, L"/t") == 0 || _wcsicmp(token, L"-t") == 0) {
        opts->showSlack = true;
    } else if (_wcsicmp(token, L"/-t") == 0) {
        opts->showSlack = false;
    } else if (_wcsicmp(token, L"/b") == 0 || _wcsicmp(token, L"-b") == 0) {
        opts->bare = true;
    } else if (_wcsicmp(token, L"/-b") == 0) {
        opts->bare = false;
    } else if (_wcsicmp(token, L"/h") == 0 || _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--human") == 0) {
        opts->humanReadable = true;
    } else if (_wcsicmp(token, L"/-h") == 0) {
        opts->humanReadable = false;
    } else if (_wcsicmp(token, L"/p") == 0 || _wcsicmp(token, L"-p") == 0) {
        opts->paginate = true;
    } else if (_wcsicmp(token, L"/-p") == 0) {
        opts->paginate = false;
    } else if (_wcsicmp(token, L"/ix") == 0 || _wcsicmp(token, L"-ix") == 0) {
        opts->sortActive = true;
        opts->sortKey = L'E';
    } else if (_wcsicmp(token, L"/iw") == 0 || _wcsicmp(token, L"-iw") == 0) {
        opts->sortActive = true;
        opts->sortKey = L'W';
    } else if (_wcsicmp(token, L"--json") == 0) {
        opts->outputJson = true;
    } else if (_wcsicmp(token, L"--csv") == 0) {
        opts->outputCsv = true;
    } else if (_wcsnicmp(token, L"/exclude:", 9) == 0 || _wcsnicmp(token, L"/exclude=", 9) == 0) {
        const wchar_t *val = token + 9;
        AppendExcludePattern(opts->excludePattern, _countof(opts->excludePattern), val);
    } else if (_wcsnicmp(token, L"-x:", 3) == 0 || _wcsnicmp(token, L"-x=", 3) == 0) {
        const wchar_t *val = token + 3;
        AppendExcludePattern(opts->excludePattern, _countof(opts->excludePattern), val);
    } else if (_wcsnicmp(token, L"/older:", 7) == 0 || _wcsnicmp(token, L"/older=", 7) == 0) {
        opts->filterOlder = ParseAgeFilter(token + 7, &opts->threshOlder);
    } else if (_wcsnicmp(token, L"/newer:", 7) == 0 || _wcsnicmp(token, L"/newer=", 7) == 0) {
        opts->filterNewer = ParseAgeFilter(token + 7, &opts->threshNewer);
    } else if (_wcsnicmp(token, L"/before:", 8) == 0 || _wcsnicmp(token, L"/before=", 8) == 0) {
        opts->filterOlder = ParseDateFilter(token + 8, &opts->threshOlder, false);
    } else if (_wcsnicmp(token, L"/after:", 7) == 0 || _wcsnicmp(token, L"/after=", 7) == 0) {
        opts->filterNewer = ParseDateFilter(token + 7, &opts->threshNewer, true);
    } else if (_wcsnicmp(token, L"/a", 2) == 0 || _wcsnicmp(token, L"-a", 2) == 0) {
        opts->showHidden = true;
        const wchar_t *p = token + 2;
        if (*p == L':') p++;
        while (*p) {
            bool negate = false;
            if (*p == L'-') { negate = true; p++; if (!*p) break; }
            wchar_t ac = (wchar_t)towupper(*p);
            if (ac == L'D') {
                if (negate) opts->filterFilesOnly = true;
                else opts->filterDirsOnly = true;
            } else if (ac == L'R') {
                if (negate) opts->filterNotReadOnly = true;
                else opts->filterReadOnly = true;
            }
            p++;
        }
    } else if (_wcsnicmp(token, L"/o", 2) == 0 || _wcsnicmp(token, L"-o", 2) == 0) {
        opts->sortActive = true;
        const wchar_t *p = token + 2;
        if (*p == L':') p++;
        while (*p) {
            if (*p == L'-') {
                opts->sortReverse = true;
                p++;
                if (!*p) break;
            }
            wchar_t sk = (wchar_t)towupper(*p);
            if (sk == L'G') {
                opts->sortGroupDirs = true;
            } else if (sk == L'N' || sk == L'S' || sk == L'E' || sk == L'D' || sk == L'W') {
                opts->sortKey = sk;
            }
            p++;
        }
        if (opts->sortKey == 0) opts->sortKey = L'N';
    } else if (targets && targetCount && token[0] != L'-' && token[0] != L'/') {
        if (*targetCount < 16) {
            wcscpy_s(targets[*targetCount], MAX_PATH_LEN, token);
            (*targetCount)++;
        }
    }
}

int Builtin_Xdir(wchar_t *args) {
    XdirOptions opts;
    ZeroMemory(&opts, sizeof(opts));

    /* Apply %DIRCMD% environment presets */
    wchar_t dircmd[1024] = {0};
    if (GetEnvironmentVariableW(L"DIRCMD", dircmd, _countof(dircmd))) {
        wchar_t *cursor = dircmd;
        wchar_t token[MAX_PATH_LEN];
        while (ReadTokenEx(&cursor, token, _countof(token), true)) {
            XdirParseOptionToken(token, &opts, NULL, NULL);
        }
    }

    wchar_t targets[16][MAX_PATH_LEN];
    size_t targetCount = 0;

    if (args) {
        wchar_t *cursor = args;
        wchar_t token[MAX_PATH_LEN];
        while (ReadTokenEx(&cursor, token, _countof(token), true)) {
            if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"--help") == 0 || _wcsicmp(token, L"-help") == 0 || _wcsicmp(token, L"/help") == 0) {
                wprintf(L"CommandCore XDIR - Extended Directory Browser\n\n"
                        L"XDIR [path ...] [/S] [/T] [/B] [/A[[:]attrib]] [/O[[:]sortorder]] [/IX] [/IW]\n"
                        L"     [/H] [/P] [/EXCLUDE:pattern] [/OLDER:N[d|h]] [/NEWER:N[d|h]]\n"
                        L"     [/BEFORE:YYYY-MM-DD] [/AFTER:YYYY-MM-DD] [--json] [--csv]\n\n"
                        L"   /S          Recursive directory scan.\n"
                        L"   /T          Display cluster slack overhead and top space waste telemetry.\n"
                        L"   /B          Bare format.\n"
                        L"   /A          Display hidden/system files or filter by attribute (D,R,H,S).\n"
                        L"   /O          List files in sorted order.\n"
                        L"               sortorder:  N  By name (alphabetic)       S  By size (smallest first)\n"
                        L"                           E  By extension (alphabetic)  D  By date/time (oldest first)\n"
                        L"                           W  By cluster slack / waste   G  Group directories first\n"
                        L"                           -  Prefix to reverse order\n"
                        L"   /IX         CommandCore extension sort shorthand (equivalent to /O:E).\n"
                        L"   /IW         CommandCore cluster slack sort shorthand (equivalent to /O:W).\n"
                        L"   /H          Human-readable size format (B, KB, MB, GB, TB).\n"
                        L"   /P          Pauses after each screenful of information.\n"
                        L"   /EXCLUDE:p  Exclude files matching wildcard pattern (or -x pattern).\n"
                        L"   /OLDER:N    Include files older than N days (default) or hours (e.g. 5d, 12h).\n"
                        L"   /NEWER:N    Include files newer than N days (default) or hours (e.g. 5d, 12h).\n"
                        L"   /BEFORE:dt  Include files modified before YYYY-MM-DD.\n"
                        L"   /AFTER:dt   Include files modified after YYYY-MM-DD.\n"
                        L"   --json      Export directory entries in structured JSON format.\n"
                        L"   --csv       Export directory entries in comma-separated values (CSV) format.\n");
                return 0;
            } else if (_wcsicmp(token, L"-x") == 0) {
                wchar_t nextTok[MAX_PATH_LEN];
                if (ReadTokenEx(&cursor, nextTok, _countof(nextTok), true)) {
                    AppendExcludePattern(opts.excludePattern, _countof(opts.excludePattern), nextTok);
                }
            } else {
                XdirParseOptionToken(token, &opts, targets, &targetCount);
            }
        }
    }

    if (targetCount == 0) {
        wcscpy_s(targets[0], MAX_PATH_LEN, L".");
        targetCount = 1;
    }

    DirPager pager;
    pager.enabled = opts.paginate && (_isatty(_fileno(stdout)) != 0);
    pager.screenHeight = GetConsoleHeight();
    pager.linesPrinted = 0;

    size_t jsonEmittedCount = 0;
    opts.jsonCount = &jsonEmittedCount;
    if (opts.outputJson) {
        wprintf(L"[\n");
    } else if (opts.outputCsv) {
        wprintf(L"Name,Path,Type,Size,AllocatedSize,Modified,Attributes,Target\n");
    }

    for (size_t t = 0; t < targetCount; t++) {
        wchar_t fullPath[MAX_PATH_LEN] = {0};
        if (!GetFullPathNameW(targets[t], _countof(fullPath), fullPath, NULL)) {
            wcscpy_s(fullPath, _countof(fullPath), targets[t]);
        }

        wchar_t dir[MAX_PATH_LEN] = {0};
        wchar_t filePat[MAX_PATH_LEN] = L"*";
        DWORD attr = GetFileAttributesW(fullPath);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            wcscpy_s(dir, _countof(dir), fullPath);
        } else {
            const wchar_t *lastSep = wcsrchr(fullPath, L'\\');
            if (lastSep) {
                size_t dLen = (size_t)(lastSep - fullPath);
                wcsncpy_s(dir, _countof(dir), fullPath, dLen);
                dir[dLen] = L'\0';
                wcscpy_s(filePat, _countof(filePat), lastSep + 1);
            } else {
                wcscpy_s(dir, _countof(dir), L".");
                wcscpy_s(filePat, _countof(filePat), fullPath);
            }
        }

        wchar_t volPath[MAX_PATH_LEN] = {0};
        if (!GetVolumePathNameW(dir, volPath, _countof(volPath))) {
            if (dir[0] && dir[1] == L':') {
                swprintf_s(volPath, _countof(volPath), L"%c:\\", dir[0]);
            } else {
                wcscpy_s(volPath, _countof(volPath), L"C:\\");
            }
        }
        DWORD spc = 8, bps = 512, fc = 0, tc = 0;
        GetDiskFreeSpaceW(volPath, &spc, &bps, &fc, &tc);
        DWORD clusterSize = spc * bps;
        if (clusterSize == 0) clusterSize = 4096;

        if (!opts.bare && !opts.outputJson && !opts.outputCsv) {
            wprintf(L"CommandCore Extended Directory: %s\n", dir);
            DirPagerLine(&pager);
            wprintf(L"----------------------------------------------------------------------------------------\n");
            DirPagerLine(&pager);
            wprintf(L"%-30s  %-8s  %12s  %12s  %s\n",
                    L"File / Directory", L"Attrib", L"File Size", L"Allocated", L"Last Modified");
            DirPagerLine(&pager);
            wprintf(L"------------------------------  --------  ------------  ------------  -------------------\n");
            DirPagerLine(&pager);
        }

        size_t fileCount = 0, dirCount = 0;
        uint64_t totalFileSize = 0, totalAllocSize = 0;
        XdirExtSlack exts[64];
        ZeroMemory(exts, sizeof(exts));
        size_t extCount = 0;

        bool ok = XdirScanDir(dir, filePat, &opts, clusterSize,
                              &fileCount, &dirCount, &totalFileSize, &totalAllocSize,
                              exts, &extCount, &pager, 0);
        if (!ok) return 0;

        if (!opts.bare && !opts.outputJson && !opts.outputCsv) {
            wprintf(L"----------------------------------------------------------------------------------------\n");
            DirPagerLine(&pager);
            wchar_t totSz[32], totAlloc[32];
            if (opts.humanReadable) {
                FormatHumanSize(totalFileSize, totSz, _countof(totSz));
                FormatHumanSize(totalAllocSize, totAlloc, _countof(totAlloc));
            } else {
                FormatNumberWithCommas(totalFileSize, totSz, _countof(totSz));
                FormatNumberWithCommas(totalAllocSize, totAlloc, _countof(totAlloc));
            }
            wprintf(L"  %zu File(s) %12s bytes (Allocated: %12s bytes)\n", fileCount, totSz, totAlloc);
            DirPagerLine(&pager);
            wprintf(L"  %zu Dir(s)\n", dirCount);
            DirPagerLine(&pager);

            if (opts.showSlack && totalAllocSize > totalFileSize) {
                uint64_t slack = totalAllocSize - totalFileSize;
                wchar_t slackStr[32];
                if (opts.humanReadable) {
                    FormatHumanSize(slack, slackStr, _countof(slackStr));
                } else {
                    FormatNumberWithCommas(slack, slackStr, _countof(slackStr));
                }
                wprintf(L"  Cluster Slack Overhead: %s bytes (%.1f%% wasted)\n",
                        slackStr, (double)slack * 100.0 / (double)totalAllocSize);
                DirPagerLine(&pager);

                /* Top Slack Consumers Breakdown */
                if (extCount > 0) {
                    for (size_t i = 0; i < extCount; i++) {
                        for (size_t j = i + 1; j < extCount; j++) {
                            if (exts[j].slackBytes > exts[i].slackBytes) {
                                XdirExtSlack tmp = exts[i];
                                exts[i] = exts[j];
                                exts[j] = tmp;
                            }
                        }
                    }
                    wprintf(L"\n  Top Slack Space Consumers:\n");
                    DirPagerLine(&pager);
                    size_t showMax = (extCount < 5) ? extCount : 5;
                    for (size_t i = 0; i < showMax; i++) {
                        wchar_t extSlackBuf[32];
                        if (opts.humanReadable) {
                            FormatHumanSize(exts[i].slackBytes, extSlackBuf, _countof(extSlackBuf));
                        } else {
                            FormatNumberWithCommas(exts[i].slackBytes, extSlackBuf, _countof(extSlackBuf));
                        }
                        wprintf(L"    %-10s  %4zu file(s)  %12s slack wasted\n",
                                exts[i].ext, exts[i].fileCount, extSlackBuf);
                        DirPagerLine(&pager);
                    }
                }
            }
        }
    }

    if (opts.outputJson) {
        wprintf(L"\n]\n");
    }
    return 0;
}

/* ========================================================================= */
/* XDEL - CommandCore Extended File and Directory Deletion Utility           */
/* ========================================================================= */

typedef struct {
    bool recursive;       /* /S */
    bool prompt;          /* /P */
    bool forceReadOnly;   /* /R */
    bool removeEmptyDirs; /* /D */
    bool secureWipe;      /* /O */
    int wipePasses;       /* 1, 3/dod, or N passes */
    bool noPrompt;        /* /N or /Y */
    bool dryRun;          /* /DRYRUN, /WHATIF, /T */
    bool confirm;         /* /CONFIRM, /C */
    bool recycle;         /* /RECYCLE, --trash */
    bool cancelled;       /* User selected Cancel/Quit */
    bool autoAll;
    wchar_t excludePattern[MAX_PATH_LEN];
    bool filterOlder;
    FILETIME threshOlder;
    bool filterNewer;
    FILETIME threshNewer;
    size_t filesDeleted;
    size_t dirsRemoved;
    size_t errors;
} XdelOptions;

static bool XdelSecureWipeFile(const wchar_t *filePath, int passes) {
    if (passes <= 0) passes = 1;
    if (passes > 35) passes = 35;
    HANDLE hFile = CreateFileW(filePath, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER sz;
    if (GetFileSizeEx(hFile, &sz) && sz.QuadPart > 0) {
        char buf[65536];
        for (int p = 1; p <= passes && !g_Interrupted; p++) {
            LARGE_INTEGER pos;
            pos.QuadPart = 0;
            SetFilePointerEx(hFile, pos, NULL, FILE_BEGIN);

            int fillType = 0; /* 0=zeros, 1=ones, 2=random */
            if (passes == 1) {
                fillType = 0;
            } else if (p == 1) {
                fillType = 0;
            } else if (p == 2) {
                fillType = 1;
            } else {
                fillType = 2;
            }

            if (fillType == 0) {
                memset(buf, 0x00, sizeof(buf));
            } else if (fillType == 1) {
                memset(buf, 0xFF, sizeof(buf));
            }

            uint64_t remaining = (uint64_t)sz.QuadPart;
            bool wipeOk = true;
            while (remaining > 0 && !g_Interrupted) {
                DWORD toWrite = (remaining > sizeof(buf)) ? (DWORD)sizeof(buf) : (DWORD)remaining;
                if (fillType == 2) {
                    for (DWORD i = 0; i < toWrite; i += 4) {
                        int r = rand();
                        memcpy(&buf[i], &r, (toWrite - i >= 4) ? 4 : (toWrite - i));
                    }
                }
                DWORD written = 0;
                if (!WriteFile(hFile, buf, toWrite, &written, NULL) || written == 0) {
                    wipeOk = false;
                    break;
                }
                remaining -= written;
            }
            FlushFileBuffers(hFile);
            if (!wipeOk) {
                CloseHandle(hFile);
                return false;
            }
        }
    }
    CloseHandle(hFile);
    return !g_Interrupted;
}

static bool XdelIsDirectoryEmpty(const wchar_t *dirPath) {
    wchar_t search[MAX_PATH_LEN];
    swprintf_s(search, _countof(search), L"%s\\*", dirPath);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(search, &fd);
    if (h == INVALID_HANDLE_VALUE) return true;
    bool empty = true;
    do {
        if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
            empty = false;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return empty;
}

static void XdelProcessDirectory(const wchar_t *dir, const wchar_t *filePat, XdelOptions *opts, int depth) {
    if (depth > 64 || g_Interrupted || opts->cancelled) return;
    size_t dirLen = wcslen(dir);
    bool hasSlash = (dirLen > 0 && (dir[dirLen - 1] == L'\\' || dir[dirLen - 1] == L'/'));
    wchar_t search[MAX_PATH_LEN];
    if (hasSlash) {
        swprintf_s(search, _countof(search), L"%s*", dir);
    } else {
        swprintf_s(search, _countof(search), L"%s\\*", dir);
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(search, &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (g_Interrupted || opts->cancelled) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        wchar_t itemPath[MAX_PATH_LEN];
        if (hasSlash) {
            swprintf_s(itemPath, _countof(itemPath), L"%s%s", dir, fd.cFileName);
        } else {
            swprintf_s(itemPath, _countof(itemPath), L"%s\\%s", dir, fd.cFileName);
        }

        if (isDir) {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                /* Reparse point / junction guard: do NOT recurse into junctions or symlinks */
                if (opts->removeEmptyDirs) {
                    if (opts->dryRun) {
                        wprintf(L"  [DRY-RUN] Would remove reparse point directory: %s\n", itemPath);
                        opts->dirsRemoved++;
                    } else if (RemoveDirectoryW(itemPath)) {
                        opts->dirsRemoved++;
                    }
                }
                continue;
            }
            if (opts->recursive) {
                XdelProcessDirectory(itemPath, filePat, opts, depth + 1);
                if (opts->cancelled || g_Interrupted) break;
                if (opts->removeEmptyDirs) {
                    if (opts->dryRun) {
                        wprintf(L"  [DRY-RUN] Would remove directory (if empty): %s\n", itemPath);
                        opts->dirsRemoved++;
                    } else if (XdelIsDirectoryEmpty(itemPath) && RemoveDirectoryW(itemPath)) {
                        opts->dirsRemoved++;
                    }
                }
            }
            continue;
        }

        if (!MatchWildcard(filePat, fd.cFileName)) continue;

        if (MatchesExcludePattern(fd.cFileName, opts->excludePattern)) {
            continue;
        }

        if (!MatchesAgeFilter(&fd.ftLastWriteTime, opts->filterOlder, &opts->threshOlder,
                              opts->filterNewer, &opts->threshNewer)) {
            continue;
        }

        bool isRO = (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
        if (isRO && !opts->forceReadOnly) {
            fwprintf(stderr, L"xdel: Access denied (read-only): %s\n", itemPath);
            opts->errors++;
            continue;
        }

        if (opts->prompt && !opts->noPrompt && !opts->autoAll && !opts->dryRun) {
            wprintf(L"Delete '%s'? [Y]es, [N]o, [A]ll, [C]ancel: ", itemPath);
            fflush(stdout);
            wchar_t ch = XdelReadChoice();
            if (ch == L'c' || ch == L'C' || ch == L'q' || ch == L'Q' || ch == 3 || ch == 27) {
                opts->cancelled = true;
                FindClose(h);
                return;
            }
            if (ch == L'a' || ch == L'A') {
                opts->autoAll = true;
            } else if (ch != L'y' && ch != L'Y') {
                continue;
            }
        }

        if (opts->dryRun) {
            if (opts->secureWipe) {
                wprintf(L"  [DRY-RUN] Would wipe (%d-pass) & delete: %s\n", opts->wipePasses, itemPath);
            } else if (opts->recycle) {
                wprintf(L"  [DRY-RUN] Would recycle: %s\n", itemPath);
            } else {
                wprintf(L"  [DRY-RUN] Would delete: %s\n", itemPath);
            }
            opts->filesDeleted++;
            continue;
        }

        if (isRO) {
            SetFileAttributesW(itemPath, FILE_ATTRIBUTE_NORMAL);
        }

        if (opts->secureWipe) {
            XdelSecureWipeFile(itemPath, opts->wipePasses);
        }

        if (opts->recycle && !opts->secureWipe) {
            if (CmdcRecycleFileOrDir(itemPath)) {
                CmdcWriteAuditLog(L"xdel", L"RECYCLE", itemPath);
                opts->filesDeleted++;
            } else {
                wprintf(L"xdel: Failed to recycle %s (error %lu)\n", itemPath, GetLastError());
                opts->errors++;
            }
        } else if (DeleteFileW(itemPath)) {
            CmdcWriteAuditLog(L"xdel", opts->secureWipe ? L"WIPE_DELETE" : L"DELETE", itemPath);
            opts->filesDeleted++;
        } else {
            fwprintf(stderr, L"xdel: Failed to delete %s (error %lu)\n", itemPath, GetLastError());
            opts->errors++;
        }
    } while (FindNextFileW(h, &fd) && !g_Interrupted && !opts->cancelled);
    FindClose(h);

    if (opts->removeEmptyDirs && depth > 0 && !g_Interrupted && !opts->cancelled && !opts->dryRun && XdelIsDirectoryEmpty(dir)) {
        if (RemoveDirectoryW(dir)) {
            opts->dirsRemoved++;
        }
    }
}

int Builtin_Xdel(wchar_t *args) {
    XdelOptions opts;
    ZeroMemory(&opts, sizeof(opts));

    wchar_t targets[16][MAX_PATH_LEN];
    size_t targetCount = 0;

    if (args) {
        wchar_t *cursor = args;
        wchar_t token[MAX_PATH_LEN];
        while (ReadTokenEx(&cursor, token, _countof(token), true)) {
            if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"--help") == 0 || _wcsicmp(token, L"-help") == 0 || _wcsicmp(token, L"/help") == 0) {
                wprintf(L"CommandCore XDEL - Extended File and Directory Deletion\n\n"
                        L"XDEL [/S] [/P] [/R] [/D] [/O[[:]passes]] [/N | /Y] [/CONFIRM] [/DRYRUN]\n"
                        L"     [/EXCLUDE:pattern] [/OLDER:N[d|h]] [/NEWER:N[d|h]]\n"
                        L"     [/BEFORE:YYYY-MM-DD] [/AFTER:YYYY-MM-DD] [@filelist] [filespec ...]\n\n"
                        L"   /S          Recursive deletion; process matching files in subdirectories.\n"
                        L"   /P          Prompt for confirmation ([Y]es/[N]o/[A]ll/[C]ancel) per file.\n"
                        L"   /CONFIRM    Prompt for global confirmation/cancellation before execution (/C).\n"
                        L"   /DRYRUN     Preview files and directories that would be deleted (/WHATIF, /T).\n"
                        L"   /R          Force deletion of read-only files.\n"
                        L"   /D          Remove empty subdirectories after file deletion.\n"
                        L"   /O[:passes] Overwrite file contents before deleting (secure wipe/shred).\n"
                        L"               /O or /O:1 (1-pass zeros), /O:3 or /O:dod (3-pass DoD 5220.22-M).\n"
                        L"   /N, /Y      Delete without confirmation warnings (suppress prompt).\n"
                        L"   /EXCLUDE:p  Exclude files matching wildcard pattern (or -x pattern).\n"
                        L"   /OLDER:N    Delete files older than N days (default) or hours (e.g. 5d, 12h).\n"
                        L"   /NEWER:N    Delete files newer than N days (default) or hours (e.g. 5d, 12h).\n"
                        L"   /BEFORE:dt  Delete files modified before YYYY-MM-DD.\n"
                        L"   /AFTER:dt   Delete files modified after YYYY-MM-DD.\n"
                        L"   @filelist   Process targets listed in a text file (one path per line).\n");
                return 0;
            } else if (_wcsicmp(token, L"/s") == 0 || _wcsicmp(token, L"-s") == 0) {
                opts.recursive = true;
            } else if (_wcsicmp(token, L"/p") == 0 || _wcsicmp(token, L"-p") == 0) {
                opts.prompt = true;
            } else if (_wcsicmp(token, L"/confirm") == 0 || _wcsicmp(token, L"--confirm") == 0 ||
                       _wcsicmp(token, L"-confirm") == 0 || _wcsicmp(token, L"/c") == 0 || _wcsicmp(token, L"-c") == 0) {
                opts.confirm = true;
            } else if (_wcsicmp(token, L"/dryrun") == 0 || _wcsicmp(token, L"--dry-run") == 0 ||
                       _wcsicmp(token, L"-dryrun") == 0 || _wcsicmp(token, L"/whatif") == 0 ||
                       _wcsicmp(token, L"--what-if") == 0 || _wcsicmp(token, L"-whatif") == 0 ||
                       _wcsicmp(token, L"/t") == 0 || _wcsicmp(token, L"-t") == 0) {
                opts.dryRun = true;
            } else if (_wcsicmp(token, L"/recycle") == 0 || _wcsicmp(token, L"--recycle") == 0 ||
                       _wcsicmp(token, L"/trash") == 0 || _wcsicmp(token, L"--trash") == 0) {
                opts.recycle = true;
            } else if (_wcsicmp(token, L"/r") == 0 || _wcsicmp(token, L"-r") == 0) {
                opts.forceReadOnly = true;
            } else if (_wcsicmp(token, L"/d") == 0 || _wcsicmp(token, L"-d") == 0) {
                opts.removeEmptyDirs = true;
            } else if (_wcsnicmp(token, L"/o", 2) == 0 || _wcsnicmp(token, L"-o", 2) == 0) {
                opts.secureWipe = true;
                const wchar_t *sub = token + 2;
                if (*sub == L':' || *sub == L'=') sub++;
                if (*sub == L'\0') {
                    opts.wipePasses = 1;
                } else if (_wcsicmp(sub, L"dod") == 0) {
                    opts.wipePasses = 3;
                } else {
                    int p = _wtoi(sub);
                    opts.wipePasses = (p > 0) ? p : 1;
                }
            } else if (_wcsicmp(token, L"/n") == 0 || _wcsicmp(token, L"-n") == 0 ||
                       _wcsicmp(token, L"/y") == 0 || _wcsicmp(token, L"-y") == 0) {
                opts.noPrompt = true;
            } else if (_wcsnicmp(token, L"/exclude:", 9) == 0 || _wcsnicmp(token, L"/exclude=", 9) == 0) {
                const wchar_t *val = token + 9;
                AppendExcludePattern(opts.excludePattern, _countof(opts.excludePattern), val);
            } else if (_wcsnicmp(token, L"-x:", 3) == 0 || _wcsnicmp(token, L"-x=", 3) == 0) {
                const wchar_t *val = token + 3;
                AppendExcludePattern(opts.excludePattern, _countof(opts.excludePattern), val);
            } else if (_wcsicmp(token, L"-x") == 0) {
                wchar_t nextTok[MAX_PATH_LEN];
                if (ReadTokenEx(&cursor, nextTok, _countof(nextTok), true)) {
                    AppendExcludePattern(opts.excludePattern, _countof(opts.excludePattern), nextTok);
                }
            } else if (_wcsnicmp(token, L"/older:", 7) == 0 || _wcsnicmp(token, L"/older=", 7) == 0) {
                opts.filterOlder = ParseAgeFilter(token + 7, &opts.threshOlder);
            } else if (_wcsnicmp(token, L"/newer:", 7) == 0 || _wcsnicmp(token, L"/newer=", 7) == 0) {
                opts.filterNewer = ParseAgeFilter(token + 7, &opts.threshNewer);
            } else if (_wcsnicmp(token, L"/before:", 8) == 0 || _wcsnicmp(token, L"/before=", 8) == 0) {
                opts.filterOlder = ParseDateFilter(token + 8, &opts.threshOlder, false);
            } else if (_wcsnicmp(token, L"/after:", 7) == 0 || _wcsnicmp(token, L"/after=", 7) == 0) {
                opts.filterNewer = ParseDateFilter(token + 7, &opts.threshNewer, true);
            } else if (token[0] == L'@') {
                const wchar_t *listPath = token + 1;
                FILE *fp = NULL;
                if (_wfopen_s(&fp, listPath, L"r") == 0 && fp) {
                    wchar_t lineBuf[MAX_PATH_LEN];
                    while (fgetws(lineBuf, _countof(lineBuf), fp)) {
                        wchar_t *nl = wcschr(lineBuf, L'\r');
                        if (!nl) nl = wcschr(lineBuf, L'\n');
                        if (nl) *nl = L'\0';
                        if (lineBuf[0] != L'\0' && targetCount < 16) {
                            wcscpy_s(targets[targetCount++], MAX_PATH_LEN, lineBuf);
                        }
                    }
                    fclose(fp);
                } else {
                    fwprintf(stderr, L"xdel: Cannot open file list '%s'\n", listPath);
                    return 1;
                }
            } else if (token[0] != L'-' && token[0] != L'/') {
                if (targetCount < 16) {
                    wcscpy_s(targets[targetCount++], MAX_PATH_LEN, token);
                }
            }
        }
    }

    if (targetCount == 0) {
        fwprintf(stderr, L"xdel: Missing file specification. Type 'xdel /?' for help.\n");
        return 1;
    }

    for (size_t t = 0; t < targetCount && !opts.cancelled && !g_Interrupted; t++) {
        wchar_t fullPath[MAX_PATH_LEN] = {0};
        DWORD gfp = GetFullPathNameW(targets[t], _countof(fullPath), fullPath, NULL);
        if (gfp == 0 || gfp >= _countof(fullPath)) {
            wcsncpy_s(fullPath, _countof(fullPath), targets[t], _TRUNCATE);
        }

        wchar_t dir[MAX_PATH_LEN] = {0};
        wchar_t filePat[MAX_PATH_LEN] = L"*";
        DWORD attr = GetFileAttributesW(fullPath);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            if (attr & FILE_ATTRIBUTE_REPARSE_POINT) {
                /* Junction / Symlink directory guard: safely remove reparse point if /D */
                if (opts.removeEmptyDirs) {
                    if (opts.dryRun) {
                        wprintf(L"  [DRY-RUN] Would remove reparse point directory: %s\n", fullPath);
                        opts.dirsRemoved++;
                    } else if (RemoveDirectoryW(fullPath)) {
                        opts.dirsRemoved++;
                    }
                }
                continue;
            }
            wcscpy_s(dir, _countof(dir), fullPath);
            wcscpy_s(filePat, _countof(filePat), L"*");
        } else {
            const wchar_t *lastSep = wcsrchr(fullPath, L'\\');
            if (lastSep) {
                size_t dLen = (size_t)(lastSep - fullPath);
                if (dLen == 2 && fullPath[1] == L':') {
                    wcsncpy_s(dir, _countof(dir), fullPath, 3);
                    dir[3] = L'\0';
                } else {
                    wcsncpy_s(dir, _countof(dir), fullPath, dLen);
                    dir[dLen] = L'\0';
                }
                wcscpy_s(filePat, _countof(filePat), lastSep + 1);
            } else {
                wcscpy_s(dir, _countof(dir), L".");
                wcscpy_s(filePat, _countof(filePat), fullPath);
            }
        }

        if (XdelIsProtectedSystemPath(dir, filePat, opts.recursive)) {
            wprintf(L"xdel: Security guard blocked mass deletion on protected path '%s'.\n", dir);
            opts.errors++;
            continue;
        }

        bool isMassWildcard = (wcscmp(filePat, L"*") == 0 || wcscmp(filePat, L"*.*") == 0);
        bool needGlobalConfirm = !opts.dryRun && !opts.noPrompt && !opts.autoAll &&
                                 (opts.confirm || (!opts.prompt && isMassWildcard && _isatty(_fileno(stdin))));
        if (needGlobalConfirm) {
            wprintf(L"xdel: Confirm deletion of '%s\\%s'%s%s? [Y]es, [N]o, [C]ancel: ",
                    dir, filePat,
                    opts.recursive ? L" (recursive)" : L"",
                    opts.secureWipe ? L" (secure wipe)" : L"");
            fflush(stdout);
            wchar_t ch = XdelReadChoice();
            if (ch == L'c' || ch == L'C' || ch == L'q' || ch == L'Q' || ch == 3 || ch == 27) {
                opts.cancelled = true;
                break;
            }
            if (ch != L'y' && ch != L'Y') {
                wprintf(L"xdel: Skipped '%s\\%s'.\n", dir, filePat);
                continue;
            }
        }

        XdelProcessDirectory(dir, filePat, &opts, 0);

        if (opts.removeEmptyDirs && !opts.cancelled && !g_Interrupted) {
            if (opts.dryRun) {
                wprintf(L"  [DRY-RUN] Would remove directory (if empty): %s\n", dir);
                opts.dirsRemoved++;
            } else if (XdelIsDirectoryEmpty(dir) && RemoveDirectoryW(dir)) {
                opts.dirsRemoved++;
            }
        }
    }

    if (opts.cancelled) {
        wprintf(L"xdel: Operation cancelled (%zu file(s) deleted).\n", opts.filesDeleted);
        return 1;
    }

    if (opts.dryRun) {
        wprintf(L"xdel [DRY-RUN]: %zu file(s) would be deleted", opts.filesDeleted);
        if (opts.removeEmptyDirs) {
            wprintf(L", %zu directory(ies) would be removed", opts.dirsRemoved);
        }
        wprintf(L" (0 modified).\n");
        return 0;
    }

    wprintf(L"xdel: %zu file(s) deleted", opts.filesDeleted);
    if (opts.removeEmptyDirs) {
        wprintf(L", %zu directory(ies) removed", opts.dirsRemoved);
    }
    wprintf(L".\n");

    if (opts.errors > 0 && opts.filesDeleted == 0) {
        return 2;
    }
    return 0;
}


/* ========================================================================= */
/* FILESYNC - Advanced Network & Local File/Directory Synchronization Engine */
/* ========================================================================= */

typedef struct {
    bool recursive;
    bool updateOnly;
    bool verifyChecksum;
    bool deleteExtra;
    bool dryRun;
    bool preserveAttr;
    bool backup;
    bool verbose;
    bool quiet;
    wchar_t excludePat[MAX_PATH_LEN];

    size_t scannedCount;
    size_t transferredCount;
    size_t skippedCount;
    size_t deletedCount;
    size_t verifiedCount;
    uint64_t totalBytes;
    int errorCount;
    TransferProgressContext prog;
} FileSyncOptions;

static void FilesyncPrescanDir(const wchar_t *srcDir, const wchar_t *dstDir, FileSyncOptions *opt, int depth) {
    if (g_Interrupted || depth > 64) return;
    size_t sDirLen = wcslen(srcDir);
    bool sHasSlash = (sDirLen > 0 && (srcDir[sDirLen - 1] == L'\\' || srcDir[sDirLen - 1] == L'/'));
    size_t dDirLen = wcslen(dstDir);
    bool dHasSlash = (dDirLen > 0 && (dstDir[dDirLen - 1] == L'\\' || dstDir[dDirLen - 1] == L'/'));

    wchar_t pattern[MAX_PATH_LEN];
    if (sHasSlash) swprintf_s(pattern, _countof(pattern), L"%s*", srcDir);
    else swprintf_s(pattern, _countof(pattern), L"%s\\*", srcDir);

    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    wchar_t *srcPath = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
    wchar_t *dstPath = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
    if (!srcPath || !dstPath) {
        free(srcPath);
        free(dstPath);
        FindClose(hFind);
        return;
    }

    do {
        if (g_Interrupted) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        if (sHasSlash) swprintf_s(srcPath, MAX_PATH_LEN, L"%s%s", srcDir, fd.cFileName);
        else swprintf_s(srcPath, MAX_PATH_LEN, L"%s\\%s", srcDir, fd.cFileName);

        if (dHasSlash) swprintf_s(dstPath, MAX_PATH_LEN, L"%s%s", dstDir, fd.cFileName);
        else swprintf_s(dstPath, MAX_PATH_LEN, L"%s\\%s", dstDir, fd.cFileName);

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (opt->recursive) {
                FilesyncPrescanDir(srcPath, dstPath, opt, depth + 1);
            }
        } else {
            if (opt->excludePat[0] && MatchWildcard(opt->excludePat, fd.cFileName)) continue;
            ULARGE_INTEGER srcSz;
            srcSz.HighPart = fd.nFileSizeHigh;
            srcSz.LowPart = fd.nFileSizeLow;

            if (opt->updateOnly) {
                WIN32_FILE_ATTRIBUTE_DATA dstData;
                if (GetFileAttributesExW(dstPath, GetFileExInfoStandard, &dstData)) {
                    ULARGE_INTEGER dstSz;
                    dstSz.HighPart = dstData.nFileSizeHigh;
                    dstSz.LowPart = dstData.nFileSizeLow;
                    if (srcSz.QuadPart == dstSz.QuadPart &&
                        CompareFileTime(&fd.ftLastWriteTime, &dstData.ftLastWriteTime) <= 0) {
                        continue;
                    }
                }
            }
            opt->prog.totalFiles++;
            opt->prog.grandTotalBytes += srcSz.QuadPart;
        }
    } while (FindNextFileW(hFind, &fd));

    FindClose(hFind);
    free(srcPath);
    free(dstPath);
}

static bool FilesyncVerifyFiles(const wchar_t *srcFile, const wchar_t *dstFile) {
    HANDLE h1 = CreateFileW(srcFile, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h1 == INVALID_HANDLE_VALUE) return false;
    HANDLE h2 = CreateFileW(dstFile, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h2 == INVALID_HANDLE_VALUE) { CloseHandle(h1); return false; }

    LARGE_INTEGER sz1, sz2;
    if (!GetFileSizeEx(h1, &sz1) || !GetFileSizeEx(h2, &sz2) || sz1.QuadPart != sz2.QuadPart) {
        CloseHandle(h1);
        CloseHandle(h2);
        return false;
    }

    uint8_t *b1 = (uint8_t *)malloc(32768);
    uint8_t *b2 = (uint8_t *)malloc(32768);
    if (!b1 || !b2) {
        free(b1);
        free(b2);
        CloseHandle(h1);
        CloseHandle(h2);
        return false;
    }

    bool match = true;
    while (1) {
        if (g_Interrupted) { match = false; break; }
        DWORD r1 = 0, r2 = 0;
        BOOL ok1 = ReadFile(h1, b1, 32768, &r1, NULL);
        BOOL ok2 = ReadFile(h2, b2, 32768, &r2, NULL);
        if (!ok1 || !ok2 || r1 != r2) {
            match = false;
            break;
        }
        if (r1 == 0) break;
        if (memcmp(b1, b2, r1) != 0) {
            match = false;
            break;
        }
    }
    free(b1);
    free(b2);
    CloseHandle(h1);
    CloseHandle(h2);
    return match;
}

static bool FilesyncSingleFile(const wchar_t *srcFile, const wchar_t *dstFile, FileSyncOptions *opt) {
    if (g_Interrupted) return false;
    const wchar_t *fileName = wcsrchr(srcFile, L'\\');
    if (!fileName) fileName = wcsrchr(srcFile, L'/');
    fileName = fileName ? fileName + 1 : srcFile;

    if (opt->excludePat[0] && MatchWildcard(opt->excludePat, fileName)) {
        return true;
    }

    WIN32_FILE_ATTRIBUTE_DATA srcData;
    if (!GetFileAttributesExW(srcFile, GetFileExInfoStandard, &srcData)) {
        opt->errorCount++;
        if (!opt->quiet) fwprintf(stderr, L"filesync: cannot read source: %s\n", srcFile);
        return false;
    }

    opt->scannedCount++;
    LARGE_INTEGER srcSize;
    srcSize.HighPart = (LONG)srcData.nFileSizeHigh;
    srcSize.LowPart = srcData.nFileSizeLow;

    WIN32_FILE_ATTRIBUTE_DATA dstData;
    bool dstExists = GetFileAttributesExW(dstFile, GetFileExInfoStandard, &dstData);
    if (dstExists && opt->updateOnly) {
        LARGE_INTEGER dstSize;
        dstSize.HighPart = (LONG)dstData.nFileSizeHigh;
        dstSize.LowPart = dstData.nFileSizeLow;
        if (srcSize.QuadPart == dstSize.QuadPart &&
            CompareFileTime(&srcData.ftLastWriteTime, &dstData.ftLastWriteTime) <= 0) {
            opt->skippedCount++;
            if (opt->verbose && !opt->quiet) {
                wprintf(L"  [UP-TO-DATE] %s\n", srcFile);
            }
            return true;
        }
    }

    if (opt->dryRun) {
        opt->transferredCount++;
        opt->totalBytes += srcSize.QuadPart;
        if (!opt->quiet) {
            wprintf(L"  [DRY-RUN] Sync: %s -> %s\n", srcFile, dstFile);
        }
        return true;
    }

    if (dstExists && opt->backup) {
        wchar_t bakPath[MAX_PATH_LEN];
        swprintf_s(bakPath, _countof(bakPath), L"%s.bak", dstFile);
        DWORD bakAttr = GetFileAttributesW(bakPath);
        if (bakAttr != INVALID_FILE_ATTRIBUTES && (bakAttr & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN))) {
            SetFileAttributesW(bakPath, FILE_ATTRIBUTE_NORMAL);
        }
        CopyFileW(dstFile, bakPath, FALSE);
    }

    EnsureParentDirectories(dstFile);

    HANDLE hSrc = CreateFileW(srcFile, GENERIC_READ, FILE_SHARE_READ, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (hSrc == INVALID_HANDLE_VALUE) {
        opt->errorCount++;
        if (!opt->quiet) fwprintf(stderr, L"filesync: open failed: %s\n", srcFile);
        return false;
    }

    DWORD dstAttrs = dstExists ? dstData.dwFileAttributes : FILE_ATTRIBUTE_NORMAL;
    if (dstExists && (dstAttrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) {
        SetFileAttributesW(dstFile, FILE_ATTRIBUTE_NORMAL);
    }

    HANDLE hDst = CreateFileW(dstFile, GENERIC_WRITE, 0, NULL,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (hDst == INVALID_HANDLE_VALUE) {
        CloseHandle(hSrc);
        opt->errorCount++;
        if (!opt->quiet) fwprintf(stderr, L"filesync: destination write failed: %s\n", dstFile);
        return false;
    }

    uint8_t *buffer = (uint8_t *)malloc(65536);
    if (!buffer) {
        CloseHandle(hSrc);
        CloseHandle(hDst);
        opt->errorCount++;
        return false;
    }

    opt->prog.fileIndex++;
    opt->prog.fileName = fileName;
    opt->prog.currentFileBytes = (uint64_t)srcSize.QuadPart;
    if (opt->prog.showProgress && opt->prog.isTty) {
        if (opt->prog.renderedLine) { wprintf(L"\r%-76s\r", L""); opt->prog.renderedLine = false; }
        wprintf(L"  Syncing: %s [File %zu/%zu]\n", fileName, opt->prog.fileIndex,
                opt->prog.totalFiles > 0 ? opt->prog.totalFiles : opt->prog.fileIndex);
    }

    DWORD bytesRead = 0, bytesWritten = 0;
    uint64_t fileBytesDone = 0;
    bool writeOk = true;
    while (!g_Interrupted && ReadFile(hSrc, buffer, 65536, &bytesRead, NULL) && bytesRead > 0) {
        if (!WriteFile(hDst, buffer, bytesRead, &bytesWritten, NULL) || bytesWritten != bytesRead) {
            writeOk = false;
            break;
        }
        fileBytesDone += bytesWritten;
        RenderTransferProgress(&opt->prog, fileBytesDone, (uint64_t)srcSize.QuadPart, false);
    }
    free(buffer);
    CloseHandle(hSrc);
    CloseHandle(hDst);

    if (g_Interrupted || !writeOk) {
        opt->errorCount++;
        if (!opt->quiet && !g_Interrupted) fwprintf(stderr, L"filesync: write error during sync: %s\n", dstFile);
        return false;
    }

    if (opt->preserveAttr) {
        HANDLE hDstTime = CreateFileW(dstFile, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      NULL, OPEN_EXISTING, 0, NULL);
        if (hDstTime != INVALID_HANDLE_VALUE) {
            SetFileTime(hDstTime, &srcData.ftCreationTime, &srcData.ftLastAccessTime, &srcData.ftLastWriteTime);
            CloseHandle(hDstTime);
        }
        SetFileAttributesW(dstFile, srcData.dwFileAttributes);
    }

    if (opt->verifyChecksum) {
        if (!FilesyncVerifyFiles(srcFile, dstFile)) {
            opt->errorCount++;
            if (!opt->quiet) fwprintf(stderr, L"filesync: [VERIFICATION FAILED] %s\n", dstFile);
            return false;
        }
        opt->verifiedCount++;
    }

    opt->transferredCount++;
    opt->totalBytes += srcSize.QuadPart;
    if (opt->verbose && !opt->quiet) {
        if (opt->prog.isTty && opt->prog.renderedLine) {
            wprintf(L"\r%-76s\r", L"");
            opt->prog.renderedLine = false;
        }
        if (opt->verifyChecksum) wprintf(L"  [SYNCED+VERIFIED] %s -> %s\n", srcFile, dstFile);
        else wprintf(L"  [SYNCED] %s -> %s\n", srcFile, dstFile);
    }
    RenderTransferProgress(&opt->prog, (uint64_t)srcSize.QuadPart, (uint64_t)srcSize.QuadPart, true);
    opt->prog.baseDoneBytes += (uint64_t)srcSize.QuadPart;
    return true;
}

static bool FilesyncDirRecursive(const wchar_t *srcDir, const wchar_t *dstDir, FileSyncOptions *opt, int depth) {
    if (g_Interrupted || depth > 64) return false;

    size_t sDirLen = wcslen(srcDir);
    bool sHasSlash = (sDirLen > 0 && (srcDir[sDirLen - 1] == L'\\' || srcDir[sDirLen - 1] == L'/'));
    size_t dDirLen = wcslen(dstDir);
    bool dHasSlash = (dDirLen > 0 && (dstDir[dDirLen - 1] == L'\\' || dstDir[dDirLen - 1] == L'/'));

    wchar_t pattern[MAX_PATH_LEN];
    if (sHasSlash) swprintf_s(pattern, _countof(pattern), L"%s*", srcDir);
    else swprintf_s(pattern, _countof(pattern), L"%s\\*", srcDir);

    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return false;
    }

    wchar_t *srcPath = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
    wchar_t *dstPath = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
    if (!srcPath || !dstPath) {
        free(srcPath);
        free(dstPath);
        FindClose(hFind);
        return false;
    }

    do {
        if (g_Interrupted) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            /* Reparse point / junction: do not recurse into target to prevent loops */
            continue;
        }

        if (sHasSlash) swprintf_s(srcPath, MAX_PATH_LEN, L"%s%s", srcDir, fd.cFileName);
        else swprintf_s(srcPath, MAX_PATH_LEN, L"%s\\%s", srcDir, fd.cFileName);

        if (dHasSlash) swprintf_s(dstPath, MAX_PATH_LEN, L"%s%s", dstDir, fd.cFileName);
        else swprintf_s(dstPath, MAX_PATH_LEN, L"%s\\%s", dstDir, fd.cFileName);

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (opt->recursive) {
                if (!opt->dryRun) CreateDirectoryW(dstPath, NULL);
                FilesyncDirRecursive(srcPath, dstPath, opt, depth + 1);
            }
        } else {
            FilesyncSingleFile(srcPath, dstPath, opt);
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    free(srcPath);
    free(dstPath);

    /* Delete files in destination not present in source (mirroring) */
    if (opt->deleteExtra && !g_Interrupted) {
        if (dHasSlash) swprintf_s(pattern, _countof(pattern), L"%s*", dstDir);
        else swprintf_s(pattern, _countof(pattern), L"%s\\*", dstDir);
        hFind = FindFirstFileW(pattern, &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            wchar_t *srcCheck = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
            wchar_t *dstCheck = (wchar_t *)malloc(MAX_PATH_LEN * sizeof(wchar_t));
            if (srcCheck && dstCheck) {
                do {
                    if (g_Interrupted) break;
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                    if (opt->excludePat[0] && MatchWildcard(opt->excludePat, fd.cFileName)) {
                        continue;
                    }

                    if (sHasSlash) swprintf_s(srcCheck, MAX_PATH_LEN, L"%s%s", srcDir, fd.cFileName);
                    else swprintf_s(srcCheck, MAX_PATH_LEN, L"%s\\%s", srcDir, fd.cFileName);

                    if (dHasSlash) swprintf_s(dstCheck, MAX_PATH_LEN, L"%s%s", dstDir, fd.cFileName);
                    else swprintf_s(dstCheck, MAX_PATH_LEN, L"%s\\%s", dstDir, fd.cFileName);

                    if (GetFileAttributesW(srcCheck) == INVALID_FILE_ATTRIBUTES) {
                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                            if (opt->dryRun) {
                                opt->deletedCount++;
                                if (!opt->quiet) wprintf(L"  [DRY-RUN] Delete Dir: %s\n", dstCheck);
                            } else {
                                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                                    RemoveDirectoryW(dstCheck);
                                } else {
                                    RemoveDirectoryRecursiveW(dstCheck);
                                }
                                CmdcWriteAuditLog(L"filesync", L"MIRROR_DELETE_DIR", dstCheck);
                                opt->deletedCount++;
                                if (opt->verbose && !opt->quiet) wprintf(L"  [DELETED DIR] %s\n", dstCheck);
                            }
                        } else {
                            if (opt->dryRun) {
                                opt->deletedCount++;
                                if (!opt->quiet) wprintf(L"  [DRY-RUN] Delete File: %s\n", dstCheck);
                            } else {
                                if (fd.dwFileAttributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) {
                                    SetFileAttributesW(dstCheck, FILE_ATTRIBUTE_NORMAL);
                                }
                                if (DeleteFileW(dstCheck)) {
                                    CmdcWriteAuditLog(L"filesync", L"MIRROR_DELETE_FILE", dstCheck);
                                }
                                opt->deletedCount++;
                                if (opt->verbose && !opt->quiet) wprintf(L"  [DELETED] %s\n", dstCheck);
                            }
                        }
                    }
                } while (FindNextFileW(hFind, &fd));
            }
            free(srcCheck);
            free(dstCheck);
            FindClose(hFind);
        }
    }
    return true;
}

int Builtin_Filesync(wchar_t *args) {
    wchar_t src[MAX_PATH_LEN] = {0};
    wchar_t dst[MAX_PATH_LEN] = {0};
    FileSyncOptions opt = {0};
    opt.preserveAttr = true; /* Preserve timestamps and attributes by default like rsync -a */
    bool noProgress = false;
    bool confirm = false;

    if (args && *args) {
        wchar_t *cursor = args;
        wchar_t token[MAX_PATH_LEN];
        while (ReadTokenEx(&cursor, token, _countof(token), true)) {
            if (_wcsicmp(token, L"/s") == 0 || _wcsicmp(token, L"/r") == 0 ||
                _wcsicmp(token, L"-r") == 0 || _wcsicmp(token, L"--recursive") == 0) {
                opt.recursive = true;
            } else if (_wcsicmp(token, L"/u") == 0 || _wcsicmp(token, L"-u") == 0 ||
                       _wcsicmp(token, L"--update") == 0) {
                opt.updateOnly = true;
            } else if (_wcsicmp(token, L"/c") == 0 || _wcsicmp(token, L"-c") == 0 ||
                       _wcsicmp(token, L"--checksum") == 0 || _wcsicmp(token, L"--verify") == 0) {
                opt.verifyChecksum = true;
            } else if (_wcsicmp(token, L"/confirm") == 0 || _wcsicmp(token, L"--confirm") == 0) {
                confirm = true;
            } else if (_wcsicmp(token, L"/d") == 0 || _wcsicmp(token, L"--delete") == 0) {
                opt.deleteExtra = true;
            } else if (_wcsicmp(token, L"/n") == 0 || _wcsicmp(token, L"-n") == 0 ||
                       _wcsicmp(token, L"--dry-run") == 0 || _wcsicmp(token, L"/dryrun") == 0 ||
                       _wcsicmp(token, L"/whatif") == 0 || _wcsicmp(token, L"--what-if") == 0) {
                opt.dryRun = true;
            } else if (_wcsicmp(token, L"/p") == 0 || _wcsicmp(token, L"-p") == 0) {
                opt.preserveAttr = true;
            } else if (_wcsicmp(token, L"--no-p") == 0) {
                opt.preserveAttr = false;
            } else if (_wcsicmp(token, L"/b") == 0 || _wcsicmp(token, L"-b") == 0 ||
                       _wcsicmp(token, L"--backup") == 0) {
                opt.backup = true;
            } else if (_wcsicmp(token, L"/v") == 0 || _wcsicmp(token, L"-v") == 0 ||
                       _wcsicmp(token, L"--verbose") == 0) {
                opt.verbose = true;
            } else if (_wcsicmp(token, L"/q") == 0 || _wcsicmp(token, L"-q") == 0 ||
                       _wcsicmp(token, L"--quiet") == 0) {
                opt.quiet = true;
            } else if (_wcsicmp(token, L"--progress") == 0 || _wcsicmp(token, L"/progress") == 0 ||
                       wcscmp(token, L"-P") == 0) {
                noProgress = false;
            } else if (_wcsicmp(token, L"--no-progress") == 0) {
                noProgress = true;
            } else if (_wcsicmp(token, L"/x") == 0 || _wcsicmp(token, L"-x") == 0 ||
                       _wcsicmp(token, L"--exclude") == 0) {
                if (ReadTokenEx(&cursor, opt.excludePat, _countof(opt.excludePat), true)) {
                    /* pattern set */
                }
            } else if (_wcsnicmp(token, L"/x:", 3) == 0 || _wcsnicmp(token, L"-x:", 3) == 0) {
                wcscpy_s(opt.excludePat, _countof(opt.excludePat), token + 3);
            } else if (_wcsnicmp(token, L"--exclude=", 10) == 0) {
                wcscpy_s(opt.excludePat, _countof(opt.excludePat), token + 10);
            } else if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"/h") == 0 ||
                       _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
                src[0] = L'\0';
                break;
            } else if (!src[0]) {
                wcscpy_s(src, _countof(src), token);
            } else if (!dst[0]) {
                wcscpy_s(dst, _countof(dst), token);
            }
        }
    }

    if (!src[0] || !dst[0]) {
        wprintf(L"FILESYNC <source> <destination> [options]\n"
                L"Synchronizes files and directory trees across local disks or network shares with verification.\n\n"
                L"Options:\n"
                L"  /S, /R, -r         Recursive directory synchronization.\n"
                L"  /U, -u             Update: copy only if source file is newer or size differs.\n"
                L"  /C, -c             Verify: perform cryptographic checksum verification after copy.\n"
                L"  /D, --delete       Delete destination files that do not exist in source (mirroring).\n"
                L"  /N, -n             Dry-run: simulate execution without writing changes.\n"
                L"  /P, -p             Preserve original file timestamps and attributes (default ON).\n"
                L"  /B, -b             Backup: rename existing destination files before overwriting.\n"
                L"  /X <pat>, -x <pat> Exclude files matching wildcard pattern.\n"
                L"  /V, -v             Verbose: display detailed per-file transfer metrics.\n"
                L"  /Q, -q             Quiet: suppress informational output, show errors only.\n"
                L"  /?                 Display this help information.\n");
        return 1;
    }

    DWORD startTime = GetTickCount();
    opt.prog.verb = L"Syncing";
    opt.prog.startTick = startTime;
    opt.prog.isTty = (_isatty(_fileno(stdout)) != 0);
    opt.prog.showProgress = (!opt.quiet && !opt.dryRun && !noProgress);

    /* Remove trailing backslashes from roots if not drive root */
    size_t sLen = wcslen(src);
    if (sLen > 3 && (src[sLen - 1] == L'\\' || src[sLen - 1] == L'/')) src[sLen - 1] = L'\0';
    size_t dLen = wcslen(dst);
    if (dLen > 3 && (dst[dLen - 1] == L'\\' || dst[dLen - 1] == L'/')) dst[dLen - 1] = L'\0';

    DWORD srcAttr = GetFileAttributesW(src);
    if (srcAttr == INVALID_FILE_ATTRIBUTES) {
        wprintf(L"filesync: source path not found: %s\n", src);
        return 2;
    }

    if (opt.deleteExtra && XdelIsProtectedSystemPath(dst, L"*", true)) {
        wprintf(L"filesync: Security guard blocked delete/mirror on protected destination '%s'.\n", dst);
        return 2;
    }

    if (confirm && !opt.dryRun) {
        wprintf(L"filesync: Confirm synchronization from '%s' to '%s'%s? [Y]es, [N]o, [C]ancel: ",
                src, dst, opt.deleteExtra ? L" (mirror delete)" : L"");
        fflush(stdout);
        wchar_t ch = XdelReadChoice();
        if (ch != L'y' && ch != L'Y') {
            wprintf(L"filesync: Operation cancelled.\n");
            return 1;
        }
    }

    bool srcIsDir = (srcAttr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (srcIsDir) {
        if (opt.prog.showProgress) {
            FilesyncPrescanDir(src, dst, &opt, 0);
        }
        if (!opt.dryRun) CreateDirectoryW(dst, NULL);
        FilesyncDirRecursive(src, dst, &opt, 0);
    } else {
        DWORD dstAttr = GetFileAttributesW(dst);
        wchar_t targetPath[MAX_PATH_LEN];
        if (dstAttr != INVALID_FILE_ATTRIBUTES && (dstAttr & FILE_ATTRIBUTE_DIRECTORY)) {
            const wchar_t *fn = wcsrchr(src, L'\\');
            if (!fn) fn = wcsrchr(src, L'/');
            fn = fn ? fn + 1 : src;
            swprintf_s(targetPath, _countof(targetPath), L"%s\\%s", dst, fn);
        } else {
            wcscpy_s(targetPath, _countof(targetPath), dst);
        }
        opt.prog.totalFiles = 1;
        opt.prog.grandTotalBytes = QuerySingleFileSize(src);
        FilesyncSingleFile(src, targetPath, &opt);
    }

    DWORD elapsed = GetTickCount() - startTime;
    if (elapsed == 0) elapsed = 1;

    if (!opt.quiet) {
        wprintf(L"----------------------------------------------------------------------\n");
        wprintf(L"Filesync Summary:\n");
        wprintf(L"  Source:       %s\n", src);
        wprintf(L"  Destination:  %s\n", dst);
        wprintf(L"  Status:       %s\n", opt.errorCount == 0 ? (opt.verifyChecksum ? L"SUCCESS (VERIFIED)" : L"SUCCESS") : L"COMPLETED WITH ERRORS");
        wprintf(L"  Files:        %zu scanned, %zu transferred, %zu skipped\n", opt.scannedCount, opt.transferredCount, opt.skippedCount);
        if (opt.deleteExtra) wprintf(L"  Deleted:      %zu removed from destination\n", opt.deletedCount);
        if (opt.verifyChecksum) wprintf(L"  Verified:     %zu verified (integrity OK)\n", opt.verifiedCount);
        wchar_t szStr[64];
        FormatNumberWithCommas(opt.totalBytes, szStr, _countof(szStr));
        wprintf(L"  Data:         %s bytes in %.2fs\n", szStr, (double)elapsed / 1000.0);
        wprintf(L"----------------------------------------------------------------------\n");
    }

    if (opt.errorCount > 0) return 2;
    if (opt.dryRun && opt.transferredCount > 0) return 1;
    return 0;
}