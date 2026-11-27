/*
 * CommandCore (cmdc)
 * Module: cmdc_fs_ops.h - File System, Directory Stack & Robocopy Engine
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
int Builtin_Basename(wchar_t *args);
int Builtin_Realpath(wchar_t *args);
int Builtin_Where(const wchar_t *verb, wchar_t *args);
int Builtin_Find(wchar_t *args);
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
int Builtin_Robocopy(wchar_t *args);
int Builtin_Subst(wchar_t *args);
int Builtin_Truename(wchar_t *args);
int Builtin_Deltree(wchar_t *args);
int Builtin_Xdir(wchar_t *args);
int Builtin_Xdel(wchar_t *args);
int Builtin_Delq(wchar_t *args);
int Builtin_Rendir(wchar_t *args);
int Builtin_Replace(wchar_t *args);
int Builtin_Vinfo(wchar_t *args);
int Builtin_Filesync(wchar_t *args);

#endif /* CMDC_FS_OPS_H */
