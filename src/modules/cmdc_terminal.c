/*
 * CommandCore (cmdc)
 * Module: cmdc_terminal.c - Guarded ConPTY terminal handoff
 *
 * ConPTY entry points are loaded dynamically so CommandCore continues to run
 * on Windows versions that do not provide the pseudoconsole APIs.
 */

#include "cmdc_terminal.h"

#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE ((DWORD_PTR)0x00020016)
#endif

typedef void *CMDC_HPCON;
typedef HRESULT (WINAPI *CreatePseudoConsoleFn)(
    COORD, HANDLE, HANDLE, DWORD, CMDC_HPCON *);
typedef void (WINAPI *ClosePseudoConsoleFn)(CMDC_HPCON);

typedef struct {
    DWORD pid;
    CMDC_HPCON pseudo;
    HANDLE input;
    HANDLE output;
    HANDLE hostInput;
    HANDLE hostOutput;
    HANDLE hostError;
    HANDLE process;
    HANDLE outputThread;
    HANDLE inputThread;
    HANDLE closed;
    DWORD hostInputMode;
    DWORD hostOutputMode;
    bool hostModesChanged;
    volatile LONG foreground;
} CmdcTerminalSession;

static CRITICAL_SECTION s_TerminalLock;
static bool s_TerminalLockReady;
static CmdcTerminalSession s_Terminals[MAX_JOBS];

static CreatePseudoConsoleFn s_CreatePseudoConsole;
static ClosePseudoConsoleFn s_ClosePseudoConsole;
static bool s_TerminalApiProbed;

static void TerminalLock(void) {
    if (!s_TerminalLockReady) {
        InitializeCriticalSection(&s_TerminalLock);
        s_TerminalLockReady = true;
    }
    EnterCriticalSection(&s_TerminalLock);
}

static void TerminalUnlock(void) {
    LeaveCriticalSection(&s_TerminalLock);
}

static bool TerminalLoadApi(void) {
    if (s_TerminalApiProbed) return s_CreatePseudoConsole && s_ClosePseudoConsole;
    s_TerminalApiProbed = true;
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    if (!kernel) return false;
    s_CreatePseudoConsole = (CreatePseudoConsoleFn)(void *)GetProcAddress(
        kernel, "CreatePseudoConsole");
    s_ClosePseudoConsole = (ClosePseudoConsoleFn)(void *)GetProcAddress(
        kernel, "ClosePseudoConsole");
    return s_CreatePseudoConsole && s_ClosePseudoConsole;
}

static CmdcTerminalSession *FindTerminal(DWORD pid) {
    for (size_t i = 0; i < _countof(s_Terminals); i++) {
        if (s_Terminals[i].pid == pid) return &s_Terminals[i];
    }
    return NULL;
}

static DWORD WINAPI TerminalOutputPump(void *argument) {
    CmdcTerminalSession *session = (CmdcTerminalSession *)argument;
    unsigned char buffer[8192];
    for (;;) {
        DWORD bytes = 0;
        if (!ReadFile(session->output, buffer, sizeof(buffer), &bytes, NULL) ||
            bytes == 0) break;
        HANDLE target = session->hostOutput;
        DWORD offset = 0;
        while (offset < bytes) {
            DWORD written = 0;
            if (!WriteFile(target, buffer + offset, bytes - offset, &written, NULL) ||
                written == 0) break;
            offset += written;
        }
    }
    return 0;
}

