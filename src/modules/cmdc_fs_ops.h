/*
 * CommandCore (cmdc)
 * Module: cmdc_fs_ops.h - File System, Directory Stack & Core File Operations
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_FS_OPS_H
#define CMDC_FS_OPS_H

#include "cmdc_core.h"

int Builtin_Dir(wchar_t *args);
int Builtin_Ls(wchar_t *args);
int Builtin_Cd(wchar_t *args);
int Builtin_Pwd(void);
int Builtin_Pushd(wchar_t *args);
int Builtin_Popd(wchar_t *args);
int Builtin_Dirs(void);
int Builtin_Dirname(wchar_t *args);
int Builtin_Realpath(wchar_t *args);
int Builtin_Md(wchar_t *args);
int Builtin_Rd(wchar_t *args);
int Builtin_Del(wchar_t *args);
int Builtin_Rm(wchar_t *args);
int Builtin_Ren(wchar_t *args);
int Builtin_Copy(wchar_t *args, bool moveMode);
int Builtin_Cp(wchar_t *args);
int Builtin_Move(wchar_t *args, bool renameOnly);
int Builtin_Mv(wchar_t *args);
int Builtin_Stat(wchar_t *args);
int Builtin_Truncate(wchar_t *args);
int Builtin_Touch(wchar_t *args);
int Builtin_Attrib(wchar_t *args, bool isChmod);
int Builtin_Tree(wchar_t *args);
int Builtin_Df(wchar_t *args);
int Builtin_Du(wchar_t *args);
int Builtin_Ln(wchar_t *args);
int Builtin_Mklink(wchar_t *args);
int Builtin_Vol(wchar_t *args);
int Builtin_Label(wchar_t *args);

/* Shared filesystem helpers used by cmdc_fs_advanced */
typedef struct DirPager {
    bool enabled;
    int screenHeight;
    int linesPrinted;
} DirPager;

typedef struct TransferProgressContext {
    const wchar_t *verb;       /* L"Copying", L"Moving", L"Syncing" */
    const wchar_t *fileName;   /* Current file display name */
    size_t fileIndex;          /* 1-based current file index */
    size_t totalFiles;         /* Total files in batch */
    uint64_t baseDoneBytes;    /* Bytes completed in previous files */
    uint64_t grandTotalBytes;  /* Total bytes across all files in batch */
    uint64_t currentFileBytes; /* Size of current file */
    DWORD startTick;           /* GetTickCount() at start of batch */
    DWORD lastRenderTick;      /* Throttle in-place console updates */
    bool isTty;                /* Interactive console output */
    bool showProgress;         /* Whether progress display is enabled */
    bool renderedLine;         /* Whether an in-place line is active */
} TransferProgressContext;

bool RemoveDirectoryRecursiveW(const wchar_t *dirPath);
bool CreateDirectoryRecursiveW(const wchar_t *dirPath);
void FormatNumberWithCommas(uint64_t val, wchar_t *out, size_t outLen);
int GetConsoleHeight(void);
bool DirPagerLine(DirPager *pager);
void EmitNameTerminated(const wchar_t *s, bool nulTerm);
void RenderTransferProgress(TransferProgressContext *ctx, uint64_t fileDone, uint64_t fileTotal, bool isFinal);
uint64_t QuerySingleFileSize(const wchar_t *path);

#endif /* CMDC_FS_OPS_H */
