/*
 * CommandCore (cmdc)
 * Fuzz Testing Target for Parsers (awk, sed, json)
 * Supports LLVM libFuzzer (-fsanitize=fuzzer) and standalone automated CI fuzzing.
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 */

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <wchar.h>

#include "../../src/modules/cmdc_core.h"
#include "../../src/modules/cmdc_core_utils.h"
#include "../../src/modules/cmdc_deflate.h"
#include "../../src/modules/cmdc_archive.h"
#include "../../src/modules/cmdc_script_engine.h"
#include "../../src/modules/cmdc_text_filters.h"
#include "../../src/modules/cmdc_sys_net.h"

static wchar_t s_FuzzTempFile[MAX_PATH_LEN] = {0};

static void InitFuzzFile(void) {
    wchar_t tempDir[MAX_PATH_LEN] = {0};
    GetTempPathW(_countof(tempDir), tempDir);
    GetTempFileNameW(tempDir, L"fuz", 0, s_FuzzTempFile);
}

static void CleanupFuzzFile(void) {
    if (s_FuzzTempFile[0]) {
        DeleteFileW(s_FuzzTempFile);
    }
}

/* Fuzz target entry point for arbitrary binary noise */
int FuzzTestParsers(const uint8_t *data, size_t size) {
    if (!data || size < 2) return 0;
    if (!s_FuzzTempFile[0]) InitFuzzFile();

    /* Write fuzz data to temp file for parser consumption */
    FILE *fTmp = NULL;
    if (_wfopen_s(&fTmp, s_FuzzTempFile, L"wb") == 0 && fTmp) {
        fwrite(data, 1, size, fTmp);
        fclose(fTmp);
    }

    /* Convert fuzz data to wide string for query/script arguments */
    size_t wideCap = size + 16;
    wchar_t *wideBuf = (wchar_t *)malloc(wideCap * sizeof(wchar_t));
    if (!wideBuf) return 0;

    int wideLen = MultiByteToWideChar(CP_UTF8, 0, (const char *)data, (int)size, wideBuf, (int)wideCap - 1);
    if (wideLen <= 0) {
        for (size_t i = 0; i < size && i < wideCap - 1; i++) {
            wideBuf[i] = (wchar_t)(data[i] ? data[i] : 'x');
        }
        wideLen = (int)(size < wideCap - 1 ? size : wideCap - 1);
    }
    for (int i = 0; i < wideLen; i++) {
        if (wideBuf[i] == L'\r' || wideBuf[i] == L'\n') wideBuf[i] = L' ';
    }
    wideBuf[wideLen] = L'\0';

    wchar_t arg[MAX_CMD_LEN];

    /* 1. Fuzz JSON parser with fuzzed input file */
    swprintf_s(arg, _countof(arg), L".field \"%s\"", s_FuzzTempFile);
    Builtin_Json(arg);

    /* 2. Fuzz JSON parser with fuzzed query */
    swprintf_s(arg, _countof(arg), L".%s \"%s\"", wideBuf, s_FuzzTempFile);
    Builtin_Json(arg);

    /* 3. Fuzz SED stream replacement parser */
    swprintf_s(arg, _countof(arg), L"s/%s/rep/g \"%s\"", wideBuf, s_FuzzTempFile);
    Builtin_Sed(arg);

    /* 4. Fuzz AWK parser */
    swprintf_s(arg, _countof(arg), L"{ %s } \"%s\"", wideBuf, s_FuzzTempFile);
    Builtin_Awk(arg);

    /* 5. Fuzz RFC 1951 DEFLATE decompressor */
    uint8_t *defOut = NULL;
    size_t defLen = 0, defCap = 0;
    CmdcDeflateDecompress(data, size, &defOut, &defLen, &defCap);
    free(defOut);

    /* 6. Fuzz archive path-safety validator & list-only TAR/ZIP parsers */
    IsPathSafeForExtraction(L"C:\\Temp\\fuzz_base", wideBuf);
    swprintf_s(arg, _countof(arg), L"-tf \"%s\"", s_FuzzTempFile);
    Builtin_Tar(arg);
    swprintf_s(arg, _countof(arg), L"-l \"%s\"", s_FuzzTempFile);
    Builtin_Unzip(arg);

    /* 7. Fuzz script math expression and BRE regex compilers */
    long long mathOut = 0;
    EvaluateMathExpr(wideBuf, &mathOut);
    RegexProgram *reProg = RegexCompile(wideBuf);
    if (reProg) {
        RegexSearch(reProg, L"sample fuzz target 123");
        RegexFree(reProg);
    }

    free(wideBuf);
    return 0;
}

#ifdef __clang__
#if __has_feature(address_sanitizer) || defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
int LLVMFuzzerTestOneInput(const uint8_t *Data, size_t Size) {
    return FuzzTestParsers(Data, Size);
}
#endif
#endif

/* Standalone Fuzz Runner for CI environments without libfuzzer runtime */
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    wprintf(L"[CommandCore Fuzzer] Initializing parser fuzz testing target...\n");

    /* Redirect stdin to NUL so builtins never block on interactive console read */
    freopen("NUL", "r", stdin);

    /* Redirect stdout/stderr to NUL during fuzz cycles */
    fflush(stdout);
    fflush(stderr);
    freopen("NUL", "w", stdout);
    freopen("NUL", "w", stderr);

    srand(1337);
    const size_t ITERATIONS = 1000;
    uint8_t noise[512];

    const char *seeds[] = {
        "{\"key\": [1, 2, 3, {\"nested\": true}]}",
        "s/find/replace/g",
        "{ print $1, $2 }",
        "s/\\\\//g",
        "[[[[[[[[[[[[[[[[[[[[[[",
        "{{{{{{{{{{{{{{{{{{{{{{",
        "\x00\xFF\xFE\xEF\xBB\xBF\x80\x90\xAA",
        ""
    };

    /* Seed corpus */
    for (size_t i = 0; seeds[i][0] != '\0'; i++) {
        FuzzTestParsers((const uint8_t *)seeds[i], strlen(seeds[i]));
    }

    /* Mutation & binary noise */
    for (size_t iter = 0; iter < ITERATIONS; iter++) {
        size_t noiseLen = 1 + (rand() % (sizeof(noise) - 1));
        for (size_t b = 0; b < noiseLen; b++) {
            noise[b] = (uint8_t)(rand() % 256);
        }
        FuzzTestParsers(noise, noiseLen);
    }

    CleanupFuzzFile();

    /* Restore stdout/stderr */
    freopen("CONOUT$", "w", stdout);
    freopen("CONOUT$", "w", stderr);

    wprintf(L"[CommandCore Fuzzer] SUCCESS: %zu fuzz cycles completed cleanly with 0 crashes!\n", ITERATIONS);
    return 0;
}