static DWORD WINAPI TerminalInputPump(void *argument) {
    CmdcTerminalSession *session = (CmdcTerminalSession *)argument;
    unsigned char buffer[4096];
    for (;;) {
        if (WaitForSingleObject(session->closed, 0) == WAIT_OBJECT_0) break;
        if (!InterlockedCompareExchange(&session->foreground, 0, 0)) {
            Sleep(25);
            continue;
        }
        HANDLE waits[2] = { session->closed, session->hostInput };
        DWORD ready = WaitForMultipleObjects(2, waits, FALSE, 100);
        if (ready == WAIT_OBJECT_0) break;
        if (ready != WAIT_OBJECT_0 + 1) continue;
        if (!InterlockedCompareExchange(&session->foreground, 0, 0)) continue;
        DWORD bytes = 0;
        if (!ReadFile(session->hostInput, buffer, sizeof(buffer), &bytes, NULL) ||
            bytes == 0) break;
        DWORD offset = 0;
        while (offset < bytes) {
            DWORD written = 0;
            if (!WriteFile(session->input, buffer + offset, bytes - offset, &written, NULL) ||
                written == 0) return 0;
            offset += written;
        }
    }
    return 0;
}

static void CloseTerminalSession(CmdcTerminalSession *session) {
    if (!session || session->pid == 0) return;
    if (session->closed) SetEvent(session->closed);
    if (session->inputThread) CancelSynchronousIo(session->inputThread);
    if (session->outputThread) CancelSynchronousIo(session->outputThread);
    if (session->pseudo) {
        s_ClosePseudoConsole(session->pseudo);
        session->pseudo = NULL;
    }
    if (session->input) {
        CloseHandle(session->input);
        session->input = NULL;
    }
    if (session->output) {
        CloseHandle(session->output);
        session->output = NULL;
    }
    if (session->inputThread) {
        WaitForSingleObject(session->inputThread, INFINITE);
        CloseHandle(session->inputThread);
    }
    if (session->outputThread) {
        WaitForSingleObject(session->outputThread, INFINITE);
        CloseHandle(session->outputThread);
    }
    if (session->hostModesChanged) {
        if (session->hostInput) SetConsoleMode(session->hostInput,
                                                session->hostInputMode);
        if (session->hostOutput) SetConsoleMode(session->hostOutput,
                                                 session->hostOutputMode);
    }
    if (session->process) CloseHandle(session->process);
    if (session->closed) CloseHandle(session->closed);
    ZeroMemory(session, sizeof(*session));
}

static DWORD WINAPI TerminalMonitor(void *argument) {
    CmdcTerminalSession *session = (CmdcTerminalSession *)argument;
    WaitForSingleObject(session->process, INFINITE);
    TerminalLock();
    if (session->pid != 0) CloseTerminalSession(session);
    TerminalUnlock();
    return 0;
}

