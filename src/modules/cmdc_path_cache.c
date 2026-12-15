/*
 * Clean-room implementation of CommandCore's bounded path/glob caches.
 */

#include "cmdc_path_cache.h"
#include "cmdc_posix_portable.h"

#define CMDC_PATH_CACHE_CAPACITY 128
#define CMDC_GLOB_CACHE_CAPACITY 64
#define CMDC_GLOB_CACHE_MAX_BYTES (8u * 1024u * 1024u)
#define CMDC_GLOB_ENTRY_MAX_NAMES 16384

typedef struct CmdcCachedPathEntry {
    wchar_t *key;
    wchar_t *value;
    uint64_t use;
    bool occupied;
} CmdcCachedPathEntry;

typedef struct GlobCacheEntry {
    wchar_t *key;
    wchar_t **paths;
    size_t count;
    size_t bytes;
    FILETIME directoryTime;
    size_t generation;
    uint64_t use;
    bool occupied;
} GlobCacheEntry;

static SRWLOCK g_PathCacheLock = SRWLOCK_INIT;
static CmdcCachedPathEntry g_PathEntries[CMDC_PATH_CACHE_CAPACITY];
static GlobCacheEntry g_GlobEntries[CMDC_GLOB_CACHE_CAPACITY];
static size_t g_PathHits;
static size_t g_PathMisses;
static size_t g_GlobHits;
static size_t g_GlobMisses;
static size_t g_GlobBytes;
static size_t g_Generation;
static uint64_t g_UseCounter;

static void FreePathEntry(CmdcCachedPathEntry *entry) {
    free(entry->key);
    free(entry->value);
    ZeroMemory(entry, sizeof(*entry));
}

static void FreeGlobEntry(GlobCacheEntry *entry) {
    for (size_t i = 0; i < entry->count; i++) free(entry->paths[i]);
    free(entry->paths);
    if (entry->bytes <= g_GlobBytes) g_GlobBytes -= entry->bytes;
    else g_GlobBytes = 0;
    free(entry->key);
    ZeroMemory(entry, sizeof(*entry));
}

static CmdcCachedPathEntry *OldestPathEntry(void) {
    CmdcCachedPathEntry *oldest = NULL;
    for (size_t i = 0; i < CMDC_PATH_CACHE_CAPACITY; i++) {
        if (!g_PathEntries[i].occupied) return &g_PathEntries[i];
        if (!oldest || g_PathEntries[i].use < oldest->use) oldest = &g_PathEntries[i];
    }
    return oldest;
}

static GlobCacheEntry *OldestGlobEntry(void) {
    GlobCacheEntry *oldest = NULL;
    for (size_t i = 0; i < CMDC_GLOB_CACHE_CAPACITY; i++) {
        if (!g_GlobEntries[i].occupied) return &g_GlobEntries[i];
        if (!oldest || g_GlobEntries[i].use < oldest->use) oldest = &g_GlobEntries[i];
    }
    return oldest;
}

static wchar_t *PathKey(const wchar_t *path) {
    wchar_t cwd[MAX_PATH_LEN] = {0};
    GetCurrentDirectoryW(_countof(cwd), cwd);
    wchar_t temp[MAX_PATH_LEN] = {0};
    GetTempPathW(_countof(temp), temp);
    size_t pathLen = wcslen(path);
    size_t cwdLen = wcslen(cwd);
    size_t tempLen = wcslen(temp);
    size_t total = pathLen + cwdLen + tempLen + 96;
    if (total > MAX_PATH_LEN * 3 + 96) return NULL;
    wchar_t *key = (wchar_t *)malloc((total + 1) * sizeof(wchar_t));
    if (!key) return NULL;
    int written = swprintf_s(key, total + 1, L"%zu:%s%zu:%s%zu:%s",
                             pathLen, path, cwdLen, cwd, tempLen, temp);
    if (written < 0) {
        free(key);
        return NULL;
    }
    return key;
}

