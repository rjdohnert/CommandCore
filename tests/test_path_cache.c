#define _CRT_SECURE_NO_WARNINGS
#include "cmdc_path_cache.h"
#include <process.h>

static int s_Failures;
static wchar_t s_Root[MAX_PATH];

#define CHECK(value, label) do { \
    if (!(value)) { fwprintf(stderr, L"FAIL: %s\n", label); s_Failures++; } \
} while (0)

static bool CollectPath(void *context, const wchar_t *path) {
    wchar_t (*items)[MAX_PATH] = context;
    for (size_t i = 0; i < 32; i++) {
        if (!items[i][0]) {
            wcscpy_s(items[i], MAX_PATH, path);
            break;
        }
    }
    return true;
}

static bool TestWriteFile(const wchar_t *path) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    static const char data[] = "x";
    DWORD written = 0;
    bool ok = WriteFile(h, data, (DWORD)(sizeof(data) - 1), &written, NULL) != 0;
    CloseHandle(h);
    return ok;
}

static unsigned __stdcall Worker(void *argument) {
    const wchar_t *input = argument;
    wchar_t output[MAX_PATH];
    for (int i = 0; i < 10000; i++) {
        if (!CmdcPathCacheTranslate(input, output, _countof(output))) return 1;
    }
    return 0;
}

static void TestTranslationAndDirectoryKey(void) {
    wchar_t before[MAX_PATH], alpha[MAX_PATH], beta[MAX_PATH];
    wchar_t alphaDir[MAX_PATH], betaDir[MAX_PATH], output[MAX_PATH];
    swprintf_s(alphaDir, _countof(alphaDir), L"%s\\alpha", s_Root);
    swprintf_s(betaDir, _countof(betaDir), L"%s\\beta", s_Root);
    CreateDirectoryW(alphaDir, NULL);
    CreateDirectoryW(betaDir, NULL);
    GetCurrentDirectoryW(_countof(before), before);

    CHECK(SetCurrentDirectoryW(alphaDir), L"enter alpha");
    CHECK(CmdcPathCacheTranslate(L"thing.txt", alpha, _countof(alpha)), L"translate alpha path");
    CHECK(SetCurrentDirectoryW(betaDir), L"enter beta");
    CHECK(CmdcPathCacheTranslate(L"thing.txt", beta, _countof(beta)), L"translate beta path");
    CHECK(wcscmp(alpha, beta) != 0, L"relative translations are current-directory sensitive");
    CHECK(CmdcPathCacheTranslate(L"/dev/null", output, _countof(output)) &&
          wcscmp(output, L"NUL") == 0, L"/dev/null translation");
    CHECK(CmdcPathCacheTranslate(L"/c/Windows", output, _countof(output)) &&
          _wcsnicmp(output, L"C:\\Windows", 10) == 0, L"POSIX drive translation");
    SetCurrentDirectoryW(before);
}

static void TestGlobCorrectnessAndInvalidation(void) {
    wchar_t dir[MAX_PATH], upper[MAX_PATH], lower[MAX_PATH], hidden[MAX_PATH];
    wchar_t pattern[MAX_PATH], output[32][MAX_PATH] = {{0}};
    swprintf_s(dir, _countof(dir), L"%s\\glob", s_Root);
    CreateDirectoryW(dir, NULL);
    swprintf_s(upper, _countof(upper), L"%s\\Alpha.txt", dir);
    swprintf_s(lower, _countof(lower), L"%s\\beta.txt", dir);
    swprintf_s(hidden, _countof(hidden), L"%s\\.secret.txt", dir);
    CHECK(TestWriteFile(upper) && TestWriteFile(lower) && TestWriteFile(hidden), L"create glob fixtures");
    swprintf_s(pattern, _countof(pattern), L"%s\\*.txt", dir);

    CHECK(CmdcPathCacheGlob(pattern, CollectPath, output) == 2,
          L"ordinary glob excludes hidden files");
    CHECK(wcsstr(output[0], L"beta.txt") || wcsstr(output[1], L"beta.txt"),
          L"case-sensitive lowercase match is present");
    CHECK(wcscmp(output[0], output[1]) != 0, L"case-sensitive wildcard keeps distinct case");

    ZeroMemory(output, sizeof(output));
    CHECK(CmdcPathCacheGlob(pattern, CollectPath, output) == 2, L"glob cache hit");

    wchar_t added[MAX_PATH];
    swprintf_s(added, _countof(added), L"%s\\new.txt", dir);
    Sleep(25);
    CHECK(TestWriteFile(added), L"create file after cached enumeration");
    ZeroMemory(output, sizeof(output));
    CHECK(CmdcPathCacheGlob(pattern, CollectPath, output) == 3,
          L"directory timestamp invalidates glob cache");

    CmdcPathCacheInvalidate();
    DeleteFileW(added);
    ZeroMemory(output, sizeof(output));
    CHECK(CmdcPathCacheGlob(pattern, CollectPath, output) == 2,
          L"generation invalidation observes mutation");

    swprintf_s(pattern, _countof(pattern), L"%s\\.*.txt", dir);
    ZeroMemory(output, sizeof(output));
    CHECK(CmdcPathCacheGlob(pattern, CollectPath, output) == 1 &&
          wcsstr(output[0], L".secret.txt"), L"leading-dot pattern includes hidden file");

    swprintf_s(pattern, _countof(pattern), L"%s\\A*.txt", dir);
    ZeroMemory(output, sizeof(output));
    CHECK(CmdcPathCacheGlob(pattern, CollectPath, output) == 1 &&
          wcsstr(output[0], L"Alpha.txt"), L"POSIX wildcard matching is case sensitive");
    swprintf_s(pattern, _countof(pattern), L"%s\\a*.txt", dir);
    ZeroMemory(output, sizeof(output));
    CHECK(CmdcPathCacheGlob(pattern, CollectPath, output) == 0,
          L"lowercase wildcard does not match uppercase name");
}

