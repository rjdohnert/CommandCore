/*
 * CommandCore (cmdc)
 * Module: cmdc_dispatcher.h - Command Dispatcher, Pipeline & External Process Launcher
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_DISPATCHER_H
#define CMDC_DISPATCHER_H

#include "cmdc_core.h"

int Builtin_Ver(void);
int Builtin_Command(wchar_t *args);
void Builtin_Help(const wchar_t *topic);
int SpawnExternalProcess(wchar_t *cmdLine);
int SpawnExternalProcessEx(wchar_t *cmdLine, bool inBackground);
int DispatchCommandInternal(wchar_t *cmdLine);
int DispatchCommandInternalEx(wchar_t *cmdLine, bool inBackground);
int DispatchCommandArgv(const CmdcPosixArgv *argv, const wchar_t *rawCommand,
                        bool inBackground);
int ExecuteSingleWithRedirection(wchar_t *rawSegment, bool inBackground);
int ExecutePipelineSegment(wchar_t *pipelineCmd, bool inBackground);
int ExecuteCommand(wchar_t *cmdLine);

#endif /* CMDC_DISPATCHER_H */
