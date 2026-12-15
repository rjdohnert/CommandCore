/*
 * CommandCore (cmdc)
 * Module: cmdc_cedit.h - Visual Text Editor, REPL Line Editor, History & Tab Completion
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_CEDIT_H
#define CMDC_CEDIT_H

#include "cmdc_core.h"

/* Visual full-screen console text editor (CEDIT / EDIT) */
int Builtin_Cedit(wchar_t *args);

/* Interactive REPL line editor with history and tab completion */
bool ReadInteractiveLine(wchar_t *outBuf, size_t maxLen);

/* Extended Tab Completion Engine (Verbs, Aliases, Environment Variables, File Paths) */
bool CmdcTabComplete(wchar_t *buffer, size_t *pLen, size_t maxLen, size_t *pTabCycleIndex);

/* Shell Prompt & Command History Services */
void RenderShellPrompt(void);
void AddHistoryEntry(const wchar_t *cmd);
void LoadHistoryFile(void);
void SaveHistoryFile(void);
void HistoryCleanup(void);
int Builtin_History(wchar_t *args);

#endif /* CMDC_CEDIT_H */
