/*
 * CommandCore (cmdc)
 * Module: cmdc_posix_runtime.c - Platform-neutral POSIX runtime state
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_posix_runtime.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#include <windows.h>
#else
#define _O_RDONLY 0
#endif

typedef struct CmdcPosixVariable {
    wchar_t *name;
    wchar_t *value;
    bool exported;
    bool removed;
} CmdcPosixVariable;

typedef struct CmdcPosixVariableStore {
    CmdcPosixVariable *items;
    size_t count;
    size_t capacity;
    size_t references;
} CmdcPosixVariableStore;

struct CmdcPosixVariables {
    CmdcPosixVariableStore *store;
};

struct CmdcPosixArgv {
    wchar_t **items;
    size_t count;
    size_t capacity;
};

struct CmdcPosixContextSnapshot {
    CmdcPosixVariables *variables;
    CmdcPosixArgv *arguments;
    wchar_t *cwd;
    wchar_t *traps[CMDC_POSIX_TRAP_COUNT];
    bool isPosix;
    bool errexit;
    bool xtrace;
    bool nounset;
    bool pipefail;
    int lastStatus;
};

typedef struct CmdcPosixDescriptorEntry {
    int pendingFd;
    bool modified;
    int savedCrtFd;
    uintptr_t savedWin32Handle;
} CmdcPosixDescriptorEntry;

struct CmdcPosixDescriptors {
    CmdcPosixDescriptorEntry entries[3];
    bool applied;
};

static wchar_t *DuplicateWide(const wchar_t *value) {
    if (!value) return NULL;
    size_t length = wcslen(value);
    if (length >= (size_t)-1 / sizeof(*value)) return NULL;
    wchar_t *copy = (wchar_t *)malloc((length + 1) * sizeof(*copy));
    if (!copy) return NULL;
    for (size_t i = 0; i <= length; i++) copy[i] = value[i];
    return copy;
}

static CmdcPosixVariable *FindVariable(CmdcPosixVariables *variables,
                                       const wchar_t *name) {
    if (!variables || !variables->store || !name) return NULL;
    for (size_t i = 0; i < variables->store->count; i++) {
        CmdcPosixVariable *item = &variables->store->items[i];
        if (wcscmp(item->name, name) == 0) return item;
    }
    return NULL;
}

static const CmdcPosixVariable *FindVariableConst(
    const CmdcPosixVariables *variables, const wchar_t *name) {
    if (!variables || !variables->store || !name) return NULL;
    for (size_t i = 0; i < variables->store->count; i++) {
        const CmdcPosixVariable *item = &variables->store->items[i];
        if (wcscmp(item->name, name) == 0) return item;
    }
    return NULL;
}

static void DestroyVariableStore(CmdcPosixVariableStore *store) {
    if (!store || store->references-- != 1) return;
    for (size_t i = 0; i < store->count; i++) {
        free(store->items[i].name);
        free(store->items[i].value);
    }
    free(store->items);
    free(store);
}

static bool GrowVariableStore(CmdcPosixVariableStore *store, size_t needed) {
    if (needed <= store->capacity) return true;
    size_t capacity = store->capacity ? store->capacity : 8;
    while (capacity < needed) {
        if (capacity > (size_t)-1 / 2) return false;
        capacity *= 2;
    }
    if (capacity > (size_t)-1 / sizeof(*store->items)) return false;
    CmdcPosixVariable *items =
        (CmdcPosixVariable *)realloc(store->items,
                                     capacity * sizeof(*store->items));
    if (!items) return false;
    store->items = items;
    store->capacity = capacity;
    return true;
}

static bool DetachVariables(CmdcPosixVariables *variables) {
    if (!variables || !variables->store) return false;
    CmdcPosixVariableStore *oldStore = variables->store;
    if (oldStore->references == 1) return true;

    CmdcPosixVariableStore *copy =
        (CmdcPosixVariableStore *)calloc(1, sizeof(*copy));
    if (!copy) return false;
    copy->references = 1;
    if (oldStore->count) {
        if (oldStore->count >
            (size_t)-1 / sizeof(*copy->items)) {
            DestroyVariableStore(copy);
            return false;
        }
        copy->items = (CmdcPosixVariable *)calloc(
            oldStore->count, sizeof(*copy->items));
        if (!copy->items) {
            DestroyVariableStore(copy);
            return false;
        }
        copy->capacity = oldStore->count;
    }
    for (size_t i = 0; i < oldStore->count; i++) {
        CmdcPosixVariable *target = &copy->items[copy->count];
        const CmdcPosixVariable *source = &oldStore->items[i];
        target->name = DuplicateWide(source->name);
        target->value = DuplicateWide(source->value);
        if (!target->name || (source->value && !target->value)) {
            free(target->name);
            free(target->value);
            DestroyVariableStore(copy);
            return false;
        }
        target->exported = source->exported;
        target->removed = source->removed;
        copy->count++;
    }
    variables->store = copy;
    DestroyVariableStore(oldStore);
    return true;
}

CmdcPosixVariables *CmdcPosixVariablesCreate(void) {
    CmdcPosixVariables *variables =
        (CmdcPosixVariables *)calloc(1, sizeof(*variables));
    if (!variables) return NULL;
    variables->store =
        (CmdcPosixVariableStore *)calloc(1, sizeof(*variables->store));
    if (!variables->store) {
        free(variables);
        return NULL;
    }
    variables->store->references = 1;
    return variables;
}

void CmdcPosixVariablesDestroy(CmdcPosixVariables *variables) {
    if (!variables) return;
    DestroyVariableStore(variables->store);
    free(variables);
}

CmdcPosixVariables *CmdcPosixVariablesClone(
    const CmdcPosixVariables *variables) {
    if (!variables) return NULL;
    CmdcPosixVariables *copy =
        (CmdcPosixVariables *)calloc(1, sizeof(*copy));
    if (!copy) return NULL;
    copy->store = variables->store;
    copy->store->references++;
    return copy;
}

bool CmdcPosixVariablesSet(CmdcPosixVariables *variables,
                           const wchar_t *name,
                           const wchar_t *value,
                           bool forceExport) {
    if (!variables || !name || !*name || wcschr(name, L'=')) {
        return false;
    }

    if (!DetachVariables(variables)) return false;
    CmdcPosixVariable *item = FindVariable(variables, name);
    wchar_t *newValue = DuplicateWide(value ? value : L"");
    if (!newValue) return false;
    if (!item) {
        if (!GrowVariableStore(variables->store,
                                variables->store->count + 1)) {
            free(newValue);
            return false;
        }
        item = &variables->store->items[variables->store->count++];
        memset(item, 0, sizeof(*item));
        item->name = DuplicateWide(name);
        if (!item->name) {
            variables->store->count--;
            free(newValue);
            return false;
        }
    }
    free(item->value);
    item->value = newValue;
    item->removed = false;
    if (forceExport) item->exported = true;
    return true;
}

const wchar_t *CmdcPosixVariablesGet(const CmdcPosixVariables *variables,
                                     const wchar_t *name) {
    const CmdcPosixVariable *item = FindVariableConst(variables, name);
    return item && !item->removed ? item->value : NULL;
}

bool CmdcPosixVariablesExists(const CmdcPosixVariables *variables,
                              const wchar_t *name) {
    const CmdcPosixVariable *item = FindVariableConst(variables, name);
    return item && !item->removed;
}

bool CmdcPosixVariablesIsTracked(const CmdcPosixVariables *variables,
                                 const wchar_t *name) {
    return FindVariableConst(variables, name) != NULL;
}

bool CmdcPosixVariablesIsExported(const CmdcPosixVariables *variables,
                                  const wchar_t *name) {
    const CmdcPosixVariable *item = FindVariableConst(variables, name);
    return item && !item->removed ? item->exported : false;
}

void CmdcPosixVariablesExport(CmdcPosixVariables *variables,
                              const wchar_t *name) {
    if (!variables || !DetachVariables(variables)) return;
    CmdcPosixVariable *item = FindVariable(variables, name);
    if (item && !item->removed) item->exported = true;
}

void CmdcPosixVariablesUnsetWithExport(CmdcPosixVariables *variables,
                                       const wchar_t *name,
                                       bool exported) {
    if (!variables || !name || !*name || !DetachVariables(variables)) return;
    CmdcPosixVariable *item = FindVariable(variables, name);
    if (!item) {
        if (!GrowVariableStore(variables->store,
                                variables->store->count + 1)) {
            return;
        }
        item = &variables->store->items[variables->store->count++];
        memset(item, 0, sizeof(*item));
        item->name = DuplicateWide(name);
        if (!item->name) {
            variables->store->count--;
            return;
        }
    }
    free(item->value);
    item->value = NULL;
    item->exported = exported;
    item->removed = true;
}

void CmdcPosixVariablesUnset(CmdcPosixVariables *variables,
                             const wchar_t *name) {
    CmdcPosixVariablesUnsetWithExport(variables, name, true);
}

bool CmdcPosixVariablesVisit(const CmdcPosixVariables *variables,
                             CmdcPosixVariableVisit visit,
                             void *context) {
    if (!variables || !visit) return false;
    for (size_t i = 0; i < variables->store->count; i++) {
        const CmdcPosixVariable *item = &variables->store->items[i];
        if (!item->removed &&
            !visit(item->name, item->value, item->exported, context)) {
            return false;
        }
    }
    return true;
}

bool CmdcPosixVariablesVisitOverrides(const CmdcPosixVariables *variables,
                                      CmdcPosixVariableVisit visit,
                                      void *context) {
    if (!variables || !visit) return false;
    for (size_t i = 0; i < variables->store->count; i++) {
        const CmdcPosixVariable *item = &variables->store->items[i];
        if ((item->exported || item->removed) &&
            !visit(item->name, item->removed ? NULL : item->value,
                   true, context)) {
            return false;
        }
    }
    return true;
}

size_t CmdcPosixVariablesSharedCount(const CmdcPosixVariables *variables) {
    return variables && variables->store
        ? variables->store->references
        : 0;
}

CmdcPosixArgv *CmdcPosixArgvCreate(void) {
    return (CmdcPosixArgv *)calloc(1, sizeof(CmdcPosixArgv));
}

void CmdcPosixArgvClear(CmdcPosixArgv *argv) {
    if (!argv) return;
    for (size_t i = 0; i < argv->count; i++) free(argv->items[i]);
    argv->count = 0;
    if (argv->items) argv->items[0] = NULL;
}

void CmdcPosixArgvDestroy(CmdcPosixArgv *argv) {
    if (!argv) return;
    CmdcPosixArgvClear(argv);
    free(argv->items);
    free(argv);
}

static bool GrowArgv(CmdcPosixArgv *argv, size_t needed) {
    if (needed <= argv->capacity) return true;
    size_t capacity = argv->capacity ? argv->capacity : 4;
    while (capacity < needed) {
        if (capacity > (size_t)-1 / 2) return false;
        capacity *= 2;
    }
    if (capacity > (size_t)-1 / sizeof(*argv->items)) return false;
    wchar_t **items = (wchar_t **)realloc(
        argv->items, capacity * sizeof(*argv->items));
    if (!items) return false;
    argv->items = items;
    argv->capacity = capacity;
    return true;
}

bool CmdcPosixArgvPush(CmdcPosixArgv *argv, const wchar_t *value) {
    if (!argv || !value || argv->count == (size_t)-1 ||
        !GrowArgv(argv, argv->count + 2)) {
        return false;
    }
    wchar_t *copy = DuplicateWide(value);
    if (!copy) return false;
    argv->items[argv->count++] = copy;
    argv->items[argv->count] = NULL;
    return true;
}

bool CmdcPosixArgvSet(CmdcPosixArgv *argv, size_t index,
                      const wchar_t *value) {
    if (!argv || !value || index >= argv->count) return false;
    wchar_t *copy = DuplicateWide(value);
    if (!copy) return false;
    free(argv->items[index]);
    argv->items[index] = copy;
    return true;
}

size_t CmdcPosixArgvCount(const CmdcPosixArgv *argv) {
    return argv ? argv->count : 0;
}

size_t CmdcPosixArgvPositionalCount(const CmdcPosixArgv *argv) {
    return argv && argv->count ? argv->count - 1 : 0;
}

const wchar_t *CmdcPosixArgvGet(const CmdcPosixArgv *argv, size_t index) {
    return argv && index < argv->count ? argv->items[index] : NULL;
}

const wchar_t *const *CmdcPosixArgvData(const CmdcPosixArgv *argv) {
    static const wchar_t *const empty[] = {NULL};
    return argv && argv->items ? (const wchar_t *const *)argv->items : empty;
}

CmdcPosixArgv *CmdcPosixArgvClone(const CmdcPosixArgv *argv) {
    if (!argv) return NULL;
    CmdcPosixArgv *copy = CmdcPosixArgvCreate();
    if (!copy) return NULL;
    for (size_t i = 0; i < argv->count; i++) {
        if (!CmdcPosixArgvPush(copy, argv->items[i])) {
            CmdcPosixArgvDestroy(copy);
            return NULL;
        }
    }
    return copy;
}

bool CmdcPosixArgvShiftPositional(CmdcPosixArgv *argv, size_t count) {
    if (!argv || argv->count == 0 ||
        count > argv->count - 1) {
        return false;
    }
    if (count == 0) return true;
    for (size_t i = 1; i <= count; i++) free(argv->items[i]);
    for (size_t i = 1; i + count < argv->count; i++) {
        argv->items[i] = argv->items[i + count];
    }
    argv->count -= count;
    argv->items[argv->count] = NULL;
    return true;
}

bool CmdcPosixArgvJoin(const CmdcPosixArgv *argv, size_t first,
                       const wchar_t *separator, wchar_t *output,
                       size_t outputSize) {
    if (!argv || !separator || !output || outputSize == 0 ||
        first > argv->count) {
        return false;
    }
    size_t position = 0;
    output[0] = L'\0';
    for (size_t i = first; i < argv->count; i++) {
        const wchar_t *parts[2] = {
            i == first ? L"" : separator,
            argv->items[i]
        };
        for (size_t part = 0; part < 2; part++) {
            size_t length = wcslen(parts[part]);
            if (length >= outputSize - position) {
                output[0] = L'\0';
                return false;
            }
            for (size_t j = 0; j < length; j++) {
                output[position++] = parts[part][j];
            }
        }
    }
    output[position] = L'\0';
    return true;
}

bool CmdcPosixArgvToCommandLine(const CmdcPosixArgv *argv,
                                wchar_t *output, size_t outputSize) {
    if (!argv || !output || outputSize == 0) return false;
    size_t position = 0;
    output[0] = L'\0';
    for (size_t i = 0; i < argv->count; i++) {
        if (i != 0) {
            if (position + 1 >= outputSize) return false;
            output[position++] = L' ';
        }
        const wchar_t *word = argv->items[i];
        bool quoted = !*word || wcspbrk(word, L" \t\r\n\"\\") != NULL;
        if (quoted && position + 1 >= outputSize) return false;
        if (quoted) output[position++] = L'\"';
        for (const wchar_t *p = word; *p;) {
            if (*p == L'\\') {
                size_t slashes = 0;
                while (p[slashes] == L'\\') slashes++;
                size_t emitted = (p[slashes] == L'\"' ||
                                  (p[slashes] == L'\0' && quoted))
                                     ? slashes * 2
                                     : slashes;
                if (p[slashes] == L'\"') emitted++;
                if (position + emitted >= outputSize) return false;
                for (size_t n = 0; n < emitted; n++) {
                    output[position++] = L'\\';
                }
                p += slashes;
                continue;
            }
            if (position + 1 >= outputSize) return false;
            output[position++] = *p++;
        }
        if (quoted) {
            if (position + 1 >= outputSize) return false;
            output[position++] = L'\"';
        }
    }
    output[position] = L'\0';
    return true;
}

CmdcPosixArgv *CmdcPosixArgvFromCommandLine(const wchar_t *commandLine) {
    if (!commandLine) return NULL;
    CmdcPosixArgv *argv = CmdcPosixArgvCreate();
    if (!argv) return NULL;
    size_t capacity = wcslen(commandLine) + 1;
    wchar_t *token = (wchar_t *)malloc(capacity * sizeof(*token));
    if (!token) {
        CmdcPosixArgvDestroy(argv);
        return NULL;
    }

    const wchar_t *p = commandLine;
    while (*p) {
        while (*p == L' ' || *p == L'\t' || *p == L'\r' || *p == L'\n') p++;
        if (!*p) break;

        size_t length = 0;
        bool started = false;
        wchar_t quote = L'\0';
        while (*p && (quote != L'\0' ||
                      (*p != L' ' && *p != L'\t' &&
                       *p != L'\r' && *p != L'\n'))) {
            if (*p == L'\\' && quote != L'\'') {
                size_t slashes = 0;
                while (p[slashes] == L'\\') slashes++;
                const wchar_t next = p[slashes];
                bool special = (next != L'\0' &&
                                (iswspace(next) ||
                                 wcschr(L"'\"$`;&|()<>?*[]{}#~\\", next)
                                     != NULL));
                if (special && next == L'\"') {
                    for (size_t n = 0; n < slashes / 2; n++) {
                        token[length++] = L'\\';
                    }
                    if ((slashes & 1) != 0) {
                        token[length++] = L'\"';
                        p += slashes + 1;
                        started = true;
                        continue;
                    }
                    p += slashes;
                    started = true;
                    continue;
                } else if (special && next != L'\0') {
                    token[length++] = next;
                    p += slashes + 1;
                    started = true;
                    continue;
                }
                for (size_t n = 0; n < slashes; n++) {
                    token[length++] = L'\\';
                }
                p += slashes;
                started = true;
                continue;
            }
            if (*p == L'\"' || *p == L'\'') {
                if (quote == L'\0') {
                    quote = *p++;
                    started = true;
                    continue;
                }
                if (quote == *p) {
                    quote = L'\0';
                    p++;
                    started = true;
                    continue;
                }
            }
            token[length++] = *p++;
            started = true;
        }
        token[length] = L'\0';
        if (quote != L'\0' || !started || !CmdcPosixArgvPush(argv, token)) {
            free(token);
            CmdcPosixArgvDestroy(argv);
            return NULL;
        }
    }

    free(token);
    return argv;
}

static int DescriptorFileNumber(const FILE *stream) {
#ifdef _WIN32
    return _fileno((FILE *)stream);
#else
    (void)stream;
    return -1;
#endif
}

static FILE *DescriptorStream(int shellFd) {
#ifdef _WIN32
    if (shellFd == 0) return stdin;
    if (shellFd == 1) return stdout;
    if (shellFd == 2) return stderr;
#else
    (void)shellFd;
#endif
    return NULL;
}

static void CloseDescriptor(int *fd) {
#ifdef _WIN32
    if (*fd >= 0) {
        _close(*fd);
    }
#endif
    *fd = -1;
}

CmdcPosixDescriptors *CmdcPosixDescriptorsCreate(void) {
    CmdcPosixDescriptors *descriptors =
        (CmdcPosixDescriptors *)calloc(1, sizeof(*descriptors));
    if (!descriptors) return NULL;
    for (size_t i = 0; i < 3; i++) {
        descriptors->entries[i].pendingFd = -1;
        descriptors->entries[i].savedCrtFd = -1;
#ifdef _WIN32
        static const DWORD ids[3] = {
            STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE
        };
        descriptors->entries[i].savedWin32Handle =
            (uintptr_t)GetStdHandle(ids[i]);
#else
        descriptors->entries[i].savedWin32Handle = 0;
#endif
    }
    return descriptors;
}

void CmdcPosixDescriptorsDestroy(CmdcPosixDescriptors *descriptors) {
    if (!descriptors) return;
    (void)CmdcPosixDescriptorsRestore(descriptors);
    for (size_t i = 0; i < 3; i++) {
        CloseDescriptor(&descriptors->entries[i].pendingFd);
        CloseDescriptor(&descriptors->entries[i].savedCrtFd);
    }
    free(descriptors);
}

bool CmdcPosixDescriptorsRedirectFile(CmdcPosixDescriptors *descriptors,
                                      int shellFd,
                                      const wchar_t *path,
                                      bool append) {
#ifndef _WIN32
    (void)descriptors; (void)shellFd; (void)path; (void)append;
    return false;
#else
    if (!descriptors || descriptors->applied || !path || shellFd < 0 ||
        shellFd > 2) {
        return false;
    }
    int fd = -1;
    int flags = shellFd == 0
                    ? (_O_RDONLY | _O_TEXT)
                    : (_O_WRONLY | _O_CREAT | _O_TEXT |
                       (append ? _O_APPEND : _O_TRUNC));
    int result = shellFd == 0
                     ? _wsopen_s(&fd, path, flags, _SH_DENYNO, 0)
                     : _wsopen_s(&fd, path, flags, _SH_DENYNO,
                                 _S_IREAD | _S_IWRITE);
    if (result != 0 || fd < 0) return false;
    CmdcPosixDescriptorEntry *entry = &descriptors->entries[shellFd];
    CloseDescriptor(&entry->pendingFd);
    entry->pendingFd = fd;
    entry->modified = true;
    return true;
#endif
}

bool CmdcPosixDescriptorsDuplicate(CmdcPosixDescriptors *descriptors,
                                   int destinationFd,
                                   int sourceFd) {
#ifndef _WIN32
    (void)descriptors; (void)destinationFd; (void)sourceFd;
    return false;
#else
    if (!descriptors || descriptors->applied ||
        destinationFd < 0 || destinationFd > 2 ||
        sourceFd < 0 || sourceFd > 2) {
        return false;
    }
    CmdcPosixDescriptorEntry *source =
        &descriptors->entries[sourceFd];
    int sourceCrtFd = source->pendingFd >= 0
                          ? source->pendingFd
                          : DescriptorFileNumber(DescriptorStream(sourceFd));
    int duplicate = _dup(sourceCrtFd);
    if (duplicate < 0) return false;
    CmdcPosixDescriptorEntry *destination =
        &descriptors->entries[destinationFd];
    CloseDescriptor(&destination->pendingFd);
    destination->pendingFd = duplicate;
    destination->modified = true;
    return true;
#endif
}

bool CmdcPosixDescriptorsAttachWin32(CmdcPosixDescriptors *descriptors,
                                     int shellFd,
                                     uintptr_t win32Handle) {
#ifndef _WIN32
    (void)descriptors; (void)shellFd; (void)win32Handle;
    return false;
#else
    HANDLE source = (HANDLE)win32Handle;
    if (!descriptors || descriptors->applied || shellFd < 0 || shellFd > 2 ||
        !source || source == INVALID_HANDLE_VALUE) {
        return false;
    }
    HANDLE duplicate = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), source, GetCurrentProcess(),
                         &duplicate, 0, TRUE, DUPLICATE_SAME_ACCESS)) {
        return false;
    }
    int flags = shellFd == 0 ? _O_RDONLY : _O_WRONLY;
    int fd = _open_osfhandle((intptr_t)duplicate, flags);
    if (fd < 0) {
        CloseHandle(duplicate);
        return false;
    }
    CmdcPosixDescriptorEntry *entry = &descriptors->entries[shellFd];
    CloseDescriptor(&entry->pendingFd);
    entry->pendingFd = fd;
    entry->modified = true;
    return true;
#endif
}

int CmdcPosixDescriptorsCrtFd(const CmdcPosixDescriptors *descriptors,
                              int shellFd) {
    if (!descriptors || shellFd < 0 || shellFd > 2) return -1;
    const CmdcPosixDescriptorEntry *entry = &descriptors->entries[shellFd];
    return entry->pendingFd >= 0 ? entry->pendingFd
                                 : DescriptorFileNumber(DescriptorStream(shellFd));
}

uintptr_t CmdcPosixDescriptorsWin32Handle(
    const CmdcPosixDescriptors *descriptors, int shellFd) {
#ifdef _WIN32
    static const DWORD ids[3] = {
        STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE
    };
    if (!descriptors || shellFd < 0 || shellFd > 2) return 0;
    const CmdcPosixDescriptorEntry *entry =
        &descriptors->entries[shellFd];
    if (entry->pendingFd >= 0) {
        intptr_t handle = _get_osfhandle(entry->pendingFd);
        return handle >= 0 ? (uintptr_t)handle : 0;
    }
    return (uintptr_t)GetStdHandle(ids[shellFd]);
#else
    (void)descriptors; (void)shellFd;
    return 0;
#endif
}

bool CmdcPosixDescriptorsApply(CmdcPosixDescriptors *descriptors) {
#ifndef _WIN32
    (void)descriptors;
    return false;
#else
    static const DWORD ids[3] = {
        STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE
    };
    if (!descriptors || descriptors->applied) return false;
    for (int fd = 0; fd < 3; fd++) {
        CmdcPosixDescriptorEntry *entry = &descriptors->entries[fd];
        entry->savedCrtFd = _dup(DescriptorFileNumber(DescriptorStream(fd)));
        entry->savedWin32Handle = (uintptr_t)GetStdHandle(ids[fd]);
    }

    for (int fd = 0; fd < 3; fd++) {
        CmdcPosixDescriptorEntry *entry = &descriptors->entries[fd];
        if (!entry->modified) continue;
        FILE *stream = DescriptorStream(fd);
        fflush(stream);
        if (entry->savedCrtFd < 0 ||
            _dup2(entry->pendingFd, DescriptorFileNumber(stream)) != 0) {
            descriptors->applied = true;
            (void)CmdcPosixDescriptorsRestore(descriptors);
            return false;
        }
        intptr_t handle = _get_osfhandle(DescriptorFileNumber(stream));
        SetHandleInformation((HANDLE)handle, HANDLE_FLAG_INHERIT,
                            HANDLE_FLAG_INHERIT);
        SetStdHandle(ids[fd], (HANDLE)handle);
        clearerr(stream);
        CloseDescriptor(&entry->pendingFd);
    }
    descriptors->applied = true;
    return true;
#endif
}

bool CmdcPosixDescriptorsRestore(CmdcPosixDescriptors *descriptors) {
#ifndef _WIN32
    (void)descriptors;
    return true;
#else
    static const DWORD ids[3] = {
        STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE
    };
    if (!descriptors || !descriptors->applied) return true;
    bool restored = true;
    for (int fd = 2; fd >= 0; fd--) {
        CmdcPosixDescriptorEntry *entry = &descriptors->entries[fd];
        if (!entry->modified) continue;
        FILE *stream = DescriptorStream(fd);
        fflush(stream);
        if (entry->savedCrtFd < 0 ||
            _dup2(entry->savedCrtFd, DescriptorFileNumber(stream)) != 0) {
            restored = false;
            continue;
        }
        intptr_t handle = _get_osfhandle(DescriptorFileNumber(stream));
        if (handle < 0) {
            handle = (intptr_t)entry->savedWin32Handle;
        }
        SetStdHandle(ids[fd], (HANDLE)handle);
        clearerr(stream);
    }
    for (size_t i = 0; i < 3; i++) {
        CloseDescriptor(&descriptors->entries[i].savedCrtFd);
        descriptors->entries[i].modified = false;
    }
    descriptors->applied = false;
    return restored;
#endif
}

CmdcPosixContext *CmdcPosixContextCreate(const wchar_t *commandName) {
    CmdcPosixContext *context =
        (CmdcPosixContext *)calloc(1, sizeof(CmdcPosixContext));
    if (!context) return NULL;
    context->variables = CmdcPosixVariablesCreate();
    context->arguments = CmdcPosixArgvCreate();
    if (!context->variables || !context->arguments) {
        CmdcPosixContextDestroy(context);
        return NULL;
    }
    if (commandName && !CmdcPosixArgvPush(context->arguments, commandName)) {
        CmdcPosixContextDestroy(context);
        return NULL;
    }
    return context;
}

void CmdcPosixContextDestroy(CmdcPosixContext *context) {
    if (!context) return;
    CmdcPosixVariablesDestroy(context->variables);
    CmdcPosixArgvDestroy(context->arguments);
    free(context->cwd);
    for (size_t i = 0; i < CMDC_POSIX_TRAP_COUNT; i++) {
        free(context->traps[i]);
    }
    free(context);
}

bool CmdcPosixContextSetCwd(CmdcPosixContext *context,
                            const wchar_t *cwd) {
    if (!context) return false;
    wchar_t *copy = cwd ? DuplicateWide(cwd) : NULL;
    if (cwd && !copy) return false;
    free(context->cwd);
    context->cwd = copy;
    return true;
}

const wchar_t *CmdcPosixContextGetCwd(const CmdcPosixContext *context) {
    return context ? context->cwd : NULL;
}

bool CmdcPosixContextSetTrap(CmdcPosixContext *context,
                             CmdcPosixTrap trap,
                             const wchar_t *command) {
    if (!context || (int)trap < 0 || trap >= CMDC_POSIX_TRAP_COUNT) {
        return false;
    }
    wchar_t *copy = command && *command ? DuplicateWide(command) : NULL;
    if (command && *command && !copy) return false;
    free(context->traps[trap]);
    context->traps[trap] = copy;
    return true;
}

const wchar_t *CmdcPosixContextGetTrap(const CmdcPosixContext *context,
                                        CmdcPosixTrap trap) {
    if (!context || (int)trap < 0 || trap >= CMDC_POSIX_TRAP_COUNT) {
        return NULL;
    }
    return context->traps[trap];
}

CmdcPosixContextSnapshot *CmdcPosixContextSave(
    const CmdcPosixContext *context) {
    if (!context) return NULL;
    CmdcPosixContextSnapshot *snapshot =
        (CmdcPosixContextSnapshot *)calloc(1, sizeof(*snapshot));
    if (!snapshot) return NULL;
    snapshot->variables = CmdcPosixVariablesClone(context->variables);
    snapshot->arguments = CmdcPosixArgvClone(context->arguments);
    snapshot->cwd = DuplicateWide(context->cwd);
    for (size_t i = 0; i < CMDC_POSIX_TRAP_COUNT; i++) {
        snapshot->traps[i] = DuplicateWide(context->traps[i]);
    }
    bool stringsCopied =
        (!context->cwd || snapshot->cwd) &&
        ((!context->traps[CMDC_POSIX_TRAP_EXIT] ||
          snapshot->traps[CMDC_POSIX_TRAP_EXIT])) &&
        ((!context->traps[CMDC_POSIX_TRAP_INT] ||
          snapshot->traps[CMDC_POSIX_TRAP_INT])) &&
        ((!context->traps[CMDC_POSIX_TRAP_ERR] ||
          snapshot->traps[CMDC_POSIX_TRAP_ERR]));
    if (!snapshot->variables || !snapshot->arguments || !stringsCopied) {
        CmdcPosixContextSnapshotDestroy(snapshot);
        return NULL;
    }
    snapshot->isPosix = context->isPosix;
    snapshot->errexit = context->errexit;
    snapshot->xtrace = context->xtrace;
    snapshot->nounset = context->nounset;
    snapshot->pipefail = context->pipefail;
    snapshot->lastStatus = context->lastStatus;
    return snapshot;
}

bool CmdcPosixContextRestore(CmdcPosixContext *context,
                             const CmdcPosixContextSnapshot *snapshot) {
    if (!context || !snapshot) return false;
    CmdcPosixVariables *variables =
        CmdcPosixVariablesClone(snapshot->variables);
    CmdcPosixArgv *arguments = CmdcPosixArgvClone(snapshot->arguments);
    wchar_t *cwd = DuplicateWide(snapshot->cwd);
    wchar_t *traps[CMDC_POSIX_TRAP_COUNT] = {NULL};
    bool stringsCopied = (!snapshot->cwd || cwd);
    for (size_t i = 0; stringsCopied && i < CMDC_POSIX_TRAP_COUNT; i++) {
        traps[i] = DuplicateWide(snapshot->traps[i]);
        stringsCopied = !snapshot->traps[i] || traps[i];
    }
    if (!variables || !arguments || !stringsCopied) {
        CmdcPosixVariablesDestroy(variables);
        CmdcPosixArgvDestroy(arguments);
        free(cwd);
        for (size_t i = 0; i < CMDC_POSIX_TRAP_COUNT; i++) free(traps[i]);
        return false;
    }
    CmdcPosixVariablesDestroy(context->variables);
    CmdcPosixArgvDestroy(context->arguments);
    context->variables = variables;
    context->arguments = arguments;
    free(context->cwd);
    for (size_t i = 0; i < CMDC_POSIX_TRAP_COUNT; i++) {
        free(context->traps[i]);
    }
    context->cwd = cwd;
    for (size_t i = 0; i < CMDC_POSIX_TRAP_COUNT; i++) {
        context->traps[i] = traps[i];
    }
    context->isPosix = snapshot->isPosix;
    context->errexit = snapshot->errexit;
    context->xtrace = snapshot->xtrace;
    context->nounset = snapshot->nounset;
    context->pipefail = snapshot->pipefail;
    context->lastStatus = snapshot->lastStatus;
    return true;
}

void CmdcPosixContextSnapshotDestroy(CmdcPosixContextSnapshot *snapshot) {
    if (!snapshot) return;
    CmdcPosixVariablesDestroy(snapshot->variables);
    CmdcPosixArgvDestroy(snapshot->arguments);
    free(snapshot->cwd);
    for (size_t i = 0; i < CMDC_POSIX_TRAP_COUNT; i++) {
        free(snapshot->traps[i]);
    }
    free(snapshot);
}
