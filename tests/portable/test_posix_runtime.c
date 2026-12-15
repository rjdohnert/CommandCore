/*
 * Native, platform-neutral tests for CommandCore's POSIX runtime state.
 */

#include "cmdc_posix_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

static int s_Failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        s_Failures++; \
    } \
} while (0)

static bool VisitVariable(const wchar_t *name, const wchar_t *value,
                          bool exported, void *context) {
    int *visits = (int *)context;
    (*visits)++;
    CHECK(wcslen(name) > 0);
    CHECK(value != NULL);
    CHECK(wcscmp(name, L"LOCAL") != 0 || exported);
    CHECK(wcscmp(name, L"PATHISH") != 0 || exported);
    return true;
}

static bool VisitExportedOverride(const wchar_t *name, const wchar_t *value,
                                  bool exported, void *context) {
    int *visits = (int *)context;
    CHECK(exported);
    CHECK(wcscmp(name, L"REMOVED") == 0 ||
          wcscmp(name, L"PATHISH") == 0 || value != NULL);
    (*visits)++;
    return true;
}

static void TestVariables(void) {
    CmdcPosixVariables *variables = CmdcPosixVariablesCreate();
    CHECK(variables != NULL);
    if (!variables) return;

    CHECK(CmdcPosixVariablesSet(variables, L"LOCAL", L"one", false));
    CHECK(CmdcPosixVariablesExists(variables, L"LOCAL"));
    CHECK(wcscmp(CmdcPosixVariablesGet(variables, L"LOCAL"), L"one") == 0);
    CHECK(!CmdcPosixVariablesIsExported(variables, L"LOCAL"));
    CHECK(CmdcPosixVariablesSet(variables, L"LOCAL", L"two", false));
    CHECK(wcscmp(CmdcPosixVariablesGet(variables, L"LOCAL"), L"two") == 0);
    CHECK(CmdcPosixVariablesSet(variables, L"PATHISH", L"", true));
    CHECK(CmdcPosixVariablesIsExported(variables, L"PATHISH"));
    CmdcPosixVariablesExport(variables, L"LOCAL");
    CHECK(CmdcPosixVariablesIsExported(variables, L"LOCAL"));
    CHECK(!CmdcPosixVariablesSet(variables, L"BAD=NAME", L"x", false));
    CHECK(!CmdcPosixVariablesExists(variables, L"bad"));

    CmdcPosixVariables *copy = CmdcPosixVariablesClone(variables);
    CHECK(copy != NULL);
    if (copy) {
        CHECK(CmdcPosixVariablesSharedCount(variables) == 2);
        CHECK(CmdcPosixVariablesSharedCount(copy) == 2);
        CHECK(CmdcPosixVariablesIsExported(copy, L"PATHISH"));
        CHECK(wcscmp(CmdcPosixVariablesGet(copy, L"LOCAL"), L"two") == 0);
        CmdcPosixVariablesUnset(copy, L"PATHISH");
        CHECK(CmdcPosixVariablesSharedCount(variables) == 1);
        CHECK(CmdcPosixVariablesSharedCount(copy) == 1);
        CHECK(CmdcPosixVariablesExists(copy, L"PATHISH") == false);
        CHECK(CmdcPosixVariablesIsTracked(copy, L"PATHISH"));
        CHECK(CmdcPosixVariablesExists(variables, L"PATHISH"));
        CHECK(CmdcPosixVariablesSet(copy, L"REMOVED", L"value", false));
        CmdcPosixVariablesUnset(copy, L"REMOVED");
        int overrides = 0;
        CHECK(CmdcPosixVariablesVisitOverrides(copy, VisitExportedOverride,
                                               &overrides));
        CHECK(overrides == 3);
        CmdcPosixVariablesDestroy(copy);
    }
    int visits = 0;
    CHECK(CmdcPosixVariablesVisit(variables, VisitVariable, &visits));
    CHECK(visits == 2);
    CmdcPosixVariablesDestroy(variables);
}

