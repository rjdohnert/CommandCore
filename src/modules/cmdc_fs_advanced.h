/*
 * CommandCore (cmdc)
 * Module: cmdc_fs_advanced.h - Robocopy, Xdir, Xdel, Filesync & Extended FS Tools
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_FS_ADVANCED_H
#define CMDC_FS_ADVANCED_H

#include "cmdc_fs_ops.h"

int Builtin_Robocopy(wchar_t *args);
int Builtin_Basename(wchar_t *args);
int Builtin_Where(const wchar_t *verb, wchar_t *args);
int Builtin_Find(wchar_t *args);
int Builtin_Subst(wchar_t *args);
int Builtin_Truename(wchar_t *args);
int Builtin_Deltree(wchar_t *args);
int Builtin_Rendir(wchar_t *args);
int Builtin_Delq(wchar_t *args);
int Builtin_Vinfo(wchar_t *args);
int Builtin_Replace(wchar_t *args);
int Builtin_Xdir(wchar_t *args);
int Builtin_Xdel(wchar_t *args);
int Builtin_Filesync(wchar_t *args);

#endif /* CMDC_FS_ADVANCED_H */