bool CmdcTerminalCreateProcess(wchar_t *commandLine,
                               HANDLE input, HANDLE output, HANDLE error,
                               bool foreground,
                               const wchar_t *environment,
                               PROCESS_INFORMATION *process) {
    if (!process || !commandLine || !TerminalLoadApi()) return false;
    DWORD inputMode = 0, outputMode = 0;
    if (!GetConsoleMode(input, &inputMode) ||
        !GetConsoleMode(output, &outputMode)) return false;
    DWORD rawInputMode = inputMode;
    DWORD rawOutputMode = outputMode;
    if (foreground) {
        rawInputMode &= ~(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT |
                          ENABLE_PROCESSED_INPUT);
        rawInputMode |= ENABLE_WINDOW_INPUT;
#ifdef ENABLE_VIRTUAL_TERMINAL_INPUT
        rawInputMode |= ENABLE_VIRTUAL_TERMINAL_INPUT;
#endif
        if (!SetConsoleMode(input, rawInputMode)) return false;
#ifdef ENABLE_VIRTUAL_TERMINAL_PROCESSING
        rawOutputMode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;
        if (!SetConsoleMode(output, rawOutputMode)) {
            SetConsoleMode(input, inputMode);
            return false;
        }
#endif
    }

    HANDLE pseudoInput = NULL, hostInput = NULL, pseudoOutput = NULL, hostOutput = NULL;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    if (!CreatePipe(&pseudoInput, &hostInput, &sa, 0) ||
        !CreatePipe(&hostOutput, &pseudoOutput, &sa, 0)) {
        if (pseudoInput) CloseHandle(pseudoInput);
        if (hostInput) CloseHandle(hostInput);
        if (pseudoOutput) CloseHandle(pseudoOutput);
        if (hostOutput) CloseHandle(hostOutput);
        if (foreground) {
            SetConsoleMode(input, inputMode);
            SetConsoleMode(output, outputMode);
        }
        return false;
    }

    CONSOLE_SCREEN_BUFFER_INFO info = {0};
    COORD size = {80, 25};
    if (GetConsoleScreenBufferInfo(output, &info)) {
        size.X = info.srWindow.Right - info.srWindow.Left + 1;
        size.Y = info.srWindow.Bottom - info.srWindow.Top + 1;
        if (size.X < 20) size.X = 20;
        if (size.Y < 5) size.Y = 5;
    }
    CMDC_HPCON pseudo = NULL;
    HRESULT result = s_CreatePseudoConsole(size, pseudoInput, pseudoOutput, 0, &pseudo);
    CloseHandle(pseudoInput);
    CloseHandle(pseudoOutput);
    if (FAILED(result)) {
        CloseHandle(hostInput);
        CloseHandle(hostOutput);
        if (foreground) {
            SetConsoleMode(input, inputMode);
            SetConsoleMode(output, outputMode);
        }
        return false;
    }

    SIZE_T attributeSize = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &attributeSize);
    PPROC_THREAD_ATTRIBUTE_LIST attributes =
        (PPROC_THREAD_ATTRIBUTE_LIST)HeapAlloc(GetProcessHeap(), 0, attributeSize);
    if (!attributes ||
        !InitializeProcThreadAttributeList(attributes, 1, 0, &attributeSize) ||
        !UpdateProcThreadAttribute(attributes, 0,
                                   PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                   pseudo, sizeof(pseudo), NULL, NULL)) {
        if (attributes) HeapFree(GetProcessHeap(), 0, attributes);
        s_ClosePseudoConsole(pseudo);
        CloseHandle(hostInput);
        CloseHandle(hostOutput);
        if (foreground) {
            SetConsoleMode(input, inputMode);
            SetConsoleMode(output, outputMode);
        }
        return false;
    }

    STARTUPINFOEXW startup = {0};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = 0;
    startup.lpAttributeList = attributes;
    BOOL created = CreateProcessW(NULL, commandLine, NULL, NULL, FALSE,
                                  EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                                  (LPWCH)(uintptr_t)environment, NULL,
                                  &startup.StartupInfo, process);
    DeleteProcThreadAttributeList(attributes);
    HeapFree(GetProcessHeap(), 0, attributes);
    if (!created) {
        s_ClosePseudoConsole(pseudo);
        CloseHandle(hostInput);
        CloseHandle(hostOutput);
        if (foreground) {
            SetConsoleMode(input, inputMode);
            SetConsoleMode(output, outputMode);
        }
        return false;
    }

    TerminalLock();
    CmdcTerminalSession *session = FindTerminal(0);
    if (!session) {
        TerminalUnlock();
        TerminateProcess(process->hProcess, 1);
        WaitForSingleObject(process->hProcess, 1000);
        CloseHandle(process->hThread);
        CloseHandle(process->hProcess);
        ZeroMemory(process, sizeof(*process));
        s_ClosePseudoConsole(pseudo);
        CloseHandle(hostInput);
        CloseHandle(hostOutput);
        if (foreground) {
            SetConsoleMode(input, inputMode);
            SetConsoleMode(output, outputMode);
        }
        return false;
    }
    HANDLE closed = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE sessionProcess = NULL;
    if (!closed ||
        !DuplicateHandle(GetCurrentProcess(), process->hProcess,
                         GetCurrentProcess(), &sessionProcess,
                         0, FALSE, DUPLICATE_SAME_ACCESS)) {
        if (closed) CloseHandle(closed);
        if (sessionProcess) CloseHandle(sessionProcess);
        TerminalUnlock();
        TerminateProcess(process->hProcess, 1);
        WaitForSingleObject(process->hProcess, 1000);
        CloseHandle(process->hThread);
        CloseHandle(process->hProcess);
        ZeroMemory(process, sizeof(*process));
        s_ClosePseudoConsole(pseudo);
        CloseHandle(hostInput);
        CloseHandle(hostOutput);
        if (foreground) {
            SetConsoleMode(input, inputMode);
            SetConsoleMode(output, outputMode);
        }
        return false;
    }
    session->pid = process->dwProcessId;
    session->pseudo = pseudo;
    session->input = hostInput;
    session->output = hostOutput;
    session->hostInput = input;
    session->hostOutput = output;
    session->hostError = error;
    session->hostInputMode = inputMode;
    session->hostOutputMode = outputMode;
    session->hostModesChanged = foreground;
    session->closed = closed;
    session->foreground = foreground ? 1 : 0;
    session->process = sessionProcess;
    session->outputThread = CreateThread(NULL, 0, TerminalOutputPump, session, 0, NULL);
    if (foreground) {
        session->inputThread = CreateThread(NULL, 0, TerminalInputPump, session, 0, NULL);
    }
    HANDLE monitor = CreateThread(NULL, 0, TerminalMonitor, session, 0, NULL);
    if (!session->outputThread || (foreground && !session->inputThread) || !monitor) {
        if (monitor) CloseHandle(monitor);
        TerminateProcess(process->hProcess, 1);
        WaitForSingleObject(process->hProcess, 1000);
        CloseTerminalSession(session);
        CloseHandle(process->hThread);
        CloseHandle(process->hProcess);
        ZeroMemory(process, sizeof(*process));
        TerminalUnlock();
        return false;
    }
    CloseHandle(monitor);
    TerminalUnlock();
    return true;
}

