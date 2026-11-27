/*
 * CommandCore (cmdc)
 * Module: cmdc_text_filters.h - Text Processing, Stream Filtering & Formatting Builtins
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_TEXT_FILTERS_H
#define CMDC_TEXT_FILTERS_H

#include "cmdc_core.h"

int Builtin_Type(wchar_t *filename);
int Builtin_Cat(wchar_t *args);
int Builtin_HeadTail(wchar_t *args, bool tail);
int Builtin_Findstr(wchar_t *args, bool isGrep);
int Builtin_Wc(wchar_t *args);
int Builtin_Sort(wchar_t *args);
int Builtin_Uniq(wchar_t *args);
int Builtin_Cut(wchar_t *args);
int Builtin_Tr(wchar_t *args);
int Builtin_Tee(wchar_t *args);
int Builtin_Diff(wchar_t *args);
int Builtin_Comp(wchar_t *args);
int Builtin_Xxd(wchar_t *args);
int Builtin_Strings(wchar_t *args);
int Builtin_Sed(wchar_t *args);
int Builtin_Seq(wchar_t *args);
int Builtin_Nl(wchar_t *args);
int Builtin_Rev(wchar_t *args);
int Builtin_Printf(wchar_t *args);
int Builtin_LineEndings(wchar_t *args, bool toDos);
int Builtin_Split(wchar_t *args);
int Builtin_More(wchar_t *args);
int Builtin_Strip(wchar_t *args);
int Builtin_Awk(wchar_t *args);
int Builtin_Column(wchar_t *args);
int Builtin_Ts(wchar_t *args);
int Builtin_Envsubst(wchar_t *args);

#endif /* CMDC_TEXT_FILTERS_H */
