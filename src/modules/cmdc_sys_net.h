/*
 * CommandCore (cmdc)
 * Module: cmdc_sys_net.h - System, Diagnostics, Networking & Extended Utilities
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_SYS_NET_H
#define CMDC_SYS_NET_H

#include "cmdc_core.h"

int Builtin_Osver(void);
int Builtin_Pause(void);
int Builtin_Cls(void);
int Builtin_Sleep(wchar_t *args);
int Builtin_Ps(wchar_t *args);
int Builtin_Tasklist(wchar_t *args);
int Builtin_Kill(wchar_t *args);
int Builtin_Taskkill(wchar_t *args);
int Builtin_Whoami(void);
int Builtin_Hostname(void);
int Builtin_Date(wchar_t *args);
int Builtin_Time(wchar_t *args);
int Builtin_Sysinfo(void);
int Builtin_Clip(wchar_t *args);
int Builtin_Paste(void);
int Builtin_Color(wchar_t *args);
int Builtin_Beep(wchar_t *args);
int Builtin_Http(wchar_t *args);
int Builtin_Dns(wchar_t *args);
int Builtin_Ipconfig(wchar_t *args);
int Builtin_Testport(wchar_t *args);
int Builtin_Reg(wchar_t *args);
int Builtin_Services(wchar_t *args);
int Builtin_Json(wchar_t *args);
int Builtin_Ini(wchar_t *args);
int Builtin_Ping(wchar_t *args);
int Builtin_Netstat(wchar_t *args);
int Builtin_Arp(wchar_t *args);
int Builtin_Start(wchar_t *args);
int Builtin_Chcp(wchar_t *args);
int Builtin_Choice(wchar_t *args);
int Builtin_Timeout(wchar_t *args);
int Builtin_Assoc(wchar_t *args);
int Builtin_Ftype(wchar_t *args);
int Builtin_Shutdown(wchar_t *args);
int Builtin_Keys(wchar_t *args);
int Builtin_Timeit(wchar_t *args);
int Builtin_Watch(wchar_t *args);
int Builtin_Xargs(wchar_t *args);
int Builtin_Read(wchar_t *args);
int Builtin_Mktemp(wchar_t *args);
int Builtin_Jobs(wchar_t *args);
int Builtin_Fg(wchar_t *args);
int Builtin_Suspend(wchar_t *args);
int Builtin_Bg(wchar_t *args);
int Builtin_Wait(wchar_t *args);
int Builtin_Mode(wchar_t *args);
int Builtin_Mem(wchar_t *args);
int Builtin_Msgbox(wchar_t *args);
int Builtin_Timer(wchar_t *args);
int Builtin_Detach(wchar_t *args);
int Builtin_Debug(wchar_t *args);
int Builtin_Sudo(wchar_t *args);
int Builtin_Open(wchar_t *args);

#endif /* CMDC_SYS_NET_H */