void CmdcTerminalForeground(DWORD pid) {
    TerminalLock();
    CmdcTerminalSession *session = FindTerminal(pid);
    if (session) {
        if (!session->hostModesChanged && session->hostInput &&
            session->hostOutput) {
            DWORD rawInput = session->hostInputMode;
            DWORD rawOutput = session->hostOutputMode;
            rawInput &= ~(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT |
                          ENABLE_PROCESSED_INPUT);
            rawInput |= ENABLE_WINDOW_INPUT;
#ifdef ENABLE_VIRTUAL_TERMINAL_INPUT
            rawInput |= ENABLE_VIRTUAL_TERMINAL_INPUT;
#endif
#ifdef ENABLE_VIRTUAL_TERMINAL_PROCESSING
            rawOutput |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;
#endif
            if (SetConsoleMode(session->hostInput, rawInput) &&
                SetConsoleMode(session->hostOutput, rawOutput)) {
                session->hostModesChanged = true;
            } else {
                SetConsoleMode(session->hostInput, session->hostInputMode);
            }
        }
        InterlockedExchange(&session->foreground, 1);
        if (!session->inputThread) {
            session->inputThread = CreateThread(
                NULL, 0, TerminalInputPump, session, 0, NULL);
        }
    }
    TerminalUnlock();
}

void CmdcTerminalBackground(DWORD pid) {
    TerminalLock();
    CmdcTerminalSession *session = FindTerminal(pid);
    if (session) {
        InterlockedExchange(&session->foreground, 0);
        if (session->hostModesChanged) {
            SetConsoleMode(session->hostInput, session->hostInputMode);
            SetConsoleMode(session->hostOutput, session->hostOutputMode);
            session->hostModesChanged = false;
        }
    }
    TerminalUnlock();
}

void CmdcTerminalShutdown(void) {
    TerminalLock();
    for (size_t i = 0; i < _countof(s_Terminals); i++) {
        CloseTerminalSession(&s_Terminals[i]);
    }
    TerminalUnlock();
}
