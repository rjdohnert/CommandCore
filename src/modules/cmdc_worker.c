/*
 * CommandCore (cmdc)
 * Module: cmdc_worker.c - Persistent pipeline command workers
 *
 * Requests are length-delimited binary records, not command-line strings.
 * Workers keep private control pipes and temporarily install the duplicated
 * standard handles supplied for each pipeline stage.
 */

#include "cmdc_worker.h"
#include "cmdc_dispatcher.h"

#define CMDC_WORKER_MAGIC 0x5743444du
#define CMDC_WORKER_VERSION 1u
#define CMDC_WORKER_RUN 1u
#define CMDC_WORKER_QUIT 2u

typedef struct {
    DWORD magic;
    DWORD version;
    DWORD type;
    DWORD requestId;
    DWORD commandChars;
    DWORD cwdChars;
    DWORD environmentBytes;
    UINT64 inputHandle;
    UINT64 outputHandle;
    UINT64 errorHandle;
} CmdcWorkerRequest;

typedef struct {
    DWORD magic;
    DWORD requestId;
    int exitCode;
    DWORD status;
} CmdcWorkerResponse;

struct CmdcWorkerLease {
    HANDLE process;
    HANDLE request;
    HANDLE response;
    DWORD pid;
    DWORD nextRequestId;
    bool alive;
    bool busy;
};

static CRITICAL_SECTION s_WorkerLock;
static bool s_WorkerLockReady;
static CmdcWorkerLease s_Workers[MAX_PIPE_STAGES];
static size_t s_WorkersSpawned;
static size_t s_WorkersReused;
static size_t s_WorkersDeaths;

static void WorkerInitLock(void) {
    if (!s_WorkerLockReady) {
        InitializeCriticalSection(&s_WorkerLock);
        s_WorkerLockReady = true;
    }
}

static bool ReadFull(HANDLE handle, void *buffer, DWORD bytes) {
    unsigned char *cursor = (unsigned char *)buffer;
    DWORD left = bytes;
    while (left) {
        DWORD read = 0;
        if (!ReadFile(handle, cursor, left, &read, NULL) || read == 0) return false;
        cursor += read;
        left -= read;
    }
    return true;
}

static bool WriteFull(HANDLE handle, const void *buffer, DWORD bytes) {
    const unsigned char *cursor = (const unsigned char *)buffer;
    DWORD left = bytes;
    while (left) {
        DWORD written = 0;
        if (!WriteFile(handle, cursor, left, &written, NULL) || written == 0) return false;
        cursor += written;
        left -= written;
    }
    return true;
}

static HANDLE DuplicateToWorker(HANDLE source, HANDLE process) {
    HANDLE copy = NULL;
    return source && source != INVALID_HANDLE_VALUE &&
           DuplicateHandle(GetCurrentProcess(), source, process, &copy,
                           0, FALSE, DUPLICATE_SAME_ACCESS)
        ? copy : NULL;
}

static void WorkerDiscard(CmdcWorkerLease *worker) {
    if (worker->request) CloseHandle(worker->request);
    if (worker->response) CloseHandle(worker->response);
    if (worker->process) CloseHandle(worker->process);
    ZeroMemory(worker, sizeof(*worker));
}