static void TestArguments(void) {
    CmdcPosixArgv *argv = CmdcPosixArgvCreate();
    CHECK(argv != NULL);
    if (!argv) return;

    CHECK(CmdcPosixArgvPush(argv, L"script.sh"));
    CHECK(CmdcPosixArgvPush(argv, L"one"));
    CHECK(CmdcPosixArgvPush(argv, L"two words"));
    CHECK(CmdcPosixArgvPush(argv, L"three"));
    CHECK(CmdcPosixArgvCount(argv) == 4);
    CHECK(CmdcPosixArgvPositionalCount(argv) == 3);
    CHECK(wcscmp(CmdcPosixArgvGet(argv, 0), L"script.sh") == 0);
    CHECK(wcscmp(CmdcPosixArgvData(argv)[0], L"script.sh") == 0);
    CHECK(CmdcPosixArgvData(argv)[CmdcPosixArgvCount(argv)] == NULL);
    CHECK(CmdcPosixArgvSet(argv, 2, L"two"));
    CHECK(!CmdcPosixArgvSet(argv, 9, L"missing"));
    CHECK(CmdcPosixArgvShiftPositional(argv, 1));
    CHECK(!CmdcPosixArgvShiftPositional(argv, 99));
    CHECK(CmdcPosixArgvPositionalCount(argv) == 2);

    wchar_t joined[64];
    CHECK(CmdcPosixArgvJoin(argv, 1, L"|", joined,
                            sizeof(joined) / sizeof(joined[0])));
    CHECK(wcscmp(joined, L"two|three") == 0);
    CHECK(!CmdcPosixArgvJoin(argv, 1, L" ", joined, 4));
    CHECK(joined[0] == L'\0');
    CmdcPosixArgv *copy = CmdcPosixArgvClone(argv);
    CHECK(copy != NULL);
    if (copy) {
        CHECK(wcscmp(CmdcPosixArgvGet(copy, 0), L"script.sh") == 0);
        CHECK(CmdcPosixArgvShiftPositional(copy, 2));
        CHECK(CmdcPosixArgvPositionalCount(copy) == 0);
        CmdcPosixArgvDestroy(copy);
    }
    CmdcPosixArgvClear(argv);
    CHECK(CmdcPosixArgvCount(argv) == 0);
    CHECK(CmdcPosixArgvData(argv)[0] == NULL);
    CmdcPosixArgvDestroy(argv);
}

static void TestCommandArgumentTransport(void) {
    CmdcPosixArgv *argv = CmdcPosixArgvFromCommandLine(
        L"printf \"two words\" '' plain\\ value 'single quoted' C:\\Temp \"C:\\\\\"");
    CHECK(argv != NULL);
    if (!argv) return;
    CHECK(CmdcPosixArgvCount(argv) == 7);
    CHECK(wcscmp(CmdcPosixArgvGet(argv, 0), L"printf") == 0);
    CHECK(wcscmp(CmdcPosixArgvGet(argv, 1), L"two words") == 0);
    CHECK(wcscmp(CmdcPosixArgvGet(argv, 2), L"") == 0);
    CHECK(wcscmp(CmdcPosixArgvGet(argv, 3), L"plain value") == 0);
    CHECK(wcscmp(CmdcPosixArgvGet(argv, 4), L"single quoted") == 0);
    CHECK(wcscmp(CmdcPosixArgvGet(argv, 5), L"C:\\Temp") == 0);
    CHECK(wcscmp(CmdcPosixArgvGet(argv, 6), L"C:\\") == 0);

    wchar_t commandLine[256] = {0};
    CHECK(CmdcPosixArgvToCommandLine(argv, commandLine,
                                     sizeof(commandLine) /
                                         sizeof(commandLine[0])));
    CmdcPosixArgv *roundTrip =
        CmdcPosixArgvFromCommandLine(commandLine);
    CHECK(roundTrip != NULL);
    if (roundTrip) {
        CHECK(CmdcPosixArgvCount(roundTrip) == CmdcPosixArgvCount(argv));
        for (size_t i = 0; i < CmdcPosixArgvCount(argv); i++) {
            CHECK(wcscmp(CmdcPosixArgvGet(roundTrip, i),
                         CmdcPosixArgvGet(argv, i)) == 0);
        }
        CmdcPosixArgvDestroy(roundTrip);
    }
    CmdcPosixArgvDestroy(argv);

    CHECK(CmdcPosixArgvFromCommandLine(L"echo \"unterminated") == NULL);
}