static bool BuildTranslation(const wchar_t *src, wchar_t *dst, size_t dstSize) {
    if (!src || !dst || dstSize == 0) return false;
    dst[0] = L'\0';
    const wchar_t *path = src;
    size_t sourceLen = wcslen(src);
    wchar_t unquoted[MAX_PATH_LEN] = {0};
    if (sourceLen >= 2 && src[0] == L'"' && src[sourceLen - 1] == L'"') {
        if (sourceLen - 2 >= _countof(unquoted)) return false;
        wcsncpy_s(unquoted, _countof(unquoted), src + 1, sourceLen - 2);
        path = unquoted;
    }

    wchar_t translated[MAX_PATH_LEN] = {0};
    if (_wcsicmp(path, L"/dev/null") == 0 || _wcsicmp(path, L"\\dev\\null") == 0 ||
        _wcsicmp(path, L"dev/null") == 0 || _wcsicmp(path, L"dev\\null") == 0) {
        return wcscpy_s(dst, dstSize, L"NUL") == 0;
    }
    if (_wcsicmp(path, L"/tmp") == 0 || _wcsicmp(path, L"\\tmp") == 0) {
        GetTempPathW(_countof(translated), translated);
    } else if (_wcsnicmp(path, L"/tmp/", 5) == 0 || _wcsnicmp(path, L"\\tmp\\", 5) == 0) {
        wchar_t temp[MAX_PATH_LEN] = {0};
        if (!GetTempPathW(_countof(temp), temp)) return false;
        swprintf_s(translated, _countof(translated), L"%s%s", temp, path + 5);
    } else if (path[0] == L'/' && iswalpha(path[1]) && (path[2] == L'/' || path[2] == L'\0')) {
        if (path[2] == L'/') swprintf_s(translated, _countof(translated), L"%c:\\%s", (wchar_t)towupper(path[1]), path + 3);
        else swprintf_s(translated, _countof(translated), L"%c:\\", (wchar_t)towupper(path[1]));
    } else {
        wcscpy_s(translated, _countof(translated), path);
    }
    for (wchar_t *p = translated; *p; p++) if (*p == L'/') *p = L'\\';
    size_t len = wcslen(translated);
    while (len > 3 && (translated[len - 1] == L'\\')) translated[--len] = L'\0';

    DWORD fullLen = GetFullPathNameW(translated, (DWORD)dstSize, dst, NULL);
    if (fullLen == 0 || fullLen >= dstSize) {
        return wcscpy_s(dst, dstSize, translated) == 0;
    }
    return true;
}

bool CmdcPathCacheTranslate(const wchar_t *path, wchar_t *output, size_t outputSize) {
    if (!path || !output || outputSize == 0) return false;
    output[0] = L'\0';
    wchar_t *key = PathKey(path);
    if (!key) return BuildTranslation(path, output, outputSize);

    AcquireSRWLockExclusive(&g_PathCacheLock);
    for (size_t i = 0; i < CMDC_PATH_CACHE_CAPACITY; i++) {
        CmdcCachedPathEntry *entry = &g_PathEntries[i];
        if (entry->occupied && wcscmp(entry->key, key) == 0) {
            entry->use = ++g_UseCounter;
            errno_t copyResult = wcscpy_s(output, outputSize, entry->value);
            g_PathHits++;
            ReleaseSRWLockExclusive(&g_PathCacheLock);
            free(key);
            return copyResult == 0;
        }
    }
    g_PathMisses++;
    CmdcCachedPathEntry *entry = OldestPathEntry();
    if (entry->occupied) FreePathEntry(entry);
    wchar_t translated[MAX_PATH_LEN];
    bool ok = BuildTranslation(path, translated, _countof(translated));
    if (ok) {
        entry->key = key;
        entry->value = _wcsdup(translated);
        entry->use = ++g_UseCounter;
        entry->occupied = entry->value != NULL;
        if (!entry->occupied) free(key);
        else {
            ok = wcscpy_s(output, outputSize, translated) == 0;
            key = NULL;
        }
    } else {
        free(key);
        key = NULL;
    }
    ReleaseSRWLockExclusive(&g_PathCacheLock);
    free(key);
    return ok;
}

static bool DirectoryTime(const wchar_t *directory, FILETIME *time) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(directory, GetFileExInfoStandard, &data) ||
        !(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    *time = data.ftLastWriteTime;
    return true;
}

static int ComparePaths(const void *left, const void *right) {
    const wchar_t *const *a = (const wchar_t *const *)left;
    const wchar_t *const *b = (const wchar_t *const *)right;
    return wcscmp(*a, *b);
}

