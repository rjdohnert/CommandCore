/*
 * CommandCore (cmdc)
 * Module: cmdc_core_utils.h - Core String, Tokenization, Path & Global Shell State
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_CORE_UTILS_H
#define CMDC_CORE_UTILS_H

#include "cmdc_core.h"
#include "cmdc_posix_portable.h"
#include "cmdc_path_cache.h"

bool ParsePathPair(wchar_t *args, wchar_t *source, wchar_t *destination);
bool ParseUnsignedCount(const wchar_t *text, unsigned long long *value);
bool MatchWildcard(const wchar_t *pat, const wchar_t *str);
void EnsureExtendedPathPrefix(wchar_t *path, size_t maxLen);
void NormalizePosixPath(const wchar_t *src, wchar_t *dst, size_t dstSize);
bool ExpandPosixCommandWords(const wchar_t *src, wchar_t *dst, size_t dstSize);

/* ========================================================================= */
/* DYNAMIC STRING BUILDER                                                   */
/* ========================================================================= */

typedef struct CmdcStringBuilder {
    wchar_t *data;
    size_t length;
    size_t capacity;
} CmdcStringBuilder;

void CmdcSbInit(CmdcStringBuilder *sb, size_t initialCapacity);
void CmdcSbAppend(CmdcStringBuilder *sb, const wchar_t *str);
void CmdcSbAppendChar(CmdcStringBuilder *sb, wchar_t ch);
void CmdcSbAppendN(CmdcStringBuilder *sb, const wchar_t *str, size_t n);
void CmdcSbAppendFmt(CmdcStringBuilder *sb, const wchar_t *fmt, ...);
void CmdcSbClear(CmdcStringBuilder *sb);
void CmdcSbFree(CmdcStringBuilder *sb);

/* ========================================================================= */
/* STANDARDIZED UTF-8 <-> WIDE CONVERSION WRAPPERS                           */
/* ========================================================================= */

bool CmdcUtf8ToWide(const char *utf8Str, wchar_t *outBuf, size_t maxChars);
bool CmdcWideToUtf8(const wchar_t *wideStr, char *outBuf, size_t maxBytes);
wchar_t *CmdcUtf8ToWideAlloc(const char *utf8Str);
char *CmdcWideToUtf8Alloc(const wchar_t *wideStr);

#endif /* CMDC_CORE_UTILS_H */
