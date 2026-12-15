/*
 * CommandCore (cmdc)
 * Module: cmdc_signal_mailbox.h - Win32 event-backed POSIX signal delivery
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_SIGNAL_MAILBOX_H
#define CMDC_SIGNAL_MAILBOX_H

#include <windows.h>
#include <stdbool.h>
#include <stdint.h>

#define CMDC_SIGNAL_MAILBOX_CAPACITY 64
#define CMDC_SIGNAL_STATUS_BASE 128

enum {
    CMDC_SIG_CHECK = 0,
    CMDC_SIG_HUP = 1,
    CMDC_SIG_INT = 2,
    CMDC_SIG_KILL = 9,
    CMDC_SIG_TERM = 15,
    CMDC_SIG_CONT = 18,
    CMDC_SIG_STOP = 19,
    CMDC_SIG_TSTP = 20
};

typedef enum CmdcSignalDelivery {
    CMDC_SIGNAL_COALESCE = 0,
    CMDC_SIGNAL_QUEUE
} CmdcSignalDelivery;

typedef enum CmdcSignalWaitResult {
    CMDC_SIGNAL_WAIT_ERROR = 0,
    CMDC_SIGNAL_WAIT_TIMEOUT,
    CMDC_SIGNAL_WAIT_COMPLETE,
    CMDC_SIGNAL_WAIT_SIGNAL,
    CMDC_SIGNAL_WAIT_INTERRUPTED
} CmdcSignalWaitResult;

typedef struct CmdcSignalMailbox {
    SRWLOCK lock;
    HANDLE wakeEvent;
    uint64_t pending;
    unsigned int queued[CMDC_SIGNAL_MAILBOX_CAPACITY];
    size_t queueHead;
    size_t queueCount;
} CmdcSignalMailbox;

CmdcSignalMailbox *CmdcSignalMailboxCreate(void);
void CmdcSignalMailboxDestroy(CmdcSignalMailbox *mailbox);
bool CmdcSignalMailboxPost(CmdcSignalMailbox *mailbox, unsigned int signal,
                           CmdcSignalDelivery delivery);
bool CmdcSignalMailboxTryReceive(CmdcSignalMailbox *mailbox,
                                 unsigned int *signal);
void CmdcSignalMailboxDiscard(CmdcSignalMailbox *mailbox, unsigned int signal);
void CmdcSignalMailboxClear(CmdcSignalMailbox *mailbox);
size_t CmdcSignalMailboxCount(const CmdcSignalMailbox *mailbox);
HANDLE CmdcSignalMailboxEvent(CmdcSignalMailbox *mailbox);
int CmdcSignalExitStatus(unsigned int signal);
CmdcSignalWaitResult CmdcSignalMailboxWait(
    CmdcSignalMailbox *mailbox, HANDLE completionEvent,
    const volatile BOOL *interruptFlag, DWORD timeoutMilliseconds,
    unsigned int *signal);

#endif /* CMDC_SIGNAL_MAILBOX_H */