static bool BuildGlobEntry(const wchar_t *directory, const wchar_t *namePattern,
                           const wchar_t *displayPrefix, GlobCacheEntry *entry,
                           const FILETIME *directoryTime) {
    wchar_t search[MAX_PATH_LEN] = {0};
    if (swprintf_s(search, _countof(search), L"%s\\*", directory) < 0) return false;
    WIN32_FIND_DATAW data;
    HANDLE find = FindFirstFileW(search, &data);
    if (find == INVALID_HANDLE_VALUE) return true;

    wchar_t **paths = NULL;
    size_t count = 0, capacity = 0, bytes = 0;
    bool ok = true;
    do {
        if (count == CMDC_GLOB_ENTRY_MAX_NAMES) break;
        if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) continue;
        if (data.cFileName[0] == L'.' && namePattern[0] != L'.') continue;
        if (wcscmp(namePattern, data.cFileName) != 0 &&
            !CmdcPosixMatchWildcard(namePattern, data.cFileName)) continue;
        size_t len = wcslen(displayPrefix) + wcslen(data.cFileName);
        size_t itemBytes = (len + 1) * sizeof(wchar_t);
        if (itemBytes > CMDC_GLOB_CACHE_MAX_BYTES - bytes) { ok = false; break; }
        if (count == capacity) {
            size_t next = capacity ? capacity * 2 : 16;
            if (next < capacity || next > CMDC_GLOB_ENTRY_MAX_NAMES) next = CMDC_GLOB_ENTRY_MAX_NAMES;
            wchar_t **grown = (wchar_t **)realloc(paths, next * sizeof(*paths));
            if (!grown) { ok = false; break; }
            paths = grown;
            capacity = next;
        }
        paths[count] = (wchar_t *)malloc(itemBytes);
        if (!paths[count]) { ok = false; break; }
        swprintf_s(paths[count], len + 1, L"%s%s", displayPrefix, data.cFileName);
        bytes += itemBytes;
        count++;
    } while (FindNextFileW(find, &data));
    FindClose(find);
    if (!ok) {
        for (size_t i = 0; i < count; i++) free(paths[i]);
        free(paths);
        return false;
    }
    if (count > 1) qsort(paths, count, sizeof(*paths), ComparePaths);
    entry->paths = paths;
    entry->count = count;
    entry->bytes = bytes;
    entry->directoryTime = *directoryTime;
    entry->generation = g_Generation;
    return true;
}

