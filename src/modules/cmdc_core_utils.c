/*
 * CommandCore (cmdc)
 * Module: cmdc_core_utils.c - Core String, Tokenization, Path & Global Shell State
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_core_utils.h"
#include "cmdc_path_cache.h"

/* Global Shell State Definition */
volatile BOOL g_Interrupted = FALSE;
BOOL g_EchoOn = TRUE;
int g_LastExitCode = 0;
ScriptContext *g_CurrentScript = NULL;
AliasEntry g_Aliases[64] = {0};
wchar_t g_DirStack[16][MAX_PATH_LEN] = {{0}};
size_t g_DirStackSize = 0;
wchar_t *g_CommandHistory[HISTORY_SIZE] = {NULL};
size_t g_HistoryStart = 0;
size_t g_HistoryCount = 0;
SetlocalFrame *g_SetlocalStack = NULL;
bool g_DelayedExpansion = false;
bool g_PrivilegedMode = false;
JobEntry g_Jobs[MAX_JOBS] = {{0}};
size_t g_JobCount = 0;
int g_CurrentJobId = 0;

wchar_t *TrimWhitespace(wchar_t *str) {
    if (!str) return NULL;
    while (*str == L' ' || *str == L'\t' || *str == L'\r' || *str == L'\n') str++;
    if (*str == 0) return str;
    wchar_t *end = str + wcslen(str) - 1;
    while (end > str && (*end == L' ' || *end == L'\t' || *end == L'\r' || *end == L'\n')) {
        *end = 0;
        end--;
    }
    return str;
}

bool ReadTokenEx(wchar_t **pCursor, wchar_t *outTok, size_t maxLen, bool stripQuotes) {
    return CmdcPosixReadToken(pCursor, outTok, maxLen, stripQuotes);
}

bool ReadPathToken(wchar_t **pCursor, wchar_t *outTok, size_t maxLen) {
    return ReadTokenEx(pCursor, outTok, maxLen, true);
}

bool ParseSignedInteger(const wchar_t *str, long long *outVal) {
    if (!str || !*str) return false;
    wchar_t *end = NULL;
    errno = 0;
    long long v = _wcstoll_l(str, &end, 10, NULL);
    if (end == str || errno == ERANGE) return false;
    while (*end && iswspace(*end)) end++;
    if (*end != L'\0') return false;
    *outVal = v;
    return true;
}

bool ParseUnsignedCount(const wchar_t *text, unsigned long long *value) {
    wchar_t *end = NULL;
    if (!text || !*text || *text == L'-') return false;
    errno = 0;
    unsigned long long parsed = wcstoull(text, &end, 10);
    if (errno == ERANGE || end == text || *end != L'\0') return false;
    *value = parsed;
    return true;
}

bool MatchWildcard(const wchar_t *pat, const wchar_t *str) {
    return CmdcPosixMatchWildcard(pat, str);
}

void EnsureExtendedPathPrefix(wchar_t *path, size_t maxLen) {
    if (!path || wcslen(path) < 240) return;
    if (wcsncmp(path, L"\\\\?\\", 4) == 0 || wcsncmp(path, L"\\\\.\\", 4) == 0) return;
    wchar_t full[MAX_PATH_LEN] = {0};
    if (GetFullPathNameW(path, MAX_PATH_LEN, full, NULL) == 0) return;
    if (wcsncmp(full, L"\\\\?\\", 4) == 0) {
        wcscpy_s(path, maxLen, full);
        return;
    }
    if (full[1] == L':' && full[2] == L'\\') {
        wchar_t ext[MAX_PATH_LEN];
        if (swprintf_s(ext, MAX_PATH_LEN, L"\\\\?\\%s", full) > 0) {
            wcscpy_s(path, maxLen, ext);
        }
    }
}

bool ParseSinglePath(const wchar_t *rawPath, wchar_t *outPath, size_t outCount) {
    if (!rawPath || !outPath || outCount == 0) return false;
    if (wcslen(rawPath) >= MAX_PATH_LEN) return false;
    wchar_t copy[MAX_PATH_LEN];
    wcscpy_s(copy, _countof(copy), rawPath);
    wchar_t *trimmed = TrimWhitespace(copy);
    if (!*trimmed) return false;

    if (*trimmed == L'"') {
        wchar_t *cursor = trimmed;
        if (!ReadPathToken(&cursor, outPath, outCount)) return false;
        while (iswspace(*cursor)) cursor++;
        EnsureExtendedPathPrefix(outPath, outCount);
        return *cursor == L'\0';
    }
    bool ok = (wcscpy_s(outPath, outCount, trimmed) == 0);
    if (ok) EnsureExtendedPathPrefix(outPath, outCount);
    return ok;
}

