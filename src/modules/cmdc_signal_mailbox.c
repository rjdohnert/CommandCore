/*
 * CommandCore (cmdc)
 * Module: cmdc_signal_mailbox.c - Win32 event-backed POSIX signal delivery
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_signal_mailbox.h"

#include <stdlib.h>
#include <string.h>

static bool CmdcSignalMailboxIsValidSignal(unsigned int signal) {
    return signal != 0 &&
           signal < CMDC_SIGNAL_MAILBOX_CAPACITY &&
           signal < sizeof(uint64_t) * 8;
}

CmdcSignalMailbox *CmdcSignalMailboxCreate(void) {
    CmdcSignalMailbox *mailbox = (CmdcSignalMailbox *)calloc(1, sizeof(*mailbox));
    if (!mailbox) return NULL;
    mailbox->wakeEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!mailbox->wakeEvent) {
        free(mailbox);
        return NULL;
    }
    InitializeSRWLock(&mailbox->lock);
    return mailbox;
}

void CmdcSignalMailboxDestroy(CmdcSignalMailbox *mailbox) {
    if (!mailbox) return;
    if (mailbox->wakeEvent) CloseHandle(mailbox->wakeEvent);
    mailbox->wakeEvent = NULL;
    free(mailbox);
}

bool CmdcSignalMailboxPost(CmdcSignalMailbox *mailbox, unsigned int signal,
                           CmdcSignalDelivery delivery) {
    if (!mailbox || !mailbox->wakeEvent ||
        !CmdcSignalMailboxIsValidSignal(signal)) {
        return false;
    }

    AcquireSRWLockExclusive(&mailbox->lock);
    bool posted = false;
    if (delivery == CMDC_SIGNAL_QUEUE) {
        if (mailbox->queueCount < CMDC_SIGNAL_MAILBOX_CAPACITY) {
            size_t tail = (mailbox->queueHead + mailbox->queueCount) %
                          CMDC_SIGNAL_MAILBOX_CAPACITY;
            mailbox->queued[tail] = signal;
            mailbox->queueCount++;
            posted = true;
        }
    } else {
        uint64_t bit = UINT64_C(1) << signal;
        if ((mailbox->pending & bit) == 0) {
            mailbox->pending |= bit;
            posted = true;
        }
    }
    if (posted) SetEvent(mailbox->wakeEvent);
    ReleaseSRWLockExclusive(&mailbox->lock);
    return posted;
}

bool CmdcSignalMailboxTryReceive(CmdcSignalMailbox *mailbox,
                                 unsigned int *signal) {
    if (!mailbox || !mailbox->wakeEvent || !signal) return false;

    AcquireSRWLockExclusive(&mailbox->lock);
    bool received = false;
    if (mailbox->queueCount != 0) {
        *signal = mailbox->queued[mailbox->queueHead];
        mailbox->queueHead = (mailbox->queueHead + 1) %
                             CMDC_SIGNAL_MAILBOX_CAPACITY;
        mailbox->queueCount--;
        received = true;
    } else if (mailbox->pending != 0) {
        for (unsigned int index = 1;
             index < CMDC_SIGNAL_MAILBOX_CAPACITY; index++) {
            uint64_t bit = UINT64_C(1) << index;
            if (mailbox->pending & bit) {
                *signal = index;
                mailbox->pending &= ~bit;
                received = true;
                break;
            }
        }
    }
    if (!received || (mailbox->queueCount == 0 && mailbox->pending == 0)) {
        ResetEvent(mailbox->wakeEvent);
    }
    ReleaseSRWLockExclusive(&mailbox->lock);
    return received;
}

void CmdcSignalMailboxDiscard(CmdcSignalMailbox *mailbox,
                              unsigned int signal) {
    if (!mailbox || !CmdcSignalMailboxIsValidSignal(signal)) return;
    AcquireSRWLockExclusive(&mailbox->lock);
    mailbox->pending &= ~(UINT64_C(1) << signal);
    if (mailbox->queueCount != 0) {
        size_t retained = 0;
        for (size_t index = 0; index < mailbox->queueCount; index++) {
            size_t source = (mailbox->queueHead + index) %
                            CMDC_SIGNAL_MAILBOX_CAPACITY;
            if (mailbox->queued[source] == signal) continue;
            size_t target = (mailbox->queueHead + retained) %
                            CMDC_SIGNAL_MAILBOX_CAPACITY;
            mailbox->queued[target] = mailbox->queued[source];
            retained++;
        }
        mailbox->queueCount = retained;
    }
    if (mailbox->queueCount == 0 && mailbox->pending == 0 &&
        mailbox->wakeEvent) {
        ResetEvent(mailbox->wakeEvent);
    }
    ReleaseSRWLockExclusive(&mailbox->lock);
}

void CmdcSignalMailboxClear(CmdcSignalMailbox *mailbox) {
    if (!mailbox) return;
    AcquireSRWLockExclusive(&mailbox->lock);
    mailbox->pending = 0;
    mailbox->queueHead = 0;
    mailbox->queueCount = 0;
    if (mailbox->wakeEvent) ResetEvent(mailbox->wakeEvent);
    ReleaseSRWLockExclusive(&mailbox->lock);
}

size_t CmdcSignalMailboxCount(const CmdcSignalMailbox *mailbox) {
    if (!mailbox) return 0;
    CmdcSignalMailbox *mutableMailbox = (CmdcSignalMailbox *)mailbox;
    AcquireSRWLockShared(&mutableMailbox->lock);
    size_t count = mailbox->queueCount;
    uint64_t pending = mailbox->pending;
    while (pending) {
        pending &= pending - 1;
        count++;
    }
    ReleaseSRWLockShared(&mutableMailbox->lock);
    return count;
}

HANDLE CmdcSignalMailboxEvent(CmdcSignalMailbox *mailbox) {
    return mailbox ? mailbox->wakeEvent : NULL;
}

int CmdcSignalExitStatus(unsigned int signal) {
    return CMDC_SIGNAL_STATUS_BASE + (int)signal;
}

CmdcSignalWaitResult CmdcSignalMailboxWait(
    CmdcSignalMailbox *mailbox, HANDLE completionEvent,
    const volatile BOOL *interruptFlag, DWORD timeoutMilliseconds,
    unsigned int *signal) {
    if (!completionEvent && (!mailbox || !mailbox->wakeEvent)) {
        return CMDC_SIGNAL_WAIT_ERROR;
    }

    if (signal) *signal = 0;
    ULONGLONG start = GetTickCount64();
    for (;;) {
        if (interruptFlag && *interruptFlag) {
            return CMDC_SIGNAL_WAIT_INTERRUPTED;
        }

        unsigned int pendingSignal = 0;
        if (CmdcSignalMailboxTryReceive(mailbox, &pendingSignal)) {
            if (signal) *signal = pendingSignal;
            return CMDC_SIGNAL_WAIT_SIGNAL;
        }
        if (completionEvent &&
            WaitForSingleObject(completionEvent, 0) == WAIT_OBJECT_0) {
            return CMDC_SIGNAL_WAIT_COMPLETE;
        }

        DWORD slice = timeoutMilliseconds;
        if (slice != INFINITE) {
            ULONGLONG elapsed = GetTickCount64() - start;
            if (elapsed >= timeoutMilliseconds) {
                return CMDC_SIGNAL_WAIT_TIMEOUT;
            }
            slice = timeoutMilliseconds - (DWORD)elapsed;
        }
        if (interruptFlag) {
            DWORD interruptSlice = 25;
            if (slice == INFINITE || slice > interruptSlice) {
                slice = interruptSlice;
            }
        }

        HANDLE handles[2] = {completionEvent, NULL};
        DWORD handleCount = 0;
        if (completionEvent) handleCount++;
        if (mailbox && mailbox->wakeEvent) {
            handles[handleCount++] = mailbox->wakeEvent;
        }
        DWORD wait = WaitForMultipleObjects(handleCount, handles, FALSE, slice);
        if (wait == WAIT_OBJECT_0 && completionEvent) {
            return CMDC_SIGNAL_WAIT_COMPLETE;
        }
        if (wait == WAIT_TIMEOUT) {
            if (interruptFlag && *interruptFlag) {
                return CMDC_SIGNAL_WAIT_INTERRUPTED;
            }
            if (timeoutMilliseconds == INFINITE) continue;
            if (GetTickCount64() - start >= timeoutMilliseconds) {
                return CMDC_SIGNAL_WAIT_TIMEOUT;
            }
            continue;
        }
        if (wait == WAIT_OBJECT_0 + handleCount - 1) {
            continue;
        }
        if (wait == WAIT_FAILED) return CMDC_SIGNAL_WAIT_ERROR;
    }
}