static void TestBoundAndThreads(void) {
    HANDLE threads[4];
    CmdcPathCacheStats stats;
    CmdcPathCacheReset();
    for (size_t i = 0; i < _countof(threads); i++)
        threads[i] = (HANDLE)_beginthreadex(NULL, 0, Worker, (void *)L"thread-path", 0, NULL);
    for (size_t i = 0; i < _countof(threads); i++) {
        WaitForSingleObject(threads[i], INFINITE);
        DWORD code = 1;
        GetExitCodeThread(threads[i], &code);
        CloseHandle(threads[i]);
        CHECK(code == 0, L"concurrent cache worker succeeds");
    }
    CmdcPathCacheGetStats(&stats);
    CHECK(stats.pathEntries <= 128, L"path cache is bounded");
    CHECK(stats.pathHits > 0 && stats.pathMisses > 0, L"cache records hits and misses");

    for (size_t i = 0; i < 1024; i++) {
        wchar_t input[64], value[MAX_PATH];
        swprintf_s(input, _countof(input), L"bounded-%zu", i);
        CHECK(CmdcPathCacheTranslate(input, value, _countof(value)), L"bounded insertion");
    }
    CmdcPathCacheGetStats(&stats);
    CHECK(stats.pathEntries <= 128, L"LRU eviction preserves path bound");
}

static void Benchmark(void) {
    LARGE_INTEGER frequency, start, end;
    wchar_t output[MAX_PATH];
    const int iterations = 20000;
    CmdcPathCacheReset();
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    for (int i = 0; i < iterations; i++)
        CmdcPathCacheTranslate(L"benchmark/path/file.txt", output, _countof(output));
    QueryPerformanceCounter(&end);
    double cached = (double)(end.QuadPart - start.QuadPart) * 1000.0 / frequency.QuadPart;

    QueryPerformanceCounter(&start);
    for (int i = 0; i < iterations; i++) {
        CmdcPathCacheInvalidate();
        CmdcPathCacheTranslate(L"benchmark/path/file.txt", output, _countof(output));
    }
    QueryPerformanceCounter(&end);
    double misses = (double)(end.QuadPart - start.QuadPart) * 1000.0 / frequency.QuadPart;
    wprintf(L"[benchmark] %d path lookups: cached %.3f ms, invalidated %.3f ms\n",
            iterations, cached, misses);
}

int main(void) {
    wchar_t temp[MAX_PATH], base[MAX_PATH];
    GetTempPathW(_countof(temp), temp);
    GetTempFileNameW(temp, L"cpc", 0, base);
    DeleteFileW(base);
    wcscpy_s(s_Root, _countof(s_Root), base);
    CreateDirectoryW(s_Root, NULL);

    TestTranslationAndDirectoryKey();
    TestGlobCorrectnessAndInvalidation();
    TestBoundAndThreads();
    Benchmark();

    CmdcPathCacheReset();
    wchar_t command[MAX_PATH * 2];
    swprintf_s(command, _countof(command), L"cmd /d /c rmdir /s /q \"%s\" >nul 2>&1", s_Root);
    _wsystem(command);
    wprintf(L"path cache tests: %s\n", s_Failures ? L"FAILED" : L"PASSED");
    return s_Failures ? 1 : 0;
}
