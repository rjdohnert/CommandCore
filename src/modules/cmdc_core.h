/*
 * CommandCore (cmdc)
 * Module: cmdc_core.h - Core Type Definitions, Constants & Prototypes
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_CORE_H
#define CMDC_CORE_H

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE

#include <windows.h>
#include <shellapi.h>
#include <sddl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <limits.h>
#include <wchar.h>
#include <wctype.h>
#include <io.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <direct.h>
#include <time.h>
#include <tlhelp32.h>
#include <conio.h>
#include <math.h>
#include <locale.h>
#include <stdarg.h>
#include <crtdbg.h>

#include "cmdc_posix_runtime.h"

#define CMDC_VERSION     L"2.6.7-2026"
#define MAX_CMD_LEN      8192
#define MAX_PATH_LEN     4096
#define MAX_PIPE_STAGES  32
#define HISTORY_SIZE     512
#define MAX_SCRIPT_ARGS  64
#define MAX_GOSUB_STACK  64

/* Subroutine Return Stack Frame (GOSUB / RETURN) */
typedef struct GosubFrame {
    long filePos;
    size_t lineNumber;
} GosubFrame;

/* Forward declarations */
typedef struct SetlocalFrame SetlocalFrame;

/* Script Execution Context */
typedef struct ScriptContext {
    wchar_t scriptPath[MAX_PATH_LEN];
    wchar_t *args[MAX_SCRIPT_ARGS];
    wchar_t allArgs[MAX_CMD_LEN];
    wchar_t gotoLabel[256];
    size_t argCount;
    size_t currentLineNumber;
    bool isPosix;
    bool active;
    FILE *fileHandle;
    GosubFrame gosubStack[MAX_GOSUB_STACK];
    size_t gosubDepth;
    bool returnRequested;
    long returnPos;
    size_t returnLineNumber;
    wchar_t onErrorLabel[256];
    bool onErrorActive;
    wchar_t trapExitCmd[MAX_CMD_LEN];
    wchar_t trapIntCmd[MAX_CMD_LEN];
    wchar_t trapErrCmd[MAX_CMD_LEN];
    bool errexit;
    bool xtrace;
    bool nounset;
    bool pipefail;
    SetlocalFrame *localBase;
} ScriptContext;

/* Immutable transport view made available while a command is dispatched. */
typedef struct CmdcCommandInvocation {
    const CmdcPosixArgv *argv;
    const wchar_t *raw;
} CmdcCommandInvocation;

/* Command Alias Entry */
typedef struct AliasEntry {
    wchar_t name[128];
    wchar_t value[MAX_CMD_LEN];
    bool used;
} AliasEntry;

/* Environment Local Scope Frame (SETLOCAL / ENDLOCAL) */
typedef struct SetlocalFrame {
    LPWCH envSnapshot;
    wchar_t dirSnapshot[MAX_PATH_LEN];
    bool delayedExpansionSnapshot;
    void *shellStateSnapshot;
    struct SetlocalFrame *next;
} SetlocalFrame;

#define MAX_JOBS         64

typedef enum JobStatus {
    JOB_RUNNING = 0,
    JOB_STOPPED,
    JOB_DONE
} JobStatus;

typedef struct CmdcSignalMailbox CmdcSignalMailbox;

typedef struct JobEntry {
    int id;
    DWORD pid;
    HANDLE hProcess;
    HANDLE hThread;
    wchar_t command[MAX_CMD_LEN];
    JobStatus status;
    int exitCode;
    bool notified;
    CmdcSignalMailbox *signalMailbox;
} JobEntry;

/* Global Shell State */
extern volatile BOOL g_Interrupted;
extern BOOL g_EchoOn;
extern int g_LastExitCode;
extern ScriptContext *g_CurrentScript;
extern AliasEntry g_Aliases[64];
extern wchar_t g_DirStack[16][MAX_PATH_LEN];
extern size_t g_DirStackSize;
extern wchar_t *g_CommandHistory[HISTORY_SIZE];
extern size_t g_HistoryStart;
extern size_t g_HistoryCount;
extern SetlocalFrame *g_SetlocalStack;
extern bool g_DelayedExpansion;
extern bool g_PrivilegedMode;
extern bool g_AnsiVtEnabled;

/* Job Control State & Management */
extern JobEntry g_Jobs[MAX_JOBS];
extern size_t g_JobCount;
extern int g_CurrentJobId;

void JobsInit(void);
int JobsAdd(DWORD pid, HANDLE hProcess, HANDLE hThread, const wchar_t *cmd, JobStatus status);
JobEntry *JobsFind(int id);
JobEntry *JobsFindByPid(DWORD pid);
void JobsUpdateStatus(void);
void JobsSetStatus(int id, JobStatus status, int exitCode);
void JobsNotifyDone(void);
void JobsCleanup(void);
int Builtin_Jobs(wchar_t *args);
int Builtin_Fg(wchar_t *args);
int Builtin_Bg(wchar_t *args);
int Builtin_Wait(wchar_t *args);

/* Built-in Command Verb Registry */
extern const wchar_t *g_AllBuiltinVerbs[];
extern const size_t g_AllBuiltinVerbsCount;

/* Common Utility Prototypes */
wchar_t *TrimWhitespace(wchar_t *str);
bool ReadTokenEx(wchar_t **pCursor, wchar_t *outTok, size_t maxLen, bool stripQuotes);
bool ReadPathToken(wchar_t **pCursor, wchar_t *outTok, size_t maxLen);
bool ParseSignedInteger(const wchar_t *str, long long *outVal);
bool ParseSinglePath(const wchar_t *args, wchar_t *outPath, size_t maxPathLen);
bool PathHasReparseComponent(const wchar_t *path);
bool ContainsSubstring(const wchar_t *str, const wchar_t *sub, bool ignoreCase);
const wchar_t *FindSubstringI(const wchar_t *haystack, const wchar_t *needle);
int ReadWideLine(FILE *stream, wchar_t **lineBuf, size_t *capacity);
bool EnsureParentDirectories(const wchar_t *filePath);
wchar_t XdelReadChoice(void);
bool XdelIsProtectedSystemPath(const wchar_t *dirPath, const wchar_t *filePat, bool recursive);
void CmdcWriteAuditLog(const wchar_t *cmd, const wchar_t *action, const wchar_t *targetPath);
bool CmdcRecycleFileOrDir(const wchar_t *path);
bool ShellGetVariable(const wchar_t *name, wchar_t *outValue, size_t outSize);
void ExpandPosixCommandVariables(const wchar_t *src, wchar_t *dst,
                                 size_t dstSize);
const CmdcCommandInvocation *CmdcCurrentCommandInvocation(void);
const CmdcPosixArgv *CmdcCurrentCommandArgv(void);
const wchar_t *CmdcCurrentCommandRaw(void);

/* Command & Script Engine Forward Declarations */
int ExecuteCommand(wchar_t *cmdLine);
int ExecuteSingleCommand(wchar_t *cmdLine);
int ExecuteScript(const wchar_t *filepath, const wchar_t *scriptArgs, bool isPosix);
int SpawnExternalProcess(wchar_t *cmdLine);
int SpawnExternalProcessEx(wchar_t *cmdLine, bool inBackground);
BOOL WINAPI ConsoleCtrlHandler(DWORD ctrlType);

#endif /* CMDC_CORE_H */
