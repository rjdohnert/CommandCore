/*
 * CommandCore (cmdc)
 * Module: cmdc_ansi_fallback.h - Console ANSI Terminal & Legacy Color Fallback
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_ANSI_FALLBACK_H
#define CMDC_ANSI_FALLBACK_H

#include "cmdc_core.h"

/* Initialize console mode and detect Virtual Terminal (VT) processing support */
void CmdcInitConsole(void);

/* Write string with ANSI SGR color escapes, translating to Win32 console attributes if VT is unsupported */
void CmdcWriteConsoleAnsi(const wchar_t *text);

/* Formatted print with ANSI escape rendering and legacy console fallback */
void CmdcPrintfAnsi(const wchar_t *fmt, ...);

/* Strips ANSI escape sequences from an in-place wide string */
void CmdcStripAnsiEscapes(wchar_t *str);

/* CommandCore Console Cursor Configuration */
int Builtin_Cursor(wchar_t *args);

#endif /* CMDC_ANSI_FALLBACK_H */
