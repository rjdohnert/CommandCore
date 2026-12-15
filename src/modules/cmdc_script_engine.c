/*
 * CommandCore (cmdc)
 * Module: cmdc_script_engine.c - Batch/POSIX Scripting, Variable Expansion & Flow Control
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_script_engine.h"
#include "cmdc_core_utils.h"
#include "cmdc_posix_runtime.h"
#include "cmdc_cedit.h"
#include "cmdc_dispatcher.h"
#include <sddl.h>

static bool g_VerifyOn = false;
static bool g_BreakOn = true;

static void FormatFloatResult(double val, int precision, wchar_t *out, size_t outSize);

static CmdcPosixVariables *s_ShellVariables = NULL;
static int s_SourceExecutionDepth = 0;

static CmdcPosixVariables *ShellVariables(void) {
    if (!s_ShellVariables) s_ShellVariables = CmdcPosixVariablesCreate();
    return s_ShellVariables;
}

static wchar_t *DuplicateShellString(const wchar_t *value) {
    if (!value) return NULL;
    size_t length = wcslen(value);
    if (length == (size_t)-1 || length > (SIZE_MAX / sizeof(*value)) - 1) {
        return NULL;
    }
    wchar_t *copy = (wchar_t *)malloc((length + 1) * sizeof(*copy));
    if (!copy) return NULL;
    memcpy(copy, value, (length + 1) * sizeof(*copy));
    return copy;
}

static bool ShellEnvironmentHas(const wchar_t *name) {
    SetLastError(0);
    DWORD length = GetEnvironmentVariableW(name, NULL, 0);
    return length > 0 || GetLastError() != ERROR_ENVVAR_NOT_FOUND;
}

bool ShellVariableExists(const wchar_t *name) {
    if (!name || !*name) return false;
    if (s_ShellVariables &&
        CmdcPosixVariablesIsTracked(s_ShellVariables, name)) {
        return CmdcPosixVariablesExists(s_ShellVariables, name);
    }
    return ShellEnvironmentHas(name);
}

bool ShellVariableIsExported(const wchar_t *name) {
    if (!name || !*name) return false;
    if (s_ShellVariables &&
        CmdcPosixVariablesIsTracked(s_ShellVariables, name)) {
        return CmdcPosixVariablesIsExported(s_ShellVariables, name);
    }
    return ShellEnvironmentHas(name);
}

bool ShellGetVariable(const wchar_t *name, wchar_t *outValue, size_t outSize) {
    if (!name || !*name || !outValue || outSize == 0) return false;
    outValue[0] = L'\0';
    if (s_ShellVariables &&
        CmdcPosixVariablesIsTracked(s_ShellVariables, name)) {
        const wchar_t *value =
            CmdcPosixVariablesGet(s_ShellVariables, name);
        if (!value) return false;
        wcsncpy_s(outValue, outSize, value, _TRUNCATE);
        return true;
    }
    SetLastError(0);
    DWORD len = GetEnvironmentVariableW(name, outValue, (DWORD)outSize);
    return len > 0 || (len == 0 && GetLastError() == ERROR_SUCCESS);
}

bool ShellSetVariable(const wchar_t *name, const wchar_t *value, bool forceExport) {
    if (!name || !*name) return false;
    CmdcPosixVariables *variables = ShellVariables();
    bool inheritedExport = !CmdcPosixVariablesIsTracked(variables, name) &&
                           ShellEnvironmentHas(name);
    return variables != NULL &&
           CmdcPosixVariablesSet(variables, name, value,
                                 forceExport || inheritedExport);
}

void ShellMarkExported(const wchar_t *name) {
    if (!name || !*name) return;
    CmdcPosixVariables *variables = ShellVariables();
    if (!variables) return;
    if (!CmdcPosixVariablesExists(variables, name)) {
        wchar_t value[MAX_CMD_LEN] = {0};
        if (!ShellGetVariable(name, value, _countof(value))) return;
        if (!ShellSetVariable(name, value, true)) return;
    } else {
        CmdcPosixVariablesExport(variables, name);
    }
}

void ShellUnsetVariable(const wchar_t *name) {
    if (!name || !*name) return;
    CmdcPosixVariables *variables = ShellVariables();
    bool exported = variables &&
                    CmdcPosixVariablesIsTracked(variables, name)
        ? CmdcPosixVariablesIsExported(variables, name)
        : ShellEnvironmentHas(name);
    if (variables) {
        CmdcPosixVariablesUnsetWithExport(variables, name, exported);
    }
}

static bool StoreScriptVariable(const wchar_t *name, const wchar_t *value) {
    if (g_CurrentScript && g_CurrentScript->active &&
        g_CurrentScript->isPosix) {
        return ShellSetVariable(name, value, false);
    }
    return SetEnvironmentVariableW(name, value) != 0;
}

static void RemoveScriptVariable(const wchar_t *name) {
    if (g_CurrentScript && g_CurrentScript->active &&
        g_CurrentScript->isPosix) {
        ShellUnsetVariable(name);
    } else {
        SetEnvironmentVariableW(name, NULL);
    }
}

static bool ReadScriptVariable(const wchar_t *name, wchar_t *value,
                               size_t valueCapacity) {
    if (g_CurrentScript && g_CurrentScript->active &&
        g_CurrentScript->isPosix) {
        return ShellGetVariable(name, value, valueCapacity);
    }
    SetLastError(0);
    DWORD length = GetEnvironmentVariableW(name, value, (DWORD)valueCapacity);
    return length > 0 || (length == 0 && GetLastError() == ERROR_SUCCESS);
}

typedef struct ShellStateSnapshot {
    CmdcPosixVariables *variables;
    wchar_t *stateText;
    wchar_t *directory;
    wchar_t *trapExit;
    wchar_t *trapInt;
    wchar_t *trapErr;
    bool hasScriptState;
    bool isPosix;
    bool errexit;
    bool xtrace;
    bool nounset;
    bool pipefail;
    bool delayedExpansion;
} ShellStateSnapshot;

static void DestroyShellStateSnapshot(ShellStateSnapshot *snapshot) {
    if (!snapshot) return;
    CmdcPosixVariablesDestroy(snapshot->variables);
    free(snapshot->stateText);
    free(snapshot);
}

void *ShellSaveVariableState(void) {
    ShellStateSnapshot *snapshot = (ShellStateSnapshot *)calloc(1, sizeof(*snapshot));
    if (!snapshot) return NULL;
    if (s_ShellVariables) {
        snapshot->variables = CmdcPosixVariablesClone(s_ShellVariables);
        if (!snapshot->variables) {
            DestroyShellStateSnapshot(snapshot);
            return NULL;
        }
    }
    DWORD directoryLength = GetCurrentDirectoryW(0, NULL);
    bool hasScriptState =
        g_CurrentScript && g_CurrentScript->active;
    size_t trapExitLength = hasScriptState
        ? wcslen(g_CurrentScript->trapExitCmd) + 1 : 0;
    size_t trapIntLength = hasScriptState
        ? wcslen(g_CurrentScript->trapIntCmd) + 1 : 0;
    size_t trapErrLength = hasScriptState
        ? wcslen(g_CurrentScript->trapErrCmd) + 1 : 0;
    size_t stateCharacters = (size_t)directoryLength +
                             trapExitLength + trapIntLength + trapErrLength;
    if (stateCharacters > (size_t)-1 / sizeof(wchar_t)) {
        DestroyShellStateSnapshot(snapshot);
        return NULL;
    }
    if (stateCharacters) {
        snapshot->stateText =
            (wchar_t *)malloc(stateCharacters * sizeof(wchar_t));
        if (!snapshot->stateText) {
            DestroyShellStateSnapshot(snapshot);
            return NULL;
        }
    }
    wchar_t *cursor = snapshot->stateText;
    if (directoryLength) {
        snapshot->directory = cursor;
        if (!GetCurrentDirectoryW(directoryLength, snapshot->directory)) {
            DestroyShellStateSnapshot(snapshot);
            return NULL;
        }
        cursor += directoryLength;
    }
    if (hasScriptState) {
        snapshot->hasScriptState = true;
        snapshot->isPosix = g_CurrentScript->isPosix;
        snapshot->errexit = g_CurrentScript->errexit;
        snapshot->xtrace = g_CurrentScript->xtrace;
        snapshot->nounset = g_CurrentScript->nounset;
        snapshot->pipefail = g_CurrentScript->pipefail;
        snapshot->trapExit = cursor;
        memcpy(cursor, g_CurrentScript->trapExitCmd,
               trapExitLength * sizeof(*cursor));
        cursor += trapExitLength;
        snapshot->trapInt = cursor;
        memcpy(cursor, g_CurrentScript->trapIntCmd,
               trapIntLength * sizeof(*cursor));
        cursor += trapIntLength;
        snapshot->trapErr = cursor;
        memcpy(cursor, g_CurrentScript->trapErrCmd,
               trapErrLength * sizeof(*cursor));
    }
    snapshot->delayedExpansion = g_DelayedExpansion;
    return snapshot;
}

void ShellRestoreVariableState(void *savedState) {
    if (!savedState) return;
    ShellStateSnapshot *snapshot = (ShellStateSnapshot *)savedState;
    CmdcPosixVariablesDestroy(s_ShellVariables);
    s_ShellVariables = snapshot->variables;
    snapshot->variables = NULL;
    if (snapshot->directory) SetCurrentDirectoryW(snapshot->directory);
    g_DelayedExpansion = snapshot->delayedExpansion;
    if (snapshot->hasScriptState && g_CurrentScript && g_CurrentScript->active) {
        g_CurrentScript->isPosix = snapshot->isPosix;
        g_CurrentScript->errexit = snapshot->errexit;
        g_CurrentScript->xtrace = snapshot->xtrace;
        g_CurrentScript->nounset = snapshot->nounset;
        g_CurrentScript->pipefail = snapshot->pipefail;
        wcscpy_s(g_CurrentScript->trapExitCmd,
                 _countof(g_CurrentScript->trapExitCmd), snapshot->trapExit);
        wcscpy_s(g_CurrentScript->trapIntCmd,
                 _countof(g_CurrentScript->trapIntCmd), snapshot->trapInt);
        wcscpy_s(g_CurrentScript->trapErrCmd,
                 _countof(g_CurrentScript->trapErrCmd), snapshot->trapErr);
    }
    DestroyShellStateSnapshot(snapshot);
}

typedef struct ShellEnvironmentBuilder {
    wchar_t **entries;
    size_t count;
    size_t capacity;
    bool failed;
} ShellEnvironmentBuilder;

static const wchar_t *ShellEnvironmentEntryNameEnd(const wchar_t *entry) {
    if (*entry == L'=') return wcschr(entry + 1, L'=');
    return wcschr(entry, L'=');
}

static bool ShellEnvironmentNamesEqual(const wchar_t *entry,
                                       const wchar_t *name) {
    const wchar_t *end = ShellEnvironmentEntryNameEnd(entry);
    if (!end) return false;
    size_t nameLength = wcslen(name);
    return (size_t)(end - entry) == nameLength &&
           _wcsnicmp(entry, name, nameLength) == 0;
}

static bool ShellEnvironmentReserve(ShellEnvironmentBuilder *builder,
                                    size_t needed) {
    if (needed <= builder->capacity) return true;
    size_t capacity = builder->capacity ? builder->capacity : 32;
    while (capacity < needed) {
        if (capacity > (size_t)-1 / 2) return false;
        capacity *= 2;
    }
    if (capacity > (size_t)-1 / sizeof(*builder->entries)) return false;
    wchar_t **entries = (wchar_t **)realloc(
        builder->entries, capacity * sizeof(*entries));
    if (!entries) return false;
    builder->entries = entries;
    builder->capacity = capacity;
    return true;
}

static bool AddShellEnvironmentOverride(const wchar_t *name,
                                        const wchar_t *value,
                                        bool exported,
                                        void *context) {
    ShellEnvironmentBuilder *builder =
        (ShellEnvironmentBuilder *)context;
    if (!exported || builder->failed) return !builder->failed;

    size_t match = builder->count;
    for (size_t i = 0; i < builder->count; i++) {
        if (ShellEnvironmentNamesEqual(builder->entries[i], name)) {
            match = i;
            break;
        }
    }
    if (!value) {
        if (match < builder->count) {
            free(builder->entries[match]);
            builder->count--;
            if (match < builder->count) {
                memmove(&builder->entries[match],
                        &builder->entries[match + 1],
                        (builder->count - match) *
                            sizeof(*builder->entries));
            }
        }
        return true;
    }

    size_t nameLength = wcslen(name);
    size_t valueLength = wcslen(value);
    if (nameLength > (SIZE_MAX / sizeof(wchar_t)) - valueLength - 2) {
        builder->failed = true;
        return false;
    }
    wchar_t *entry = (wchar_t *)malloc(
        (nameLength + valueLength + 2) * sizeof(*entry));
    if (!entry) {
        builder->failed = true;
        return false;
    }
    memcpy(entry, name, nameLength * sizeof(*entry));
    entry[nameLength] = L'=';
    memcpy(entry + nameLength + 1, value,
           (valueLength + 1) * sizeof(*entry));
    if (match < builder->count) {
        free(builder->entries[match]);
        builder->entries[match] = entry;
    } else if (ShellEnvironmentReserve(builder, builder->count + 1)) {
        builder->entries[builder->count++] = entry;
    } else {
        free(entry);
        builder->failed = true;
        return false;
    }
    return true;
}

static int CompareEnvironmentEntries(const void *left, const void *right) {
    const wchar_t *a = *(const wchar_t *const *)left;
    const wchar_t *b = *(const wchar_t *const *)right;
    return _wcsicmp(a, b);
}

LPWCH ShellCreateProcessEnvironment(void) {
    ShellEnvironmentBuilder builder = {0};
    LPWCH source = GetEnvironmentStringsW();
    if (!source) return NULL;
    for (LPWCH entry = source; *entry; entry += wcslen(entry) + 1) {
        wchar_t *copy = DuplicateShellString(entry);
        if (!copy || !ShellEnvironmentReserve(&builder, builder.count + 1)) {
            free(copy);
            builder.failed = true;
            break;
        }
        builder.entries[builder.count++] = copy;
    }
    FreeEnvironmentStringsW(source);
    if (!builder.failed && s_ShellVariables) {
        CmdcPosixVariablesVisitOverrides(
            s_ShellVariables, AddShellEnvironmentOverride, &builder);
    }
    if (builder.failed) {
        for (size_t i = 0; i < builder.count; i++) {
            free(builder.entries[i]);
        }
        free(builder.entries);
        return NULL;
    }

    qsort(builder.entries, builder.count, sizeof(*builder.entries),
          CompareEnvironmentEntries);
    size_t characters = 1;
    for (size_t i = 0; i < builder.count; i++) {
        size_t length = wcslen(builder.entries[i]) + 1;
        if (characters > (size_t)-1 - length) {
            builder.failed = true;
            break;
        }
        characters += length;
    }
    if (builder.failed ||
        characters > (size_t)-1 / sizeof(wchar_t)) {
        for (size_t i = 0; i < builder.count; i++) free(builder.entries[i]);
        free(builder.entries);
        return NULL;
    }
    LPWCH block = (LPWCH)malloc(characters * sizeof(*block));
    if (block) {
        wchar_t *cursor = block;
        for (size_t i = 0; i < builder.count; i++) {
            size_t length = wcslen(builder.entries[i]) + 1;
            memcpy(cursor, builder.entries[i], length * sizeof(*cursor));
            cursor += length;
        }
        *cursor = L'\0';
    }
    for (size_t i = 0; i < builder.count; i++) free(builder.entries[i]);
    free(builder.entries);
    return block;
}

void ShellDestroyProcessEnvironment(LPWCH environment) {
    free(environment);
}

static bool CaptureCommandOutputToFile(const wchar_t *subCmd, wchar_t *outTempFile, size_t maxPathLen) {
    (void)maxPathLen;
    wchar_t tempDir[MAX_PATH_LEN] = {0};
    if (!GetTempPathW(_countof(tempDir), tempDir)) wcscpy_s(tempDir, _countof(tempDir), L".\\");
    if (!GetTempFileNameW(tempDir, L"cms", 0, outTempFile)) return false;

    int outFd = -1;
    if (_wsopen_s(&outFd, outTempFile, _O_WRONLY | _O_CREAT | _O_TRUNC | _O_TEXT, _SH_DENYRW, _S_IREAD | _S_IWRITE) == 0 && outFd >= 0) {
        fflush(stdout);
        int savedStdout = _dup(_fileno(stdout));
        if (savedStdout < 0) {
            _close(outFd);
            DeleteFileW(outTempFile);
            return false;
        }
        HANDLE savedOutHandle = GetStdHandle(STD_OUTPUT_HANDLE);
        _dup2(outFd, _fileno(stdout));
        _close(outFd);
        SetStdHandle(STD_OUTPUT_HANDLE, (HANDLE)_get_osfhandle(_fileno(stdout)));

        wchar_t cmdCopy[MAX_CMD_LEN] = {0};
        wcscpy_s(cmdCopy, MAX_CMD_LEN, subCmd);
        void *shellState = ShellSaveVariableState();
        wchar_t savedDirectory[MAX_PATH_LEN] = {0};
        GetCurrentDirectoryW(_countof(savedDirectory), savedDirectory);
        ExecuteCommand(cmdCopy);
        if (savedDirectory[0]) SetCurrentDirectoryW(savedDirectory);
        ShellRestoreVariableState(shellState);

        fflush(stdout);
        _dup2(savedStdout, _fileno(stdout));
        _close(savedStdout);
        SetStdHandle(STD_OUTPUT_HANDLE, savedOutHandle);
        clearerr(stdout);
        return true;
    }
    DeleteFileW(outTempFile);
    return false;
}

/* ========================================================================= */
/* PROCESS SUBSTITUTION VIA ANONYMOUS WIN32 NAMED PIPES                      */
/* Syntax: <(command) -> streams stdout through \\.\pipe\cmdc_procsub_*      */
/* ========================================================================= */

typedef struct ProcessSubstInfo {
    HANDLE hPipe;
    HANDLE hThread;
    wchar_t pipeName[MAX_PATH_LEN];
    char *outputBuffer;
    DWORD outputSize;
    PSECURITY_DESCRIPTOR pSd;
} ProcessSubstInfo;

#define MAX_PROC_SUBS 16
static ProcessSubstInfo s_ActiveProcSubs[MAX_PROC_SUBS];
static size_t s_ActiveProcSubCount = 0;
static volatile LONG s_ProcSubSeq = 0;

static DWORD WINAPI ProcSubServerThread(LPVOID param) {
    ProcessSubstInfo *info = (ProcessSubstInfo *)param;
    if (!info || info->hPipe == INVALID_HANDLE_VALUE) return 0;

    OVERLAPPED ovConnect = {0};
    ovConnect.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ovConnect.hEvent) {
        CloseHandle(info->hPipe);
        info->hPipe = INVALID_HANDLE_VALUE;
        return 0;
    }

    BOOL connected = FALSE;
    if (!ConnectNamedPipe(info->hPipe, &ovConnect)) {
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_CONNECTED) {
            connected = TRUE;
        } else if (err == ERROR_IO_PENDING) {
            DWORD waitRes = WaitForSingleObject(ovConnect.hEvent, 5000);
            if (waitRes == WAIT_OBJECT_0) {
                DWORD bytes = 0;
                if (GetOverlappedResult(info->hPipe, &ovConnect, &bytes, FALSE) || GetLastError() == ERROR_PIPE_CONNECTED) {
                    connected = TRUE;
                }
            } else {
                CancelIoEx(info->hPipe, &ovConnect);
            }
        }
    } else {
        connected = TRUE;
    }
    CloseHandle(ovConnect.hEvent);

    if (connected && info->outputBuffer && info->outputSize > 0) {
        DWORD totalWritten = 0;
        while (totalWritten < info->outputSize) {
            OVERLAPPED ovWrite = {0};
            ovWrite.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
            if (!ovWrite.hEvent) break;

            DWORD toWrite = info->outputSize - totalWritten;
            DWORD written = 0;
            BOOL writeOk = WriteFile(info->hPipe, info->outputBuffer + totalWritten, toWrite, &written, &ovWrite);
            if (!writeOk) {
                DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    DWORD waitRes = WaitForSingleObject(ovWrite.hEvent, 5000);
                    if (waitRes == WAIT_OBJECT_0) {
                        if (!GetOverlappedResult(info->hPipe, &ovWrite, &written, FALSE)) {
                            CloseHandle(ovWrite.hEvent);
                            break;
                        }
                    } else {
                        CancelIoEx(info->hPipe, &ovWrite);
                        CloseHandle(ovWrite.hEvent);
                        break;
                    }
                } else {
                    CloseHandle(ovWrite.hEvent);
                    break;
                }
            }
            CloseHandle(ovWrite.hEvent);
            if (written == 0) break;
            totalWritten += written;
        }
    }
    CloseHandle(info->hPipe);
    info->hPipe = INVALID_HANDLE_VALUE;
    return 0;
}

bool StartProcessSubstitution(const wchar_t *subCmd, wchar_t *outPipePath, size_t outPipePathCap) {
    if (!subCmd || !outPipePath || outPipePathCap == 0) return false;
    size_t idx = MAX_PROC_SUBS;
    for (size_t i = 0; i < MAX_PROC_SUBS; i++) {
        if (!s_ActiveProcSubs[i].hThread && s_ActiveProcSubs[i].hPipe == 0) {
            idx = i;
            break;
        }
    }
    if (idx == MAX_PROC_SUBS) return false;

    wchar_t tempFile[MAX_PATH_LEN] = {0};
    if (!CaptureCommandOutputToFile(subCmd, tempFile, _countof(tempFile))) {
        return false;
    }

    char *buffer = NULL;
    DWORD fileSize = 0;
    HANDLE hFile = CreateFileW(tempFile, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile != INVALID_HANDLE_VALUE) {
        fileSize = GetFileSize(hFile, NULL);
        if (fileSize != INVALID_FILE_SIZE && fileSize > 0) {
            buffer = (char *)malloc(fileSize);
            if (buffer) {
                DWORD readBytes = 0;
                if (ReadFile(hFile, buffer, fileSize, &readBytes, NULL)) {
                    fileSize = readBytes;
                } else {
                    free(buffer);
                    buffer = NULL;
                    fileSize = 0;
                }
            }
        }
        CloseHandle(hFile);
    }
    DeleteFileW(tempFile);

    LONG seq = InterlockedIncrement(&s_ProcSubSeq);
    DWORD pid = GetCurrentProcessId();
    swprintf_s(outPipePath, outPipePathCap, L"\\\\.\\pipe\\cmdc_procsub_%lu_%ld", pid, seq);

    /* Owner-only DACL metadata for ProcSubPipeGetDacl; default pipe security for CreateNamedPipeW
       so restricted/sandboxed tokens can still open the pipe in-process. */
    PSECURITY_DESCRIPTOR sd = NULL;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;OW)", SDDL_REVISION_1, &sd, NULL)) {
        if (buffer) free(buffer);
        return false;
    }

    HANDLE hPipe = CreateNamedPipeW(
        outPipePath,
        PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        65536,
        65536,
        5000,
        NULL
    );

    if (hPipe == INVALID_HANDLE_VALUE) {
        LocalFree(sd);
        if (buffer) free(buffer);
        return false;
    }

    if (idx >= s_ActiveProcSubCount) s_ActiveProcSubCount = idx + 1;
    s_ActiveProcSubs[idx].hPipe = hPipe;
    s_ActiveProcSubs[idx].outputBuffer = buffer;
    s_ActiveProcSubs[idx].outputSize = fileSize;
    s_ActiveProcSubs[idx].pSd = sd;
    wcscpy_s(s_ActiveProcSubs[idx].pipeName, _countof(s_ActiveProcSubs[idx].pipeName), outPipePath);

    s_ActiveProcSubs[idx].hThread = CreateThread(NULL, 0, ProcSubServerThread, &s_ActiveProcSubs[idx], 0, NULL);
    if (!s_ActiveProcSubs[idx].hThread) {
        CloseHandle(hPipe);
        s_ActiveProcSubs[idx].hPipe = NULL;
        LocalFree(sd);
        s_ActiveProcSubs[idx].pSd = NULL;
        if (buffer) free(buffer);
        s_ActiveProcSubs[idx].outputBuffer = NULL;
        while (s_ActiveProcSubCount > 0 &&
               !s_ActiveProcSubs[s_ActiveProcSubCount - 1].hThread &&
               s_ActiveProcSubs[s_ActiveProcSubCount - 1].hPipe == 0) {
            s_ActiveProcSubCount--;
        }
        return false;
    }
    return true;
}

DWORD ProcSubPipeGetDacl(const wchar_t *pipePath, PACL *outDacl, PSECURITY_DESCRIPTOR *outSd) {
    *outDacl = NULL;
    *outSd = NULL;
    for (size_t i = 0; i < s_ActiveProcSubCount; i++) {
        if (wcscmp(s_ActiveProcSubs[i].pipeName, pipePath) == 0) {
            if (s_ActiveProcSubs[i].pSd) {
                BOOL daclPresent = FALSE, daclDefaulted = FALSE;
                if (GetSecurityDescriptorDacl(s_ActiveProcSubs[i].pSd, &daclPresent, outDacl, &daclDefaulted) && daclPresent) {
                    *outSd = NULL;
                    return ERROR_SUCCESS;
                }
            }
        }
    }
    return ERROR_NOT_FOUND;
}

void CleanupProcessSubstitutions(void) {
    for (size_t i = 0; i < s_ActiveProcSubCount; i++) {
        if (s_ActiveProcSubs[i].hPipe != INVALID_HANDLE_VALUE) {
            CancelIoEx(s_ActiveProcSubs[i].hPipe, NULL);
        }
        bool threadDone = true;
        if (s_ActiveProcSubs[i].hThread) {
            HANDLE hUnblock = CreateFileW(s_ActiveProcSubs[i].pipeName, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (hUnblock != INVALID_HANDLE_VALUE) {
                CloseHandle(hUnblock);
            }
            DWORD waitRes = WaitForSingleObject(s_ActiveProcSubs[i].hThread, 5000);
            threadDone = (waitRes == WAIT_OBJECT_0);
            if (threadDone) {
                CloseHandle(s_ActiveProcSubs[i].hThread);
                s_ActiveProcSubs[i].hThread = NULL;
            }
        }
        if (threadDone) {
            if (s_ActiveProcSubs[i].hPipe != INVALID_HANDLE_VALUE) {
                CloseHandle(s_ActiveProcSubs[i].hPipe);
                s_ActiveProcSubs[i].hPipe = INVALID_HANDLE_VALUE;
            }
            if (s_ActiveProcSubs[i].outputBuffer) {
                free(s_ActiveProcSubs[i].outputBuffer);
                s_ActiveProcSubs[i].outputBuffer = NULL;
            }
            if (s_ActiveProcSubs[i].pSd) {
                LocalFree(s_ActiveProcSubs[i].pSd);
                s_ActiveProcSubs[i].pSd = NULL;
            }
            s_ActiveProcSubs[i].hPipe = NULL;
        }
    }
    while (s_ActiveProcSubCount > 0 &&
           !s_ActiveProcSubs[s_ActiveProcSubCount - 1].hThread &&
           s_ActiveProcSubs[s_ActiveProcSubCount - 1].hPipe == 0) {
        s_ActiveProcSubCount--;
    }
}

static void CaptureCommandOutput(const wchar_t *subCmd, wchar_t *outBuf, size_t outCap) {
    outBuf[0] = L'\0';
    static int s_SubstDepth = 0;
    if (s_SubstDepth >= 4) return;
    s_SubstDepth++;
    wchar_t tempFile[MAX_PATH_LEN] = {0};
    if (CaptureCommandOutputToFile(subCmd, tempFile, _countof(tempFile))) {
        FILE *f = NULL;
        if (_wfopen_s(&f, tempFile, L"rt") == 0 && f) {
            wchar_t *dynLine = NULL;
            size_t dynCap = 0;
            size_t pos = 0;
            int status = 0;
            while ((status = ReadWideLine(f, &dynLine, &dynCap)) > 0) {
                size_t l = wcslen(dynLine);
                while (l > 0 && (dynLine[l - 1] == L'\n' || dynLine[l - 1] == L'\r')) dynLine[--l] = L'\0';
                if (l == 0) continue;
                if (pos > 0 && pos + 1 < outCap) outBuf[pos++] = L' ';
                for (size_t i = 0; i < l && pos + 1 < outCap; i++) {
                    outBuf[pos++] = dynLine[i];
                }
            }
            free(dynLine);
            outBuf[pos] = L'\0';
            fclose(f);
        }
        DeleteFileW(tempFile);
    }
    s_SubstDepth--;
}

static bool EvaluatePathModifiers(const wchar_t *mod, size_t modLen, const wchar_t *rawArg, wchar_t *outBuf, size_t outSize) {
    if (!rawArg) return false;

    wchar_t unquoted[MAX_PATH_LEN] = {0};
    wcsncpy_s(unquoted, _countof(unquoted), rawArg, _countof(unquoted) - 1);
    size_t ulen = wcslen(unquoted);
    if (ulen >= 2 && unquoted[0] == L'"' && unquoted[ulen - 1] == L'"') {
        unquoted[ulen - 1] = L'\0';
        memmove(unquoted, unquoted + 1, (ulen - 1) * sizeof(wchar_t));
    }

    if (modLen == 0) {
        wcsncpy_s(outBuf, outSize, unquoted, outSize - 1);
        return true;
    }

    wchar_t fullPath[MAX_PATH_LEN] = {0};
    DWORD fullLen = GetFullPathNameW(unquoted, _countof(fullPath), fullPath, NULL);
    if (fullLen == 0) wcscpy_s(fullPath, _countof(fullPath), unquoted);

    bool wantDrive = false, wantPath = false, wantName = false, wantExt = false;
    bool wantFull = false, wantSize = false, wantShort = false, wantTime = false, wantAttrib = false;

    for (size_t i = 0; i < modLen; i++) {
        wchar_t c = (wchar_t)towlower(mod[i]);
        if (c == L'f') wantFull = true;
        else if (c == L'd') wantDrive = true;
        else if (c == L'p') wantPath = true;
        else if (c == L'n') wantName = true;
        else if (c == L'x') wantExt = true;
        else if (c == L'z') wantSize = true;
        else if (c == L's') wantShort = true;
        else if (c == L't') wantTime = true;
        else if (c == L'a') wantAttrib = true;
    }

    if (wantShort) {
        wchar_t shortBuf[MAX_PATH_LEN] = {0};
        if (GetShortPathNameW(fullPath, shortBuf, _countof(shortBuf)) > 0) {
            wcscpy_s(fullPath, _countof(fullPath), shortBuf);
        }
    }

    if (wantSize) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(fullPath, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            uint64_t sz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            swprintf_s(outBuf, outSize, L"%llu", (unsigned long long)sz);
            FindClose(h);
            return true;
        }
        wcsncpy_s(outBuf, outSize, L"0", outSize - 1);
        return true;
    }

    if (wantTime || wantAttrib) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(fullPath, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            if (wantTime) {
                FILETIME lft;
                SYSTEMTIME st;
                FileTimeToLocalFileTime(&fd.ftLastWriteTime, &lft);
                FileTimeToSystemTime(&lft, &st);
                swprintf_s(outBuf, outSize, L"%04d-%02d-%02d %02d:%02d",
                           st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
            } else if (wantAttrib) {
                wchar_t attrStr[10] = L"---------";
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) attrStr[0] = L'd';
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) attrStr[1] = L'r';
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE) attrStr[2] = L'a';
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) attrStr[3] = L'h';
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) attrStr[4] = L's';
                wcsncpy_s(outBuf, outSize, attrStr, outSize - 1);
            }
            FindClose(h);
            return true;
        }
    }

    if (wantFull && !wantDrive && !wantPath && !wantName && !wantExt) {
        wcsncpy_s(outBuf, outSize, fullPath, outSize - 1);
        return true;
    }

    outBuf[0] = L'\0';
    if (wantDrive) {
        if (iswalpha(fullPath[0]) && fullPath[1] == L':') {
            wchar_t drv[3] = { fullPath[0], L':', L'\0' };
            wcsncat_s(outBuf, outSize, drv, outSize - wcslen(outBuf) - 1);
        }
    }
    if (wantPath) {
        const wchar_t *pStart = (iswalpha(fullPath[0]) && fullPath[1] == L':') ? fullPath + 2 : fullPath;
        const wchar_t *lastSlash = wcsrchr(pStart, L'\\');
        if (!lastSlash) lastSlash = wcsrchr(pStart, L'/');
        if (lastSlash) {
            size_t pLen = (size_t)(lastSlash - pStart) + 1;
            wchar_t pBuf[MAX_PATH_LEN] = {0};
            if (pLen < _countof(pBuf)) {
                wcsncpy_s(pBuf, _countof(pBuf), pStart, pLen);
                wcsncat_s(outBuf, outSize, pBuf, outSize - wcslen(outBuf) - 1);
            }
        } else {
            wcsncat_s(outBuf, outSize, L"\\", outSize - wcslen(outBuf) - 1);
        }
    }
    if (wantName) {
        const wchar_t *lastSlash = wcsrchr(fullPath, L'\\');
        if (!lastSlash) lastSlash = wcsrchr(fullPath, L'/');
        const wchar_t *fName = lastSlash ? lastSlash + 1 : fullPath;
        const wchar_t *dot = wcsrchr(fName, L'.');
        size_t nLen = dot ? (size_t)(dot - fName) : wcslen(fName);
        wchar_t nBuf[MAX_PATH_LEN] = {0};
        if (nLen < _countof(nBuf)) {
            wcsncpy_s(nBuf, _countof(nBuf), fName, nLen);
            wcsncat_s(outBuf, outSize, nBuf, outSize - wcslen(outBuf) - 1);
        }
    }
    if (wantExt) {
        const wchar_t *lastSlash = wcsrchr(fullPath, L'\\');
        if (!lastSlash) lastSlash = wcsrchr(fullPath, L'/');
        const wchar_t *fName = lastSlash ? lastSlash + 1 : fullPath;
        const wchar_t *dot = wcsrchr(fName, L'.');
        if (dot) {
            wcsncat_s(outBuf, outSize, dot, outSize - wcslen(outBuf) - 1);
        }
    }
    return true;
}

static void SetScriptArg(ScriptContext *ctx, size_t idx, const wchar_t *val) {
    if (!ctx || idx >= MAX_SCRIPT_ARGS) return;
    free(ctx->args[idx]);
    ctx->args[idx] = val ? _wcsdup(val) : NULL;
}

static void FreeScriptContext(ScriptContext *ctx) {
    if (!ctx) return;
    for (size_t i = 0; i < MAX_SCRIPT_ARGS; i++) {
        free(ctx->args[i]);
        ctx->args[i] = NULL;
    }
    free(ctx);
}

static bool EvaluateScriptParamModifier(const wchar_t *mod, size_t modLen, int argIndex, wchar_t *outBuf, size_t outSize) {
    if (!g_CurrentScript || !g_CurrentScript->active) return false;
    if (argIndex < 0 || argIndex > 9) return false;
    const wchar_t *rawArg = g_CurrentScript->args[argIndex];
    if (!rawArg) return false;
    return EvaluatePathModifiers(mod, modLen, rawArg, outBuf, outSize);
}

static bool EvaluateVariableValue(const wchar_t *rawSpec, wchar_t *outBuf, size_t outSize) {
    if (!rawSpec || !*rawSpec) return false;

    wchar_t varName[MAX_CMD_LEN] = {0};
    const wchar_t *colon = wcschr(rawSpec, L':');
    if (colon) {
        size_t nLen = (size_t)(colon - rawSpec);
        if (nLen >= _countof(varName)) nLen = _countof(varName) - 1;
        wcsncpy_s(varName, _countof(varName), rawSpec, nLen);
    } else {
        wcsncpy_s(varName, _countof(varName), rawSpec, _countof(varName) - 1);
    }

    wchar_t baseVal[MAX_CMD_LEN] = {0};
    bool found = false;

    if (_wcsicmp(varName, L"ERRORLEVEL") == 0) {
        swprintf_s(baseVal, _countof(baseVal), L"%d", g_LastExitCode);
        found = true;
    } else if (_wcsicmp(varName, L"CD") == 0) {
        GetCurrentDirectoryW(_countof(baseVal), baseVal);
        found = true;
    } else if (_wcsicmp(varName, L"DATE") == 0) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        swprintf_s(baseVal, _countof(baseVal), L"%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
        found = true;
    } else if (_wcsicmp(varName, L"TIME") == 0) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        swprintf_s(baseVal, _countof(baseVal), L"%02u:%02u:%02u.%02u", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds / 10);
        found = true;
    } else if (_wcsicmp(varName, L"RANDOM") == 0) {
        static bool s_RandSeeded = false;
        if (!s_RandSeeded) {
            LARGE_INTEGER qpc = {0};
            QueryPerformanceCounter(&qpc);
            srand((unsigned int)(qpc.LowPart ^ GetTickCount() ^ GetCurrentProcessId()));
            s_RandSeeded = true;
        }
        swprintf_s(baseVal, _countof(baseVal), L"%d", rand() % 32768);
        found = true;
    } else if (_wcsicmp(varName, L"CMDEXTVERSION") == 0) {
        wcscpy_s(baseVal, _countof(baseVal), L"2");
        found = true;
    } else if (_wcsicmp(varName, L"CMDCMDLINE") == 0) {
        LPCWSTR cmdl = GetCommandLineW();
        if (cmdl) wcscpy_s(baseVal, _countof(baseVal), cmdl);
        found = true;
    } else {
        if (ShellGetVariable(varName, baseVal, _countof(baseVal))) {
            found = true;
        } else if (_wcsicmp(varName, L"HOME") == 0) {
            DWORD len = GetEnvironmentVariableW(L"USERPROFILE", baseVal, _countof(baseVal));
            if (len > 0 && len < _countof(baseVal)) found = true;
        } else if (_wcsicmp(varName, L"USER") == 0) {
            DWORD len = GetEnvironmentVariableW(L"USERNAME", baseVal, _countof(baseVal));
            if (len > 0 && len < _countof(baseVal)) found = true;
        }
    }

    if (!found) return false;

    if (!colon) {
        wcsncpy_s(outBuf, outSize, baseVal, outSize - 1);
        return true;
    }

    const wchar_t *mod = colon + 1;
    if (*mod == L'~') {
        mod++;
        int start = _wtoi(mod);
        int baseLen = (int)wcslen(baseVal);
        if (start < 0) start = baseLen + start;
        if (start < 0) start = 0;
        if (start > baseLen) start = baseLen;

        int len = baseLen - start;
        const wchar_t *comma = wcschr(mod, L',');
        if (comma) {
            int reqLen = _wtoi(comma + 1);
            if (reqLen < 0) {
                len = (baseLen + reqLen) - start;
                if (len < 0) len = 0;
            } else {
                if (reqLen < len) len = reqLen;
            }
        }
        if (len < 0) len = 0;

        size_t cpy = (size_t)len;
        if (cpy >= outSize) cpy = outSize - 1;
        wcsncpy_s(outBuf, outSize, baseVal + start, cpy);
        outBuf[cpy] = L'\0';
        return true;
    }

    const wchar_t *eq = wcschr(mod, L'=');
    if (eq) {
        wchar_t oldStr[256] = {0};
        size_t oldLen = (size_t)(eq - mod);
        if (oldLen >= _countof(oldStr)) oldLen = _countof(oldStr) - 1;
        wcsncpy_s(oldStr, _countof(oldStr), mod, oldLen);
        const wchar_t *newStr = eq + 1;

        if (oldLen == 0) {
            wcsncpy_s(outBuf, outSize, baseVal, outSize - 1);
            return true;
        }

        wchar_t result[MAX_CMD_LEN] = {0};
        size_t ri = 0;
        const wchar_t *cur = baseVal;
        while (*cur && ri < outSize - 1) {
            if (_wcsnicmp(cur, oldStr, oldLen) == 0) {
                for (size_t k = 0; newStr[k] && ri < outSize - 1; k++) {
                    result[ri++] = newStr[k];
                }
                cur += oldLen;
            } else {
                result[ri++] = *cur++;
            }
        }
        result[ri] = L'\0';
        wcsncpy_s(outBuf, outSize, result, outSize - 1);
        return true;
    }

    wcsncpy_s(outBuf, outSize, baseVal, outSize - 1);
    return true;
}

static void ApplyPatternTrim(wchar_t *val, const wchar_t *pattern, int opType) {
    /* opType: 1 = # (shortest prefix), 2 = ## (longest prefix), 3 = % (shortest suffix), 4 = %% (longest suffix) */
    size_t vLen = wcslen(val);
    if (vLen == 0 || !pattern || !*pattern) return;

    /* Create an alternate pattern with inverted slashes for Windows path resilience */
    wchar_t altPattern[MAX_PATH_LEN] = {0};
    wcscpy_s(altPattern, _countof(altPattern), pattern);
    for (wchar_t *p = altPattern; *p; p++) {
        if (*p == L'/') *p = L'\\';
        else if (*p == L'\\') *p = L'/';
    }

    if (opType == 1) { /* # shortest prefix */
        for (size_t len = 0; len <= vLen; len++) {
            wchar_t prefix[MAX_CMD_LEN] = {0};
            if (len >= MAX_CMD_LEN) break;
            wcsncpy_s(prefix, _countof(prefix), val, len);
            if (MatchWildcard(pattern, prefix) || MatchWildcard(altPattern, prefix)) {
                memmove(val, val + len, (vLen - len + 1) * sizeof(wchar_t));
                return;
            }
        }
    } else if (opType == 2) { /* ## longest prefix */
        for (size_t len = vLen; ; len--) {
            wchar_t prefix[MAX_CMD_LEN] = {0};
            if (len < MAX_CMD_LEN) {
                wcsncpy_s(prefix, _countof(prefix), val, len);
                if (MatchWildcard(pattern, prefix) || MatchWildcard(altPattern, prefix)) {
                    memmove(val, val + len, (vLen - len + 1) * sizeof(wchar_t));
                    return;
                }
            }
            if (len == 0) break;
        }
    } else if (opType == 3) { /* % shortest suffix */
        for (size_t i = vLen; ; i--) {
            if (MatchWildcard(pattern, val + i) || MatchWildcard(altPattern, val + i)) {
                val[i] = L'\0';
                return;
            }
            if (i == 0) break;
        }
    } else if (opType == 4) { /* %% longest suffix */
        for (size_t i = 0; i <= vLen; i++) {
            if (MatchWildcard(pattern, val + i) || MatchWildcard(altPattern, val + i)) {
                val[i] = L'\0';
                return;
            }
        }
    }
}

static void ApplyPatternReplace(wchar_t *val, size_t valSize, const wchar_t *rawPattern, const wchar_t *rawReplacement, bool replaceGlobal) {
    if (!val || !rawPattern || !rawReplacement || valSize == 0) return;
    size_t vLen = wcslen(val);
    if (vLen == 0) return;

    bool isPrefix = false;
    bool isSuffix = false;
    const wchar_t *pattern = rawPattern;
    if (pattern[0] == L'#') {
        isPrefix = true;
        pattern++;
    } else if (pattern[0] == L'%') {
        isSuffix = true;
        pattern++;
    }

    if (!*pattern) {
        return;
    }

    /* Unescape \c -> c in pattern (e.g. \/ -> /, \\ -> \) */
    wchar_t unescapedPat[MAX_CMD_LEN] = {0};
    size_t upi = 0;
    for (size_t i = 0; pattern[i] && upi + 1 < _countof(unescapedPat); i++) {
        if (pattern[i] == L'\\' && pattern[i + 1]) {
            unescapedPat[upi++] = pattern[i + 1];
            i++;
        } else {
            unescapedPat[upi++] = pattern[i];
        }
    }
    unescapedPat[upi] = L'\0';
    pattern = unescapedPat;

    /* Unescape \c -> c in replacement (e.g. \\ -> \, \/ -> /) */
    wchar_t unescapedRep[MAX_CMD_LEN] = {0};
    size_t uri = 0;
    for (size_t i = 0; rawReplacement[i] && uri + 1 < _countof(unescapedRep); i++) {
        if (rawReplacement[i] == L'\\' && (rawReplacement[i + 1] == L'\\' || rawReplacement[i + 1] == L'/')) {
            unescapedRep[uri++] = rawReplacement[i + 1];
            i++;
        } else {
            unescapedRep[uri++] = rawReplacement[i];
        }
    }
    unescapedRep[uri] = L'\0';
    const wchar_t *replacement = unescapedRep;

    bool hasWildcards = (wcschr(pattern, L'*') != NULL || wcschr(pattern, L'?') != NULL);
    size_t repLen = wcslen(replacement);

    wchar_t outBuf[MAX_CMD_LEN] = {0};
    size_t outPos = 0;
    size_t inPos = 0;

    if (!hasWildcards) {
        size_t patLen = wcslen(pattern);
        if (isPrefix) {
            if (wcsncmp(val, pattern, patLen) == 0) {
                for (size_t r = 0; r < repLen && outPos + 1 < _countof(outBuf); r++) outBuf[outPos++] = replacement[r];
                for (size_t k = patLen; k < vLen && outPos + 1 < _countof(outBuf); k++) outBuf[outPos++] = val[k];
                outBuf[outPos] = L'\0';
                wcsncpy_s(val, valSize, outBuf, _TRUNCATE);
            }
            return;
        } else if (isSuffix) {
            if (vLen >= patLen && wcscmp(val + vLen - patLen, pattern) == 0) {
                for (size_t k = 0; k < vLen - patLen && outPos + 1 < _countof(outBuf); k++) outBuf[outPos++] = val[k];
                for (size_t r = 0; r < repLen && outPos + 1 < _countof(outBuf); r++) outBuf[outPos++] = replacement[r];
                outBuf[outPos] = L'\0';
                wcsncpy_s(val, valSize, outBuf, _TRUNCATE);
            }
            return;
        } else {
            while (inPos < vLen && outPos + 1 < _countof(outBuf)) {
                if (wcsncmp(val + inPos, pattern, patLen) == 0) {
                    for (size_t r = 0; r < repLen && outPos + 1 < _countof(outBuf); r++) outBuf[outPos++] = replacement[r];
                    inPos += patLen;
                    if (!replaceGlobal) {
                        while (inPos < vLen && outPos + 1 < _countof(outBuf)) outBuf[outPos++] = val[inPos++];
                        break;
                    }
                } else {
                    outBuf[outPos++] = val[inPos++];
                }
            }
            outBuf[outPos] = L'\0';
            wcsncpy_s(val, valSize, outBuf, _TRUNCATE);
            return;
        }
    } else {
        /* Wildcard pattern matching */
        if (isPrefix) {
            size_t matchedLen = 0;
            bool matched = false;
            for (size_t len = vLen; ; len--) {
                wchar_t prefix[MAX_CMD_LEN] = {0};
                if (len < MAX_CMD_LEN) {
                    wcsncpy_s(prefix, _countof(prefix), val, len);
                    if (MatchWildcard(pattern, prefix)) {
                        matchedLen = len;
                        matched = true;
                        break;
                    }
                }
                if (len == 0) break;
            }
            if (matched) {
                for (size_t r = 0; r < repLen && outPos + 1 < _countof(outBuf); r++) outBuf[outPos++] = replacement[r];
                for (size_t k = matchedLen; k < vLen && outPos + 1 < _countof(outBuf); k++) outBuf[outPos++] = val[k];
                outBuf[outPos] = L'\0';
                wcsncpy_s(val, valSize, outBuf, _TRUNCATE);
            }
            return;
        } else if (isSuffix) {
            for (size_t i = 0; i <= vLen; i++) {
                if (MatchWildcard(pattern, val + i)) {
                    for (size_t k = 0; k < i && outPos + 1 < _countof(outBuf); k++) outBuf[outPos++] = val[k];
                    for (size_t r = 0; r < repLen && outPos + 1 < _countof(outBuf); r++) outBuf[outPos++] = replacement[r];
                    outBuf[outPos] = L'\0';
                    wcsncpy_s(val, valSize, outBuf, _TRUNCATE);
                    return;
                }
            }
            return;
        } else {
            while (inPos < vLen && outPos + 1 < _countof(outBuf)) {
                size_t matchedLen = 0;
                bool matched = false;
                for (size_t len = vLen - inPos; len > 0; len--) {
                    wchar_t sub[MAX_CMD_LEN] = {0};
                    if (len < MAX_CMD_LEN) {
                        wcsncpy_s(sub, _countof(sub), val + inPos, len);
                        if (MatchWildcard(pattern, sub)) {
                            matchedLen = len;
                            matched = true;
                            break;
                        }
                    }
                }
                if (matched) {
                    for (size_t r = 0; r < repLen && outPos + 1 < _countof(outBuf); r++) outBuf[outPos++] = replacement[r];
                    inPos += matchedLen;
                    if (!replaceGlobal) {
                        while (inPos < vLen && outPos + 1 < _countof(outBuf)) outBuf[outPos++] = val[inPos++];
                        break;
                    }
                } else {
                    outBuf[outPos++] = val[inPos++];
                }
            }
            outBuf[outPos] = L'\0';
            wcsncpy_s(val, valSize, outBuf, _TRUNCATE);
            return;
        }
    }
}

static void ApplyCaseConversion(wchar_t *val, int caseOp, const wchar_t *pattern) {
    /* caseOp: 1 = ^ (first upper), 2 = ^^ (all upper), 3 = , (first lower), 4 = ,, (all lower) */
    if (!val || caseOp <= 0) return;
    bool hasPattern = (pattern && *pattern);

    if (caseOp == 1) { /* ^ first char upper */
        if (val[0]) {
            if (!hasPattern) {
                val[0] = (wchar_t)towupper(val[0]);
            } else {
                wchar_t cStr[2] = { val[0], L'\0' };
                if (MatchWildcard(pattern, cStr)) {
                    val[0] = (wchar_t)towupper(val[0]);
                }
            }
        }
    } else if (caseOp == 2) { /* ^^ all chars upper */
        for (size_t i = 0; val[i]; i++) {
            if (!hasPattern) {
                val[i] = (wchar_t)towupper(val[i]);
            } else {
                wchar_t cStr[2] = { val[i], L'\0' };
                if (MatchWildcard(pattern, cStr)) {
                    val[i] = (wchar_t)towupper(val[i]);
                }
            }
        }
    } else if (caseOp == 3) { /* , first char lower */
        if (val[0]) {
            if (!hasPattern) {
                val[0] = (wchar_t)towlower(val[0]);
            } else {
                wchar_t cStr[2] = { val[0], L'\0' };
                if (MatchWildcard(pattern, cStr)) {
                    val[0] = (wchar_t)towlower(val[0]);
                }
            }
        }
    } else if (caseOp == 4) { /* ,, all chars lower */
        for (size_t i = 0; val[i]; i++) {
            if (!hasPattern) {
                val[i] = (wchar_t)towlower(val[i]);
            } else {
                wchar_t cStr[2] = { val[i], L'\0' };
                if (MatchWildcard(pattern, cStr)) {
                    val[i] = (wchar_t)towlower(val[i]);
                }
            }
        }
    }
}

static bool AppendExpansionChar(wchar_t *dst, size_t dstSize, size_t *position,
                                wchar_t ch) {
    if (!dst || !position || *position + 1 >= dstSize) return false;
    dst[(*position)++] = ch;
    return true;
}

static bool AppendInsideDoubleQuoted(wchar_t *dst, size_t dstSize,
                                     size_t *position, const wchar_t *value) {
    size_t slashes = 0;
    for (const wchar_t *p = value; ; p++) {
        if (*p == L'\\') {
            slashes++;
            continue;
        }
        if (*p == L'\0') {
            for (size_t n = 0; n < slashes * 2; n++) {
                if (!AppendExpansionChar(dst, dstSize, position, L'\\')) return false;
            }
            return true;
        }
        if (*p == L'\"') {
            for (size_t n = 0; n < slashes * 2 + 1; n++) {
                if (!AppendExpansionChar(dst, dstSize, position, L'\\')) return false;
            }
        } else {
            for (size_t n = 0; n < slashes; n++) {
                if (!AppendExpansionChar(dst, dstSize, position, L'\\')) return false;
            }
        }
        if (!AppendExpansionChar(dst, dstSize, position, *p)) return false;
        slashes = 0;
    }
}

static bool AppendQuotedField(wchar_t *dst, size_t dstSize, size_t *position,
                              const wchar_t *value, size_t length) {
    if (!AppendExpansionChar(dst, dstSize, position, L'\"')) return false;
    wchar_t field[MAX_CMD_LEN] = {0};
    if (length >= _countof(field)) return false;
    wmemcpy(field, value, length);
    if (!AppendInsideDoubleQuoted(dst, dstSize, position, field)) return false;
    return AppendExpansionChar(dst, dstSize, position, L'\"');
}

static bool IfsIsWhitespace(wchar_t ch, const wchar_t *ifs) {
    return (ch == L' ' || ch == L'\t' || ch == L'\n') &&
           wcschr(ifs, ch) != NULL;
}

static bool AppendUnquotedExpansion(wchar_t *dst, size_t dstSize,
                                    size_t *position, const wchar_t *value) {
    if (!value || !*value) return true;

    wchar_t configuredIfs[MAX_CMD_LEN] = {0};
    const wchar_t *ifs = L" \t\n";
    if (ShellGetVariable(L"IFS", configuredIfs, _countof(configuredIfs))) {
        ifs = configuredIfs;
    }

    const wchar_t *field = value;
    bool emitted = false;
    while (*field) {
        while (*field && wcschr(ifs, *field) != NULL) {
            if (IfsIsWhitespace(*field, ifs)) {
                while (*field && IfsIsWhitespace(*field, ifs)) field++;
                break;
            }
            field++;
        }
        if (!*field) break;

        const wchar_t *end = field;
        while (*end && wcschr(ifs, *end) == NULL) end++;
        if (emitted && !AppendExpansionChar(dst, dstSize, position, L' ')) return false;
        if (!AppendQuotedField(dst, dstSize, position, field,
                               (size_t)(end - field))) return false;
        emitted = true;
        field = end;
    }
    return true;
}

static __declspec(thread) bool s_StructuredPosixExpansion = false;
static __declspec(thread) bool s_DeferBatchDelayedExpansion = false;

void ExpandPosixCommandVariables(const wchar_t *src, wchar_t *dst,
                                 size_t dstSize) {
    bool previous = s_StructuredPosixExpansion;
    s_StructuredPosixExpansion = true;
    ExpandDualVariables(src, dst, dstSize);
    s_StructuredPosixExpansion = previous;
}

void ExpandDualVariables(const wchar_t *src, wchar_t *dst, size_t dstSize) {
    if (!src || !dst || dstSize == 0) return;
    static __declspec(thread) int s_ExpandDepth = 0;
    if (s_ExpandDepth >= 16) {
        wcsncpy_s(dst, dstSize, src, _TRUNCATE);
        return;
    }
    s_ExpandDepth++;
    size_t di = 0;
    size_t si = 0;
    size_t len = wcslen(src);
    bool inSingleQuotes = false;
    bool inDoubleQuotes = false;
    bool posixQuotes = (!g_CurrentScript || !g_CurrentScript->active || g_CurrentScript->isPosix);

    while (si < len && di < dstSize - 1) {
        if (posixQuotes && src[si] == L'\'' && !inDoubleQuotes) {
            inSingleQuotes = !inSingleQuotes;
            dst[di++] = src[si++];
            continue;
        }
        if (src[si] == L'\"' && !inSingleQuotes) {
            inDoubleQuotes = !inDoubleQuotes;
            dst[di++] = src[si++];
            continue;
        }
        if (inSingleQuotes) {
            dst[di++] = src[si++];
            continue;
        }
        if (posixQuotes && src[si] == L'\\' && si + 1 < len && src[si + 1] == L'$') {
            dst[di++] = L'$';
            si += 2;
            continue;
        }
        if (src[si] == L'`' && posixQuotes) {
            size_t end = si + 1;
            while (end < len && src[end] != L'`') end++;
            if (end < len && src[end] == L'`') {
                wchar_t subCmd[MAX_CMD_LEN] = {0};
                size_t cpyLen = end - (si + 1);
                if (cpyLen >= MAX_CMD_LEN) cpyLen = MAX_CMD_LEN - 1;
                wcsncpy_s(subCmd, MAX_CMD_LEN, &src[si + 1], cpyLen);
                wchar_t subOut[MAX_CMD_LEN] = {0};
                CaptureCommandOutput(subCmd, subOut, MAX_CMD_LEN);
                for (size_t k = 0; subOut[k] && di < dstSize - 1; k++) dst[di++] = subOut[k];
                si = end + 1;
                continue;
            }
        }
        /* Process Substitution: <(command) or >(command) */
        if ((src[si] == L'<' || src[si] == L'>') && si + 1 < len && src[si + 1] == L'(' && posixQuotes) {
            size_t end = si + 2;
            int depth = 1;
            while (end < len && depth > 0) {
                if (src[end] == L'(') depth++;
                else if (src[end] == L')') {
                    depth--;
                    if (depth == 0) break;
                }
                end++;
            }
            if (end < len && depth == 0) {
                wchar_t subCmd[MAX_CMD_LEN] = {0};
                size_t cpyLen = end - (si + 2);
                if (cpyLen >= MAX_CMD_LEN) cpyLen = MAX_CMD_LEN - 1;
                wcsncpy_s(subCmd, MAX_CMD_LEN, &src[si + 2], cpyLen);
                wchar_t pipePath[MAX_PATH_LEN] = {0};
                if (StartProcessSubstitution(subCmd, pipePath, _countof(pipePath))) {
                    for (size_t k = 0; pipePath[k] && di < dstSize - 1; k++) dst[di++] = pipePath[k];
                    si = end + 1;
                    continue;
                }
            }
        }
        if (src[si] == L'%') {
            if (si + 1 < len && src[si + 1] == L'%') {
                dst[di++] = L'%';
                si += 2;
                continue;
            }

            if (si + 1 < len && src[si + 1] == L'~' && g_CurrentScript && g_CurrentScript->active) {
                size_t p = si + 2;
                while (p < len && iswalpha(src[p])) p++;
                if (p < len && src[p] >= L'0' && src[p] <= L'9') {
                    wchar_t mod[32] = {0};
                    size_t mLen = p - (si + 2);
                    if (mLen >= _countof(mod)) mLen = _countof(mod) - 1;
                    wcsncpy_s(mod, _countof(mod), &src[si + 2], mLen);
                    int argIdx = src[p] - L'0';

                    wchar_t modVal[MAX_PATH_LEN] = {0};
                    if (EvaluateScriptParamModifier(mod, mLen, argIdx, modVal, _countof(modVal))) {
                        for (size_t k = 0; modVal[k] && di < dstSize - 1; k++) {
                            dst[di++] = modVal[k];
                        }
                        si = p + 1;
                        continue;
                    }
                } else if (p < len && src[p] == L'*') {
                    const wchar_t *allVal = g_CurrentScript->allArgs;
                    for (size_t k = 0; allVal[k] && di < dstSize - 1; k++) {
                        dst[di++] = allVal[k];
                    }
                    si = p + 1;
                    continue;
                }
            }

            if (si + 1 < len && g_CurrentScript && g_CurrentScript->active) {
                if (src[si + 1] >= L'0' && src[si + 1] <= L'9') {
                    const wchar_t *argVal = g_CurrentScript->args[src[si + 1] - L'0'];
                    if (argVal) {
                        for (size_t k = 0; argVal[k] && di < dstSize - 1; k++) {
                            dst[di++] = argVal[k];
                        }
                    }
                    si += 2;
                    continue;
                }
                if (src[si + 1] == L'*') {
                    const wchar_t *allVal = g_CurrentScript->allArgs;
                    for (size_t k = 0; allVal[k] && di < dstSize - 1; k++) {
                        dst[di++] = allVal[k];
                    }
                    si += 2;
                    continue;
                }
            }

            size_t next = si + 1;
            while (next < len && src[next] != L'%' && !iswspace(src[next])) next++;
            if (next < len && src[next] == L'%' && next > si + 1) {
                wchar_t varSpec[MAX_CMD_LEN] = {0};
                size_t cpyLen = next - si - 1;
                if (cpyLen >= _countof(varSpec)) cpyLen = _countof(varSpec) - 1;
                wcsncpy_s(varSpec, _countof(varSpec), &src[si + 1], cpyLen);

                wchar_t val[MAX_CMD_LEN] = {0};
                if (EvaluateVariableValue(varSpec, val, _countof(val))) {
                    for (size_t k = 0; val[k] && di < dstSize - 1; k++) {
                        dst[di++] = val[k];
                    }
                }
                si = next + 1;
                continue;
            }
        } else if (src[si] == L'!' && g_DelayedExpansion &&
                   !s_DeferBatchDelayedExpansion) {
            size_t next = si + 1;
            while (next < len && src[next] != L'!' && !iswspace(src[next])) next++;
            if (next < len && src[next] == L'!' && next > si + 1) {
                wchar_t varSpec[MAX_CMD_LEN] = {0};
                size_t cpyLen = next - si - 1;
                if (cpyLen >= _countof(varSpec)) cpyLen = _countof(varSpec) - 1;
                wcsncpy_s(varSpec, _countof(varSpec), &src[si + 1], cpyLen);

                wchar_t val[MAX_CMD_LEN] = {0};
                if (EvaluateVariableValue(varSpec, val, _countof(val))) {
                    for (size_t k = 0; val[k] && di < dstSize - 1; k++) {
                        dst[di++] = val[k];
                    }
                }
                si = next + 1;
                continue;
            }
        } else if (src[si] == L'$') {
            if (g_CurrentScript && g_CurrentScript->active && !g_CurrentScript->isPosix) {
                dst[di++] = src[si++];
                continue;
            }
            if (si + 2 < len && src[si + 1] == L'(' && src[si + 2] == L'(') {
                size_t end = si + 3;
                while (end + 1 < len && !(src[end] == L')' && src[end + 1] == L')')) end++;
                if (end + 1 < len && src[end] == L')' && src[end + 1] == L')') {
                    wchar_t rawExpr[512] = {0};
                    wchar_t expExpr[512] = {0};
                    size_t cpyLen = end - (si + 3);
                    if (cpyLen >= 512) cpyLen = 511;
                    wcsncpy_s(rawExpr, 512, &src[si + 3], cpyLen);
                    ExpandDualVariables(rawExpr, expExpr, 512);
                    if (wcschr(expExpr, L'.')) {
                        double fval = 0.0;
                        if (EvaluateFloatExpr(expExpr, &fval)) {
                            wchar_t numBuf[64] = {0};
                            FormatFloatResult(fval, -1, numBuf, _countof(numBuf));
                            for (size_t k = 0; numBuf[k] && di < dstSize - 1; k++) dst[di++] = numBuf[k];
                            si = end + 2;
                            continue;
                        }
                    }
                    long long val = 0;
                    if (EvaluateMathExpr(expExpr, &val)) {
                        wchar_t numBuf[64] = {0};
                        swprintf_s(numBuf, _countof(numBuf), L"%lld", val);
                        for (size_t k = 0; numBuf[k] && di < dstSize - 1; k++) dst[di++] = numBuf[k];
                        si = end + 2;
                        continue;
                    }
                    double fval = 0.0;
                    if (EvaluateFloatExpr(expExpr, &fval)) {
                        wchar_t numBuf[64] = {0};
                        FormatFloatResult(fval, -1, numBuf, _countof(numBuf));
                        for (size_t k = 0; numBuf[k] && di < dstSize - 1; k++) dst[di++] = numBuf[k];
                        si = end + 2;
                        continue;
                    }
                    si = end + 2;
                    continue;
                }
            } else if (si + 1 < len && src[si + 1] == L'(') {
                size_t end = si + 2;
                int depth = 1;
                while (end < len && depth > 0) {
                    if (src[end] == L'(') depth++;
                    else if (src[end] == L')') {
                        depth--;
                        if (depth == 0) break;
                    }
                    end++;
                }
                if (end < len && depth == 0) {
                    wchar_t subCmd[MAX_CMD_LEN] = {0};
                    size_t cpyLen = end - (si + 2);
                    if (cpyLen >= MAX_CMD_LEN) cpyLen = MAX_CMD_LEN - 1;
                    wcsncpy_s(subCmd, MAX_CMD_LEN, &src[si + 2], cpyLen);
                    wchar_t subOut[MAX_CMD_LEN] = {0};
                    CaptureCommandOutput(subCmd, subOut, MAX_CMD_LEN);
                    for (size_t k = 0; subOut[k] && di < dstSize - 1; k++) dst[di++] = subOut[k];
                    si = end + 1;
                    continue;
                }
            }

            size_t start = si + 1;
            size_t next = start;
            bool bracket = false;

            if (start < len && src[start] == L'{') {
                bracket = true;
                start++;
                next = start;
                while (next < len && src[next] != L'}') next++;
            } else if (start < len && (src[start] == L'?' || src[start] == L'#' ||
                                       src[start] == L'*' || src[start] == L'@' ||
                                       (src[start] >= L'0' && src[start] <= L'9'))) {
                next = start + 1;
            } else {
                while (next < len && (iswalnum(src[next]) || src[next] == L'_')) next++;
            }

            if (next > start && (!bracket || (next < len && src[next] == L'}'))) {
                wchar_t varName[MAX_CMD_LEN] = {0};
                size_t cpyLen = next - start;
                if (cpyLen >= MAX_CMD_LEN) cpyLen = MAX_CMD_LEN - 1;
                wcsncpy_s(varName, _countof(varName), &src[start], cpyLen);

                bool isLength = false;
                wchar_t *actualName = varName;
                wchar_t defaultVal[MAX_CMD_LEN] = {0};
                bool hasDefault = false;
                bool assignDefault = false;
                bool hasAlternative = false;
                wchar_t trimPattern[MAX_CMD_LEN] = {0};
                int trimOp = 0;
                bool isSlice = false;
                long sliceOffset = 0;
                long sliceLen = -1;
                bool hasErrorIfUnset = false;
                bool isReplace = false;
                bool replaceGlobal = false;
                wchar_t repPattern[MAX_CMD_LEN] = {0};
                wchar_t repReplacement[MAX_CMD_LEN] = {0};
                int caseOp = 0;
                wchar_t casePattern[MAX_CMD_LEN] = {0};

                if (bracket) {
                    if (varName[0] == L'#' && varName[1] != L'\0' && varName[1] != L'?' &&
                        !(varName[1] >= L'0' && varName[1] <= L'9' && varName[2] == L'\0')) {
                        /* ${#VAR} - string length */
                        isLength = true;
                        actualName = varName + 1;
                    } else {
                        wchar_t *pOp = varName;
                        if (*pOp == L'?' || *pOp == L'#' || *pOp == L'*' || *pOp == L'@' || (*pOp >= L'0' && *pOp <= L'9')) {
                            pOp++;
                        } else {
                            while (*pOp && (iswalnum(*pOp) || *pOp == L'_')) pOp++;
                            if (*pOp == L'[') {
                                wchar_t *pClose = wcschr(pOp, L']');
                                if (pClose) pOp = pClose + 1;
                            }
                        }

                        if (*pOp != L'\0') {
                            wchar_t opBuf[MAX_CMD_LEN] = {0};
                            wcscpy_s(opBuf, _countof(opBuf), pOp);
                            *pOp = L'\0';
                            wchar_t *op = opBuf;

                            if (wcsncmp(op, L":-", 2) == 0) {
                                hasDefault = true;
                                wcscpy_s(defaultVal, _countof(defaultVal), op + 2);
                            } else if (wcsncmp(op, L":=", 2) == 0) {
                                hasDefault = true;
                                assignDefault = true;
                                wcscpy_s(defaultVal, _countof(defaultVal), op + 2);
                            } else if (wcsncmp(op, L":+", 2) == 0) {
                                hasAlternative = true;
                                wcscpy_s(defaultVal, _countof(defaultVal), op + 2);
                            } else if (wcsncmp(op, L":?", 2) == 0) {
                                hasErrorIfUnset = true;
                                wcscpy_s(defaultVal, _countof(defaultVal), op + 2);
                            } else if (wcsncmp(op, L"//", 2) == 0) {
                                isReplace = true;
                                replaceGlobal = true;
                                wchar_t *pRest = op + 2;
                                wchar_t *slash2 = NULL;
                                for (wchar_t *sc = pRest; *sc; sc++) {
                                    if (*sc == L'\\' && *(sc + 1)) { sc++; continue; }
                                    if (*sc == L'/') { slash2 = sc; break; }
                                }
                                if (slash2) {
                                    *slash2 = L'\0';
                                    wcscpy_s(repPattern, _countof(repPattern), pRest);
                                    wcscpy_s(repReplacement, _countof(repReplacement), slash2 + 1);
                                } else {
                                    wcscpy_s(repPattern, _countof(repPattern), pRest);
                                    repReplacement[0] = L'\0';
                                }
                            } else if (*op == L'/') {
                                isReplace = true;
                                replaceGlobal = false;
                                wchar_t *pRest = op + 1;
                                wchar_t *slash2 = NULL;
                                for (wchar_t *sc = pRest; *sc; sc++) {
                                    if (*sc == L'\\' && *(sc + 1)) { sc++; continue; }
                                    if (*sc == L'/') { slash2 = sc; break; }
                                }
                                if (slash2) {
                                    *slash2 = L'\0';
                                    wcscpy_s(repPattern, _countof(repPattern), pRest);
                                    wcscpy_s(repReplacement, _countof(repReplacement), slash2 + 1);
                                } else {
                                    wcscpy_s(repPattern, _countof(repPattern), pRest);
                                    repReplacement[0] = L'\0';
                                }
                            } else if (wcsncmp(op, L"##", 2) == 0) {
                                trimOp = 2;
                                wcscpy_s(trimPattern, _countof(trimPattern), op + 2);
                            } else if (*op == L'#') {
                                trimOp = 1;
                                wcscpy_s(trimPattern, _countof(trimPattern), op + 1);
                            } else if (wcsncmp(op, L"%%", 2) == 0) {
                                trimOp = 4;
                                wcscpy_s(trimPattern, _countof(trimPattern), op + 2);
                            } else if (*op == L'%') {
                                trimOp = 3;
                                wcscpy_s(trimPattern, _countof(trimPattern), op + 1);
                            } else if (wcsncmp(op, L"^^", 2) == 0) {
                                caseOp = 2;
                                wcscpy_s(casePattern, _countof(casePattern), op + 2);
                            } else if (*op == L'^') {
                                caseOp = 1;
                                wcscpy_s(casePattern, _countof(casePattern), op + 1);
                            } else if (wcsncmp(op, L",,", 2) == 0) {
                                caseOp = 4;
                                wcscpy_s(casePattern, _countof(casePattern), op + 2);
                            } else if (*op == L',') {
                                caseOp = 3;
                                wcscpy_s(casePattern, _countof(casePattern), op + 1);
                            } else if (*op == L':' && (iswdigit(op[1]) || op[1] == L'-' || (op[1] == L' ' && (iswdigit(op[2]) || op[2] == L'-')))) {
                                wchar_t *pNum = op + 1;
                                while (*pNum == L' ') pNum++;
                                wchar_t *endP = NULL;
                                sliceOffset = wcstol(pNum, &endP, 10);
                                if (endP && *endP == L':') {
                                    sliceLen = wcstol(endP + 1, NULL, 10);
                                }
                                isSlice = true;
                            } else if (*op == L'-') {
                                hasDefault = true;
                                wcscpy_s(defaultVal, _countof(defaultVal), op + 1);
                            } else if (*op == L'=') {
                                hasDefault = true;
                                assignDefault = true;
                                wcscpy_s(defaultVal, _countof(defaultVal), op + 1);
                            } else if (*op == L'+') {
                                hasAlternative = true;
                                wcscpy_s(defaultVal, _countof(defaultVal), op + 1);
                            } else if (*op == L'?') {
                                hasErrorIfUnset = true;
                                wcscpy_s(defaultVal, _countof(defaultVal), op + 1);
                            }
                        }
                    }
                }

                wchar_t val[MAX_CMD_LEN] = {0};
                bool isDefined = false;
                bool isArrayLenExpanded = false;
                wchar_t *lbPos = bracket ? wcschr(actualName, L'[') : NULL;
                wchar_t *rbPos = lbPos ? wcschr(lbPos + 1, L']') : NULL;
                if (lbPos && rbPos && rbPos[1] == L'\0') {
                    wchar_t arrBase[128] = {0};
                    size_t blen = (size_t)(lbPos - actualName);
                    if (blen < _countof(arrBase)) {
                        wcsncpy_s(arrBase, _countof(arrBase), actualName, blen);
                    }
                    wchar_t idxRaw[256] = {0};
                    size_t ilen = (size_t)(rbPos - (lbPos + 1));
                    if (ilen < _countof(idxRaw)) {
                        wcsncpy_s(idxRaw, _countof(idxRaw), lbPos + 1, ilen);
                    }
                    if (wcscmp(idxRaw, L"@") == 0 || wcscmp(idxRaw, L"*") == 0) {
                        wchar_t lenKey[160];
                        swprintf_s(lenKey, _countof(lenKey), L"%s__CMDC_LEN", arrBase);
                        wchar_t lenVal[32] = {0};
                        long long arrLen = 0;
                        if (ReadScriptVariable(lenKey, lenVal, _countof(lenVal))) {
                            arrLen = _wtoll(lenVal);
                        }
                        if (isLength) {
                            swprintf_s(val, MAX_CMD_LEN, L"%lld", arrLen);
                            isDefined = true;
                            isArrayLenExpanded = true;
                        } else {
                            size_t pos = 0;
                            for (long long ai = 0; ai < arrLen; ai++) {
                                wchar_t elemKey[160];
                                swprintf_s(elemKey, _countof(elemKey), L"%s[%lld]", arrBase, ai);
                                wchar_t elemVal[MAX_CMD_LEN] = {0};
                                if (ReadScriptVariable(elemKey, elemVal,
                                                       _countof(elemVal))) {
                                    if (pos > 0 && pos + 1 < MAX_CMD_LEN) val[pos++] = L' ';
                                    for (size_t c = 0; elemVal[c] && pos + 1 < MAX_CMD_LEN; c++) {
                                        val[pos++] = elemVal[c];
                                    }
                                    isDefined = true;
                                }
                            }
                            val[pos] = L'\0';
                            if (arrLen == 0) isDefined = true;
                        }
                    } else {
                        wchar_t expIdx[256] = {0};
                        ExpandDualVariables(idxRaw, expIdx, _countof(expIdx));
                        long long idxNum = 0;
                        if (!EvaluateMathExpr(TrimWhitespace(expIdx), &idxNum)) {
                            idxNum = _wtoll(TrimWhitespace(expIdx));
                        }
                        wchar_t elemKey[160];
                        swprintf_s(elemKey, _countof(elemKey), L"%s[%lld]", arrBase, idxNum);
                        if (ReadScriptVariable(elemKey, val,
                                               _countof(val))) {
                            isDefined = true;
                        }
                    }
                } else if (wcscmp(actualName, L"?") == 0) {
                    swprintf_s(val, MAX_CMD_LEN, L"%d", g_LastExitCode);
                    isDefined = true;
                } else if (wcscmp(actualName, L"#") == 0) {
                    swprintf_s(val, MAX_CMD_LEN, L"%llu",
                               (unsigned long long)(g_CurrentScript && g_CurrentScript->active ? g_CurrentScript->argCount : 0));
                    isDefined = true;
                } else if (wcscmp(actualName, L"*") == 0 || wcscmp(actualName, L"@") == 0) {
                    if (g_CurrentScript && g_CurrentScript->active) {
                        wcscpy_s(val, MAX_CMD_LEN, g_CurrentScript->allArgs);
                    }
                    isDefined = true;
                } else if (actualName[0] >= L'0' && actualName[0] <= L'9' && actualName[1] == L'\0') {
                    size_t argIdx = (size_t)(actualName[0] - L'0');
                    if (argIdx == 0) {
                        isDefined = true;
                        if (g_CurrentScript && g_CurrentScript->active && g_CurrentScript->args[0]) {
                            wcscpy_s(val, MAX_CMD_LEN, g_CurrentScript->args[0]);
                        }
                    } else if (g_CurrentScript && g_CurrentScript->active && argIdx <= g_CurrentScript->argCount) {
                        if (g_CurrentScript->args[argIdx]) {
                            wcscpy_s(val, MAX_CMD_LEN, g_CurrentScript->args[argIdx]);
                        }
                        isDefined = true;
                    }
                } else {
                    if (ShellGetVariable(actualName, val, MAX_CMD_LEN)) {
                        isDefined = true;
                    } else {
                        if (_wcsicmp(actualName, L"HOME") == 0) {
                            if (GetEnvironmentVariableW(L"USERPROFILE", val, MAX_CMD_LEN) > 0) isDefined = true;
                        } else if (_wcsicmp(actualName, L"USER") == 0) {
                            if (GetEnvironmentVariableW(L"USERNAME", val, MAX_CMD_LEN) > 0) isDefined = true;
                        }
                    }
                }

                if (hasErrorIfUnset) {
                    if (!isDefined || val[0] == L'\0') {
                        wprintf(L"sh: %s: %s\n", actualName, defaultVal[0] ? defaultVal : L"parameter null or not set");
                        g_PosixNounsetError = true;
                        g_LastExitCode = 1;
                    }
                } else if (!hasDefault && !hasAlternative && !isDefined &&
                           g_CurrentScript && g_CurrentScript->active && g_CurrentScript->nounset) {
                    wprintf(L"sh: %s: unbound variable\n", actualName);
                    g_PosixNounsetError = true;
                    g_LastExitCode = 1;
                }

                if (isLength && !isArrayLenExpanded) {
                    wchar_t lenStr[32];
                    swprintf_s(lenStr, _countof(lenStr), L"%zu", wcslen(val));
                    wcscpy_s(val, MAX_CMD_LEN, lenStr);
                } else if (hasDefault) {
                    if (val[0] == L'\0') {
                        wcscpy_s(val, MAX_CMD_LEN, defaultVal);
                        if (assignDefault) {
                            if (IsReadonlyVar(actualName)) {
                                fwprintf(stderr, L"sh: %s: readonly variable\n", actualName);
                            } else {
                                    ShellSetVariable(actualName, defaultVal, false);
                            }
                        }
                    }
                } else if (hasAlternative) {
                    if (val[0] != L'\0') {
                        wcscpy_s(val, MAX_CMD_LEN, defaultVal);
                    } else {
                        val[0] = L'\0';
                    }
                } else if (isReplace) {
                    wchar_t expRepPattern[MAX_CMD_LEN] = {0};
                    wchar_t expReplacement[MAX_CMD_LEN] = {0};
                    ExpandDualVariables(repPattern, expRepPattern, _countof(expRepPattern));
                    ExpandDualVariables(repReplacement, expReplacement, _countof(expReplacement));
                    ApplyPatternReplace(val, MAX_CMD_LEN, expRepPattern, expReplacement, replaceGlobal);
                } else if (caseOp > 0) {
                    ApplyCaseConversion(val, caseOp, casePattern);
                } else if (trimOp > 0) {
                    ApplyPatternTrim(val, trimPattern, trimOp);
                } else if (isSlice) {
                    size_t vLen = wcslen(val);
                    if (sliceOffset < 0) sliceOffset += (long)vLen;
                    if (sliceOffset < 0) sliceOffset = 0;
                    if ((size_t)sliceOffset < vLen) {
                        if (sliceLen < 0 || (size_t)(sliceOffset + sliceLen) > vLen) {
                            sliceLen = (long)(vLen - sliceOffset);
                        }
                        memmove(val, val + sliceOffset, sliceLen * sizeof(wchar_t));
                        val[sliceLen] = L'\0';
                    } else {
                        val[0] = L'\0';
                    }
                }

                bool posixAt = g_CurrentScript && g_CurrentScript->active &&
                               g_CurrentScript->isPosix &&
                               s_StructuredPosixExpansion &&
                               wcscmp(actualName, L"@") == 0;
                if (posixAt) {
                    if (g_CurrentScript->argCount == 0 && inDoubleQuotes) {
                        if (!AppendExpansionChar(dst, dstSize, &di, L'\xFDD0')) break;
                    } else {
                        bool inserted = false;
                        for (size_t i = 1; i <= g_CurrentScript->argCount; i++) {
                            const wchar_t *arg = g_CurrentScript->args[i] ?
                                                 g_CurrentScript->args[i] : L"";
                            if (inDoubleQuotes) {
                                if (inserted &&
                                    (!AppendExpansionChar(dst, dstSize, &di, L'\"') ||
                                     !AppendExpansionChar(dst, dstSize, &di, L' ') ||
                                     !AppendExpansionChar(dst, dstSize, &di, L'\"'))) break;
                                if (!AppendInsideDoubleQuoted(dst, dstSize, &di, arg)) break;
                            } else {
                                if (inserted &&
                                    !AppendExpansionChar(dst, dstSize, &di, L' ')) break;
                                if (!AppendUnquotedExpansion(dst, dstSize, &di, arg)) break;
                            }
                            inserted = true;
                        }
                    }
                } else if (posixQuotes && s_StructuredPosixExpansion) {
                    if (inDoubleQuotes) {
                        if (!AppendInsideDoubleQuoted(dst, dstSize, &di, val)) break;
                    } else if (!AppendUnquotedExpansion(dst, dstSize, &di, val)) {
                        break;
                    }
                } else {
                    for (size_t k = 0; val[k] && di < dstSize - 1; k++) {
                        dst[di++] = val[k];
                    }
                }
                si = bracket ? next + 1 : next;
                continue;
            }
        }
        dst[di++] = src[si++];
    }
    dst[di] = L'\0';
    s_ExpandDepth--;
}

void ExpandBatchPercentVariables(const wchar_t *src, wchar_t *dst, size_t dstSize) {
    bool previous = s_DeferBatchDelayedExpansion;
    s_DeferBatchDelayedExpansion = true;
    ExpandDualVariables(src, dst, dstSize);
    s_DeferBatchDelayedExpansion = previous;
}

static wchar_t g_ReadonlyVars[128][128] = {{0}};
static size_t g_ReadonlyVarCount = 0;

bool IsReadonlyVar(const wchar_t *name) {
    if (!name || !*name) return false;
    wchar_t base[128] = {0};
    const wchar_t *lb = wcschr(name, L'[');
    if (lb && (size_t)(lb - name) < _countof(base)) {
        wcsncpy_s(base, _countof(base), name, (size_t)(lb - name));
        name = base;
    }
    for (size_t i = 0; i < g_ReadonlyVarCount; i++) {
        if (wcscmp(g_ReadonlyVars[i], name) == 0) return true;
    }
    return false;
}

void MarkReadonlyVar(const wchar_t *name) {
    if (!name || !*name || IsReadonlyVar(name)) return;
    if (g_ReadonlyVarCount < 128) {
        wcscpy_s(g_ReadonlyVars[g_ReadonlyVarCount++], 128, name);
    }
}

static int g_MathSuppressStore = 0;

static bool MathParseAssign(const wchar_t **pp, long long *out);

static void MathSkipWs(const wchar_t **pp) {
    while (**pp && iswspace(**pp)) (*pp)++;
}

static void MathStoreVar(const wchar_t *ident, long long v) {
    if (g_MathSuppressStore > 0) return;
    if (IsReadonlyVar(ident)) {
        wprintf(L"sh: %s: readonly variable\n", ident);
        return;
    }
    wchar_t numBuf[64];
    swprintf_s(numBuf, _countof(numBuf), L"%lld", v);
    if (g_CurrentScript && g_CurrentScript->active && g_CurrentScript->isPosix) {
        ShellSetVariable(ident, numBuf, false);
    } else {
        SetEnvironmentVariableW(ident, numBuf);
    }
}

static bool MathParsePrimary(const wchar_t **pp, long long *out) {
    MathSkipWs(pp);
    const wchar_t *p = *pp;
    if (*p == L'(') {
        p++;
        *pp = p;
        long long v = 0;
        if (!MathParseAssign(pp, &v)) return false;
        MathSkipWs(pp);
        if (**pp != L')') return false;
        (*pp)++;
        *out = v;
        return true;
    }
    if ((p[0] == L'+' && p[1] == L'+') || (p[0] == L'-' && p[1] == L'-')) {
        bool isInc = (p[0] == L'+');
        p += 2;
        while (*p && iswspace(*p)) p++;
        if (iswalpha(*p) || *p == L'_') {
            wchar_t ident[128] = {0};
            size_t i = 0;
            while ((iswalnum(*p) || *p == L'_') && i + 1 < _countof(ident)) {
                ident[i++] = *p++;
            }
            ident[i] = L'\0';
            *pp = p;
            wchar_t envVal[128] = {0};
            long long v = 0;
            if (ShellGetVariable(ident, envVal, _countof(envVal))) {
                ParseSignedInteger(envVal, &v);
            }
            v = isInc ? (v + 1) : (v - 1);
            MathStoreVar(ident, v);
            *out = v;
            return true;
        }
        return false;
    }
    if (*p == L'+') {
        (*pp)++;
        return MathParsePrimary(pp, out);
    }
    if (*p == L'-') {
        (*pp)++;
        long long v = 0;
        if (!MathParsePrimary(pp, &v)) return false;
        *out = -v;
        return true;
    }
    if (*p == L'~') {
        (*pp)++;
        long long v = 0;
        if (!MathParsePrimary(pp, &v)) return false;
        *out = ~v;
        return true;
    }
    if (*p == L'!') {
        (*pp)++;
        long long v = 0;
        if (!MathParsePrimary(pp, &v)) return false;
        *out = !v;
        return true;
    }
    if (iswdigit(*p)) {
        wchar_t *end = NULL;
        long long v = wcstoll(p, &end, 0);
        if (end == p) return false;
        *pp = end;
        *out = v;
        return true;
    }
    if (iswalpha(*p) || *p == L'_') {
        wchar_t ident[128] = {0};
        size_t i = 0;
        while ((iswalnum(*p) || *p == L'_') && i + 1 < _countof(ident)) {
            ident[i++] = *p++;
        }
        ident[i] = L'\0';
        *pp = p;
        wchar_t envVal[128] = {0};
        long long v = 0;
        if (ShellGetVariable(ident, envVal, _countof(envVal))) {
            ParseSignedInteger(envVal, &v);
        }
        MathSkipWs(pp);
        if ((*pp)[0] == L'+' && (*pp)[1] == L'+') {
            *pp += 2;
            MathStoreVar(ident, v + 1);
        } else if ((*pp)[0] == L'-' && (*pp)[1] == L'-') {
            *pp += 2;
            MathStoreVar(ident, v - 1);
        }
        *out = v;
        return true;
    }
    return false;
}

static bool MathParseMul(const wchar_t **pp, long long *out) {
    long long left = 0;
    if (!MathParsePrimary(pp, &left)) return false;
    while (1) {
        MathSkipWs(pp);
        wchar_t op = **pp;
        if ((op != L'*' && op != L'/' && op != L'%') || (*pp)[1] == L'=') break;
        (*pp)++;
        long long right = 0;
        if (!MathParsePrimary(pp, &right)) return false;
        if (op == L'*') left *= right;
        else if (op == L'/') {
            if (right == 0 || (left == LLONG_MIN && right == -1)) {
                if (g_MathSuppressStore > 0) left = 0;
                else return false;
            } else {
                left /= right;
            }
        } else {
            if (right == 0 || (left == LLONG_MIN && right == -1)) {
                if (g_MathSuppressStore > 0) left = 0;
                else return false;
            } else {
                left %= right;
            }
        }
    }
    *out = left;
    return true;
}

static bool MathParseAdd(const wchar_t **pp, long long *out) {
    long long left = 0;
    if (!MathParseMul(pp, &left)) return false;
    while (1) {
        MathSkipWs(pp);
        wchar_t op = **pp;
        if ((op != L'+' && op != L'-') || (*pp)[1] == L'=') break;
        (*pp)++;
        long long right = 0;
        if (!MathParseMul(pp, &right)) return false;
        if (op == L'+') left += right;
        else left -= right;
    }
    *out = left;
    return true;
}

static bool MathParseShift(const wchar_t **pp, long long *out) {
    long long left = 0;
    if (!MathParseAdd(pp, &left)) return false;
    while (1) {
        MathSkipWs(pp);
        const wchar_t *p = *pp;
        if (p[0] == L'<' && p[1] == L'<') {
            *pp = p + 2;
            long long right = 0;
            if (!MathParseAdd(pp, &right)) return false;
            left <<= (right & 63);
        } else if (p[0] == L'>' && p[1] == L'>') {
            *pp = p + 2;
            long long right = 0;
            if (!MathParseAdd(pp, &right)) return false;
            left >>= (right & 63);
        } else {
            break;
        }
    }
    *out = left;
    return true;
}

static bool MathParseRel(const wchar_t **pp, long long *out) {
    long long left = 0;
    if (!MathParseShift(pp, &left)) return false;
    while (1) {
        MathSkipWs(pp);
        const wchar_t *p = *pp;
        if (p[0] == L'<' && p[1] == L'=') {
            *pp = p + 2;
            long long right = 0;
            if (!MathParseShift(pp, &right)) return false;
            left = (left <= right) ? 1 : 0;
        } else if (p[0] == L'>' && p[1] == L'=') {
            *pp = p + 2;
            long long right = 0;
            if (!MathParseShift(pp, &right)) return false;
            left = (left >= right) ? 1 : 0;
        } else if (p[0] == L'<' && p[1] != L'<') {
            *pp = p + 1;
            long long right = 0;
            if (!MathParseShift(pp, &right)) return false;
            left = (left < right) ? 1 : 0;
        } else if (p[0] == L'>' && p[1] != L'>') {
            *pp = p + 1;
            long long right = 0;
            if (!MathParseShift(pp, &right)) return false;
            left = (left > right) ? 1 : 0;
        } else {
            break;
        }
    }
    *out = left;
    return true;
}

static bool MathParseEq(const wchar_t **pp, long long *out) {
    long long left = 0;
    if (!MathParseRel(pp, &left)) return false;
    while (1) {
        MathSkipWs(pp);
        const wchar_t *p = *pp;
        if (p[0] == L'=' && p[1] == L'=') {
            *pp = p + 2;
            long long right = 0;
            if (!MathParseRel(pp, &right)) return false;
            left = (left == right) ? 1 : 0;
        } else if (p[0] == L'!' && p[1] == L'=') {
            *pp = p + 2;
            long long right = 0;
            if (!MathParseRel(pp, &right)) return false;
            left = (left != right) ? 1 : 0;
        } else {
            break;
        }
    }
    *out = left;
    return true;
}

static bool MathParseBitAnd(const wchar_t **pp, long long *out) {
    long long left = 0;
    if (!MathParseEq(pp, &left)) return false;
    while (1) {
        MathSkipWs(pp);
        if (**pp != L'&' || (*pp)[1] == L'&') break;
        (*pp)++;
        long long right = 0;
        if (!MathParseEq(pp, &right)) return false;
        left &= right;
    }
    *out = left;
    return true;
}

static bool MathParseBitXor(const wchar_t **pp, long long *out) {
    long long left = 0;
    if (!MathParseBitAnd(pp, &left)) return false;
    while (1) {
        MathSkipWs(pp);
        if (**pp != L'^') break;
        (*pp)++;
        long long right = 0;
        if (!MathParseBitAnd(pp, &right)) return false;
        left ^= right;
    }
    *out = left;
    return true;
}

static bool MathParseBitOr(const wchar_t **pp, long long *out) {
    long long left = 0;
    if (!MathParseBitXor(pp, &left)) return false;
    while (1) {
        MathSkipWs(pp);
        if (**pp != L'|' || (*pp)[1] == L'|') break;
        (*pp)++;
        long long right = 0;
        if (!MathParseBitXor(pp, &right)) return false;
        left |= right;
    }
    *out = left;
    return true;
}

static bool MathParseLogAnd(const wchar_t **pp, long long *out) {
    long long left = 0;
    if (!MathParseBitOr(pp, &left)) return false;
    while (1) {
        MathSkipWs(pp);
        if ((*pp)[0] != L'&' || (*pp)[1] != L'&') break;
        *pp += 2;
        long long right = 0;
        if (!MathParseBitOr(pp, &right)) return false;
        left = (left && right) ? 1 : 0;
    }
    *out = left;
    return true;
}

static bool MathParseLogOr(const wchar_t **pp, long long *out) {
    long long left = 0;
    if (!MathParseLogAnd(pp, &left)) return false;
    while (1) {
        MathSkipWs(pp);
        if ((*pp)[0] != L'|' || (*pp)[1] != L'|') break;
        *pp += 2;
        long long right = 0;
        if (!MathParseLogAnd(pp, &right)) return false;
        left = (left || right) ? 1 : 0;
    }
    *out = left;
    return true;
}

static bool MathParseTernary(const wchar_t **pp, long long *out) {
    long long cond = 0;
    if (!MathParseLogOr(pp, &cond)) return false;
    MathSkipWs(pp);
    if (**pp == L'?') {
        (*pp)++;
        long long trueVal = 0;
        if (!cond) g_MathSuppressStore++;
        bool okTrue = MathParseAssign(pp, &trueVal);
        if (!cond) g_MathSuppressStore--;
        if (!okTrue) return false;
        MathSkipWs(pp);
        if (**pp != L':') return false;
        (*pp)++;
        long long falseVal = 0;
        if (cond) g_MathSuppressStore++;
        bool okFalse = MathParseTernary(pp, &falseVal);
        if (cond) g_MathSuppressStore--;
        if (!okFalse) return false;
        *out = cond ? trueVal : falseVal;
        return true;
    }
    *out = cond;
    return true;
}

static bool MathParseAssign(const wchar_t **pp, long long *out) {
    MathSkipWs(pp);
    const wchar_t *p = *pp;
    if (iswalpha(*p) || *p == L'_') {
        wchar_t ident[128] = {0};
        size_t i = 0;
        const wchar_t *scan = p;
        while ((iswalnum(*scan) || *scan == L'_') && i + 1 < _countof(ident)) {
            ident[i++] = *scan++;
        }
        ident[i] = L'\0';
        while (*scan && iswspace(*scan)) scan++;
        wchar_t op = 0;
        if (scan[0] == L'=' && scan[1] != L'=') {
            op = L'=';
            scan++;
        } else if ((scan[0] == L'+' || scan[0] == L'-' || scan[0] == L'*' || scan[0] == L'/' || scan[0] == L'%') && scan[1] == L'=') {
            op = scan[0];
            scan += 2;
        }
        if (op != 0) {
            *pp = scan;
            long long rhs = 0;
            if (!MathParseAssign(pp, &rhs)) return false;
            long long cur = 0;
            wchar_t envVal[128] = {0};
            if (ShellGetVariable(ident, envVal, _countof(envVal))) {
                ParseSignedInteger(envVal, &cur);
            }
            if (op == L'=') cur = rhs;
            else if (op == L'+') cur += rhs;
            else if (op == L'-') cur -= rhs;
            else if (op == L'*') cur *= rhs;
            else if (op == L'/') {
                if (rhs == 0 || (cur == LLONG_MIN && rhs == -1)) {
                    if (g_MathSuppressStore > 0) cur = 0;
                    else return false;
                } else {
                    cur /= rhs;
                }
            } else if (op == L'%') {
                if (rhs == 0 || (cur == LLONG_MIN && rhs == -1)) {
                    if (g_MathSuppressStore > 0) cur = 0;
                    else return false;
                } else {
                    cur %= rhs;
                }
            }
            MathStoreVar(ident, cur);
            *out = cur;
            return true;
        }
    }
    return MathParseTernary(pp, out);
}

bool EvaluateMathExpr(const wchar_t *expr, long long *outResult) {
    if (!expr || !outResult) return false;
    g_MathSuppressStore = 0;
    const wchar_t *p = expr;
    long long val = 0;
    bool ok = MathParseAssign(&p, &val);
    g_MathSuppressStore = 0;
    if (!ok) return false;
    MathSkipWs(&p);
    if (*p != L'\0') return false;
    *outResult = val;
    return true;
}

int Builtin_Let(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) return 1;
    wchar_t *cursor = args;
    wchar_t tok[MAX_CMD_LEN];
    long long lastVal = 0;
    bool anyEval = false;
    while (ReadTokenEx(&cursor, tok, _countof(tok), true)) {
        wchar_t expTok[MAX_CMD_LEN] = {0};
        ExpandDualVariables(tok, expTok, _countof(expTok));
        if (!EvaluateMathExpr(expTok, &lastVal)) {
            return 1;
        }
        anyEval = true;
    }
    if (!anyEval) return 1;
    return (lastVal != 0) ? 0 : 1;
}

/* ========================================================================= */
/* FLOATING-POINT / FRACTIONAL ARITHMETIC PARSER & EVALUATOR                 */
/* ========================================================================= */

static void FloatSkipWs(const wchar_t **pp) {
    while (**pp && iswspace(**pp)) (*pp)++;
}

static bool FloatParseAdd(const wchar_t **pp, double *out);

static bool FloatParsePrimary(const wchar_t **pp, double *out) {
    FloatSkipWs(pp);
    const wchar_t *p = *pp;

    if (*p == L'(') {
        (*pp)++;
        double v = 0.0;
        if (!FloatParseAdd(pp, &v)) return false;
        FloatSkipWs(pp);
        if (**pp != L')') return false;
        (*pp)++;
        *out = v;
        return true;
    }
    if (*p == L'+') {
        (*pp)++;
        return FloatParsePrimary(pp, out);
    }
    if (*p == L'-') {
        (*pp)++;
        double v = 0.0;
        if (!FloatParsePrimary(pp, &v)) return false;
        *out = -v;
        return true;
    }

    /* Named constants, functions, or variables */
    if (iswalpha(*p) || *p == L'_') {
        wchar_t ident[64] = {0};
        size_t idx = 0;
        while ((iswalnum(*p) || *p == L'_') && idx + 1 < _countof(ident)) {
            ident[idx++] = *p++;
        }
        ident[idx] = L'\0';
        *pp = p;
        FloatSkipWs(pp);

        /* Function calls: func(arg) */
        if (**pp == L'(') {
            (*pp)++;
            double arg = 0.0;
            if (!FloatParseAdd(pp, &arg)) return false;
            FloatSkipWs(pp);
            if (**pp != L')') return false;
            (*pp)++;

            if (_wcsicmp(ident, L"sqrt") == 0) {
                if (arg < 0.0) return false;
                *out = sqrt(arg);
                return true;
            } else if (_wcsicmp(ident, L"abs") == 0 || _wcsicmp(ident, L"fabs") == 0) {
                *out = fabs(arg);
                return true;
            } else if (_wcsicmp(ident, L"sin") == 0) {
                *out = sin(arg);
                return true;
            } else if (_wcsicmp(ident, L"cos") == 0) {
                *out = cos(arg);
                return true;
            } else if (_wcsicmp(ident, L"tan") == 0) {
                *out = tan(arg);
                return true;
            } else if (_wcsicmp(ident, L"log") == 0 || _wcsicmp(ident, L"ln") == 0) {
                if (arg <= 0.0) return false;
                *out = log(arg);
                return true;
            } else if (_wcsicmp(ident, L"log10") == 0) {
                if (arg <= 0.0) return false;
                *out = log10(arg);
                return true;
            } else if (_wcsicmp(ident, L"exp") == 0) {
                *out = exp(arg);
                return true;
            } else if (_wcsicmp(ident, L"round") == 0) {
                *out = round(arg);
                return true;
            } else if (_wcsicmp(ident, L"floor") == 0) {
                *out = floor(arg);
                return true;
            } else if (_wcsicmp(ident, L"ceil") == 0) {
                *out = ceil(arg);
                return true;
            }
            return false;
        }

        /* Constants */
        if (_wcsicmp(ident, L"pi") == 0) {
            *out = 3.14159265358979323846;
            return true;
        }
        if (_wcsicmp(ident, L"e") == 0) {
            *out = 2.71828182845904523536;
            return true;
        }

        /* Environment variable fallback */
        wchar_t envVal[128] = {0};
        if (ShellGetVariable(ident, envVal, _countof(envVal))) {
            wchar_t *end = NULL;
            double v = wcstod(envVal, &end);
            if (end != envVal) {
                *out = v;
                return true;
            }
        }
        *out = 0.0;
        return true;
    }

    /* Numeric literal: integer, fractional or scientific */
    if (iswdigit(*p) || *p == L'.') {
        wchar_t *end = NULL;
        double v = wcstod(p, &end);
        if (end == p) return false;
        *pp = end;
        *out = v;
        return true;
    }

    return false;
}

static bool FloatParsePower(const wchar_t **pp, double *out) {
    double left = 0.0;
    if (!FloatParsePrimary(pp, &left)) return false;
    while (1) {
        FloatSkipWs(pp);
        const wchar_t *p = *pp;
        if (*p == L'^' || (p[0] == L'*' && p[1] == L'*')) {
            if (*p == L'^') *pp = p + 1;
            else *pp = p + 2;
            double right = 0.0;
            if (!FloatParsePrimary(pp, &right)) return false;
            left = pow(left, right);
        } else {
            break;
        }
    }
    *out = left;
    return true;
}

static bool FloatParseMul(const wchar_t **pp, double *out) {
    double left = 0.0;
    if (!FloatParsePower(pp, &left)) return false;
    while (1) {
        FloatSkipWs(pp);
        const wchar_t *p = *pp;
        if (p[0] == L'*' && p[1] == L'*') break;
        wchar_t op = *p;
        if (op != L'*' && op != L'/' && op != L'%') break;
        (*pp)++;
        double right = 0.0;
        if (!FloatParsePower(pp, &right)) return false;
        if (op == L'*') {
            left *= right;
        } else if (op == L'/') {
            if (right == 0.0) return false;
            left /= right;
        } else {
            if (right == 0.0) return false;
            left = fmod(left, right);
        }
    }
    *out = left;
    return true;
}

static bool FloatParseAdd(const wchar_t **pp, double *out) {
    double left = 0.0;
    if (!FloatParseMul(pp, &left)) return false;
    while (1) {
        FloatSkipWs(pp);
        wchar_t op = **pp;
        if (op != L'+' && op != L'-') break;
        (*pp)++;
        double right = 0.0;
        if (!FloatParseMul(pp, &right)) return false;
        if (op == L'+') left += right;
        else left -= right;
    }
    *out = left;
    return true;
}

bool EvaluateFloatExpr(const wchar_t *expr, double *outResult) {
    if (!expr || !outResult) return false;
    const wchar_t *p = expr;
    double val = 0.0;
    if (!FloatParseAdd(&p, &val)) return false;
    FloatSkipWs(&p);
    if (*p != L'\0') return false;
    *outResult = val;
    return true;
}

static void FormatFloatResult(double val, int precision, wchar_t *out, size_t outSize) {
    if (precision >= 0) {
        /* Truncates toward zero like bc's scale; the tolerance keeps exact results such as 0.3*10 from losing a digit. */
        double factor = pow(10.0, precision);
        double scaled = val * factor;
        double nearest = round(scaled);
        if (fabs(scaled - nearest) < 1e-9 * fmax(1.0, fabs(scaled))) {
            scaled = nearest;
        } else {
            scaled = trunc(scaled);
        }
        wchar_t fmt[32];
        swprintf_s(fmt, _countof(fmt), L"%%.%dlf", precision);
        swprintf_s(out, outSize, fmt, scaled / factor);
    } else {
        swprintf_s(out, outSize, L"%.10g", val);
        if (wcschr(out, L'.') && !wcschr(out, L'e') && !wcschr(out, L'E')) {
            size_t l = wcslen(out);
            while (l > 0 && out[l - 1] == L'0') {
                out[--l] = L'\0';
            }
            if (l > 0 && out[l - 1] == L'.') {
                out[--l] = L'\0';
            }
        }
    }
}

int Builtin_Calc(wchar_t *args) {
    wchar_t *expr = TrimWhitespace(args);
    int precision = -1;

    if (_wcsnicmp(expr, L"-p ", 3) == 0 || _wcsnicmp(expr, L"/p ", 3) == 0) {
        expr = TrimWhitespace(expr + 3);
        wchar_t precTok[32] = {0};
        wchar_t *cur = expr;
        if (ReadTokenEx(&cur, precTok, _countof(precTok), true)) {
            long long pVal = 0;
            if (ParseSignedInteger(precTok, &pVal) && pVal >= 0 && pVal <= 20) {
                precision = (int)pVal;
                expr = TrimWhitespace(cur);
            }
        }
    }

    if (*expr) {
        double res = 0.0;
        if (!EvaluateFloatExpr(expr, &res)) {
            wprintf(L"Error: Invalid mathematical expression '%s'\n", expr);
            return 1;
        }
        wchar_t outBuf[64];
        FormatFloatResult(res, precision, outBuf, _countof(outBuf));
        wprintf(L"%s\n", outBuf);
        return 0;
    }

    /* If no argument provided, check if stdin is piped */
    if (!_isatty(_fileno(stdin))) {
        wchar_t line[MAX_CMD_LEN];
        int lastRc = 0;
        while (fgetws(line, _countof(line), stdin)) {
            wchar_t *trimLine = TrimWhitespace(line);
            if (!*trimLine) continue;
            double res = 0.0;
            if (EvaluateFloatExpr(trimLine, &res)) {
                wchar_t outBuf[64];
                FormatFloatResult(res, precision, outBuf, _countof(outBuf));
                wprintf(L"%s\n", outBuf);
            } else {
                wprintf(L"Error: Invalid expression '%s'\n", trimLine);
                lastRc = 1;
            }
        }
        return lastRc;
    }

    wprintf(L"Usage: calc [-p <precision>] <expression>  (alias: bc)\n");
    wprintf(L"Examples: calc 100 * 45 / 3.1415\n");
    wprintf(L"          calc sqrt(144) + 2.5 ^ 3\n");
    wprintf(L"          calc -p 4 22 / 7\n");
    wprintf(L"          echo 2.5 * 4 | calc\n");
    return 1;
}

/* POSIX BRE for expr match/":": '.', [sets], \( \) groups (up to 9), \| alternation, and the quantifiers
   * \+ \? \{m,n\}. Leading '^' anchors the pattern, '$' anchors at the end or before \) or \|.
   Matching is an anchored backtracking search that keeps the longest match. */
#define RE_MAX_NODES 512
#define RE_MAX_REPEAT 255
/* Matching recurses once per step, so it aborts once its own C stack usage exceeds this budget (the exe reserves 8 MB). */
#define RE_STACK_BUDGET (4 * 1024 * 1024)
#define RE_STEP_LIMIT 5000000L
enum { RE_N_CHAR, RE_N_ANY, RE_N_SET, RE_N_EOL, RE_N_GROUP, RE_N_ALT, RE_N_CAT, RE_N_REP };

typedef struct ReNode {
    int kind;
    wchar_t ch;
    const wchar_t *set;
    size_t setLen;
    bool negate;
    int group;
    int min;
    int max;   /* -1 means unbounded */
    int child; /* first child, or -1 */
    int next;  /* next sibling in a CAT or ALT list, or -1 */
} ReNode;

typedef struct ReParser {
    const wchar_t *p;
    ReNode nodes[RE_MAX_NODES];
    int count;
    int groups;
    int depth;
    bool error;
} ReParser;

/* Continuations: what to match after the current node. */
enum { RK_LIST, RK_GROUP, RK_REP };
typedef struct ReCont {
    int kind;
    int node;
    int count;
    size_t pos;
    const struct ReCont *next;
} ReCont;

typedef struct ReMatch {
    const ReNode *nodes;
    const wchar_t *text;
    size_t textLen;
    size_t capStart[10];
    size_t capEnd[10];
    size_t mCapStart[10];
    size_t mCapEnd[10];
    size_t matchEnd;
    bool matched;
    uintptr_t stackBase;
    long steps;
    bool aborted;
} ReMatch;

static int ReNewNode(ReParser *ps, int kind) {
    if (ps->count >= RE_MAX_NODES) {
        ps->error = true;
        return -1;
    }
    ReNode *nd = &ps->nodes[ps->count];
    memset(nd, 0, sizeof(*nd));
    nd->kind = kind;
    nd->child = -1;
    nd->next = -1;
    return ps->count++;
}

static int ReParseAlt(ReParser *ps);

static int ReReadNum(const wchar_t **q) {
    int v = -1;
    while (**q >= L'0' && **q <= L'9') {
        v = (v < 0 ? 0 : v) * 10 + (**q - L'0');
        if (v > RE_MAX_REPEAT + 1) v = RE_MAX_REPEAT + 1;
        (*q)++;
    }
    return v;
}

/* Parses the body of \{m,n\} after the opening brace. Missing m is 0, missing n with a comma is unbounded. */
static bool ReParseBounds(ReParser *ps, int *outMin, int *outMax) {
    const wchar_t *q = ps->p;
    int lo = ReReadNum(&q);
    int hi = lo;
    if (*q == L',') {
        q++;
        hi = ReReadNum(&q);
    } else if (lo < 0) {
        return false;
    }
    if (q[0] != L'\\' || q[1] != L'}') return false;
    if (lo < 0) lo = 0;
    if (hi >= 0 && hi < lo) return false;
    if (lo > RE_MAX_REPEAT || hi > RE_MAX_REPEAT) return false;
    ps->p = q + 2;
    *outMin = lo;
    *outMax = hi;
    return true;
}

/* Index of the ':' in a "[:name:]" class starting at s[i], or 0 when there is none. */
static size_t ReClassEnd(const wchar_t *s, size_t len, size_t i) {
    if (i + 1 >= len || s[i] != L'[' || s[i + 1] != L':') return 0;
    for (size_t j = i + 2; j + 1 < len; j++) {
        if (s[j] == L':' && s[j + 1] == L']') return j;
    }
    return 0;
}

/* Maps a POSIX class name such as "digit" to a wctype descriptor, or 0 when unknown. */
static wctype_t ReClassDesc(const wchar_t *name, size_t len) {
    char buf[16];
    if (len == 0 || len >= sizeof(buf)) return 0;
    for (size_t i = 0; i < len; i++) {
        if (name[i] > 127) return 0;
        buf[i] = (char)name[i];
    }
    buf[len] = '\0';
    return wctype(buf);
}

static void ReParseSet(ReParser *ps, int n) {
    const wchar_t *q = ps->p + 1;
    ReNode *nd = &ps->nodes[n];
    if (*q == L'^') {
        nd->negate = true;
        q++;
    }
    const wchar_t *setStart = q;
    if (*q == L']') q++;
    while (*q && *q != L']') {
        if (q[0] == L'[' && q[1] == L':') {
            const wchar_t *e = wcsstr(q + 2, L":]");
            if (e) {
                if (!ReClassDesc(q + 2, (size_t)(e - (q + 2)))) {
                    ps->error = true;
                    return;
                }
                q = e + 2;
                continue;
            }
        }
        q++;
    }
    if (!*q) {
        ps->error = true;
        return;
    }
    nd->set = setStart;
    nd->setLen = (size_t)(q - setStart);
    ps->p = q + 1;
}

static int ReParseAtom(ReParser *ps) {
    const wchar_t *p = ps->p;
    int n;
    if (p[0] == L'\\') {
        wchar_t c = p[1];
        if (c == L'\0' || c == L'{') {
            ps->error = true;
            return -1;
        }
        if (c == L'(') {
            if (ps->groups >= 9) {
                ps->error = true;
                return -1;
            }
            ps->p += 2;
            int g = ++ps->groups;
            ps->depth++;
            int child = ReParseAlt(ps);
            if (ps->error) return -1;
            ps->depth--;
            if (ps->p[0] != L'\\' || ps->p[1] != L')') {
                ps->error = true;
                return -1;
            }
            ps->p += 2;
            n = ReNewNode(ps, RE_N_GROUP);
            if (n < 0) return -1;
            ps->nodes[n].group = g;
            ps->nodes[n].child = child;
            return n;
        }
        n = ReNewNode(ps, RE_N_CHAR);
        if (n < 0) return -1;
        ps->nodes[n].ch = c;
        ps->p += 2;
        return n;
    }
    if (p[0] == L'.') {
        n = ReNewNode(ps, RE_N_ANY);
    } else if (p[0] == L'[') {
        n = ReNewNode(ps, RE_N_SET);
        if (n < 0) return -1;
        ReParseSet(ps, n);
        return ps->error ? -1 : n;
    } else if (p[0] == L'$' && (p[1] == L'\0' || (p[1] == L'\\' && (p[2] == L')' || p[2] == L'|')))) {
        n = ReNewNode(ps, RE_N_EOL);
    } else {
        n = ReNewNode(ps, RE_N_CHAR);
        if (n >= 0) ps->nodes[n].ch = p[0];
    }
    if (n < 0) return -1;
    ps->p++;
    return n;
}

static int ReParseCat(ReParser *ps) {
    int head = -1;
    int tail = -1;
    while (*ps->p) {
        if (ps->p[0] == L'\\' && ps->p[1] == L'|') break;
        if (ps->p[0] == L'\\' && ps->p[1] == L')') {
            if (ps->depth == 0) ps->error = true;
            break;
        }
        int atom = ReParseAtom(ps);
        if (ps->error) return -1;
        for (;;) {
            const wchar_t *p = ps->p;
            int min, max;
            if (p[0] == L'*') {
                min = 0; max = -1; ps->p++;
            } else if (p[0] == L'\\' && p[1] == L'+') {
                min = 1; max = -1; ps->p += 2;
            } else if (p[0] == L'\\' && p[1] == L'?') {
                min = 0; max = 1; ps->p += 2;
            } else if (p[0] == L'\\' && p[1] == L'{') {
                ps->p += 2;
                if (!ReParseBounds(ps, &min, &max)) {
                    ps->error = true;
                    return -1;
                }
            } else {
                break;
            }
            int rep = ReNewNode(ps, RE_N_REP);
            if (rep < 0) return -1;
            ps->nodes[rep].min = min;
            ps->nodes[rep].max = max;
            ps->nodes[rep].child = atom;
            atom = rep;
        }
        if (head < 0) head = atom;
        else ps->nodes[tail].next = atom;
        tail = atom;
    }
    int cat = ReNewNode(ps, RE_N_CAT);
    if (cat < 0) return -1;
    ps->nodes[cat].child = head;
    return cat;
}

static int ReParseAlt(ReParser *ps) {
    int first = ReParseCat(ps);
    if (ps->error) return -1;
    int last = first;
    while (ps->p[0] == L'\\' && ps->p[1] == L'|') {
        ps->p += 2;
        int alt = ReParseCat(ps);
        if (ps->error) return -1;
        ps->nodes[last].next = alt;
        last = alt;
    }
    if (last == first) return first;
    int n = ReNewNode(ps, RE_N_ALT);
    if (n < 0) return -1;
    ps->nodes[n].child = first;
    return n;
}


static bool ReMatchNode(ReMatch *m, int n, size_t pos, const ReCont *k);
static bool ReMatchList(ReMatch *m, int first, size_t pos, const ReCont *k);
static bool ReRepStep(ReMatch *m, int r, int count, size_t pos, const ReCont *k);

static bool ReSetMatches(const ReNode *nd, wchar_t c) {
    bool in = false;
    for (size_t i = 0; i < nd->setLen; i++) {
        size_t e = ReClassEnd(nd->set, nd->setLen, i);
        if (e) {
            wctype_t desc = ReClassDesc(nd->set + i + 2, e - i - 2);
            if (desc && iswctype(c, desc)) in = true;
            i = e + 1;
        } else if (i + 2 < nd->setLen && nd->set[i + 1] == L'-') {
            if (c >= nd->set[i] && c <= nd->set[i + 2]) in = true;
            i += 2;
        } else if (nd->set[i] == c) {
            in = true;
        }
    }
    return in != nd->negate;
}

/* Runs continuation k at pos. A null continuation records a complete match. Returns true to stop the search. */
static bool ReRun(ReMatch *m, const ReCont *k, size_t pos) {
    if (!k) {
        if (!m->matched || pos > m->matchEnd) {
            m->matched = true;
            m->matchEnd = pos;
            memcpy(m->mCapStart, m->capStart, sizeof(m->capStart));
            memcpy(m->mCapEnd, m->capEnd, sizeof(m->capEnd));
        }
        return m->matchEnd == m->textLen;
    }
    switch (k->kind) {
    case RK_LIST:
        return ReMatchList(m, k->node, pos, k->next);
    case RK_GROUP: {
        size_t oldStart = m->capStart[k->node];
        size_t oldEnd = m->capEnd[k->node];
        m->capStart[k->node] = k->pos;
        m->capEnd[k->node] = pos;
        if (ReRun(m, k->next, pos)) return true;
        m->capStart[k->node] = oldStart;
        m->capEnd[k->node] = oldEnd;
        return false;
    }
    case RK_REP: {
        int newCount = k->count + 1;
        /* An empty iteration beyond the minimum cannot make progress, so reject it. */
        if (pos == k->pos && newCount > m->nodes[k->node].min) return false;
        return ReRepStep(m, k->node, newCount, pos, k->next);
    }
    }
    return false;
}

static bool ReMatchList(ReMatch *m, int first, size_t pos, const ReCont *k) {
    if (first < 0) return ReRun(m, k, pos);
    ReCont kl = {.kind = RK_LIST, .node = m->nodes[first].next, .next = k};
    return ReMatchNode(m, first, pos, &kl);
}

/* Tries one more iteration of repeat node r (greedy), then stops if count meets the minimum. */
static bool ReRepStep(ReMatch *m, int r, int count, size_t pos, const ReCont *k) {
    const ReNode *nd = &m->nodes[r];
    if (nd->max < 0 || count < nd->max) {
        ReCont kr = {.kind = RK_REP, .node = r, .count = count, .pos = pos, .next = k};
        if (ReMatchNode(m, nd->child, pos, &kr)) return true;
        if (m->aborted) return false;
    }
    if (count >= nd->min) return ReRun(m, k, pos);
    return false;
}

/* Matches one character against a CHAR, ANY or SET node. */
static bool ReAtomMatchesChar(const ReNode *nd, wchar_t c) {
    switch (nd->kind) {
    case RE_N_CHAR: return c == nd->ch;
    case RE_N_ANY: return true;
    case RE_N_SET: return ReSetMatches(nd, c);
    default: return false;
    }
}

static bool ReMatchBody(ReMatch *m, int n, size_t pos, const ReCont *k) {
    const ReNode *nd = &m->nodes[n];
    switch (nd->kind) {
    case RE_N_CHAR:
        return pos < m->textLen && m->text[pos] == nd->ch && ReRun(m, k, pos + 1);
    case RE_N_ANY:
        return pos < m->textLen && ReRun(m, k, pos + 1);
    case RE_N_SET:
        return pos < m->textLen && ReSetMatches(nd, m->text[pos]) && ReRun(m, k, pos + 1);
    case RE_N_EOL:
        return pos == m->textLen && ReRun(m, k, pos);
    case RE_N_GROUP: {
        ReCont kg = {.kind = RK_GROUP, .node = nd->group, .pos = pos, .next = k};
        return ReMatchNode(m, nd->child, pos, &kg);
    }
    case RE_N_ALT:
        for (int a = nd->child; a >= 0; a = m->nodes[a].next) {
            if (ReMatchNode(m, a, pos, k)) return true;
        }
        return false;
    case RE_N_CAT:
        return ReMatchList(m, nd->child, pos, k);
    case RE_N_REP: {
        const ReNode *c = &m->nodes[nd->child];
        if (c->kind == RE_N_CHAR || c->kind == RE_N_ANY || c->kind == RE_N_SET) {
            /* Single-character repeats iterate instead of recursing per character. */
            size_t cnt = 0;
            while ((nd->max < 0 || cnt < (size_t)nd->max) && pos + cnt < m->textLen &&
                   ReAtomMatchesChar(c, m->text[pos + cnt])) {
                cnt++;
            }
            if (cnt < (size_t)nd->min) return false;
            for (size_t i = cnt + 1; i-- > (size_t)nd->min;) {
                if (ReRun(m, k, pos + i)) return true;
                if (m->aborted) return false;
            }
            return false;
        }
        return ReRepStep(m, n, 0, pos, k);
    }
    }
    return false;
}

static bool ReMatchNode(ReMatch *m, int n, size_t pos, const ReCont *k) {
    if (m->aborted) return false;
    char probe;
    if ((uintptr_t)&probe + RE_STACK_BUDGET < m->stackBase || ++m->steps > RE_STEP_LIMIT) {
        m->aborted = true;
        return false;
    }
    return ReMatchBody(m, n, pos, k);
}

struct RegexProgram {
    ReParser ps;
    int root;
    bool anchored; /* a leading ^ pins the match to position 0 */
};

static bool ReCompileInto(RegexProgram *prog, const wchar_t *re) {
    prog->anchored = *re == L'^';
    prog->ps.p = prog->anchored ? re + 1 : re;
    prog->ps.count = 0;
    prog->ps.groups = 0;
    prog->ps.depth = 0;
    prog->ps.error = false;
    prog->root = ReParseAlt(&prog->ps);
    return !prog->ps.error;
}

RegexProgram *RegexCompile(const wchar_t *re) {
    RegexProgram *prog = calloc(1, sizeof(*prog));
    if (prog && !ReCompileInto(prog, re)) {
        free(prog);
        return NULL;
    }
    return prog;
}

void RegexFree(RegexProgram *prog) {
    free(prog);
}

static void ReInitMatch(ReMatch *m, const RegexProgram *prog, const wchar_t *str) {
    char base;
    memset(m, 0, sizeof(*m));
    m->stackBase = (uintptr_t)&base;
    m->nodes = prog->ps.nodes;
    m->text = str;
    m->textLen = wcslen(str);
    for (int i = 0; i < 10; i++) m->capEnd[i] = m->mCapEnd[i] = SIZE_MAX;
}

/* Unanchored search: returns 1 when str contains a match, 0 when it does not, -1 when the pattern is too complex for this line. */
int RegexSearch(const RegexProgram *prog, const wchar_t *str) {
    ReMatch m;
    ReInitMatch(&m, prog, str);
    size_t last = prog->anchored ? 0 : m.textLen;
    for (size_t start = 0; start <= last; start++) {
        m.steps = 0;
        ReMatchNode(&m, prog->root, start, NULL);
        if (m.aborted) return -1;
        if (m.matched) return 1;
    }
    return 0;
}

/* expr STR : REGEX and expr match STR REGEX. Prints the match length, or the first group's text when the pattern has \( \). */
static int ExprRegexOp(const wchar_t *str, const wchar_t *re) {
    RegexProgram prog;
    if (!ReCompileInto(&prog, re)) {
        wprintf(L"expr: invalid regular expression '%s'\n", re);
        return 2;
    }
    ReMatch m;
    ReInitMatch(&m, &prog, str);
    ReMatchNode(&m, prog.root, 0, NULL);
    if (m.aborted) {
        wprintf(L"expr: regular expression too complex '%s'\n", re);
        return 2;
    }

    if (prog.ps.groups > 0) {
        if (m.matched && m.mCapEnd[1] != SIZE_MAX) {
            size_t b = m.mCapStart[1];
            size_t e = m.mCapEnd[1];
            wprintf(L"%.*s\n", (int)(e - b), str + b);
            return e == b ? 1 : 0;
        }
        wprintf(L"\n");
        return 1;
    }
    size_t len = m.matched ? m.matchEnd : 0;
    wprintf(L"%zu\n", len);
    return len == 0 ? 1 : 0;
}

/* POSIX/BSD expr string operators: length STR, index STR CHARS, substr STR POS LEN, match STR REGEX, STR : REGEX.
   Returns false when the text is not exactly one of these forms so arithmetic parsing proceeds. */
static bool ExprTryStringFunc(wchar_t *trimmed, int *outRc) {
    wchar_t *cur = trimmed;
    wchar_t kw[MAX_CMD_LEN] = {0};
    if (!ReadTokenEx(&cur, kw, _countof(kw), true)) return false;

    wchar_t *afterFirst = cur;
    wchar_t colonTok[4] = {0};
    if (ReadTokenEx(&cur, colonTok, _countof(colonTok), true) && wcscmp(colonTok, L":") == 0) {
        wchar_t re[MAX_CMD_LEN];
        if (!ReadTokenEx(&cur, re, _countof(re), true) || *TrimWhitespace(cur)) return false;
        *outRc = ExprRegexOp(kw, re);
        return true;
    }
    cur = afterFirst;

    if (wcscmp(kw, L"match") == 0) {
        wchar_t str[MAX_CMD_LEN];
        wchar_t re[MAX_CMD_LEN];
        if (!ReadTokenEx(&cur, str, _countof(str), true) ||
            !ReadTokenEx(&cur, re, _countof(re), true) || *TrimWhitespace(cur)) return false;
        *outRc = ExprRegexOp(str, re);
        return true;
    }

    if (wcscmp(kw, L"length") == 0) {
        wchar_t str[MAX_CMD_LEN];
        if (!ReadTokenEx(&cur, str, _countof(str), true) || *TrimWhitespace(cur)) return false;
        wprintf(L"%zu\n", wcslen(str));
        *outRc = 0;
        return true;
    }

    if (wcscmp(kw, L"index") == 0) {
        wchar_t str[MAX_CMD_LEN];
        wchar_t chars[MAX_CMD_LEN];
        if (!ReadTokenEx(&cur, str, _countof(str), true) ||
            !ReadTokenEx(&cur, chars, _countof(chars), true) || *TrimWhitespace(cur)) return false;
        size_t pos = wcscspn(str, chars);
        if (pos < wcslen(str)) wprintf(L"%zu\n", pos + 1);
        else wprintf(L"0\n");
        *outRc = 0;
        return true;
    }

    if (wcscmp(kw, L"substr") == 0) {
        wchar_t str[MAX_CMD_LEN];
        wchar_t posTok[32];
        wchar_t lenTok[32];
        if (!ReadTokenEx(&cur, str, _countof(str), true) ||
            !ReadTokenEx(&cur, posTok, _countof(posTok), true) ||
            !ReadTokenEx(&cur, lenTok, _countof(lenTok), true) || *TrimWhitespace(cur)) return false;
        long long pos = 0, len = 0;
        bool okPos = ParseSignedInteger(posTok, &pos);
        bool okLen = ParseSignedInteger(lenTok, &len);
        size_t slen = wcslen(str);
        if (!okPos || !okLen || pos < 1 || len < 1 || (size_t)pos > slen) {
            wprintf(L"\n");
            *outRc = 1;
            return true;
        }
        size_t avail = slen - (size_t)pos + 1;
        size_t take = ((size_t)len < avail) ? (size_t)len : avail;
        wprintf(L"%.*s\n", (int)take, str + pos - 1);
        *outRc = 0;
        return true;
    }

    return false;
}

int Builtin_Expr(wchar_t *args) {
    wchar_t *trimmed = TrimWhitespace(args);
    if (!*trimmed) {
        wprintf(L"Usage: expr <expression>\n");
        return 1;
    }

    int strRc = 0;
    if (ExprTryStringFunc(trimmed, &strRc)) return strRc;

    /* If expression contains decimal point or fractional math, evaluate as float */
    if (wcschr(trimmed, L'.')) {
        double fres = 0.0;
        if (EvaluateFloatExpr(trimmed, &fres)) {
            wchar_t outBuf[64];
            FormatFloatResult(fres, -1, outBuf, _countof(outBuf));
            wprintf(L"%s\n", outBuf);
            return 0;
        }
    }

    long long res = 0;
    if (EvaluateMathExpr(trimmed, &res)) {
        wprintf(L"%lld\n", res);
        return 0;
    }

    /* Fallback to float evaluation if integer parse failed */
    double fres = 0.0;
    if (EvaluateFloatExpr(trimmed, &fres)) {
        wchar_t outBuf[64];
        FormatFloatResult(fres, -1, outBuf, _countof(outBuf));
        wprintf(L"%s\n", outBuf);
        return 0;
    }

    wprintf(L"Usage: expr <expression>\n");
    return 1;
}

int Builtin_Echo(wchar_t *args) {
    if (!args || wcslen(args) == 0) {
        wprintf(L"ECHO is %s.\n", g_EchoOn ? L"on" : L"off");
        return 0;
    }
    if (_wcsicmp(args, L"off") == 0) {
        g_EchoOn = FALSE;
    } else if (_wcsicmp(args, L"on") == 0) {
        g_EchoOn = TRUE;
    } else {
        if (g_CurrentScript && g_CurrentScript->active && g_CurrentScript->isPosix) {
            wchar_t *cursor = args;
            wchar_t token[MAX_CMD_LEN] = {0};
            bool first = true;
            while (ReadTokenEx(&cursor, token, _countof(token), true)) {
                if (!first) wprintf(L" ");
                wprintf(L"%s", token);
                first = false;
            }
            wprintf(L"\n");
        } else {
            wprintf(L"%s\n", args);
        }
    }
    return 0;
}

bool ParseAndExecuteArrayAssign(const wchar_t *line) {
    if (!line || !(iswalpha(line[0]) || line[0] == L'_')) return false;
    const wchar_t *p = line;
    wchar_t arrName[128] = {0};
    size_t ni = 0;
    while (*p && (iswalnum(*p) || *p == L'_') && ni + 1 < _countof(arrName)) {
        arrName[ni++] = *p++;
    }
    arrName[ni] = L'\0';
    if (ni == 0) return false;

    if (p[0] == L'=' && p[1] == L'(') {
        p += 2;
        const wchar_t *closeP = NULL;
        bool inQ = false;
        wchar_t qC = 0;
        for (const wchar_t *sc = p; *sc; sc++) {
            if (!inQ && (*sc == L'"' || *sc == L'\'')) {
                inQ = true;
                qC = *sc;
            } else if (inQ && *sc == qC) {
                inQ = false;
            } else if (!inQ && *sc == L')') {
                closeP = sc;
                break;
            }
        }
        if (!closeP) return false;
        const wchar_t *afterClose = closeP + 1;
        while (*afterClose == L' ' || *afterClose == L'\t') afterClose++;
        if (*afterClose != L'\0') return false;

        if (IsReadonlyVar(arrName)) {
            wprintf(L"sh: %s: readonly variable\n", arrName);
            g_LastExitCode = 1;
            return true;
        }
        wchar_t inner[MAX_CMD_LEN] = {0};
        size_t ilen = (size_t)(closeP - p);
        if (ilen >= _countof(inner)) ilen = _countof(inner) - 1;
        wcsncpy_s(inner, _countof(inner), p, ilen);

        wchar_t expInner[MAX_CMD_LEN] = {0};
        ExpandDualVariables(inner, expInner, _countof(expInner));

        wchar_t lenKey[160];
        swprintf_s(lenKey, _countof(lenKey), L"%s__CMDC_LEN", arrName);
        wchar_t oldLenStr[32] = {0};
        if (ReadScriptVariable(lenKey, oldLenStr, _countof(oldLenStr))) {
            long long oldLen = _wtoll(oldLenStr);
            for (long long oi = 0; oi < oldLen; oi++) {
                wchar_t elemKey[160];
                swprintf_s(elemKey, _countof(elemKey), L"%s[%lld]", arrName, oi);
                RemoveScriptVariable(elemKey);
            }
        }

        wchar_t *cur = expInner;
        wchar_t tok[MAX_CMD_LEN];
        long long idx = 0;
        while (ReadTokenEx(&cur, tok, _countof(tok), true)) {
            size_t tl = wcslen(tok);
            if (tl >= 2 && ((tok[0] == L'"' && tok[tl - 1] == L'"') || (tok[0] == L'\'' && tok[tl - 1] == L'\''))) {
                tok[tl - 1] = L'\0';
                memmove(tok, tok + 1, (tl - 1) * sizeof(wchar_t));
            }
            wchar_t elemKey[160];
            swprintf_s(elemKey, _countof(elemKey), L"%s[%lld]", arrName, idx);
            StoreScriptVariable(elemKey, tok);
            idx++;
        }
        wchar_t newLenStr[32];
        swprintf_s(newLenStr, _countof(newLenStr), L"%lld", idx);
        StoreScriptVariable(lenKey, newLenStr);
        g_LastExitCode = 0;
        return true;
    } else if (*p == L'[') {
        const wchar_t *rb = wcschr(p + 1, L']');
        if (!rb || rb[1] != L'=') return false;
        bool inQ = false;
        wchar_t qC = 0;
        for (const wchar_t *sc = rb + 2; *sc; sc++) {
            if (!inQ && (*sc == L'"' || *sc == L'\'')) {
                inQ = true;
                qC = *sc;
            } else if (inQ && *sc == qC) {
                inQ = false;
            } else if (!inQ && (*sc == L';' || *sc == L'&' || *sc == L'|')) {
                return false;
            }
        }
        if (IsReadonlyVar(arrName)) {
            wprintf(L"sh: %s: readonly variable\n", arrName);
            g_LastExitCode = 1;
            return true;
        }
        wchar_t idxRaw[256] = {0};
        size_t ilen = (size_t)(rb - (p + 1));
        if (ilen >= _countof(idxRaw)) ilen = _countof(idxRaw) - 1;
        wcsncpy_s(idxRaw, _countof(idxRaw), p + 1, ilen);

        wchar_t expIdx[256] = {0};
        ExpandDualVariables(idxRaw, expIdx, _countof(expIdx));
        long long idx = 0;
        if (!EvaluateMathExpr(TrimWhitespace(expIdx), &idx)) {
            idx = _wtoll(TrimWhitespace(expIdx));
        }
        if (idx < 0) idx = 0;

        wchar_t expVal[MAX_CMD_LEN] = {0};
        ExpandDualVariables(rb + 2, expVal, _countof(expVal));
        wchar_t *val = TrimWhitespace(expVal);
        size_t vl = wcslen(val);
        if (vl >= 2 && ((val[0] == L'"' && val[vl - 1] == L'"') || (val[0] == L'\'' && val[vl - 1] == L'\''))) {
            val[vl - 1] = L'\0';
            val++;
        }

        wchar_t elemKey[160];
        swprintf_s(elemKey, _countof(elemKey), L"%s[%lld]", arrName, idx);
        StoreScriptVariable(elemKey, val);

        wchar_t lenKey[160];
        swprintf_s(lenKey, _countof(lenKey), L"%s__CMDC_LEN", arrName);
        wchar_t oldLenStr[32] = {0};
        long long oldLen = 0;
        if (ReadScriptVariable(lenKey, oldLenStr, _countof(oldLenStr))) {
            oldLen = _wtoll(oldLenStr);
        }
        if (idx + 1 > oldLen) {
            wchar_t newLenStr[32];
            swprintf_s(newLenStr, _countof(newLenStr), L"%lld", idx + 1);
            StoreScriptVariable(lenKey, newLenStr);
        }
        g_LastExitCode = 0;
        return true;
    }
    return false;
}

static bool PrintShellVariable(const wchar_t *name, const wchar_t *value,
                               bool exported, void *context) {
    (void)exported;
    (void)context;
    wprintf(L"%s=%s\n", name, value);
    return true;
}

int Builtin_Set(wchar_t *args) {
    if (!args || wcslen(args) == 0) {
        bool posix = g_CurrentScript && g_CurrentScript->active &&
                     g_CurrentScript->isPosix;
        if (posix && s_ShellVariables) {
            CmdcPosixVariablesVisit(
                s_ShellVariables, PrintShellVariable, NULL);
        }
        LPWCH envBlock = GetEnvironmentStringsW();
        if (!envBlock) return 1;
        for (LPWCH var = envBlock; *var; var += wcslen(var) + 1) {
            if (wcsncmp(var, L"__CMDC_", 7) == 0 || wcsstr(var, L"__CMDC_LEN=") != NULL) continue;
            if (posix && s_ShellVariables && var[0] != L'=') {
                const wchar_t *equals = wcschr(var, L'=');
                wchar_t name[1024] = {0};
                size_t length = equals
                    ? (size_t)(equals - var) : wcslen(var);
                if (length > 0 && length < _countof(name)) {
                    wmemcpy(name, var, length);
                    if (CmdcPosixVariablesIsTracked(s_ShellVariables, name)) {
                        continue;
                    }
                }
            }
            wprintf(L"%s\n", var);
        }
        FreeEnvironmentStringsW(envBlock);
        return 0;
    }

    wchar_t *trimmed = TrimWhitespace(args);
    if ((trimmed[0] == L'-' || trimmed[0] == L'+') &&
        (trimmed[1] == L'e' || trimmed[1] == L'x' || trimmed[1] == L'u' || trimmed[1] == L'o')) {
        bool handled = false;
        wchar_t *p = trimmed;
        while (*p == L'-' || *p == L'+') {
            bool enable = (*p == L'-');
            p++;
            if (*p == L'o' && (p[1] == L'\0' || iswspace(p[1]))) {
                p++;
                while (iswspace(*p)) p++;
                wchar_t optName[64] = {0};
                size_t oi = 0;
                while (*p && !iswspace(*p) && oi + 1 < _countof(optName)) {
                    optName[oi++] = *p++;
                }
                optName[oi] = L'\0';
                if (_wcsicmp(optName, L"errexit") == 0) {
                    if (g_CurrentScript && g_CurrentScript->active) g_CurrentScript->errexit = enable;
                    handled = true;
                } else if (_wcsicmp(optName, L"xtrace") == 0) {
                    if (g_CurrentScript && g_CurrentScript->active) g_CurrentScript->xtrace = enable;
                    handled = true;
                } else if (_wcsicmp(optName, L"nounset") == 0) {
                    if (g_CurrentScript && g_CurrentScript->active) g_CurrentScript->nounset = enable;
                    handled = true;
                } else if (_wcsicmp(optName, L"pipefail") == 0) {
                    if (g_CurrentScript && g_CurrentScript->active) g_CurrentScript->pipefail = enable;
                    handled = true;
                }
            } else {
                while (*p && !iswspace(*p)) {
                    if (*p == L'e') {
                        if (g_CurrentScript && g_CurrentScript->active) {
                            g_CurrentScript->errexit = enable;
                        }
                        handled = true;
                    } else if (*p == L'x') {
                        if (g_CurrentScript && g_CurrentScript->active) {
                            g_CurrentScript->xtrace = enable;
                        }
                        handled = true;
                    } else if (*p == L'u') {
                        if (g_CurrentScript && g_CurrentScript->active) {
                            g_CurrentScript->nounset = enable;
                        }
                        handled = true;
                    }
                    p++;
                }
            }
            while (iswspace(*p)) p++;
        }
        if (handled && *p == L'\0') return 0;
    }

    if (ParseAndExecuteArrayAssign(trimmed)) {
        return g_LastExitCode;
    }

    if (_wcsnicmp(args, L"/p", 2) == 0 && iswspace(args[2])) {
        wchar_t *spec = TrimWhitespace(args + 2);
        wchar_t *eq = wcschr(spec, L'=');
        const wchar_t *prompt = L"";
        wchar_t *name = spec;
        if (eq) {
            *eq = L'\0';
            name = TrimWhitespace(spec);
            prompt = TrimWhitespace(eq + 1);
        }
        if (!*name) return 1;
        if (*prompt) {
            wprintf(L"%s", prompt);
            fflush(stdout);
        }
        wchar_t buf[1024] = {0};
        if (!fgetws(buf, _countof(buf), stdin)) return 1;
        size_t len = wcslen(buf);
        while (len > 0 && (buf[len - 1] == L'\n' || buf[len - 1] == L'\r')) buf[--len] = L'\0';
        if (IsReadonlyVar(name)) {
            fwprintf(stderr, L"sh: %s: readonly variable\n", name);
            return 1;
        }
        return StoreScriptVariable(name, buf) ? 0 : 1;
    }
    if (_wcsnicmp(args, L"/a", 2) == 0 && iswspace(args[2])) {
        wchar_t *mathExpr = TrimWhitespace(args + 2);
        wchar_t *eq = wcschr(mathExpr, L'=');
        if (eq) {
            *eq = L'\0';
            wchar_t *name = TrimWhitespace(mathExpr);
            wchar_t *rhs = TrimWhitespace(eq + 1);
            long long val = 0;
            if (!*name || !EvaluateMathExpr(rhs, &val)) {
                wprintf(L"Invalid arithmetic expression.\n");
                return 1;
            }
            if (IsReadonlyVar(name)) {
                fwprintf(stderr, L"sh: %s: readonly variable\n", name);
                return 1;
            }
            wchar_t numBuf[64];
            swprintf_s(numBuf, _countof(numBuf), L"%lld", val);
            StoreScriptVariable(name, numBuf);
            wprintf(L"%lld\n", val);
            return 0;
        } else {
            long long val = 0;
            if (!EvaluateMathExpr(mathExpr, &val)) {
                wprintf(L"Invalid arithmetic expression.\n");
                return 1;
            }
            wprintf(L"%lld\n", val);
            return 0;
        }
    }
    wchar_t *eq = wcschr(args, L'=');
    if (eq) {
        *eq = L'\0';
        wchar_t *name = TrimWhitespace(args);
        if (IsReadonlyVar(name)) {
            wprintf(L"sh: %s: readonly variable\n", name);
            return 1;
        }
        wchar_t *val = TrimWhitespace(eq + 1);
        bool isPosixAssign = (g_CurrentScript && g_CurrentScript->active && g_CurrentScript->isPosix);
        if (isPosixAssign) {
            size_t vlen = wcslen(val);
            if (vlen >= 2 && ((val[0] == L'"' && val[vlen - 1] == L'"') || (val[0] == L'\'' && val[vlen - 1] == L'\''))) {
                val[vlen - 1] = L'\0';
                val++;
            }
        }
        if (isPosixAssign) {
            if (!*name || !ShellSetVariable(name, val, false)) {
                wprintf(L"Could not update shell variable.\n");
                return 1;
            }
        } else {
            const wchar_t *envValToSet = wcslen(val) > 0 ? val : NULL;
            if (!*name || !SetEnvironmentVariableW(name, envValToSet)) {
                wprintf(L"Could not update environment variable.\n");
                return 1;
            }
        }
    } else {
        wchar_t *prefix = TrimWhitespace(args);
        size_t plen = wcslen(prefix);
        LPWCH envBlock = GetEnvironmentStringsW();
        bool foundAny = false;
        if (envBlock) {
            for (LPWCH var = envBlock; *var; var += wcslen(var) + 1) {
                if (var[0] == L'=' || wcsncmp(var, L"__CMDC_", 7) == 0 || wcsstr(var, L"__CMDC_LEN=") != NULL) continue;
                if (_wcsnicmp(var, prefix, plen) == 0) {
                    wprintf(L"%s\n", var);
                    foundAny = true;
                }
            }
            FreeEnvironmentStringsW(envBlock);
        }
        if (!foundAny) {
            wprintf(L"Environment variable %s not defined\n", prefix);
            return 1;
        }
    }
    return 0;
}

int Builtin_Setx(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"SETX [/M] variable [value]\n\n");
        wprintf(L"Creates or modifies environment variables in the user or system environment.\n");
        wprintf(L"  /M          Specifies that the variable should be set in the system (HKLM)\n");
        wprintf(L"              environment. The default is the user (HKCU) environment.\n");
        wprintf(L"  variable    Specifies the name of the environment variable.\n");
        wprintf(L"  value       Specifies the string value to assign to the variable.\n");
        return 1;
    }

    bool isMachine = false;
    wchar_t *cursor = args;
    wchar_t token[MAX_CMD_LEN];
    wchar_t varName[MAX_CMD_LEN] = {0};
    wchar_t varValue[MAX_CMD_LEN] = {0};

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"/M") == 0 || _wcsicmp(token, L"-M") == 0) {
            isMachine = true;
        } else if (!varName[0]) {
            wcscpy_s(varName, _countof(varName), token);
        } else if (!varValue[0]) {
            wcscpy_s(varValue, _countof(varValue), token);
        } else {
            if (wcslen(varValue) + 1 + wcslen(token) < _countof(varValue)) {
                wcscat_s(varValue, _countof(varValue), L" ");
                wcscat_s(varValue, _countof(varValue), token);
            }
        }
    }

    if (!varName[0]) {
        wprintf(L"ERROR: Invalid syntax. Variable name is required.\n");
        return 1;
    }

    HMODULE hAdv = LoadLibraryW(L"advapi32.dll");
    if (!hAdv) {
        wprintf(L"ERROR: Could not load advapi32.dll\n");
        return 1;
    }

    typedef LSTATUS (WINAPI *PFN_RegCreateKeyExW)(HKEY, LPCWSTR, DWORD, LPWSTR, DWORD, REGSAM, LPSECURITY_ATTRIBUTES, PHKEY, LPDWORD);
    typedef LSTATUS (WINAPI *PFN_RegSetValueExW)(HKEY, LPCWSTR, DWORD, DWORD, const BYTE*, DWORD);
    typedef LSTATUS (WINAPI *PFN_RegCloseKey)(HKEY);

    PFN_RegCreateKeyExW pCreate = (PFN_RegCreateKeyExW)(void *)GetProcAddress(hAdv, "RegCreateKeyExW");
    PFN_RegSetValueExW pSet = (PFN_RegSetValueExW)(void *)GetProcAddress(hAdv, "RegSetValueExW");
    PFN_RegCloseKey pClose = (PFN_RegCloseKey)(void *)GetProcAddress(hAdv, "RegCloseKey");

    if (!pCreate || !pSet || !pClose) {
        FreeLibrary(hAdv);
        wprintf(L"ERROR: Failed to resolve registry functions.\n");
        return 1;
    }

    HKEY hRoot = isMachine ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
    const wchar_t *subKey = isMachine ?
        L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment" :
        L"Environment";

    HKEY hKey = NULL;
    LSTATUS status = pCreate(hRoot, subKey, 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL);
    if (status != ERROR_SUCCESS) {
        FreeLibrary(hAdv);
        wprintf(L"ERROR: Access is denied or failed to open registry key (Code: %ld).\n", (long)status);
        return 1;
    }

    DWORD valBytes = (DWORD)((wcslen(varValue) + 1) * sizeof(wchar_t));
    status = pSet(hKey, varName, 0, REG_SZ, (const BYTE *)varValue, valBytes);
    pClose(hKey);
    FreeLibrary(hAdv);

    if (status != ERROR_SUCCESS) {
        wprintf(L"ERROR: Failed to write registry value (Code: %ld).\n", (long)status);
        return 1;
    }

    SetEnvironmentVariableW(varName, varValue);

    HMODULE hUser = LoadLibraryW(L"user32.dll");
    if (hUser) {
        typedef LRESULT (WINAPI *PFN_SendMessageTimeoutW)(HWND, UINT, WPARAM, LPARAM, UINT, UINT, PDWORD_PTR);
        PFN_SendMessageTimeoutW pSend = (PFN_SendMessageTimeoutW)(void *)GetProcAddress(hUser, "SendMessageTimeoutW");
        if (pSend) {
            DWORD_PTR dwResult = 0;
            #ifndef WM_SETTINGCHANGE
            #define WM_SETTINGCHANGE 0x001A
            #endif
            #ifndef HWND_BROADCAST
            #define HWND_BROADCAST ((HWND)(ULONG_PTR)0xFFFF)
            #endif
            #ifndef SMTO_ABORTIFHUNG
            #define SMTO_ABORTIFHUNG 0x0002
            #endif
            pSend(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment", SMTO_ABORTIFHUNG, 5000, &dwResult);
        }
        FreeLibrary(hUser);
    }

    wprintf(L"SUCCESS: Specified value was saved.\n");
    return 0;
}

int Builtin_Setlocal(wchar_t *args) {
    if (args) {
        wchar_t *trim = TrimWhitespace(args);
        if (_wcsicmp(trim, L"/?") == 0 || _wcsicmp(trim, L"-h") == 0 || _wcsicmp(trim, L"--help") == 0) {
            Builtin_Help(L"setlocal");
            return 0;
        }
    }
    LPWCH envBlock = GetEnvironmentStringsW();
    if (!envBlock) return 1;

    size_t totalLen = 0;
    LPWCH p = envBlock;
    while (*p) {
        size_t l = wcslen(p) + 1;
        totalLen += l;
        p += l;
    }
    totalLen++;

    LPWCH copy = (LPWCH)malloc(totalLen * sizeof(wchar_t));
    if (!copy) {
        FreeEnvironmentStringsW(envBlock);
        return 1;
    }
    memcpy(copy, envBlock, totalLen * sizeof(wchar_t));
    FreeEnvironmentStringsW(envBlock);

    SetlocalFrame *frame = (SetlocalFrame *)malloc(sizeof(SetlocalFrame));
    if (!frame) {
        free(copy);
        return 1;
    }
    frame->envSnapshot = copy;
    frame->shellStateSnapshot = ShellSaveVariableState();
    if (!frame->shellStateSnapshot) {
        free(copy);
        free(frame);
        return 1;
    }
    GetCurrentDirectoryW(MAX_PATH_LEN, frame->dirSnapshot);
    frame->delayedExpansionSnapshot = g_DelayedExpansion;
    frame->next = g_SetlocalStack;
    g_SetlocalStack = frame;

    if (args && *args) {
        wchar_t *cursor = args;
        wchar_t token[MAX_CMD_LEN];
        while (ReadTokenEx(&cursor, token, _countof(token), true)) {
            if (_wcsicmp(token, L"EnableDelayedExpansion") == 0) {
                g_DelayedExpansion = true;
            } else if (_wcsicmp(token, L"DisableDelayedExpansion") == 0) {
                g_DelayedExpansion = false;
            }
        }
    }
    return 0;
}

int Builtin_Endlocal(void) {
    if (!g_SetlocalStack) return 0;
    if (g_CurrentScript && g_SetlocalStack == g_CurrentScript->localBase) return 0;
    SetlocalFrame *frame = g_SetlocalStack;
    g_SetlocalStack = frame->next;

    LPWCH curEnv = GetEnvironmentStringsW();
    if (curEnv) {
        LPWCH p = curEnv;
        while (*p) {
            wchar_t *eq = wcschr(p, L'=');
            if (eq && eq != p) {
                wchar_t varName[512] = {0};
                size_t nlen = (size_t)(eq - p);
                if (nlen < _countof(varName)) {
                    wcsncpy_s(varName, _countof(varName), p, nlen);
                    SetEnvironmentVariableW(varName, NULL);
                }
            }
            p += wcslen(p) + 1;
        }
        FreeEnvironmentStringsW(curEnv);
    }

    LPWCH snap = frame->envSnapshot;
    while (*snap) {
        wchar_t *eq = wcschr(snap, L'=');
        if (eq && eq != snap) {
            wchar_t varName[512] = {0};
            size_t nlen = (size_t)(eq - snap);
            if (nlen < _countof(varName)) {
                wcsncpy_s(varName, _countof(varName), snap, nlen);
                SetEnvironmentVariableW(varName, eq + 1);
            }
        }
        snap += wcslen(snap) + 1;
    }

    SetCurrentDirectoryW(frame->dirSnapshot);
    ShellRestoreVariableState(frame->shellStateSnapshot);
    free(frame->envSnapshot);
    free(frame);
    return 0;
}

int Builtin_Unset(wchar_t *args) {
    wchar_t *cursor = args;
    bool funcMode = false;
    wchar_t name[256];
    if (!ReadTokenEx(&cursor, name, _countof(name), true)) {
        wprintf(L"Usage: unset [-f | -v] <name> ...\n");
        return 1;
    }
    if (wcscmp(name, L"--") != 0 && name[0] == L'-' && name[1] != L'\0') {
        if (wcscmp(name, L"-f") == 0) funcMode = true;
        else if (wcscmp(name, L"-v") != 0) {
            wprintf(L"Usage: unset [-f | -v] <name> ...\n");
            return 1;
        }
        if (!ReadTokenEx(&cursor, name, _countof(name), true)) {
            wprintf(L"Usage: unset [-f | -v] <name> ...\n");
            return 1;
        }
    } else if (wcscmp(name, L"--") == 0) {
        if (!ReadTokenEx(&cursor, name, _countof(name), true)) {
            wprintf(L"Usage: unset [-f | -v] <name> ...\n");
            return 1;
        }
    }

    do {
        if (funcMode) {
            ShellFunction *fn = FindShellFunction(name);
            if (fn) {
                free(fn->body);
                fn->body = NULL;
                fn->used = false;
            }
            continue;
        }
        if (IsReadonlyVar(name)) {
            wprintf(L"sh: %s: cannot unset: readonly variable\n", name);
            return 1;
        }
        wchar_t lenKey[300];
        swprintf_s(lenKey, _countof(lenKey), L"%s__CMDC_LEN", name);
        wchar_t lenStr[32] = {0};
        if (ReadScriptVariable(lenKey, lenStr, _countof(lenStr))) {
            long long arrLen = _wtoll(lenStr);
            for (long long i = 0; i < arrLen; i++) {
                wchar_t elemKey[300];
                swprintf_s(elemKey, _countof(elemKey), L"%s[%lld]", name, i);
                RemoveScriptVariable(elemKey);
            }
            RemoveScriptVariable(lenKey);
        }
        ShellUnsetVariable(name);
    } while (ReadTokenEx(&cursor, name, _countof(name), true));
    return 0;
}

static bool PrintExportedShellVariable(const wchar_t *name,
                                       const wchar_t *value,
                                       bool exported,
                                       void *context) {
    (void)context;
    if (exported && value) wprintf(L"export %s=%s\n", name, value);
    return true;
}

int Builtin_Export(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        LPWCH envBlock = GetEnvironmentStringsW();
        if (s_ShellVariables) {
            CmdcPosixVariablesVisitOverrides(
                s_ShellVariables, PrintExportedShellVariable, NULL);
        }
        if (!envBlock) return s_ShellVariables ? 0 : 1;
        for (LPWCH var = envBlock; *var; var += wcslen(var) + 1) {
            if (var[0] == L'=') continue;
            const wchar_t *equals = wcschr(var, L'=');
            wchar_t name[1024] = {0};
            size_t length = equals ? (size_t)(equals - var) : wcslen(var);
            if (length == 0 || length >= _countof(name)) continue;
            wmemcpy(name, var, length);
            if (!s_ShellVariables ||
                !CmdcPosixVariablesIsTracked(s_ShellVariables, name)) {
                wprintf(L"export %s\n", var);
            }
        }
        FreeEnvironmentStringsW(envBlock);
        return 0;
    }

    wchar_t *cursor = TrimWhitespace(args);
    wchar_t item[MAX_CMD_LEN] = {0};
    while (ReadTokenEx(&cursor, item, _countof(item), true)) {
        if (wcscmp(item, L"-p") == 0) continue;
        wchar_t *eq = wcschr(item, L'=');
        if (eq) {
            *eq = L'\0';
            if (!ShellSetVariable(item, eq + 1, true)) return 1;
        } else {
            ShellMarkExported(item);
        }
    }
    return 0;
}

int Builtin_Readonly(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        for (size_t i = 0; i < g_ReadonlyVarCount; i++) {
            wchar_t val[MAX_CMD_LEN] = {0};
            ShellGetVariable(g_ReadonlyVars[i], val, _countof(val));
            wprintf(L"readonly %s=\"%s\"\n", g_ReadonlyVars[i], val);
        }
        return 0;
    }
    wchar_t *trimmed = TrimWhitespace(args);
    if (wcscmp(trimmed, L"-p") == 0) {
        return Builtin_Readonly(NULL);
    }
    wchar_t *eq = wcschr(trimmed, L'=');
    if (eq) {
        wchar_t name[128] = {0};
        size_t nlen = (size_t)(eq - trimmed);
        if (nlen >= _countof(name)) nlen = _countof(name) - 1;
        wcsncpy_s(name, _countof(name), trimmed, nlen);
        wchar_t *cleanName = TrimWhitespace(name);
        if (IsReadonlyVar(cleanName)) {
            wprintf(L"sh: %s: readonly variable\n", cleanName);
            return 1;
        }
        int rc = Builtin_Set(trimmed);
        if (rc == 0) MarkReadonlyVar(cleanName);
        return rc;
    }
    wchar_t *cursor = trimmed;
    wchar_t tok[128];
    while (ReadTokenEx(&cursor, tok, _countof(tok), true)) {
        if (tok[0] == L'-') continue;
        MarkReadonlyVar(tok);
    }
    return 0;
}

int Builtin_Eval(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) return 0;
    wchar_t *trimmed = TrimWhitespace(args);
    wchar_t evalBuf[MAX_CMD_LEN] = {0};
    wcscpy_s(evalBuf, _countof(evalBuf), trimmed);
    size_t len = wcslen(evalBuf);
    if (len >= 2 && ((evalBuf[0] == L'"' && evalBuf[len - 1] == L'"') ||
                     (evalBuf[0] == L'\'' && evalBuf[len - 1] == L'\''))) {
        evalBuf[len - 1] = L'\0';
        memmove(evalBuf, evalBuf + 1, (len - 1) * sizeof(wchar_t));
    }
    return ExecuteScriptFromMemory(evalBuf, true);
}

int Builtin_Getopts(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"Usage: getopts <optstring> <name> [args ...]\n");
        return 1;
    }
    wchar_t *cursor = args;
    wchar_t optstring[128] = {0};
    wchar_t varName[128] = {0};
    if (!ReadTokenEx(&cursor, optstring, _countof(optstring), true) ||
        !ReadTokenEx(&cursor, varName, _countof(varName), true)) {
        wprintf(L"Usage: getopts <optstring> <name> [args ...]\n");
        return 1;
    }

    wchar_t optindStr[32] = {0};
    int optind = 1;
    if (GetEnvironmentVariableW(L"OPTIND", optindStr, _countof(optindStr)) > 0) {
        optind = _wtoi(optindStr);
        if (optind < 1) optind = 1;
    }
    int subpos = 1;
    wchar_t subposStr[32] = {0};
    if (GetEnvironmentVariableW(L"__CMDC_OPTPOS", subposStr, _countof(subposStr)) > 0) {
        subpos = _wtoi(subposStr);
        if (subpos < 1) subpos = 1;
    }

    wchar_t curArgBuf[MAX_PATH_LEN] = {0};
    wchar_t nextArgBuf[MAX_PATH_LEN] = {0};
    size_t explicitCount = 0;
    wchar_t *rem = TrimWhitespace(cursor);
    bool hasExplicit = (*rem != L'\0');
    if (hasExplicit) {
        wchar_t *scanCur = rem;
        wchar_t tmpTok[MAX_PATH_LEN];
        while (ReadTokenEx(&scanCur, tmpTok, _countof(tmpTok), true)) {
            explicitCount++;
            if ((int)explicitCount == optind) {
                wcscpy_s(curArgBuf, _countof(curArgBuf), tmpTok);
            } else if ((int)explicitCount == optind + 1) {
                wcscpy_s(nextArgBuf, _countof(nextArgBuf), tmpTok);
            }
        }
    }

    size_t totalArgs = hasExplicit ? explicitCount : (g_CurrentScript && g_CurrentScript->active ? g_CurrentScript->argCount : 0);

    if ((size_t)optind > totalArgs || (!hasExplicit && (size_t)optind >= MAX_SCRIPT_ARGS)) {
        StoreScriptVariable(varName, L"?");
        RemoveScriptVariable(L"__CMDC_OPTPOS");
        return 1;
    }

    const wchar_t *curArg = hasExplicit ? curArgBuf : (g_CurrentScript->args[optind] ? g_CurrentScript->args[optind] : L"");
    if (curArg[0] != L'-' || curArg[1] == L'\0') {
        StoreScriptVariable(varName, L"?");
        RemoveScriptVariable(L"__CMDC_OPTPOS");
        return 1;
    }
    if (wcscmp(curArg, L"--") == 0) {
        swprintf_s(optindStr, _countof(optindStr), L"%d", optind + 1);
        StoreScriptVariable(L"OPTIND", optindStr);
        RemoveScriptVariable(L"__CMDC_OPTPOS");
        StoreScriptVariable(varName, L"?");
        return 1;
    }

    if ((size_t)subpos >= wcslen(curArg)) {
        subpos = 1;
    }
    wchar_t optChar = curArg[subpos];
    bool silentErr = (optstring[0] == L':');
    const wchar_t *osPtr = wcschr(silentErr ? optstring + 1 : optstring, optChar);

    if (!osPtr || optChar == L':') {
        wchar_t chStr[4] = { optChar, L'\0' };
        if (silentErr) {
            StoreScriptVariable(L"OPTARG", chStr);
        } else {
            wprintf(L"sh: illegal option -- %c\n", optChar);
            RemoveScriptVariable(L"OPTARG");
        }
        StoreScriptVariable(varName, L"?");
        if (curArg[subpos + 1] != L'\0') {
            swprintf_s(subposStr, _countof(subposStr), L"%d", subpos + 1);
            StoreScriptVariable(L"__CMDC_OPTPOS", subposStr);
        } else {
            swprintf_s(optindStr, _countof(optindStr), L"%d", optind + 1);
            StoreScriptVariable(L"OPTIND", optindStr);
            RemoveScriptVariable(L"__CMDC_OPTPOS");
        }
        return 0;
    }

    wchar_t chStr[4] = { optChar, L'\0' };
    if (osPtr[1] == L':') {
        if (curArg[subpos + 1] != L'\0') {
            StoreScriptVariable(L"OPTARG", curArg + subpos + 1);
            swprintf_s(optindStr, _countof(optindStr), L"%d", optind + 1);
            StoreScriptVariable(L"OPTIND", optindStr);
            RemoveScriptVariable(L"__CMDC_OPTPOS");
            StoreScriptVariable(varName, chStr);
        } else if ((size_t)(optind + 1) <= totalArgs && (hasExplicit || (size_t)(optind + 1) < MAX_SCRIPT_ARGS)) {
            const wchar_t *nextArg = hasExplicit ? nextArgBuf : (g_CurrentScript->args[optind + 1] ? g_CurrentScript->args[optind + 1] : L"");
            StoreScriptVariable(L"OPTARG", nextArg);
            swprintf_s(optindStr, _countof(optindStr), L"%d", optind + 2);
            StoreScriptVariable(L"OPTIND", optindStr);
            RemoveScriptVariable(L"__CMDC_OPTPOS");
            StoreScriptVariable(varName, chStr);
        } else {
            if (silentErr) {
                StoreScriptVariable(L"OPTARG", chStr);
                StoreScriptVariable(varName, L":");
            } else {
                wprintf(L"sh: option requires an argument -- %c\n", optChar);
                RemoveScriptVariable(L"OPTARG");
                StoreScriptVariable(varName, L"?");
            }
            swprintf_s(optindStr, _countof(optindStr), L"%d", optind + 1);
            StoreScriptVariable(L"OPTIND", optindStr);
            RemoveScriptVariable(L"__CMDC_OPTPOS");
        }
    } else {
        RemoveScriptVariable(L"OPTARG");
        StoreScriptVariable(varName, chStr);
        if (curArg[subpos + 1] != L'\0') {
            swprintf_s(subposStr, _countof(subposStr), L"%d", subpos + 1);
            StoreScriptVariable(L"__CMDC_OPTPOS", subposStr);
        } else {
            swprintf_s(optindStr, _countof(optindStr), L"%d", optind + 1);
            StoreScriptVariable(L"OPTIND", optindStr);
            RemoveScriptVariable(L"__CMDC_OPTPOS");
        }
    }
    return 0;
}

int Builtin_Alias(wchar_t *args) {
    if (!args || !*args || wcscmp(TrimWhitespace(args), L"-p") == 0) {
        for (size_t i = 0; i < _countof(g_Aliases); i++) {
            if (g_Aliases[i].used) wprintf(L"alias %s='%s'\n", g_Aliases[i].name, g_Aliases[i].value);
        }
        return 0;
    }
    wchar_t *eq = wcschr(args, L'=');
    if (!eq) {
        for (size_t i = 0; i < _countof(g_Aliases); i++) {
            if (g_Aliases[i].used && _wcsicmp(g_Aliases[i].name, args) == 0) {
                wprintf(L"alias %s='%s'\n", g_Aliases[i].name, g_Aliases[i].value);
                return 0;
            }
        }
        wprintf(L"alias: %s: not found\n", args);
        return 1;
    }

    *eq = L'\0';
    wchar_t *name = TrimWhitespace(args);
    wchar_t *val = TrimWhitespace(eq + 1);
    size_t vlen = wcslen(val);
    if (vlen >= 2 && ((val[0] == L'"' && val[vlen - 1] == L'"') ||
                      (val[0] == L'\'' && val[vlen - 1] == L'\''))) {
        val[vlen - 1] = L'\0';
        val++;
    }
    if (!*name) return 1;

    for (size_t i = 0; i < _countof(g_Aliases); i++) {
        if (g_Aliases[i].used && _wcsicmp(g_Aliases[i].name, name) == 0) {
            wcscpy_s(g_Aliases[i].value, _countof(g_Aliases[i].value), val);
            return 0;
        }
    }
    for (size_t i = 0; i < _countof(g_Aliases); i++) {
        if (!g_Aliases[i].used) {
            g_Aliases[i].used = true;
            wcscpy_s(g_Aliases[i].name, _countof(g_Aliases[i].name), name);
            wcscpy_s(g_Aliases[i].value, _countof(g_Aliases[i].value), val);
            return 0;
        }
    }
    wprintf(L"Alias table is full.\n");
    return 1;
}

int Builtin_Unalias(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t name[128];
    if (!args || !ReadTokenEx(&cursor, name, _countof(name), true)) {
        wprintf(L"Usage: unalias [-a] <name> ...\n");
        return 1;
    }
    if (wcscmp(name, L"-a") == 0) {
        for (size_t i = 0; i < _countof(g_Aliases); i++) g_Aliases[i].used = false;
        return 0;
    }
    int rc = 0;
    do {
        bool found = false;
        for (size_t i = 0; i < _countof(g_Aliases); i++) {
            if (g_Aliases[i].used && _wcsicmp(g_Aliases[i].name, name) == 0) {
                g_Aliases[i].used = false;
                found = true;
                break;
            }
        }
        if (!found) {
            wprintf(L"unalias: %s: not found\n", name);
            rc = 1;
        }
    } while (ReadTokenEx(&cursor, name, _countof(name), true));
    return rc;
}

int Builtin_Doskey(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        return Builtin_Alias(NULL);
    }
    wchar_t *trimmed = TrimWhitespace(args);
    if (_wcsicmp(trimmed, L"/history") == 0 || _wcsicmp(trimmed, L"-history") == 0 ||
        _wcsicmp(trimmed, L"/h") == 0 || _wcsicmp(trimmed, L"-h") == 0) {
        return Builtin_History(NULL);
    }
    if (_wcsicmp(trimmed, L"/macros") == 0 || _wcsicmp(trimmed, L"-macros") == 0 ||
        _wcsicmp(trimmed, L"/m") == 0 || _wcsicmp(trimmed, L"-m") == 0) {
        return Builtin_Alias(NULL);
    }
    if (_wcsnicmp(trimmed, L"/reinstall", 10) == 0) {
        wprintf(L"DOSKEY installed.\n");
        return 0;
    }
    return Builtin_Alias(trimmed);
}

int Builtin_Shift(wchar_t *args) {
    if (args) {
        wchar_t *trim = TrimWhitespace(args);
        if (wcscmp(trim, L"/?") == 0 || _wcsicmp(trim, L"-h") == 0 || _wcsicmp(trim, L"--help") == 0) {
            Builtin_Help(L"shift");
            return 0;
        }
    }
    if (!g_CurrentScript || !g_CurrentScript->active) {
        wprintf(L"[CommandCore] SHIFT can only be used inside a script.\n");
        return 1;
    }

    size_t startIdx = 1;
    if (args && *args) {
        wchar_t *cursor = args;
        wchar_t tok[32];
        if (ReadPathToken(&cursor, tok, _countof(tok))) {
            const wchar_t *numStr = tok;
            if (numStr[0] == L'/' || numStr[0] == L'-') numStr++;
            if (iswdigit(numStr[0])) {
                int n = _wtoi(numStr);
                if (n < 0 || n > 8) {
                    wprintf(L"Invalid shift start index: %d (expected 0-8).\n", n);
                    return 1;
                }
                startIdx = (size_t)n;
            }
        }
    }

    if (startIdx > 0 && startIdx > g_CurrentScript->argCount) {
        return 0;
    }

    if (startIdx == 0 && g_CurrentScript->argCount == 0) {
        return 0;
    }

    free(g_CurrentScript->args[startIdx]);
    g_CurrentScript->args[startIdx] = NULL;
    for (size_t i = startIdx; i + 1 < MAX_SCRIPT_ARGS; i++) {
        g_CurrentScript->args[i] = g_CurrentScript->args[i + 1];
        g_CurrentScript->args[i + 1] = NULL;
    }
    if (g_CurrentScript->argCount > 0) g_CurrentScript->argCount--;

    /* Reconstruct allArgs (%*) from args[1]..args[argCount] */
    g_CurrentScript->allArgs[0] = L'\0';
    for (size_t i = 1; i <= g_CurrentScript->argCount && i < MAX_SCRIPT_ARGS; i++) {
        const wchar_t *a = g_CurrentScript->args[i] ? g_CurrentScript->args[i] : L"";
        size_t curLen = wcslen(g_CurrentScript->allArgs);
        size_t argLen = wcslen(a);
        if (curLen + (i > 1 ? 1 : 0) + argLen + 1 < MAX_CMD_LEN) {
            if (i > 1) wcscat_s(g_CurrentScript->allArgs, MAX_CMD_LEN, L" ");
            wcscat_s(g_CurrentScript->allArgs, MAX_CMD_LEN, a);
        }
    }

    return 0;
}

static int s_CallDepth = 0;

static bool CanStartParenthesizedBlock(const wchar_t *line) {
    if (!line || !*line) return false;
    if (*line == L'(') return true;
    if (_wcsnicmp(line, L"if", 2) == 0 && (iswspace(line[2]) || line[2] == L'/' || line[2] == L'(')) return true;
    if (_wcsnicmp(line, L"for", 3) == 0 && (iswspace(line[3]) || line[3] == L'/' || line[3] == L'(')) return true;
    if (_wcsnicmp(line, L"else", 4) == 0 && (iswspace(line[4]) || line[4] == L'(')) return true;
    if (line[0] == L')' && wcsstr(line, L"else") != NULL) return true;
    return false;
}

int Builtin_Call(wchar_t *args, bool defaultPosix) {
    if (args) {
        wchar_t *trim = TrimWhitespace(args);
        if (_wcsicmp(trim, L"/?") == 0 || _wcsicmp(trim, L"-h") == 0 || _wcsicmp(trim, L"--help") == 0) {
            Builtin_Help(defaultPosix ? L"source" : L"call");
            return 0;
        }
    }
    if (s_CallDepth >= 128) {
        wprintf(L"******  B A T C H   R E C U R S I O N   E X C E E D E D  ******\n");
        return 1;
    }
    s_CallDepth++;

    wchar_t *cursor = args;
    wchar_t scriptPath[MAX_PATH_LEN];
    if (!ReadPathToken(&cursor, scriptPath, _countof(scriptPath))) {
        wprintf(L"Usage: %s <script | :label> [args ...]\n", defaultPosix ? L"source" : L"call");
        s_CallDepth--;
        return 1;
    }
    wchar_t *rest = TrimWhitespace(cursor);

    if (scriptPath[0] == L':' && g_CurrentScript && g_CurrentScript->active) {
        wchar_t *labelName = scriptPath + 1;
        FILE *f = NULL;
        if (_wfopen_s(&f, g_CurrentScript->scriptPath, L"rt, ccs=UTF-8") != 0 || !f) {
            if (_wfopen_s(&f, g_CurrentScript->scriptPath, L"rt") != 0 || !f) {
                wprintf(L"The system cannot find the batch label specified - %s\n", labelName);
                s_CallDepth--;
                return 1;
            }
        }

        wchar_t rawLine[MAX_CMD_LEN];
        bool found = false;
        size_t initialLineNo = 0;
        while (fgetws(rawLine, MAX_CMD_LEN, f)) {
            initialLineNo++;
            wchar_t *l = TrimWhitespace(rawLine);
            if (l[0] == L':' && l[1] != L':') {
                wchar_t *lbl = TrimWhitespace(l + 1);
                wchar_t *endLbl = lbl;
                while (*endLbl && !iswspace(*endLbl)) endLbl++;
                *endLbl = L'\0';
                if (_wcsicmp(lbl, labelName) == 0) {
                    found = true;
                    break;
                }
            }
        }

        if (!found) {
            fclose(f);
            wprintf(L"The system cannot find the batch label specified - %s\n", labelName);
            s_CallDepth--;
            return 1;
        }

        ScriptContext *subCtx = calloc(1, sizeof(ScriptContext));
        if (!subCtx) { fclose(f); s_CallDepth--; return 1; }
        subCtx->active = true;
        subCtx->isPosix = g_CurrentScript->isPosix;
        subCtx->currentLineNumber = initialLineNo;
        subCtx->fileHandle = f;
        wcscpy_s(subCtx->scriptPath, _countof(subCtx->scriptPath), g_CurrentScript->scriptPath);
        SetScriptArg(subCtx, 0, labelName);
        if (rest && *rest) {
            wcscpy_s(subCtx->allArgs, MAX_CMD_LEN, rest);
            wchar_t *tokCur = subCtx->allArgs;
            wchar_t token[MAX_CMD_LEN];
            while (ReadTokenEx(&tokCur, token, MAX_CMD_LEN, subCtx->isPosix)) {
                if (subCtx->argCount + 1 < MAX_SCRIPT_ARGS) {
                    subCtx->argCount++;
                    SetScriptArg(subCtx, subCtx->argCount, token);
                }
            }
            wcscpy_s(subCtx->allArgs, MAX_CMD_LEN, rest);
        }

        ScriptContext *prevScript = g_CurrentScript;
        subCtx->localBase = g_SetlocalStack;
        g_CurrentScript = subCtx;
        int subRc = 0;

        while (fgetws(rawLine, MAX_CMD_LEN, f)) {
            subCtx->currentLineNumber++;
            if (g_Interrupted) {
                if (subCtx->trapIntCmd[0] != L'\0') {
                    wchar_t trapRun[MAX_CMD_LEN];
                    wcscpy_s(trapRun, _countof(trapRun), subCtx->trapIntCmd);
                    subCtx->trapIntCmd[0] = L'\0';
                    ExecuteCommand(trapRun);
                }
                break;
            }
            wchar_t *line = TrimWhitespace(rawLine);
            if (!*line) continue;
            if (wcsncmp(line, L"::", 2) == 0 || _wcsicmp(line, L"rem") == 0 ||
                (_wcsnicmp(line, L"rem", 3) == 0 && iswspace(line[3]))) continue;
            if (line[0] == L':') continue;
            if (line[0] == L'@') line = TrimWhitespace(line + 1);

            int parenDepth = 0;
            if (CanStartParenthesizedBlock(line)) {
                for (wchar_t *sc = line; *sc; sc++) {
                    if (*sc == L'"') {
                        sc++;
                        while (*sc && *sc != L'"') sc++;
                        if (!*sc) break;
                    } else if (*sc == L'(') {
                        parenDepth++;
                    } else if (*sc == L')') {
                        if (parenDepth > 0) parenDepth--;
                    }
                }
            }

            if (parenDepth > 0) {
                wchar_t *blockBuf = calloc(MAX_CMD_LEN, sizeof(wchar_t));
                if (blockBuf) {
                    wcscpy_s(blockBuf, MAX_CMD_LEN, line);
                    wchar_t extraLine[MAX_CMD_LEN];
                    while (parenDepth > 0 && fgetws(extraLine, MAX_CMD_LEN, f)) {
                        subCtx->currentLineNumber++;
                        wchar_t *el = TrimWhitespace(extraLine);
                        if (!*el || wcsncmp(el, L"::", 2) == 0 ||
                            (_wcsnicmp(el, L"rem", 3) == 0 && (el[3] == L'\0' || iswspace(el[3])))) {
                            continue;
                        }
                        for (wchar_t *sc = el; *sc; sc++) {
                            if (*sc == L'"') {
                                sc++;
                                while (*sc && *sc != L'"') sc++;
                                if (!*sc) break;
                            } else if (*sc == L'(') {
                                parenDepth++;
                            } else if (*sc == L')') {
                                if (parenDepth > 0) parenDepth--;
                            }
                        }
                        size_t bLen = wcslen(blockBuf);
                        if (bLen + wcslen(el) + 4 < MAX_CMD_LEN) {
                            if (el[0] == L')' || blockBuf[bLen - 1] == L'(') {
                                wcscat_s(blockBuf, MAX_CMD_LEN, L" ");
                            } else {
                                wcscat_s(blockBuf, MAX_CMD_LEN, L" & ");
                            }
                            wcscat_s(blockBuf, MAX_CMD_LEN, el);
                        }
                    }
                    subCtx->gotoLabel[0] = L'\0';
                    wchar_t expandedBlock[MAX_CMD_LEN] = {0};
                    ExpandBatchPercentVariables(blockBuf, expandedBlock,
                                                _countof(expandedBlock));
                    subRc = ExecuteCommand(expandedBlock);
                    free(blockBuf);
                    goto sub_check_label;
                }
            }

            subCtx->gotoLabel[0] = L'\0';
            subRc = ExecuteCommand(line);

sub_check_label:
            if (subRc != 0) {
                if (subCtx->trapErrCmd[0] != L'\0') {
                    wchar_t errRun[MAX_CMD_LEN];
                    wcscpy_s(errRun, _countof(errRun), subCtx->trapErrCmd);
                    ExecuteCommand(errRun);
                }
                if (subCtx->onErrorLabel[0] != L'\0' && !subCtx->onErrorActive) {
                    subCtx->onErrorActive = true;
                    wcscpy_s(subCtx->gotoLabel, _countof(subCtx->gotoLabel), subCtx->onErrorLabel);
                }
            }
            if (subCtx->returnRequested) {
                subCtx->returnRequested = false;
                fseek(f, subCtx->returnPos, SEEK_SET);
                subCtx->currentLineNumber = subCtx->returnLineNumber;
                continue;
            }
            if (subCtx->gotoLabel[0] != L'\0') {
                if (_wcsicmp(subCtx->gotoLabel, L"eof") == 0) break;
                fseek(f, 0, SEEK_SET);
                subCtx->currentLineNumber = 0;
                bool foundSubLbl = false;
                while (fgetws(rawLine, MAX_CMD_LEN, f)) {
                    subCtx->currentLineNumber++;
                    wchar_t *l = TrimWhitespace(rawLine);
                    if (l[0] == L':' && l[1] != L':') {
                        wchar_t *lbl = TrimWhitespace(l + 1);
                        wchar_t *endLbl = lbl;
                        while (*endLbl && !iswspace(*endLbl)) endLbl++;
                        *endLbl = L'\0';
                        if (_wcsicmp(lbl, subCtx->gotoLabel) == 0) {
                            foundSubLbl = true;
                            break;
                        }
                    }
                }
                if (!foundSubLbl) {
                    wprintf(L"The system cannot find the batch label specified - %s\n", subCtx->gotoLabel);
                    subRc = 1;
                    break;
                }
                subCtx->gotoLabel[0] = L'\0';
            }
        }

        if (subCtx->trapExitCmd[0] != L'\0') {
            wchar_t exitRun[MAX_CMD_LEN];
            wcscpy_s(exitRun, _countof(exitRun), subCtx->trapExitCmd);
            subCtx->trapExitCmd[0] = L'\0';
            ExecuteCommand(exitRun);
        }

        while (g_SetlocalStack && g_SetlocalStack != subCtx->localBase) {
            SetlocalFrame *prevFrame = g_SetlocalStack;
            Builtin_Endlocal();
            if (g_SetlocalStack == prevFrame) break;
        }

        g_CurrentScript = prevScript;
        FreeScriptContext(subCtx);
        fclose(f);
        s_CallDepth--;
        return subRc;
    }

    if (defaultPosix) {
        wchar_t normPath[MAX_PATH_LEN] = {0};
        NormalizePosixPath(scriptPath, normPath, _countof(normPath));
        if (GetFileAttributesW(normPath) == INVALID_FILE_ATTRIBUTES) {
            wchar_t candSh[MAX_PATH_LEN];
            swprintf_s(candSh, _countof(candSh), L"%s.sh", normPath);
            if (GetFileAttributesW(candSh) != INVALID_FILE_ATTRIBUTES) {
                wcscpy_s(normPath, _countof(normPath), candSh);
            }
        }
        wcscpy_s(scriptPath, _countof(scriptPath), normPath);
    }

    size_t len = wcslen(scriptPath);
    bool isPosix = defaultPosix || (len > 3 && _wcsicmp(&scriptPath[len - 3], L".sh") == 0);
    if (defaultPosix) s_SourceExecutionDepth++;
    int rc = ExecuteScript(scriptPath, rest, isPosix);
    if (defaultPosix) s_SourceExecutionDepth--;
    s_CallDepth--;
    return rc;
}

int Builtin_Goto(wchar_t *args) {
    if (!g_CurrentScript || !g_CurrentScript->active) {
        wprintf(L"GOTO can only be used inside a script.\n");
        return 1;
    }
    wchar_t *cursor = args;
    wchar_t label[256];
    if (!ReadPathToken(&cursor, label, _countof(label))) {
        wprintf(L"Usage: goto <label>\n");
        return 1;
    }
    const wchar_t *clean = (label[0] == L':') ? label + 1 : label;
    wcscpy_s(g_CurrentScript->gotoLabel, _countof(g_CurrentScript->gotoLabel), clean);
    return 0;
}

int Builtin_Gosub(wchar_t *args) {
    if (args) {
        wchar_t *trim = TrimWhitespace(args);
        if (wcscmp(trim, L"/?") == 0 || _wcsicmp(trim, L"-h") == 0 || _wcsicmp(trim, L"--help") == 0) {
            Builtin_Help(L"gosub");
            return 0;
        }
    }
    if (!g_CurrentScript || !g_CurrentScript->active || !g_CurrentScript->fileHandle) {
        wprintf(L"[CommandCore] GOSUB can only be used inside a script.\n");
        return 1;
    }
    wchar_t *cursor = args;
    wchar_t label[256];
    if (!ReadPathToken(&cursor, label, _countof(label))) {
        wprintf(L"Usage: gosub <label>\n");
        return 1;
    }
    if (g_CurrentScript->gosubDepth >= MAX_GOSUB_STACK) {
        wprintf(L"[CommandCore] GOSUB call stack overflow (max %d levels).\n", MAX_GOSUB_STACK);
        return 1;
    }

    long pos = ftell(g_CurrentScript->fileHandle);
    if (pos < 0) pos = 0;
    g_CurrentScript->gosubStack[g_CurrentScript->gosubDepth].filePos = pos;
    g_CurrentScript->gosubStack[g_CurrentScript->gosubDepth].lineNumber = g_CurrentScript->currentLineNumber;
    g_CurrentScript->gosubDepth++;

    const wchar_t *clean = (label[0] == L':') ? label + 1 : label;
    wcscpy_s(g_CurrentScript->gotoLabel, _countof(g_CurrentScript->gotoLabel), clean);
    return 0;
}

int Builtin_Return(wchar_t *args) {
    if (args) {
        wchar_t *trim = TrimWhitespace(args);
        if (wcscmp(trim, L"/?") == 0 || _wcsicmp(trim, L"-h") == 0 || _wcsicmp(trim, L"--help") == 0) {
            Builtin_Help(L"return");
            return 0;
        }
    }
    if (g_FunctionDepth > 0) {
        g_FunctionReturnRequested = true;
        int retCode = g_LastExitCode;
        if (args && *args) {
            wchar_t *t = TrimWhitespace(args);
            if (*t) {
                retCode = _wtoi(t);
            }
        }
        g_FunctionReturnCode = retCode;
        g_LastExitCode = retCode;
        return retCode;
    }
    if (!g_CurrentScript || !g_CurrentScript->active) {
        wprintf(L"[CommandCore] RETURN can only be used inside a script.\n");
        return 1;
    }
    if (g_CurrentScript->gosubDepth == 0) {
        wprintf(L"[CommandCore] RETURN without matching GOSUB.\n");
        return 1;
    }

    g_CurrentScript->gosubDepth--;
    GosubFrame frame = g_CurrentScript->gosubStack[g_CurrentScript->gosubDepth];

    g_CurrentScript->returnRequested = true;
    g_CurrentScript->returnPos = frame.filePos;
    g_CurrentScript->returnLineNumber = frame.lineNumber;

    int retCode = 0;
    if (args && *args) {
        wchar_t *t = TrimWhitespace(args);
        if (*t) {
            retCode = _wtoi(t);
        }
    }
    g_LastExitCode = retCode;
    return retCode;
}

int Builtin_On(wchar_t *args) {
    if (args) {
        wchar_t *trim = TrimWhitespace(args);
        if (wcscmp(trim, L"/?") == 0 || _wcsicmp(trim, L"-h") == 0 || _wcsicmp(trim, L"--help") == 0) {
            Builtin_Help(L"on");
            return 0;
        }
    }
    if (!g_CurrentScript || !g_CurrentScript->active) {
        wprintf(L"[CommandCore] ON can only be used inside a script.\n");
        return 1;
    }

    wchar_t *cursor = args;
    wchar_t subVerb[64];
    if (!ReadPathToken(&cursor, subVerb, _countof(subVerb))) {
        wprintf(L"Usage: on error goto <label> | on error off\n");
        return 1;
    }

    if (_wcsicmp(subVerb, L"error") == 0) {
        wchar_t action[64];
        if (!ReadPathToken(&cursor, action, _countof(action))) {
            wprintf(L"Usage: on error goto <label> | on error off\n");
            return 1;
        }
        if (_wcsicmp(action, L"off") == 0) {
            g_CurrentScript->onErrorLabel[0] = L'\0';
            g_CurrentScript->onErrorActive = false;
            return 0;
        }
        if (_wcsicmp(action, L"goto") == 0) {
            wchar_t label[256];
            if (!ReadPathToken(&cursor, label, _countof(label))) {
                wprintf(L"Usage: on error goto <label>\n");
                return 1;
            }
            const wchar_t *clean = (label[0] == L':') ? label + 1 : label;
            wcscpy_s(g_CurrentScript->onErrorLabel, _countof(g_CurrentScript->onErrorLabel), clean);
            g_CurrentScript->onErrorActive = false;
            return 0;
        }
    }

    wprintf(L"Usage: on error goto <label> | on error off\n");
    return 1;
}

int Builtin_Trap(wchar_t *args) {
    if (args) {
        wchar_t *trim = TrimWhitespace(args);
        if (wcscmp(trim, L"/?") == 0 || _wcsicmp(trim, L"-h") == 0 || _wcsicmp(trim, L"--help") == 0) {
            Builtin_Help(L"trap");
            return 0;
        }
    }
    if (!g_CurrentScript || !g_CurrentScript->active) {
        wprintf(L"[CommandCore] TRAP can only be used inside a script.\n");
        return 1;
    }

    if (args) {
        wchar_t *t = TrimWhitespace(args);
        if (t[0] == L'-' && t[1] == L'-' && (t[2] == L'\0' || iswspace(t[2]))) args = t + 2;
    }

    bool printOnly = false;
    if (args) {
        wchar_t *t = TrimWhitespace(args);
        if (t[0] == L'-' && t[1] == L'p' && (t[2] == L'\0' || iswspace(t[2]))) {
            printOnly = true;
            args = t + 2;
        }
    }

    if (!args || !*args || printOnly) {
        bool wantExit = true, wantInt = true, wantErr = true;
        if (printOnly && TrimWhitespace(args)[0]) {
            wantExit = wantInt = wantErr = false;
            wchar_t *c = TrimWhitespace(args);
            wchar_t s[64];
            while (ReadPathToken(&c, s, _countof(s))) {
                if (_wcsicmp(s, L"EXIT") == 0 || _wcsicmp(s, L"0") == 0) wantExit = true;
                else if (_wcsicmp(s, L"INT") == 0 || _wcsicmp(s, L"SIGINT") == 0 || _wcsicmp(s, L"2") == 0) wantInt = true;
                else if (_wcsicmp(s, L"ERR") == 0 || _wcsicmp(s, L"ERROR") == 0) wantErr = true;
            }
        }
        bool any = false;
        if (wantExit && g_CurrentScript->trapExitCmd[0]) {
            wprintf(L"trap -- '%s' EXIT\n", g_CurrentScript->trapExitCmd);
            any = true;
        }
        if (wantInt && g_CurrentScript->trapIntCmd[0]) {
            wprintf(L"trap -- '%s' INT\n", g_CurrentScript->trapIntCmd);
            any = true;
        }
        if (wantErr && g_CurrentScript->trapErrCmd[0]) {
            wprintf(L"trap -- '%s' ERR\n", g_CurrentScript->trapErrCmd);
            any = true;
        }
        if (!any) wprintf(L"No active traps configured.\n");
        return 0;
    }

    wchar_t *cursor = args;
    wchar_t action[MAX_CMD_LEN];
    if (!ReadTokenEx(&cursor, action, _countof(action), true)) {
        wprintf(L"Usage: trap <command> <signal ...> | trap - <signal ...>\n");
        return 1;
    }

    bool isClear = (wcscmp(action, L"-") == 0 || wcscmp(action, L"\"\"") == 0 || action[0] == L'\0');

    wchar_t sig[64];
    while (ReadPathToken(&cursor, sig, _countof(sig))) {
        if (_wcsicmp(sig, L"EXIT") == 0 || _wcsicmp(sig, L"0") == 0) {
            if (isClear) g_CurrentScript->trapExitCmd[0] = L'\0';
            else wcscpy_s(g_CurrentScript->trapExitCmd, _countof(g_CurrentScript->trapExitCmd), action);
        } else if (_wcsicmp(sig, L"INT") == 0 || _wcsicmp(sig, L"SIGINT") == 0 || _wcsicmp(sig, L"2") == 0) {
            if (isClear) g_CurrentScript->trapIntCmd[0] = L'\0';
            else wcscpy_s(g_CurrentScript->trapIntCmd, _countof(g_CurrentScript->trapIntCmd), action);
        } else if (_wcsicmp(sig, L"ERR") == 0 || _wcsicmp(sig, L"ERROR") == 0) {
            if (isClear) g_CurrentScript->trapErrCmd[0] = L'\0';
            else wcscpy_s(g_CurrentScript->trapErrCmd, _countof(g_CurrentScript->trapErrCmd), action);
        }
    }
    return 0;
}

static void ReplaceLoopToken(const wchar_t *tmpl, const wchar_t *varTok, const wchar_t *val,
                             wchar_t *out, size_t outCount) {
    if (!out || outCount == 0) return;
    out[0] = L'\0';
    if (!tmpl || !varTok || !val) return;

    CmdcStringBuilder sb;
    CmdcSbInit(&sb, wcslen(tmpl) + wcslen(val) * 2 + 64);

    wchar_t singleTok[64] = {0};
    wchar_t doubleTok[64] = {0};
    wchar_t cleanVar = L'\0';

    if (varTok[0] == L'%' && varTok[1] == L'%') {
        wcscpy_s(doubleTok, _countof(doubleTok), varTok);
        wcscpy_s(singleTok, _countof(singleTok), varTok + 1);
        cleanVar = varTok[2];
    } else if (varTok[0] == L'%') {
        wcscpy_s(singleTok, _countof(singleTok), varTok);
        swprintf_s(doubleTok, _countof(doubleTok), L"%%%s", varTok);
        cleanVar = varTok[1];
    } else {
        swprintf_s(singleTok, _countof(singleTok), L"%%%s", varTok);
        swprintf_s(doubleTok, _countof(doubleTok), L"%%%%%s", varTok);
        cleanVar = varTok[0];
    }
    size_t sLen = wcslen(singleTok);
    size_t dLen = wcslen(doubleTok);

    const wchar_t *p = tmpl;
    while (*p) {
        /* Support parameter modifier expansions on loop variables: %%~[modifiers]var or %~[modifiers]var */
        if (*p == L'%' && *(p + 1) == L'~') {
            size_t mStart = 2;
            size_t mEnd = mStart;
            while (p[mEnd] && iswalpha(p[mEnd]) && p[mEnd] != cleanVar && towlower(p[mEnd]) != towlower(cleanVar)) mEnd++;
            if (p[mEnd] && cleanVar && (p[mEnd] == cleanVar || towlower(p[mEnd]) == towlower(cleanVar))) {
                wchar_t mod[32] = {0};
                size_t mLen = mEnd - mStart;
                if (mLen >= _countof(mod)) mLen = _countof(mod) - 1;
                wcsncpy_s(mod, _countof(mod), p + mStart, mLen);
                wchar_t modVal[MAX_PATH_LEN] = {0};
                EvaluatePathModifiers(mod, mLen, val, modVal, _countof(modVal));
                CmdcSbAppend(&sb, modVal);
                p += mEnd + 1;
                continue;
            }
        } else if (*p == L'%' && *(p + 1) == L'%' && *(p + 2) == L'~') {
            size_t mStart = 3;
            size_t mEnd = mStart;
            while (p[mEnd] && iswalpha(p[mEnd]) && p[mEnd] != cleanVar && towlower(p[mEnd]) != towlower(cleanVar)) mEnd++;
            if (p[mEnd] && cleanVar && (p[mEnd] == cleanVar || towlower(p[mEnd]) == towlower(cleanVar))) {
                wchar_t mod[32] = {0};
                size_t mLen = mEnd - mStart;
                if (mLen >= _countof(mod)) mLen = _countof(mod) - 1;
                wcsncpy_s(mod, _countof(mod), p + mStart, mLen);
                wchar_t modVal[MAX_PATH_LEN] = {0};
                EvaluatePathModifiers(mod, mLen, val, modVal, _countof(modVal));
                CmdcSbAppend(&sb, modVal);
                p += mEnd + 1;
                continue;
            }
        }

        if (dLen > 0 && _wcsnicmp(p, doubleTok, dLen) == 0) {
            CmdcSbAppend(&sb, val);
            p += dLen;
            continue;
        }
        if (sLen > 0 && _wcsnicmp(p, singleTok, sLen) == 0) {
            CmdcSbAppend(&sb, val);
            p += sLen;
            continue;
        }
        CmdcSbAppendChar(&sb, *p);
        p++;
    }

    if (sb.data) {
        wcsncpy_s(out, outCount, sb.data, _TRUNCATE);
    }
    CmdcSbFree(&sb);
}

/* Global Shell Function and POSIX Loop State */
#define MAX_SHELL_FUNCTIONS 256
ShellFunction g_ShellFunctions[MAX_SHELL_FUNCTIONS] = {{{0}, NULL, false}};
size_t g_ShellFunctionCount = 0;
int g_FunctionDepth = 0;
bool g_FunctionReturnRequested = false;
int g_FunctionReturnCode = 0;
int g_PosixLoopDepth = 0;
bool g_PosixLoopBreak = false;
bool g_PosixLoopContinue = false;
int g_PosixLoopBreakLevels = 0;
int g_PosixLoopContinueLevels = 0;
bool g_PosixNounsetError = false;

typedef struct LocalVarBackup {
    wchar_t name[256];
    wchar_t *origVal;
    bool existed;
    bool exported;
} LocalVarBackup;

typedef struct FunctionFrame {
    wchar_t *args[MAX_SCRIPT_ARGS];
    wchar_t allArgs[MAX_CMD_LEN];
    size_t argCount;
    LocalVarBackup locals[64];
    size_t localCount;
    struct FunctionFrame *prev;
} FunctionFrame;

static FunctionFrame *g_CurrentFunctionFrame = NULL;

int Builtin_Local(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) return 0;
    if (!g_CurrentFunctionFrame) {
        return Builtin_Set(args);
    }
    wchar_t *trimmed = TrimWhitespace(args);
    wchar_t *eq = wcschr(trimmed, L'=');
    wchar_t name[256] = {0};
    wchar_t val[MAX_CMD_LEN] = {0};
    if (eq) {
        size_t nlen = (size_t)(eq - trimmed);
        if (nlen >= _countof(name)) nlen = _countof(name) - 1;
        wcsncpy_s(name, _countof(name), trimmed, nlen);
        wcscpy_s(val, _countof(val), eq + 1);
    } else {
        wcscpy_s(name, _countof(name), trimmed);
    }
    if (IsReadonlyVar(name)) {
        fwprintf(stderr, L"sh: local: %s: readonly variable\n", name);
        return 1;
    }
    if (name[0] && g_CurrentFunctionFrame->localCount < 64) {
        LocalVarBackup *bk = &g_CurrentFunctionFrame->locals[g_CurrentFunctionFrame->localCount++];
        wcscpy_s(bk->name, _countof(bk->name), name);
        bk->exported = ShellVariableIsExported(name);
        if (ShellVariableExists(name)) {
            bk->origVal = (wchar_t *)calloc(MAX_CMD_LEN, sizeof(wchar_t));
            if (bk->origVal) ShellGetVariable(name, bk->origVal, MAX_CMD_LEN);
            bk->existed = bk->origVal != NULL;
        } else {
            bk->origVal = NULL;
            bk->existed = false;
        }
    }
    ShellSetVariable(name, eq ? val : L"", false);
    return 0;
}

ShellFunction *FindShellFunction(const wchar_t *name) {
    if (!name || !*name) return NULL;
    for (size_t i = 0; i < g_ShellFunctionCount; i++) {
        if (g_ShellFunctions[i].used && wcscmp(g_ShellFunctions[i].name, name) == 0) {
            return &g_ShellFunctions[i];
        }
    }
    for (size_t i = 0; i < g_ShellFunctionCount; i++) {
        if (g_ShellFunctions[i].used && _wcsicmp(g_ShellFunctions[i].name, name) == 0) {
            return &g_ShellFunctions[i];
        }
    }
    return NULL;
}

bool DefineShellFunction(const wchar_t *name, const wchar_t *body) {
    if (!name || !*name || !body) return false;
    for (size_t i = 0; i < g_ShellFunctionCount; i++) {
        if (g_ShellFunctions[i].used && wcscmp(g_ShellFunctions[i].name, name) == 0) {
            free(g_ShellFunctions[i].body);
            g_ShellFunctions[i].body = _wcsdup(body);
            return true;
        }
    }
    if (g_ShellFunctionCount < MAX_SHELL_FUNCTIONS) {
        size_t idx = g_ShellFunctionCount++;
        wcscpy_s(g_ShellFunctions[idx].name, _countof(g_ShellFunctions[idx].name), name);
        g_ShellFunctions[idx].body = _wcsdup(body);
        g_ShellFunctions[idx].used = true;
        return true;
    }
    return false;
}

bool CheckFunctionDeclaration(const wchar_t *line, wchar_t *outName, size_t nameMax, const wchar_t **pAfterOpenBrace) {
    if (!line || !outName || nameMax == 0) return false;
    const wchar_t *p = line;
    while (*p == L' ' || *p == L'\t') p++;
    if (!*p) return false;

    bool hasFunctionKeyword = false;
    if (wcsncmp(p, L"function", 8) == 0 && (p[8] == L' ' || p[8] == L'\t' || p[8] == L'(')) {
        hasFunctionKeyword = true;
        p += 8;
        while (*p == L' ' || *p == L'\t') p++;
    }

    size_t ni = 0;
    while (*p && (iswalnum(*p) || *p == L'_' || *p == L'-')) {
        if (ni < nameMax - 1) {
            outName[ni++] = *p;
        }
        p++;
    }
    outName[ni] = L'\0';
    if (ni == 0) return false;

    while (*p == L' ' || *p == L'\t') p++;

    if (*p == L'(') {
        p++;
        while (*p == L' ' || *p == L'\t') p++;
        if (*p != L')') return false;
        p++;
        while (*p == L' ' || *p == L'\t') p++;
    } else if (!hasFunctionKeyword) {
        return false;
    }

    if (*p == L'{') {
        p++;
        if (pAfterOpenBrace) *pAfterOpenBrace = p;
        return true;
    }
    return false;
}

int ExecutePosixWhileUntil(const wchar_t *condition, const wchar_t *loopBody, bool isUntil) {
    if (!condition || !loopBody) return 1;
    if (g_PosixLoopDepth >= 64) {
        fwprintf(stderr, L"loop: maximum nesting depth exceeded (64)\n");
        return 1;
    }

    int lastRc = 0;
    g_PosixLoopDepth++;

    while (!g_Interrupted) {
        if (g_FunctionReturnRequested) break;

        wchar_t expCond[MAX_CMD_LEN] = {0};
        ExpandDualVariables(condition, expCond, _countof(expCond));
        int condRc = ExecuteCommand(expCond);

        if (!isUntil) {
            if (condRc != 0) break;
        } else {
            if (condRc == 0) break;
        }

        g_PosixLoopBreak = false;
        g_PosixLoopContinue = false;

        lastRc = ExecuteScriptFromMemory(loopBody, true);

        if (g_PosixLoopBreak) {
            if (g_PosixLoopBreakLevels > 1) {
                g_PosixLoopBreakLevels--;
            } else {
                g_PosixLoopBreakLevels = 0;
                g_PosixLoopBreak = false;
            }
            break;
        }
        if (g_PosixLoopContinue) {
            if (g_PosixLoopContinueLevels > 1) {
                g_PosixLoopContinueLevels--;
                break;
            }
            g_PosixLoopContinueLevels = 0;
            g_PosixLoopContinue = false;
        }
        if (g_FunctionReturnRequested || g_Interrupted) {
            break;
        }
    }

    g_PosixLoopDepth--;
    g_LastExitCode = lastRc;
    return lastRc;
}

int ExecutePosixForArith(const wchar_t *initExpr, const wchar_t *condExpr, const wchar_t *stepExpr, const wchar_t *loopBody) {
    if (!loopBody) return 1;
    if (g_PosixLoopDepth >= 64) {
        fwprintf(stderr, L"loop: maximum nesting depth exceeded (64)\n");
        return 1;
    }

    int lastRc = 0;
    g_PosixLoopDepth++;

    if (initExpr && *TrimWhitespace((wchar_t *)initExpr)) {
        wchar_t expInit[MAX_CMD_LEN] = {0};
        ExpandDualVariables(initExpr, expInit, _countof(expInit));
        long long dummy = 0;
        EvaluateMathExpr(TrimWhitespace(expInit), &dummy);
    }

    while (!g_Interrupted) {
        if (g_FunctionReturnRequested) break;

        if (condExpr && *TrimWhitespace((wchar_t *)condExpr)) {
            wchar_t expCond[MAX_CMD_LEN] = {0};
            ExpandDualVariables(condExpr, expCond, _countof(expCond));
            long long condVal = 0;
            if (!EvaluateMathExpr(TrimWhitespace(expCond), &condVal) || condVal == 0) {
                break;
            }
        }

        g_PosixLoopBreak = false;
        g_PosixLoopContinue = false;

        lastRc = ExecuteScriptFromMemory(loopBody, true);

        if (g_PosixLoopBreak) {
            if (g_PosixLoopBreakLevels > 1) {
                g_PosixLoopBreakLevels--;
            } else {
                g_PosixLoopBreakLevels = 0;
                g_PosixLoopBreak = false;
            }
            break;
        }
        if (g_PosixLoopContinue) {
            if (g_PosixLoopContinueLevels > 1) {
                g_PosixLoopContinueLevels--;
                break;
            }
            g_PosixLoopContinueLevels = 0;
            g_PosixLoopContinue = false;
        }
        if (g_FunctionReturnRequested || g_Interrupted) break;

        if (stepExpr && *TrimWhitespace((wchar_t *)stepExpr)) {
            wchar_t expStep[MAX_CMD_LEN] = {0};
            ExpandDualVariables(stepExpr, expStep, _countof(expStep));
            long long dummy = 0;
            EvaluateMathExpr(TrimWhitespace(expStep), &dummy);
        }
    }

    g_PosixLoopDepth--;
    g_LastExitCode = lastRc;
    return lastRc;
}

int ExecutePosixFor(const wchar_t *varName, const wchar_t *wordsStr, const wchar_t *loopBody) {
    if (!varName || !*varName || !loopBody) return 1;
    if (g_PosixLoopDepth >= 64) {
        fwprintf(stderr, L"loop: maximum nesting depth exceeded (64)\n");
        return 1;
    }

    int lastRc = 0;
    g_PosixLoopDepth++;

    wchar_t expandedWords[MAX_CMD_LEN * 2] = {0};
    if (wordsStr && *wordsStr) {
        ExpandPosixCommandVariables(wordsStr, expandedWords,
                                    _countof(expandedWords));
    } else {
        if (g_CurrentScript && g_CurrentScript->argCount > 0) {
            for (size_t i = 1; i <= g_CurrentScript->argCount && i < MAX_SCRIPT_ARGS; i++) {
                const wchar_t *a = g_CurrentScript->args[i] ? g_CurrentScript->args[i] : L"";
                size_t curLen = wcslen(expandedWords);
                size_t argLen = wcslen(a);
                if (curLen + (i > 1 ? 1 : 0) + argLen + 1 < _countof(expandedWords)) {
                    if (i > 1) wcscat_s(expandedWords, _countof(expandedWords), L" ");
                    wcscat_s(expandedWords, _countof(expandedWords), a);
                }
            }
        }
    }

    wchar_t expandedFields[MAX_CMD_LEN * 2] = {0};
    if (!ExpandPosixCommandWords(expandedWords, expandedFields, _countof(expandedFields))) {
        g_PosixLoopDepth--;
        return 2;
    }

    wchar_t *cursor = expandedFields;
    wchar_t token[MAX_CMD_LEN];

    while (!g_Interrupted && ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (g_FunctionReturnRequested) break;

        if (wcschr(token, L'*') || wcschr(token, L'?')) {
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(token, &fd);
            if (h != INVALID_HANDLE_VALUE) {
                wchar_t dirPrefix[MAX_PATH_LEN] = {0};
                const wchar_t *lastSlash = wcsrchr(token, L'\\');
                if (!lastSlash) lastSlash = wcsrchr(token, L'/');
                if (lastSlash) {
                    size_t plen = (size_t)(lastSlash - token + 1);
                    wcsncpy_s(dirPrefix, _countof(dirPrefix), token, plen);
                }

                do {
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

                    wchar_t fullPath[MAX_PATH_LEN];
                    if (dirPrefix[0]) {
                        swprintf_s(fullPath, _countof(fullPath), L"%s%s", dirPrefix, fd.cFileName);
                    } else {
                        wcscpy_s(fullPath, _countof(fullPath), fd.cFileName);
                    }

                    StoreScriptVariable(varName, fullPath);
                    g_PosixLoopBreak = false;
                    g_PosixLoopContinue = false;

                    lastRc = ExecuteScriptFromMemory(loopBody, true);

                    if (g_PosixLoopBreak || (g_PosixLoopContinue && g_PosixLoopContinueLevels > 1)) break;
                    if (g_PosixLoopContinue) {
                        g_PosixLoopContinueLevels = 0;
                        g_PosixLoopContinue = false;
                    }
                    if (g_FunctionReturnRequested || g_Interrupted) break;
                } while (!g_Interrupted && FindNextFileW(h, &fd));
                FindClose(h);

                if (g_PosixLoopBreak) {
                    if (g_PosixLoopBreakLevels > 1) {
                        g_PosixLoopBreakLevels--;
                    } else {
                        g_PosixLoopBreakLevels = 0;
                        g_PosixLoopBreak = false;
                    }
                    break;
                }
                if (g_PosixLoopContinue && g_PosixLoopContinueLevels > 1) {
                    g_PosixLoopContinueLevels--;
                    break;
                }
                if (g_FunctionReturnRequested || g_Interrupted) break;
                continue;
            }
        }

        StoreScriptVariable(varName, token);
        g_PosixLoopBreak = false;
        g_PosixLoopContinue = false;

        lastRc = ExecuteScriptFromMemory(loopBody, true);

        if (g_PosixLoopBreak) {
            if (g_PosixLoopBreakLevels > 1) {
                g_PosixLoopBreakLevels--;
            } else {
                g_PosixLoopBreakLevels = 0;
                g_PosixLoopBreak = false;
            }
            break;
        }
        if (g_PosixLoopContinue) {
            if (g_PosixLoopContinueLevels > 1) {
                g_PosixLoopContinueLevels--;
                break;
            }
            g_PosixLoopContinueLevels = 0;
            g_PosixLoopContinue = false;
        }
        if (g_FunctionReturnRequested || g_Interrupted) break;
    }

    g_PosixLoopDepth--;
    g_LastExitCode = lastRc;
    return lastRc;
}

int ExecutePosixCase(const wchar_t *wordExpr, const wchar_t *clausesBody) {
    if (!wordExpr || !clausesBody) return 0;

    wchar_t expWord[MAX_CMD_LEN] = {0};
    ExpandDualVariables(wordExpr, expWord, _countof(expWord));
    wchar_t *wTrim = TrimWhitespace(expWord);
    size_t wl = wcslen(wTrim);
    if (wl >= 2 && ((wTrim[0] == L'"' && wTrim[wl - 1] == L'"') || (wTrim[0] == L'\'' && wTrim[wl - 1] == L'\''))) {
        wTrim[wl - 1] = L'\0';
        wTrim++;
    }

    const wchar_t *p = clausesBody;
    int lastRc = 0;

    while (*p) {
        while (*p && (iswspace(*p) || *p == L';')) p++;
        if (!*p) break;
        if ((wcsncmp(p, L"esac", 4) == 0) && (p[4] == L'\0' || iswspace(p[4]) || p[4] == L';')) {
            break;
        }
        if (*p == L'(') p++;

        /* Find closing ')' of pattern list outside quotes */
        bool inQ = false;
        wchar_t qC = 0;
        const wchar_t *patStart = p;
        const wchar_t *patEnd = NULL;
        while (*p) {
            if (!inQ && (*p == L'"' || *p == L'\'')) {
                inQ = true;
                qC = *p;
            } else if (inQ && *p == qC) {
                inQ = false;
            } else if (!inQ && *p == L')') {
                patEnd = p;
                p++;
                break;
            }
            p++;
        }
        if (!patEnd) break;

        wchar_t patList[MAX_CMD_LEN] = {0};
        size_t patLen = (size_t)(patEnd - patStart);
        if (patLen >= _countof(patList)) patLen = _countof(patList) - 1;
        wcsncpy_s(patList, _countof(patList), patStart, patLen);

        /* Find ';;' or 'esac' marking the end of this clause's body */
        const wchar_t *cmdStart = p;
        const wchar_t *cmdEnd = NULL;
        inQ = false;
        int subCase = 0;
        while (*p) {
            if (!inQ && (*p == L'"' || *p == L'\'')) {
                inQ = true;
                qC = *p;
            } else if (inQ && *p == qC) {
                inQ = false;
            } else if (!inQ) {
                if ((p == cmdStart || iswspace(*(p - 1)) || *(p - 1) == L';') &&
                    wcsncmp(p, L"case", 4) == 0 && iswspace(p[4])) {
                    subCase++;
                } else if ((p == cmdStart || iswspace(*(p - 1)) || *(p - 1) == L';') &&
                           wcsncmp(p, L"esac", 4) == 0 && (p[4] == L'\0' || iswspace(p[4]) || p[4] == L';')) {
                    if (subCase > 0) {
                        subCase--;
                    } else {
                        cmdEnd = p;
                        break;
                    }
                } else if (subCase == 0 && p[0] == L';' && p[1] == L';') {
                    cmdEnd = p;
                    p += 2;
                    break;
                }
            }
            p++;
        }
        if (!cmdEnd) cmdEnd = p;

        /* Check if any '|'-delimited pattern in patList matches wTrim */
        bool matched = false;
        wchar_t *savePat = NULL;
        wchar_t *onePat = wcstok_s(patList, L"|", &savePat);
        while (onePat) {
            wchar_t expPat[MAX_CMD_LEN] = {0};
            ExpandDualVariables(TrimWhitespace(onePat), expPat, _countof(expPat));
            wchar_t *pt = TrimWhitespace(expPat);
            size_t pl = wcslen(pt);
            if (pl >= 2 && ((pt[0] == L'"' && pt[pl - 1] == L'"') || (pt[0] == L'\'' && pt[pl - 1] == L'\''))) {
                pt[pl - 1] = L'\0';
                pt++;
            }
            if (wcscmp(pt, L"*") == 0 || wcscmp(wTrim, pt) == 0 || MatchWildcard(pt, wTrim)) {
                matched = true;
                break;
            }
            onePat = wcstok_s(NULL, L"|", &savePat);
        }

        if (matched) {
            size_t cLen = (size_t)(cmdEnd - cmdStart);
            wchar_t *clauseCmd = (wchar_t *)calloc(cLen + 2, sizeof(wchar_t));
            if (clauseCmd) {
                wcsncpy_s(clauseCmd, cLen + 2, cmdStart, cLen);
                lastRc = ExecuteScriptFromMemory(TrimWhitespace(clauseCmd), true);
                free(clauseCmd);
            }
            break;
        }
    }

    g_LastExitCode = lastRc;
    return lastRc;
}

int Builtin_Case(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) return 1;
    const wchar_t *p = TrimWhitespace(args);
    const wchar_t *inPos = wcsstr(p, L" in ");
    if (!inPos) inPos = wcsstr(p, L"\tin ");
    if (!inPos) inPos = wcsstr(p, L" in\t");
    if (!inPos) inPos = wcsstr(p, L" in;");
    if (!inPos) return 1;

    wchar_t wordBuf[MAX_CMD_LEN] = {0};
    size_t wLen = (size_t)(inPos - p);
    if (wLen >= _countof(wordBuf)) wLen = _countof(wordBuf) - 1;
    wcsncpy_s(wordBuf, _countof(wordBuf), p, wLen);

    const wchar_t *clauses = inPos + 3;
    if (*clauses == L';' || iswspace(*clauses)) clauses++;
    return ExecutePosixCase(TrimWhitespace(wordBuf), clauses);
}

int ExecuteShellFunction(ShellFunction *fn, const wchar_t *args) {
    if (!fn || !fn->body) return 1;
    if (g_FunctionDepth >= 64) {
        fwprintf(stderr, L"function: maximum recursion depth exceeded (64)\n");
        return 1;
    }

    FunctionFrame *frame = (FunctionFrame *)calloc(1, sizeof(FunctionFrame));
    if (!frame) return 1;

    bool createdSubCtx = false;
    ScriptContext *prevScript = g_CurrentScript;
    if (!g_CurrentScript) {
        g_CurrentScript = (ScriptContext *)calloc(1, sizeof(ScriptContext));
        if (!g_CurrentScript) {
            free(frame);
            return 1;
        }
        g_CurrentScript->active = true;
        g_CurrentScript->isPosix = true;
        createdSubCtx = true;
    }

    memcpy(frame->args, g_CurrentScript->args, sizeof(frame->args));
    memcpy(frame->allArgs, g_CurrentScript->allArgs, sizeof(frame->allArgs));
    frame->argCount = g_CurrentScript->argCount;

    for (size_t i = 1; i < MAX_SCRIPT_ARGS; i++) {
        g_CurrentScript->args[i] = NULL;
    }
    g_CurrentScript->argCount = 0;
    if (args && *args) {
        wcscpy_s(g_CurrentScript->allArgs, _countof(g_CurrentScript->allArgs), args);
        wchar_t *cursor = g_CurrentScript->allArgs;
        wchar_t token[MAX_CMD_LEN];
        while (ReadTokenEx(&cursor, token, MAX_CMD_LEN, true)) {
            if (g_CurrentScript->argCount + 1 < MAX_SCRIPT_ARGS) {
                g_CurrentScript->argCount++;
                SetScriptArg(g_CurrentScript, g_CurrentScript->argCount, token);
            }
        }
        wcscpy_s(g_CurrentScript->allArgs, _countof(g_CurrentScript->allArgs), args);
    } else {
        g_CurrentScript->allArgs[0] = L'\0';
    }

    frame->prev = g_CurrentFunctionFrame;
    g_CurrentFunctionFrame = frame;

    g_FunctionDepth++;
    bool wasReturnRequested = g_FunctionReturnRequested;
    g_FunctionReturnRequested = false;

    int rc = ExecuteScriptFromMemory(fn->body, true);

    if (g_FunctionReturnRequested) {
        rc = g_FunctionReturnCode;
        g_FunctionReturnRequested = wasReturnRequested;
    }
    g_FunctionDepth--;

    for (size_t i = frame->localCount; i > 0; i--) {
        LocalVarBackup *bk = &frame->locals[i - 1];
        if (bk->existed && bk->origVal) {
            ShellSetVariable(bk->name, bk->origVal, bk->exported);
            free(bk->origVal);
        } else {
            ShellUnsetVariable(bk->name);
        }
    }
    g_CurrentFunctionFrame = frame->prev;

    for (size_t i = 1; i < MAX_SCRIPT_ARGS; i++) {
        free(g_CurrentScript->args[i]);
        g_CurrentScript->args[i] = NULL;
    }
    memcpy(g_CurrentScript->args, frame->args, sizeof(frame->args));
    memcpy(g_CurrentScript->allArgs, frame->allArgs, sizeof(frame->allArgs));
    g_CurrentScript->argCount = frame->argCount;

    if (createdSubCtx) {
        FreeScriptContext(g_CurrentScript);
        g_CurrentScript = prevScript;
    }

    free(frame);
    g_LastExitCode = rc;
    return rc;
}

static const wchar_t *FindKeywordUnquoted(const wchar_t *str, const wchar_t *kw) {
    if (!str || !kw || !*kw) return NULL;
    size_t kwLen = wcslen(kw);
    bool inSingle = false, inDouble = false;
    for (const wchar_t *p = str; *p; p++) {
        if (*p == L'\\' && !inSingle && p[1]) { p++; continue; }
        if (*p == L'\'' && !inDouble) { inSingle = !inSingle; continue; }
        if (*p == L'"' && !inSingle) { inDouble = !inDouble; continue; }
        if (!inSingle && !inDouble && wcsncmp(p, kw, kwLen) == 0) {
            return p;
        }
    }
    return NULL;
}

static const wchar_t *FindDoClauseUnquoted(const wchar_t *str) {
    const wchar_t *p = FindKeywordUnquoted(str, L"; do");
    if (!p) p = FindKeywordUnquoted(str, L";do");
    if (!p) p = FindKeywordUnquoted(str, L" do ");
    return p;
}

static const wchar_t *FindDoneClauseUnquoted(const wchar_t *str) {
    const wchar_t *p = FindKeywordUnquoted(str, L"; done");
    if (!p) p = FindKeywordUnquoted(str, L";done");
    if (!p) {
        size_t len = wcslen(str);
        if (len >= 4 && wcscmp(str + len - 4, L"done") == 0 &&
            (len == 4 || iswspace(str[len - 5]) || str[len - 5] == L';')) {
            p = str + len - 4;
        }
    }
    return p;
}

int Builtin_While(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"Usage: while <condition>; do <command>; done\n");
        return 1;
    }
    wchar_t *trimArgs = TrimWhitespace(args);
    if (wcscmp(trimArgs, L"/?") == 0 || _wcsicmp(trimArgs, L"-h") == 0 || _wcsicmp(trimArgs, L"--help") == 0) {
        Builtin_Help(L"while");
        return 0;
    }
    const wchar_t *doPos = FindDoClauseUnquoted(trimArgs);
    if (!doPos) {
        wprintf(L"Syntax error: 'do' expected in while loop\n");
        return 1;
    }

    wchar_t condStr[MAX_CMD_LEN] = {0};
    size_t cLen = (size_t)(doPos - trimArgs);
    if (cLen >= _countof(condStr)) cLen = _countof(condStr) - 1;
    wcsncpy_s(condStr, _countof(condStr), trimArgs, cLen);

    const wchar_t *afterDo = doPos + (*doPos == L';' ? (doPos[1] == L' ' ? 5 : 4) : 4);
    while (*afterDo == L' ' || *afterDo == L'\t') afterDo++;

    const wchar_t *donePos = FindDoneClauseUnquoted(afterDo);
    if (!donePos) {
        wprintf(L"Syntax error: 'done' expected in while loop\n");
        return 1;
    }

    wchar_t bodyStr[MAX_CMD_LEN] = {0};
    size_t bLen = (size_t)(donePos - afterDo);
    if (bLen >= _countof(bodyStr)) bLen = _countof(bodyStr) - 1;
    wcsncpy_s(bodyStr, _countof(bodyStr), afterDo, bLen);

    return ExecutePosixWhileUntil(TrimWhitespace(condStr), TrimWhitespace(bodyStr), false);
}

int Builtin_Until(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"Usage: until <condition>; do <command>; done\n");
        return 1;
    }
    wchar_t *trimArgs = TrimWhitespace(args);
    if (wcscmp(trimArgs, L"/?") == 0 || _wcsicmp(trimArgs, L"-h") == 0 || _wcsicmp(trimArgs, L"--help") == 0) {
        Builtin_Help(L"until");
        return 0;
    }
    const wchar_t *doPos = FindDoClauseUnquoted(trimArgs);
    if (!doPos) {
        wprintf(L"Syntax error: 'do' expected in until loop\n");
        return 1;
    }

    wchar_t condStr[MAX_CMD_LEN] = {0};
    size_t cLen = (size_t)(doPos - trimArgs);
    if (cLen >= _countof(condStr)) cLen = _countof(condStr) - 1;
    wcsncpy_s(condStr, _countof(condStr), trimArgs, cLen);

    const wchar_t *afterDo = doPos + (*doPos == L';' ? (doPos[1] == L' ' ? 5 : 4) : 4);
    while (*afterDo == L' ' || *afterDo == L'\t') afterDo++;

    const wchar_t *donePos = FindDoneClauseUnquoted(afterDo);
    if (!donePos) {
        wprintf(L"Syntax error: 'done' expected in until loop\n");
        return 1;
    }

    wchar_t bodyStr[MAX_CMD_LEN] = {0};
    size_t bLen = (size_t)(donePos - afterDo);
    if (bLen >= _countof(bodyStr)) bLen = _countof(bodyStr) - 1;
    wcsncpy_s(bodyStr, _countof(bodyStr), afterDo, bLen);

    return ExecutePosixWhileUntil(TrimWhitespace(condStr), TrimWhitespace(bodyStr), true);
}

static bool ShouldAbortLoop(void) {
    return g_Interrupted || (g_CurrentScript && g_CurrentScript->active &&
           (g_CurrentScript->gotoLabel[0] != L'\0' || g_CurrentScript->returnRequested)) ||
           g_PosixLoopBreak || g_FunctionReturnRequested;
}

static void ForRecursiveHelper(const wchar_t *baseDir, const wchar_t *pattern, const wchar_t *varTok, const wchar_t *cmdTmpl, int *lastRc, int depth) {
    if (depth > 64 || ShouldAbortLoop()) return;
    wchar_t searchPattern[MAX_PATH_LEN];
    swprintf_s(searchPattern, _countof(searchPattern), L"%s\\*", baseDir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(searchPattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        wchar_t fullItem[MAX_PATH_LEN];
        swprintf_s(fullItem, _countof(fullItem), L"%s\\%s", baseDir, fd.cFileName);

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            ForRecursiveHelper(fullItem, pattern, varTok, cmdTmpl, lastRc, depth + 1);
        } else {
            if (MatchWildcard(pattern, fd.cFileName)) {
                wchar_t cmdBuf[MAX_CMD_LEN];
                ReplaceLoopToken(cmdTmpl, varTok, fullItem, cmdBuf, _countof(cmdBuf));
                *lastRc = ExecuteCommand(cmdBuf);
            }
        }
    } while (!ShouldAbortLoop() && FindNextFileW(h, &fd));
    FindClose(h);
}

typedef struct ForFOptions {
    int tokenIndices[32];
    int tokenCount;
    int skipLines;
    wchar_t eol;
    wchar_t delims[64];
    bool usebackq;
} ForFOptions;

typedef struct ForFToken {
    const wchar_t *start;
    size_t length;
} ForFToken;

static bool ReadForFOptionValue(const wchar_t *options, const wchar_t *name,
                                wchar_t *out, size_t outCount) {
    if (!options || !name || !out || outCount == 0) return false;
    out[0] = L'\0';
    size_t nameLen = wcslen(name);
    const wchar_t *cursor = options;
    while (*cursor) {
        while (*cursor && iswspace(*cursor)) cursor++;
        if (!*cursor) break;
        const wchar_t *start = cursor;
        while (*cursor && !iswspace(*cursor)) cursor++;
        size_t itemLen = (size_t)(cursor - start);
        if (itemLen >= nameLen + 1 &&
            _wcsnicmp(start, name, nameLen) == 0 &&
            start[nameLen] == L'=') {
            size_t valueLen = itemLen - nameLen - 1;
            if (valueLen == 0 && _wcsicmp(name, L"delims") == 0) {
                const wchar_t *trailing = cursor;
                while (*trailing && iswspace(*trailing)) trailing++;
                if (!*trailing && trailing > cursor) {
                    wcscpy_s(out, outCount, L" ");
                    return true;
                }
            }
            if (valueLen >= outCount) valueLen = outCount - 1;
            wmemcpy(out, start + nameLen + 1, valueLen);
            out[valueLen] = L'\0';
            return true;
        }
    }
    return false;
}

static void ParseForFTokens(const wchar_t *spec, ForFOptions *options) {
    options->tokenCount = 0;
    const wchar_t *cursor = spec;
    while (*cursor &&
           (size_t)options->tokenCount < _countof(options->tokenIndices)) {
        while (*cursor && (iswspace(*cursor) || *cursor == L',')) cursor++;
        if (*cursor == L'*') {
            options->tokenIndices[options->tokenCount++] = -1;
            cursor++;
            continue;
        }
        if (!iswdigit(*cursor)) {
            cursor++;
            continue;
        }
        int first = 0;
        while (iswdigit(*cursor)) {
            first = first * 10 + (*cursor++ - L'0');
        }
        int last = first;
        if (*cursor == L'-') {
            cursor++;
            int parsedLast = 0;
            while (iswdigit(*cursor)) {
                parsedLast = parsedLast * 10 + (*cursor++ - L'0');
            }
            if (parsedLast >= first) last = parsedLast;
        }
        for (int value = first;
             value <= last &&
             (size_t)options->tokenCount < _countof(options->tokenIndices);
             value++) {
            options->tokenIndices[options->tokenCount++] = value;
        }
    }
    if (options->tokenCount == 0) {
        options->tokenIndices[0] = 1;
        options->tokenCount = 1;
    }
}

static void ParseForFOptions(const wchar_t *rawOptions, ForFOptions *options) {
    ZeroMemory(options, sizeof(*options));
    wcscpy_s(options->delims, _countof(options->delims), L" \t");
    options->eol = L';';
    options->tokenIndices[0] = 1;
    options->tokenCount = 1;

    wchar_t value[MAX_CMD_LEN] = {0};
    if (ReadForFOptionValue(rawOptions, L"tokens", value, _countof(value))) {
        ParseForFTokens(value, options);
    }
    if (ReadForFOptionValue(rawOptions, L"delims", value, _countof(value))) {
        wcscpy_s(options->delims, _countof(options->delims), value);
    }
    if (ReadForFOptionValue(rawOptions, L"skip", value, _countof(value))) {
        options->skipLines = _wtoi(value);
        if (options->skipLines < 0) options->skipLines = 0;
    }
    if (ReadForFOptionValue(rawOptions, L"eol", value, _countof(value))) {
        options->eol = value[0];
    }
    options->usebackq = ContainsSubstring(rawOptions, L"usebackq", true);
}

static int ExecuteForFIteration(const wchar_t *line, const ForFOptions *options,
                                const wchar_t *varTok, const wchar_t *cmdTmpl) {
    if (!line || !options || !varTok || !cmdTmpl) return 1;

    ForFToken tokens[64] = {{0}};
    int foundCount = 0;
    const wchar_t *cursor = line;
    while (*cursor && (size_t)foundCount < _countof(tokens)) {
        while (*cursor && wcschr(options->delims, *cursor)) cursor++;
        if (!*cursor) break;
        const wchar_t *start = cursor;
        while (*cursor && !wcschr(options->delims, *cursor)) cursor++;
        tokens[foundCount].start = start;
        tokens[foundCount].length = (size_t)(cursor - start);
        foundCount++;
    }
    if (foundCount == 0) return 0;

    wchar_t baseChar = L'\0';
    size_t varLen = wcslen(varTok);
    if (varLen > 0) baseChar = varTok[varLen - 1];
    if (!baseChar) baseChar = L'i';

    wchar_t currentCmd[MAX_CMD_LEN];
    wcscpy_s(currentCmd, _countof(currentCmd), cmdTmpl);
    for (int optionIndex = 0; optionIndex < options->tokenCount; optionIndex++) {
        int tokenIndex = options->tokenIndices[optionIndex];
        const wchar_t *valueStart = L"";
        size_t valueLength = 0;
        if (tokenIndex > 0 && tokenIndex <= foundCount) {
            valueStart = tokens[tokenIndex - 1].start;
            valueLength = tokens[tokenIndex - 1].length;
        } else if (tokenIndex == -1) {
            int remainderIndex = 0;
            if (optionIndex > 0) {
                int previous = options->tokenIndices[optionIndex - 1];
                if (previous > 0) remainderIndex = previous;
            }
            if (remainderIndex < foundCount) {
                valueStart = tokens[remainderIndex].start;
                valueLength = (size_t)((line + wcslen(line)) - valueStart);
            }
        }

        wchar_t value[MAX_CMD_LEN] = {0};
        if (valueLength >= _countof(value)) valueLength = _countof(value) - 1;
        wmemcpy(value, valueStart, valueLength);
        value[valueLength] = L'\0';

        wchar_t currentVar[8] = {0};
        swprintf_s(currentVar, _countof(currentVar), L"%%%c",
                   (wchar_t)(baseChar + optionIndex));
        wchar_t nextCmd[MAX_CMD_LEN] = {0};
        ReplaceLoopToken(currentCmd, currentVar, value,
                         nextCmd, _countof(nextCmd));
        wcscpy_s(currentCmd, _countof(currentCmd), nextCmd);
    }
    return ExecuteCommand(currentCmd);
}

static int ExecuteForFStream(FILE *stream, const ForFOptions *options,
                             const wchar_t *varTok, const wchar_t *cmdTmpl) {
    int lastRc = 0;
    int skipped = 0;
    wchar_t line[MAX_CMD_LEN];
    while (!ShouldAbortLoop() && fgetws(line, _countof(line), stream)) {
        size_t length = wcslen(line);
        while (length > 0 &&
               (line[length - 1] == L'\r' || line[length - 1] == L'\n')) {
            line[--length] = L'\0';
        }
        if (skipped < options->skipLines) {
            skipped++;
            continue;
        }
        if (!*line || (options->eol && line[0] == options->eol)) continue;
        lastRc = ExecuteForFIteration(line, options, varTok, cmdTmpl);
    }
    return lastRc;
}

int Builtin_For(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"Usage: for %%v in (set) do <command>\n"
                L"       for var in <words>; do <command>; done\n");
        return 1;
    }
    wchar_t *trimArgs = TrimWhitespace(args);
    if (trimArgs[0] == L'(' && trimArgs[1] == L'(') {
        const wchar_t *closeArith = wcsstr(trimArgs + 2, L"))");
        if (closeArith) {
            wchar_t header[MAX_CMD_LEN] = {0};
            size_t hLen = (size_t)(closeArith - (trimArgs + 2));
            if (hLen >= _countof(header)) hLen = _countof(header) - 1;
            wcsncpy_s(header, _countof(header), trimArgs + 2, hLen);

            wchar_t initE[256] = {0}, condE[256] = {0}, stepE[256] = {0};
            wchar_t *s1 = wcschr(header, L';');
            if (s1) {
                *s1 = L'\0';
                wcscpy_s(initE, _countof(initE), header);
                wchar_t *s2 = wcschr(s1 + 1, L';');
                if (s2) {
                    *s2 = L'\0';
                    wcscpy_s(condE, _countof(condE), s1 + 1);
                    wcscpy_s(stepE, _countof(stepE), s2 + 1);
                }
            }
            const wchar_t *afterClose = closeArith + 2;
            const wchar_t *doPos = FindDoClauseUnquoted(afterClose);
            if (doPos) {
                const wchar_t *afterDo = doPos + (*doPos == L';' ? (doPos[1] == L' ' ? 5 : 4) : 4);
                while (*afterDo == L' ' || *afterDo == L'\t') afterDo++;
                const wchar_t *donePos = FindDoneClauseUnquoted(afterDo);
                if (donePos) {
                    wchar_t bodyStr[MAX_CMD_LEN] = {0};
                    size_t bLen = (size_t)(donePos - afterDo);
                    if (bLen >= _countof(bodyStr)) bLen = _countof(bodyStr) - 1;
                    wcsncpy_s(bodyStr, _countof(bodyStr), afterDo, bLen);
                    return ExecutePosixForArith(initE, condE, stepE, TrimWhitespace(bodyStr));
                }
            }
        }
    }
    if (trimArgs[0] != L'%' && trimArgs[0] != L'/' && trimArgs[0] != L'-') {
        const wchar_t *doPos = FindDoClauseUnquoted(trimArgs);
        if (doPos) {
            wchar_t *pCursor = trimArgs;
            wchar_t varName[64] = {0};
            if (ReadTokenEx(&pCursor, varName, _countof(varName), true)) {
                wchar_t wordsStr[MAX_CMD_LEN] = {0};
                wchar_t bodyStr[MAX_CMD_LEN] = {0};

                wchar_t inTok[16] = {0};
                wchar_t *savedCursor = pCursor;
                if (ReadTokenEx(&pCursor, inTok, _countof(inTok), true) && _wcsicmp(inTok, L"in") == 0) {
                    const wchar_t *dPos = FindDoClauseUnquoted(pCursor);
                    if (dPos) {
                        size_t wLen = (size_t)(dPos - pCursor);
                        if (wLen >= _countof(wordsStr)) wLen = _countof(wordsStr) - 1;
                        wcsncpy_s(wordsStr, _countof(wordsStr), pCursor, wLen);
                        const wchar_t *afterDo = dPos + (*dPos == L';' ? (dPos[1] == L' ' ? 5 : 4) : 4);
                        while (*afterDo == L' ' || *afterDo == L'\t') afterDo++;
                        const wchar_t *donePos = FindDoneClauseUnquoted(afterDo);
                        if (donePos) {
                            size_t bLen = (size_t)(donePos - afterDo);
                            if (bLen >= _countof(bodyStr)) bLen = _countof(bodyStr) - 1;
                            wcsncpy_s(bodyStr, _countof(bodyStr), afterDo, bLen);
                            return ExecutePosixFor(varName, TrimWhitespace(wordsStr), TrimWhitespace(bodyStr));
                        }
                    }
                } else {
                    pCursor = savedCursor;
                    const wchar_t *dPos = wcsstr(pCursor, L"; do");
                    if (!dPos) dPos = wcsstr(pCursor, L";do");
                    if (!dPos) dPos = wcsstr(pCursor, L" do ");
                    if (dPos) {
                        const wchar_t *afterDo = dPos + (*dPos == L';' ? (dPos[1] == L' ' ? 5 : 4) : 4);
                        while (*afterDo == L' ' || *afterDo == L'\t') afterDo++;
                        const wchar_t *donePos = wcsstr(afterDo, L"; done");
                        if (!donePos) donePos = wcsstr(afterDo, L";done");
                        if (!donePos) {
                            size_t adLen = wcslen(afterDo);
                            if (adLen >= 4 && wcscmp(afterDo + adLen - 4, L"done") == 0 &&
                                (adLen == 4 || iswspace(afterDo[adLen - 5]) || afterDo[adLen - 5] == L';')) {
                                donePos = afterDo + adLen - 4;
                            }
                        }
                        if (donePos) {
                            size_t bLen = (size_t)(donePos - afterDo);
                            if (bLen >= _countof(bodyStr)) bLen = _countof(bodyStr) - 1;
                            wcsncpy_s(bodyStr, _countof(bodyStr), afterDo, bLen);
                            return ExecutePosixFor(varName, L"", TrimWhitespace(bodyStr));
                        }
                    }
                }
            }
        }
    }

    wchar_t *cursor = args;
    wchar_t flag[32] = {0};
    wchar_t rootDir[MAX_PATH_LEN] = {0};
    wchar_t forOpts[MAX_CMD_LEN] = {0};

    wchar_t token[MAX_CMD_LEN];
    while (*cursor) {
        wchar_t *save = cursor;
        if (!ReadTokenEx(&cursor, token, _countof(token), true)) break;

        if (_wcsicmp(token, L"/l") == 0 || _wcsicmp(token, L"-l") == 0) {
            wcscpy_s(flag, _countof(flag), L"/l");
        } else if (_wcsicmp(token, L"/d") == 0 || _wcsicmp(token, L"-d") == 0) {
            wcscpy_s(flag, _countof(flag), L"/d");
        } else if (_wcsicmp(token, L"/r") == 0 || _wcsicmp(token, L"-r") == 0) {
            wcscpy_s(flag, _countof(flag), L"/r");
            wchar_t *subSave = cursor;
            wchar_t subTok[MAX_PATH_LEN];
            if (ReadTokenEx(&cursor, subTok, _countof(subTok), true)) {
                if (subTok[0] != L'%' && _wcsicmp(subTok, L"in") != 0) {
                    wcscpy_s(rootDir, _countof(rootDir), subTok);
                } else {
                    cursor = subSave;
                }
            }
        } else if (_wcsicmp(token, L"/f") == 0 || _wcsicmp(token, L"-f") == 0) {
            wcscpy_s(flag, _countof(flag), L"/f");
            while (iswspace(*cursor)) cursor++;
            if (*cursor == L'"') {
                const wchar_t *optionStart = ++cursor;
                const wchar_t *optionEnd = wcschr(cursor, L'"');
                if (!optionEnd) {
                    wprintf(L"Usage: for /f [\"options\"] %%v in (...) do <command>\n");
                    return 1;
                }
                size_t optionLength = (size_t)(optionEnd - optionStart);
                if (optionLength >= _countof(forOpts)) {
                    optionLength = _countof(forOpts) - 1;
                }
                wmemcpy(forOpts, optionStart, optionLength);
                forOpts[optionLength] = L'\0';
                cursor = (wchar_t *)(optionEnd + 1);
            }
            break;
        } else {
            cursor = save;
            break;
        }
    }

    wchar_t varTok[64] = {0}, inKw[32] = {0};
    if (!ReadTokenEx(&cursor, varTok, _countof(varTok), true) ||
        !ReadTokenEx(&cursor, inKw, _countof(inKw), true) ||
        _wcsicmp(inKw, L"in") != 0) {
        wprintf(L"Usage: for [/d|/r|/l|/f] %%v in (...) do <command>\n");
        return 1;
    }

    while (iswspace(*cursor)) cursor++;
    if (*cursor != L'(') {
        wprintf(L"Usage: for [/d|/r|/l|/f] %%v in (...) do <command>\n");
        return 1;
    }
    cursor++;
    wchar_t *closeParen = NULL;
    wchar_t quote = L'\0';
    for (wchar_t *sc = cursor; *sc; sc++) {
        if (quote) {
            if (*sc == quote) quote = L'\0';
        } else if (*sc == L'"' || *sc == L'\'' || *sc == L'`') {
            quote = *sc;
        } else if (*sc == L')') {
            closeParen = sc;
            break;
        }
    }
    if (!closeParen) {
        wprintf(L"Usage: for [/d|/r|/l|/f] %%v in (...) do <command>\n");
        return 1;
    }

    wchar_t listBuf[MAX_CMD_LEN] = {0};
    wcsncpy_s(listBuf, _countof(listBuf), cursor, (size_t)(closeParen - cursor));
    cursor = closeParen + 1;

    wchar_t doKw[32] = {0};
    if (!ReadTokenEx(&cursor, doKw, _countof(doKw), true) || _wcsicmp(doKw, L"do") != 0) {
        wprintf(L"Usage: for [/d|/r|/l|/f] %%v in (...) do <command>\n");
        return 1;
    }
    wchar_t *cmdTmpl = TrimWhitespace(cursor);
    if (!*cmdTmpl) return 1;

    int lastRc = 0;

    if (_wcsicmp(flag, L"/l") == 0) {
        for (wchar_t *c = listBuf; *c; c++) {
            if (*c == L',') *c = L' ';
        }
        wchar_t *pList = listBuf;
        wchar_t sTok[64] = {0}, stepTok[64] = {0}, endTok[64] = {0};
        ReadTokenEx(&pList, sTok, _countof(sTok), true);
        ReadTokenEx(&pList, stepTok, _countof(stepTok), true);
        ReadTokenEx(&pList, endTok, _countof(endTok), true);
        long long start = _wtoll(sTok);
        long long step = _wtoll(stepTok);
        long long end = _wtoll(endTok);
        if (step == 0) step = 1;

        for (long long i = start; (!ShouldAbortLoop()) && ((step > 0) ? (i <= end) : (i >= end)); i += step) {
            wchar_t numStr[64];
            swprintf_s(numStr, _countof(numStr), L"%lld", i);
            wchar_t cmdBuf[MAX_CMD_LEN];
            ReplaceLoopToken(cmdTmpl, varTok, numStr, cmdBuf, _countof(cmdBuf));
            lastRc = ExecuteCommand(cmdBuf);
        }
        return lastRc;
    }

    if (_wcsicmp(flag, L"/r") == 0) {
        wchar_t base[MAX_PATH_LEN];
        if (rootDir[0]) {
            GetFullPathNameW(rootDir, _countof(base), base, NULL);
        } else {
            GetCurrentDirectoryW(_countof(base), base);
        }
        wchar_t *patCursor = listBuf;
        wchar_t pat[MAX_PATH_LEN];
        while (!ShouldAbortLoop() && ReadTokenEx(&patCursor, pat, _countof(pat), true)) {
            ForRecursiveHelper(base, pat, varTok, cmdTmpl, &lastRc, 0);
        }
        return lastRc;
    }

    if (_wcsicmp(flag, L"/f") == 0) {
        wchar_t *content = TrimWhitespace(listBuf);
        ForFOptions parsedOptions;
        ParseForFOptions(forOpts, &parsedOptions);
        bool isCmd = false;
        bool isLiteralStr = false;

        if (parsedOptions.usebackq) {
            if (content[0] == L'`') {
                isCmd = true;
            } else if (content[0] == L'\'') {
                isLiteralStr = true;
            }
        } else {
            if (content[0] == L'\'' || content[0] == L'`') {
                isCmd = true;
            } else if (content[0] == L'"') {
                isLiteralStr = true;
            }
        }

        if (isCmd) {
            size_t clen = wcslen(content);
            if (clen >= 2) {
                wchar_t subCmd[MAX_CMD_LEN] = {0};
                size_t cmdLen = clen - 1;
                wchar_t endQuote = (content[0] == L'`') ? L'`' : L'\'';
                if (clen > 1 && content[clen - 1] == endQuote) cmdLen--;
                wcsncpy_s(subCmd, _countof(subCmd), content + 1, cmdLen);
                wchar_t tempFile[MAX_PATH_LEN] = {0};
                if (!CaptureCommandOutputToFile(subCmd, tempFile,
                                                _countof(tempFile))) {
                    return 1;
                }
                FILE *f = NULL;
                if (_wfopen_s(&f, tempFile, L"rt, ccs=UTF-8") != 0 || !f) {
                    _wfopen_s(&f, tempFile, L"rt");
                }
                if (f) {
                    lastRc = ExecuteForFStream(f, &parsedOptions,
                                               varTok, cmdTmpl);
                    fclose(f);
                }
                DeleteFileW(tempFile);
            }
        } else if (isLiteralStr) {
            size_t clen = wcslen(content);
            if (clen >= 2) {
                wchar_t strBuf[MAX_CMD_LEN] = {0};
                size_t strLen = clen - 1;
                wchar_t endQuote = (content[0] == L'\'') ? L'\'' : L'"';
                if (clen > 1 && content[clen - 1] == endQuote) strLen--;
                wcsncpy_s(strBuf, _countof(strBuf), content + 1, strLen);
                if (parsedOptions.skipLines == 0 &&
                    (!parsedOptions.eol || strBuf[0] != parsedOptions.eol)) {
                    lastRc = ExecuteForFIteration(strBuf, &parsedOptions,
                                                  varTok, cmdTmpl);
                }
            }
        } else {
            wchar_t *fileCursor = content;
            wchar_t curFile[MAX_PATH_LEN];
            while (!ShouldAbortLoop() && ReadTokenEx(&fileCursor, curFile, _countof(curFile), true)) {
                size_t cLen = wcslen(curFile);
                if (cLen >= 2 && curFile[0] == L'"' && curFile[cLen - 1] == L'"') {
                    curFile[cLen - 1] = L'\0';
                    memmove(curFile, curFile + 1, (cLen - 1) * sizeof(wchar_t));
                }
                FILE *f = NULL;
                if (_wfopen_s(&f, curFile, L"rt, ccs=UTF-8") != 0 || !f) {
                    _wfopen_s(&f, curFile, L"rt");
                }
                if (f) {
                    lastRc = ExecuteForFStream(f, &parsedOptions,
                                               varTok, cmdTmpl);
                    fclose(f);
                }
            }
        }
        return lastRc;
    }

    bool dirOnly = (_wcsicmp(flag, L"/d") == 0);
    wchar_t *listCursor = listBuf;
    wchar_t item[MAX_PATH_LEN];

    while (!ShouldAbortLoop() && ReadTokenEx(&listCursor, item, _countof(item), true)) {
        if (wcschr(item, L'*') || wcschr(item, L'?')) {
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(item, &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                    bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                    if (dirOnly && !isDir) continue;

                    wchar_t cmdBuf[MAX_CMD_LEN];
                    ReplaceLoopToken(cmdTmpl, varTok, fd.cFileName, cmdBuf, _countof(cmdBuf));
                    lastRc = ExecuteCommand(cmdBuf);
                } while (!ShouldAbortLoop() && FindNextFileW(h, &fd));
                FindClose(h);
            }
        } else {
            if (dirOnly) {
                DWORD attr = GetFileAttributesW(item);
                if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) continue;
            }
            wchar_t cmdBuf[MAX_CMD_LEN];
            ReplaceLoopToken(cmdTmpl, varTok, item, cmdBuf, _countof(cmdBuf));
            lastRc = ExecuteCommand(cmdBuf);
        }
    }
    return lastRc;
}

static int TestFilePredicate(const wchar_t *operator, const wchar_t *path, bool *valid) {
    if (wcscmp(operator, L"-n") == 0) return path[0] != L'\0';
    if (wcscmp(operator, L"-z") == 0) return path[0] == L'\0';
    DWORD attributes = GetFileAttributesW(path);
    if (wcscmp(operator, L"-e") == 0 || wcscmp(operator, L"-a") == 0) return attributes != INVALID_FILE_ATTRIBUTES;
    if (wcscmp(operator, L"-f") == 0) {
        return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
    }
    if (wcscmp(operator, L"-d") == 0) {
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    if (wcscmp(operator, L"-s") == 0) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) return 0;
        return (fad.nFileSizeHigh > 0 || fad.nFileSizeLow > 0) ? 1 : 0;
    }
    if (wcscmp(operator, L"-L") == 0 || wcscmp(operator, L"-h") == 0) {
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    }
    if (wcscmp(operator, L"-r") == 0) return _waccess(path, 4) == 0;
    if (wcscmp(operator, L"-w") == 0) return _waccess(path, 2) == 0;
    if (wcscmp(operator, L"-x") == 0) return attributes != INVALID_FILE_ATTRIBUTES;
    *valid = false;
    return 0;
}

static bool EvalTestOr(wchar_t (*toks)[MAX_CMD_LEN], size_t count, size_t *pos, bool *valid);

static bool IsBinaryTestOp(const wchar_t *op) {
    return (wcscmp(op, L"=") == 0 || wcscmp(op, L"==") == 0 || wcscmp(op, L"!=") == 0 ||
            wcscmp(op, L"<") == 0 || wcscmp(op, L">") == 0 || wcscmp(op, L"=~") == 0 ||
            wcscmp(op, L"-nt") == 0 || wcscmp(op, L"-ot") == 0 || wcscmp(op, L"-ef") == 0 ||
            wcscmp(op, L"-eq") == 0 || wcscmp(op, L"-ne") == 0 || wcscmp(op, L"-gt") == 0 ||
            wcscmp(op, L"-ge") == 0 || wcscmp(op, L"-lt") == 0 || wcscmp(op, L"-le") == 0);
}

static bool IsUnaryTestOp(const wchar_t *op) {
    return (wcscmp(op, L"-n") == 0 || wcscmp(op, L"-z") == 0 || wcscmp(op, L"-e") == 0 ||
            wcscmp(op, L"-f") == 0 || wcscmp(op, L"-d") == 0 || wcscmp(op, L"-s") == 0 ||
            wcscmp(op, L"-r") == 0 || wcscmp(op, L"-w") == 0 || wcscmp(op, L"-x") == 0 ||
            wcscmp(op, L"-L") == 0 || wcscmp(op, L"-h") == 0);
}

static bool EvalTestPrimary(wchar_t (*toks)[MAX_CMD_LEN], size_t count, size_t *pos, bool *valid) {
    if (*pos >= count) { *valid = false; return false; }

    if (wcscmp(toks[*pos], L"!") == 0) {
        (*pos)++;
        bool sub = EvalTestPrimary(toks, count, pos, valid);
        return !sub;
    }

    if (wcscmp(toks[*pos], L"(") == 0) {
        (*pos)++;
        bool sub = EvalTestOr(toks, count, pos, valid);
        if (*pos < count && wcscmp(toks[*pos], L")") == 0) {
            (*pos)++;
        } else {
            *valid = false;
        }
        return sub;
    }

    if (*pos + 2 < count && IsBinaryTestOp(toks[*pos + 1])) {
        const wchar_t *left = toks[*pos];
        const wchar_t *op = toks[*pos + 1];
        const wchar_t *right = toks[*pos + 2];
        *pos += 3;

        if (wcscmp(op, L"=") == 0 || wcscmp(op, L"==") == 0) {
            if (wcschr(right, L'*') || wcschr(right, L'?')) {
                return MatchWildcard(right, left);
            }
            return wcscmp(left, right) == 0;
        }
        if (wcscmp(op, L"!=") == 0) {
            if (wcschr(right, L'*') || wcschr(right, L'?')) {
                return !MatchWildcard(right, left);
            }
            return wcscmp(left, right) != 0;
        }
        if (wcscmp(op, L"<") == 0) return wcscmp(left, right) < 0;
        if (wcscmp(op, L">") == 0) return wcscmp(left, right) > 0;
        if (wcscmp(op, L"=~") == 0) {
            wchar_t pat[MAX_CMD_LEN] = {0};
            if (right[0] == L'^' && right[wcslen(right) - 1] == L'$') {
                size_t rl = wcslen(right);
                wcsncpy_s(pat, _countof(pat), right + 1, rl >= 2 ? rl - 2 : 0);
                return wcscmp(left, pat) == 0 || MatchWildcard(pat, left);
            } else if (right[0] == L'^') {
                swprintf_s(pat, _countof(pat), L"%s*", right + 1);
                return MatchWildcard(pat, left);
            } else if (wcslen(right) > 0 && right[wcslen(right) - 1] == L'$') {
                size_t rl = wcslen(right);
                swprintf_s(pat, _countof(pat), L"*%.*s", (int)(rl - 1), right);
                return MatchWildcard(pat, left);
            }
            if (wcsstr(left, right) != NULL || MatchWildcard(right, left)) return true;
            swprintf_s(pat, _countof(pat), L"*%s*", right);
            return MatchWildcard(pat, left);
        }
        if (wcscmp(op, L"-nt") == 0 || wcscmp(op, L"-ot") == 0) {
            WIN32_FILE_ATTRIBUTE_DATA fadL, fadR;
            bool okL = GetFileAttributesExW(left, GetFileExInfoStandard, &fadL) != 0;
            bool okR = GetFileAttributesExW(right, GetFileExInfoStandard, &fadR) != 0;
            if (!okL && !okR) return false;
            if (wcscmp(op, L"-nt") == 0) {
                if (!okL) return false;
                if (!okR) return true;
                return CompareFileTime(&fadL.ftLastWriteTime, &fadR.ftLastWriteTime) > 0;
            } else {
                if (!okR) return false;
                if (!okL) return true;
                return CompareFileTime(&fadL.ftLastWriteTime, &fadR.ftLastWriteTime) < 0;
            }
        }
        if (wcscmp(op, L"-ef") == 0) {
            HANDLE hL = CreateFileW(left, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
            HANDLE hR = CreateFileW(right, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
            bool same = false;
            if (hL != INVALID_HANDLE_VALUE && hR != INVALID_HANDLE_VALUE) {
                BY_HANDLE_FILE_INFORMATION fiL, fiR;
                if (GetFileInformationByHandle(hL, &fiL) && GetFileInformationByHandle(hR, &fiR)) {
                    same = (fiL.dwVolumeSerialNumber == fiR.dwVolumeSerialNumber &&
                            fiL.nFileIndexHigh == fiR.nFileIndexHigh &&
                            fiL.nFileIndexLow == fiR.nFileIndexLow);
                }
            }
            if (hL != INVALID_HANDLE_VALUE) CloseHandle(hL);
            if (hR != INVALID_HANDLE_VALUE) CloseHandle(hR);
            return same;
        }

        long long leftNumber = 0, rightNumber = 0;
        if (!ParseSignedInteger(left, &leftNumber) || !ParseSignedInteger(right, &rightNumber)) {
            *valid = false;
            return false;
        }
        if (wcscmp(op, L"-eq") == 0) return leftNumber == rightNumber;
        if (wcscmp(op, L"-ne") == 0) return leftNumber != rightNumber;
        if (wcscmp(op, L"-gt") == 0) return leftNumber > rightNumber;
        if (wcscmp(op, L"-ge") == 0) return leftNumber >= rightNumber;
        if (wcscmp(op, L"-lt") == 0) return leftNumber < rightNumber;
        if (wcscmp(op, L"-le") == 0) return leftNumber <= rightNumber;
        *valid = false;
        return false;
    }

    if (IsUnaryTestOp(toks[*pos])) {
        const wchar_t *op = toks[*pos];
        (*pos)++;
        if (*pos < count && wcscmp(toks[*pos], L"-a") != 0 && wcscmp(toks[*pos], L"-o") != 0 &&
            wcscmp(toks[*pos], L"&&") != 0 && wcscmp(toks[*pos], L"||") != 0 && wcscmp(toks[*pos], L")") != 0) {
            const wchar_t *arg = toks[*pos];
            (*pos)++;
            return TestFilePredicate(op, arg, valid) != 0;
        }
        /* Handle unquoted empty variable after -z / -n: e.g. [ -z $UNSET ] */
        if (wcscmp(op, L"-z") == 0) return true;
        if (wcscmp(op, L"-n") == 0) return false;
        *valid = false;
        return false;
    }

    const wchar_t *single = toks[*pos];
    (*pos)++;
    return single[0] != L'\0';
}

static bool EvalTestAnd(wchar_t (*toks)[MAX_CMD_LEN], size_t count, size_t *pos, bool *valid) {
    bool left = EvalTestPrimary(toks, count, pos, valid);
    while (*valid && *pos < count && (wcscmp(toks[*pos], L"-a") == 0 || wcscmp(toks[*pos], L"&&") == 0)) {
        (*pos)++;
        bool right = EvalTestPrimary(toks, count, pos, valid);
        left = left && right;
    }
    return left;
}

static bool EvalTestOr(wchar_t (*toks)[MAX_CMD_LEN], size_t count, size_t *pos, bool *valid) {
    bool left = EvalTestAnd(toks, count, pos, valid);
    while (*valid && *pos < count && (wcscmp(toks[*pos], L"-o") == 0 || wcscmp(toks[*pos], L"||") == 0)) {
        (*pos)++;
        bool right = EvalTestAnd(toks, count, pos, valid);
        left = left || right;
    }
    return left;
}

int Builtin_Test(wchar_t *args, bool bracketMode) {
    wchar_t (*values)[MAX_CMD_LEN] = (wchar_t (*)[MAX_CMD_LEN])calloc(64, sizeof(*values));
    if (!values) return 2;
    wchar_t *cursor = args;
    size_t valueCount = 0;
    while (cursor && *cursor) {
        while (iswspace(*cursor)) cursor++;
        if (!*cursor) break;
        if (valueCount >= 64 ||
            !ReadTokenEx(&cursor, values[valueCount], MAX_CMD_LEN, true)) {
            wprintf(L"Invalid test expression.\n");
            free(values);
            return 2;
        }
        valueCount++;
    }

    if (bracketMode) {
        if (valueCount == 0 || (wcscmp(values[valueCount - 1], L"]") != 0 && wcscmp(values[valueCount - 1], L"]]") != 0)) {
            wprintf(L"Usage: [ expression ]\n");
            free(values);
            return 2;
        }
        valueCount--;
    }

    if (valueCount == 0) {
        free(values);
        return 1;
    }

    size_t pos = 0;
    bool valid = true;
    bool result = EvalTestOr(values, valueCount, &pos, &valid);
    if (!valid || pos != valueCount) {
        wprintf(L"Invalid test expression.\n");
        free(values);
        return 2;
    }
    free(values);
    return result ? 0 : 1;
}

int Builtin_Prompt(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        SetEnvironmentVariableW(L"PROMPT", NULL);
        return 0;
    }
    SetEnvironmentVariableW(L"PROMPT", TrimWhitespace(args));
    return 0;
}

int Builtin_Path(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        DWORD len = GetEnvironmentVariableW(L"PATH", NULL, 0);
        if (len == 0) {
            wprintf(L"PATH=(none)\n");
            return 0;
        }
        wchar_t *val = (wchar_t *)malloc(len * sizeof(wchar_t));
        if (val) {
            GetEnvironmentVariableW(L"PATH", val, len);
            wprintf(L"PATH=%s\n", val);
            free(val);
        }
        return 0;
    }
    args = TrimWhitespace(args);
    if (wcscmp(args, L";") == 0) {
        SetEnvironmentVariableW(L"PATH", L"");
        return 0;
    }
    SetEnvironmentVariableW(L"PATH", args);
    return 0;
}

int Builtin_Verify(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"VERIFY is %s.\n", g_VerifyOn ? L"ON" : L"OFF");
        return 0;
    }
    args = TrimWhitespace(args);
    if (_wcsicmp(args, L"on") == 0) {
        g_VerifyOn = true;
    } else if (_wcsicmp(args, L"off") == 0) {
        g_VerifyOn = false;
    } else {
        wprintf(L"Must specify ON or OFF.\n");
        return 1;
    }
    return 0;
}

int Builtin_Break(wchar_t *args) {
    if (g_PosixLoopDepth > 0 && (!args || !*TrimWhitespace(args) || iswdigit(*TrimWhitespace(args)))) {
        int levels = 1;
        if (args && *TrimWhitespace(args)) {
            levels = _wtoi(TrimWhitespace(args));
            if (levels < 1) levels = 1;
        }
        g_PosixLoopBreak = true;
        g_PosixLoopBreakLevels = levels;
        return 0;
    }
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"BREAK is %s.\n", g_BreakOn ? L"ON" : L"OFF");
        return 0;
    }
    args = TrimWhitespace(args);
    if (_wcsicmp(args, L"on") == 0) {
        g_BreakOn = true;
    } else if (_wcsicmp(args, L"off") == 0) {
        g_BreakOn = false;
    } else {
        wprintf(L"Must specify ON or OFF.\n");
        return 1;
    }
    return 0;
}

int Builtin_Continue(wchar_t *args) {
    if (args) {
        wchar_t *trim = TrimWhitespace(args);
        if (wcscmp(trim, L"/?") == 0 || _wcsicmp(trim, L"-h") == 0 || _wcsicmp(trim, L"--help") == 0) {
            Builtin_Help(L"continue");
            return 0;
        }
    }
    if (g_PosixLoopDepth > 0) {
        int levels = 1;
        if (args && *TrimWhitespace(args) && iswdigit(*TrimWhitespace(args))) {
            levels = _wtoi(TrimWhitespace(args));
            if (levels < 1) levels = 1;
        }
        g_PosixLoopContinue = true;
        g_PosixLoopContinueLevels = levels;
        return 0;
    }
    return 0;
}

/* Returns the ';' that starts a clause whose keyword is kw (e.g. "then", "elif", "else"), or NULL. */
static wchar_t *PosixIfFindClause(wchar_t *s, const wchar_t *kw) {
    size_t kl = wcslen(kw);
    for (wchar_t *p = wcschr(s, L';'); p; p = wcschr(p + 1, L';')) {
        wchar_t *q = p + 1;
        while (iswspace(*q)) q++;
        if (_wcsnicmp(q, kw, kl) == 0 && (q[kl] == L'\0' || iswspace(q[kl]) || q[kl] == L';')) return p;
    }
    return NULL;
}

/* Returns the text after the keyword that follows clauseSemi, skipping the separating whitespace. */
static wchar_t *PosixIfAfterKeyword(wchar_t *clauseSemi, size_t kwLen) {
    wchar_t *p = clauseSemi + 1;
    while (iswspace(*p)) p++;
    return p + kwLen;
}

/* Copies [start, end) into out, trimmed of surrounding whitespace and trailing ';'. */
static void PosixIfCopyBody(const wchar_t *start, const wchar_t *end, wchar_t *out, size_t outSize) {
    size_t len = end ? (size_t)(end - start) : wcslen(start);
    size_t b = len;
    while (b > 0 && (iswspace(start[b - 1]) || start[b - 1] == L';')) b--;
    size_t a = 0;
    while (a < b && iswspace(start[a])) a++;
    wcsncpy_s(out, outSize, start + a, b - a);
}

/* Runs "<cond>; then <cmd>; [elif <cond>; then <cmd>;]* [else <cmd>;]" where any trailing "fi" was already removed. */
static int PosixOneLineIfChain(wchar_t *s) {
    wchar_t *thenSemi = PosixIfFindClause(s, L"then");
    if (!thenSemi) {
        wprintf(L"Usage: if <cond>; then <cmd>; [elif <cond>; then <cmd>;] [else <cmd>;] fi\n");
        return 1;
    }
    wchar_t condCmd[MAX_CMD_LEN];
    PosixIfCopyBody(s, thenSemi, condCmd, _countof(condCmd));
    wchar_t *thenBodyStart = PosixIfAfterKeyword(thenSemi, 4);

    wchar_t *elifSemi = PosixIfFindClause(thenBodyStart, L"elif");
    wchar_t *elseSemi = PosixIfFindClause(thenBodyStart, L"else");
    bool hasElif = elifSemi && (!elseSemi || elifSemi < elseSemi);
    wchar_t *boundary = hasElif ? elifSemi : elseSemi;

    wchar_t thenBody[MAX_CMD_LEN] = {0};
    PosixIfCopyBody(thenBodyStart, boundary, thenBody, _countof(thenBody));

    if (ExecuteCommand(condCmd) == 0) {
        return thenBody[0] ? ExecuteCommand(thenBody) : 0;
    }
    if (hasElif) {
        wchar_t nested[MAX_CMD_LEN];
        wcscpy_s(nested, _countof(nested), PosixIfAfterKeyword(elifSemi, 4));
        return PosixOneLineIfChain(nested);
    }
    if (elseSemi) {
        wchar_t elseBody[MAX_CMD_LEN] = {0};
        PosixIfCopyBody(PosixIfAfterKeyword(elseSemi, 4), NULL, elseBody, _countof(elseBody));
        return elseBody[0] ? ExecuteCommand(elseBody) : 0;
    }
    return 0;
}

int Builtin_If(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"Usage: if [/i] [not] <exist path | defined var | errorlevel n | a op b> <command> [else <cmd>]\n");
        return 1;
    }

    /* POSIX single-line if statement support: if <cond>; then <cmd>; [elif ...;] [else <cmd>;] [fi] */
    if (wcsstr(args, L"; then") != NULL || wcsstr(args, L";then") != NULL) {
        wchar_t oneLine[MAX_CMD_LEN];
        wcscpy_s(oneLine, _countof(oneLine), TrimWhitespace(args));
        size_t n = wcslen(oneLine);
        if (n >= 2 && _wcsicmp(oneLine + n - 2, L"fi") == 0 &&
            (n == 2 || iswspace(oneLine[n - 3]) || oneLine[n - 3] == L';')) {
            oneLine[n - 2] = L'\0';
            n -= 2;
            while (n > 0 && (iswspace(oneLine[n - 1]) || oneLine[n - 1] == L';')) oneLine[--n] = L'\0';
        }
        return PosixOneLineIfChain(oneLine);
    }

    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    bool caseInsensitive = false;
    bool negate = false;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"/i") == 0) {
            caseInsensitive = true;
        } else if (_wcsicmp(token, L"not") == 0) {
            negate = true;
        } else {
            break;
        }
    }

    if (!token[0]) {
        wprintf(L"Usage: if [/i] [not] <exist path | defined var | errorlevel n | a op b> <command> [else <cmd>]\n");
        return 1;
    }

    bool condMet = false;
    if (_wcsicmp(token, L"exist") == 0) {
        wchar_t target[MAX_PATH_LEN];
        if (!ReadPathToken(&cursor, target, _countof(target))) {
            wprintf(L"Usage: if [not] exist <path> <command>\n");
            return 1;
        }
        condMet = (GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES);
    } else if (_wcsicmp(token, L"defined") == 0) {
        wchar_t varName[256];
        if (!ReadTokenEx(&cursor, varName, _countof(varName), true)) {
            wprintf(L"Usage: if [not] defined <variable> <command>\n");
            return 1;
        }
        condMet = (GetEnvironmentVariableW(varName, NULL, 0) > 0);
    } else if (_wcsicmp(token, L"errorlevel") == 0) {
        wchar_t numText[64];
        long long level = 0;
        if (!ReadPathToken(&cursor, numText, _countof(numText)) ||
            !ParseSignedInteger(numText, &level)) {
            wprintf(L"Usage: if [not] errorlevel <number> <command>\n");
            return 1;
        }
        condMet = (g_LastExitCode >= level);
    } else {
        wchar_t left[MAX_PATH_LEN] = {0};
        wchar_t op[32] = {0};
        wchar_t right[MAX_PATH_LEN] = {0};

        wchar_t *eq = wcsstr(token, L"==");
        if (eq) {
            *eq = L'\0';
            wcscpy_s(left, _countof(left), token);
            wcscpy_s(op, _countof(op), L"==");
            if (*(eq + 2) != L'\0') {
                wcscpy_s(right, _countof(right), eq + 2);
            } else {
                if (!ReadTokenEx(&cursor, right, _countof(right), true)) {
                    wprintf(L"Usage: if [/i] [not] <a> == <b> <command>\n");
                    return 1;
                }
            }
        } else {
            wcscpy_s(left, _countof(left), token);
            if (!ReadTokenEx(&cursor, op, _countof(op), true)) {
                wprintf(L"Usage: if [/i] [not] <a> op <b> <command>\n");
                return 1;
            }
            if (wcsncmp(op, L"==", 2) == 0) {
                if (op[2] != L'\0') {
                    wcscpy_s(right, _countof(right), op + 2);
                    op[2] = L'\0';
                } else {
                    if (!ReadTokenEx(&cursor, right, _countof(right), true)) {
                        wprintf(L"Usage: if [/i] [not] <a> == <b> <command>\n");
                        return 1;
                    }
                }
            } else {
                if (!ReadTokenEx(&cursor, right, _countof(right), true)) {
                    wprintf(L"Usage: if [/i] [not] <a> op <b> <command>\n");
                    return 1;
                }
            }
        }

        wchar_t *sLeft = left;
        wchar_t *sRight = right;
        size_t lLen = wcslen(sLeft);
        if (lLen >= 2 && sLeft[0] == L'"' && sLeft[lLen - 1] == L'"') {
            sLeft[lLen - 1] = L'\0';
            sLeft++;
        }
        size_t rLen = wcslen(sRight);
        if (rLen >= 2 && sRight[0] == L'"' && sRight[rLen - 1] == L'"') {
            sRight[rLen - 1] = L'\0';
            sRight++;
        }

        long long nLeft = 0, nRight = 0;
        bool isNum = ParseSignedInteger(sLeft, &nLeft) && ParseSignedInteger(sRight, &nRight);

        if (_wcsicmp(op, L"==") == 0 || _wcsicmp(op, L"equ") == 0) {
            condMet = isNum ? (nLeft == nRight) : (caseInsensitive ? (_wcsicmp(sLeft, sRight) == 0) : (wcscmp(sLeft, sRight) == 0));
        } else if (_wcsicmp(op, L"neq") == 0) {
            condMet = isNum ? (nLeft != nRight) : (caseInsensitive ? (_wcsicmp(sLeft, sRight) != 0) : (wcscmp(sLeft, sRight) != 0));
        } else if (_wcsicmp(op, L"lss") == 0) {
            condMet = isNum ? (nLeft < nRight) : (caseInsensitive ? (_wcsicmp(sLeft, sRight) < 0) : (wcscmp(sLeft, sRight) < 0));
        } else if (_wcsicmp(op, L"leq") == 0) {
            condMet = isNum ? (nLeft <= nRight) : (caseInsensitive ? (_wcsicmp(sLeft, sRight) <= 0) : (wcscmp(sLeft, sRight) <= 0));
        } else if (_wcsicmp(op, L"gtr") == 0) {
            condMet = isNum ? (nLeft > nRight) : (caseInsensitive ? (_wcsicmp(sLeft, sRight) > 0) : (wcscmp(sLeft, sRight) > 0));
        } else if (_wcsicmp(op, L"geq") == 0) {
            condMet = isNum ? (nLeft >= nRight) : (caseInsensitive ? (_wcsicmp(sLeft, sRight) >= 0) : (wcscmp(sLeft, sRight) >= 0));
        } else {
            wprintf(L"Unrecognized operator '%s' in IF.\n", op);
            return 1;
        }
    }

    if (negate) condMet = !condMet;
    wchar_t *remainder = TrimWhitespace(cursor);
    if (!*remainder) return 0;

    wchar_t *thenCmd = (wchar_t *)calloc(MAX_CMD_LEN, sizeof(wchar_t));
    wchar_t *elseCmd = (wchar_t *)calloc(MAX_CMD_LEN, sizeof(wchar_t));
    if (!thenCmd || !elseCmd) {
        free(thenCmd);
        free(elseCmd);
        return 1;
    }
    bool hasElse = false;

    wchar_t *cp = remainder;
    size_t ti = 0;
    bool inQ = false;
    while (*cp) {
        if (*cp == L'"') inQ = !inQ;
        if (!inQ && _wcsnicmp(cp, L"else", 4) == 0) {
            bool preOk = (cp == remainder || iswspace(*(cp - 1)) || *(cp - 1) == L')');
            bool postOk = (iswspace(cp[4]) || cp[4] == L'(' || cp[4] == L'\0');
            if (preOk && postOk) {
                thenCmd[ti] = L'\0';
                wcscpy_s(elseCmd, MAX_CMD_LEN, TrimWhitespace(cp + 4));
                hasElse = true;
                break;
            }
        }
        if (ti < MAX_CMD_LEN - 1) thenCmd[ti++] = *cp;
        cp++;
    }
    if (!hasElse) {
        thenCmd[ti] = L'\0';
    }

    int rc = 0;
    if (condMet) {
        rc = ExecuteCommand(TrimWhitespace(thenCmd));
    } else if (hasElse && elseCmd[0]) {
        rc = ExecuteCommand(TrimWhitespace(elseCmd));
    }
    free(thenCmd);
    free(elseCmd);
    return rc;
}

static bool GetNextScriptLine(FILE *f, const wchar_t **pMemCursor, wchar_t *outLine, size_t maxLen) {
    if (f) {
        return fgetws(outLine, (int)maxLen, f) != NULL;
    }
    if (pMemCursor && *pMemCursor && **pMemCursor) {
        const wchar_t *p = *pMemCursor;
        size_t i = 0;
        while (*p && *p != L'\n' && i < maxLen - 1) {
            outLine[i++] = *p++;
        }
        if (*p == L'\n') {
            outLine[i++] = *p++;
        }
        outLine[i] = L'\0';
        *pMemCursor = p;
        return true;
    }
    return false;
}

/* Options from "sh -e/-u/-x script.sh", applied to the context ExecuteScriptCore creates for that file. */
static bool s_PendingShErrexit = false;
static bool s_PendingShXtrace = false;
static bool s_PendingShNounset = false;

static int ExecuteScriptCore(FILE *f, const wchar_t *memScript, const wchar_t *filepath, const wchar_t *scriptArgs, bool isPosix) {
    static int s_ScriptCallDepth = 0;
    if (s_ScriptCallDepth >= 64) {
        wprintf(L"[CommandCore] Maximum script call depth (64) exceeded.\n");
        if (f) fclose(f);
        return 1;
    }
    s_ScriptCallDepth++;

    wchar_t *rawLine = calloc(MAX_CMD_LEN, sizeof(wchar_t));
    if (!rawLine) {
        if (f) fclose(f);
        s_ScriptCallDepth--;
        return 1;
    }

    ScriptContext *ctx = NULL;
    ScriptContext *prevScript = g_CurrentScript;
    bool createdCtx = false;

    if (f != NULL) {
        ctx = calloc(1, sizeof(ScriptContext));
        if (!ctx) {
            free(rawLine);
            fclose(f);
            g_LastExitCode = 1;
            s_ScriptCallDepth--;
            return 1;
        }
        createdCtx = true;
        ctx->active = true;
        ctx->isPosix = isPosix;
        ctx->currentLineNumber = 0;
        ctx->fileHandle = f;
        ctx->errexit = s_PendingShErrexit;
        ctx->xtrace = s_PendingShXtrace;
        ctx->nounset = s_PendingShNounset;
        s_PendingShErrexit = s_PendingShXtrace = s_PendingShNounset = false;
        GetFullPathNameW(filepath, _countof(ctx->scriptPath), ctx->scriptPath, NULL);
        SetScriptArg(ctx, 0, filepath);
        if (scriptArgs && *scriptArgs) {
            wcscpy_s(ctx->allArgs, MAX_CMD_LEN, scriptArgs);
            wchar_t *cursor = ctx->allArgs;
            wchar_t token[MAX_CMD_LEN];
            while (ReadTokenEx(&cursor, token, MAX_CMD_LEN, ctx->isPosix)) {
                if (ctx->argCount + 1 < MAX_SCRIPT_ARGS) {
                    ctx->argCount++;
                    SetScriptArg(ctx, ctx->argCount, token);
                }
            }
            wcscpy_s(ctx->allArgs, MAX_CMD_LEN, scriptArgs);
        }
        ctx->localBase = g_SetlocalStack;
        g_CurrentScript = ctx;
    } else {
        if (g_CurrentScript) {
            ctx = g_CurrentScript;
        } else {
            ctx = calloc(1, sizeof(ScriptContext));
            if (!ctx) {
                free(rawLine);
                s_ScriptCallDepth--;
                return 1;
            }
            createdCtx = true;
            ctx->active = true;
            ctx->isPosix = isPosix;
            g_CurrentScript = ctx;
        }
    }

    const wchar_t *memCursor = memScript;
    int lastExitCode = 0;
    bool isFirstLine = true;
    #define MAX_POSIX_IF_DEPTH 32
    typedef struct {
        bool active;
        bool branchTaken;
        bool conditionMet;
        bool waitingThen;
    } PosixIfBranch;
    PosixIfBranch ifStack[MAX_POSIX_IF_DEPTH] = {{0}};
    int ifDepth = 0;

    while (GetNextScriptLine(f, &memCursor, rawLine, MAX_CMD_LEN)) {
        if (ctx) ctx->currentLineNumber++;
        if (g_Interrupted) {
            if (ctx && ctx->trapIntCmd[0] != L'\0') {
                wchar_t trapRun[MAX_CMD_LEN];
                wcscpy_s(trapRun, _countof(trapRun), ctx->trapIntCmd);
                ctx->trapIntCmd[0] = L'\0';
                ExecuteCommand(trapRun);
            }
            wprintf(L"[CommandCore] Script execution halted by user.\n");
            break;
        }
        if (g_PosixLoopBreak || g_PosixLoopContinue || g_FunctionReturnRequested) {
            break;
        }

        /* Caret line continuation in Windows batch scripts */
        if (!isPosix) {
            for (;;) {
                size_t rlen = wcslen(rawLine);
                while (rlen > 0 && (rawLine[rlen - 1] == L'\r' || rawLine[rlen - 1] == L'\n')) {
                    rawLine[--rlen] = L'\0';
                }
                size_t carets = 0;
                while (carets < rlen && rawLine[rlen - 1 - carets] == L'^') {
                    carets++;
                }
                if (carets % 2 == 1) {
                    rawLine[rlen - 1] = L'\0';
                    wchar_t nextRaw[MAX_CMD_LEN] = {0};
                    if (GetNextScriptLine(f, &memCursor, nextRaw, MAX_CMD_LEN)) {
                        if (ctx) ctx->currentLineNumber++;
                        size_t curLen = wcslen(rawLine);
                        size_t nextLen = wcslen(nextRaw);
                        if (curLen + nextLen < MAX_CMD_LEN - 1) {
                            wcscat_s(rawLine, MAX_CMD_LEN, nextRaw);
                            continue;
                        }
                    }
                }
                break;
            }
        } else {
            /* Backslash line continuation in POSIX scripts */
            for (;;) {
                size_t rlen = wcslen(rawLine);
                while (rlen > 0 && (rawLine[rlen - 1] == L'\r' || rawLine[rlen - 1] == L'\n')) {
                    rawLine[--rlen] = L'\0';
                }
                if (rlen > 0 && rawLine[rlen - 1] == L'\\') {
                    size_t bs = 0;
                    while (bs < rlen && rawLine[rlen - 1 - bs] == L'\\') {
                        bs++;
                    }
                    if (bs % 2 == 1) {
                        rawLine[rlen - 1] = L'\0';
                        wchar_t nextRaw[MAX_CMD_LEN] = {0};
                        if (GetNextScriptLine(f, &memCursor, nextRaw, MAX_CMD_LEN)) {
                            if (ctx) ctx->currentLineNumber++;
                            wchar_t *pNext = nextRaw;
                            bool hadLeadingSpace = false;
                            while (*pNext == L' ' || *pNext == L'\t') {
                                hadLeadingSpace = true;
                                pNext++;
                            }
                            size_t curLen = wcslen(rawLine);
                            if (hadLeadingSpace && curLen > 0 && rawLine[curLen - 1] != L' ' && rawLine[curLen - 1] != L'\t') {
                                if (curLen < MAX_CMD_LEN - 2) {
                                    rawLine[curLen++] = L' ';
                                    rawLine[curLen] = L'\0';
                                }
                            }
                            size_t nextLen = wcslen(pNext);
                            if (curLen + nextLen < MAX_CMD_LEN - 1) {
                                wcscat_s(rawLine, MAX_CMD_LEN, pNext);
                                continue;
                            }
                        }
                    }
                }
                break;
            }
        }

        wchar_t *line = TrimWhitespace(rawLine);
        if (isFirstLine) {
            isFirstLine = false;
            if ((unsigned int)line[0] == 0xEF && (unsigned int)line[1] == 0xBB && (unsigned int)line[2] == 0xBF) {
                line += 3;
                line = TrimWhitespace(line);
            } else if ((unsigned int)line[0] == 0xFEFF || (unsigned int)line[0] == 0xEFBB) {
                line++;
                line = TrimWhitespace(line);
            }
        }
        if (*line == L'\0') continue;

        if (isPosix) {
            if (wcsncmp(line, L"#!", 2) == 0) continue;
            if (*line == L'#') continue;

            /* 1. if statement */
            if (wcsncmp(line, L"if ", 3) == 0 || wcsncmp(line, L"if\t", 3) == 0) {
                bool isSingleLineIf = false;
                if ((wcsstr(line, L"; then") != NULL || wcsstr(line, L";then") != NULL) &&
                    (wcsstr(line, L"; fi") != NULL || wcsstr(line, L";fi") != NULL ||
                     wcsstr(line, L" fi") != NULL ||
                     (wcslen(line) >= 2 && wcscmp(line + wcslen(line) - 2, L"fi") == 0))) {
                    isSingleLineIf = true;
                }

                if (isSingleLineIf) {
                    bool parentActive = (ifDepth == 0 || ifStack[ifDepth - 1].active);
                    if (parentActive) {
                        lastExitCode = ExecuteCommand(line);
                        if (g_PosixLoopBreak || g_PosixLoopContinue || g_FunctionReturnRequested || g_Interrupted) {
                            break;
                        }
                    }
                    continue;
                }

                if (ifDepth < MAX_POSIX_IF_DEPTH) {
                    int d = ifDepth++;
                    ifStack[d].branchTaken = false;
                    ifStack[d].conditionMet = false;
                    ifStack[d].waitingThen = false;
                    bool parentActive = (d == 0 || ifStack[d - 1].active);

                    if (parentActive) {
                        wchar_t condCmd[MAX_CMD_LEN] = {0};
                        wcscpy_s(condCmd, _countof(condCmd), line + 3);
                        wchar_t *thenPos = wcsstr(condCmd, L"; then");
                        if (!thenPos) thenPos = wcsstr(condCmd, L";then");
                        if (thenPos) {
                            *thenPos = L'\0';
                            wchar_t expCond[MAX_CMD_LEN] = {0};
                            ExpandDualVariables(TrimWhitespace(condCmd), expCond, _countof(expCond));
                            int tRc = ExecuteCommand(expCond);
                            if (tRc == 0) {
                                ifStack[d].branchTaken = true;
                                ifStack[d].active = true;
                            } else {
                                ifStack[d].active = false;
                            }
                            wchar_t *postThen = thenPos + (thenPos[1] == L' ' ? 6 : 5);
                            postThen = TrimWhitespace(postThen);
                            if (*postThen) {
                                if (ifStack[d].active) {
                                    lastExitCode = ExecuteCommand(postThen);
                                }
                            }
                        } else {
                            wchar_t expCond[MAX_CMD_LEN] = {0};
                            ExpandDualVariables(TrimWhitespace(condCmd), expCond, _countof(expCond));
                            int tRc = ExecuteCommand(expCond);
                            ifStack[d].conditionMet = (tRc == 0);
                            ifStack[d].waitingThen = true;
                            ifStack[d].active = false;
                        }
                    } else {
                        ifStack[d].active = false;
                        ifStack[d].branchTaken = true;
                    }
                }
                continue;
            }

            /* 2. then on its own line */
            if (ifDepth > 0 && ifStack[ifDepth - 1].waitingThen) {
                int d = ifDepth - 1;
                if (wcscmp(line, L"then") == 0 || wcsncmp(line, L"then ", 5) == 0 || wcsncmp(line, L"then\t", 5) == 0) {
                    ifStack[d].waitingThen = false;
                    bool parentActive = (d == 0 || ifStack[d - 1].active);
                    if (parentActive && ifStack[d].conditionMet) {
                        ifStack[d].branchTaken = true;
                        ifStack[d].active = true;
                    } else {
                        ifStack[d].active = false;
                    }
                    wchar_t *postThen = (line[4] != L'\0') ? TrimWhitespace(line + 5) : L"";
                    if (*postThen && ifStack[d].active) {
                        lastExitCode = ExecuteCommand(postThen);
                    }
                    continue;
                }
            }

            /* 3. elif statement */
            if (wcsncmp(line, L"elif ", 5) == 0 || wcsncmp(line, L"elif\t", 5) == 0) {
                if (ifDepth > 0) {
                    int d = ifDepth - 1;
                    bool parentActive = (d == 0 || ifStack[d - 1].active);
                    if (parentActive && !ifStack[d].branchTaken) {
                        wchar_t condCmd[MAX_CMD_LEN] = {0};
                        wcscpy_s(condCmd, _countof(condCmd), line + 5);
                        wchar_t *thenPos = wcsstr(condCmd, L"; then");
                        if (!thenPos) thenPos = wcsstr(condCmd, L";then");
                        if (thenPos) {
                            *thenPos = L'\0';
                            wchar_t expCond[MAX_CMD_LEN] = {0};
                            ExpandDualVariables(TrimWhitespace(condCmd), expCond, _countof(expCond));
                            int tRc = ExecuteCommand(expCond);
                            if (tRc == 0) {
                                ifStack[d].branchTaken = true;
                                ifStack[d].active = true;
                            } else {
                                ifStack[d].active = false;
                            }
                            wchar_t *postThen = thenPos + (thenPos[1] == L' ' ? 6 : 5);
                            postThen = TrimWhitespace(postThen);
                            if (*postThen && ifStack[d].active) {
                                lastExitCode = ExecuteCommand(postThen);
                            }
                        } else {
                            wchar_t expCond[MAX_CMD_LEN] = {0};
                            ExpandDualVariables(TrimWhitespace(condCmd), expCond, _countof(expCond));
                            int tRc = ExecuteCommand(expCond);
                            ifStack[d].conditionMet = (tRc == 0);
                            ifStack[d].waitingThen = true;
                            ifStack[d].active = false;
                        }
                    } else {
                        ifStack[d].active = false;
                    }
                }
                continue;
            }

            /* 4. else statement */
            if (wcscmp(line, L"else") == 0 || wcsncmp(line, L"else ", 5) == 0 || wcsncmp(line, L"else\t", 5) == 0) {
                if (ifDepth > 0) {
                    int d = ifDepth - 1;
                    bool parentActive = (d == 0 || ifStack[d - 1].active);
                    if (parentActive && !ifStack[d].branchTaken) {
                        ifStack[d].branchTaken = true;
                        ifStack[d].active = true;
                    } else {
                        ifStack[d].active = false;
                    }
                    wchar_t *postElse = (line[4] != L'\0') ? TrimWhitespace(line + 5) : L"";
                    if (*postElse && ifStack[d].active) {
                        lastExitCode = ExecuteCommand(postElse);
                    }
                }
                continue;
            }

            /* 5. fi statement */
            if (wcscmp(line, L"fi") == 0) {
                if (ifDepth > 0) {
                    ifDepth--;
                }
                continue;
            }

            /* Skip non-active branch lines */
            if (ifDepth > 0 && !ifStack[ifDepth - 1].active) {
                continue;
            }

            /* Shell function declaration: fn() { ... } */
            wchar_t fnName[128] = {0};
            const wchar_t *afterBrace = NULL;
            if (CheckFunctionDeclaration(line, fnName, _countof(fnName), &afterBrace)) {
                int bDepth = 1;
                const wchar_t *pClose = NULL;
                for (const wchar_t *sc = afterBrace; *sc; sc++) {
                    if (*sc == L'"') {
                        sc++;
                        while (*sc && *sc != L'"') sc++;
                        if (!*sc) break;
                    } else if (*sc == L'\'') {
                        sc++;
                        while (*sc && *sc != L'\'') sc++;
                        if (!*sc) break;
                    } else if (*sc == L'{') {
                        bDepth++;
                    } else if (*sc == L'}') {
                        bDepth--;
                        if (bDepth == 0) {
                            pClose = sc;
                            break;
                        }
                    }
                }
                if (pClose) {
                    size_t bLen = (size_t)(pClose - afterBrace);
                    wchar_t bodyBuf[MAX_CMD_LEN];
                    if (bLen < _countof(bodyBuf)) {
                        wcsncpy_s(bodyBuf, _countof(bodyBuf), afterBrace, bLen);
                        DefineShellFunction(fnName, TrimWhitespace(bodyBuf));
                        const wchar_t *postBrace = pClose + 1;
                        while (*postBrace == L' ' || *postBrace == L'\t' || *postBrace == L';') postBrace++;
                        if (*postBrace) {
                            wchar_t runAfter[MAX_CMD_LEN] = {0};
                            wcscpy_s(runAfter, _countof(runAfter), postBrace);
                            lastExitCode = ExecuteCommand(runAfter);
                        }
                        continue;
                    } else {
                        fwprintf(stderr, L"sh: function body too long\n");
                        lastExitCode = 1;
                        continue;
                    }
                } else {
                    CmdcStringBuilder bodySb;
                    CmdcSbInit(&bodySb, 1024);
                    CmdcSbAppend(&bodySb, afterBrace);
                    CmdcSbAppend(&bodySb, L"\n");
                    wchar_t extraLine[MAX_CMD_LEN];
                    while (bDepth > 0 && GetNextScriptLine(f, &memCursor, extraLine, MAX_CMD_LEN)) {
                        if (ctx) ctx->currentLineNumber++;
                        wchar_t *el = extraLine;
                        for (wchar_t *sc = el; *sc; sc++) {
                            if (*sc == L'"') {
                                sc++;
                                while (*sc && *sc != L'"') sc++;
                                if (!*sc) break;
                            } else if (*sc == L'\'') {
                                sc++;
                                while (*sc && *sc != L'\'') sc++;
                                if (!*sc) break;
                            } else if (*sc == L'{') {
                                bDepth++;
                            } else if (*sc == L'}') {
                                bDepth--;
                                if (bDepth == 0) {
                                    *sc = L'\0';
                                    break;
                                }
                            }
                        }
                        CmdcSbAppend(&bodySb, el);
                        if (bDepth > 0) {
                            CmdcSbAppend(&bodySb, L"\n");
                        }
                    }
                    DefineShellFunction(fnName, TrimWhitespace(bodySb.data ? bodySb.data : L""));
                    CmdcSbFree(&bodySb);
                    continue;
                }
            }

            /* while / until loops */
            bool isWhile = (wcsncmp(line, L"while ", 6) == 0 || wcsncmp(line, L"while\t", 6) == 0);
            bool isUntil = (!isWhile && (wcsncmp(line, L"until ", 6) == 0 || wcsncmp(line, L"until\t", 6) == 0));
            if (isWhile || isUntil) {
                const wchar_t *condStart = line + 6;
                while (*condStart == L' ' || *condStart == L'\t') condStart++;

                wchar_t condStr[MAX_CMD_LEN] = {0};
                const wchar_t *afterDo = NULL;

                const wchar_t *doPos = wcsstr(condStart, L"; do");
                if (!doPos) doPos = wcsstr(condStart, L";do");
                if (doPos) {
                    size_t cLen = (size_t)(doPos - condStart);
                    if (cLen >= _countof(condStr)) cLen = _countof(condStr) - 1;
                    wcsncpy_s(condStr, _countof(condStr), condStart, cLen);
                    afterDo = doPos + (*doPos == L';' ? (doPos[1] == L' ' ? 5 : 4) : 4);
                } else {
                    doPos = wcsstr(condStart, L" do ");
                    if (doPos) {
                        size_t cLen = (size_t)(doPos - condStart);
                        if (cLen >= _countof(condStr)) cLen = _countof(condStr) - 1;
                        wcsncpy_s(condStr, _countof(condStr), condStart, cLen);
                        afterDo = doPos + 4;
                    }
                }

                if (afterDo) {
                    while (*afterDo == L' ' || *afterDo == L'\t') afterDo++;
                    const wchar_t *donePos = wcsstr(afterDo, L"; done");
                    if (!donePos) donePos = wcsstr(afterDo, L";done");
                    if (!donePos) {
                        size_t adLen = wcslen(afterDo);
                        if (adLen >= 4 && wcscmp(afterDo + adLen - 4, L"done") == 0 &&
                            (adLen == 4 || iswspace(afterDo[adLen - 5]) || afterDo[adLen - 5] == L';')) {
                            donePos = afterDo + adLen - 4;
                        }
                    }

                    if (donePos) {
                        wchar_t bodyStr[MAX_CMD_LEN] = {0};
                        size_t bLen = (size_t)(donePos - afterDo);
                        if (bLen >= _countof(bodyStr)) bLen = _countof(bodyStr) - 1;
                        wcsncpy_s(bodyStr, _countof(bodyStr), afterDo, bLen);
                        lastExitCode = ExecutePosixWhileUntil(condStr, TrimWhitespace(bodyStr), isUntil);
                        const wchar_t *dWord = wcsstr(donePos, L"done");
                        const wchar_t *postDone = dWord ? dWord + 4 : donePos + 4;
                        while (*postDone == L' ' || *postDone == L'\t' || *postDone == L';') postDone++;
                        if (*postDone) {
                            wchar_t runAfter[MAX_CMD_LEN] = {0};
                            wcscpy_s(runAfter, _countof(runAfter), postDone);
                            lastExitCode = ExecuteCommand(runAfter);
                        }
                        continue;
                    }
                }

                if (!doPos) {
                    wcscpy_s(condStr, _countof(condStr), condStart);
                }

                CmdcStringBuilder bodySb;
                CmdcSbInit(&bodySb, 1024);
                if (afterDo && *afterDo) {
                    CmdcSbAppend(&bodySb, afterDo);
                    CmdcSbAppend(&bodySb, L"\n");
                }

                int loopNesting = 0;
                bool waitingDo = (!doPos);
                wchar_t extraLine[MAX_CMD_LEN];

                while (GetNextScriptLine(f, &memCursor, extraLine, MAX_CMD_LEN)) {
                    if (ctx) ctx->currentLineNumber++;
                    wchar_t *el = TrimWhitespace(extraLine);
                    if (waitingDo) {
                        if (wcscmp(el, L"do") == 0 || wcsncmp(el, L"do ", 3) == 0 || wcsncmp(el, L"do\t", 3) == 0) {
                            waitingDo = false;
                            wchar_t *postDo = (el[2] != L'\0') ? TrimWhitespace(el + 3) : L"";
                            if (*postDo) {
                                CmdcSbAppend(&bodySb, postDo);
                                CmdcSbAppend(&bodySb, L"\n");
                            }
                        }
                        continue;
                    }

                    if (wcsncmp(el, L"while ", 6) == 0 || wcsncmp(el, L"until ", 6) == 0 || wcsncmp(el, L"for ", 4) == 0) {
                        if (wcsstr(el, L"; done") == NULL && wcsstr(el, L";done") == NULL) {
                            loopNesting++;
                        }
                    }

                    if (wcscmp(el, L"done") == 0 || wcsncmp(el, L"done ", 5) == 0 || wcsncmp(el, L"done;", 5) == 0) {
                        if (loopNesting > 0) {
                            loopNesting--;
                        } else {
                            break;
                        }
                    }

                    CmdcSbAppend(&bodySb, el);
                    CmdcSbAppend(&bodySb, L"\n");
                }

                lastExitCode = ExecutePosixWhileUntil(condStr, TrimWhitespace(bodySb.data ? bodySb.data : L""), isUntil);
                CmdcSbFree(&bodySb);
                continue;
            }

            /* POSIX for loop: for var [in words]; do ... done OR for (( init; cond; step )); do ... done */
            if (wcsncmp(line, L"for ", 4) == 0 || wcsncmp(line, L"for\t", 4) == 0) {
                const wchar_t *pAfterFor = line + 4;
                while (*pAfterFor == L' ' || *pAfterFor == L'\t') pAfterFor++;

                if (pAfterFor[0] == L'(' && pAfterFor[1] == L'(') {
                    const wchar_t *closeArith = wcsstr(pAfterFor + 2, L"))");
                    if (closeArith) {
                        wchar_t header[MAX_CMD_LEN] = {0};
                        size_t hLen = (size_t)(closeArith - (pAfterFor + 2));
                        if (hLen >= _countof(header)) hLen = _countof(header) - 1;
                        wcsncpy_s(header, _countof(header), pAfterFor + 2, hLen);

                        wchar_t initE[256] = {0}, condE[256] = {0}, stepE[256] = {0};
                        wchar_t *s1 = wcschr(header, L';');
                        if (s1) {
                            *s1 = L'\0';
                            wcscpy_s(initE, _countof(initE), header);
                            wchar_t *s2 = wcschr(s1 + 1, L';');
                            if (s2) {
                                *s2 = L'\0';
                                wcscpy_s(condE, _countof(condE), s1 + 1);
                                wcscpy_s(stepE, _countof(stepE), s2 + 1);
                            }
                        }

                        const wchar_t *afterClose = closeArith + 2;
                        const wchar_t *doPos = wcsstr(afterClose, L"; do");
                        if (!doPos) doPos = wcsstr(afterClose, L";do");
                        if (!doPos) doPos = wcsstr(afterClose, L" do ");
                        const wchar_t *afterDo = doPos ? (doPos + (*doPos == L';' ? (doPos[1] == L' ' ? 5 : 4) : 4)) : NULL;

                        if (afterDo) {
                            while (*afterDo == L' ' || *afterDo == L'\t') afterDo++;
                            const wchar_t *donePos = wcsstr(afterDo, L"; done");
                            if (!donePos) donePos = wcsstr(afterDo, L";done");
                            if (!donePos) {
                                size_t adLen = wcslen(afterDo);
                                if (adLen >= 4 && wcscmp(afterDo + adLen - 4, L"done") == 0 &&
                                    (adLen == 4 || iswspace(afterDo[adLen - 5]) || afterDo[adLen - 5] == L';')) {
                                    donePos = afterDo + adLen - 4;
                                }
                            }
                            if (donePos) {
                                wchar_t bodyStr[MAX_CMD_LEN] = {0};
                                size_t bLen = (size_t)(donePos - afterDo);
                                if (bLen >= _countof(bodyStr)) bLen = _countof(bodyStr) - 1;
                                wcsncpy_s(bodyStr, _countof(bodyStr), afterDo, bLen);
                                lastExitCode = ExecutePosixForArith(initE, condE, stepE, TrimWhitespace(bodyStr));
                                continue;
                            }
                        }

                        CmdcStringBuilder bodySb;
                        CmdcSbInit(&bodySb, 1024);
                        if (afterDo && *afterDo) {
                            CmdcSbAppend(&bodySb, afterDo);
                            CmdcSbAppend(&bodySb, L"\n");
                        }
                        int loopNesting = 0;
                        bool waitingDo = (!doPos);
                        wchar_t extraLine[MAX_CMD_LEN];

                        while (GetNextScriptLine(f, &memCursor, extraLine, MAX_CMD_LEN)) {
                            if (ctx) ctx->currentLineNumber++;
                            wchar_t *el = TrimWhitespace(extraLine);
                            if (waitingDo) {
                                if (wcscmp(el, L"do") == 0 || wcsncmp(el, L"do ", 3) == 0 || wcsncmp(el, L"do\t", 3) == 0) {
                                    waitingDo = false;
                                    wchar_t *postDo = (el[2] != L'\0') ? TrimWhitespace(el + 3) : L"";
                                    if (*postDo) {
                                        CmdcSbAppend(&bodySb, postDo);
                                        CmdcSbAppend(&bodySb, L"\n");
                                    }
                                }
                                continue;
                            }
                            if (wcsncmp(el, L"while ", 6) == 0 || wcsncmp(el, L"until ", 6) == 0 || wcsncmp(el, L"for ", 4) == 0) {
                                if (wcsstr(el, L"; done") == NULL && wcsstr(el, L";done") == NULL) {
                                    loopNesting++;
                                }
                            }
                            if (wcscmp(el, L"done") == 0 || wcsncmp(el, L"done ", 5) == 0 || wcsncmp(el, L"done;", 5) == 0) {
                                if (loopNesting > 0) loopNesting--;
                                else break;
                            }
                            CmdcSbAppend(&bodySb, el);
                            CmdcSbAppend(&bodySb, L"\n");
                        }
                        lastExitCode = ExecutePosixForArith(initE, condE, stepE, TrimWhitespace(bodySb.data ? bodySb.data : L""));
                        CmdcSbFree(&bodySb);
                        continue;
                    }
                }

                if (*pAfterFor != L'%' && *pAfterFor != L'/' && *pAfterFor != L'-') {
                    wchar_t varName[64] = {0};
                    size_t vi = 0;
                    while (*pAfterFor && (iswalnum(*pAfterFor) || *pAfterFor == L'_')) {
                        if (vi < _countof(varName) - 1) varName[vi++] = *pAfterFor;
                        pAfterFor++;
                    }
                    varName[vi] = L'\0';

                    if (vi > 0) {
                        while (*pAfterFor == L' ' || *pAfterFor == L'\t') pAfterFor++;

                        wchar_t wordsStr[MAX_CMD_LEN] = {0};
                        bool hasIn = false;
                        if (wcsncmp(pAfterFor, L"in ", 3) == 0 || wcsncmp(pAfterFor, L"in\t", 3) == 0 || wcscmp(pAfterFor, L"in") == 0) {
                            hasIn = true;
                            pAfterFor += 2;
                            while (*pAfterFor == L' ' || *pAfterFor == L'\t') pAfterFor++;
                        }

                        const wchar_t *afterDo = NULL;
                        const wchar_t *doPos = wcsstr(pAfterFor, L"; do");
                        if (!doPos) doPos = wcsstr(pAfterFor, L";do");
                        if (doPos) {
                            size_t wLen = (size_t)(doPos - pAfterFor);
                            if (wLen >= _countof(wordsStr)) wLen = _countof(wordsStr) - 1;
                            wcsncpy_s(wordsStr, _countof(wordsStr), pAfterFor, wLen);
                            afterDo = doPos + (*doPos == L';' ? (doPos[1] == L' ' ? 5 : 4) : 4);
                        } else {
                            doPos = wcsstr(pAfterFor, L" do ");
                            if (doPos) {
                                size_t wLen = (size_t)(doPos - pAfterFor);
                                if (wLen >= _countof(wordsStr)) wLen = _countof(wordsStr) - 1;
                                wcsncpy_s(wordsStr, _countof(wordsStr), pAfterFor, wLen);
                                afterDo = doPos + 4;
                            }
                        }

                        if (afterDo) {
                            while (*afterDo == L' ' || *afterDo == L'\t') afterDo++;
                            const wchar_t *donePos = wcsstr(afterDo, L"; done");
                            if (!donePos) donePos = wcsstr(afterDo, L";done");
                            if (!donePos) {
                                size_t adLen = wcslen(afterDo);
                                if (adLen >= 4 && wcscmp(afterDo + adLen - 4, L"done") == 0 &&
                                    (adLen == 4 || iswspace(afterDo[adLen - 5]) || afterDo[adLen - 5] == L';')) {
                                    donePos = afterDo + adLen - 4;
                                }
                            }

                            if (donePos) {
                                wchar_t bodyStr[MAX_CMD_LEN] = {0};
                                size_t bLen = (size_t)(donePos - afterDo);
                                if (bLen >= _countof(bodyStr)) bLen = _countof(bodyStr) - 1;
                                wcsncpy_s(bodyStr, _countof(bodyStr), afterDo, bLen);
                                lastExitCode = ExecutePosixFor(varName, TrimWhitespace(wordsStr), TrimWhitespace(bodyStr));
                                const wchar_t *dWord = wcsstr(donePos, L"done");
                        const wchar_t *postDone = dWord ? dWord + 4 : donePos + 4;
                                while (*postDone == L' ' || *postDone == L'\t' || *postDone == L';') postDone++;
                                if (*postDone) {
                                    wchar_t runAfter[MAX_CMD_LEN] = {0};
                                    wcscpy_s(runAfter, _countof(runAfter), postDone);
                                    lastExitCode = ExecuteCommand(runAfter);
                                }
                                continue;
                            }
                        }

                        if (!doPos && hasIn) {
                            wcscpy_s(wordsStr, _countof(wordsStr), pAfterFor);
                        }

                        CmdcStringBuilder bodySb;
                        CmdcSbInit(&bodySb, 1024);
                        if (afterDo && *afterDo) {
                            CmdcSbAppend(&bodySb, afterDo);
                            CmdcSbAppend(&bodySb, L"\n");
                        }

                        int loopNesting = 0;
                        bool waitingDo = (!doPos);
                        wchar_t extraLine[MAX_CMD_LEN];

                        while (GetNextScriptLine(f, &memCursor, extraLine, MAX_CMD_LEN)) {
                            if (ctx) ctx->currentLineNumber++;
                            wchar_t *el = TrimWhitespace(extraLine);
                            if (waitingDo) {
                                if (wcscmp(el, L"do") == 0 || wcsncmp(el, L"do ", 3) == 0 || wcsncmp(el, L"do\t", 3) == 0) {
                                    waitingDo = false;
                                    wchar_t *postDo = (el[2] != L'\0') ? TrimWhitespace(el + 3) : L"";
                                    if (*postDo) {
                                        CmdcSbAppend(&bodySb, postDo);
                                        CmdcSbAppend(&bodySb, L"\n");
                                    }
                                }
                                continue;
                            }

                            if (wcsncmp(el, L"while ", 6) == 0 || wcsncmp(el, L"until ", 6) == 0 || wcsncmp(el, L"for ", 4) == 0) {
                                if (wcsstr(el, L"; done") == NULL && wcsstr(el, L";done") == NULL) {
                                    loopNesting++;
                                }
                            }

                            if (wcscmp(el, L"done") == 0 || wcsncmp(el, L"done ", 5) == 0 || wcsncmp(el, L"done;", 5) == 0) {
                                if (loopNesting > 0) {
                                    loopNesting--;
                                } else {
                                    break;
                                }
                            }

                            CmdcSbAppend(&bodySb, el);
                            CmdcSbAppend(&bodySb, L"\n");
                        }

                        lastExitCode = ExecutePosixFor(varName, TrimWhitespace(wordsStr), TrimWhitespace(bodySb.data ? bodySb.data : L""));
                        CmdcSbFree(&bodySb);
                        continue;
                    }
                }
            }

            /* POSIX case statement: case <word> in ... esac */
            if (wcsncmp(line, L"case ", 5) == 0 || wcsncmp(line, L"case\t", 5) == 0) {
                const wchar_t *pAfterCase = TrimWhitespace((wchar_t *)(line + 5));
                const wchar_t *inPos = wcsstr(pAfterCase, L" in ");
                if (!inPos) inPos = wcsstr(pAfterCase, L"\tin ");
                if (!inPos) inPos = wcsstr(pAfterCase, L" in\t");
                if (!inPos) inPos = wcsstr(pAfterCase, L" in;");
                if (!inPos) {
                    size_t pcl = wcslen(pAfterCase);
                    if (pcl >= 3 && wcscmp(pAfterCase + pcl - 3, L" in") == 0) {
                        inPos = pAfterCase + pcl - 3;
                    }
                }

                wchar_t wordStr[MAX_CMD_LEN] = {0};
                const wchar_t *afterIn = NULL;
                if (inPos) {
                    size_t wLen = (size_t)(inPos - pAfterCase);
                    if (wLen >= _countof(wordStr)) wLen = _countof(wordStr) - 1;
                    wcsncpy_s(wordStr, _countof(wordStr), pAfterCase, wLen);
                    afterIn = inPos + 3;
                    if (*afterIn == L';' || iswspace(*afterIn)) afterIn++;
                    while (*afterIn == L' ' || *afterIn == L'\t') afterIn++;
                } else {
                    wcscpy_s(wordStr, _countof(wordStr), pAfterCase);
                }

                if (afterIn && *afterIn) {
                    size_t aiLen = wcslen(afterIn);
                    const wchar_t *esacPos = NULL;
                    if (aiLen >= 4 && wcscmp(afterIn + aiLen - 4, L"esac") == 0 &&
                        (aiLen == 4 || iswspace(afterIn[aiLen - 5]) || afterIn[aiLen - 5] == L';')) {
                        esacPos = afterIn + aiLen - 4;
                    }
                    if (esacPos) {
                        wchar_t clausesStr[MAX_CMD_LEN] = {0};
                        size_t cLen = (size_t)(esacPos - afterIn);
                        if (cLen >= _countof(clausesStr)) cLen = _countof(clausesStr) - 1;
                        wcsncpy_s(clausesStr, _countof(clausesStr), afterIn, cLen);
                        lastExitCode = ExecutePosixCase(TrimWhitespace(wordStr), clausesStr);
                        continue;
                    }
                }

                CmdcStringBuilder caseSb;
                CmdcSbInit(&caseSb, 1024);
                if (afterIn && *afterIn) {
                    CmdcSbAppend(&caseSb, afterIn);
                    CmdcSbAppend(&caseSb, L"\n");
                }
                int caseNesting = 0;
                bool waitingIn = (inPos == NULL);
                wchar_t extraLine[MAX_CMD_LEN];

                while (GetNextScriptLine(f, &memCursor, extraLine, MAX_CMD_LEN)) {
                    if (ctx) ctx->currentLineNumber++;
                    wchar_t *el = TrimWhitespace(extraLine);
                    if (!*el || el[0] == L'#') continue;

                    if (waitingIn) {
                        if (wcscmp(el, L"in") == 0 || wcsncmp(el, L"in ", 3) == 0 || wcsncmp(el, L"in\t", 3) == 0) {
                            waitingIn = false;
                            wchar_t *postIn = (el[2] != L'\0') ? TrimWhitespace(el + 3) : L"";
                            if (*postIn) {
                                CmdcSbAppend(&caseSb, postIn);
                                CmdcSbAppend(&caseSb, L"\n");
                            }
                        }
                        continue;
                    }

                    if (wcsncmp(el, L"case ", 5) == 0 || wcsncmp(el, L"case\t", 5) == 0) {
                        caseNesting++;
                    }
                    if (wcscmp(el, L"esac") == 0 || wcsncmp(el, L"esac ", 5) == 0 || wcsncmp(el, L"esac;", 5) == 0) {
                        if (caseNesting > 0) {
                            caseNesting--;
                        } else {
                            break;
                        }
                    }

                    CmdcSbAppend(&caseSb, el);
                    CmdcSbAppend(&caseSb, L"\n");
                }

                lastExitCode = ExecutePosixCase(TrimWhitespace(wordStr), caseSb.data ? caseSb.data : L"");
                CmdcSbFree(&caseSb);
                if (g_PosixLoopBreak || g_PosixLoopContinue || g_FunctionReturnRequested) {
                    break;
                }
                goto script_check_label;
            }

            /* Direct POSIX array or variable assignment: arr=(...), arr[i]=val, var=val */
            if (ParseAndExecuteArrayAssign(line)) {
                lastExitCode = g_LastExitCode;
                continue;
            }
            const wchar_t *chkAssign = line;
            if (iswalpha(*chkAssign) || *chkAssign == L'_') {
                while (iswalnum(*chkAssign) || *chkAssign == L'_') chkAssign++;
                if (*chkAssign == L'=') {
                    const wchar_t *afterEq = chkAssign + 1;
                    bool hasUnquotedSpace = false;
                    if (*afterEq == L'"' || *afterEq == L'\'') {
                        wchar_t q = *afterEq++;
                        while (*afterEq && *afterEq != q) {
                            if (*afterEq == L'\\' && afterEq[1]) afterEq++;
                            afterEq++;
                        }
                        if (*afterEq == q) afterEq++;
                        if (*afterEq == L' ' || *afterEq == L'\t' || *afterEq == L';' || *afterEq == L'&' || *afterEq == L'|') hasUnquotedSpace = true;
                    } else {
                        while (*afterEq && *afterEq != L' ' && *afterEq != L'\t' && *afterEq != L';' && *afterEq != L'&' && *afterEq != L'|') afterEq++;
                        if (*afterEq != L'\0') hasUnquotedSpace = true;
                    }
                    if (!hasUnquotedSpace) {
                        wchar_t expandedAssign[MAX_CMD_LEN] = {0};
                        ExpandDualVariables(line, expandedAssign, MAX_CMD_LEN);
                        if (g_PosixNounsetError) {
                            g_PosixNounsetError = false;
                            lastExitCode = 1;
                            g_LastExitCode = 1;
                            break;
                        }
                        lastExitCode = Builtin_Set(expandedAssign);
                        g_LastExitCode = lastExitCode;
                        continue;
                    }
                }
            }

            if (wcsncmp(line, L"export ", 7) == 0 || wcsncmp(line, L"export\t", 7) == 0) {
                wchar_t expandedExport[MAX_CMD_LEN] = {0};
                ExpandDualVariables(line + 7, expandedExport, MAX_CMD_LEN);
                if (g_PosixNounsetError) {
                    g_PosixNounsetError = false;
                    lastExitCode = 1;
                    g_LastExitCode = 1;
                    break;
                }
                lastExitCode = Builtin_Export(expandedExport);
                g_LastExitCode = lastExitCode;
                continue;
            }
        } else {
            if (wcsncmp(line, L"::", 2) == 0 ||
                _wcsicmp(line, L"rem") == 0 ||
                (_wcsnicmp(line, L"rem", 3) == 0 && iswspace(line[3]))) continue;
            if (line[0] == L':') continue;
            if (line[0] == L'@') {
                line = TrimWhitespace(line + 1);
                if (*line == L'\0' || line[0] == L':') continue;
            } else if (g_EchoOn) {
                wchar_t curDir[MAX_PATH_LEN] = {0};
                GetCurrentDirectoryW(MAX_PATH_LEN, curDir);
                wprintf(L"\n%s>%s\n", curDir, line);
            }

            int parenDepth = 0;
            if (CanStartParenthesizedBlock(line)) {
                for (wchar_t *sc = line; *sc; sc++) {
                    if (*sc == L'"') {
                        sc++;
                        while (*sc && *sc != L'"') sc++;
                        if (!*sc) break;
                    } else if (*sc == L'(') {
                        parenDepth++;
                    } else if (*sc == L')') {
                        if (parenDepth > 0) parenDepth--;
                    }
                }
            }

            if (parenDepth > 0) {
                wchar_t *blockBuf = calloc(MAX_CMD_LEN, sizeof(wchar_t));
                if (blockBuf) {
                    wcscpy_s(blockBuf, MAX_CMD_LEN, line);
                    wchar_t extraLine[MAX_CMD_LEN];
                    while (parenDepth > 0 && GetNextScriptLine(f, &memCursor, extraLine, MAX_CMD_LEN)) {
                        if (ctx) ctx->currentLineNumber++;
                        wchar_t *el = TrimWhitespace(extraLine);
                        if (!*el || wcsncmp(el, L"::", 2) == 0 ||
                            (_wcsnicmp(el, L"rem", 3) == 0 && (el[3] == L'\0' || iswspace(el[3])))) {
                            continue;
                        }
                        for (wchar_t *sc = el; *sc; sc++) {
                            if (*sc == L'"') {
                                sc++;
                                while (*sc && *sc != L'"') sc++;
                                if (!*sc) break;
                            } else if (*sc == L'(') {
                                parenDepth++;
                            } else if (*sc == L')') {
                                if (parenDepth > 0) parenDepth--;
                            }
                        }
                        size_t bLen = wcslen(blockBuf);
                        if (bLen + wcslen(el) + 4 < MAX_CMD_LEN) {
                            if (el[0] == L')' || blockBuf[bLen - 1] == L'(') {
                                wcscat_s(blockBuf, MAX_CMD_LEN, L" ");
                            } else {
                                wcscat_s(blockBuf, MAX_CMD_LEN, L" & ");
                            }
                            wcscat_s(blockBuf, MAX_CMD_LEN, el);
                        }
                    }
                    if (ctx) ctx->gotoLabel[0] = L'\0';
                    wchar_t expandedBlock[MAX_CMD_LEN] = {0};
                    ExpandBatchPercentVariables(blockBuf, expandedBlock,
                                                _countof(expandedBlock));
                    lastExitCode = ExecuteCommand(expandedBlock);
                    free(blockBuf);
                    goto script_check_label;
                }
            }
        }

        wchar_t tempHeredocFile[MAX_PATH_LEN] = {0};
        wchar_t heredocCmd[MAX_CMD_LEN] = {0};
        bool hasHeredoc = false;

        if (isPosix) {
            bool inQ = false;
            wchar_t *hdOp = NULL;
            for (wchar_t *s = line; *s; s++) {
                if (*s == L'"' || *s == L'\'') inQ = !inQ;
                if (!inQ && (s == line || *(s - 1) != L'<') && s[0] == L'<' && s[1] == L'<' && s[2] != L'<') {
                    hdOp = s;
                    break;
                }
            }
            if (hdOp) {
                wchar_t *pD = hdOp + 2;
                bool stripTabs = false;
                if (*pD == L'-') { stripTabs = true; pD++; }
                while (*pD == L' ' || *pD == L'\t') pD++;

                wchar_t hdDelim[64] = {0};
                bool hdQuoted = false;
                size_t dlen = 0;
                if (*pD == L'\'' || *pD == L'\"') {
                    wchar_t qChar = *pD++;
                    hdQuoted = true;
                    while (*pD && *pD != qChar && dlen < _countof(hdDelim) - 1) {
                        hdDelim[dlen++] = *pD++;
                    }
                    if (*pD == qChar) pD++;
                } else {
                    while (*pD && !iswspace(*pD) && *pD != L'>' && *pD != L'<' && *pD != L'|' && *pD != L';' && dlen < _countof(hdDelim) - 1) {
                        hdDelim[dlen++] = *pD++;
                    }
                }
                hdDelim[dlen] = L'\0';

                if (dlen > 0) {
                    wchar_t tDir[MAX_PATH_LEN];
                    GetTempPathW(_countof(tDir), tDir);
                    if (GetTempFileNameW(tDir, L"cch", 0, tempHeredocFile) != 0) {
                        FILE *fHd = NULL;
                        if (_wfopen_s(&fHd, tempHeredocFile, L"wb") == 0 && fHd) {
                            wchar_t hdBuf[MAX_CMD_LEN];
                            while (GetNextScriptLine(f, &memCursor, hdBuf, MAX_CMD_LEN)) {
                                if (ctx) ctx->currentLineNumber++;
                                size_t hl = wcslen(hdBuf);
                                while (hl > 0 && (hdBuf[hl - 1] == L'\r' || hdBuf[hl - 1] == L'\n')) {
                                    hdBuf[--hl] = L'\0';
                                }
                                wchar_t *checkLine = hdBuf;
                                if (stripTabs) {
                                    while (*checkLine == L'\t') checkLine++;
                                }
                                if (wcscmp(TrimWhitespace(checkLine), hdDelim) == 0) {
                                    break;
                                }
                                if (!hdQuoted) {
                                    wchar_t expBuf[MAX_CMD_LEN] = {0};
                                    ExpandDualVariables(hdBuf, expBuf, MAX_CMD_LEN);
                                    char *utf8 = CmdcWideToUtf8Alloc(expBuf);
                                    if (utf8) {
                                        fputs(utf8, fHd);
                                        free(utf8);
                                    }
                                } else {
                                    char *utf8 = CmdcWideToUtf8Alloc(hdBuf);
                                    if (utf8) {
                                        fputs(utf8, fHd);
                                        free(utf8);
                                    }
                                }
                                fputc('\n', fHd);
                            }
                            fclose(fHd);

                            size_t pfxLen = (size_t)(hdOp - line);
                            if (pfxLen < MAX_CMD_LEN) {
                                wcsncpy_s(heredocCmd, MAX_CMD_LEN, line, pfxLen);
                            }
                            if (pfxLen < MAX_CMD_LEN &&
                                swprintf_s(heredocCmd + pfxLen, MAX_CMD_LEN - pfxLen, L"< \"%s\" %s", tempHeredocFile, pD) >= 0) {
                                line = heredocCmd;
                                hasHeredoc = true;
                            } else {
                                _wremove(tempHeredocFile);
                                tempHeredocFile[0] = L'\0';
                            }
                        } else {
                            _wremove(tempHeredocFile);
                            tempHeredocFile[0] = L'\0';
                        }
                    }
                }
            }
        }

        if (ctx) ctx->gotoLabel[0] = L'\0';
        if (ctx && ctx->xtrace) {
            wprintf(L"+ %s\n", line);
            fflush(stdout);
        }
        lastExitCode = ExecuteCommand(line);
        if (hasHeredoc && tempHeredocFile[0]) {
            _wremove(tempHeredocFile);
        }
        if (g_PosixNounsetError) {
            g_PosixNounsetError = false;
            lastExitCode = 1;
            g_LastExitCode = 1;
            break;
        }

        if (g_PosixLoopBreak || g_PosixLoopContinue || g_FunctionReturnRequested) {
            break;
        }

script_check_label:
        if (lastExitCode != 0 && ctx) {
            if (ctx->trapErrCmd[0] != L'\0') {
                wchar_t errRun[MAX_CMD_LEN];
                wcscpy_s(errRun, _countof(errRun), ctx->trapErrCmd);
                ExecuteCommand(errRun);
            }
            if (ctx->onErrorLabel[0] != L'\0' && !ctx->onErrorActive) {
                ctx->onErrorActive = true;
                wcscpy_s(ctx->gotoLabel, _countof(ctx->gotoLabel), ctx->onErrorLabel);
            }
            if (ctx->errexit) {
                break;
            }
        }
        if (ctx && ctx->returnRequested) {
            ctx->returnRequested = false;
            if (f) {
                fseek(f, ctx->returnPos, SEEK_SET);
                ctx->currentLineNumber = ctx->returnLineNumber;
            }
            continue;
        }
        if (ctx && ctx->gotoLabel[0] != L'\0') {
            if (_wcsicmp(ctx->gotoLabel, L"eof") == 0) break;
            if (f) {
                fseek(f, 0, SEEK_SET);
                ctx->currentLineNumber = 0;
                bool foundLabel = false;
                while (fgetws(rawLine, MAX_CMD_LEN, f)) {
                    ctx->currentLineNumber++;
                    wchar_t *l = TrimWhitespace(rawLine);
                    if (l[0] == L':' && l[1] != L':') {
                        wchar_t *labelName = TrimWhitespace(l + 1);
                        wchar_t *endLbl = labelName;
                        while (*endLbl && !iswspace(*endLbl)) endLbl++;
                        *endLbl = L'\0';
                        if (_wcsicmp(labelName, ctx->gotoLabel) == 0) {
                            foundLabel = true;
                            break;
                        }
                    }
                }
                if (!foundLabel) {
                    wprintf(L"The system cannot find the batch label specified - %s\n", ctx->gotoLabel);
                    lastExitCode = 1;
                    break;
                }
                ctx->gotoLabel[0] = L'\0';
            }
        }
    }

    if (ctx && ctx->trapExitCmd[0] != L'\0') {
        wchar_t exitRun[MAX_CMD_LEN];
        wcscpy_s(exitRun, _countof(exitRun), ctx->trapExitCmd);
        ctx->trapExitCmd[0] = L'\0';
        ExecuteCommand(exitRun);
    }

    if (f != NULL) {
        while (g_SetlocalStack && g_SetlocalStack != ctx->localBase) {
            SetlocalFrame *prevFrame = g_SetlocalStack;
            Builtin_Endlocal();
            if (g_SetlocalStack == prevFrame) break;
        }
        g_CurrentScript = prevScript;
        FreeScriptContext(ctx);
        fclose(f);
    } else if (createdCtx) {
        FreeScriptContext(ctx);
        g_CurrentScript = prevScript;
    }

    free(rawLine);
    g_LastExitCode = lastExitCode;
    s_ScriptCallDepth--;
    return lastExitCode;
}

int ExecuteScript(const wchar_t *filepath, const wchar_t *scriptArgs, bool isPosix) {
    FILE *f = NULL;
    if (_wfopen_s(&f, filepath, L"rt, ccs=UTF-8") != 0 || !f) {
        if (_wfopen_s(&f, filepath, L"rt") != 0 || !f) {
            wprintf(L"Error opening script file: %s\n", filepath);
            g_LastExitCode = 1;
            return 1;
        }
    }
    bool isolate = isPosix && g_CurrentScript && g_CurrentScript->active && s_SourceExecutionDepth == 0;
    void *shellState = isolate ? ShellSaveVariableState() : NULL;
    wchar_t savedDirectory[MAX_PATH_LEN] = {0};
    if (isolate) GetCurrentDirectoryW(_countof(savedDirectory), savedDirectory);
    int rc = ExecuteScriptCore(f, NULL, filepath, scriptArgs, isPosix);
    if (isolate) {
        if (savedDirectory[0]) SetCurrentDirectoryW(savedDirectory);
        ShellRestoreVariableState(shellState);
    }
    return rc;
}

int ExecuteScriptFromMemory(const wchar_t *memScript, bool isPosix) {
    if (!memScript || !*memScript) return 0;
    return ExecuteScriptCore(NULL, memScript, L"<memory>", L"", isPosix);
}

int Builtin_Sh(wchar_t *args) {
    if (!args || !*args) {
        wprintf(L"Usage: sh [-e] [-u] [-x] [-c \"command\"] [script.sh [args...]]\n");
        return 1;
    }
    wchar_t *cursor = args;
    wchar_t token[MAX_CMD_LEN] = {0};
    if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
        wprintf(L"Usage: sh [-e] [-u] [-x] [-c \"command\"] [script.sh [args...]]\n");
        return 1;
    }
    /* Leading option group such as -e, -u, -x or -eux; -c is handled below. */
    bool optErrexit = false;
    bool optXtrace = false;
    bool optNounset = false;
    while (token[0] == L'-' && token[1] && wcsspn(token + 1, L"exu") == wcslen(token + 1)) {
        for (const wchar_t *p = token + 1; *p; p++) {
            if (*p == L'e') optErrexit = true;
            else if (*p == L'x') optXtrace = true;
            else optNounset = true;
        }
        if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
            wprintf(L"Usage: sh [-e] [-u] [-x] [-c \"command\"] [script.sh [args...]]\n");
            return 1;
        }
    }
    if (_wcsicmp(token, L"-c") == 0) {
        const CmdcPosixArgv *commandArgv = CmdcCurrentCommandArgv();
        if (commandArgv && CmdcPosixArgvCount(commandArgv) >= 3 &&
            wcscmp(CmdcPosixArgvGet(commandArgv, 1), L"-c") == 0) {
            wchar_t *cmdBuf = (wchar_t *)calloc(MAX_CMD_LEN * 2, sizeof(wchar_t));
            if (!cmdBuf) return 1;
            wcscpy_s(cmdBuf, MAX_CMD_LEN * 2,
                     CmdcPosixArgvGet(commandArgv, 2));
            ScriptContext *subCtx = (ScriptContext *)calloc(1, sizeof(ScriptContext));
            if (!subCtx) {
                free(cmdBuf);
                return 1;
            }
            subCtx->active = true;
            subCtx->isPosix = true;
            subCtx->errexit = optErrexit;
            subCtx->xtrace = optXtrace;
            subCtx->nounset = optNounset;
            wcscpy_s(subCtx->scriptPath, _countof(subCtx->scriptPath), L"sh -c");
            SetScriptArg(subCtx, 0, CmdcPosixArgvCount(commandArgv) > 3
                                      ? CmdcPosixArgvGet(commandArgv, 3)
                                      : L"sh");
            for (size_t i = 4; i < CmdcPosixArgvCount(commandArgv) &&
                               i - 3 < MAX_SCRIPT_ARGS; i++) {
                SetScriptArg(subCtx, i - 3,
                             CmdcPosixArgvGet(commandArgv, i));
                subCtx->argCount++;
            }
            ScriptContext *prevScript = g_CurrentScript;
            void *shellState = prevScript && prevScript->active
                                   ? ShellSaveVariableState() : NULL;
            wchar_t savedDirectory[MAX_PATH_LEN] = {0};
            if (prevScript && prevScript->active) {
                GetCurrentDirectoryW(_countof(savedDirectory), savedDirectory);
            }
            g_CurrentScript = subCtx;
            int rc = ExecuteScriptFromMemory(cmdBuf, true);
            g_CurrentScript = prevScript;
            FreeScriptContext(subCtx);
            if (shellState) {
                if (savedDirectory[0]) SetCurrentDirectoryW(savedDirectory);
                ShellRestoreVariableState(shellState);
            }
            free(cmdBuf);
            g_LastExitCode = rc;
            return rc;
        }
        wchar_t *pCmd = TrimWhitespace(cursor);
        if (!*pCmd) {
            wprintf(L"sh: -c requires an argument\n");
            return 2;
        }
        wchar_t *cmdBuf = (wchar_t *)calloc(MAX_CMD_LEN * 2, sizeof(wchar_t));
        if (!cmdBuf) return 1;

        wchar_t *restArgs = L"";
        if (*pCmd == L'"' || *pCmd == L'\'') {
            wchar_t q = *pCmd++;
            size_t ci = 0;
            while (*pCmd && *pCmd != q && ci < MAX_CMD_LEN * 2 - 1) {
                if (*pCmd == L'\\' && pCmd[1] == q) {
                    pCmd++;
                }
                cmdBuf[ci++] = *pCmd++;
            }
            cmdBuf[ci] = L'\0';
            if (*pCmd == q) pCmd++;
            restArgs = TrimWhitespace(pCmd);
        } else {
            wcscpy_s(cmdBuf, MAX_CMD_LEN * 2, pCmd);
        }

        /* Execute under POSIX script context */
        ScriptContext *subCtx = (ScriptContext *)calloc(1, sizeof(ScriptContext));
        if (!subCtx) {
            free(cmdBuf);
            return 1;
        }
        subCtx->active = true;
        subCtx->isPosix = true;
        subCtx->errexit = optErrexit;
        subCtx->xtrace = optXtrace;
        subCtx->nounset = optNounset;
        wcscpy_s(subCtx->scriptPath, _countof(subCtx->scriptPath), L"sh -c");
        SetScriptArg(subCtx, 0, L"sh");

        if (restArgs && *restArgs) {
            wchar_t *aCur = restArgs;
            wchar_t aTok[MAX_CMD_LEN];
            if (ReadTokenEx(&aCur, aTok, _countof(aTok), true)) {
                SetScriptArg(subCtx, 0, aTok);
                size_t aIdx = 1;
                while (aIdx < MAX_SCRIPT_ARGS && ReadTokenEx(&aCur, aTok, _countof(aTok), true)) {
                    SetScriptArg(subCtx, aIdx, aTok);
                    size_t curAllLen = wcslen(subCtx->allArgs);
                    size_t aTokLen = wcslen(aTok);
                    if (curAllLen + (aIdx > 1 ? 1 : 0) + aTokLen + 1 < MAX_CMD_LEN) {
                        if (aIdx > 1) wcscat_s(subCtx->allArgs, MAX_CMD_LEN, L" ");
                        wcscat_s(subCtx->allArgs, MAX_CMD_LEN, aTok);
                    }
                    subCtx->argCount = aIdx;
                    aIdx++;
                }
            }
        }

        ScriptContext *prevScript = g_CurrentScript;
        void *shellState = prevScript && prevScript->active ? ShellSaveVariableState() : NULL;
        wchar_t savedDirectory[MAX_PATH_LEN] = {0};
        if (prevScript && prevScript->active) GetCurrentDirectoryW(_countof(savedDirectory), savedDirectory);
        g_CurrentScript = subCtx;
        int rc = ExecuteScriptFromMemory(cmdBuf, true);
        g_CurrentScript = prevScript;
        FreeScriptContext(subCtx);
        if (shellState) {
            if (savedDirectory[0]) SetCurrentDirectoryW(savedDirectory);
            ShellRestoreVariableState(shellState);
        }
        free(cmdBuf);
        g_LastExitCode = rc;
        return rc;
    }

    /* Otherwise it's a script path: sh [-e] [-u] [-x] script.sh [args...] */
    wchar_t scriptPath[MAX_PATH_LEN] = {0};
    wcscpy_s(scriptPath, _countof(scriptPath), token);
    wchar_t *scriptArgs = TrimWhitespace(cursor);
    s_PendingShErrexit = optErrexit;
    s_PendingShXtrace = optXtrace;
    s_PendingShNounset = optNounset;
    int rc = ExecuteScript(scriptPath, scriptArgs, true);
    s_PendingShErrexit = s_PendingShXtrace = s_PendingShNounset = false;
    return rc;
}

int Builtin_Source(wchar_t *args) {
    return Builtin_Call(args, true);
}
