#include "cmdc_signal_mailbox.h"

#include <stdio.h>
#include <stdlib.h>

static int s_Failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        s_Failures++; \
    } \
} while (0)

typedef struct SignalPoster {
    CmdcSignalMailbox *mailbox;
    unsigned int signal;
    DWORD delayMilliseconds;
} SignalPoster;

typedef struct InterruptPoster {
    volatile BOOL *flag;
    DWORD delayMilliseconds;
} InterruptPoster;

static DWORD WINAPI PostSignalLater(LPVOID context) {
    SignalPoster *poster = (SignalPoster *)context;
    Sleep(poster->delayMilliseconds);
    return CmdcSignalMailboxPost(poster->mailbox, poster->signal,
                                 CMDC_SIGNAL_COALESCE) ? 0 : 1;
}

static DWORD WINAPI InterruptLater(LPVOID context) {
    InterruptPoster *poster = (InterruptPoster *)context;
    Sleep(poster->delayMilliseconds);
    *poster->flag = TRUE;
    return 0;
}

static void TestMailboxBasics(void) {
    CmdcSignalMailbox *mailbox = CmdcSignalMailboxCreate();
    CHECK(mailbox != NULL);
    if (!mailbox) return;

    unsigned int signal = 99;
    CHECK(CmdcSignalMailboxEvent(mailbox) != NULL);
    CHECK(CmdcSignalMailboxCount(mailbox) == 0);
    CHECK(!CmdcSignalMailboxTryReceive(mailbox, &signal));
    CHECK(!CmdcSignalMailboxPost(mailbox, 0, CMDC_SIGNAL_COALESCE));
    CHECK(CmdcSignalExitStatus(CMDC_SIG_TERM) == 143);
    CHECK(CmdcSignalExitStatus(CMDC_SIG_KILL) == 137);
    CHECK(CmdcSignalMailboxPost(mailbox, CMDC_SIG_TERM,
                                CMDC_SIGNAL_COALESCE));
    CHECK(!CmdcSignalMailboxPost(mailbox, CMDC_SIG_TERM,
                                 CMDC_SIGNAL_COALESCE));
    CHECK(CmdcSignalMailboxCount(mailbox) == 1);
    CHECK(WaitForSingleObject(CmdcSignalMailboxEvent(mailbox), 0) ==
          WAIT_OBJECT_0);
    CHECK(CmdcSignalMailboxTryReceive(mailbox, &signal));
    CHECK(signal == CMDC_SIG_TERM);
    CHECK(CmdcSignalMailboxCount(mailbox) == 0);
    CHECK(WaitForSingleObject(CmdcSignalMailboxEvent(mailbox), 0) ==
          WAIT_TIMEOUT);

    CmdcSignalMailboxDestroy(mailbox);
}

static void TestQueuedDelivery(void) {
    CmdcSignalMailbox *mailbox = CmdcSignalMailboxCreate();
    CHECK(mailbox != NULL);
    if (!mailbox) return;

    CHECK(CmdcSignalMailboxPost(mailbox, CMDC_SIG_CONT,
                                CMDC_SIGNAL_QUEUE));
    CHECK(CmdcSignalMailboxPost(mailbox, CMDC_SIG_CONT,
                                CMDC_SIGNAL_QUEUE));
    CHECK(CmdcSignalMailboxPost(mailbox, CMDC_SIG_TERM,
                                CMDC_SIGNAL_COALESCE));
    CHECK(CmdcSignalMailboxCount(mailbox) == 3);

    unsigned int first = 0;
    unsigned int second = 0;
    unsigned int third = 0;
    CHECK(CmdcSignalMailboxTryReceive(mailbox, &first));
    CHECK(CmdcSignalMailboxTryReceive(mailbox, &second));
    CHECK(CmdcSignalMailboxTryReceive(mailbox, &third));
    CHECK(first == CMDC_SIG_CONT);
    CHECK(second == CMDC_SIG_CONT);
    CHECK(third == CMDC_SIG_TERM);
    CHECK(!CmdcSignalMailboxTryReceive(mailbox, &first));

    CHECK(CmdcSignalMailboxPost(mailbox, CMDC_SIG_KILL,
                                CMDC_SIGNAL_QUEUE));
    CmdcSignalMailboxDiscard(mailbox, CMDC_SIG_KILL);
    CHECK(CmdcSignalMailboxCount(mailbox) == 0);
    CHECK(CmdcSignalMailboxPost(mailbox, CMDC_SIG_KILL,
                                CMDC_SIGNAL_COALESCE));
    CmdcSignalMailboxDiscard(mailbox, CMDC_SIG_KILL);
    CHECK(CmdcSignalMailboxCount(mailbox) == 0);
    CmdcSignalMailboxDestroy(mailbox);
}

static void TestJobWakeups(void) {
    CmdcSignalMailbox *mailbox = CmdcSignalMailboxCreate();
    HANDLE processComplete = CreateEventW(NULL, TRUE, FALSE, NULL);
    CHECK(mailbox != NULL);
    CHECK(processComplete != NULL);
    if (!mailbox || !processComplete) {
        if (mailbox) CmdcSignalMailboxDestroy(mailbox);
        if (processComplete) CloseHandle(processComplete);
        return;
    }

    SignalPoster poster = {mailbox, CMDC_SIG_STOP, 20};
    HANDLE posterThread = CreateThread(NULL, 0, PostSignalLater, &poster, 0,
                                       NULL);
    CHECK(posterThread != NULL);
    unsigned int signal = 0;
    CmdcSignalWaitResult wait = CmdcSignalMailboxWait(
        mailbox, processComplete, NULL, 1000, &signal);
    CHECK(wait == CMDC_SIGNAL_WAIT_SIGNAL);
    CHECK(signal == CMDC_SIG_STOP);
    if (posterThread) {
        CHECK(WaitForSingleObject(posterThread, 1000) == WAIT_OBJECT_0);
        CloseHandle(posterThread);
    }

    CHECK(SetEvent(processComplete));
    wait = CmdcSignalMailboxWait(mailbox, processComplete, NULL, 1000,
                                 &signal);
    CHECK(wait == CMDC_SIGNAL_WAIT_COMPLETE);

    ResetEvent(processComplete);
    volatile BOOL interrupted = TRUE;
    wait = CmdcSignalMailboxWait(mailbox, processComplete, &interrupted,
                                 INFINITE, &signal);
    CHECK(wait == CMDC_SIGNAL_WAIT_INTERRUPTED);

    interrupted = FALSE;
    InterruptPoster interruptPoster = {&interrupted, 20};
    HANDLE interruptThread = CreateThread(
        NULL, 0, InterruptLater, &interruptPoster, 0, NULL);
    CHECK(interruptThread != NULL);
    wait = CmdcSignalMailboxWait(mailbox, processComplete, &interrupted,
                                 1000, &signal);
    CHECK(wait == CMDC_SIGNAL_WAIT_INTERRUPTED);
    if (interruptThread) {
        CHECK(WaitForSingleObject(interruptThread, 1000) == WAIT_OBJECT_0);
        CloseHandle(interruptThread);
    }

    CloseHandle(processComplete);
    CmdcSignalMailboxDestroy(mailbox);
}

int main(void) {
    TestMailboxBasics();
    TestQueuedDelivery();
    TestJobWakeups();
    if (s_Failures != 0) {
        fprintf(stderr, "%d signal mailbox test(s) failed\n", s_Failures);
        return EXIT_FAILURE;
    }
    puts("signal mailbox: 43 checks passed");
    return EXIT_SUCCESS;
}