bool PathHasReparseComponent(const wchar_t *path) {
    if (!path || !*path || wcslen(path) >= MAX_PATH_LEN) return true;

    wchar_t full[MAX_PATH_LEN];
    DWORD fullLen = GetFullPathNameW(path, _countof(full), full, NULL);
    if (fullLen == 0 || fullLen >= _countof(full)) return true;

    size_t prefix = 0;
    if (wcsncmp(full, L"\\\\?\\UNC\\", 8) == 0) {
        const wchar_t *p = full + 8;
        while (*p && *p != L'\\') p++;
        if (*p) p++;
        while (*p && *p != L'\\') p++;
        prefix = (size_t)(p - full);
    } else if (wcsncmp(full, L"\\\\?\\", 4) == 0) {
        prefix = (wcslen(full) > 6 && full[5] == L':' && full[6] == L'\\') ? 6 : 4;
    } else if (full[0] == L'\\' && full[1] == L'\\') {
        const wchar_t *p = full + 2;
        while (*p && *p != L'\\') p++;
        if (*p) p++;
        while (*p && *p != L'\\') p++;
        prefix = (size_t)(p - full);
    } else if (iswalpha(full[0]) && full[1] == L':') {
        prefix = 2;
    }

    for (wchar_t *p = full + prefix; *p; p++) {
        if (*p != L'\\') continue;
        *p = L'\0';
        if (full[0]) {
            DWORD attrs = GetFileAttributesW(full);
            *p = L'\\';
            if (attrs != INVALID_FILE_ATTRIBUTES &&
                (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
        } else {
            *p = L'\\';
        }
    }

    DWORD attrs = GetFileAttributesW(full);
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_REPARSE_POINT);
}

bool ParsePathPair(wchar_t *args, wchar_t *source, wchar_t *destination) {
    wchar_t *cursor = args;
    if (!ReadPathToken(&cursor, source, MAX_PATH_LEN) ||
        !ReadPathToken(&cursor, destination, MAX_PATH_LEN)) {
        return false;
    }
    EnsureExtendedPathPrefix(source, MAX_PATH_LEN);
    EnsureExtendedPathPrefix(destination, MAX_PATH_LEN);
    while (iswspace(*cursor)) cursor++;
    return *cursor == L'\0';
}

bool ContainsSubstring(const wchar_t *str, const wchar_t *sub, bool ignoreCase) {
    if (!str || !sub) return false;
    if (ignoreCase) return FindSubstringI(str, sub) != NULL;
    return wcsstr(str, sub) != NULL;
}

const wchar_t *FindSubstringI(const wchar_t *haystack, const wchar_t *needle) {
    if (!haystack || !needle) return NULL;
    if (!*needle) return haystack;
    size_t needleLen = wcslen(needle);
    for (; *haystack; haystack++) {
        if (_wcsnicmp(haystack, needle, needleLen) == 0) return haystack;
    }
    return NULL;
}

int ReadWideLine(FILE *stream, wchar_t **lineBuf, size_t *capacity) {
    if (!stream || !lineBuf || !capacity) return -1;
    if (*lineBuf == NULL || *capacity == 0) {
        *capacity = 1024;
        *lineBuf = (wchar_t *)malloc(*capacity * sizeof(wchar_t));
        if (!*lineBuf) return -1;
    }
    size_t pos = 0;
    while (1) {
        wint_t wc = fgetwc(stream);
        if (wc == WEOF) {
            if (pos == 0) return 0;
            break;
        }
        if (pos + 2 >= *capacity) {
            if (*capacity > SIZE_MAX / (2 * sizeof(wchar_t))) return -1;
            size_t newCap = *capacity * 2;
            wchar_t *newBuf = (wchar_t *)realloc(*lineBuf, newCap * sizeof(wchar_t));
            if (!newBuf) {
                if (*lineBuf) (*lineBuf)[pos] = L'\0';
                return -1;
            }
            *lineBuf = newBuf;
            *capacity = newCap;
        }
        (*lineBuf)[pos++] = (wchar_t)wc;
        if (wc == L'\n') break;
    }
    (*lineBuf)[pos] = L'\0';
    return 1;
}

bool EnsureParentDirectories(const wchar_t *filePath) {
    if (!filePath || !*filePath || wcslen(filePath) >= MAX_PATH_LEN) return false;
    wchar_t temp[MAX_PATH_LEN];
    wcscpy_s(temp, _countof(temp), filePath);
    for (wchar_t *p = temp; *p; p++) {
        if (*p == L'/') *p = L'\\';
    }
    for (wchar_t *p = temp + 1; *p; p++) {
        if (*p == L'\\') {
            if (p > temp && p[-1] == L':') continue;
            if (p == temp + 1 && temp[0] == L'\\') continue;
            *p = L'\0';
            CreateDirectoryW(temp, NULL);
            *p = L'\\';
        }
    }
    CmdcPathCacheInvalidate();
    return true;
}

void NormalizePosixPath(const wchar_t *src, wchar_t *dst, size_t dstSize) {
    (void)CmdcPathCacheTranslate(src, dst, dstSize);
}

typedef struct CmdcGlobAdapter {
    CmdcPosixWordSink emit;
    void *context;
} CmdcGlobAdapter;

static bool CmdcEmitCachedGlob(void *context, const wchar_t *path) {
    CmdcGlobAdapter *adapter = (CmdcGlobAdapter *)context;
    return adapter->emit(adapter->context, path);
}

static int CmdcExpandWindowsGlob(void *context, const wchar_t *token,
                                 CmdcPosixWordSink emit, void *emitContext) {
    CmdcGlobAdapter adapter = {emit, emitContext};
    (void)context;
    return CmdcPathCacheGlob(token, CmdcEmitCachedGlob, &adapter);
}

bool ExpandPosixCommandWords(const wchar_t *src, wchar_t *dst, size_t dstSize) {
    wchar_t configuredIfs[MAX_CMD_LEN] = {0};
    const wchar_t *ifs = NULL;
    if (ShellGetVariable(L"IFS", configuredIfs, _countof(configuredIfs))) {
        ifs = configuredIfs;
    }
    return CmdcPosixExpandWords(src, dst, dstSize, ifs,
                                CmdcExpandWindowsGlob, NULL);
}

/* ========================================================================= */
/* DYNAMIC STRING BUILDER IMPLEMENTATION                                     */
/* ========================================================================= */

void CmdcSbInit(CmdcStringBuilder *sb, size_t initialCapacity) {
    if (!sb) return;
    if (initialCapacity == 0) initialCapacity = 128;
    if (initialCapacity > SIZE_MAX / sizeof(wchar_t) - 1) initialCapacity = 128;
    sb->data = (wchar_t *)malloc((initialCapacity + 1) * sizeof(wchar_t));
    if (sb->data) {
        sb->data[0] = L'\0';
        sb->capacity = initialCapacity;
    } else {
        sb->capacity = 0;
    }
    sb->length = 0;
}

void CmdcSbAppend(CmdcStringBuilder *sb, const wchar_t *str) {
    if (!sb || !str || !*str) return;
    CmdcSbAppendN(sb, str, wcslen(str));
}

void CmdcSbAppendChar(CmdcStringBuilder *sb, wchar_t ch) {
    if (!sb) return;
    if (sb->length + 1 >= sb->capacity) {
        if (sb->capacity > SIZE_MAX / (2 * sizeof(wchar_t)) - 1) return;
        size_t newCap = sb->capacity ? sb->capacity * 2 : 128;
        wchar_t *newData = (wchar_t *)realloc(sb->data, (newCap + 1) * sizeof(wchar_t));
        if (!newData) return;
        sb->data = newData;
        sb->capacity = newCap;
    }
    sb->data[sb->length++] = ch;
    sb->data[sb->length] = L'\0';
}

void CmdcSbAppendN(CmdcStringBuilder *sb, const wchar_t *str, size_t n) {
    if (!sb || !str || n == 0) return;
    /* Bound lengths so capacity doubling and byte-size math cannot overflow size_t. */
    if (n > SIZE_MAX / sizeof(wchar_t) - 1 ||
        sb->length > SIZE_MAX / sizeof(wchar_t) - n - 1) return;
    if (sb->length + n >= sb->capacity) {
        size_t newCap = (sb->capacity ? sb->capacity * 2 : 128);
        while (newCap <= sb->length + n) {
            if (newCap > SIZE_MAX / (2 * sizeof(wchar_t)) - 1) {
                newCap = sb->length + n;
                break;
            }
            newCap *= 2;
        }
        wchar_t *newData = (wchar_t *)realloc(sb->data, (newCap + 1) * sizeof(wchar_t));
        if (!newData) return;
        sb->data = newData;
        sb->capacity = newCap;
    }
    wmemcpy(sb->data + sb->length, str, n);
    sb->length += n;
    sb->data[sb->length] = L'\0';
}

void CmdcSbAppendFmt(CmdcStringBuilder *sb, const wchar_t *fmt, ...) {
    if (!sb || !fmt) return;
    va_list args;
    va_start(args, fmt);
    va_list argsCopy;
    va_copy(argsCopy, args);
    int needed = _vscwprintf(fmt, argsCopy);
    va_end(argsCopy);
    if (needed > 0) {
        size_t n = (size_t)needed;
        if (n <= SIZE_MAX / 8 && sb->length <= SIZE_MAX / 8 - n) {
            if (sb->length + n >= sb->capacity) {
                size_t newCap = (sb->capacity ? sb->capacity * 2 : 128);
                while (newCap <= sb->length + n) newCap *= 2;
                wchar_t *newData = (wchar_t *)realloc(sb->data, (newCap + 1) * sizeof(wchar_t));
                if (newData) {
                    sb->data = newData;
                    sb->capacity = newCap;
                }
            }
            if (sb->data && sb->length + n <= sb->capacity) {
                vswprintf_s(sb->data + sb->length, sb->capacity - sb->length + 1, fmt, args);
                sb->length += n;
            }
        }
    }
    va_end(args);
}

void CmdcSbClear(CmdcStringBuilder *sb) {
    if (!sb) return;
    sb->length = 0;
    if (sb->data) sb->data[0] = L'\0';
}

void CmdcSbFree(CmdcStringBuilder *sb) {
    if (!sb) return;
    if (sb->data) free(sb->data);
    sb->data = NULL;
    sb->length = 0;
    sb->capacity = 0;
}

/* ========================================================================= */
/* STANDARDIZED UTF-8 <-> WIDE CONVERSION IMPLEMENTATION                     */
/* ========================================================================= */

bool CmdcUtf8ToWide(const char *utf8Str, wchar_t *outBuf, size_t maxChars) {
    if (!outBuf || maxChars == 0) return false;
    outBuf[0] = L'\0';
    if (!utf8Str) return false;
    int count = MultiByteToWideChar(CP_UTF8, 0, utf8Str, -1, outBuf, (int)maxChars);
    if (count == 0) {
        count = MultiByteToWideChar(CP_ACP, 0, utf8Str, -1, outBuf, (int)maxChars);
    }
    outBuf[maxChars - 1] = L'\0';
    return (count > 0);
}

bool CmdcWideToUtf8(const wchar_t *wideStr, char *outBuf, size_t maxBytes) {
    if (!outBuf || maxBytes == 0) return false;
    outBuf[0] = '\0';
    if (!wideStr) return false;
    int count = WideCharToMultiByte(CP_UTF8, 0, wideStr, -1, outBuf, (int)maxBytes, NULL, NULL);
    outBuf[maxBytes - 1] = '\0';
    return (count > 0);
}

wchar_t *CmdcUtf8ToWideAlloc(const char *utf8Str) {
    if (!utf8Str) return NULL;
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8Str, -1, NULL, 0);
    if (needed <= 0) needed = MultiByteToWideChar(CP_ACP, 0, utf8Str, -1, NULL, 0);
    if (needed <= 0) return NULL;
    wchar_t *buf = (wchar_t *)malloc((needed + 1) * sizeof(wchar_t));
    if (!buf) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, utf8Str, -1, buf, needed) <= 0) {
        MultiByteToWideChar(CP_ACP, 0, utf8Str, -1, buf, needed);
    }
    buf[needed] = L'\0';
    return buf;
}

char *CmdcWideToUtf8Alloc(const wchar_t *wideStr) {
    if (!wideStr) return NULL;
    int needed = WideCharToMultiByte(CP_UTF8, 0, wideStr, -1, NULL, 0, NULL, NULL);
    if (needed <= 0) return NULL;
    char *buf = (char *)malloc((needed + 1) * sizeof(char));
    if (!buf) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, wideStr, -1, buf, needed, NULL, NULL);
    buf[needed] = '\0';
    return buf;
}
