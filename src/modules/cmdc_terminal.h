/*
 * CommandCore (cmdc)
 * Module: cmdc_terminal.h - ConPTY job terminal handoff
 */

#ifndef CMDC_TERMINAL_H
#define CMDC_TERMINAL_H

#include "cmdc_core.h"

bool CmdcTerminalCreateProcess(wchar_t *commandLine,
                                HANDLE input, HANDLE output, HANDLE error,
                                bool foreground,
                                const wchar_t *environment,
                                PROCESS_INFORMATION *process);
void CmdcTerminalForeground(DWORD pid);
void CmdcTerminalBackground(DWORD pid);
void CmdcTerminalShutdown(void);

#endif /* CMDC_TERMINAL_H */
