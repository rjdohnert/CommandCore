/*
 * CommandCore (cmdc)
 * Module: cmdc_fs_advanced.c - Robocopy, Xdir, Xdel, Filesync & Extended FS Tools
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_fs_advanced.h"
#include "cmdc_core_utils.h"
#include "cmdc_dispatcher.h"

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
                FindFreeExecSpec(exec);
                return 1;
            }
        } else if (_wcsicmp(token, L"-path") == 0) {
            if (!ReadTokenEx(&cursor, pathPat, _countof(pathPat), true)) {
                wprintf(L"Usage: find [dir] [-name|-iname pattern] [-path pattern] [-type f|d] [-mindepth n] [-maxdepth n] [-print]\n");
                FindFreeExecSpec(exec);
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
                FindFreeExecSpec(exec);
                return 1;
            }
            typeFilter = (wchar_t)towlower(t[0]);
        } else if (_wcsicmp(token, L"-mindepth") == 0) {
            if (!ParseFindDepth(&cursor, &minDepth)) {
                wprintf(L"find: -mindepth requires a non-negative integer\n");
                FindFreeExecSpec(exec);
                return 1;
            }
        } else if (_wcsicmp(token, L"-maxdepth") == 0) {
            if (!ParseFindDepth(&cursor, &maxDepth)) {
                wprintf(L"find: -maxdepth requires a non-negative integer\n");
                FindFreeExecSpec(exec);
                return 1;
            }
        } else if (_wcsicmp(token, L"-print") == 0) {
            /* Output is always printed; accepted for compatibility. */
        } else if (_wcsicmp(token, L"-exec") == 0) {
            if (exec) {
                wprintf(L"find: only one -exec is supported\n");
                FindFreeExecSpec(exec);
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
    HANDLE hFile = CreateFileW(filePath, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(hFile, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
        CloseHandle(hFile);
        return false;
    }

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
        bool isReparse = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        wchar_t itemPath[MAX_PATH_LEN];
        if (hasSlash) {
            swprintf_s(itemPath, _countof(itemPath), L"%s%s", dir, fd.cFileName);
        } else {
            swprintf_s(itemPath, _countof(itemPath), L"%s\\%s", dir, fd.cFileName);
        }

        if (isDir) {
            if (isReparse) {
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
            if (isReparse) {
                fwprintf(stderr, L"xdel: refusing to securely wipe reparse point: %s\n", itemPath);
                opts->errors++;
                continue;
            }
            if (!XdelSecureWipeFile(itemPath, opts->wipePasses)) {
                fwprintf(stderr, L"xdel: secure wipe failed: %s\n", itemPath);
                opts->errors++;
                continue;
            }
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
    if (!GetFileAttributesExW(srcFile, GetFileExInfoStandard, &srcData) ||
        (srcData.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        PathHasReparseComponent(srcFile)) {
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
    if ((dstExists && (dstData.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) ||
        PathHasReparseComponent(dstFile)) {
        opt->errorCount++;
        if (!opt->quiet) fwprintf(stderr, L"filesync: refusing reparse-point destination: %s\n", dstFile);
        return false;
    }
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
                              OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT,
                              NULL);
    if (hSrc == INVALID_HANDLE_VALUE) {
        opt->errorCount++;
        if (!opt->quiet) fwprintf(stderr, L"filesync: open failed: %s\n", srcFile);
        return false;
    }
    BY_HANDLE_FILE_INFORMATION srcHandleInfo;
    if (!GetFileInformationByHandle(hSrc, &srcHandleInfo) ||
        (srcHandleInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        CloseHandle(hSrc);
        opt->errorCount++;
        return false;
    }

    DWORD dstAttrs = dstExists ? dstData.dwFileAttributes : FILE_ATTRIBUTE_NORMAL;
    if (dstExists && (dstAttrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) {
        SetFileAttributesW(dstFile, FILE_ATTRIBUTE_NORMAL);
    }

    HANDLE hDst = CreateFileW(dstFile, GENERIC_WRITE, 0, NULL,
                              CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT,
                              NULL);
    if (hDst == INVALID_HANDLE_VALUE) {
        CloseHandle(hSrc);
        opt->errorCount++;
        if (!opt->quiet) fwprintf(stderr, L"filesync: destination write failed: %s\n", dstFile);
        return false;
    }
    BY_HANDLE_FILE_INFORMATION dstHandleInfo;
    if (!GetFileInformationByHandle(hDst, &dstHandleInfo) ||
        (dstHandleInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        CloseHandle(hSrc);
        CloseHandle(hDst);
        opt->errorCount++;
        if (!opt->quiet) fwprintf(stderr, L"filesync: destination became a reparse point: %s\n", dstFile);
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