int CmdcPathCacheGlob(const wchar_t *pattern, CmdcPathCacheGlobSink sink, void *context) {
    if (!pattern || !sink) return -1;
    wchar_t full[MAX_PATH_LEN] = {0};
    if (!CmdcPathCacheTranslate(pattern, full, _countof(full))) return 0;

    const wchar_t *slash = wcsrchr(full, L'\\');
    wchar_t directory[MAX_PATH_LEN] = {0};
    wchar_t displayPrefix[MAX_PATH_LEN] = {0};
    const wchar_t *namePattern = slash ? slash + 1 : full;
    if (slash) {
        size_t dirLen = (size_t)(slash - full);
        if (dirLen == 2 && full[1] == L':') dirLen = 3;
        wcsncpy_s(directory, _countof(directory), full, dirLen);
        directory[dirLen] = L'\0';
        const wchar_t *originalSlash = wcsrchr(pattern, L'\\');
        const wchar_t *forwardSlash = wcsrchr(pattern, L'/');
        if (forwardSlash > originalSlash) originalSlash = forwardSlash;
        if (originalSlash) {
            wcsncpy_s(displayPrefix, _countof(displayPrefix), pattern,
                      (size_t)(originalSlash - pattern + 1));
        }
    } else {
        GetCurrentDirectoryW(_countof(directory), directory);
    }
    FILETIME directoryTime = {0};
    if (!DirectoryTime(directory, &directoryTime)) return 0;

    size_t keySize = wcslen(full) + wcslen(pattern) + 96;
    wchar_t *key = (wchar_t *)malloc((keySize + 1) * sizeof(wchar_t));
    if (!key || swprintf_s(key, keySize + 1, L"%zu:%s%zu:%s",
                           wcslen(full), full, wcslen(pattern), pattern) < 0) {
        free(key);
        return 0;
    }
    wchar_t **copy = NULL;
    size_t count = 0;
    AcquireSRWLockExclusive(&g_PathCacheLock);
    GlobCacheEntry *found = NULL;
    for (size_t i = 0; i < CMDC_GLOB_CACHE_CAPACITY; i++) {
        GlobCacheEntry *entry = &g_GlobEntries[i];
        if (entry->occupied && wcscmp(entry->key, key) == 0 &&
            entry->generation == g_Generation &&
            CompareFileTime(&entry->directoryTime, &directoryTime) == 0) {
            found = entry;
            found->use = ++g_UseCounter;
            break;
        }
    }
    if (found) g_GlobHits++;
    else {
        g_GlobMisses++;
        found = OldestGlobEntry();
        if (found->occupied) FreeGlobEntry(found);
        found->key = key;
        key = NULL;
        found->occupied = BuildGlobEntry(directory, namePattern, displayPrefix, found, &directoryTime);
        if (!found->occupied) {
            free(found->key);
            found->key = NULL;
        } else {
            found->use = ++g_UseCounter;
            g_GlobBytes += found->bytes;
            while (g_GlobBytes > CMDC_GLOB_CACHE_MAX_BYTES) {
                GlobCacheEntry *old = NULL;
                for (size_t i = 0; i < CMDC_GLOB_CACHE_CAPACITY; i++) {
                    GlobCacheEntry *candidate = &g_GlobEntries[i];
                    if (!candidate->occupied || candidate == found) continue;
                    if (!old || candidate->use < old->use) old = candidate;
                }
                if (!old) break;
                FreeGlobEntry(old);
            }
        }
    }
    if (found->occupied) {
        copy = (wchar_t **)calloc(found->count, sizeof(*copy));
        if (copy) {
            count = found->count;
            for (size_t i = 0; i < count; i++) {
                copy[i] = _wcsdup(found->paths[i]);
                if (!copy[i]) {
                    for (size_t j = 0; j < i; j++) free(copy[j]);
                    free(copy);
                    copy = NULL;
                    count = 0;
                    break;
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&g_PathCacheLock);
    free(key);
    if (count == 0 && !copy) return 0;
    for (size_t i = 0; i < count; i++) {
        bool keepGoing = sink(context, copy[i]);
        free(copy[i]);
        if (!keepGoing) {
            for (; ++i < count;) free(copy[i]);
            free(copy);
            return -1;
        }
    }
    free(copy);
    return (int)count;
}

void CmdcPathCacheInvalidate(void) {
    AcquireSRWLockExclusive(&g_PathCacheLock);
    g_Generation++;
    for (size_t i = 0; i < CMDC_PATH_CACHE_CAPACITY; i++)
        if (g_PathEntries[i].occupied) FreePathEntry(&g_PathEntries[i]);
    for (size_t i = 0; i < CMDC_GLOB_CACHE_CAPACITY; i++)
        if (g_GlobEntries[i].occupied) FreeGlobEntry(&g_GlobEntries[i]);
    ReleaseSRWLockExclusive(&g_PathCacheLock);
}

void CmdcPathCacheInvalidateCurrentDirectory(void) {
    CmdcPathCacheInvalidate();
}

void CmdcPathCacheReset(void) {
    AcquireSRWLockExclusive(&g_PathCacheLock);
    for (size_t i = 0; i < CMDC_PATH_CACHE_CAPACITY; i++)
        if (g_PathEntries[i].occupied) FreePathEntry(&g_PathEntries[i]);
    for (size_t i = 0; i < CMDC_GLOB_CACHE_CAPACITY; i++)
        if (g_GlobEntries[i].occupied) FreeGlobEntry(&g_GlobEntries[i]);
    g_PathHits = g_PathMisses = g_GlobHits = g_GlobMisses = 0;
    g_GlobBytes = 0;
    g_UseCounter = 0;
    g_Generation++;
    ReleaseSRWLockExclusive(&g_PathCacheLock);
}

void CmdcPathCacheGetStats(CmdcPathCacheStats *stats) {
    if (!stats) return;
    ZeroMemory(stats, sizeof(*stats));
    AcquireSRWLockShared(&g_PathCacheLock);
    stats->pathHits = g_PathHits;
    stats->pathMisses = g_PathMisses;
    stats->globHits = g_GlobHits;
    stats->globMisses = g_GlobMisses;
    for (size_t i = 0; i < CMDC_PATH_CACHE_CAPACITY; i++)
        if (g_PathEntries[i].occupied) stats->pathEntries++;
    for (size_t i = 0; i < CMDC_GLOB_CACHE_CAPACITY; i++)
        if (g_GlobEntries[i].occupied) stats->globEntries++;
    stats->globBytes = g_GlobBytes;
    stats->generation = g_Generation;
    ReleaseSRWLockShared(&g_PathCacheLock);
}