static void BenchmarkCommandArgumentTransport(void) {
    const wchar_t *command =
        L"printf '%s\\n' \"one two\" three four five six";
    const int iterations = 10000;
    clock_t start = clock();
    for (int i = 0; i < iterations; i++) {
        CmdcPosixArgv *argv = CmdcPosixArgvFromCommandLine(command);
        if (!argv) {
            CHECK(false);
            break;
        }
        CHECK(CmdcPosixArgvCount(argv) == 7);
        CmdcPosixArgvDestroy(argv);
    }
    clock_t elapsed = clock() - start;
    printf("argv transport benchmark: %d parses in %.3fs\n", iterations,
           (double)elapsed / CLOCKS_PER_SEC);
}

static void TestDescriptorInvalidInputs(void) {
    CmdcPosixDescriptors *descriptors = CmdcPosixDescriptorsCreate();
    CHECK(descriptors != NULL);
    if (!descriptors) return;
    CHECK(CmdcPosixDescriptorsCrtFd(descriptors, -1) == -1);
    CHECK(CmdcPosixDescriptorsWin32Handle(descriptors, 3) == 0);
    CHECK(!CmdcPosixDescriptorsRedirectFile(descriptors, 3, L"NUL", false));
    CHECK(!CmdcPosixDescriptorsDuplicate(descriptors, 1, 3));
    CHECK(!CmdcPosixDescriptorsAttachWin32(descriptors, 1, 0));
    CmdcPosixDescriptorsDestroy(descriptors);
}

#ifdef _WIN32
static void TestDescriptorApplyRestore(void) {
    const wchar_t *path = L"cmdc_descriptor_transport_test.txt";
    _wremove(path);
    CmdcPosixDescriptors *descriptors = CmdcPosixDescriptorsCreate();
    CHECK(descriptors != NULL);
    if (!descriptors) return;
    CHECK(CmdcPosixDescriptorsRedirectFile(descriptors, 1, path, false));
    CHECK(CmdcPosixDescriptorsDuplicate(descriptors, 2, 1));
    CHECK(CmdcPosixDescriptorsApply(descriptors));
    fputs("stdout\n", stdout);
    fputs("stderr\n", stderr);
    CHECK(CmdcPosixDescriptorsRestore(descriptors));
    CmdcPosixDescriptorsDestroy(descriptors);

    FILE *stream = NULL;
    CHECK(_wfopen_s(&stream, path, L"r") == 0);
    if (stream) {
        char first[32] = {0};
        char second[32] = {0};
        CHECK(fgets(first, 32, stream) != NULL);
        CHECK(fgets(second, 32, stream) != NULL);
        CHECK((strncmp(first, "stdout", 6) == 0 &&
               strncmp(second, "stderr", 6) == 0) ||
              (strncmp(first, "stderr", 6) == 0 &&
               strncmp(second, "stdout", 6) == 0));
        fclose(stream);
    }
    CHECK(_wremove(path) == 0);
}
#endif

