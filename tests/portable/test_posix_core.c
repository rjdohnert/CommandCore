/*
 * Native, platform-neutral tests for CommandCore's POSIX lexical core.
 */

#include "cmdc_posix_portable.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_Failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        s_Failures++; \
    } \
} while (0)

static int TestGlob(void *context, const wchar_t *pattern,
                    CmdcPosixWordSink emit, void *emitContext) {
    const wchar_t *expected = (const wchar_t *)context;
    CHECK(wcscmp(pattern, L"*.txt") == 0 || wcscmp(pattern, L"dir/?") == 0);
    if (!emit(emitContext, expected)) return -1;
    return 1;
}

static void TestTokenReader(void) {
    wchar_t input[] = L"  alpha 'two words' \"C:\\Program Files\" tail\\ value";
    wchar_t *cursor = input;
    wchar_t token[128];

    CHECK(CmdcPosixReadToken(&cursor, token, sizeof(token) / sizeof(token[0]), true));
    CHECK(wcscmp(token, L"alpha") == 0);
    CHECK(CmdcPosixReadToken(&cursor, token, sizeof(token) / sizeof(token[0]), true));
    CHECK(wcscmp(token, L"two words") == 0);
    CHECK(CmdcPosixReadToken(&cursor, token, sizeof(token) / sizeof(token[0]), false));
    CHECK(wcscmp(token, L"\"C:\\Program Files\"") == 0);
    CHECK(CmdcPosixReadToken(&cursor, token, sizeof(token) / sizeof(token[0]), true));
    CHECK(wcscmp(token, L"tail value") == 0);
    CHECK(!CmdcPosixReadToken(&cursor, token, sizeof(token) / sizeof(token[0]), true));

    wchar_t empty[] = L"\"\" x";
    cursor = empty;
    CHECK(CmdcPosixReadToken(&cursor, token,
                             sizeof(token) / sizeof(token[0]), true));
    CHECK(wcscmp(token, L"") == 0);

    wchar_t truncated[] = L"abcdef";
    cursor = truncated;
    CHECK(CmdcPosixReadToken(&cursor, token, 4, true));
    CHECK(wcscmp(token, L"abc") == 0);
}

static void TestWildcard(void) {
    CHECK(!CmdcPosixMatchWildcard(L"*.txt", L"notes.TXT"));
    CHECK(CmdcPosixMatchWildcard(L"*.txt", L"notes.txt"));
    CHECK(CmdcPosixMatchWildcard(L"a?c", L"abc"));
    CHECK(!CmdcPosixMatchWildcard(L"[a-c].log", L"B.log"));
    CHECK(CmdcPosixMatchWildcard(L"[a-c].log", L"b.log"));
    CHECK(CmdcPosixMatchWildcard(L"[!0-9]*", L"name"));
    CHECK(!CmdcPosixMatchWildcard(L"[!0-9]*", L"1name"));
    CHECK(!CmdcPosixMatchWildcard(L"*.txt", L"notes.bin"));
    CHECK(CmdcPosixMatchWildcard(L"foo*", L"foo"));
    CHECK(!CmdcPosixMatchWildcard(L"foo[", L"foo"));
}

static void CheckExpansion(const wchar_t *source, const wchar_t *ifs,
                            CmdcPosixGlob glob, void *globContext,
                            bool expectedSuccess, const wchar_t *expected) {
    wchar_t output[512];
    bool success = CmdcPosixExpandWords(source, output,
                                        sizeof(output) / sizeof(output[0]),
                                        ifs, glob, globContext);
    CHECK(success == expectedSuccess);
    if (expected && wcscmp(output, expected) != 0) {
        fwprintf(stderr, L"expected: %ls\nactual:   %ls\n", expected, output);
        s_Failures++;
    }
}

static void TestWordExpansion(void) {
    CheckExpansion(L"one 'two words' \"\" a\\ b",
                   NULL, NULL, NULL, true,
                   L"one \"two words\" \"\" \"a b\"");
    CheckExpansion(L"NAME=a b OTHER=c", NULL, NULL, NULL, true,
                   L"NAME=a b OTHER=c");
    CheckExpansion(L"NAME=a:b command", L":", NULL, NULL, true,
                   L"NAME=a:b command");
    CheckExpansion(L"one,two,three", L",", NULL, NULL, true,
                   L"one two three");
    CheckExpansion(L"'missing quote", NULL, NULL, NULL, false, NULL);
    CheckExpansion(L"*.txt tail", NULL, TestGlob,
                   (void *)L"two words.txt", true,
                   L"\"two words.txt\" tail");
    CheckExpansion(L"dir/?", NULL, TestGlob, (void *)L"dir/a", true,
                   L"dir/a");
    CheckExpansion(L"\\*.txt", NULL, TestGlob, NULL, true, L"\"*.txt\"");
    CheckExpansion(L"\"a;b\" 'x|y' c\\<d", NULL, NULL, NULL, true,
                   L"\"a;b\" \"x|y\" \"c<d\"");
    CheckExpansion(L"\"\"", NULL, NULL, NULL, true, L"\"\"");
    CheckExpansion(L"before \"\xFDD0\" after", NULL, NULL, NULL, true,
                   L"before after");
    CheckExpansion(L"\"prefix\xFDD0""suffix\"", NULL, NULL, NULL, true,
                   L"prefixsuffix");
}

int main(void) {
    TestTokenReader();
    TestWildcard();
    TestWordExpansion();
    if (s_Failures != 0) {
        fprintf(stderr, "%d portable POSIX core test(s) failed\n", s_Failures);
        return EXIT_FAILURE;
    }
    puts("portable POSIX core tests passed");
    return EXIT_SUCCESS;
}
