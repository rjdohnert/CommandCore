/*
 * CommandCore (cmdc)
 * Module: cmdc_posix_portable.h - Platform-neutral POSIX lexical core
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_POSIX_PORTABLE_H
#define CMDC_POSIX_PORTABLE_H

#include <stdbool.h>
#include <stddef.h>
#include <wchar.h>

typedef bool (*CmdcPosixWordSink)(void *context, const wchar_t *word);

/*
 * Expand one unquoted wildcard word. Return the number of words emitted,
 * zero when the pattern did not match, or -1 on failure.
 */
typedef int (*CmdcPosixGlob)(void *context, const wchar_t *pattern,
                             CmdcPosixWordSink emit, void *emitContext);

bool CmdcPosixReadToken(wchar_t **cursor, wchar_t *output, size_t outputSize,
                        bool stripQuotes);
bool CmdcPosixMatchWildcard(const wchar_t *pattern, const wchar_t *text);

/*
 * Parse and quote POSIX words for the caller's command-line parser.
 * A null IFS uses the POSIX default " \t\n"; a null glob callback disables
 * pathname expansion.
 */
bool CmdcPosixExpandWords(const wchar_t *source, wchar_t *output,
                          size_t outputSize, const wchar_t *ifs,
                          CmdcPosixGlob glob, void *globContext);

#endif /* CMDC_POSIX_PORTABLE_H */
