/*
 * CommandCore (cmdc)
 * Module: cmdc_worker.h - Persistent pipeline command workers
 */

#ifndef CMDC_WORKER_H
#define CMDC_WORKER_H

#include "cmdc_core.h"

typedef struct CmdcWorkerLease CmdcWorkerLease;

int CmdcWorkerMain(void);
CmdcWorkerLease *CmdcWorkerAcquire(void);
bool CmdcWorkerSubmit(CmdcWorkerLease *lease, const wchar_t *command,
                      HANDLE input, HANDLE output, HANDLE error);
bool CmdcWorkerSubmitWithEnvironment(CmdcWorkerLease *lease,
                                     const wchar_t *command,
                                     HANDLE input, HANDLE output, HANDLE error,
                                     const wchar_t *environment);
bool CmdcWorkerWait(CmdcWorkerLease *lease, int *exitCode);
void CmdcWorkerShutdown(void);
void CmdcWorkerTestStats(size_t *active, size_t *spawned, size_t *reused,
                         size_t *deaths);
bool CmdcWorkerTestKillOneIdle(void);

#endif /* CMDC_WORKER_H */
