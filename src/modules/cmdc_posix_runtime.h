/*
 * CommandCore (cmdc)
 * Module: cmdc_posix_runtime.h - Platform-neutral POSIX runtime state
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_POSIX_RUNTIME_H
#define CMDC_POSIX_RUNTIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

typedef struct CmdcPosixVariables CmdcPosixVariables;
typedef struct CmdcPosixArgv CmdcPosixArgv;
typedef struct CmdcPosixContext CmdcPosixContext;
typedef struct CmdcPosixContextSnapshot CmdcPosixContextSnapshot;
typedef struct CmdcPosixDescriptors CmdcPosixDescriptors;

typedef bool (*CmdcPosixVariableVisit)(const wchar_t *name,
                                       const wchar_t *value,
                                       bool exported,
                                       void *context);

typedef enum CmdcPosixTrap {
    CMDC_POSIX_TRAP_EXIT = 0,
    CMDC_POSIX_TRAP_INT,
    CMDC_POSIX_TRAP_ERR,
    CMDC_POSIX_TRAP_COUNT
} CmdcPosixTrap;

/* Shell variables are case-sensitive and own all names and values. */
CmdcPosixVariables *CmdcPosixVariablesCreate(void);
void CmdcPosixVariablesDestroy(CmdcPosixVariables *variables);
CmdcPosixVariables *CmdcPosixVariablesClone(const CmdcPosixVariables *variables);
bool CmdcPosixVariablesSet(CmdcPosixVariables *variables,
                           const wchar_t *name,
                           const wchar_t *value,
                           bool forceExport);
const wchar_t *CmdcPosixVariablesGet(const CmdcPosixVariables *variables,
                                     const wchar_t *name);
bool CmdcPosixVariablesExists(const CmdcPosixVariables *variables,
                              const wchar_t *name);
bool CmdcPosixVariablesIsTracked(const CmdcPosixVariables *variables,
                                 const wchar_t *name);
bool CmdcPosixVariablesIsExported(const CmdcPosixVariables *variables,
                                  const wchar_t *name);
void CmdcPosixVariablesExport(CmdcPosixVariables *variables,
                              const wchar_t *name);
void CmdcPosixVariablesUnset(CmdcPosixVariables *variables,
                             const wchar_t *name);
void CmdcPosixVariablesUnsetWithExport(CmdcPosixVariables *variables,
                                       const wchar_t *name,
                                       bool exported);
bool CmdcPosixVariablesVisit(const CmdcPosixVariables *variables,
                             CmdcPosixVariableVisit visit,
                             void *context);
bool CmdcPosixVariablesVisitOverrides(const CmdcPosixVariables *variables,
                                      CmdcPosixVariableVisit visit,
                                      void *context);
size_t CmdcPosixVariablesSharedCount(const CmdcPosixVariables *variables);

/*
 * Argument zero is the command or script name. Positional arguments begin at
 * index one, so ShiftPositional has the same shape as the shell's shift.
 */
CmdcPosixArgv *CmdcPosixArgvCreate(void);
void CmdcPosixArgvDestroy(CmdcPosixArgv *argv);
CmdcPosixArgv *CmdcPosixArgvClone(const CmdcPosixArgv *argv);
bool CmdcPosixArgvPush(CmdcPosixArgv *argv, const wchar_t *value);
bool CmdcPosixArgvSet(CmdcPosixArgv *argv, size_t index,
                      const wchar_t *value);
size_t CmdcPosixArgvCount(const CmdcPosixArgv *argv);
size_t CmdcPosixArgvPositionalCount(const CmdcPosixArgv *argv);
const wchar_t *CmdcPosixArgvGet(const CmdcPosixArgv *argv, size_t index);
const wchar_t *const *CmdcPosixArgvData(const CmdcPosixArgv *argv);
void CmdcPosixArgvClear(CmdcPosixArgv *argv);
bool CmdcPosixArgvShiftPositional(CmdcPosixArgv *argv, size_t count);
bool CmdcPosixArgvJoin(const CmdcPosixArgv *argv, size_t first,
                       const wchar_t *separator, wchar_t *output,
                       size_t outputSize);
bool CmdcPosixArgvToCommandLine(const CmdcPosixArgv *argv,
                                wchar_t *output, size_t outputSize);
CmdcPosixArgv *CmdcPosixArgvFromCommandLine(const wchar_t *commandLine);

/*
 * Shell descriptors are the common representation used by redirections and
 * pipelines.  On Windows, a shell descriptor maps to both the CRT descriptor
 * used by stdio and the Win32 handle used for child process inheritance.
 */
CmdcPosixDescriptors *CmdcPosixDescriptorsCreate(void);
void CmdcPosixDescriptorsDestroy(CmdcPosixDescriptors *descriptors);
bool CmdcPosixDescriptorsRedirectFile(CmdcPosixDescriptors *descriptors,
                                      int shellFd,
                                      const wchar_t *path,
                                      bool append);
bool CmdcPosixDescriptorsDuplicate(CmdcPosixDescriptors *descriptors,
                                   int destinationFd,
                                   int sourceFd);
bool CmdcPosixDescriptorsAttachWin32(CmdcPosixDescriptors *descriptors,
                                     int shellFd,
                                     uintptr_t win32Handle);
int CmdcPosixDescriptorsCrtFd(const CmdcPosixDescriptors *descriptors,
                              int shellFd);
uintptr_t CmdcPosixDescriptorsWin32Handle(
    const CmdcPosixDescriptors *descriptors, int shellFd);
bool CmdcPosixDescriptorsApply(CmdcPosixDescriptors *descriptors);
bool CmdcPosixDescriptorsRestore(CmdcPosixDescriptors *descriptors);

/* Mutable command state is public so an engine can add these without a shim. */
struct CmdcPosixContext {
    CmdcPosixVariables *variables;
    CmdcPosixArgv *arguments;
    bool isPosix;
    bool errexit;
    bool xtrace;
    bool nounset;
    bool pipefail;
    int lastStatus;
    wchar_t *cwd;
    wchar_t *traps[CMDC_POSIX_TRAP_COUNT];
};

CmdcPosixContext *CmdcPosixContextCreate(const wchar_t *commandName);
void CmdcPosixContextDestroy(CmdcPosixContext *context);
bool CmdcPosixContextSetCwd(CmdcPosixContext *context,
                            const wchar_t *cwd);
const wchar_t *CmdcPosixContextGetCwd(const CmdcPosixContext *context);
bool CmdcPosixContextSetTrap(CmdcPosixContext *context,
                             CmdcPosixTrap trap,
                             const wchar_t *command);
const wchar_t *CmdcPosixContextGetTrap(const CmdcPosixContext *context,
                                        CmdcPosixTrap trap);
CmdcPosixContextSnapshot *CmdcPosixContextSave(
    const CmdcPosixContext *context);
bool CmdcPosixContextRestore(CmdcPosixContext *context,
                             const CmdcPosixContextSnapshot *snapshot);
void CmdcPosixContextSnapshotDestroy(CmdcPosixContextSnapshot *snapshot);

#endif /* CMDC_POSIX_RUNTIME_H */