static bool WorkerSpawn(CmdcWorkerLease *worker) {
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE childRequest = NULL;
    HANDLE parentRequest = NULL;
    HANDLE parentResponse = NULL;
    HANDLE childResponse = NULL;
    if (!CreatePipe(&childRequest, &parentRequest, &sa, 65536) ||
        !CreatePipe(&parentResponse, &childResponse, &sa, 65536)) {
        if (childRequest) CloseHandle(childRequest);
        if (parentRequest) CloseHandle(parentRequest);
        if (parentResponse) CloseHandle(parentResponse);
        if (childResponse) CloseHandle(childResponse);
        return false;
    }
    SetHandleInformation(parentRequest, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(parentResponse, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si = {0};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = childRequest;
    si.hStdOutput = childResponse;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    if (!si.hStdError || si.hStdError == INVALID_HANDLE_VALUE) {
        si.hStdError = childResponse;
    }
    SetHandleInformation(childRequest, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    SetHandleInformation(childResponse, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);

    wchar_t exe[MAX_PATH_LEN];
    wchar_t commandLine[MAX_PATH_LEN + 32];
    if (!GetModuleFileNameW(NULL, exe, _countof(exe)) ||
        swprintf_s(commandLine, _countof(commandLine), L"\"%s\" --internal-worker", exe) < 0) {
        CloseHandle(childRequest);
        CloseHandle(parentRequest);
        CloseHandle(parentResponse);
        CloseHandle(childResponse);
        return false;
    }

    PROCESS_INFORMATION pi = {0};
    BOOL created = CreateProcessW(NULL, commandLine, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                                  NULL, NULL, &si, &pi);
    CloseHandle(childRequest);
    CloseHandle(childResponse);
    if (!created) {
        CloseHandle(parentRequest);
        CloseHandle(parentResponse);
        return false;
    }

    CloseHandle(pi.hThread);
    worker->process = pi.hProcess;
    worker->pid = pi.dwProcessId;
    worker->request = parentRequest;
    worker->response = parentResponse;
    worker->nextRequestId = 1;
    worker->alive = true;
    worker->busy = false;
    CmdcWorkerResponse ready = {0};
    if (!ReadFull(parentResponse, &ready, sizeof(ready)) ||
        ready.magic != CMDC_WORKER_MAGIC || ready.requestId != 0 ||
        ready.status != 0) {
        TerminateProcess(pi.hProcess, 1);
        WorkerDiscard(worker);
        return false;
    }
    s_WorkersSpawned++;
    return true;
}

CmdcWorkerLease *CmdcWorkerAcquire(void) {
    WorkerInitLock();
    EnterCriticalSection(&s_WorkerLock);
    CmdcWorkerLease *found = NULL;
    for (size_t i = 0; i < _countof(s_Workers); i++) {
        CmdcWorkerLease *candidate = &s_Workers[i];
        if (candidate->alive &&
            WaitForSingleObject(candidate->process, 0) == WAIT_OBJECT_0) {
            s_WorkersDeaths++;
            WorkerDiscard(candidate);
        }
        if (candidate->alive && !candidate->busy) {
            found = candidate;
            s_WorkersReused++;
            break;
        }
        if (!found && !candidate->alive) found = candidate;
    }
    if (found && !found->alive && !WorkerSpawn(found)) found = NULL;
    if (found) found->busy = true;
    LeaveCriticalSection(&s_WorkerLock);
    return found;
}

bool CmdcWorkerSubmit(CmdcWorkerLease *lease, const wchar_t *command,
                      HANDLE input, HANDLE output, HANDLE error) {
    LPWCH environment = GetEnvironmentStringsW();
    if (!environment) return false;
    bool success = CmdcWorkerSubmitWithEnvironment(
        lease, command, input, output, error, environment);
    FreeEnvironmentStringsW(environment);
    return success;
}

bool CmdcWorkerSubmitWithEnvironment(CmdcWorkerLease *lease,
                                     const wchar_t *command,
                                     HANDLE input, HANDLE output, HANDLE error,
                                     const wchar_t *environment) {
    if (!lease || !lease->alive || !command) return false;

    wchar_t cwd[MAX_PATH_LEN] = {0};
    GetCurrentDirectoryW(_countof(cwd), cwd);
    if (!environment) return false;
    size_t environmentChars = 0;
    while (environmentChars < 1024u * 1024u &&
           !(environment[environmentChars] == 0 && environment[environmentChars + 1] == 0)) {
        environmentChars++;
    }
    environmentChars += 2;
    if (environmentChars > MAXDWORD / sizeof(wchar_t)) {
        return false;
    }

    size_t commandChars = wcslen(command) + 1;
    size_t cwdChars = wcslen(cwd) + 1;
    HANDLE childInput = DuplicateToWorker(input, lease->process);
    HANDLE childOutput = DuplicateToWorker(output, lease->process);
    HANDLE childError = DuplicateToWorker(error, lease->process);
    bool success = commandChars <= MAXDWORD && cwdChars <= MAXDWORD && childInput &&
                   childOutput && childError;

    CmdcWorkerRequest request = {0};
    request.magic = CMDC_WORKER_MAGIC;
    request.version = CMDC_WORKER_VERSION;
    request.type = CMDC_WORKER_RUN;
    request.requestId = lease->nextRequestId++;
    request.commandChars = (DWORD)commandChars;
    request.cwdChars = (DWORD)cwdChars;
    request.environmentBytes = (DWORD)(environmentChars * sizeof(wchar_t));
    request.inputHandle = (UINT64)(uintptr_t)childInput;
    request.outputHandle = (UINT64)(uintptr_t)childOutput;
    request.errorHandle = (UINT64)(uintptr_t)childError;

    if (success) {
        success = WriteFull(lease->request, &request, sizeof(request)) &&
                  WriteFull(lease->request, command, request.commandChars * sizeof(wchar_t)) &&
                  WriteFull(lease->request, cwd, request.cwdChars * sizeof(wchar_t)) &&
                  WriteFull(lease->request, environment, request.environmentBytes);
    }
    if (!success) {
        lease->alive = false;
        TerminateProcess(lease->process, 1);
    } else {
        CmdcWorkerResponse accepted = {0};
        success = ReadFull(lease->response, &accepted, sizeof(accepted)) &&
                  accepted.magic == CMDC_WORKER_MAGIC &&
                  accepted.requestId == request.requestId &&
                  accepted.status == ERROR_IO_PENDING;
        if (!success) {
            lease->alive = false;
            TerminateProcess(lease->process, 1);
        }
        CmdcWorkerResponse installed = {0};
        if (success) {
            success = ReadFull(lease->response, &installed, sizeof(installed)) &&
                      installed.magic == CMDC_WORKER_MAGIC &&
                      installed.requestId == request.requestId &&
                      installed.status == ERROR_MORE_DATA;
            if (!success) {
                lease->alive = false;
                TerminateProcess(lease->process, 1);
            }
        }
    }
    return success;
}

bool CmdcWorkerWait(CmdcWorkerLease *lease, int *exitCode) {
    if (!lease || !exitCode) return false;
    CmdcWorkerResponse response = {0};
    bool readOk = lease->alive &&
                  ReadFull(lease->response, &response, sizeof(response));
    bool ok = readOk && response.magic == CMDC_WORKER_MAGIC && response.status == 0;
    if (ok) {
        *exitCode = response.exitCode;
    } else {
        s_WorkersDeaths++;
        lease->alive = false;
        if (lease->process) TerminateProcess(lease->process, 1);
        *exitCode = 1;
    }
    WorkerInitLock();
    EnterCriticalSection(&s_WorkerLock);
    lease->busy = false;
    if (!lease->alive) WorkerDiscard(lease);
    LeaveCriticalSection(&s_WorkerLock);
    return ok;
}

void CmdcWorkerShutdown(void) {
    WorkerInitLock();
    EnterCriticalSection(&s_WorkerLock);
    for (size_t i = 0; i < _countof(s_Workers); i++) {
        CmdcWorkerLease *worker = &s_Workers[i];
        if (!worker->alive) continue;
        CmdcWorkerRequest quit = {0};
        quit.magic = CMDC_WORKER_MAGIC;
        quit.version = CMDC_WORKER_VERSION;
        quit.type = CMDC_WORKER_QUIT;
        WriteFull(worker->request, &quit, sizeof(quit));
        CloseHandle(worker->request);
        worker->request = NULL;
    }
    LeaveCriticalSection(&s_WorkerLock);
    for (size_t i = 0; i < _countof(s_Workers); i++) {
        CmdcWorkerLease *worker = &s_Workers[i];
        if (!worker->alive) continue;
        WaitForSingleObject(worker->process, 2000);
        if (WaitForSingleObject(worker->process, 0) != WAIT_OBJECT_0) {
            TerminateProcess(worker->process, 1);
        }
        EnterCriticalSection(&s_WorkerLock);
        WorkerDiscard(worker);
        LeaveCriticalSection(&s_WorkerLock);
    }
}

void CmdcWorkerTestStats(size_t *active, size_t *spawned, size_t *reused,
                         size_t *deaths) {
    WorkerInitLock();
    EnterCriticalSection(&s_WorkerLock);
    size_t count = 0;
    for (size_t i = 0; i < _countof(s_Workers); i++) if (s_Workers[i].alive) count++;
    if (active) *active = count;
    if (spawned) *spawned = s_WorkersSpawned;
    if (reused) *reused = s_WorkersReused;
    if (deaths) *deaths = s_WorkersDeaths;
    LeaveCriticalSection(&s_WorkerLock);
}

bool CmdcWorkerTestKillOneIdle(void) {
    WorkerInitLock();
    EnterCriticalSection(&s_WorkerLock);
    bool killed = false;
    for (size_t i = 0; i < _countof(s_Workers); i++) {
        if (s_Workers[i].alive && !s_Workers[i].busy) {
            TerminateProcess(s_Workers[i].process, 1);
            WaitForSingleObject(s_Workers[i].process, INFINITE);
            killed = true;
            break;
        }
    }
    LeaveCriticalSection(&s_WorkerLock);
    return killed;
}

static void ApplyEnvironment(const wchar_t *environment) {
    LPWCH current = GetEnvironmentStringsW();
    if (current) {
        for (const wchar_t *entry = current; entry[0]; entry += wcslen(entry) + 1) {
            if (entry[0] == L'=') continue;
            const wchar_t *equals = wcschr(entry, L'=');
            if (!equals) continue;
            size_t nameChars = (size_t)(equals - entry);
            bool found = false;
            for (const wchar_t *wanted = environment; wanted[0];
                 wanted += wcslen(wanted) + 1) {
                if (wanted[0] != L'=' &&
                    _wcsnicmp(entry, wanted, nameChars) == 0 &&
                    wanted[nameChars] == L'=') {
                    found = true;
                    break;
                }
            }
            if (!found) {
                wchar_t name[1024] = {0};
                if (nameChars < _countof(name)) {
                    wmemcpy(name, entry, nameChars);
                    name[nameChars] = L'\0';
                    SetEnvironmentVariableW(name, NULL);
                }
            }
        }
        FreeEnvironmentStringsW(current);
    }
    for (const wchar_t *entry = environment; entry[0]; entry += wcslen(entry) + 1) {
        if (entry[0] == L'=') continue;
        const wchar_t *equals = wcschr(entry, L'=');
        if (!equals) continue;
        wchar_t name[1024] = {0};
        size_t nameChars = (size_t)(equals - entry);
        if (nameChars >= _countof(name)) continue;
        wmemcpy(name, entry, nameChars);
        name[nameChars] = L'\0';
        SetEnvironmentVariableW(name, equals + 1);
    }
}

static bool InstallWorkerHandles(HANDLE input, HANDLE output, HANDLE error,
                                 const HANDLE savedHandles[3], int savedFds[3]) {
    HANDLE handles[3] = { input, output, error };
    FILE *streams[3] = { stdin, stdout, stderr };
    int flags[3] = { _O_TEXT | _O_RDONLY, _O_TEXT | _O_WRONLY,
                     _O_TEXT | _O_WRONLY };
    for (int i = 0; i < 3; i++) {
        savedFds[i] = _dup(_fileno(streams[i]));
        if (savedFds[i] < 0) {
            for (int j = i; j < 3; j++) {
                if (handles[j]) CloseHandle(handles[j]);
            }
            for (int j = 0; j < i; j++) {
                _dup2(savedFds[j], _fileno(streams[j]));
                _close(savedFds[j]);
                SetStdHandle(STD_INPUT_HANDLE + j, savedHandles[j]);
                clearerr(streams[j]);
            }
            return false;
        }
        int fd = _open_osfhandle((intptr_t)handles[i], flags[i]);
        if (fd < 0 || _dup2(fd, _fileno(streams[i])) < 0) {
            if (fd >= 0) {
                _close(fd);
            } else if (handles[i]) {
                CloseHandle(handles[i]);
            }
            for (int j = i + 1; j < 3; j++) {
                if (handles[j]) CloseHandle(handles[j]);
            }
            _close(savedFds[i]);
            for (int j = 0; j < i; j++) {
                _dup2(savedFds[j], _fileno(streams[j]));
                _close(savedFds[j]);
                SetStdHandle(STD_INPUT_HANDLE + j, savedHandles[j]);
                clearerr(streams[j]);
            }
            return false;
        }
        _close(fd);
        SetStdHandle(STD_INPUT_HANDLE + i,
                     (HANDLE)_get_osfhandle(_fileno(streams[i])));
        clearerr(streams[i]);
    }
    return true;
}

static void RestoreWorkerHandles(const HANDLE savedHandles[3], const int savedFds[3]) {
    FILE *streams[3] = { stdin, stdout, stderr };
    for (int i = 0; i < 3; i++) {
        fflush(streams[i]);
        _dup2(savedFds[i], _fileno(streams[i]));
        _close(savedFds[i]);
        SetStdHandle(STD_INPUT_HANDLE + i, savedHandles[i]);
        clearerr(streams[i]);
    }
}

int CmdcWorkerMain(void) {
    HANDLE requestPipe = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE responsePipe = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE controlInput = NULL;
    HANDLE controlResponse = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), requestPipe, GetCurrentProcess(), &controlInput,
                         0, FALSE, DUPLICATE_SAME_ACCESS) ||
        !DuplicateHandle(GetCurrentProcess(), responsePipe, GetCurrentProcess(), &controlResponse,
                         0, FALSE, DUPLICATE_SAME_ACCESS)) {
        if (controlInput) CloseHandle(controlInput);
        if (controlResponse) CloseHandle(controlResponse);
        return 1;
    }
    CmdcWorkerResponse ready = { CMDC_WORKER_MAGIC, 0, 0, 0 };
    if (!WriteFull(controlResponse, &ready, sizeof(ready))) {
        CloseHandle(controlInput);
        CloseHandle(controlResponse);
        return 1;
    }
    for (;;) {
        CmdcWorkerRequest request = {0};
        if (!ReadFull(controlInput, &request, sizeof(request))) break;
        CmdcWorkerResponse invalid = { CMDC_WORKER_MAGIC, request.requestId, 1, ERROR_INVALID_DATA };
        if (request.magic != CMDC_WORKER_MAGIC || request.version != CMDC_WORKER_VERSION) {
            WriteFull(controlResponse, &invalid, sizeof(invalid));
            break;
        }
        if (request.type == CMDC_WORKER_QUIT) break;
        if (request.type != CMDC_WORKER_RUN ||
            request.commandChars == 0 || request.commandChars > MAX_CMD_LEN ||
            request.cwdChars == 0 || request.cwdChars > MAX_PATH_LEN ||
            request.environmentBytes < sizeof(wchar_t) * 2 ||
            request.environmentBytes > 2u * 1024u * 1024u) {
            invalid.status = ERROR_BAD_LENGTH;
            WriteFull(controlResponse, &invalid, sizeof(invalid));
            break;
        }

        wchar_t *command = (wchar_t *)malloc(request.commandChars * sizeof(wchar_t));
        wchar_t *cwd = (wchar_t *)malloc(request.cwdChars * sizeof(wchar_t));
        wchar_t *environment = (wchar_t *)malloc(request.environmentBytes);
        bool ok = command && cwd && environment &&
                  ReadFull(controlInput, command, request.commandChars * sizeof(wchar_t)) &&
                  ReadFull(controlInput, cwd, request.cwdChars * sizeof(wchar_t)) &&
                  ReadFull(controlInput, environment, request.environmentBytes);
        CmdcWorkerResponse accepted = {
            CMDC_WORKER_MAGIC, request.requestId, 0, ERROR_IO_PENDING
        };
        if (!ok || !WriteFull(controlResponse, &accepted, sizeof(accepted))) {
            free(command);
            free(cwd);
            free(environment);
            break;
        }
        CmdcWorkerResponse response = {0};
        response.magic = CMDC_WORKER_MAGIC;
        response.requestId = request.requestId;
        int exitCode = 1;
        if (ok) {
            command[request.commandChars - 1] = L'\0';
            cwd[request.cwdChars - 1] = L'\0';
            ((wchar_t *)((BYTE *)environment + request.environmentBytes))[-1] = L'\0';
            ApplyEnvironment(environment);
            SetCurrentDirectoryW(cwd);
            HANDLE savedHandles[3] = {
                GetStdHandle(STD_INPUT_HANDLE),
                GetStdHandle(STD_OUTPUT_HANDLE),
                GetStdHandle(STD_ERROR_HANDLE)
            };
            int savedFds[3] = { -1, -1, -1 };
            ok = InstallWorkerHandles((HANDLE)(uintptr_t)request.inputHandle,
                                      (HANDLE)(uintptr_t)request.outputHandle,
                                      (HANDLE)(uintptr_t)request.errorHandle,
                                      savedHandles, savedFds);
            CmdcWorkerResponse installed = {
                CMDC_WORKER_MAGIC, request.requestId, 0, ok ? ERROR_MORE_DATA : ERROR_INVALID_HANDLE
            };
            WriteFull(controlResponse, &installed, sizeof(installed));
            if (ok) {
                exitCode = ExecuteCommand(command);
                fflush(stdout);
                fflush(stderr);
                RestoreWorkerHandles(savedHandles, savedFds);
            }
        }
        free(command);
        free(cwd);
        free(environment);
        response.exitCode = exitCode;
        response.status = ok ? 0 : ERROR_INVALID_PARAMETER;
        if (!WriteFull(controlResponse, &response, sizeof(response))) break;
    }
    CloseHandle(controlInput);
    CloseHandle(controlResponse);
    return 0;
}