static void TestContextSnapshot(void) {
    CmdcPosixContext *context = CmdcPosixContextCreate(L"tool");
    CHECK(context != NULL);
    if (!context) return;
    CHECK(CmdcPosixVariablesSet(context->variables, L"A", L"before", true));
    CHECK(CmdcPosixArgvPush(context->arguments, L"first"));
    context->isPosix = true;
    context->errexit = true;
    context->lastStatus = 7;
    CHECK(CmdcPosixContextSetCwd(context, L"C:\\before"));
    CHECK(CmdcPosixContextSetTrap(context, CMDC_POSIX_TRAP_EXIT,
                                  L"echo exiting"));
    CHECK(CmdcPosixContextSetTrap(context, CMDC_POSIX_TRAP_ERR,
                                  L"echo failed"));

    CmdcPosixContextSnapshot *snapshot = CmdcPosixContextSave(context);
    CHECK(snapshot != NULL);
    if (snapshot) {
        CHECK(CmdcPosixVariablesSet(context->variables, L"A", L"after", false));
        CHECK(CmdcPosixVariablesSet(context->variables, L"NEW", L"value", false));
        CHECK(CmdcPosixArgvShiftPositional(context->arguments, 1));
        context->isPosix = false;
        context->xtrace = true;
        context->lastStatus = 99;
        CHECK(CmdcPosixContextSetCwd(context, L"C:\\after"));
        CHECK(CmdcPosixContextSetTrap(context, CMDC_POSIX_TRAP_EXIT,
                                      L"changed"));
        CHECK(CmdcPosixContextSetTrap(context, CMDC_POSIX_TRAP_ERR, NULL));

        CHECK(CmdcPosixContextRestore(context, snapshot));
        CHECK(wcscmp(CmdcPosixVariablesGet(context->variables, L"A"),
                     L"before") == 0);
        CHECK(CmdcPosixVariablesIsExported(context->variables, L"A"));
        CHECK(!CmdcPosixVariablesExists(context->variables, L"NEW"));
        CHECK(CmdcPosixArgvPositionalCount(context->arguments) == 1);
        CHECK(context->isPosix);
        CHECK(context->errexit);
        CHECK(!context->xtrace);
        CHECK(context->lastStatus == 7);
        CHECK(wcscmp(CmdcPosixContextGetCwd(context), L"C:\\before") == 0);
        CHECK(wcscmp(CmdcPosixContextGetTrap(context,
                                              CMDC_POSIX_TRAP_EXIT),
                     L"echo exiting") == 0);
        CHECK(wcscmp(CmdcPosixContextGetTrap(context,
                                              CMDC_POSIX_TRAP_ERR),
                     L"echo failed") == 0);
        CHECK(CmdcPosixContextGetTrap(context, CMDC_POSIX_TRAP_INT) == NULL);
        CmdcPosixContextSnapshotDestroy(snapshot);
    }
    CmdcPosixContextDestroy(context);
}

static void BenchmarkSnapshots(void) {
    CmdcPosixContext *context = CmdcPosixContextCreate(L"benchmark");
    if (!context) {
        CHECK(false);
        return;
    }
    wchar_t name[32];
    wchar_t value[48];
    for (size_t i = 0; i < 256; i++) {
        swprintf(name, sizeof(name) / sizeof(name[0]), L"V%03zu", i);
        swprintf(value, sizeof(value) / sizeof(value[0]), L"value-%03zu", i);
        CHECK(CmdcPosixVariablesSet(context->variables, name, value,
                                    (i & 1) == 0));
    }
    CHECK(CmdcPosixContextSetCwd(context, L"C:\\benchmark"));
    const int iterations = 10000;
    clock_t start = clock();
    for (int i = 0; i < iterations; i++) {
        CmdcPosixContextSnapshot *snapshot =
            CmdcPosixContextSave(context);
        if (!snapshot) {
            CHECK(false);
            break;
        }
        CmdcPosixContextSnapshotDestroy(snapshot);
    }
    clock_t elapsed = clock() - start;
    printf("COW shell snapshot benchmark: %d snapshots in %.3fs\n",
           iterations, (double)elapsed / CLOCKS_PER_SEC);
    CmdcPosixContextDestroy(context);
}

int main(void) {
    TestVariables();
    TestArguments();
    TestCommandArgumentTransport();
    BenchmarkCommandArgumentTransport();
    BenchmarkSnapshots();
    TestDescriptorInvalidInputs();
#ifdef _WIN32
    TestDescriptorApplyRestore();
#endif
    TestContextSnapshot();
    if (s_Failures != 0) {
        fprintf(stderr, "%d portable POSIX runtime test(s) failed\n",
                s_Failures);
        return EXIT_FAILURE;
    }
    puts("portable POSIX runtime tests passed");
    return EXIT_SUCCESS;
}
