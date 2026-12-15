/*
 * CommandCore (cmdc)
 * Module: cmdc_text_filters.c - Text Processing, Stream Filtering & Formatting Builtins
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_text_filters.h"
#include "cmdc_core_utils.h"
#include "cmdc_script_engine.h"
#include <conio.h>

int Builtin_Type(wchar_t *filename) {
    if (filename && (_wcsicmp(TrimWhitespace(filename), L"/?") == 0 || _wcsicmp(TrimWhitespace(filename), L"-h") == 0 ||
                     _wcsicmp(TrimWhitespace(filename), L"--help") == 0)) {
        wprintf(L"Displays the contents of a text file or files.\n\nTYPE [drive:][path]filename[ ...]\n");
        return 0;
    }
    if (!filename || !*TrimWhitespace(filename)) {
        if (_isatty(_fileno(stdin))) {
            wprintf(L"The syntax of the command is incorrect.\n");
            return 1;
        }
        char buf[8192];
        size_t n;
        while (!g_Interrupted && (n = fread(buf, 1, sizeof(buf), stdin)) > 0) {
            if (fwrite(buf, 1, n, stdout) < n) return 1;
        }
        return 0;
    }

    wchar_t *cursor = filename;
    wchar_t token[MAX_PATH_LEN];
    wchar_t matchedFiles[64][MAX_PATH_LEN];
    int totalCount = 0;
    int status = 0;

    while (ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
        EnsureExtendedPathPrefix(token, MAX_PATH_LEN);
        if (wcspbrk(token, L"*?") != NULL) {
            WIN32_FIND_DATAW fd;
            HANDLE hFind = FindFirstFileW(token, &fd);
            if (hFind != INVALID_HANDLE_VALUE) {
                wchar_t dirPart[MAX_PATH_LEN] = {0};
                const wchar_t *lastSlash = wcsrchr(token, L'\\');
                const wchar_t *fwdSlash = wcsrchr(token, L'/');
                if (fwdSlash > lastSlash) lastSlash = fwdSlash;
                if (lastSlash) {
                    wcsncpy_s(dirPart, _countof(dirPart), token, (size_t)(lastSlash - token + 1));
                }
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    if (totalCount < 64) {
                        if (swprintf_s(matchedFiles[totalCount], MAX_PATH_LEN, L"%s%s", dirPart, fd.cFileName) >= 0) {
                            totalCount++;
                        }
                    }
                } while (FindNextFileW(hFind, &fd));
                FindClose(hFind);
            } else {
                wprintf(L"The system cannot find the file specified.\n");
                status = 1;
            }
        } else {
            bool isDevPath = (wcsncmp(token, L"\\\\.\\", 4) == 0 || wcsncmp(token, L"\\\\?\\", 4) == 0);
            DWORD attr = isDevPath ? 0 : GetFileAttributesW(token);
            if (isDevPath || (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY))) {
                if (totalCount < 64) {
                    wcscpy_s(matchedFiles[totalCount], MAX_PATH_LEN, token);
                    totalCount++;
                }
            } else {
                wprintf(L"The system cannot find the file specified.\n");
                status = 1;
            }
        }
    }

    if (totalCount == 0 && status == 0) {
        wprintf(L"The syntax of the command is incorrect.\n");
        return 1;
    }

    for (int i = 0; i < totalCount; i++) {
        if (totalCount > 1) {
            wprintf(L"\n%s\n\n", matchedFiles[i]);
            fflush(stdout);
        }
        FILE *f = NULL;
        if (_wfopen_s(&f, matchedFiles[i], L"rb") != 0 || !f) {
            wprintf(L"The system cannot find the file specified.\n");
            status = 1;
            continue;
        }
        char buf[8192];
        size_t n;
        while (!g_Interrupted && (n = fread(buf, 1, sizeof(buf), f)) > 0) {
            fwrite(buf, 1, n, stdout);
        }
        fclose(f);
        if (g_Interrupted) break;
    }

    return status;
}

typedef struct {
    bool tail;
    bool bytes;
    bool quiet;
    bool verbose;
    bool fromStart;
    bool excludeLast;
    unsigned long long count;
} HeadTailOpts;

static bool ParseHeadTailCount(const wchar_t *text, HeadTailOpts *o) {
    bool plus = (*text == L'+');
    bool minus = (*text == L'-');
    if (plus || minus) text++;
    if (!ParseUnsignedCount(text, &o->count)) return false;
    o->fromStart = plus;
    o->excludeLast = !o->tail && minus;
    return true;
}

static int HeadTailWriteRaw(const void *data, size_t n) {
    fflush(stdout);
    const unsigned char *p = (const unsigned char *)data;
    while (n > 0) {
        unsigned int chunk = n > 65536 ? 65536u : (unsigned int)n;
        int w = _write(_fileno(stdout), p, chunk);
        if (w <= 0) return 1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int HeadTailLines(FILE *file, const HeadTailOpts *o) {
    wchar_t *line = NULL;
    size_t capacity = 0;
    int result = 0;
    int lineStatus = 0;

    if (o->fromStart) {
        unsigned long long lineNo = 0;
        unsigned long long first = o->count > 0 ? o->count : 1;
        while (!g_Interrupted && (lineStatus = ReadWideLine(file, &line, &capacity)) > 0) {
            lineNo++;
            if (lineNo >= first && fputws(line, stdout) == WEOF) {
                result = 1;
                break;
            }
        }
        if (lineStatus < 0 || ferror(file)) result = 1;
    } else if (o->tail) {
        /* Sliding window of the last `count` lines, kept in a compacting array. */
        if (o->count == 0) return 0;
        wchar_t **items = NULL;
        size_t n = 0, start = 0, cap = 0;
        while (!g_Interrupted && (lineStatus = ReadWideLine(file, &line, &capacity)) > 0) {
            if (n == cap) {
                if (start > 0) {
                    memmove(items, items + start, (n - start) * sizeof(wchar_t *));
                    n -= start;
                    start = 0;
                }
                if (n == cap) {
                    size_t newCap = cap ? cap * 2 : 64;
                    wchar_t **grown = realloc(items, newCap * sizeof(wchar_t *));
                    if (!grown) {
                        result = 1;
                        break;
                    }
                    items = grown;
                    cap = newCap;
                }
            }
            items[n] = _wcsdup(line);
            if (!items[n]) {
                result = 1;
                break;
            }
            n++;
            if ((unsigned long long)(n - start) > o->count) {
                free(items[start]);
                items[start++] = NULL;
            }
        }
        if (lineStatus < 0 || ferror(file)) result = 1;
        for (size_t i = start; i < n && !result; i++) {
            if (fputws(items[i], stdout) == WEOF) result = 1;
        }
        for (size_t i = start; i < n; i++) free(items[i]);
        free(items);
    } else if (o->excludeLast && o->count > 0) {
        if (o->count > (unsigned long long)SIZE_MAX / sizeof(wchar_t *) ||
            o->count > (unsigned long long)(64 * 1024 * 1024)) {
            result = 1;
            free(line);
            return result;
        }
        wchar_t **queue = calloc((size_t)o->count, sizeof(wchar_t *));
        size_t at = 0;
        unsigned long long held = 0;
        if (!queue) result = 1;
        while (!result && !g_Interrupted && (lineStatus = ReadWideLine(file, &line, &capacity)) > 0) {
            wchar_t *copy = _wcsdup(line);
            if (!copy) {
                result = 1;
                break;
            }
            if (held == o->count) {
                if (fputws(queue[at], stdout) == WEOF) result = 1;
                free(queue[at]);
            } else {
                held++;
            }
            queue[at] = copy;
            at = (at + 1) % (size_t)o->count;
        }
        for (size_t i = 0; i < (size_t)o->count; i++) free(queue[i]);
        free(queue);
        if (lineStatus < 0 || ferror(file)) result = 1;
    } else {
        unsigned long long emitted = 0;
        while (!g_Interrupted && !result && (lineStatus = ReadWideLine(file, &line, &capacity)) > 0) {
            if (emitted >= o->count) break;
            if (fputws(line, stdout) == WEOF) {
                result = 1;
                break;
            }
            emitted++;
        }
        if (lineStatus < 0 || ferror(file)) result = 1;
    }

    free(line);
    return result;
}

static int HeadTailBytesFd(int fd, const HeadTailOpts *o) {
    unsigned char buf[8192];
    if (o->fromStart) {
        unsigned long long skip = o->count > 0 ? o->count - 1 : 0;
        int n;
        while (skip > 0 && (n = _read(fd, buf, skip < sizeof(buf) ? (unsigned int)skip : (unsigned int)sizeof(buf))) > 0)
            skip -= (unsigned long long)n;
        if (skip > 0 && ferror(stdin)) return 1;
        while ((n = _read(fd, buf, sizeof(buf))) > 0) {
            if (HeadTailWriteRaw(buf, (size_t)n) != 0) return 1;
        }
        return n < 0 ? 1 : 0;
    }
    if (o->excludeLast && o->count > 0) {
        if (o->count > SIZE_MAX || o->count > (unsigned long long)(256 * 1024 * 1024)) return 1;
        unsigned char *ring = malloc((size_t)o->count);
        if (!ring) return 1;
        unsigned long long held = 0;
        size_t at = 0;
        int n, result = 0;
        while ((n = _read(fd, buf, sizeof(buf))) > 0) {
            for (int i = 0; i < n; i++) {
                if (held == o->count && !result) {
                    if (HeadTailWriteRaw(ring + at, 1) != 0) result = 1;
                } else if (held < o->count) {
                    held++;
                }
                ring[at] = buf[i];
                at = (at + 1) % (size_t)o->count;
            }
        }
        free(ring);
        return result || n < 0 ? 1 : 0;
    }
    if (!o->tail) {
        unsigned long long remaining = o->count;
        while (remaining > 0 && !g_Interrupted) {
            unsigned int want = remaining < sizeof(buf) ? (unsigned int)remaining : (unsigned int)sizeof(buf);
            int n = _read(fd, buf, want);
            if (n < 0) return 1;
            if (n == 0) break;
            if (HeadTailWriteRaw(buf, (size_t)n) != 0) return 1;
            remaining -= (unsigned long long)n;
        }
        return 0;
    }

    if (o->count == 0) return 0;
    if (o->count > (unsigned long long)SIZE_MAX || o->count > (unsigned long long)(256 * 1024 * 1024)) {
        return 1;
    }
    unsigned char *ring = malloc((size_t)o->count);
    if (!ring) return 1;
    unsigned long long total = 0;
    int n = 0;
    int result = 0;
    while (!g_Interrupted && (n = _read(fd, buf, sizeof(buf))) > 0) {
        for (int i = 0; i < n; i++) {
            ring[total % o->count] = buf[i];
            total++;
        }
    }
    if (n < 0) result = 1;

    unsigned long long avail = total < o->count ? total : o->count;
    unsigned long long start = total < o->count ? 0 : total % o->count;
    unsigned long long untilEnd = o->count - start;
    unsigned long long first = avail < untilEnd ? avail : untilEnd;
    if (!result && first > 0 && HeadTailWriteRaw(ring + start, (size_t)first) != 0) result = 1;
    if (!result && avail > first && HeadTailWriteRaw(ring, (size_t)(avail - first)) != 0) result = 1;
    free(ring);
    return result;
}

static int HeadTailFile(const wchar_t *name, const HeadTailOpts *o) {
    bool isStdin = (wcscmp(name, L"-") == 0);
    if (o->bytes) {
        int fd = _fileno(stdin);
        bool closeFd = false;
        if (!isStdin) {
            fd = _wopen(name, _O_RDONLY | _O_BINARY);
            if (fd < 0) {
                wprintf(L"Could not open %s.\n", name);
                return 1;
            }
            closeFd = true;
        }
        int prevMode = isStdin ? _setmode(fd, _O_BINARY) : -1;
        int r = HeadTailBytesFd(fd, o);
        if (prevMode != -1) _setmode(fd, prevMode);
        if (closeFd) _close(fd);
        return r;
    }

    FILE *file = stdin;
    if (!isStdin) {
        if (_wfopen_s(&file, name, L"rt, ccs=UTF-8") != 0 || !file) {
            wprintf(L"Could not open %s.\n", name);
            return 1;
        }
    }
    int r = HeadTailLines(file, o);
    if (!isStdin) fclose(file);
    return r;
}

int Builtin_HeadTail(wchar_t *args, bool tail) {
    HeadTailOpts o = {0};
    o.tail = tail;
    o.count = 10;
    wchar_t **files = NULL;
    size_t nFiles = 0, fileCap = 0;
    bool endOfOptions = false;
    bool usageError = false;
    int status = 0;
    wchar_t *cursor = args;
    wchar_t tok[MAX_PATH_LEN];

    while (!usageError && ReadPathToken(&cursor, tok, MAX_PATH_LEN)) {
        if (!endOfOptions && wcscmp(tok, L"--") == 0) {
            endOfOptions = true;
            continue;
        }
        if (!endOfOptions && tok[0] == L'-' && tok[1] != L'\0') {
            if (wcscmp(tok, L"-q") == 0 || _wcsicmp(tok, L"--quiet") == 0 || _wcsicmp(tok, L"--silent") == 0) {
                o.quiet = true;
                o.verbose = false;
            } else if (wcscmp(tok, L"-v") == 0 || _wcsicmp(tok, L"--verbose") == 0) {
                o.verbose = true;
                o.quiet = false;
            } else if (wcscmp(tok, L"-n") == 0 || wcscmp(tok, L"-c") == 0) {
                wchar_t num[64];
                if (!ReadPathToken(&cursor, num, _countof(num)) || !ParseHeadTailCount(num, &o)) usageError = true;
                o.bytes = (tok[1] == L'c');
            } else if ((tok[1] == L'n' || tok[1] == L'c') && tok[2] != L'\0') {
                if (!ParseHeadTailCount(tok + 2, &o)) usageError = true;
                o.bytes = (tok[1] == L'c');
            } else if (_wcsnicmp(tok, L"--lines=", 8) == 0) {
                if (!ParseHeadTailCount(tok + 8, &o)) usageError = true;
                o.bytes = false;
            } else if (_wcsnicmp(tok, L"--bytes=", 8) == 0) {
                if (!ParseHeadTailCount(tok + 8, &o)) usageError = true;
                o.bytes = true;
            } else if (iswdigit(tok[1])) {
                if (!ParseHeadTailCount(tok + 1, &o)) usageError = true;
                o.bytes = false;
            } else {
                usageError = true;
            }
            continue;
        }
        if (nFiles == fileCap) {
            size_t newCap = fileCap ? fileCap * 2 : 8;
            wchar_t **grown = realloc(files, newCap * sizeof(wchar_t *));
            if (!grown) {
                usageError = true;
                break;
            }
            files = grown;
            fileCap = newCap;
        }
        files[nFiles] = _wcsdup(tok);
        if (!files[nFiles]) {
            usageError = true;
            break;
        }
        nFiles++;
    }

    if (!usageError && nFiles == 0) {
        if (_isatty(_fileno(stdin))) usageError = true;
        else {
            files = malloc(sizeof(wchar_t *));
            if (!files) usageError = true;
            else {
                files[0] = _wcsdup(L"-");
                nFiles = files[0] ? 1 : 0;
                if (nFiles == 0) usageError = true;
            }
        }
    }

    if (!usageError) {
        bool headers = !o.quiet && (o.verbose || nFiles > 1);
        for (size_t i = 0; i < nFiles && !g_Interrupted; i++) {
            if (headers) {
                if (i > 0) wprintf(L"\n");
                wprintf(L"==> %s <==\n", wcscmp(files[i], L"-") == 0 ? L"standard input" : files[i]);
                fflush(stdout);
            }
            int prevOutMode = -1;
            if (o.bytes) {
                prevOutMode = _setmode(_fileno(stdout), _O_BINARY);
            }
            if (HeadTailFile(files[i], &o) != 0) status = 1;
            if (o.bytes) {
                fflush(stdout);
                if (prevOutMode != -1) _setmode(_fileno(stdout), prevOutMode);
            }
        }
    }

    for (size_t i = 0; i < nFiles; i++) free(files[i]);
    free(files);
    if (usageError) {
        wprintf(L"Usage: %s [-n N | -c N] [-q | -v] [file ...]\n", tail ? L"tail" : L"head");
        return 1;
    }
    return status;
}

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
} CatBuf;

typedef struct {
    bool numberAll;
    bool numberNonblank;
    bool squeeze;
    bool showEnds;
    bool showTabs;
    bool showNonprint;
    bool unbuffered;
    unsigned long long lineNo;
    bool prevBlank;
} CatOpts;

static bool CatBufAppend(CatBuf *b, const void *src, size_t n) {
    if (n > SIZE_MAX - b->len) return false;
    if (b->len + n > b->cap) {
        size_t newCap = b->cap ? b->cap : 8192;
        while (newCap < b->len + n) {
            if (newCap > SIZE_MAX / 2) return false;
            newCap *= 2;
        }
        unsigned char *p = (unsigned char *)realloc(b->data, newCap);
        if (!p) return false;
        b->data = p;
        b->cap = newCap;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return true;
}

static bool CatPutByte(CatBuf *b, unsigned char c) {
    return CatBufAppend(b, &c, 1);
}

static bool CatAppendVisible(CatBuf *out, unsigned char c) {
    if (c >= 128) {
        if (!CatBufAppend(out, "M-", 2)) return false;
        c -= 128;
    }
    if (c < 32) {
        unsigned char v[2] = {'^', (unsigned char)(c + 64)};
        return CatBufAppend(out, v, 2);
    }
    if (c == 127) return CatBufAppend(out, "^?", 2);
    return CatPutByte(out, c);
}

static bool CatProcessLine(const unsigned char *line, size_t len, bool hadNl, CatOpts *o, CatBuf *out) {
    bool blank = (len == 0);
    if (o->squeeze && blank && o->prevBlank) return true;
    o->prevBlank = blank;
    if (o->numberNonblank ? !blank : o->numberAll) {
        char num[32];
        int n = sprintf_s(num, sizeof(num), "%6llu\t", ++o->lineNo);
        if (n < 0 || !CatBufAppend(out, num, (size_t)n)) return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = line[i];
        bool ok;
        if (c == '\t' && o->showTabs) ok = CatBufAppend(out, "^I", 2);
        else if (o->showNonprint && c != '\t') ok = CatAppendVisible(out, c);
        else ok = CatPutByte(out, c);
        if (!ok) return false;
    }
    if (hadNl) {
        if (o->showEnds && !CatPutByte(out, '$')) return false;
        if (!CatPutByte(out, '\n')) return false;
    }
    return true;
}

static int CatFlush(CatBuf *out) {
    if (out->len == 0) return 0;
    int rc = HeadTailWriteRaw(out->data, out->len);
    out->len = 0;
    return rc;
}

static int CatStream(FILE *f, CatOpts *o, CatBuf *out, CatBuf *line) {
    for (;;) {
        if (g_Interrupted) return 1;
        line->len = 0;
        bool any = false;
        bool hadNl = false;
        int c;
        while ((c = getc(f)) != EOF) {
            any = true;
            if (c == '\n') {
                hadNl = true;
                break;
            }
            if (!CatPutByte(line, (unsigned char)c)) return 1;
        }
        if (ferror(f)) return 1;
        if (!any) break;
        if (!CatProcessLine(line->data, line->len, hadNl, o, out)) return 1;
        if (out->len >= 8192 || o->unbuffered) {
            if (CatFlush(out) != 0) return 1;
        }
        if (!hadNl) break;
    }
    return 0;
}

static void PrintCatUsage(void) {
    wprintf(L"Usage: cat [-benstuv] [file ...]\n");
    wprintf(L"  -b  Number non-blank output lines (overrides -n).\n");
    wprintf(L"  -e  Display non-printing characters and a $ at each line end (implies -v).\n");
    wprintf(L"  -n  Number all output lines.\n");
    wprintf(L"  -s  Squeeze multiple adjacent blank lines.\n");
    wprintf(L"  -t  Display tabs as ^I (implies -v).\n");
    wprintf(L"  -u  Unbuffered output (accepted for compatibility).\n");
    wprintf(L"  -v  Display non-printing characters except tabs and newlines.\n");
}

int Builtin_Cat(wchar_t *args) {
    wchar_t *cursor = args ? args : L"";
    wchar_t token[MAX_PATH_LEN];
    CatOpts o = {0};
    bool have = ReadPathToken(&cursor, token, MAX_PATH_LEN);

    while (have && token[0] == L'-' && token[1] != L'\0') {
        if (wcscmp(token, L"--") == 0) {
            have = ReadPathToken(&cursor, token, MAX_PATH_LEN);
            break;
        }
        if (wcscmp(token, L"--help") == 0 || wcscmp(token, L"-h") == 0) {
            PrintCatUsage();
            return 0;
        }
        for (const wchar_t *p = token + 1; *p; p++) {
            switch (*p) {
            case L'b': o.numberNonblank = true; break;
            case L'e': o.showEnds = true; o.showNonprint = true; break;
            case L'n': o.numberAll = true; break;
            case L's': o.squeeze = true; break;
            case L't': o.showTabs = true; o.showNonprint = true; break;
            case L'u': o.unbuffered = true; break;
            case L'v': o.showNonprint = true; break;
            default:
                wprintf(L"cat: illegal option -- %c\n", *p);
                PrintCatUsage();
                return 1;
            }
        }
        have = ReadPathToken(&cursor, token, MAX_PATH_LEN);
    }

    int prevIn = _setmode(_fileno(stdin), _O_BINARY);
    fflush(stdout);
    int prevOut = _setmode(_fileno(stdout), _O_BINARY);
    CatBuf out = {0};
    CatBuf line = {0};
    int status = 0;

    if (!have) {
        status = CatStream(stdin, &o, &out, &line);
    } else {
        do {
            if (g_Interrupted) break;
            if (wcscmp(token, L"-") == 0) {
                if (CatStream(stdin, &o, &out, &line) != 0) status = 1;
                continue;
            }
            wchar_t path[MAX_PATH_LEN];
            wcscpy_s(path, MAX_PATH_LEN, token);
            EnsureExtendedPathPrefix(path, MAX_PATH_LEN);
            FILE *f = NULL;
            if (_wfopen_s(&f, path, L"rb") != 0 || !f) {
                fwprintf(stderr, L"cat: %s: No such file or directory\n", token);
                status = 1;
                continue;
            }
            if (CatStream(f, &o, &out, &line) != 0) status = 1;
            fclose(f);
        } while (ReadPathToken(&cursor, token, MAX_PATH_LEN));
    }

    if (CatFlush(&out) != 0) status = 1;
    fflush(stdout);
    if (prevOut != -1) _setmode(_fileno(stdout), prevOut);
    if (prevIn != -1) _setmode(_fileno(stdin), prevIn);
    free(out.data);
    free(line.data);
    return status;
}

typedef struct {
    wchar_t **items;
    size_t count;
    size_t capacity;
} FindstrFileList;

static void FindstrFileList_Init(FindstrFileList *fl) {
    fl->items = NULL;
    fl->count = 0;
    fl->capacity = 0;
}

static bool FindstrFileList_Add(FindstrFileList *fl, const wchar_t *path) {
    if (fl->count >= fl->capacity) {
        size_t newCap = fl->capacity == 0 ? 32 : fl->capacity * 2;
        wchar_t **newItems = (wchar_t **)realloc(fl->items, newCap * sizeof(wchar_t *));
        if (!newItems) return false;
        fl->items = newItems;
        fl->capacity = newCap;
    }
    fl->items[fl->count] = _wcsdup(path);
    if (!fl->items[fl->count]) return false;
    fl->count++;
    return true;
}

static void FindstrFileList_Free(FindstrFileList *fl) {
    if (fl->items) {
        for (size_t i = 0; i < fl->count; i++) {
            free(fl->items[i]);
        }
        free(fl->items);
        fl->items = NULL;
    }
    fl->count = 0;
    fl->capacity = 0;
}

static void SplitDirAndPat(const wchar_t *arg, wchar_t *dir, size_t dirLen, wchar_t *pat, size_t patLen) {
    const wchar_t *lastSep = NULL;
    for (const wchar_t *p = arg; *p; p++) {
        if (*p == L'\\' || *p == L'/') {
            lastSep = p;
        }
    }
    if (lastSep) {
        size_t len = (size_t)(lastSep - arg);
        if (len == 0) {
            wcscpy_s(dir, dirLen, L"\\");
        } else {
            wcsncpy_s(dir, dirLen, arg, len);
            dir[len] = L'\0';
        }
        wcscpy_s(pat, patLen, lastSep + 1);
    } else {
        wcscpy_s(dir, dirLen, L".");
        wcscpy_s(pat, patLen, arg);
    }
}

static void ScanFindstrDir(FindstrFileList *fl, const wchar_t *dir, const wchar_t *filePattern, bool recursive, int depth) {
    if (depth > 64 || g_Interrupted) return;
    wchar_t searchPath[MAX_PATH_LEN];
    WIN32_FIND_DATAW fd;
    HANDLE hFind;

    if (swprintf_s(searchPath, MAX_PATH_LEN, L"%s\\*", dir) <= 0) return;

    /* First pass: matching files in this directory */
    hFind = FindFirstFileW(searchPath, &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (g_Interrupted) break;
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                bool match = false;
                if (wcscmp(filePattern, L"*") == 0 || wcscmp(filePattern, L"*.*") == 0) {
                    match = true;
                } else {
                    match = MatchWildcard(filePattern, fd.cFileName);
                }
                if (match) {
                    wchar_t fullPath[MAX_PATH_LEN];
                    int prc = (wcscmp(dir, L".") == 0)
                        ? swprintf_s(fullPath, MAX_PATH_LEN, L"%s", fd.cFileName)
                        : swprintf_s(fullPath, MAX_PATH_LEN, L"%s\\%s", dir, fd.cFileName);
                    if (prc >= 0) FindstrFileList_Add(fl, fullPath);
                }
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }

    /* Second pass: recurse into subdirectories */
    if (recursive && !g_Interrupted) {
        hFind = FindFirstFileW(searchPath, &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (g_Interrupted) break;
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    wchar_t subDir[MAX_PATH_LEN];
                    int prc = (wcscmp(dir, L".") == 0)
                        ? swprintf_s(subDir, MAX_PATH_LEN, L"%s", fd.cFileName)
                        : swprintf_s(subDir, MAX_PATH_LEN, L"%s\\%s", dir, fd.cFileName);
                    if (prc >= 0) ScanFindstrDir(fl, subDir, filePattern, recursive, depth + 1);
                }
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
    }
}

static bool MatchesFindstrPattern(const wchar_t *line, const wchar_t *pattern, bool ignoreCase, bool matchBeg, bool matchEnd, bool matchExact) {
    if (matchExact || (matchBeg && matchEnd)) {
        return ignoreCase ? (_wcsicmp(line, pattern) == 0) : (wcscmp(line, pattern) == 0);
    }
    size_t lineLen = wcslen(line);
    size_t patLen = wcslen(pattern);

    if (matchBeg) {
        if (lineLen < patLen) return false;
        return ignoreCase ? (_wcsnicmp(line, pattern, patLen) == 0) : (wcsncmp(line, pattern, patLen) == 0);
    }
    if (matchEnd) {
        if (lineLen < patLen) return false;
        const wchar_t *lineEnd = line + lineLen - patLen;
        return ignoreCase ? (_wcsicmp(lineEnd, pattern) == 0) : (wcscmp(lineEnd, pattern) == 0);
    }
    return ContainsSubstring(line, pattern, ignoreCase);
}

static bool FindNextGrepSpan(const wchar_t *line, size_t from, const wchar_t *pattern, bool ignoreCase, bool matchBeg, bool matchEnd, bool matchExact, size_t *spanStart, size_t *spanLen) {
    size_t lineLen = wcslen(line);
    size_t patLen = wcslen(pattern);
    if (patLen == 0) return false;
    if (matchExact || (matchBeg && matchEnd)) {
        bool ok = from == 0 && lineLen == patLen &&
                  (ignoreCase ? (_wcsicmp(line, pattern) == 0) : (wcscmp(line, pattern) == 0));
        if (!ok) return false;
        *spanStart = 0;
        *spanLen = patLen;
        return true;
    }
    if (matchBeg) {
        bool ok = from == 0 && lineLen >= patLen &&
                  (ignoreCase ? (_wcsnicmp(line, pattern, patLen) == 0) : (wcsncmp(line, pattern, patLen) == 0));
        if (!ok) return false;
        *spanStart = 0;
        *spanLen = patLen;
        return true;
    }
    if (matchEnd) {
        if (from != 0 || lineLen < patLen) return false;
        const wchar_t *lineEnd = line + lineLen - patLen;
        bool ok = ignoreCase ? (_wcsicmp(lineEnd, pattern) == 0) : (wcscmp(lineEnd, pattern) == 0);
        if (!ok) return false;
        *spanStart = lineLen - patLen;
        *spanLen = patLen;
        return true;
    }
    for (size_t i = from; i + patLen <= lineLen; i++) {
        bool ok = ignoreCase ? (_wcsnicmp(line + i, pattern, patLen) == 0) : (wcsncmp(line + i, pattern, patLen) == 0);
        if (ok) {
            *spanStart = i;
            *spanLen = patLen;
            return true;
        }
    }
    return false;
}

static bool MatchesAnyFindstrPattern(const wchar_t *line, const FindstrFileList *patterns, bool ignoreCase, bool matchBeg, bool matchEnd, bool matchExact) {
    for (size_t i = 0; i < patterns->count; i++) {
        if (MatchesFindstrPattern(line, patterns->items[i], ignoreCase, matchBeg, matchEnd, matchExact)) return true;
    }
    return false;
}

static bool FindNextGrepSpanAny(const wchar_t *line, size_t from, const FindstrFileList *patterns, bool ignoreCase, bool matchBeg, bool matchEnd, bool matchExact, size_t *spanStart, size_t *spanLen) {
    bool found = false;
    for (size_t i = 0; i < patterns->count; i++) {
        size_t s = 0, l = 0;
        if (!FindNextGrepSpan(line, from, patterns->items[i], ignoreCase, matchBeg, matchEnd, matchExact, &s, &l)) continue;
        if (!found || s < *spanStart || (s == *spanStart && l > *spanLen)) {
            *spanStart = s;
            *spanLen = l;
            found = true;
        }
    }
    return found;
}

static void PrintFindstrHelp(bool isGrep) {
    if (isGrep) {
        wprintf(L"Usage: grep [-e pattern] [-h] [-o] [-i] [-n] [-v] [-c] [-l] [-r] [-x] <pattern> [file ...]\n");
    } else {
        wprintf(L"Usage: findstr [/b] [/e] [/l] [/r] [/s] [/i] [/x] [/v] [/n] [/m] [/c:string] <strings> [filename ...]\n");
        wprintf(L"Searches for strings in files.\n\n");
        wprintf(L"  /B         Matches pattern if at the beginning of a line.\n");
        wprintf(L"  /E         Matches pattern if at the end of a line.\n");
        wprintf(L"  /L         Uses search strings literally.\n");
        wprintf(L"  /R         Uses search strings as regular expressions.\n");
        wprintf(L"  /S         Searches for matching files in current directory and subdirectories.\n");
        wprintf(L"  /I         Specifies that the search is not case-sensitive.\n");
        wprintf(L"  /X         Prints lines that match exactly.\n");
        wprintf(L"  /V         Prints only lines that do not contain a match.\n");
        wprintf(L"  /N         Prints the line number before each line that matches.\n");
        wprintf(L"  /M         Prints only the filename if a file contains a match.\n");
        wprintf(L"  /C:string  Uses specified string as a literal search string.\n");
    }
}

static wchar_t *GrepEreToBre(const wchar_t *pattern) {
    size_t len = wcslen(pattern);
    if (len > (SIZE_MAX / 2) - 1) return NULL;
    wchar_t *converted = malloc((len * 2 + 1) * sizeof(wchar_t));
    if (!converted) return NULL;
    size_t out = 0;
    for (size_t i = 0; i < len; i++) {
        if (pattern[i] == L'\\' && pattern[i + 1] != L'\0') {
            converted[out++] = pattern[i++];
            converted[out++] = pattern[i];
        } else {
            if (wcschr(L"+?|(){}", pattern[i]) != NULL) converted[out++] = L'\\';
            converted[out++] = pattern[i];
        }
    }
    converted[out] = L'\0';
    return converted;
}

int Builtin_Findstr(wchar_t *args, bool isGrep) {
    wchar_t *cursor = args;
    wchar_t token[MAX_CMD_LEN];
    FindstrFileList patterns;
    FindstrFileList rawFiles;
    FindstrFileList files;
    FindstrFileList_Init(&patterns);
    FindstrFileList_Init(&rawFiles);
    FindstrFileList_Init(&files);

    bool ignoreCase = false;
    bool useRegex = isGrep;
    bool extendedRegex = false;
    bool showLineNumbers = false;
    bool invertMatch = false;
    bool countOnly = false;
    bool filesOnly = false;
    bool matchBeg = false;
    bool matchEnd = false;
    bool matchExact = false;
    bool recursive = false;
    bool hasPattern = false;
    bool hadWildcardInArgs = false;
    bool onlyMatching = false;
    bool noFilename = false;
    bool withFilename = false;
    bool quiet = false;
    bool endOfOptions = false;
    bool fixedStrings = false;
    bool usageError = false;

    while (ReadTokenEx(&cursor, token, MAX_CMD_LEN, true)) {
        if (isGrep && !endOfOptions && wcscmp(token, L"--") == 0) {
            endOfOptions = true;
            continue;
        }
        if (!endOfOptions && (token[0] == L'-' || token[0] == L'/') && token[1] != L'\0') {
            if (isGrep && token[1] == L'e') {
                if (token[2] == L'\0') {
                    if (ReadTokenEx(&cursor, token, MAX_CMD_LEN, true)) {
                        FindstrFileList_Add(&patterns, token);
                        hasPattern = true;
                    } else {
                        usageError = true;
                    }
                } else {
                    FindstrFileList_Add(&patterns, token + 2);
                    hasPattern = true;
                }
                continue;
            }
            if (isGrep && (token[1] == L'E' || token[1] == L'F' || token[1] == L'G')) {
                wchar_t mode = token[1];
                useRegex = (mode != L'F');
                extendedRegex = (mode == L'E');
                fixedStrings = (mode == L'F');
                if (token[2] == L'\0') continue;
                memmove(token + 1, token + 2, (wcslen(token + 2) + 1) * sizeof(wchar_t));
            }
            if (wcscmp(token + 1, L"?") == 0 || _wcsicmp(token + 1, L"help") == 0 ||
                _wcsicmp(token, L"--help") == 0 || (!isGrep && _wcsicmp(token + 1, L"h") == 0)) {
                PrintFindstrHelp(isGrep);
                FindstrFileList_Free(&patterns);
                FindstrFileList_Free(&rawFiles);
                FindstrFileList_Free(&files);
                return 0;
            }
            if ((token[1] == L'c' || token[1] == L'C') && token[2] == L':') {
                const wchar_t *pval = token + 3;
                FindstrFileList_Free(&patterns);
                FindstrFileList_Init(&patterns);
                if (*pval == L'\"') {
                    pval++;
                    size_t plen = wcslen(pval);
                    if (plen > 0 && pval[plen - 1] == L'\"') {
                        wchar_t tmp[MAX_CMD_LEN];
                        wcscpy_s(tmp, MAX_CMD_LEN, pval);
                        tmp[plen - 1] = L'\0';
                        FindstrFileList_Add(&patterns, tmp);
                    } else {
                        FindstrFileList_Add(&patterns, pval);
                    }
                } else {
                    FindstrFileList_Add(&patterns, pval);
                }
                hasPattern = true;
                continue;
            }
            if (!isGrep && (_wcsicmp(token, L"/c") == 0 || _wcsicmp(token, L"-c") == 0)) {
                if (ReadTokenEx(&cursor, token, MAX_CMD_LEN, true)) {
                    FindstrFileList_Free(&patterns);
                    FindstrFileList_Init(&patterns);
                    FindstrFileList_Add(&patterns, token);
                    hasPattern = true;
                }
                continue;
            }
            bool recognized = true;
            for (size_t i = 1; token[i]; i++) {
                wchar_t opt = towlower(token[i]);
                if (opt == L'i') ignoreCase = true;
                else if (opt == L'v') invertMatch = true;
                else if (opt == L'n') showLineNumbers = true;
                else if (opt == L'm' || (isGrep && opt == L'l')) filesOnly = true;
                else if (opt == L'b') matchBeg = true;
                else if (opt == L'e') matchEnd = true;
                else if (opt == L'x') matchExact = true;
                else if (opt == L's' || (isGrep && opt == L'r')) recursive = true;
                else if (isGrep && opt == L'o') onlyMatching = true;
                else if (isGrep && token[i] == L'H') withFilename = true;
                else if (isGrep && opt == L'q') {
                    quiet = true;
                }
                else if (isGrep && opt == L'h') noFilename = true;
                else if (opt == L'r') useRegex = true;
                else if (opt == L'l') useRegex = false;
                else if (opt == L'p' || opt == L'o') { /* accepted compatibility flags */ }
                else if (isGrep && opt == L'c') countOnly = true;
                else {
                    recognized = false;
                    break;
                }
            }
            if (recognized) continue;
            if (isGrep) {
                fwprintf(stderr, L"grep: invalid option -- %s\n", token + 1);
                usageError = true;
                continue;
            }
        }

        if (!hasPattern || usageError) {
            FindstrFileList_Add(&patterns, token);
            hasPattern = true;
        } else {
            if (wcspbrk(token, L"*?") != NULL) hadWildcardInArgs = true;
            FindstrFileList_Add(&rawFiles, token);
        }
    }

    if (!hasPattern || usageError) {
        PrintFindstrHelp(isGrep);
        FindstrFileList_Free(&patterns);
        FindstrFileList_Free(&rawFiles);
        FindstrFileList_Free(&files);
        return 2;
    }

    bool hasError = false;

    for (size_t i = 0; i < rawFiles.count; i++) {
        const wchar_t *raw = rawFiles.items[i];
        bool hasWildcard = (wcspbrk(raw, L"*?") != NULL);
        if (recursive || hasWildcard) {
            wchar_t dir[MAX_PATH_LEN];
            wchar_t pat[MAX_PATH_LEN];
            SplitDirAndPat(raw, dir, MAX_PATH_LEN, pat, MAX_PATH_LEN);
            size_t beforeCount = files.count;
            ScanFindstrDir(&files, dir, pat, recursive, 0);
            if (files.count == beforeCount) {
                wprintf(L"FINDSTR: Cannot open %s\n", raw);
                hasError = true;
            }
        } else {
            FindstrFileList_Add(&files, raw);
        }
    }

    bool matchedAny = false;
    size_t filesSuccessfullyRead = 0;
    wchar_t *line = NULL;
    size_t capacity = 0;
    size_t totalTargets = (files.count == 0) ? 1 : files.count;
    bool isStdin = (files.count == 0);
    bool prefixFile = withFilename || (files.count > 1) || recursive || hadWildcardInArgs;

    RegexProgram *compiledRe[64] = {0};
    size_t compiledReCount = 0;
    if (useRegex && !fixedStrings) {
        size_t limit = patterns.count < 64 ? patterns.count : 64;
        for (size_t pi = 0; pi < limit; pi++) {
            wchar_t *converted = extendedRegex ? GrepEreToBre(patterns.items[pi]) : NULL;
            if (extendedRegex && !converted) hasError = true;
            const wchar_t *regexText = converted ? converted : patterns.items[pi];
            if (ignoreCase) {
                wchar_t *folded = _wcsdup(regexText);
                if (folded) {
                    for (wchar_t *p = folded; *p; p++) *p = (wchar_t)towlower(*p);
                    compiledRe[pi] = RegexCompile(folded);
                    free(folded);
                }
            } else {
                compiledRe[pi] = RegexCompile(regexText);
            }
            free(converted);
            if (!compiledRe[pi]) {
                fwprintf(stderr, L"grep: invalid regular expression: %s\n", patterns.items[pi]);
                hasError = true;
                break;
            }
            compiledReCount++;
        }
    }
    if (useRegex && compiledReCount != patterns.count) {
        /* Invalid/too-many patterns are diagnosed as grep error (status 2). */
        hasError = true;
        totalTargets = 0;
    }

    for (size_t fi = 0; fi < totalTargets; fi++) {
        FILE *f = NULL;
        bool closeFile = false;
        const wchar_t *fname = isStdin ? L"" : files.items[fi];

        if (isStdin || wcscmp(fname, L"-") == 0) {
            f = stdin;
            filesSuccessfullyRead++;
            closeFile = false;
        } else {
            DWORD attr = GetFileAttributesW(fname);
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
                fwprintf(stderr, L"%s: Is a directory\n", fname);
                hasError = true;
                continue;
            }

            wchar_t extendedPath[MAX_PATH_LEN];
            wcscpy_s(extendedPath, MAX_PATH_LEN, fname);
            EnsureExtendedPathPrefix(extendedPath, MAX_PATH_LEN);

            if (_wfopen_s(&f, extendedPath, L"rt, ccs=UTF-8") != 0 || !f) {
                fwprintf(stderr, isGrep ? L"grep: %s: No such file or directory\n"
                                        : L"FINDSTR: Cannot open %s\n", fname);
                hasError = true;
                continue;
            }
            closeFile = true;
            filesSuccessfullyRead++;
        }
        if (isStdin) {
            if (_isatty(_fileno(stdin))) {
                PrintFindstrHelp(isGrep);
                FindstrFileList_Free(&patterns);
                FindstrFileList_Free(&rawFiles);
                FindstrFileList_Free(&files);
                free(line);
                for (size_t pi = 0; pi < 64; pi++) {
                    if (compiledRe[pi]) RegexFree(compiledRe[pi]);
                }
                return 2;
            }
            f = stdin;
            filesSuccessfullyRead++;
        }

        unsigned long long lineNo = 0;
        unsigned long long fileMatchCount = 0;
        int status;
        while ((status = ReadWideLine(f, &line, &capacity)) > 0) {
            lineNo++;
            size_t len = wcslen(line);
            while (len > 0 && (line[len - 1] == L'\n' || line[len - 1] == L'\r')) {
                line[--len] = L'\0';
            }
            if (status < 0 || ferror(f)) hasError = true;

            bool matched = false;
            if (useRegex && compiledReCount > 0) {
                wchar_t *regexLine = NULL;
                const wchar_t *matchLine = line;
                if (ignoreCase) {
                    regexLine = _wcsdup(line);
                    if (regexLine) {
                        for (wchar_t *p = regexLine; *p; p++) *p = (wchar_t)towlower(*p);
                        matchLine = regexLine;
                    }
                }
                for (size_t pi = 0; pi < patterns.count && pi < 64; pi++) {
                    int regexStatus = compiledRe[pi] ? RegexSearch(compiledRe[pi], matchLine) : 0;
                    if (regexStatus < 0) {
                        hasError = true;
                        break;
                    }
                    if (regexStatus == 1) {
                        matched = true;
                        break;
                    }
                }
                free(regexLine);
            } else {
                matched = MatchesAnyFindstrPattern(line, &patterns, ignoreCase, matchBeg, matchEnd, matchExact);
            }
            if (invertMatch) matched = !matched;

            if (matched) {
                matchedAny = true;
                fileMatchCount++;
                if (quiet) {
                    break;
                }
                if (filesOnly) {
                    if (isStdin) {
                        if (isGrep) wprintf(L"(standard input)\n");
                        else wprintf(L"%s\n", line);
                    } else {
                        wprintf(L"%s\n", fname);
                    }
                    break;
                }
                if (onlyMatching && isGrep && !invertMatch) {
                    size_t from = 0;
                    size_t spanStart = 0, spanLen = 0;
                    while (FindNextGrepSpanAny(line, from, &patterns, ignoreCase, matchBeg, matchEnd, matchExact, &spanStart, &spanLen)) {
                        if (prefixFile && !isStdin && !noFilename) wprintf(L"%s:", fname);
                        if (showLineNumbers) wprintf(L"%llu:", lineNo);
                        wprintf(L"%.*s\n", (int)spanLen, line + spanStart);
                        from = spanStart + spanLen;
                    }
                } else if (!countOnly) {
                    if (prefixFile && !isStdin && !noFilename) wprintf(L"%s:", fname);
                    if (showLineNumbers) wprintf(L"%llu:", lineNo);
                    wprintf(L"%s\n", line);
                }
            }
        }
        if (status < 0 || ferror(f)) hasError = true;
        if (countOnly && !quiet) {
            if (prefixFile && !isStdin && !noFilename) wprintf(L"%s:%llu\n", fname, fileMatchCount);
            else wprintf(L"%llu\n", fileMatchCount);
        }
        if (closeFile) fclose(f);
    }

    if (!matchedAny) {
        if (!isGrep && (!hasError || filesSuccessfullyRead > 0 || files.count == 0)) {
            wprintf(L"FINDSTR: Pattern not found: %s\n", patterns.count > 0 ? patterns.items[0] : L"");
        }
    }

    FindstrFileList_Free(&patterns);
    FindstrFileList_Free(&rawFiles);
    FindstrFileList_Free(&files);
    free(line);
    for (size_t pi = 0; pi < 64; pi++) {
        if (compiledRe[pi]) RegexFree(compiledRe[pi]);
    }

    if (hasError && isGrep) return 2;
    return matchedAny ? 0 : 1;
}

typedef struct {
    unsigned long long lines, words, chars, bytes;
} WcCounts;

static void WcCountStream(FILE *f, WcCounts *c) {
    bool inWord = false;
    int ch;
    while ((ch = getc(f)) != EOF) {
        unsigned char byte = (unsigned char)ch;
        c->bytes++;
        if ((byte & 0xc0) != 0x80) c->chars++;
        if (byte == '\n') c->lines++;
        if (isspace(ch)) {
            inWord = false;
        } else if (!inWord) {
            inWord = true;
            c->words++;
        }
    }
}

static void WcPrintCounts(const WcCounts *c, bool showLines, bool showWords, bool showBytes, bool showChars, const wchar_t *label) {
    bool first = true;
    if (showLines) { wprintf(L"%llu", c->lines); first = false; }
    if (showWords) { wprintf(L"%s%llu", first ? L"" : L" ", c->words); first = false; }
    if (showBytes) { wprintf(L"%s%llu", first ? L"" : L" ", c->bytes); first = false; }
    if (showChars) { wprintf(L"%s%llu", first ? L"" : L" ", c->chars); }
    if (label) wprintf(L" %s", label);
    wprintf(L"\n");
}

int Builtin_Wc(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t **files = NULL;
    size_t fileCount = 0, fileCap = 0;
    bool showLines = false, showWords = false, showBytes = false, showChars = false;
    bool endOfOptions = false;
    const wchar_t *usage = L"Usage: wc [-clmw] [file ...]\n";

    while (ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
        if (!endOfOptions && wcscmp(token, L"--") == 0) {
            endOfOptions = true;
            continue;
        }
        if (!endOfOptions && token[0] == L'-' && token[1] != L'\0') {
            for (size_t i = 1; token[i]; i++) {
                if (token[i] == L'l') showLines = true;
                else if (token[i] == L'w') showWords = true;
                else if (token[i] == L'c') showBytes = true;
                else if (token[i] == L'm') showChars = true;
                else {
                    wprintf(L"%s", usage);
                    if (files) {
                        for (size_t fi = 0; fi < fileCount; fi++) free(files[fi]);
                        free(files);
                    }
                    return 2;
                }
            }
            continue;
        }
        if (wcscmp(token, L"-") != 0) EnsureExtendedPathPrefix(token, MAX_PATH_LEN);
        if (fileCount == fileCap) {
            size_t newCap = fileCap ? fileCap * 2 : 4;
            wchar_t **grown = (wchar_t **)realloc(files, newCap * sizeof(wchar_t *));
            if (!grown) {
                wprintf(L"wc: out of memory\n");
                for (size_t i = 0; i < fileCount; i++) free(files[i]);
                free(files);
                return 1;
            }
            files = grown;
            fileCap = newCap;
        }
        files[fileCount] = _wcsdup(token);
        if (!files[fileCount]) {
            wprintf(L"wc: out of memory\n");
            for (size_t i = 0; i < fileCount; i++) free(files[i]);
            free(files);
            return 1;
        }
        fileCount++;
    }

    if (!showLines && !showWords && !showBytes && !showChars) {
        showLines = showWords = showBytes = true;
    }

    int status = 0;
    WcCounts total = {0};

    if (fileCount == 0) {
        if (_isatty(_fileno(stdin))) {
            wprintf(L"Usage: wc [-l] [-w] [-c] <file>\n");
            free(files);
            return 1;
        }
        int prev = _setmode(_fileno(stdin), _O_BINARY);
        WcCounts c = {0};
        WcCountStream(stdin, &c);
        status = ferror(stdin) ? 1 : 0;
        if (prev != -1) _setmode(_fileno(stdin), prev);
        WcPrintCounts(&c, showLines, showWords, showBytes, showChars, NULL);
        free(files);
        return status;
    }

    for (size_t i = 0; i < fileCount; i++) {
        FILE *f = NULL;
        bool isStdin = wcscmp(files[i], L"-") == 0;
        f = isStdin ? stdin : NULL;
        if (!isStdin && (_wfopen_s(&f, files[i], L"rb") != 0 || !f)) {
            fwprintf(stderr, L"wc: %s: No such file or directory\n", files[i]);
            status = 1;
            continue;
        }
        int prev = isStdin ? _setmode(_fileno(stdin), _O_BINARY) : -1;
        WcCounts c = {0};
        WcCountStream(f, &c);
        if (ferror(f)) status = 1;
        if (prev != -1) _setmode(_fileno(stdin), prev);
        if (!isStdin) fclose(f);
        WcPrintCounts(&c, showLines, showWords, showBytes, showChars, files[i]);
        total.lines += c.lines;
        total.words += c.words;
        total.chars += c.chars;
        total.bytes += c.bytes;
    }

    if (fileCount > 1) {
        WcPrintCounts(&total, showLines, showWords, showBytes, showChars, L"total");
    }

    for (size_t i = 0; i < fileCount; i++) free(files[i]);
    free(files);
    return status;
}

#define SORT_MAX_KEYS 32

typedef struct {
    bool numeric;
    bool reverse;
    bool ignoreCase;
    bool ignoreBlanks;
    bool dictionary;
} SortFlags;

typedef struct {
    size_t field1;
    size_t char1;
    size_t field2;
    size_t char2;
    bool hasEnd;
    bool hasFlags;
    SortFlags flags;
} SortKey;

static SortKey g_SortKeys[SORT_MAX_KEYS];
static size_t g_SortKeyCount = 0;
static wchar_t g_SortSeparator = L'\0';
static SortFlags g_SortGlobalFlags;

static bool SortIsBlank(wchar_t c) {
    return c == L' ' || c == L'\t';
}

static bool ParseSortPosition(const wchar_t **p, size_t *field, size_t *chr) {
    if (!iswdigit(**p)) return false;
    wchar_t *end = NULL;
    unsigned long f = wcstoul(*p, &end, 10);
    *p = end;
    if (f == 0) return false;
    *field = f;
    *chr = 0;
    if (**p == L'.') {
        (*p)++;
        if (!iswdigit(**p)) return false;
        *chr = wcstoul(*p, &end, 10);
        *p = end;
        if (*chr == 0) return false;
    }
    return true;
}

static bool ParseSortFlags(const wchar_t **p, SortFlags *fl, bool *any) {
    for (; **p && **p != L','; (*p)++) {
        switch (towlower(**p)) {
            case L'b': fl->ignoreBlanks = true; break;
            case L'd': fl->dictionary = true; break;
            case L'f': case L'i': fl->ignoreCase = true; break;
            case L'n': fl->numeric = true; break;
            case L'r': fl->reverse = true; break;
            default: return false;
        }
        *any = true;
    }
    return true;
}

static bool ParseSortKeySpec(const wchar_t *spec, SortKey *k) {
    memset(k, 0, sizeof(*k));
    const wchar_t *p = spec;
    if (!ParseSortPosition(&p, &k->field1, &k->char1)) return false;
    if (!ParseSortFlags(&p, &k->flags, &k->hasFlags)) return false;
    if (*p == L',') {
        p++;
        if (!ParseSortPosition(&p, &k->field2, &k->char2)) return false;
        k->hasEnd = true;
        if (!ParseSortFlags(&p, &k->flags, &k->hasFlags)) return false;
    }
    return *p == L'\0';
}


static void SortFieldBounds(const wchar_t *line, size_t len, wchar_t sep, size_t field, size_t *start, size_t *end) {
    size_t p = 0;
    for (size_t f = 1; ; f++) {
        size_t s = p;
        if (sep) {
            while (p < len && line[p] != sep) p++;
        } else {
            while (p < len && SortIsBlank(line[p])) p++;
            while (p < len && !SortIsBlank(line[p])) p++;
        }
        if (f == field) {
            *start = s;
            *end = p;
            return;
        }
        if (p >= len) {
            *start = *end = len;
            return;
        }
        if (sep) p++;
    }
}

static wchar_t *ExtractSortKey(const wchar_t *line, size_t len, const SortKey *k, const SortFlags *fl, wchar_t sep) {
    size_t fs, fe, s2 = 0, e2 = 0;
    SortFieldBounds(line, len, sep, k->field1, &fs, &fe);
    size_t start = fs;
    if (fl->ignoreBlanks) {
        while (start < fe && SortIsBlank(line[start])) start++;
    }
    if (k->char1 > 0) {
        start += k->char1 - 1;
        if (start > fe) start = fe;
    }

    size_t end = len;
    if (k->hasEnd) {
        SortFieldBounds(line, len, sep, k->field2, &s2, &e2);
        if (k->char2 == 0) {
            end = e2;
        } else {
            end = s2 + k->char2;
            if (end > e2) end = e2;
        }
    }
    if (end < start) end = start;

    wchar_t *out = malloc((end - start + 1) * sizeof(wchar_t));
    if (!out) return NULL;
    size_t o = 0;
    for (size_t i = start; i < end; i++) {
        if (fl->dictionary && !(iswalnum(line[i]) || SortIsBlank(line[i]))) continue;
        out[o++] = line[i];
    }
    out[o] = L'\0';
    return out;
}

static int CompareSortKeys(const wchar_t *la, const wchar_t *lb, bool lastResort) {
    size_t lenA = wcslen(la);
    size_t lenB = wcslen(lb);
    for (size_t i = 0; i < g_SortKeyCount; i++) {
        const SortKey *k = &g_SortKeys[i];
        SortFlags effective = g_SortGlobalFlags;
        if (k->hasFlags) {
            effective.numeric |= k->flags.numeric;
            effective.reverse ^= k->flags.reverse;
            effective.ignoreCase |= k->flags.ignoreCase;
            effective.ignoreBlanks |= k->flags.ignoreBlanks;
            effective.dictionary |= k->flags.dictionary;
        }
        wchar_t *ka = ExtractSortKey(la, lenA, k, &effective, g_SortSeparator);
        wchar_t *kb = ExtractSortKey(lb, lenB, k, &effective, g_SortSeparator);
        int cmp = 0;
        if (ka && kb) {
            if (effective.numeric) {
                long long na = _wcstoll_l(ka, NULL, 10, NULL);
                long long nb = _wcstoll_l(kb, NULL, 10, NULL);
                cmp = (na < nb) ? -1 : (na > nb);
            } else {
                cmp = effective.ignoreCase ? _wcsicmp(ka, kb) : wcscmp(ka, kb);
            }
        }
        free(ka);
        free(kb);
        if (effective.reverse) cmp = -cmp;
        if (cmp != 0) return cmp;
    }
    if (!lastResort) return 0;
    int cmp = wcscmp(la, lb);
    return g_SortGlobalFlags.reverse ? -cmp : cmp;
}

static bool g_SortReverse = false;
static bool g_SortIgnoreCase = false;
static bool g_SortNumeric = false;
static size_t g_SortColOffset = 1;

static int CompareSortText(const wchar_t *a, const wchar_t *b) {
    if (g_SortGlobalFlags.ignoreBlanks) {
        while (SortIsBlank(*a)) a++;
        while (SortIsBlank(*b)) b++;
    }

    size_t lenA = wcslen(a), lenB = wcslen(b);
    wchar_t *da = NULL, *db = NULL;
    if (g_SortGlobalFlags.dictionary) {
        da = malloc((lenA + 1) * sizeof(wchar_t));
        db = malloc((lenB + 1) * sizeof(wchar_t));
        if (!da || !db) {
            free(da);
            free(db);
            return g_SortIgnoreCase ? _wcsicmp(a, b) : wcscmp(a, b);
        }
        size_t ai = 0, bi = 0;
        for (size_t i = 0; i < lenA; i++)
            if (iswalnum(a[i]) || SortIsBlank(a[i])) da[ai++] = a[i];
        for (size_t i = 0; i < lenB; i++)
            if (iswalnum(b[i]) || SortIsBlank(b[i])) db[bi++] = b[i];
        da[ai] = db[bi] = L'\0';
        a = da;
        b = db;
    }

    int cmp = 0;
    if (g_SortNumeric) {
        long long na = _wcstoll_l(a, NULL, 10, NULL);
        long long nb = _wcstoll_l(b, NULL, 10, NULL);
        cmp = (na < nb) ? -1 : (na > nb);
    }
    if (cmp == 0) cmp = g_SortIgnoreCase ? _wcsicmp(a, b) : wcscmp(a, b);
    free(da);
    free(db);
    return cmp;
}

static int CompareWideLines(const void *a, const void *b) {
    const wchar_t *la = *(const wchar_t *const *)a;
    const wchar_t *lb = *(const wchar_t *const *)b;
    int cmp = 0;

    if (g_SortKeyCount > 0) return CompareSortKeys(la, lb, true);

    size_t skip = (g_SortColOffset > 1) ? (g_SortColOffset - 1) : 0;
    if (skip > 0) {
        size_t lenA = wcslen(la);
        size_t lenB = wcslen(lb);
        if (lenA < skip && lenB >= skip) {
            cmp = -1;
        } else if (lenA >= skip && lenB < skip) {
            cmp = 1;
        } else if (lenA < skip && lenB < skip) {
            cmp = _wcsicmp(la, lb);
            if (cmp == 0 && !g_SortIgnoreCase) {
                cmp = wcscmp(la, lb);
            }
        } else {
            const wchar_t *sa = la + skip;
            const wchar_t *sb = lb + skip;
            cmp = CompareSortText(sa, sb);
            if (cmp == 0) cmp = g_SortIgnoreCase ? _wcsicmp(la, lb) : wcscmp(la, lb);
        }
    } else {
        cmp = CompareSortText(la, lb);
    }

    return g_SortReverse ? -cmp : cmp;
}

int Builtin_Sort(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t outFile[MAX_PATH_LEN] = {0};
    FindstrFileList inputFiles;
    FindstrFileList_Init(&inputFiles);
    bool reverse = false, unique = false, ignoreCase = false, numeric = false;
    bool ignoreBlanks = false, dictionary = false;
    bool endOfOptions = false;
    size_t colOffset = 1;
    g_SortKeyCount = 0;
    g_SortSeparator = L'\0';

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (!endOfOptions && wcscmp(token, L"--") == 0) {
            endOfOptions = true;
            continue;
        }
        if (endOfOptions) {
            if (!FindstrFileList_Add(&inputFiles, token)) {
                FindstrFileList_Free(&inputFiles);
                return 1;
            }
            continue;
        }
        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-help") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"SORT [/R] [/+n] [/O outputfile] [-u] [-n] [-i] [-b] [-d] [-k pos1[,pos2]] [-t sep] [drive:][path]filename\n\n");
            wprintf(L"  /+n, +n                     Specifies the character number, n, to\n");
            wprintf(L"                              begin each comparison (1-based).\n");
            wprintf(L"  /R, /REVERSE, -r            Reverses the sort order (Z to A, 9 to 0).\n");
            wprintf(L"  /O, /OUTPUT, -o outputfile  Specifies output file to receive sorted data.\n");
            wprintf(L"  -u, /U                      Unique: suppress duplicate lines.\n");
            wprintf(L"  -n, /N                      Numeric: sort lines by leading numerical value.\n");
            wprintf(L"  -i, /I                      Ignore case completely during sorting.\n");
            wprintf(L"  -b                          Ignore leading blanks in sort keys.\n");
            wprintf(L"  -d                          Dictionary order: only letters, digits, and blanks.\n");
            wprintf(L"  -k pos1[,pos2][bdfinr]      Sort by key from field pos1 to pos2 (1-based).\n");
            wprintf(L"  -t sep                      Use sep as the field separator.\n");
            FindstrFileList_Free(&inputFiles);
            return 0;
        }

        /* Check for /+n or +n or -+n */
        if (token[0] == L'+' && iswdigit(token[1])) {
            int n = _wtoi(token + 1);
            if (n >= 1) colOffset = (size_t)n;
            continue;
        }
        if ((token[0] == L'/' || token[0] == L'-') && token[1] == L'+' && iswdigit(token[2])) {
            int n = _wtoi(token + 2);
            if (n >= 1) colOffset = (size_t)n;
            continue;
        }

        /* Check for /O or /OUTPUT or -o */
        if (_wcsicmp(token, L"/o") == 0 || _wcsicmp(token, L"-o") == 0 ||
            _wcsicmp(token, L"/output") == 0 || _wcsicmp(token, L"--output") == 0) {
            if (!ReadTokenEx(&cursor, outFile, _countof(outFile), true)) {
                fwprintf(stderr, L"sort: missing output filename after %s\n", token);
                FindstrFileList_Free(&inputFiles);
                return 1;
            }
            continue;
        }
        if (_wcsnicmp(token, L"/o:", 3) == 0 || _wcsnicmp(token, L"-o:", 3) == 0) {
            wcscpy_s(outFile, _countof(outFile), token + 3);
            continue;
        }
        if (_wcsnicmp(token, L"/output:", 8) == 0 || _wcsnicmp(token, L"--output=", 9) == 0) {
            const wchar_t *sep = wcschr(token, token[1] == L'-' ? L'=' : L':');
            if (sep) wcscpy_s(outFile, _countof(outFile), sep + 1);
            continue;
        }

        /* Check for /R or /REVERSE or -r */
        if (_wcsicmp(token, L"/r") == 0 || _wcsicmp(token, L"-r") == 0 ||
            _wcsicmp(token, L"/reverse") == 0 || _wcsicmp(token, L"--reverse") == 0) {
            reverse = true;
            continue;
        }

        /* Ignore optional /T (temporary storage), /M (memory), /L (locale), /REC */
        if (_wcsicmp(token, L"/t") == 0 || _wcsicmp(token, L"/temporary") == 0) {
            wchar_t tempDir[MAX_PATH_LEN];
            ReadTokenEx(&cursor, tempDir, _countof(tempDir), true);
            continue;
        }
        if (_wcsicmp(token, L"/m") == 0 || _wcsicmp(token, L"/memory") == 0) {
            wchar_t memVal[MAX_PATH_LEN];
            ReadTokenEx(&cursor, memVal, _countof(memVal), true);
            continue;
        }
        if (_wcsicmp(token, L"/l") == 0 || _wcsicmp(token, L"/locale") == 0) {
            wchar_t locVal[MAX_PATH_LEN];
            ReadTokenEx(&cursor, locVal, _countof(locVal), true);
            continue;
        }
        if (_wcsicmp(token, L"/rec") == 0 || _wcsicmp(token, L"/record_maximum") == 0) {
            wchar_t recVal[MAX_PATH_LEN];
            ReadTokenEx(&cursor, recVal, _countof(recVal), true);
            continue;
        }

        /* Unix style single character flags or flag bundles like -rn, -u, etc. */
        if ((token[0] == L'-' || token[0] == L'/') && token[1] != L'\0' && token[1] != L'-') {
            bool handled = true;
            for (size_t i = 1; token[i]; i++) {
                wchar_t opt = (wchar_t)towlower(token[i]);
                if (opt == L'r') reverse = true;
                else if (opt == L'u') unique = true;
                else if (opt == L'i') ignoreCase = true;
                else if (opt == L'n') numeric = true;
                else if (opt == L'k') {
                    const wchar_t *spec = token + i + 1;
                    wchar_t kVal[64];
                    if (*spec == L'\0') {
                        if (!ReadTokenEx(&cursor, kVal, _countof(kVal), true)) {
                            fwprintf(stderr, L"sort: option requires an argument -- k\n");
                            FindstrFileList_Free(&inputFiles);
                            return 1;
                        }
                        spec = kVal;
                    }
                    if (g_SortKeyCount >= SORT_MAX_KEYS) {
                        fwprintf(stderr, L"sort: too many keys\n");
                        FindstrFileList_Free(&inputFiles);
                        return 1;
                    }
                    if (!ParseSortKeySpec(spec, &g_SortKeys[g_SortKeyCount])) {
                        fwprintf(stderr, L"sort: invalid field specification: %s\n", spec);
                        FindstrFileList_Free(&inputFiles);
                        return 1;
                    }
                    g_SortKeyCount++;
                    break;
                } else if (opt == L't') {
                    const wchar_t *val = token + i + 1;
                    wchar_t tVal[8];
                    if (*val == L'\0') {
                        if (!ReadTokenEx(&cursor, tVal, _countof(tVal), true)) {
                            fwprintf(stderr, L"sort: option requires an argument -- t\n");
                            FindstrFileList_Free(&inputFiles);
                            return 1;
                        }
                        val = tVal;
                    }
                    if (val[0] == L'\0' || val[1] != L'\0') {
                        fwprintf(stderr, L"sort: the field separator must be a single character: %s\n", val);
                        FindstrFileList_Free(&inputFiles);
                        return 1;
                    }
                    g_SortSeparator = val[0];
                    break;
                } else if (opt == L'b') ignoreBlanks = true;
                else if (opt == L'd') dictionary = true;
                else if (opt == L'f') ignoreCase = true;
                else if (opt == L'o') {
                    if (token[i + 1] != L'\0') {
                        wcscpy_s(outFile, _countof(outFile), token + i + 1);
                    } else {
                        ReadTokenEx(&cursor, outFile, _countof(outFile), true);
                    }
                    break;
                } else {
                    handled = false;
                    break;
                }
            }
            if (handled) continue;
            fwprintf(stderr, L"sort: invalid option -- %s\n", token + 1);
            FindstrFileList_Free(&inputFiles);
            return 2;
        }

        if (!FindstrFileList_Add(&inputFiles, token)) {
            FindstrFileList_Free(&inputFiles);
            return 1;
        }
    }

    size_t listCap = 64, listCount = 0;
    wchar_t **lines = (wchar_t **)calloc(listCap, sizeof(wchar_t *));
    wchar_t *line = NULL;
    size_t lineCap = 0;
    int status = 0;

    if (!lines) {
        FindstrFileList_Free(&inputFiles);
        return 1;
    }

    size_t inputCount = inputFiles.count ? inputFiles.count : 1;
    bool hadInputError = false;
    for (size_t fi = 0; fi < inputCount && !g_Interrupted && status >= 0; fi++) {
        FILE *fIn = stdin;
        bool closeIn = false;
        const wchar_t *name = inputFiles.count ? inputFiles.items[fi] : L"-";
        if (wcscmp(name, L"-") != 0) {
            wchar_t cleanIn[MAX_PATH_LEN];
            if (!ParseSinglePath(name, cleanIn, _countof(cleanIn))) wcscpy_s(cleanIn, _countof(cleanIn), name);
            if (_wfopen_s(&fIn, cleanIn, L"rt, ccs=UTF-8") != 0 || !fIn) {
                fwprintf(stderr, L"sort: %s: No such file or directory\n", name);
                hadInputError = true;
                continue;
            }
            closeIn = true;
        }
        while (!g_Interrupted && (status = ReadWideLine(fIn, &line, &lineCap)) > 0) {
            size_t len = wcslen(line);
            while (len > 0 && (line[len - 1] == L'\n' || line[len - 1] == L'\r')) line[--len] = L'\0';
            if (listCount >= listCap) {
                size_t newCap = listCap * 2;
                wchar_t **newLines = (wchar_t **)realloc(lines, newCap * sizeof(wchar_t *));
                if (!newLines) { status = -1; break; }
                lines = newLines;
                listCap = newCap;
            }
            lines[listCount] = _wcsdup(line);
            if (!lines[listCount]) { status = -1; break; }
            listCount++;
        }
        if (status < 0 || ferror(fIn)) hadInputError = true;
        if (closeIn) fclose(fIn);
        status = 0;
    }
    free(line);
    FindstrFileList_Free(&inputFiles);

    if (status < 0 || g_Interrupted) {
        for (size_t i = 0; i < listCount; i++) free(lines[i]);
        free(lines);
        return 1;
    }

    g_SortReverse = reverse;
    g_SortIgnoreCase = ignoreCase;
    g_SortNumeric = numeric;
    g_SortColOffset = colOffset;
    g_SortGlobalFlags.reverse = reverse;
    g_SortGlobalFlags.ignoreCase = ignoreCase;
    g_SortGlobalFlags.numeric = numeric;
    g_SortGlobalFlags.ignoreBlanks = ignoreBlanks;
    g_SortGlobalFlags.dictionary = dictionary;
    qsort(lines, listCount, sizeof(wchar_t *), CompareWideLines);

    FILE *fOut = stdout;
    bool closeOut = false;
    if (outFile[0] != L'\0') {
        wchar_t cleanOut[MAX_PATH_LEN];
        if (!ParseSinglePath(outFile, cleanOut, _countof(cleanOut))) wcscpy_s(cleanOut, _countof(cleanOut), outFile);
        if (_wfopen_s(&fOut, cleanOut, L"wt, ccs=UTF-8") != 0 || !fOut) {
            fwprintf(stderr, L"sort: cannot create %s\n", cleanOut);
            for (size_t i = 0; i < listCount; i++) free(lines[i]);
            free(lines);
            return 1;
        }
        closeOut = true;
    }

    for (size_t i = 0; i < listCount && !g_Interrupted; i++) {
        if (unique && i > 0) {
            int same = g_SortKeyCount > 0
                ? CompareSortKeys(lines[i - 1], lines[i], false)
                : CompareWideLines(&lines[i - 1], &lines[i]);
            if (same == 0) continue;
        }
        if (fwprintf(fOut, L"%s\n", lines[i]) < 0) hadInputError = true;
    }

    for (size_t i = 0; i < listCount; i++) free(lines[i]);
    free(lines);
    bool outputError = ferror(fOut) != 0;
    if (closeOut) {
        if (fclose(fOut) != 0) outputError = true;
    } else if (fflush(fOut) != 0) {
        outputError = true;
    }
    if (outputError) hadInputError = true;
    return hadInputError ? 1 : 0;
}

static bool UniqGroupSelected(size_t count, bool onlyDups, bool onlyUniq) {
    if (onlyDups) return count > 1;
    if (onlyUniq) return count == 1;
    return true;
}

static const wchar_t *UniqComparisonKey(const wchar_t *line, size_t skipFields, size_t skipChars) {
    const wchar_t *p = line;
    for (size_t field = 0; field < skipFields; field++) {
        while (iswspace(*p)) p++;
        while (*p && !iswspace(*p)) p++;
    }
    while (iswspace(*p)) p++;
    while (skipChars-- > 0 && *p) p++;
    return p;
}

int Builtin_Uniq(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t filePath[MAX_PATH_LEN] = {0};
    wchar_t outPath[MAX_PATH_LEN] = {0};
    bool showCount = false, ignoreCase = false, onlyDups = false, onlyUniq = false;
    bool endOfOptions = false, usageError = false;
    size_t skipFields = 0, skipChars = 0;

    while (!usageError && ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (!endOfOptions && wcscmp(token, L"--") == 0) {
            endOfOptions = true;
            continue;
        }
        if (!endOfOptions && token[0] == L'-' && token[1] != L'\0') {
            for (size_t i = 1; token[i]; i++) {
                wchar_t c = (wchar_t)towlower(token[i]);
                if (c == L'c') showCount = true;
                else if (c == L'i') ignoreCase = true;
                else if (c == L'd') onlyDups = true;
                else if (c == L'u') onlyUniq = true;
                else if (c == L'f' || c == L's') {
                    const wchar_t *value = token + i + 1;
                    wchar_t arg[64];
                    if (!*value) {
                        if (!ReadTokenEx(&cursor, arg, _countof(arg), true)) {
                            usageError = true;
                            break;
                        }
                        value = arg;
                    }
                    unsigned long long parsed;
                    if (!ParseUnsignedCount(value, &parsed) || parsed > SIZE_MAX) {
                        usageError = true;
                        break;
                    }
                    if (c == L'f') skipFields = (size_t)parsed;
                    else skipChars = (size_t)parsed;
                    break;
                } else {
                    usageError = true;
                    break;
                }
            }
        } else if (!filePath[0]) {
            wcscpy_s(filePath, _countof(filePath), token);
        } else if (!outPath[0]) {
            wcscpy_s(outPath, _countof(outPath), token);
        } else {
            usageError = true;
        }
    }
    if (usageError) {
        fwprintf(stderr, L"usage: uniq [-cdiu] [-f fields] [-s chars] [input [output]]\n");
        return 2;
    }

    FILE *f = stdin;
    if (filePath[0] && wcscmp(filePath, L"-") != 0) {
        if (_wfopen_s(&f, filePath, L"rt, ccs=UTF-8") != 0 || !f) {
            fwprintf(stderr, L"uniq: %s: No such file or directory\n", filePath);
            return 1;
        }
    }
    FILE *out = stdout;
    bool closeOut = false;
    if (outPath[0] && wcscmp(outPath, L"-") != 0) {
        if (_wfopen_s(&out, outPath, L"wt, ccs=UTF-8") != 0 || !out) {
            if (f != stdin) fclose(f);
            fwprintf(stderr, L"uniq: cannot create %s\n", outPath);
            return 1;
        }
        closeOut = true;
    }

    wchar_t *prev = NULL;
    wchar_t *curr = NULL;
    size_t currCap = 0;

    bool hasPrev = false;
    size_t count = 0;
    int lineStatus = 0;
    while ((lineStatus = ReadWideLine(f, &curr, &currCap)) > 0) {
        size_t len = wcslen(curr);
        while (len > 0 && (curr[len - 1] == L'\n' || curr[len - 1] == L'\r')) curr[--len] = L'\0';
        if (!hasPrev) {
            prev = _wcsdup(curr);
            if (!prev) break;
            hasPrev = true;
            count = 1;
        } else {
            const wchar_t *prevKey = UniqComparisonKey(prev, skipFields, skipChars);
            const wchar_t *currKey = UniqComparisonKey(curr, skipFields, skipChars);
            int cmp = ignoreCase ? _wcsicmp(prevKey, currKey) : wcscmp(prevKey, currKey);
            if (cmp == 0) {
                count++;
            } else {
                if (UniqGroupSelected(count, onlyDups, onlyUniq)) {
                    if (showCount) fwprintf(out, L"%7zu %s\n", count, prev);
                    else fwprintf(out, L"%s\n", prev);
                }
                wchar_t *next = _wcsdup(curr);
                if (!next) break;
                free(prev);
                prev = next;
                count = 1;
            }
        }
    }
    if (hasPrev && UniqGroupSelected(count, onlyDups, onlyUniq)) {
        if (showCount) fwprintf(out, L"%7zu %s\n", count, prev);
        else fwprintf(out, L"%s\n", prev);
    }

    free(prev);
    free(curr);
    if (f != stdin) fclose(f);
    bool failed = lineStatus < 0 || ferror(out);
    if (closeOut && fclose(out) != 0) failed = true;
    return failed ? 1 : 0;
}

#define CUT_MAX_RANGES 64
#define CUT_MAX_OPERANDS 256

typedef struct {
    size_t lo;
    size_t hi;
} CutRange;

typedef struct {
    CutRange ranges[CUT_MAX_RANGES];
    size_t rangeCount;
    wchar_t *operands[CUT_MAX_OPERANDS];
    size_t operandCount;
    wchar_t delim;
    bool byFields;
    bool byBytes;
    bool suppress;
    bool haveList;
} CutOpts;

static void PrintCutUsage(void) {
    fwprintf(stderr, L"usage: cut -b list [-n] [file ...]\n"
                     L"       cut -c list [file ...]\n"
                     L"       cut -f list [-s] [-d delim] [file ...]\n");
}

static bool ParseCutList(const wchar_t *spec, CutRange *ranges, size_t *count) {
    *count = 0;
    const wchar_t *p = spec;
    for (;;) {
        if (*count >= CUT_MAX_RANGES) return false;
        size_t lo = 0, hi = 0;
        bool hasLo = false, hasHi = false, hasDash = false;
        wchar_t *end = NULL;
        if (iswdigit(*p)) {
            lo = wcstoul(p, &end, 10);
            p = end;
            hasLo = true;
        }
        if (*p == L'-') {
            hasDash = true;
            p++;
            if (iswdigit(*p)) {
                hi = wcstoul(p, &end, 10);
                p = end;
                hasHi = true;
            }
        }
        CutRange r;
        if (!hasDash) {
            if (!hasLo) return false;
            r.lo = lo;
            r.hi = lo;
        } else if (hasLo && hasHi) {
            r.lo = lo;
            r.hi = hi;
        } else if (hasLo) {
            r.lo = lo;
            r.hi = 0;
        } else if (hasHi) {
            r.lo = 1;
            r.hi = hi;
        } else {
            return false;
        }
        if (r.lo == 0 || (r.hi != 0 && r.hi < r.lo)) return false;
        ranges[(*count)++] = r;
        if (*p == L'\0') return true;
        if (*p != L',') return false;
        p++;
    }
}

static bool CutSelected(size_t pos, const CutRange *ranges, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (pos >= ranges[i].lo && (ranges[i].hi == 0 || pos <= ranges[i].hi)) return true;
    }
    return false;
}

static bool ParseCutArgs(wchar_t *args, CutOpts *o) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t valBuf[MAX_PATH_LEN];
    bool endOpts = false;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (endOpts || token[0] != L'-' || token[1] == L'\0') {
            if (o->operandCount >= CUT_MAX_OPERANDS) {
                fwprintf(stderr, L"cut: too many files\n");
                return false;
            }
            wchar_t *dup = _wcsdup(token);
            if (!dup) return false;
            o->operands[o->operandCount++] = dup;
            continue;
        }
        if (wcscmp(token, L"--") == 0) {
            endOpts = true;
            continue;
        }
        for (size_t i = 1; token[i]; i++) {
            wchar_t opt = token[i];
            if (opt == L'b' || opt == L'c' || opt == L'f' || opt == L'd') {
                const wchar_t *val = token + i + 1;
                if (*val == L'\0') {
                    if (!ReadTokenEx(&cursor, valBuf, _countof(valBuf), true)) {
                        fwprintf(stderr, L"cut: option requires an argument -- %c\n", opt);
                        return false;
                    }
                    val = valBuf;
                }
                if (opt == L'd') {
                    if (val[0] == L'\0' || val[1] != L'\0') {
                        fwprintf(stderr, L"cut: the delimiter must be a single character\n");
                        return false;
                    }
                    o->delim = val[0];
                } else {
                    if (o->haveList) {
                        fwprintf(stderr, L"cut: only one type of list may be specified\n");
                        return false;
                    }
                    if (!ParseCutList(val, o->ranges, &o->rangeCount)) {
                        fwprintf(stderr, L"cut: illegal list value\n");
                        return false;
                    }
                    o->haveList = true;
                    o->byFields = (opt == L'f');
                    o->byBytes = (opt == L'b');
                }
                break;
            } else if (opt == L's') {
                o->suppress = true;
            } else if (opt == L'n') {
                /* Accepted for -b compatibility; characters are never split. */
            } else {
                fwprintf(stderr, L"cut: illegal option -- %c\n", opt);
                return false;
            }
        }
    }
    return true;
}

static int CutProcessStream(FILE *f, const CutOpts *o) {
    wchar_t *line = NULL;
    size_t lineCap = 0;
    int status = 0;

    while (!g_Interrupted && (status = ReadWideLine(f, &line, &lineCap)) > 0) {
        size_t len = wcslen(line);
        while (len > 0 && (line[len - 1] == L'\n' || line[len - 1] == L'\r')) line[--len] = L'\0';

        if (o->byFields) {
            if (!wcschr(line, o->delim)) {
                if (!o->suppress) wprintf(L"%s\n", line);
                continue;
            }
            size_t field = 1;
            bool first = true;
            const wchar_t *start = line;
            for (const wchar_t *p = line; ; p++) {
                if (*p == o->delim || *p == L'\0') {
                    if (CutSelected(field, o->ranges, o->rangeCount)) {
                        if (!first) fputwc(o->delim, stdout);
                        wprintf(L"%.*s", (int)(p - start), start);
                        first = false;
                    }
                    if (*p == L'\0') break;
                    field++;
                    start = p + 1;
                }
            }
            wprintf(L"\n");
        } else {
            size_t pos = 1;
            for (const wchar_t *p = line; *p; p++, pos++) {
                if (CutSelected(pos, o->ranges, o->rangeCount)) fputwc(*p, stdout);
            }
            wprintf(L"\n");
        }
    }

    free(line);
    return status < 0 ? 1 : 0;
}

static int CutProcessBytes(FILE *f, const CutOpts *o) {
    unsigned char *line = NULL;
    size_t len = 0, cap = 0;
    int ch;
    int status = 0;
    while (!g_Interrupted && (ch = fgetc(f)) != EOF) {
        if (len + 1 > cap) {
            size_t newCap = cap ? cap * 2 : 1024;
            unsigned char *grown = realloc(line, newCap);
            if (!grown) { status = 1; break; }
            line = grown;
            cap = newCap;
        }
        if (ch == '\n') {
            if (len > 0 && line[len - 1] == '\r') len--;
            for (size_t i = 0; i < len; i++) {
                if (CutSelected(i + 1, o->ranges, o->rangeCount) &&
                    fputc(line[i], stdout) == EOF) status = 1;
            }
            if (fputc('\n', stdout) == EOF) status = 1;
            len = 0;
        } else {
            line[len++] = (unsigned char)ch;
        }
        if (status) break;
    }
    if (!status && len > 0) {
        if (len > 0 && line[len - 1] == '\r') len--;
        for (size_t i = 0; i < len; i++) {
            if (CutSelected(i + 1, o->ranges, o->rangeCount) &&
                fputc(line[i], stdout) == EOF) status = 1;
        }
        if (!status && fputc('\n', stdout) == EOF) status = 1;
    }
    free(line);
    return status || ferror(f) ? 1 : 0;
}

int Builtin_Cut(wchar_t *args) {
    CutOpts o;
    memset(&o, 0, sizeof(o));
    o.delim = L'\t';
    int rc = 0;

    if (!ParseCutArgs(args, &o) || !o.haveList) {
        PrintCutUsage();
        rc = 1;
    } else if (o.suppress && !o.byFields) {
        fwprintf(stderr, L"cut: -s is only valid with -f\n");
        rc = 1;
    } else if (o.operandCount == 0) {
        int prevIn = o.byBytes ? _setmode(_fileno(stdin), _O_BINARY) : -1;
        int prevOut = o.byBytes ? _setmode(_fileno(stdout), _O_BINARY) : -1;
        rc = o.byBytes ? CutProcessBytes(stdin, &o) : CutProcessStream(stdin, &o);
        if (prevOut != -1) { fflush(stdout); _setmode(_fileno(stdout), prevOut); }
        if (prevIn != -1) _setmode(_fileno(stdin), prevIn);
    } else {
        for (size_t i = 0; i < o.operandCount && !g_Interrupted; i++) {
            const wchar_t *name = o.operands[i];
            if (wcscmp(name, L"-") == 0) {
                int prevIn = o.byBytes ? _setmode(_fileno(stdin), _O_BINARY) : -1;
                int prevOut = o.byBytes ? _setmode(_fileno(stdout), _O_BINARY) : -1;
                rc |= o.byBytes ? CutProcessBytes(stdin, &o) : CutProcessStream(stdin, &o);
                if (prevOut != -1) { fflush(stdout); _setmode(_fileno(stdout), prevOut); }
                if (prevIn != -1) _setmode(_fileno(stdin), prevIn);
                continue;
            }
            FILE *f = NULL;
            const wchar_t *mode = o.byBytes ? L"rb" : L"rt, ccs=UTF-8";
            if (_wfopen_s(&f, name, mode) != 0 || !f) {
                fwprintf(stderr, L"cut: %s: No such file or directory\n", name);
                rc = 1;
                continue;
            }
            int prevOut = o.byBytes ? _setmode(_fileno(stdout), _O_BINARY) : -1;
            rc |= o.byBytes ? CutProcessBytes(f, &o) : CutProcessStream(f, &o);
            if (prevOut != -1) { fflush(stdout); _setmode(_fileno(stdout), prevOut); }
            fclose(f);
        }
    }

    for (size_t i = 0; i < o.operandCount; i++) free(o.operands[i]);
    return rc;
}

static void ExpandTrSet(const wchar_t *src, wchar_t *dst, size_t dstCap) {
    size_t di = 0;
    for (size_t si = 0; src[si] && di + 1 < dstCap; si++) {
        if (src[si] == L'-' && si > 0 && src[si + 1] != L'\0' && src[si + 1] >= src[si - 1]) {
            wchar_t start = src[si - 1] + 1;
            wchar_t end = src[si + 1];
            while (start <= end && di + 1 < dstCap) {
                dst[di++] = start++;
            }
            si++;
        } else {
            dst[di++] = src[si];
        }
    }
    dst[di] = L'\0';
}

static bool TrSetHas(const wchar_t *set, wchar_t c) {
    return c != L'\0' && wcschr(set, c) != NULL;
}

int Builtin_Tr(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t tok1[256] = {0}, tok2[256] = {0};
    bool deleteMode = false, squeezeMode = false, complement = false;
    wchar_t tok[256];

    for (;;) {
        const wchar_t *save = cursor;
        if (!ReadTokenEx(&cursor, tok, _countof(tok), true)) break;
        bool isOpt = tok[0] == L'-' && tok[1] != L'\0';
        for (size_t i = 1; isOpt && tok[i]; i++) {
            if (!wcschr(L"cCdsu", tok[i])) isOpt = false;
        }
        if (!isOpt) {
            cursor = (wchar_t *)save;
            break;
        }
        for (size_t i = 1; tok[i]; i++) {
            if (tok[i] == L'd') deleteMode = true;
            else if (tok[i] == L's') squeezeMode = true;
            else if (tok[i] == L'c' || tok[i] == L'C') complement = true;
        }
    }

    bool hasSet1 = ReadTokenEx(&cursor, tok1, _countof(tok1), true);
    bool hasSet2 = hasSet1 && ReadTokenEx(&cursor, tok2, _countof(tok2), true);
    bool needSet2 = !deleteMode && !squeezeMode;
    if (!hasSet1 || (needSet2 && !hasSet2) || (deleteMode && !squeezeMode && hasSet2)) {
        wprintf(L"Usage: tr [-Ccdsu] <set1> [set2]\n");
        return 1;
    }

    wchar_t set1[2048] = {0}, set2[2048] = {0};
    ExpandTrSet(tok1, set1, _countof(set1));
    ExpandTrSet(tok2, set2, _countof(set2));
    size_t len2 = wcslen(set2);
    bool translate = !deleteMode && len2 > 0;
    wchar_t mapTo = len2 > 0 ? set2[len2 - 1] : L'\0';

    wint_t ch;
    wchar_t lastOut = L'\0';
    bool lastSqueezed = false;
    while ((ch = fgetwc(stdin)) != WEOF) {
        wchar_t wc = (wchar_t)ch;
        bool inSet1 = TrSetHas(set1, wc) != complement;
        if (inSet1 && deleteMode) continue;

        wchar_t out = wc;
        if (inSet1 && translate) {
            if (complement) {
                out = mapTo;
            } else {
                size_t idx = (size_t)(wcschr(set1, wc) - set1);
                if (idx >= len2) idx = len2 - 1;
                out = set2[idx];
            }
        }

        if (squeezeMode) {
            const wchar_t *squeezeSet = (len2 > 0) ? set2 : set1;
            bool squeezeComplement = (len2 > 0) ? false : complement;
            bool squeezable = TrSetHas(squeezeSet, out) != squeezeComplement;
            if (squeezable && lastSqueezed && out == lastOut) continue;
            lastSqueezed = squeezable;
        } else {
            lastSqueezed = false;
        }
        lastOut = out;
        fputwc(out, stdout);
    }
    return 0;
}

int Builtin_Tee(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t outPath[MAX_PATH_LEN] = {0};
    bool append = false;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (wcscmp(token, L"-a") == 0) append = true;
        else if (!outPath[0]) wcscpy_s(outPath, _countof(outPath), token);
    }
    if (!outPath[0]) {
        wprintf(L"Usage: tee [-a] <file>\n");
        return 1;
    }

    FILE *out = NULL;
    if (_wfopen_s(&out, outPath, append ? L"at, ccs=UTF-8" : L"wt, ccs=UTF-8") != 0 || !out) {
        wprintf(L"Could not open %s for writing.\n", outPath);
        return 1;
    }

    wchar_t *line = NULL;
    size_t lineCap = 0;
    int status = 0;
    while ((status = ReadWideLine(stdin, &line, &lineCap)) > 0) {
        fputws(line, stdout);
        fputws(line, out);
    }
    free(line);
    bool failed = status < 0 || ferror(out);
    fclose(out);
    return failed ? 1 : 0;
}

#define MAX_DIFF_LINES 1024
typedef struct {
    size_t lineNo;
    wchar_t text[MAX_CMD_LEN];
} DiffEntry;

static void DiffCompressWhitespace(const wchar_t *src, wchar_t *dst, size_t dstSize) {
    size_t j = 0;
    bool inSpace = false;
    while (*src && iswspace(*src)) src++;
    while (*src && j + 1 < dstSize) {
        if (iswspace(*src)) {
            if (!inSpace) {
                dst[j++] = L' ';
                inSpace = true;
            }
        } else {
            dst[j++] = *src;
            inSpace = false;
        }
        src++;
    }
    if (j > 0 && dst[j - 1] == L' ') j--;
    dst[j] = L'\0';
}

static void FlushDiffBlock(const wchar_t *file1, const wchar_t *file2,
                           DiffEntry *block1, size_t *pCount1,
                           DiffEntry *block2, size_t *pCount2,
                           bool showLineNumbers, bool abbreviate) {
    if (*pCount1 == 0 && *pCount2 == 0) return;
    wprintf(L"***** %s\n", file1);
    if (abbreviate && *pCount1 > 2) {
        if (showLineNumbers) wprintf(L"%5zu:  %s\n", block1[0].lineNo, block1[0].text);
        else wprintf(L"%s\n", block1[0].text);
        wprintf(L"...\n");
        if (showLineNumbers) wprintf(L"%5zu:  %s\n", block1[*pCount1 - 1].lineNo, block1[*pCount1 - 1].text);
        else wprintf(L"%s\n", block1[*pCount1 - 1].text);
    } else {
        for (size_t i = 0; i < *pCount1; i++) {
            if (showLineNumbers) wprintf(L"%5zu:  %s\n", block1[i].lineNo, block1[i].text);
            else wprintf(L"%s\n", block1[i].text);
        }
    }
    wprintf(L"***** %s\n", file2);
    if (abbreviate && *pCount2 > 2) {
        if (showLineNumbers) wprintf(L"%5zu:  %s\n", block2[0].lineNo, block2[0].text);
        else wprintf(L"%s\n", block2[0].text);
        wprintf(L"...\n");
        if (showLineNumbers) wprintf(L"%5zu:  %s\n", block2[*pCount2 - 1].lineNo, block2[*pCount2 - 1].text);
        else wprintf(L"%s\n", block2[*pCount2 - 1].text);
    } else {
        for (size_t i = 0; i < *pCount2; i++) {
            if (showLineNumbers) wprintf(L"%5zu:  %s\n", block2[i].lineNo, block2[i].text);
            else wprintf(L"%s\n", block2[i].text);
        }
    }
    wprintf(L"*****\n");
    *pCount1 = 0;
    *pCount2 = 0;
}

static int DoSingleFileComp(const wchar_t *file1, const wchar_t *file2,
                            bool showLineNumbers, bool ignoreCase,
                            bool binaryMode, bool abbreviate,
                            bool compressWhitespace) {
    if (binaryMode) {
        FILE *bf1 = NULL, *bf2 = NULL;
        if (_wfopen_s(&bf1, file1, L"rb") != 0 || !bf1) {
            wprintf(L"Could not open %s.\n", file1);
            return 2;
        }
        if (_wfopen_s(&bf2, file2, L"rb") != 0 || !bf2) {
            fclose(bf1);
            wprintf(L"Could not open %s.\n", file2);
            return 2;
        }
        wprintf(L"Comparing files %s and %s\n", file1, file2);
        long long offset = 0;
        int mismatches = 0;
        int b1, b2;
        while (1) {
            if (g_Interrupted) break;
            b1 = fgetc(bf1);
            b2 = fgetc(bf2);
            if (b1 == EOF && b2 == EOF) break;
            if (b1 != b2) {
                mismatches++;
                if (b1 == EOF) {
                    wprintf(L"%08llX: -- %02X\n", offset, (unsigned char)b2);
                } else if (b2 == EOF) {
                    wprintf(L"%08llX: %02X --\n", offset, (unsigned char)b1);
                } else {
                    wprintf(L"%08llX: %02X %02X\n", offset, (unsigned char)b1, (unsigned char)b2);
                }
            }
            offset++;
        }
        fclose(bf1);
        fclose(bf2);
        if (mismatches == 0) {
            wprintf(L"FC: no differences encountered\n");
            return 0;
        }
        return 1;
    }

    FILE *f1 = NULL, *f2 = NULL;
    const wchar_t *mode1 = (wcsncmp(file1, L"\\\\.\\", 4) == 0) ? L"rt" : L"rt, ccs=UTF-8";
    const wchar_t *mode2 = (wcsncmp(file2, L"\\\\.\\", 4) == 0) ? L"rt" : L"rt, ccs=UTF-8";
    if (_wfopen_s(&f1, file1, mode1) != 0 || !f1) {
        wprintf(L"Could not open %s.\n", file1);
        return 2;
    }
    if (_wfopen_s(&f2, file2, mode2) != 0 || !f2) {
        fclose(f1);
        wprintf(L"Could not open %s.\n", file2);
        return 2;
    }

    DiffEntry *block1 = (DiffEntry *)calloc(MAX_DIFF_LINES, sizeof(DiffEntry));
    DiffEntry *block2 = (DiffEntry *)calloc(MAX_DIFF_LINES, sizeof(DiffEntry));
    wchar_t *l1 = NULL;
    wchar_t *l2 = NULL;
    size_t l1Cap = 0, l2Cap = 0;
    if (!block1 || !block2) {
        free(block1);
        free(block2);
        free(l1);
        free(l2);
        fclose(f1);
        fclose(f2);
        return 2;
    }

    wprintf(L"Comparing files %s and %s\n", file1, file2);

    size_t lineNo1 = 0, lineNo2 = 0;
    int diffs = 0;
    size_t count1 = 0, count2 = 0;

    enum { DIFF_WIN = 32 };
    typedef struct { wchar_t text[MAX_CMD_LEN]; size_t lineNo; } DiffQueueItem;
    DiffQueueItem *q1 = (DiffQueueItem *)calloc(DIFF_WIN, sizeof(DiffQueueItem));
    DiffQueueItem *q2 = (DiffQueueItem *)calloc(DIFF_WIN, sizeof(DiffQueueItem));
    size_t q1Len = 0, q2Len = 0;
    bool eof1 = false, eof2 = false;
    bool readError = false;

    while (!g_Interrupted && q1 && q2) {
        while (q1Len < DIFF_WIN && !eof1) {
            int status = ReadWideLine(f1, &l1, &l1Cap);
            if (status > 0) {
                size_t n = wcslen(l1);
                while (n > 0 && (l1[n - 1] == L'\n' || l1[n - 1] == L'\r')) l1[--n] = L'\0';
                if (n >= MAX_CMD_LEN) {
                    readError = true;
                    break;
                }
                q1[q1Len].lineNo = ++lineNo1;
                wcscpy_s(q1[q1Len].text, MAX_CMD_LEN, l1);
                q1Len++;
            } else {
                if (status < 0) readError = true;
                eof1 = true;
            }
        }
        while (q2Len < DIFF_WIN && !eof2) {
            int status = ReadWideLine(f2, &l2, &l2Cap);
            if (status > 0) {
                size_t n = wcslen(l2);
                while (n > 0 && (l2[n - 1] == L'\n' || l2[n - 1] == L'\r')) l2[--n] = L'\0';
                if (n >= MAX_CMD_LEN) {
                    readError = true;
                    break;
                }
                q2[q2Len].lineNo = ++lineNo2;
                wcscpy_s(q2[q2Len].text, MAX_CMD_LEN, l2);
                q2Len++;
            } else {
                if (status < 0) readError = true;
                eof2 = true;
            }
        }
        if (readError) break;

        if (q1Len == 0 && q2Len == 0) {
            FlushDiffBlock(file1, file2, block1, &count1, block2, &count2, showLineNumbers, abbreviate);
            break;
        }

        bool headMatch = false;
        if (q1Len > 0 && q2Len > 0) {
            if (compressWhitespace) {
                wchar_t c1[MAX_CMD_LEN], c2[MAX_CMD_LEN];
                DiffCompressWhitespace(q1[0].text, c1, _countof(c1));
                DiffCompressWhitespace(q2[0].text, c2, _countof(c2));
                headMatch = ignoreCase ? (_wcsicmp(c1, c2) == 0) : (wcscmp(c1, c2) == 0);
            } else {
                headMatch = ignoreCase ? (_wcsicmp(q1[0].text, q2[0].text) == 0) : (wcscmp(q1[0].text, q2[0].text) == 0);
            }
        }

        if (headMatch) {
            FlushDiffBlock(file1, file2, block1, &count1, block2, &count2, showLineNumbers, abbreviate);
            if (q1Len > 1) memmove(&q1[0], &q1[1], (q1Len - 1) * sizeof(DiffQueueItem));
            q1Len--;
            if (q2Len > 1) memmove(&q2[0], &q2[1], (q2Len - 1) * sizeof(DiffQueueItem));
            q2Len--;
            continue;
        }

        /* Look ahead for resynchronization point */
        size_t bestI = 1, bestJ = 1;
        bool foundSync = false;
        size_t bestCost = (size_t)-1;
        for (size_t i = 0; i < q1Len; i++) {
            for (size_t j = 0; j < q2Len; j++) {
                if (i == 0 && j == 0) continue;
                if (i + j >= bestCost) break;
                bool eq = false;
                if (compressWhitespace) {
                    wchar_t c1[MAX_CMD_LEN], c2[MAX_CMD_LEN];
                    DiffCompressWhitespace(q1[i].text, c1, _countof(c1));
                    DiffCompressWhitespace(q2[j].text, c2, _countof(c2));
                    eq = ignoreCase ? (_wcsicmp(c1, c2) == 0) : (wcscmp(c1, c2) == 0);
                } else {
                    eq = ignoreCase ? (_wcsicmp(q1[i].text, q2[j].text) == 0) : (wcscmp(q1[i].text, q2[j].text) == 0);
                }
                if (eq) {
                    bestI = i;
                    bestJ = j;
                    bestCost = i + j;
                    foundSync = true;
                    break;
                }
            }
        }

        size_t take1 = foundSync ? bestI : (q1Len > 0 ? 1 : 0);
        size_t take2 = foundSync ? bestJ : (q2Len > 0 ? 1 : 0);
        diffs++;

        for (size_t i = 0; i < take1; i++) {
            if (count1 < MAX_DIFF_LINES) {
                block1[count1].lineNo = q1[i].lineNo;
                wcscpy_s(block1[count1].text, MAX_CMD_LEN, q1[i].text);
                count1++;
            }
        }
        for (size_t j = 0; j < take2; j++) {
            if (count2 < MAX_DIFF_LINES) {
                block2[count2].lineNo = q2[j].lineNo;
                wcscpy_s(block2[count2].text, MAX_CMD_LEN, q2[j].text);
                count2++;
            }
        }
        if (take1 > 0) {
            if (q1Len > take1) memmove(&q1[0], &q1[take1], (q1Len - take1) * sizeof(DiffQueueItem));
            q1Len -= take1;
        }
        if (take2 > 0) {
            if (q2Len > take2) memmove(&q2[0], &q2[take2], (q2Len - take2) * sizeof(DiffQueueItem));
            q2Len -= take2;
        }
        if (count1 >= MAX_DIFF_LINES || count2 >= MAX_DIFF_LINES) {
            FlushDiffBlock(file1, file2, block1, &count1, block2, &count2, showLineNumbers, abbreviate);
            wprintf(L"Resync failed. Files are too different.\n");
            break;
        }
    }
    free(q1);
    free(q2);

    free(block1);
    free(block2);
    free(l1);
    free(l2);
    fclose(f1);
    fclose(f2);

    if (readError) {
        wprintf(L"diff: input contains a line exceeding %d characters\n", MAX_CMD_LEN - 1);
        return 2;
    }
    if (diffs == 0) {
        wprintf(L"FC: no differences encountered\n");
        return 0;
    }
    return 1;
}

int Builtin_Diff(wchar_t *args) {
    wchar_t file1[MAX_PATH_LEN] = {0}, file2[MAX_PATH_LEN] = {0};
    bool showLineNumbers = false;
    bool ignoreCase = false;
    bool binaryMode = false;
    bool abbreviate = false;
    bool compressWhitespace = false;

    if (args && *args) {
        wchar_t *cursor = args;
        wchar_t token[MAX_PATH_LEN];
        while (ReadTokenEx(&cursor, token, _countof(token), true)) {
            if (_wcsicmp(token, L"/n") == 0 || _wcsicmp(token, L"-n") == 0) {
                showLineNumbers = true;
            } else if (_wcsicmp(token, L"/c") == 0 || _wcsicmp(token, L"-c") == 0 ||
                       _wcsicmp(token, L"/i") == 0 || _wcsicmp(token, L"-i") == 0) {
                ignoreCase = true;
            } else if (_wcsicmp(token, L"/b") == 0 || _wcsicmp(token, L"-b") == 0) {
                binaryMode = true;
            } else if (_wcsicmp(token, L"/a") == 0 || _wcsicmp(token, L"-a") == 0) {
                abbreviate = true;
            } else if (_wcsicmp(token, L"/w") == 0 || _wcsicmp(token, L"-w") == 0) {
                compressWhitespace = true;
            } else if (_wcsicmp(token, L"/l") == 0 || _wcsicmp(token, L"-l") == 0) {
                binaryMode = false;
            } else if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"/h") == 0 ||
                       _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
                file1[0] = L'\0';
                break;
            } else if (!file1[0]) {
                wcscpy_s(file1, _countof(file1), token);
            } else if (!file2[0]) {
                wcscpy_s(file2, _countof(file2), token);
            }
        }
    }

    if (!file1[0] || !file2[0]) {
        wprintf(L"Compares two files or sets of files and displays the differences.\n\n"
                L"FILECOMP [/A] [/B] [/C] [/L] [/N] [/W] file1 file2\n"
                L"DIFF     [/A] [/B] [/C] [/L] [/N] [/W] file1 file2\n\n"
                L"  /A         Abbreviates the output of an ASCII comparison.\n"
                L"  /B         Performs a binary comparison.\n"
                L"  /C         Disregards the case of letters.\n"
                L"  /L         Compares files as ASCII text.\n"
                L"  /N         Displays line numbers on an ASCII comparison.\n"
                L"  /W         Compresses white space (tabs and spaces) for comparison.\n");
        return 1;
    }

    /* Wildcard comparison support */
    if (wcschr(file1, L'*') != NULL || wcschr(file1, L'?') != NULL) {
        wchar_t dir1[MAX_PATH_LEN] = {0};
        const wchar_t *slash = wcsrchr(file1, L'\\');
        if (!slash) slash = wcsrchr(file1, L'/');
        if (slash) {
            wcsncpy_s(dir1, _countof(dir1), file1, (size_t)(slash - file1 + 1));
        }

        DWORD f2Attr = GetFileAttributesW(file2);
        bool f2IsDir = (f2Attr != INVALID_FILE_ATTRIBUTES && (f2Attr & FILE_ATTRIBUTE_DIRECTORY) != 0);

        WIN32_FIND_DATAW fd;
        HANDLE hFind = FindFirstFileW(file1, &fd);
        if (hFind == INVALID_HANDLE_VALUE) {
            wprintf(L"Could not find matching files: %s\n", file1);
            return 2;
        }

        int totalDiffs = 0;
        int fileCount = 0;
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;

            wchar_t path1[MAX_PATH_LEN], path2[MAX_PATH_LEN];
            if (dir1[0]) {
                if (swprintf_s(path1, _countof(path1), L"%s%s", dir1, fd.cFileName) < 0) continue;
            } else wcscpy_s(path1, _countof(path1), fd.cFileName);

            if (f2IsDir) {
                size_t l = wcslen(file2);
                int prc = (l > 0 && (file2[l - 1] == L'\\' || file2[l - 1] == L'/'))
                    ? swprintf_s(path2, _countof(path2), L"%s%s", file2, fd.cFileName)
                    : swprintf_s(path2, _countof(path2), L"%s\\%s", file2, fd.cFileName);
                if (prc < 0) continue;
            } else {
                wcscpy_s(path2, _countof(path2), file2);
            }

            int res = DoSingleFileComp(path1, path2, showLineNumbers, ignoreCase, binaryMode, abbreviate, compressWhitespace);
            if (res != 0) totalDiffs++;
            fileCount++;
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);

        if (fileCount == 0) {
            wprintf(L"Could not find matching files: %s\n", file1);
            return 2;
        }
        return totalDiffs == 0 ? 0 : 1;
    }

    return DoSingleFileComp(file1, file2, showLineNumbers, ignoreCase, binaryMode, abbreviate, compressWhitespace);
}

static int FoldAsciiCase(int c) {
    return (c >= 'a' && c <= 'z') ? c - ('a' - 'A') : c;
}

int Builtin_Comp(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t file1[MAX_PATH_LEN] = {0};
    wchar_t file2[MAX_PATH_LEN] = {0};
    bool showDecimal = false;
    bool showAscii = false;
    bool showLines = false;
    bool ignoreCase = false;
    long long maxBytes = -1;
    const int maxMismatches = 10;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"/d") == 0 || _wcsicmp(token, L"-d") == 0) {
            showDecimal = true;
        } else if (_wcsicmp(token, L"/a") == 0 || _wcsicmp(token, L"-a") == 0) {
            showAscii = true;
        } else if (_wcsicmp(token, L"/l") == 0 || _wcsicmp(token, L"-l") == 0) {
            showLines = true;
        } else if (_wcsicmp(token, L"/c") == 0 || _wcsicmp(token, L"-c") == 0) {
            ignoreCase = true;
        } else if (_wcsnicmp(token, L"/n=", 3) == 0 || _wcsnicmp(token, L"-n=", 3) == 0) {
            maxBytes = _wtoll(token + 3);
            if (maxBytes <= 0) {
                wprintf(L"Invalid number of bytes: %s\n", token + 3);
                return 1;
            }
        } else if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-?") == 0 ||
                   _wcsicmp(token, L"/h") == 0 || _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"Compares the contents of two files or sets of files.\n\n"
                    L"COMP [data1] [data2] [/D] [/A] [/L] [/N=number] [/C]\n\n"
                    L"  data1       Specifies the location and name of the first file to compare.\n"
                    L"  data2       Specifies the location and name of the second file.\n"
                    L"  /D          Displays differences in decimal format.\n"
                    L"  /A          Displays differences in ASCII characters.\n"
                    L"  /L          Displays the line numbers where differences occur.\n"
                    L"  /N=number   Compares only the first specified number of bytes of each file.\n"
                    L"  /C          Disregards the case of ASCII letters when comparing files.\n");
            return 0;
        } else if (!file1[0]) {
            wcscpy_s(file1, _countof(file1), token);
        } else if (!file2[0]) {
            wcscpy_s(file2, _countof(file2), token);
        }
    }

    if (!file1[0] || !file2[0]) {
        wprintf(L"Usage: comp <file1> <file2> [/D] [/A] [/L] [/N=number] [/C]\n");
        return 1;
    }

    FILE *f1 = NULL, *f2 = NULL;
    if (_wfopen_s(&f1, file1, L"rb") != 0 || !f1) {
        wprintf(L"Can't find/open file: %s\n", file1);
        return 2;
    }
    if (_wfopen_s(&f2, file2, L"rb") != 0 || !f2) {
        fclose(f1);
        wprintf(L"Can't find/open file: %s\n", file2);
        return 2;
    }

    _fseeki64(f1, 0, SEEK_END);
    _fseeki64(f2, 0, SEEK_END);
    long long len1 = _ftelli64(f1);
    long long len2 = _ftelli64(f2);
    _fseeki64(f1, 0, SEEK_SET);
    _fseeki64(f2, 0, SEEK_SET);

    long long cmpLen1 = (maxBytes >= 0 && len1 > maxBytes) ? maxBytes : len1;
    long long cmpLen2 = (maxBytes >= 0 && len2 > maxBytes) ? maxBytes : len2;
    bool sizeDiff = cmpLen1 != cmpLen2;

    if (sizeDiff) {
        wprintf(L"Files are different sizes.\n");
    }

    wprintf(L"Comparing %s and %s...\n", file1, file2);

    long long offset = 0;
    long long lineNo = 1;
    int mismatches = 0;
    int c1 = 0, c2 = 0;

    while (!g_Interrupted && (maxBytes < 0 || offset < maxBytes)) {
        c1 = fgetc(f1);
        c2 = fgetc(f2);
        if (c1 == EOF || c2 == EOF) break;

        bool same = ignoreCase ? (FoldAsciiCase(c1) == FoldAsciiCase(c2)) : (c1 == c2);
        if (!same) {
            mismatches++;
            if (showLines) {
                wprintf(L"Compare error at LINE %lld\n", lineNo);
            } else if (showDecimal) {
                wprintf(L"Compare error at OFFSET %lld\n", offset);
            } else {
                wprintf(L"Compare error at OFFSET %llX\n", offset);
            }
            if (showDecimal) {
                wprintf(L"file1 = %d\nfile2 = %d\n", c1, c2);
            } else {
                wprintf(L"file1 = %02X", (unsigned char)c1);
                if (showAscii) {
                    wprintf(L" '%c'", isprint(c1) ? c1 : '.');
                }
                wprintf(L"\nfile2 = %02X", (unsigned char)c2);
                if (showAscii) {
                    wprintf(L" '%c'", isprint(c2) ? c2 : '.');
                }
                wprintf(L"\n");
            }

            if (mismatches >= maxMismatches) {
                wprintf(L"%d Mismatches - ending compare\n", maxMismatches);
                break;
            }
        }
        if (c1 == '\n') lineNo++;
        offset++;
    }

    if (mismatches == 0 && !sizeDiff) {
        wprintf(L"Files compare OK\n");
    }

    fclose(f1);
    fclose(f2);
    return (mismatches == 0 && !sizeDiff) ? 0 : 1;
}

int Builtin_Xxd(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t filePath[MAX_PATH_LEN] = {0};
    size_t maxBytes = 0;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (wcscmp(token, L"-l") == 0) {
            wchar_t nstr[32];
            if (!ReadTokenEx(&cursor, nstr, _countof(nstr), true)) return 1;
            maxBytes = (size_t)_wtoll(nstr);
        } else if (!filePath[0]) {
            wcscpy_s(filePath, _countof(filePath), token);
        }
    }

    FILE *f = stdin;
    if (filePath[0]) {
        if (_wfopen_s(&f, filePath, L"rb") != 0 || !f) {
            wprintf(L"Could not open %s.\n", filePath);
            return 1;
        }
    }

    uint8_t buf[16];
    size_t offset = 0;
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (maxBytes > 0 && offset + n > maxBytes) {
            n = maxBytes - offset;
        }
        wprintf(L"%08zx: ", offset);
        for (size_t i = 0; i < 16; i++) {
            if (i < n) wprintf(L"%02x", buf[i]);
            else wprintf(L"  ");
            if (i % 2 == 1) wprintf(L" ");
        }
        wprintf(L" ");
        for (size_t i = 0; i < n; i++) {
            wchar_t c = (buf[i] >= 32 && buf[i] <= 126) ? (wchar_t)buf[i] : L'.';
            wprintf(L"%c", c);
        }
        wprintf(L"\n");
        offset += n;
        if (maxBytes > 0 && offset >= maxBytes) break;
    }

    if (f != stdin) fclose(f);
    return 0;
}

int Builtin_Strings(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t filePath[MAX_PATH_LEN] = {0};
    size_t minLen = 4;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (wcscmp(token, L"-n") == 0) {
            wchar_t nstr[32];
            if (!ReadTokenEx(&cursor, nstr, _countof(nstr), true)) return 1;
            minLen = (size_t)_wtoll(nstr);
            if (minLen < 1) minLen = 1;
        } else if (!filePath[0]) {
            wcscpy_s(filePath, _countof(filePath), token);
        }
    }

    if (!filePath[0]) {
        wprintf(L"Usage: strings [-n min_len] <file>\n");
        return 1;
    }

    FILE *f = NULL;
    if (_wfopen_s(&f, filePath, L"rb") != 0 || !f) {
        wprintf(L"Could not open %s.\n", filePath);
        return 1;
    }

    char buf[1024];
    size_t len = 0;
    int ch;
    while ((ch = fgetc(f)) != EOF) {
        if ((ch >= 32 && ch <= 126) || ch == '\t') {
            if (len < sizeof(buf) - 1) buf[len++] = (char)ch;
        } else {
            if (len >= minLen) {
                buf[len] = '\0';
                wprintf(L"%S\n", buf);
            }
            len = 0;
        }
    }
    if (len >= minLen) {
        buf[len] = '\0';
        wprintf(L"%S\n", buf);
    }

    fclose(f);
    return 0;
}

int Builtin_More(wchar_t *args) {
    wchar_t filePath[MAX_PATH_LEN] = {0};
    if (args && *args) {
        wchar_t *cursor = args;
        wchar_t token[MAX_PATH_LEN];
        while (ReadTokenEx(&cursor, token, _countof(token), true)) {
            if (_wcsicmp(token, L"/c") == 0 || _wcsicmp(token, L"/e") == 0 ||
                _wcsicmp(token, L"/p") == 0 || _wcsicmp(token, L"/s") == 0 ||
                _wcsicmp(token, L"-c") == 0 || _wcsicmp(token, L"-e") == 0) {
                continue;
            } else if (token[0] == L'+' && iswdigit(token[1])) {
                continue;
            } else if (!filePath[0]) {
                wcscpy_s(filePath, _countof(filePath), token);
            }
        }
    }

    FILE *f = stdin;
    if (filePath[0]) {
        if (_wfopen_s(&f, filePath, L"rt, ccs=UTF-8") != 0 || !f) {
            wprintf(L"Could not open %s.\n", filePath);
            return 1;
        }
    }

    int pageRows = 24;
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetConsoleScreenBufferInfo(hOut, &csbi)) {
        int rows = (int)(csbi.srWindow.Bottom - csbi.srWindow.Top);
        if (rows > 4) pageRows = rows - 1;
    }
    bool interactiveOut = _isatty(_fileno(stdout)) != 0;

    wchar_t *line = NULL;
    size_t lineCap = 0;
    int lineStatus = 0;

    int printedInPage = 0;
    while (!g_Interrupted && (lineStatus = ReadWideLine(f, &line, &lineCap)) > 0) {
        fputws(line, stdout);
        printedInPage++;
        if (interactiveOut && printedInPage >= pageRows) {
            wprintf(L"-- More -- (Space: next page, Enter: next line, Q: quit)");
            fflush(stdout);
            wint_t ch = _getwch();
            wprintf(L"\r                                                         \r");
            if (ch == L'q' || ch == L'Q' || ch == 3 || ch == 27) break;
            if (ch == L'\r' || ch == L'\n') {
                printedInPage = pageRows - 1;
            } else {
                printedInPage = 0;
            }
        }
    }

    free(line);
    if (f != stdin) fclose(f);
    return lineStatus < 0 ? 1 : 0;
}

static void SedUnescapeDelim(wchar_t *str, wchar_t delim) {
    wchar_t *r = str, *w = str;
    while (*r) {
        if (*r == L'\\' && *(r + 1) == delim) {
            *w++ = delim;
            r += 2;
        } else {
            *w++ = *r++;
        }
    }
    *w = L'\0';
}

int Builtin_Sed(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t expr[512] = {0};
    wchar_t filePaths[64][MAX_PATH_LEN] = {{0}};
    wchar_t backupSuffix[64] = {0};
    bool inPlace = false;
    bool dryRun = false;
    bool silent = false;
    bool haveExpressionOption = false;
    bool endOfOptions = false;
    size_t fileCount = 0;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (!endOfOptions && wcscmp(token, L"--") == 0) {
            endOfOptions = true;
        } else if (!endOfOptions && wcscmp(token, L"-n") == 0) {
            silent = true;
        } else if (!endOfOptions && wcscmp(token, L"-e") == 0) {
            if (haveExpressionOption || !ReadTokenEx(&cursor, token, _countof(token), true)) {
                fwprintf(stderr, L"sed: -e requires an argument\n");
                return 2;
            }
            wcsncpy_s(expr, _countof(expr), token, _TRUNCATE);
            haveExpressionOption = true;
        } else if (!endOfOptions && (wcscmp(token, L"-i") == 0 || _wcsicmp(token, L"--in-place") == 0)) {
            inPlace = true;
        } else if (!endOfOptions && wcsncmp(token, L"-i", 2) == 0 && token[2] != L'\0') {
            inPlace = true;
            wcsncpy_s(backupSuffix, _countof(backupSuffix), token + 2, _TRUNCATE);
        } else if (!endOfOptions && _wcsnicmp(token, L"--in-place=", 11) == 0) {
            inPlace = true;
            wcsncpy_s(backupSuffix, _countof(backupSuffix), token + 11, _TRUNCATE);
        } else if (!endOfOptions && (_wcsicmp(token, L"/dryrun") == 0 || _wcsicmp(token, L"--dry-run") == 0 ||
                   _wcsicmp(token, L"/whatif") == 0 || _wcsicmp(token, L"--what-if") == 0)) {
            dryRun = true;
        } else if (!endOfOptions && token[0] == L'-' && token[1] != L'\0') {
            fwprintf(stderr, L"sed: invalid option -- %s\n", token + 1);
            return 2;
        } else if (!expr[0]) {
            wcsncpy_s(expr, _countof(expr), token, _TRUNCATE);
        } else {
            if (fileCount >= _countof(filePaths)) {
                fwprintf(stderr, L"sed: too many input files\n");
                return 2;
            }
            wcsncpy_s(filePaths[fileCount++], MAX_PATH_LEN, token, _TRUNCATE);
        }
    }

    if (expr[0] != L's' || !expr[1]) {
        wprintf(L"Usage: sed [-i[suffix]] [/dryrun] \"s/<old>/<new>/[g][i]\" [file]\n");
        return 2;
    }

    wchar_t delim = expr[1];
    wchar_t *p1 = expr + 2;
    wchar_t *p2 = NULL;
    for (wchar_t *scan = p1; *scan; scan++) {
        if (*scan == delim) {
            size_t bs = 0;
            for (const wchar_t *b = scan; b > p1 && *(b - 1) == L'\\'; b--) bs++;
            if ((bs % 2) == 0) {
                p2 = scan;
                break;
            }
        }
    }
    if (!p2) {
        wprintf(L"Usage: sed [-i] \"s/<old>/<new>/[g][i]\" [file]\n");
        return 2;
    }
    *p2 = L'\0';
    wchar_t *p3 = NULL;
    for (wchar_t *scan = p2 + 1; *scan; scan++) {
        if (*scan == delim) {
            size_t bs = 0;
            for (const wchar_t *b = scan; b > (p2 + 1) && *(b - 1) == L'\\'; b--) bs++;
            if ((bs % 2) == 0) {
                p3 = scan;
                break;
            }
        }
    }
    const wchar_t *flags = L"";
    if (p3) {
        *p3 = L'\0';
        flags = p3 + 1;
    }

    SedUnescapeDelim(p1, delim);
    SedUnescapeDelim(p2 + 1, delim);

    const wchar_t *oldPat = p1;
    const wchar_t *newPat = p2 + 1;
    size_t oldLen = wcslen(oldPat);
    if (oldLen == 0) return 1;

    bool global = false, ignoreCase = false, printMatch = false;
    for (size_t i = 0; flags[i]; i++) {
        if (towlower(flags[i]) == L'g') global = true;
        else if (towlower(flags[i]) == L'i') ignoreCase = true;
        else if (towlower(flags[i]) == L'p') printMatch = true;
        else {
            fwprintf(stderr, L"sed: unknown flag: %c\n", flags[i]);
            return 2;
        }
    }

    if (backupSuffix[0] && (wcspbrk(backupSuffix, L"\\/:") != NULL || wcsstr(backupSuffix, L"..") != NULL)) {
        wprintf(L"sed: invalid backup suffix '%s' (path separators not allowed).\n", backupSuffix);
        return 1;
    }

    if (inPlace && fileCount == 0) {
        wprintf(L"sed -i requires a file path.\n");
        return 1;
    }
    if (fileCount == 0) {
        wcscpy_s(filePaths[fileCount++], MAX_PATH_LEN, L"-");
    }

    for (size_t fileIndex = 0; fileIndex < fileCount; fileIndex++) {
        wchar_t *filePath = filePaths[fileIndex];
        if (inPlace && (wcslen(filePath) + wcslen(backupSuffix) + 6 >= MAX_PATH_LEN)) {
            wprintf(L"sed: file path too long for in-place edit.\n");
            return 1;
        }

        if (inPlace && XdelIsProtectedSystemPath(filePath, L"*", true)) {
            wprintf(L"sed: Security guard blocked in-place modification on protected path '%s'.\n", filePath);
            return 1;
        }

        FILE *f = stdin;
        if (wcscmp(filePath, L"-") != 0) {
            if (_wfopen_s(&f, filePath, L"rt, ccs=UTF-8") != 0 || !f) {
                wprintf(L"Could not open %s.\n", filePath);
                return 1;
            }
        } else if (inPlace) {
            wprintf(L"sed -i requires a file path; '-' is not supported.\n");
            return 1;
        }

        if (inPlace && dryRun) {
            fclose(f);
            wprintf(L"  [DRY-RUN] Would edit in-place: %s%s%s\n",
                    filePath,
                    backupSuffix[0] ? L" (backup: " : L"",
                    backupSuffix[0] ? backupSuffix : L"");
            continue;
        }

        wchar_t tempOut[MAX_PATH_LEN] = {0};
        FILE *out = stdout;
        if (inPlace) {
            swprintf_s(tempOut, _countof(tempOut), L"%s.tmp", filePath);
            if (_wfopen_s(&out, tempOut, L"wt, ccs=UTF-8") != 0 || !out) {
                fclose(f);
                return 1;
            }
        }

        size_t lineCap = 0;
        wchar_t *line = NULL;
        size_t resCap = MAX_CMD_LEN;
        wchar_t *res = (wchar_t *)calloc(resCap, sizeof(wchar_t));
        if (!res) {
            free(line);
            if (f != stdin) fclose(f);
            if (inPlace) {
                fclose(out);
                DeleteFileW(tempOut);
            }
            return 1;
        }

        int lineStatus = 0;
        while (!g_Interrupted && (lineStatus = ReadWideLine(f, &line, &lineCap)) > 0) {
        size_t resLen = 0;
        res[0] = L'\0';
        const wchar_t *scan = line;
        bool replacedOnce = false;
        while (*scan) {
            const wchar_t *match = NULL;
            if (!replacedOnce || global) {
                match = ignoreCase ? FindSubstringI(scan, oldPat) : wcsstr(scan, oldPat);
            }
            if (!match) {
                size_t scanLen = wcslen(scan);
                while (resLen + scanLen + 1 > resCap) {
                    size_t nextCap = resCap * 2;
                    wchar_t *newRes = (wchar_t *)realloc(res, nextCap * sizeof(wchar_t));
                    if (!newRes) break;
                    res = newRes;
                    resCap = nextCap;
                }
                if (resLen + scanLen + 1 <= resCap) {
                    memcpy(res + resLen, scan, scanLen * sizeof(wchar_t));
                    resLen += scanLen;
                    res[resLen] = L'\0';
                }
                break;
            }
            size_t segLen = (size_t)(match - scan);
            size_t replacementLen = 0;
            for (const wchar_t *rp = newPat; *rp; rp++) {
                if (*rp == L'\\' && rp[1] == L'&') {
                    replacementLen++;
                    rp++;
                } else if (*rp == L'&') {
                    replacementLen += oldLen;
                } else {
                    replacementLen++;
                }
            }
            while (resLen + segLen + replacementLen + 1 > resCap) {
                size_t nextCap = resCap * 2;
                wchar_t *newRes = (wchar_t *)realloc(res, nextCap * sizeof(wchar_t));
                if (!newRes) break;
                res = newRes;
                resCap = nextCap;
            }
            if (resLen + segLen + replacementLen + 1 <= resCap) {
                if (segLen > 0) {
                    memcpy(res + resLen, scan, segLen * sizeof(wchar_t));
                    resLen += segLen;
                }
                for (const wchar_t *rp = newPat; *rp; rp++) {
                    if (*rp == L'\\' && rp[1] == L'&') {
                        res[resLen++] = L'&';
                        rp++;
                    } else if (*rp == L'&') {
                        memcpy(res + resLen, match, oldLen * sizeof(wchar_t));
                        resLen += oldLen;
                    } else {
                        res[resLen++] = *rp;
                    }
                }
                res[resLen] = L'\0';
            }
            scan = match + oldLen;
            replacedOnce = true;
        }
        if (!silent && fputws(res, out) == WEOF) lineStatus = -1;
        if (printMatch && replacedOnce && silent && fputws(res, out) == WEOF) lineStatus = -1;
        if (printMatch && replacedOnce && !silent && fputws(res, out) == WEOF) lineStatus = -1;
        }
        free(line);
        free(res);

        if (f != stdin) fclose(f);
        bool writeFailed = lineStatus < 0 || (inPlace && ferror(out));
        if (inPlace) {
            if (fclose(out) != 0) writeFailed = true;
            if (g_Interrupted || writeFailed) {
                DeleteFileW(tempOut);
            } else {
                if (backupSuffix[0]) {
                    wchar_t bakPath[MAX_PATH_LEN];
                    if (swprintf_s(bakPath, _countof(bakPath), L"%s%s", filePath, backupSuffix) < 0 ||
                        !CopyFileW(filePath, bakPath, FALSE)) {
                        DeleteFileW(tempOut);
                        return 1;
                    }
                }
                if (!MoveFileExW(tempOut, filePath, MOVEFILE_REPLACE_EXISTING)) {
                    DeleteFileW(tempOut);
                    return 1;
                }
                CmdcWriteAuditLog(L"sed", L"INPLACE_EDIT", filePath);
            }
        }
        if (writeFailed || g_Interrupted) return 1;
    }
    return 0;
}

static void FormatSeqValue(long long v, size_t width, wchar_t *out, size_t outCap) {
    wchar_t num[64];
    swprintf_s(num, _countof(num), L"%lld", v);
    size_t len = wcslen(num);
    if (len >= width) {
        wcscpy_s(out, outCap, num);
        return;
    }
    size_t pad = width - len;
    size_t pos = 0;
    if (num[0] == L'-') {
        out[pos++] = L'-';
        len--;
        memmove(num, num + 1, (len + 1) * sizeof(wchar_t));
    }
    for (size_t i = 0; i < pad && pos + len + 1 < outCap; i++) out[pos++] = L'0';
    wcsncpy_s(out + pos, outCap - pos, num, _TRUNCATE);
}

static bool IsValidSeqFormat(const wchar_t *fmt) {
    size_t conversions = 0;
    const wchar_t *p = fmt;
    while ((p = wcschr(p, L'%')) != NULL) {
        if (p[1] == L'%') {
            p += 2;
            continue;
        }
        conversions++;
        p++;
        while (*p && wcschr(L"-+ #0", *p)) p++;
        long w = 0;
        while (*p && iswdigit(*p)) {
            w = w * 10 + (*p - L'0');
            if (w > 64) return false;
            p++;
        }
        if (*p == L'.') {
            p++;
            long prec = 0;
            while (*p && iswdigit(*p)) {
                prec = prec * 10 + (*p - L'0');
                if (prec > 64) return false;
                p++;
            }
        }
        if (!*p || !wcschr(L"eEfFgGaA", *p)) return false;
        p++;
    }
    return conversions == 1;
}

static int RunSeqFormatted(wchar_t *cursor, const wchar_t *separator, const wchar_t *format) {
    double nums[3];
    size_t numCount = 0;
    wchar_t t[64];
    while (numCount < 3 && ReadTokenEx(&cursor, t, _countof(t), true)) {
        wchar_t *end = NULL;
        nums[numCount] = wcstod(t, &end);
        if (end == t || *end != L'\0') {
            wprintf(L"Usage: seq [-w] [-s string] [-f format] [first [step]] <last>\n");
            return 1;
        }
        numCount++;
    }
    if (numCount == 0) {
        wprintf(L"Usage: seq [-w] [-s string] [-f format] [first [step]] <last>\n");
        return 1;
    }

    double first = 1.0, step = 1.0, last = nums[0];
    if (numCount == 2) {
        first = nums[0];
        last = nums[1];
        step = (first <= last) ? 1.0 : -1.0;
    } else if (numCount == 3) {
        first = nums[0];
        step = nums[1];
        last = nums[2];
    }
    if (step == 0.0) return 1;

    double span = (last - first) / step;
    if (span < 0.0) return 0;
    if (!isfinite(span) || span > 9.0e15) return 1;
    long long count = (long long)floor(span + 1e-9) + 1;

    wchar_t buf[256];
    for (long long i = 0; i < count && !g_Interrupted; i++) {
        double v = first + (double)i * step;
        if (fabs(v) < 1e-12) v = 0.0;
        if (i > 0) wprintf(L"%s", separator);
        swprintf_s(buf, _countof(buf), format, v);
        wprintf(L"%s", buf);
    }
    if (count > 0) wprintf(L"\n");
    return 0;
}

int Builtin_Seq(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t t[64];
    wchar_t separator[64] = L"\n";
    wchar_t format[256] = {0};
    bool hasFormat = false;
    bool equalWidth = false;
    long long nums[3];
    size_t numCount = 0;

    for (;;) {
        const wchar_t *save = cursor;
        if (!ReadTokenEx(&cursor, t, _countof(t), true)) break;
        if (t[0] == L'-' && t[1] == L'w' && t[2] == L'\0') {
            equalWidth = true;
        } else if (t[0] == L'-' && t[1] == L's') {
            if (t[2] != L'\0') {
                wcscpy_s(separator, _countof(separator), t + 2);
            } else if (!ReadTokenEx(&cursor, separator, _countof(separator), true)) {
                wprintf(L"Usage: seq [-w] [-s string] [-f format] [first [step]] <last>\n");
                return 1;
            }
        } else if (t[0] == L'-' && t[1] == L'f') {
            if (t[2] != L'\0') {
                wcscpy_s(format, _countof(format), t + 2);
            } else if (!ReadTokenEx(&cursor, format, _countof(format), true)) {
                wprintf(L"Usage: seq [-w] [-s string] [-f format] [first [step]] <last>\n");
                return 1;
            }
            hasFormat = true;
        } else {
            cursor = (wchar_t *)save;
            break;
        }
    }

    if (hasFormat) {
        if (!IsValidSeqFormat(format)) {
            wprintf(L"Usage: seq [-w] [-s string] [-f format] [first [step]] <last>\n");
            return 1;
        }
        return RunSeqFormatted(cursor, separator, format);
    }

    while (numCount < 3 && ReadTokenEx(&cursor, t, _countof(t), true)) {
        if (!ParseSignedInteger(t, &nums[numCount])) {
            wprintf(L"Usage: seq [-w] [-s string] [first [step]] <last>\n");
            return 1;
        }
        numCount++;
    }
    if (numCount == 0) {
        wprintf(L"Usage: seq [-w] [-s string] [first [step]] <last>\n");
        return 1;
    }

    long long first = 1, step = 1, last = nums[0];
    if (numCount == 2) {
        first = nums[0];
        last = nums[1];
        step = (first <= last) ? 1 : -1;
    } else if (numCount == 3) {
        first = nums[0];
        step = nums[1];
        last = nums[2];
        if (step == 0) return 1;
    }

    size_t width = 0;
    if (equalWidth) {
        wchar_t a[64], b[64];
        swprintf_s(a, _countof(a), L"%lld", first);
        swprintf_s(b, _countof(b), L"%lld", last);
        size_t la = wcslen(a), lb = wcslen(b);
        width = la > lb ? la : lb;
    }

    bool any = false;
    wchar_t buf[96];
    if (step > 0) {
        for (long long v = first; v <= last && !g_Interrupted; v += step) {
            if (any) wprintf(L"%s", separator);
            FormatSeqValue(v, width, buf, _countof(buf));
            wprintf(L"%s", buf);
            any = true;
            if (v > LLONG_MAX - step) break;
        }
    } else {
        for (long long v = first; v >= last && !g_Interrupted; v += step) {
            if (any) wprintf(L"%s", separator);
            FormatSeqValue(v, width, buf, _countof(buf));
            wprintf(L"%s", buf);
            any = true;
            if (v < LLONG_MIN - step) break;
        }
    }
    if (any) wprintf(L"\n");
    return 0;
}

/* A logical page delimiter is the two-character pair repeated 3 (header), 2 (body) or 1 (footer) times.
   Returns the section (0 body, 1 header, 2 footer) or -1 when the line is not a delimiter. */
static int NlDelimiterSection(const wchar_t *line, const wchar_t *pair) {
    size_t len = wcslen(line);
    for (int reps = 3; reps >= 1; reps--) {
        if (len != (size_t)reps * 2) continue;
        bool match = true;
        for (int i = 0; i < reps && match; i++) {
            match = wcsncmp(line + 2 * i, pair, 2) == 0;
        }
        if (match) return reps == 3 ? 1 : reps == 2 ? 0 : 2;
    }
    return -1;
}

int Builtin_Nl(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t filePath[MAX_PATH_LEN] = {0};
    wchar_t separator[64] = L"\t";
    wchar_t format[8] = L"rn";
    wchar_t bodyType = L't';
    wchar_t headerType = L'n';
    wchar_t footerType = L'n';
    wchar_t delimPair[2] = {L'\\', L':'};
    long long blankLines = 1;
    wchar_t bodyPattern[MAX_PATH_LEN] = {0};
    bool restartNumbering = true;
    long long start = 1, incr = 1;
    size_t width = 6;

    for (;;) {
        const wchar_t *save = cursor;
        if (!ReadTokenEx(&cursor, token, _countof(token), true)) break;
        if (token[0] != L'-' || token[1] == L'\0' || wcschr(L"bnswvipdhfl", token[1]) == NULL) {
            cursor = (wchar_t *)save;
            break;
        }
        wchar_t opt = token[1];
        if (opt == L'p') {
            restartNumbering = false;
            continue;
        }

        wchar_t val[MAX_PATH_LEN] = {0};
        if (token[2] != L'\0') {
            wcscpy_s(val, _countof(val), token + 2);
        } else if (!ReadTokenEx(&cursor, val, _countof(val), true)) {
            wprintf(L"Usage: nl [-b a|t|n|pREGEX] [-h a|t|n] [-f a|t|n] [-d xx] [-l num] [-n ln|rn|rz] [-s sep] [-w width] [-v start] [-i incr] [-p] [file]\n");
            return 1;
        }

        if (opt == L'b' && val[0] == L'p') {
            bodyType = L'p';
            wcscpy_s(bodyPattern, _countof(bodyPattern), val + 1);
        } else if (opt == L'b' || opt == L'h' || opt == L'f') {
            if (wcslen(val) != 1 || wcschr(L"atn", val[0]) == NULL) {
                wprintf(L"Usage: nl [-b a|t|n|pREGEX] [-h a|t|n] [-f a|t|n] [-d xx] [-l num] [-n ln|rn|rz] [-s sep] [-w width] [-v start] [-i incr] [-p] [file]\n");
                return 1;
            }
            if (opt == L'b') bodyType = val[0];
            else if (opt == L'h') headerType = val[0];
            else footerType = val[0];
        } else if (opt == L'd') {
            size_t dl = wcslen(val);
            if (dl == 1) {
                delimPair[0] = val[0];
                delimPair[1] = L':';
            } else if (dl == 2) {
                delimPair[0] = val[0];
                delimPair[1] = val[1];
            } else {
                wprintf(L"Usage: nl [-b a|t|n|pREGEX] [-h a|t|n] [-f a|t|n] [-d xx] [-l num] [-n ln|rn|rz] [-s sep] [-w width] [-v start] [-i incr] [-p] [file]\n");
                return 1;
            }
        } else if (opt == L'n') {
            if (wcscmp(val, L"ln") != 0 && wcscmp(val, L"rn") != 0 && wcscmp(val, L"rz") != 0) {
                wprintf(L"Usage: nl [-b a|t|n|pREGEX] [-h a|t|n] [-f a|t|n] [-d xx] [-l num] [-n ln|rn|rz] [-s sep] [-w width] [-v start] [-i incr] [-p] [file]\n");
                return 1;
            }
            wcscpy_s(format, _countof(format), val);
        } else if (opt == L's') {
            wcsncpy_s(separator, _countof(separator), val, _TRUNCATE);
        } else {
            long long n = 0;
            if (!ParseSignedInteger(val, &n) || ((opt == L'w' || opt == L'l') && n < 1)) {
                wprintf(L"Usage: nl [-b a|t|n|pREGEX] [-h a|t|n] [-f a|t|n] [-d xx] [-l num] [-n ln|rn|rz] [-s sep] [-w width] [-v start] [-i incr] [-p] [file]\n");
                return 1;
            }
            if (opt == L'w') width = (n > 64) ? 64 : (size_t)n;
            else if (opt == L'v') start = n;
            else if (opt == L'i') incr = n;
            else if (opt == L'l') blankLines = n;
        }
    }
    if (cursor && *cursor) ParseSinglePath(cursor, filePath, _countof(filePath));

    FILE *f = stdin;
    if (filePath[0]) {
        if (_wfopen_s(&f, filePath, L"rt, ccs=UTF-8") != 0 || !f) {
            wprintf(L"Could not open %s.\n", filePath);
            return 1;
        }
    }

    RegexProgram *bodyRe = NULL;
    if (bodyType == L'p') {
        bodyRe = RegexCompile(bodyPattern);
        if (!bodyRe) {
            wprintf(L"nl: invalid regular expression '%s'\n", bodyPattern);
            if (f != stdin) fclose(f);
            return 1;
        }
    }

    wchar_t *line = NULL;
    size_t lineCap = 0;
    long long current = start;
    long long blankRun = 0;
    bool tooComplex = false;
    {
        int section = 0; /* 0 = body, 1 = header, 2 = footer */
        int lineStatus = 0;
        while (!g_Interrupted && (lineStatus = ReadWideLine(f, &line, &lineCap)) > 0) {
            size_t len = wcslen(line);
            bool hadNewline = len > 0 && line[len - 1] == L'\n';
            if (hadNewline) line[--len] = L'\0';
            int delim = NlDelimiterSection(line, delimPair);
            if (delim >= 0) {
                /* Logical page delimiters are consumed, not printed. */
                section = delim;
                blankRun = 0;
                if (restartNumbering) current = start;
                continue;
            }
            wchar_t type = section == 0 ? bodyType : section == 1 ? headerType : footerType;
            if (len == 0) blankRun++;
            else blankRun = 0;
            bool numbered;
            if (type == L'p') {
                int hit = RegexSearch(bodyRe, line);
                if (hit < 0) {
                    wprintf(L"nl: regular expression too complex '%s'\n", bodyPattern);
                    tooComplex = true;
                    break;
                }
                numbered = hit == 1;
            } else {
                numbered = type == L'a' ? (len > 0 || blankRun % blankLines == 0) : (type == L't' && len > 0);
            }
            if (numbered) {
                wchar_t num[96];
                if (wcscmp(format, L"ln") == 0) {
                    wchar_t digits[64];
                    swprintf_s(digits, _countof(digits), L"%lld", current);
                    swprintf_s(num, _countof(num), L"%-*s", (int)width, digits);
                } else if (wcscmp(format, L"rz") == 0) {
                    FormatSeqValue(current, width, num, _countof(num));
                } else {
                    wchar_t digits[64];
                    swprintf_s(digits, _countof(digits), L"%lld", current);
                    swprintf_s(num, _countof(num), L"%*s", (int)width, digits);
                }
                wprintf(L"%s%s%s", num, separator, line);
                current += incr;
            } else {
                wprintf(L"%*s%s%s", (int)width, L"", separator, line);
            }
            wprintf(L"\n");
        }
        free(line);
        if (lineStatus < 0) tooComplex = true;
    }
    if (f != stdin) fclose(f);
    RegexFree(bodyRe);
    return tooComplex ? 1 : 0;
}

int Builtin_Rev(wchar_t *args) {
    wchar_t filePath[MAX_PATH_LEN] = {0};
    if (args && *args) ParseSinglePath(args, filePath, _countof(filePath));

    FILE *f = stdin;
    if (filePath[0]) {
        if (_wfopen_s(&f, filePath, L"rt, ccs=UTF-8") != 0 || !f) {
            wprintf(L"Could not open %s.\n", filePath);
            return 1;
        }
    }

    wchar_t *line = NULL;
    size_t lineCap = 0;
    int lineStatus = 0;
    {
        while (!g_Interrupted && (lineStatus = ReadWideLine(f, &line, &lineCap)) > 0) {
            size_t len = wcslen(line);
            while (len > 0 && (line[len - 1] == L'\n' || line[len - 1] == L'\r')) line[--len] = L'\0';
            for (size_t i = len; i > 0; i--) {
                fputwc(line[i - 1], stdout);
            }
            fputwc(L'\n', stdout);
        }
        free(line);
    }
    if (f != stdin) fclose(f);
    return lineStatus < 0 ? 1 : 0;
}

int Builtin_Printf(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t fmt[1024] = {0};
    if (!ReadTokenEx(&cursor, fmt, _countof(fmt), true)) {
        wprintf(L"Usage: printf <format> [args ...]\n");
        return 1;
    }

    wchar_t (*arguments)[512] = (wchar_t (*)[512])calloc(64, sizeof(*arguments));
    if (!arguments) return 1;
    size_t argumentCount = 0;
    while (ReadTokenEx(&cursor, arguments[argumentCount], sizeof(arguments[0]) / sizeof(wchar_t), true)) {
        if (++argumentCount >= 64) break;
    }

    size_t argumentIndex = 0;
    bool firstPass = true;
    do {
        bool consumed = false;
        for (size_t i = 0; fmt[i]; i++) {
            if (fmt[i] == L'\\' && fmt[i + 1]) {
                i++;
                switch (fmt[i]) {
                    case L'n': fputwc(L'\n', stdout); break;
                    case L't': fputwc(L'\t', stdout); break;
                    case L'r': fputwc(L'\r', stdout); break;
                    case L'\\': fputwc(L'\\', stdout); break;
                    default: fputwc(fmt[i], stdout); break;
                }
            } else if (fmt[i] == L'%' && fmt[i + 1]) {
                i++;
                if (fmt[i] == L'%') {
                    fputwc(L'%', stdout);
                } else {
                    const wchar_t *arg = argumentIndex < argumentCount ?
                                          arguments[argumentIndex++] : L"";
                    consumed = true;
                    if (fmt[i] == L'd' || fmt[i] == L'i') {
                        wprintf(L"%lld", _wtoll(arg));
                    } else if (fmt[i] == L'x') {
                        wprintf(L"%llx", (unsigned long long)_wtoll(arg));
                    } else if (fmt[i] == L'X') {
                        wprintf(L"%llX", (unsigned long long)_wtoll(arg));
                    } else {
                        wprintf(L"%s", arg);
                    }
                }
            } else {
                fputwc(fmt[i], stdout);
            }
        }
        firstPass = false;
        if (!consumed) break;
    } while (argumentIndex < argumentCount);
    (void)firstPass;
    free(arguments);
    return 0;
}

static int PrintLineEndingsUsage(const wchar_t *verb) {
    wprintf(L"Usage: %s [-k] [-q] <file>\n"
            L"       %s [-k] [-q] -n <infile> <outfile>\n"
            L"   -k    Keep the original file's timestamps.\n"
            L"   -n    Write converted output to <outfile>, leaving <infile> unchanged.\n"
            L"   -q    Suppress error messages.\n",
            verb, verb);
    return 1;
}

int Builtin_LineEndings(wchar_t *args, bool toDos) {
    const wchar_t *verb = toDos ? L"unix2dos" : L"dos2unix";
    wchar_t filePath[MAX_PATH_LEN] = {0};
    wchar_t outPath[MAX_PATH_LEN] = {0};
    wchar_t token[MAX_PATH_LEN];
    bool keepDate = false, quiet = false, toNewFile = false;

    wchar_t *cursor = args;
    while (cursor && (*cursor == L' ' || *cursor == L'\t')) cursor++;
    if (cursor && *cursor == L'-') {
        while (cursor && *cursor == L'-' && ReadTokenEx(&cursor, token, _countof(token), true)) {
            if (wcscmp(token, L"-k") == 0) {
                keepDate = true;
            } else if (wcscmp(token, L"-q") == 0) {
                quiet = true;
            } else if (wcscmp(token, L"-n") == 0) {
                toNewFile = true;
            } else {
                return PrintLineEndingsUsage(verb);
            }
        }
        if (toNewFile) {
            if (!ReadTokenEx(&cursor, filePath, _countof(filePath), true) ||
                !ReadTokenEx(&cursor, outPath, _countof(outPath), true) || *cursor) {
                return PrintLineEndingsUsage(verb);
            }
        } else if (!ParseSinglePath(cursor, filePath, _countof(filePath))) {
            return PrintLineEndingsUsage(verb);
        }
    } else if (!ParseSinglePath(args, filePath, _countof(filePath))) {
        return PrintLineEndingsUsage(verb);
    }

    WIN32_FILE_ATTRIBUTE_DATA attr;
    bool hasTimes = false;
    if (keepDate) {
        if (!GetFileAttributesExW(filePath, GetFileExInfoStandard, &attr)) {
            if (!quiet) wprintf(L"Could not read timestamps of %s.\n", filePath);
            return 1;
        }
        hasTimes = true;
    }

    FILE *in = NULL;
    if (_wfopen_s(&in, filePath, L"rb") != 0 || !in) {
        if (!quiet) wprintf(L"Could not open %s.\n", filePath);
        return 1;
    }

    const wchar_t *target = toNewFile ? outPath : filePath;
    wchar_t tmpPath[MAX_PATH_LEN];
    if (swprintf_s(tmpPath, _countof(tmpPath), L"%s.eol.tmp", target) < 0) {
        fclose(in);
        if (!quiet) wprintf(L"Path too long: %s\n", target);
        return 1;
    }
    FILE *out = NULL;
    if (_wfopen_s(&out, tmpPath, L"wb") != 0 || !out) {
        fclose(in);
        if (!quiet) wprintf(L"Could not write %s.\n", tmpPath);
        return 1;
    }

    int ch, prev = 0;
    while ((ch = fgetc(in)) != EOF) {
        if (toDos) {
            if (ch == '\n' && prev != '\r') fputc('\r', out);
            fputc(ch, out);
        } else {
            if (ch == '\r') {
                int next = fgetc(in);
                if (next != '\n') fputc('\r', out);
                if (next != EOF) fputc(next, out);
                ch = next;
            } else {
                fputc(ch, out);
            }
        }
        prev = ch;
    }

    bool writeErr = (ferror(in) != 0 || ferror(out) != 0);
    fclose(in);
    fclose(out);
    if (writeErr) {
        DeleteFileW(tmpPath);
        if (!quiet) wprintf(L"Error during file conversion: %s\n", filePath);
        return 1;
    }
    if (!MoveFileExW(tmpPath, target, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmpPath);
        if (!quiet) wprintf(L"Could not write %s.\n", target);
        return 1;
    }
    if (hasTimes) {
        HANDLE h = CreateFileW(target, FILE_WRITE_ATTRIBUTES,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, 0, NULL);
        bool ok = h != INVALID_HANDLE_VALUE &&
                  SetFileTime(h, NULL, &attr.ftLastAccessTime, &attr.ftLastWriteTime);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        if (!ok) {
            if (!quiet) wprintf(L"Could not keep timestamps of %s.\n", target);
            return 1;
        }
    }
    return 0;
}

static int PrintSplitUsage(void) {
    wprintf(L"Usage: split [-l lines | -b bytes[k|m|g] | -n chunks] [-a suffix_length] <file> [prefix]\n");
    return 1;
}

static bool ParseSplitByteCount(const wchar_t *text, unsigned long long *out) {
    if (!text || *text < L'0' || *text > L'9') return false;
    unsigned long long v = 0;
    const wchar_t *p = text;
    while (*p >= L'0' && *p <= L'9') {
        unsigned long long d = (unsigned long long)(*p - L'0');
        if (v > (ULLONG_MAX - d) / 10) return false;
        v = v * 10 + d;
        p++;
    }
    unsigned long long mult = 1;
    if (*p) {
        if (p[1]) return false;
        switch (towlower(*p)) {
            case L'k': mult = 1024ULL; break;
            case L'm': mult = 1024ULL * 1024; break;
            case L'g': mult = 1024ULL * 1024 * 1024; break;
            default: return false;
        }
    }
    if (v > ULLONG_MAX / mult) return false;
    *out = v * mult;
    return true;
}

static bool SplitPartName(wchar_t *dst, size_t dstCount, const wchar_t *prefix,
                          size_t suffixLen, unsigned long long idx) {
    wchar_t suffix[16];
    for (size_t k = suffixLen; k-- > 0;) {
        suffix[k] = (wchar_t)(L'a' + idx % 26);
        idx /= 26;
    }
    if (idx != 0) return false;
    suffix[suffixLen] = L'\0';
    return swprintf_s(dst, dstCount, L"%s%s", prefix, suffix) >= 0;
}

static int SplitByBytes(FILE *in, const wchar_t *prefix, size_t suffixLen,
                        unsigned long long chunkBytes, unsigned long long chunkCount) {
    bool byCount = chunkCount > 0;
    if (byCount) {
        if (_fseeki64(in, 0, SEEK_END) != 0) return 1;
        long long total = _ftelli64(in);
        if (total < 0 || _fseeki64(in, 0, SEEK_SET) != 0) return 1;
        chunkBytes = (unsigned long long)total / chunkCount;
    }

    unsigned char buf[65536];
    for (unsigned long long idx = 0;; idx++) {
        if (byCount) {
            if (idx >= chunkCount) break;
        } else {
            int c = fgetc(in);
            if (c == EOF) break;
            ungetc(c, in);
        }

        wchar_t partName[MAX_PATH_LEN];
        if (!SplitPartName(partName, _countof(partName), prefix, suffixLen, idx)) {
            wprintf(L"split: too many files for suffix length %zu\n", suffixLen);
            return 1;
        }
        FILE *out = NULL;
        if (_wfopen_s(&out, partName, L"wb") != 0 || !out) return 1;

        bool unlimited = byCount && idx + 1 == chunkCount;
        unsigned long long written = 0;
        bool hasError = false;
        while (unlimited || written < chunkBytes) {
            size_t want = sizeof(buf);
            if (!unlimited && chunkBytes - written < want) want = (size_t)(chunkBytes - written);
            size_t n = fread(buf, 1, want, in);
            if (n == 0) break;
            if (fwrite(buf, 1, n, out) != n) {
                hasError = true;
                break;
            }
            written += n;
        }
        if (ferror(in)) hasError = true;
        if (fclose(out) != 0) hasError = true;
        if (hasError) return 1;
    }
    return 0;
}

int Builtin_Split(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t filePath[MAX_PATH_LEN] = {0};
    wchar_t prefix[MAX_PATH_LEN] = L"x";
    size_t linesPerPart = 1000;
    unsigned long long bytesPerPart = 0, chunkCount = 0;
    size_t suffixLen = 2;
    enum { SPLIT_LINES, SPLIT_BYTES, SPLIT_COUNT };
    int mode = SPLIT_LINES;
    bool modeSet = false;
    bool gotFile = false;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (wcscmp(token, L"-l") == 0 || wcscmp(token, L"-b") == 0 || wcscmp(token, L"-n") == 0) {
            wchar_t nstr[32];
            if (!ReadTokenEx(&cursor, nstr, _countof(nstr), true)) return 1;
            int newMode = token[1] == L'l' ? SPLIT_LINES : token[1] == L'b' ? SPLIT_BYTES : SPLIT_COUNT;
            if (modeSet && newMode != mode) return PrintSplitUsage();
            mode = newMode;
            modeSet = true;
            if (mode == SPLIT_LINES) {
                linesPerPart = (size_t)_wtoll(nstr);
                if (linesPerPart < 1) linesPerPart = 1;
            } else if (mode == SPLIT_BYTES) {
                if (!ParseSplitByteCount(nstr, &bytesPerPart) || bytesPerPart == 0) return PrintSplitUsage();
            } else {
                if (!ParseUnsignedCount(nstr, &chunkCount) || chunkCount == 0) return PrintSplitUsage();
            }
        } else if (wcscmp(token, L"-a") == 0) {
            wchar_t astr[32];
            unsigned long long len = 0;
            if (!ReadTokenEx(&cursor, astr, _countof(astr), true)) return 1;
            if (!ParseUnsignedCount(astr, &len) || len < 1 || len > 12) return PrintSplitUsage();
            suffixLen = (size_t)len;
        } else if (token[0] == L'-' && token[1] != L'\0') {
            return PrintSplitUsage();
        } else if (!gotFile) {
            wcscpy_s(filePath, _countof(filePath), token);
            gotFile = true;
        } else {
            wcscpy_s(prefix, _countof(prefix), token);
        }
    }

    if (!gotFile) return PrintSplitUsage();

    if (mode != SPLIT_LINES) {
        FILE *in = NULL;
        if (_wfopen_s(&in, filePath, L"rb") != 0 || !in) {
            wprintf(L"Could not open %s.\n", filePath);
            return 1;
        }
        int rc = SplitByBytes(in, prefix, suffixLen, bytesPerPart, mode == SPLIT_COUNT ? chunkCount : 0);
        fclose(in);
        return rc;
    }

    FILE *in = NULL;
    if (_wfopen_s(&in, filePath, L"rt, ccs=UTF-8") != 0 || !in) {
        wprintf(L"Could not open %s.\n", filePath);
        return 1;
    }

    wchar_t *line = NULL;
    size_t lineCap = 0;

    size_t partIdx = 0, curLines = 0;
    FILE *out = NULL;
    bool hasError = false;
    int lineStatus = 0;
    while ((lineStatus = ReadWideLine(in, &line, &lineCap)) > 0) {
        if (!out) {
            wchar_t partName[MAX_PATH_LEN];
            if (!SplitPartName(partName, _countof(partName), prefix, suffixLen, partIdx)) {
                wprintf(L"split: too many files for suffix length %zu\n", suffixLen);
                hasError = true;
                break;
            }
            if (_wfopen_s(&out, partName, L"wt, ccs=UTF-8") != 0 || !out) {
                hasError = true;
                break;
            }
            partIdx++;
            curLines = 0;
        }
        fputws(line, out);
        curLines++;
        if (curLines >= linesPerPart) {
            fclose(out);
            out = NULL;
        }
    }
    if (out) {
        if (ferror(out)) hasError = true;
        fclose(out);
    }
    if (ferror(in) || lineStatus < 0) hasError = true;
    free(line);
    fclose(in);
    return hasError ? 1 : 0;
}

int Builtin_Strip(wchar_t *args) {
    bool stripTrailingSpaces = true;
    bool stripTrailingBlankLines = true;
    bool sawStripFlag = false;
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t files[64][MAX_PATH_LEN];
    size_t fileCount = 0;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"-h") == 0 || _wcsicmp(token, L"--help") == 0) {
            wprintf(L"CommandCore STRIP / TRIM Whitespace Sanitizer\n\n"
                    L"STRIP [/T] [/B] <file ...>\n\n"
                    L"   /T, -t    Strip trailing whitespace from every line.\n"
                    L"   /B, -b    Strip trailing blank lines from end of file.\n"
                    L"   <file>    One or more files to sanitize in-place.\n");
            return 0;
        } else if (_wcsicmp(token, L"/t") == 0 || _wcsicmp(token, L"-t") == 0) {
            if (!sawStripFlag) {
                stripTrailingSpaces = false;
                stripTrailingBlankLines = false;
                sawStripFlag = true;
            }
            stripTrailingSpaces = true;
        } else if (_wcsicmp(token, L"/b") == 0 || _wcsicmp(token, L"-b") == 0) {
            if (!sawStripFlag) {
                stripTrailingSpaces = false;
                stripTrailingBlankLines = false;
                sawStripFlag = true;
            }
            stripTrailingBlankLines = true;
        } else if (token[0] != L'-' && token[0] != L'/') {
            if (fileCount < _countof(files)) {
                wcscpy_s(files[fileCount++], MAX_PATH_LEN, token);
            }
        }
    }

    if (fileCount == 0) {
        wchar_t *lineBuf = NULL;
        size_t lineCap = 0;
        int lineStatus = 0;
        size_t pendingBlankLines = 0;
        while ((lineStatus = ReadWideLine(stdin, &lineBuf, &lineCap)) > 0) {
            size_t len = wcslen(lineBuf);
            while (len > 0 && (lineBuf[len - 1] == L'\n' || lineBuf[len - 1] == L'\r')) lineBuf[--len] = L'\0';
            if (stripTrailingSpaces) {
                while (len > 0 && (lineBuf[len - 1] == L' ' || lineBuf[len - 1] == L'\t')) lineBuf[--len] = L'\0';
            }
            if (stripTrailingBlankLines && len == 0) {
                pendingBlankLines++;
            } else {
                while (pendingBlankLines-- > 0) wprintf(L"\n");
                pendingBlankLines = 0;
                wprintf(L"%s\n", lineBuf);
            }
        }
        free(lineBuf);
        return lineStatus < 0 ? 1 : 0;
    }

    int overallStatus = 0;
    for (size_t f = 0; f < fileCount; f++) {
        const wchar_t *filePath = files[f];
        FILE *in = NULL;
        if (_wfopen_s(&in, filePath, L"rt, ccs=UTF-8") != 0 || !in) {
            wprintf(L"strip: cannot open '%s'.\n", filePath);
            overallStatus = 1;
            continue;
        }

        wchar_t tempPath[MAX_PATH_LEN];
        if (swprintf_s(tempPath, _countof(tempPath), L"%s.strip.tmp", filePath) < 0) {
            fclose(in);
            wprintf(L"strip: path too long '%s'.\n", filePath);
            overallStatus = 1;
            continue;
        }
        FILE *out = NULL;
        if (_wfopen_s(&out, tempPath, L"wt, ccs=UTF-8") != 0 || !out) {
            fclose(in);
            wprintf(L"strip: cannot write temporary file '%s'.\n", tempPath);
            overallStatus = 1;
            continue;
        }

        size_t capLines = 256, numLines = 0;
        wchar_t **allLines = (wchar_t **)malloc(capLines * sizeof(wchar_t *));
        wchar_t *lineBuf = NULL;
        size_t lineCap = 0;
        size_t origBytes = 0, newBytes = 0;
        bool readOk = allLines != NULL;
        int lineStatus = 0;

        while (readOk && (lineStatus = ReadWideLine(in, &lineBuf, &lineCap)) > 0) {
            size_t len = wcslen(lineBuf);
            origBytes += len * sizeof(wchar_t);
            while (len > 0 && (lineBuf[len - 1] == L'\n' || lineBuf[len - 1] == L'\r')) lineBuf[--len] = L'\0';
            if (stripTrailingSpaces) {
                while (len > 0 && (lineBuf[len - 1] == L' ' || lineBuf[len - 1] == L'\t')) lineBuf[--len] = L'\0';
            }
            if (numLines >= capLines) {
                size_t newCap = capLines * 2;
                wchar_t **newLines = (wchar_t **)realloc(allLines, newCap * sizeof(wchar_t *));
                if (!newLines) { readOk = false; break; }
                allLines = newLines;
                capLines = newCap;
            }
            allLines[numLines] = _wcsdup(lineBuf);
            if (!allLines[numLines]) { readOk = false; break; }
            numLines++;
        }
        if (lineStatus < 0) readOk = false;
        fclose(in);
        free(lineBuf);

        if (stripTrailingBlankLines && allLines) {
            while (numLines > 0 && allLines[numLines - 1][0] == L'\0') {
                free(allLines[--numLines]);
            }
        }

        if (allLines) {
            for (size_t i = 0; i < numLines; i++) {
                if (readOk) {
                    fputws(allLines[i], out);
                    fputws(L"\n", out);
                    newBytes += (wcslen(allLines[i]) + 1) * sizeof(wchar_t);
                }
                free(allLines[i]);
            }
            free(allLines);
        }
        fclose(out);

        if (readOk && (ReplaceFileW(filePath, tempPath, NULL, 0, NULL, NULL) ||
            (DeleteFileW(filePath) && MoveFileW(tempPath, filePath)))) {
            long long diff = (long long)origBytes - (long long)newBytes;
            wprintf(L"Stripped %zu lines in %s (%lld bytes saved).\n",
                    numLines, filePath, diff > 0 ? diff : 0LL);
        } else {
            DeleteFileW(tempPath);
            wprintf(L"strip: failed to update '%s'.\n", filePath);
            overallStatus = 1;
        }
    }
    return overallStatus;
}

/* ========================================================================= */
/* AWK STREAM & FIELD PROCESSOR                                              */
/* ========================================================================= */

typedef struct AwkVar {
    wchar_t name[64];
    wchar_t strVal[512];
    double numVal;
    bool isNum;
    bool used;
} AwkVar;

typedef struct AwkState {
    wchar_t fs[32];
    wchar_t ofs[32];
    long long nr;
    int nf;
    wchar_t line0[MAX_CMD_LEN];
    wchar_t fields[64][512];
    AwkVar vars[64];
} AwkState;

static AwkVar *AwkGetOrCreateVar(AwkState *st, const wchar_t *name, bool create) {
    for (int i = 0; i < 64; i++) {
        if (st->vars[i].used && wcscmp(st->vars[i].name, name) == 0) {
            return &st->vars[i];
        }
    }
    if (!create) return NULL;
    for (int i = 0; i < 64; i++) {
        if (!st->vars[i].used) {
            st->vars[i].used = true;
            wcsncpy_s(st->vars[i].name, _countof(st->vars[i].name), name, _TRUNCATE);
            st->vars[i].strVal[0] = L'\0';
            st->vars[i].numVal = 0.0;
            st->vars[i].isNum = true;
            return &st->vars[i];
        }
    }
    return NULL;
}

static void AwkSetVarStr(AwkState *st, const wchar_t *name, const wchar_t *val) {
    if (wcscmp(name, L"FS") == 0) {
        wcsncpy_s(st->fs, _countof(st->fs), val, _TRUNCATE);
        return;
    }
    if (wcscmp(name, L"OFS") == 0) {
        wcsncpy_s(st->ofs, _countof(st->ofs), val, _TRUNCATE);
        return;
    }
    AwkVar *v = AwkGetOrCreateVar(st, name, true);
    if (!v) return;
    wcsncpy_s(v->strVal, _countof(v->strVal), val, _TRUNCATE);
    wchar_t *end = NULL;
    double d = wcstod(val, &end);
    if (val[0] && end && *end == L'\0') {
        v->numVal = d;
        v->isNum = true;
    } else {
        v->numVal = 0.0;
        v->isNum = false;
    }
}

static void AwkSetVarNum(AwkState *st, const wchar_t *name, double d) {
    AwkVar *v = AwkGetOrCreateVar(st, name, true);
    if (!v) return;
    v->numVal = d;
    v->isNum = true;
    if (floor(d) == d && fabs(d) < 9e15) {
        swprintf_s(v->strVal, _countof(v->strVal), L"%lld", (long long)d);
    } else {
        swprintf_s(v->strVal, _countof(v->strVal), L"%.6g", d);
    }
}

static void AwkEvalAtom(AwkState *st, const wchar_t *expr, wchar_t *outStr, size_t outCap, double *outNum, bool *outIsNum) {
    outStr[0] = L'\0';
    if (outNum) *outNum = 0.0;
    if (outIsNum) *outIsNum = false;

    wchar_t buf[512];
    wcsncpy_s(buf, _countof(buf), expr, _TRUNCATE);
    wchar_t *s = TrimWhitespace(buf);
    size_t len = wcslen(s);
    if (len == 0) return;

    if ((s[0] == L'"' && s[len - 1] == L'"') || (s[0] == L'\'' && s[len - 1] == L'\'')) {
        if (len >= 2) {
            s[len - 1] = L'\0';
            s++;
        }
        size_t oi = 0;
        for (const wchar_t *p = s; *p && oi + 1 < outCap; p++) {
            if (*p == L'\\' && p[1]) {
                p++;
                if (*p == L'n') outStr[oi++] = L'\n';
                else if (*p == L't') outStr[oi++] = L'\t';
                else if (*p == L'r') outStr[oi++] = L'\r';
                else outStr[oi++] = *p;
            } else {
                outStr[oi++] = *p;
            }
        }
        outStr[oi] = L'\0';
        return;
    }

    if (s[0] == L'$') {
        const wchar_t *fSpec = s + 1;
        int fIdx = -1;
        if (wcscmp(fSpec, L"NF") == 0) {
            fIdx = st->nf;
        } else if (iswdigit(fSpec[0])) {
            fIdx = _wtoi(fSpec);
        } else {
            AwkVar *v = AwkGetOrCreateVar(st, fSpec, false);
            if (v) fIdx = (int)v->numVal;
        }
        if (fIdx == 0) {
            wcsncpy_s(outStr, outCap, st->line0, _TRUNCATE);
        } else if (fIdx >= 1 && fIdx <= st->nf && fIdx < 64) {
            wcsncpy_s(outStr, outCap, st->fields[fIdx], _TRUNCATE);
        }
        wchar_t *end = NULL;
        double d = wcstod(outStr, &end);
        if (outStr[0] && end && *end == L'\0') {
            if (outNum) *outNum = d;
            if (outIsNum) *outIsNum = true;
        }
        return;
    }

    if (wcscmp(s, L"NR") == 0) {
        swprintf_s(outStr, outCap, L"%lld", st->nr);
        if (outNum) *outNum = (double)st->nr;
        if (outIsNum) *outIsNum = true;
        return;
    }
    if (wcscmp(s, L"NF") == 0) {
        swprintf_s(outStr, outCap, L"%d", st->nf);
        if (outNum) *outNum = (double)st->nf;
        if (outIsNum) *outIsNum = true;
        return;
    }
    if (wcscmp(s, L"FS") == 0) {
        wcscpy_s(outStr, outCap, st->fs);
        return;
    }
    if (wcscmp(s, L"OFS") == 0) {
        wcscpy_s(outStr, outCap, st->ofs);
        return;
    }

    wchar_t *end = NULL;
    double d = wcstod(s, &end);
    if (end && *end == L'\0') {
        wcscpy_s(outStr, outCap, s);
        if (outNum) *outNum = d;
        if (outIsNum) *outIsNum = true;
        return;
    }

    /* Check simple binary arithmetic (+, -, *, /) outside quotes */
    bool inQ = false;
    wchar_t *opPos = NULL;
    wchar_t opCh = 0;
    for (wchar_t *p = s; *p; p++) {
        if (*p == L'"' || *p == L'\'') inQ = !inQ;
        else if (!inQ && p > s && (*p == L'+' || *p == L'-' || *p == L'*' || *p == L'/')) {
            if (*p == L'+' || *p == L'-' || (opCh != L'+' && opCh != L'-')) {
                opPos = p;
                opCh = *p;
            }
        }
    }
    if (opPos) {
        *opPos = L'\0';
        wchar_t ls[256], rs[256];
        double ln = 0.0, rn = 0.0;
        bool lNum = false, rNum = false;
        AwkEvalAtom(st, s, ls, _countof(ls), &ln, &lNum);
        AwkEvalAtom(st, opPos + 1, rs, _countof(rs), &rn, &rNum);
        double res = 0.0;
        if (opCh == L'+') res = ln + rn;
        else if (opCh == L'-') res = ln - rn;
        else if (opCh == L'*') res = ln * rn;
        else if (opCh == L'/' && rn != 0.0) res = ln / rn;
        if (floor(res) == res && fabs(res) < 9e15) {
            swprintf_s(outStr, outCap, L"%lld", (long long)res);
        } else {
            swprintf_s(outStr, outCap, L"%.6g", res);
        }
        if (outNum) *outNum = res;
        if (outIsNum) *outIsNum = true;
        return;
    }

    AwkVar *v = AwkGetOrCreateVar(st, s, false);
    if (v) {
        wcscpy_s(outStr, outCap, v->strVal);
        if (outNum) *outNum = v->numVal;
        if (outIsNum) *outIsNum = v->isNum;
    }
}

static bool AwkEvalCondition(AwkState *st, const wchar_t *condRaw) {
    wchar_t buf[512];
    wcscpy_s(buf, _countof(buf), condRaw);
    wchar_t *c = TrimWhitespace(buf);
    if (!*c) return true;

    bool negate = false;
    if (*c == L'!' && c[1] != L'=') {
        negate = true;
        c = TrimWhitespace(c + 1);
    }

    size_t clen = wcslen(c);
    if (clen >= 2 && c[0] == L'/' && c[clen - 1] == L'/') {
        c[clen - 1] = L'\0';
        c++;
        bool m = (wcsstr(st->line0, c) != NULL);
        return negate ? !m : m;
    }

    const wchar_t *ops[] = { L"==", L"!=", L">=", L"<=", L"~", L"!~", L">", L"<" };
    for (size_t oi = 0; oi < _countof(ops); oi++) {
        const wchar_t *op = ops[oi];
        size_t opLen = wcslen(op);
        bool inQ = false;
        wchar_t *found = NULL;
        for (wchar_t *p = c; *p; p++) {
            if (*p == L'"' || *p == L'\'') inQ = !inQ;
            else if (!inQ && wcsncmp(p, op, opLen) == 0) {
                found = p;
                break;
            }
        }
        if (found) {
            *found = L'\0';
            wchar_t *rhsRaw = TrimWhitespace(found + opLen);
            wchar_t ls[512], rs[512];
            double ln = 0.0, rn = 0.0;
            bool lNum = false, rNum = false;
            AwkEvalAtom(st, c, ls, _countof(ls), &ln, &lNum);

            if (wcscmp(op, L"~") == 0 || wcscmp(op, L"!~") == 0) {
                size_t rl = wcslen(rhsRaw);
                if (rl >= 2 && (rhsRaw[0] == L'/' || rhsRaw[0] == L'"') && rhsRaw[rl - 1] == rhsRaw[0]) {
                    rhsRaw[rl - 1] = L'\0';
                    rhsRaw++;
                }
                bool match = (wcsstr(ls, rhsRaw) != NULL);
                if (wcscmp(op, L"!~") == 0) match = !match;
                return negate ? !match : match;
            }

            AwkEvalAtom(st, rhsRaw, rs, _countof(rs), &rn, &rNum);
            bool res = false;
            if (lNum && rNum) {
                if (wcscmp(op, L"==") == 0) res = (ln == rn);
                else if (wcscmp(op, L"!=") == 0) res = (ln != rn);
                else if (wcscmp(op, L">=") == 0) res = (ln >= rn);
                else if (wcscmp(op, L"<=") == 0) res = (ln <= rn);
                else if (wcscmp(op, L">") == 0) res = (ln > rn);
                else if (wcscmp(op, L"<") == 0) res = (ln < rn);
            } else {
                int cmp = wcscmp(ls, rs);
                if (wcscmp(op, L"==") == 0) res = (cmp == 0);
                else if (wcscmp(op, L"!=") == 0) res = (cmp != 0);
                else if (wcscmp(op, L">=") == 0) res = (cmp >= 0);
                else if (wcscmp(op, L"<=") == 0) res = (cmp <= 0);
                else if (wcscmp(op, L">") == 0) res = (cmp > 0);
                else if (wcscmp(op, L"<") == 0) res = (cmp < 0);
            }
            return negate ? !res : res;
        }
    }

    wchar_t valStr[512];
    double valNum = 0.0;
    bool isNum = false;
    AwkEvalAtom(st, c, valStr, _countof(valStr), &valNum, &isNum);
    bool truthy = isNum ? (valNum != 0.0) : (valStr[0] != L'\0');
    return negate ? !truthy : truthy;
}

static void AwkExecAction(AwkState *st, const wchar_t *actionBody) {
    wchar_t bodyCopy[MAX_CMD_LEN];
    wcscpy_s(bodyCopy, _countof(bodyCopy), actionBody);

    wchar_t *p = bodyCopy;
    while (*p) {
        while (*p == L' ' || *p == L'\t' || *p == L';' || *p == L'\r' || *p == L'\n') p++;
        if (!*p) break;

        wchar_t *stmtStart = p;
        bool inQ = false;
        wchar_t qCh = 0;
        while (*p) {
            if (!inQ && (*p == L'"' || *p == L'\'')) {
                inQ = true;
                qCh = *p;
            } else if (inQ && *p == qCh && *(p - 1) != L'\\') {
                inQ = false;
            } else if (!inQ && (*p == L';' || *p == L'\n')) {
                *p++ = L'\0';
                break;
            }
            p++;
        }

        wchar_t *stmt = TrimWhitespace(stmtStart);
        if (!*stmt) continue;

        if (wcscmp(stmt, L"print") == 0) {
            wprintf(L"%s\n", st->line0);
            continue;
        }
        if (wcsncmp(stmt, L"print ", 6) == 0 || wcsncmp(stmt, L"print\t", 6) == 0) {
            wchar_t *argStr = TrimWhitespace(stmt + 6);
            if (!*argStr) {
                wprintf(L"%s\n", st->line0);
                continue;
            }
            /* Parse comma-separated print items */
            wchar_t *ap = argStr;
            bool firstItem = true;
            while (*ap) {
                while (*ap == L' ' || *ap == L'\t') ap++;
                if (!*ap) break;
                wchar_t *itemStart = ap;
                bool iq = false;
                wchar_t qc = 0;
                while (*ap) {
                    if (!iq && (*ap == L'"' || *ap == L'\'')) { iq = true; qc = *ap; }
                    else if (iq && *ap == qc && *(ap - 1) != L'\\') { iq = false; }
                    else if (!iq && *ap == L',') { *ap++ = L'\0'; break; }
                    ap++;
                }
                if (!firstItem) wprintf(L"%s", st->ofs);
                firstItem = false;

                /* Within a comma item, allow space-separated string/field concatenation */
                wchar_t *cp = TrimWhitespace(itemStart);
                while (*cp) {
                    while (*cp == L' ' || *cp == L'\t') cp++;
                    if (!*cp) break;
                    wchar_t tok[512] = {0};
                    size_t ti = 0;
                    if (*cp == L'"' || *cp == L'\'') {
                        wchar_t q = *cp;
                        tok[ti++] = *cp++;
                        while (*cp && *cp != q && ti + 2 < _countof(tok)) {
                            if (*cp == L'\\' && cp[1]) tok[ti++] = *cp++;
                            tok[ti++] = *cp++;
                        }
                        if (*cp == q) tok[ti++] = *cp++;
                    } else {
                        while (*cp && *cp != L' ' && *cp != L'\t' && *cp != L'"' && *cp != L'\'' && ti + 1 < _countof(tok)) {
                            tok[ti++] = *cp++;
                        }
                        /* If next non-space token is arithmetic operator (+, -, *, /), keep together */
                        wchar_t *peek = cp;
                        while (*peek == L' ' || *peek == L'\t') peek++;
                        if (*peek == L'+' || *peek == L'-' || *peek == L'*' || *peek == L'/') {
                            while (*cp && ti + 1 < _countof(tok)) {
                                tok[ti++] = *cp++;
                            }
                        }
                    }
                    tok[ti] = L'\0';
                    wchar_t val[512];
                    AwkEvalAtom(st, tok, val, _countof(val), NULL, NULL);
                    wprintf(L"%s", val);
                }
            }
            wprintf(L"\n");
            continue;
        }
        if (wcsncmp(stmt, L"printf ", 7) == 0 || wcsncmp(stmt, L"printf\t", 7) == 0) {
            wchar_t *argStr = TrimWhitespace(stmt + 7);
            wchar_t *ap = argStr;
            wchar_t *fmtRaw = ap;
            bool iq = false;
            wchar_t qc = 0;
            while (*ap) {
                if (!iq && (*ap == L'"' || *ap == L'\'')) { iq = true; qc = *ap; }
                else if (iq && *ap == qc && *(ap - 1) != L'\\') { iq = false; }
                else if (!iq && *ap == L',') { *ap++ = L'\0'; break; }
                ap++;
            }
            wchar_t fmt[512];
            AwkEvalAtom(st, fmtRaw, fmt, _countof(fmt), NULL, NULL);
            if (fmt[0] == L'\0' && fmtRaw[0] != L'\0') {
                wchar_t quotedFmt[512];
                swprintf_s(quotedFmt, _countof(quotedFmt), L"\"%s\"", TrimWhitespace(fmtRaw));
                AwkEvalAtom(st, quotedFmt, fmt, _countof(fmt), NULL, NULL);
            }
            wchar_t argsEval[16][512] = {{0}};
            double argsNum[16] = {0};
            int argCount = 0;
            while (*ap && argCount < 16) {
                while (*ap == L' ' || *ap == L'\t') ap++;
                if (!*ap) break;
                wchar_t *itemStart = ap;
                iq = false;
                while (*ap) {
                    if (!iq && (*ap == L'"' || *ap == L'\'')) { iq = true; qc = *ap; }
                    else if (iq && *ap == qc && *(ap - 1) != L'\\') { iq = false; }
                    else if (!iq && *ap == L',') { *ap++ = L'\0'; break; }
                    ap++;
                }
                AwkEvalAtom(st, TrimWhitespace(itemStart), argsEval[argCount], 512, &argsNum[argCount], NULL);
                argCount++;
            }
            int ai = 0;
            for (const wchar_t *fp = fmt; *fp; fp++) {
                if (*fp == L'%' && fp[1]) {
                    if (fp[1] == L'%') {
                        putwchar(L'%');
                        fp++;
                        continue;
                    }
                    const wchar_t *look = fp + 1;
                    while (*look == L'-' || *look == L'+' || *look == L'0' || *look == L' ') look++;
                    while (iswdigit(*look)) look++;
                    if (*look == L'.') {
                        look++;
                        while (iswdigit(*look)) look++;
                    }
                    if (*look && wcschr(L"csdiuoxXfeEgG", *look) != NULL && (size_t)(look - fp) < 24) {
                        wchar_t spec[32] = L"%";
                        size_t si = 1;
                        fp++;
                        while (fp < look && si + 2 < _countof(spec)) {
                            spec[si++] = *fp++;
                        }
                        wchar_t conv = *fp;
                        spec[si++] = conv;
                        spec[si] = L'\0';
                        if (ai < argCount) {
                            if (conv == L's') wprintf(spec, argsEval[ai]);
                            else if (conv == L'c') wprintf(spec, (wint_t)(argsEval[ai][0] ? argsEval[ai][0] : (wchar_t)argsNum[ai]));
                            else if (conv == L'd' || conv == L'i') wprintf(spec, (int)argsNum[ai]);
                            else if (conv == L'u' || conv == L'o' || conv == L'x' || conv == L'X') wprintf(spec, (unsigned int)argsNum[ai]);
                            else if (conv == L'f' || conv == L'g' || conv == L'e' || conv == L'E' || conv == L'G') wprintf(spec, argsNum[ai]);
                            else wprintf(L"%s", argsEval[ai]);
                            ai++;
                        } else {
                            if (conv == L's') wprintf(spec, L"");
                            else if (conv == L'c') wprintf(spec, (wint_t)L' ');
                            else if (conv == L'd' || conv == L'i' || conv == L'u' || conv == L'o' || conv == L'x' || conv == L'X') wprintf(spec, 0);
                            else if (conv == L'f' || conv == L'g' || conv == L'e' || conv == L'E' || conv == L'G') wprintf(spec, 0.0);
                            else wprintf(L"%s", L"");
                        }
                        continue;
                    }
                }
                putwchar(*fp);
            }
            continue;
        }

        /* Variable increment / decrement / assignment */
        size_t slen = wcslen(stmt);
        if (slen > 2 && wcscmp(stmt + slen - 2, L"++") == 0) {
            stmt[slen - 2] = L'\0';
            wchar_t *vn = TrimWhitespace(stmt);
            AwkVar *v = AwkGetOrCreateVar(st, vn, true);
            if (v) AwkSetVarNum(st, vn, v->numVal + 1.0);
            continue;
        }
        if (slen > 2 && wcscmp(stmt + slen - 2, L"--") == 0) {
            stmt[slen - 2] = L'\0';
            wchar_t *vn = TrimWhitespace(stmt);
            AwkVar *v = AwkGetOrCreateVar(st, vn, true);
            if (v) AwkSetVarNum(st, vn, v->numVal - 1.0);
            continue;
        }
        wchar_t *plusEq = wcsstr(stmt, L"+=");
        if (plusEq) {
            *plusEq = L'\0';
            wchar_t *vn = TrimWhitespace(stmt);
            wchar_t valS[256];
            double valN = 0.0;
            AwkEvalAtom(st, plusEq + 2, valS, _countof(valS), &valN, NULL);
            AwkVar *v = AwkGetOrCreateVar(st, vn, true);
            if (v) AwkSetVarNum(st, vn, v->numVal + valN);
            continue;
        }
        wchar_t *minusEq = wcsstr(stmt, L"-=");
        if (minusEq) {
            *minusEq = L'\0';
            wchar_t *vn = TrimWhitespace(stmt);
            wchar_t valS[256];
            double valN = 0.0;
            AwkEvalAtom(st, minusEq + 2, valS, _countof(valS), &valN, NULL);
            AwkVar *v = AwkGetOrCreateVar(st, vn, true);
            if (v) AwkSetVarNum(st, vn, v->numVal - valN);
            continue;
        }
        wchar_t *eq = wcschr(stmt, L'=');
        if (eq && eq > stmt && *(eq - 1) != L'!' && *(eq - 1) != L'=' && *(eq + 1) != L'=') {
            *eq = L'\0';
            wchar_t *vn = TrimWhitespace(stmt);
            wchar_t valS[512];
            double valN = 0.0;
            bool isN = false;
            AwkEvalAtom(st, eq + 1, valS, _countof(valS), &valN, &isN);
            if (isN && wcscmp(vn, L"FS") != 0 && wcscmp(vn, L"OFS") != 0) AwkSetVarNum(st, vn, valN);
            else AwkSetVarStr(st, vn, valS);
        }
    }
}

static void AwkSplitFields(AwkState *st, const wchar_t *line) {
    wcsncpy_s(st->line0, _countof(st->line0), line, _TRUNCATE);
    st->nf = 0;
    for (int i = 0; i < 64; i++) st->fields[i][0] = L'\0';
    wcsncpy_s(st->fields[0], _countof(st->fields[0]), line, _TRUNCATE);

    if (wcscmp(st->fs, L" ") == 0 || st->fs[0] == L'\0') {
        const wchar_t *p = line;
        while (*p && st->nf < 63) {
            while (*p == L' ' || *p == L'\t') p++;
            if (!*p) break;
            st->nf++;
            size_t fi = 0;
            while (*p && *p != L' ' && *p != L'\t' && fi + 1 < 512) {
                st->fields[st->nf][fi++] = *p++;
            }
            st->fields[st->nf][fi] = L'\0';
            while (*p && *p != L' ' && *p != L'\t') p++;
        }
    } else {
        size_t fsLen = wcslen(st->fs);
        const wchar_t *p = line;
        if (!*p) return;
        while (st->nf < 63) {
            st->nf++;
            const wchar_t *next = wcsstr(p, st->fs);
            if (!next) {
                wcsncpy_s(st->fields[st->nf], 512, p, _TRUNCATE);
                break;
            }
            size_t flen = (size_t)(next - p);
            if (flen >= 512) flen = 511;
            wcsncpy_s(st->fields[st->nf], 512, p, flen);
            st->fields[st->nf][flen] = L'\0';
            p = next + fsLen;
        }
    }
}

typedef struct AwkRule {
    int type; /* 0 = normal, 1 = BEGIN, 2 = END */
    wchar_t cond[256];
    wchar_t action[1024];
} AwkRule;

static bool AwkReadArg(wchar_t **pCursor, wchar_t *outTok, size_t maxLen) {
    if (!pCursor || !*pCursor) return false;
    wchar_t *p = *pCursor;
    while (*p == L' ' || *p == L'\t') p++;
    if (!*p) {
        *pCursor = p;
        return false;
    }
    size_t ti = 0;
    if (*p == L'\'' || *p == L'"') {
        wchar_t q = *p++;
        while (*p && *p != q && ti + 1 < maxLen) {
            if (*p == L'\\' && p[1] == q) {
                p++;
            }
            outTok[ti++] = *p++;
        }
        if (*p == q) p++;
    } else {
        while (*p && *p != L' ' && *p != L'\t' && ti + 1 < maxLen) {
            outTok[ti++] = *p++;
        }
    }
    outTok[ti] = L'\0';
    *pCursor = p;
    return true;
}

int Builtin_Awk(wchar_t *args) {
    if (!args || !*TrimWhitespace(args)) {
        wprintf(L"Usage: awk [-F sep] [-v var=val] 'program' [file ...]\n");
        return 1;
    }

    AwkState *st = (AwkState *)calloc(1, sizeof(AwkState));
    if (!st) return 1;
    wcscpy_s(st->fs, _countof(st->fs), L" ");
    wcscpy_s(st->ofs, _countof(st->ofs), L" ");

    wchar_t *cursor = args;
    wchar_t token[MAX_CMD_LEN];
    wchar_t progStr[MAX_CMD_LEN] = {0};
    size_t fileCap = 32;
    size_t fileCount = 0;
    wchar_t **files = (wchar_t **)malloc(fileCap * sizeof(wchar_t *));
    if (!files) {
        free(st);
        wprintf(L"awk: out of memory\n");
        return 1;
    }
    bool gotProg = false;

    while (AwkReadArg(&cursor, token, _countof(token))) {
        if (!gotProg && (wcscmp(token, L"/?") == 0 || _wcsicmp(token, L"--help") == 0)) {
            wprintf(L"Usage: awk [-F sep] [-v var=val] 'program' [file ...]\n");
            if (files) free(files);
            free(st);
            return 0;
        } else if (!gotProg && wcscmp(token, L"-F") == 0) {
            AwkReadArg(&cursor, st->fs, _countof(st->fs));
        } else if (!gotProg && wcslen(token) > 2 && wcsncmp(token, L"-F", 2) == 0) {
            wcsncpy_s(st->fs, _countof(st->fs), token + 2, _TRUNCATE);
        } else if (!gotProg && wcscmp(token, L"-v") == 0) {
            wchar_t vSpec[512] = {0};
            if (AwkReadArg(&cursor, vSpec, _countof(vSpec))) {
                wchar_t *eq = wcschr(vSpec, L'=');
                if (eq) {
                    *eq = L'\0';
                    double nv = 0.0;
                    wchar_t *endP = eq + 1;
                    errno = 0;
                    nv = wcstod(eq + 1, &endP);
                    if (endP && endP != (eq + 1) && *endP == L'\0') {
                        AwkSetVarNum(st, vSpec, nv);
                    } else {
                        AwkSetVarStr(st, vSpec, eq + 1);
                    }
                }
            }
        } else if (!gotProg) {
            wcscpy_s(progStr, _countof(progStr), token);
            gotProg = true;
        } else if (files) {
            if (fileCount >= fileCap) {
                size_t newCap = fileCap * 2;
                wchar_t **newFiles = (wchar_t **)realloc(files, newCap * sizeof(wchar_t *));
                if (newFiles) {
                    files = newFiles;
                    fileCap = newCap;
                }
            }
            if (fileCount < fileCap) {
                files[fileCount] = _wcsdup(token);
                if (files[fileCount]) fileCount++;
            }
        }
    }

    if (!gotProg) {
        wprintf(L"Usage: awk [-F sep] [-v var=val] 'program' [file ...]\n");
        if (files) {
            for (size_t i = 0; i < fileCount; i++) free(files[i]);
            free(files);
        }
        free(st);
        return 1;
    }

    /* Strip surrounding single quotes if present */
    size_t plen = wcslen(progStr);
    if (plen >= 2 && progStr[0] == L'\'' && progStr[plen - 1] == L'\'') {
        progStr[plen - 1] = L'\0';
        memmove(progStr, progStr + 1, (plen - 1) * sizeof(wchar_t));
    }

    AwkRule rules[16];
    ZeroMemory(rules, sizeof(rules));
    int ruleCount = 0;

    const wchar_t *rp = progStr;
    while (*rp && ruleCount < 16) {
        while (*rp == L' ' || *rp == L'\t' || *rp == L';' || *rp == L'\r' || *rp == L'\n') rp++;
        if (!*rp) break;

        AwkRule *r = &rules[ruleCount];
        /* Read condition up to '{' or ';' or end */
        const wchar_t *cStart = rp;
        bool inQ = false;
        wchar_t qCh = 0;
        while (*rp && (inQ || (*rp != L'{' && *rp != L';' && *rp != L'\n'))) {
            if (!inQ && (*rp == L'"' || *rp == L'\'' || *rp == L'/')) { inQ = true; qCh = *rp; }
            else if (inQ && *rp == qCh && *(rp - 1) != L'\\') { inQ = false; }
            rp++;
        }
        size_t cLen = (size_t)(rp - cStart);
        if (cLen >= _countof(r->cond)) cLen = _countof(r->cond) - 1;
        wcsncpy_s(r->cond, _countof(r->cond), cStart, cLen);
        wchar_t *tc = TrimWhitespace(r->cond);
        memmove(r->cond, tc, (wcslen(tc) + 1) * sizeof(wchar_t));

        if (wcscmp(r->cond, L"BEGIN") == 0) {
            r->type = 1;
            r->cond[0] = L'\0';
        } else if (wcscmp(r->cond, L"END") == 0) {
            r->type = 2;
            r->cond[0] = L'\0';
        }

        if (*rp == L'{') {
            rp++;
            const wchar_t *aStart = rp;
            int bDepth = 1;
            inQ = false;
            while (*rp && bDepth > 0) {
                if (!inQ && (*rp == L'"' || *rp == L'\'')) { inQ = true; qCh = *rp; }
                else if (inQ && *rp == qCh && *(rp - 1) != L'\\') { inQ = false; }
                else if (!inQ && *rp == L'{') bDepth++;
                else if (!inQ && *rp == L'}') {
                    bDepth--;
                    if (bDepth == 0) break;
                }
                rp++;
            }
            size_t aLen = (size_t)(rp - aStart);
            if (aLen >= _countof(r->action)) aLen = _countof(r->action) - 1;
            wcsncpy_s(r->action, _countof(r->action), aStart, aLen);
            if (*rp == L'}') rp++;
        } else {
            wcscpy_s(r->action, _countof(r->action), L"print $0");
        }
        ruleCount++;
    }

    /* Run BEGIN rules */
    for (int i = 0; i < ruleCount; i++) {
        if (rules[i].type == 1) {
            AwkExecAction(st, rules[i].action);
        }
    }

    /* Check if any non-BEGIN/END rules or END rules exist */
    bool needInput = false;
    for (int i = 0; i < ruleCount; i++) {
        if (rules[i].type != 1) { needInput = true; break; }
    }

    if (needInput) {
        int totalInputs = fileCount > 0 ? fileCount : 1;
        wchar_t *lineBuf = NULL;
        size_t lineCap = 0;
        for (int fi = 0; fi < totalInputs && !g_Interrupted; fi++) {
            FILE *fp = stdin;
            if (fileCount > 0) {
                if (_wfopen_s(&fp, files[fi], L"rt, ccs=UTF-8") != 0 || !fp) {
                    if (_wfopen_s(&fp, files[fi], L"rt") != 0 || !fp) {
                        fwprintf(stderr, L"awk: cannot open %s\n", files[fi]);
                        if (files) {
                            for (size_t i = 0; i < fileCount; i++) free(files[i]);
                            free(files);
                        }
                        free(lineBuf);
                        free(st);
                        return 1;
                    }
                }
            }
            while (!g_Interrupted && ReadWideLine(fp, &lineBuf, &lineCap) > 0) {
                size_t l = wcslen(lineBuf);
                while (l > 0 && (lineBuf[l - 1] == L'\r' || lineBuf[l - 1] == L'\n')) lineBuf[--l] = L'\0';
                st->nr++;
                AwkSplitFields(st, lineBuf);
                for (int ri = 0; ri < ruleCount; ri++) {
                    if (rules[ri].type == 0) {
                        if (AwkEvalCondition(st, rules[ri].cond)) {
                            AwkExecAction(st, rules[ri].action);
                        }
                    }
                }
            }
            if (fileCount > 0 && fp != stdin) fclose(fp);
        }
        free(lineBuf);
    }

    /* Run END rules */
    for (int i = 0; i < ruleCount; i++) {
        if (rules[i].type == 2) {
            AwkExecAction(st, rules[i].action);
        }
    }

    if (files) {
        for (size_t i = 0; i < fileCount; i++) free(files[i]);
        free(files);
    }
    free(st);
    return 0;
}

/* ========================================================================= */
/* COLUMN - Tabular formatting & CSV/delimiter column alignment              */
/* ========================================================================= */

int Builtin_Column(wchar_t *args) {
    wchar_t sep[32] = {0};
    wchar_t filePath[MAX_PATH_LEN] = {0};

    if (args && *args) {
        wchar_t *cursor = args;
        wchar_t token[MAX_PATH_LEN];
        while (ReadTokenEx(&cursor, token, _countof(token), true)) {
            if (_wcsicmp(token, L"-t") == 0 || _wcsicmp(token, L"/t") == 0) {
                /* Table format flag */
            } else if (_wcsnicmp(token, L"-s", 2) == 0) {
                if (token[2]) {
                    wcsncpy_s(sep, _countof(sep), token + 2, _TRUNCATE);
                } else {
                    ReadTokenEx(&cursor, sep, _countof(sep), true);
                }
            } else if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"--help") == 0) {
                wprintf(L"Usage: column [-t] [-s delimiter] [file]\n"
                        L"  Format input into aligned table columns.\n"
                        L"  -t            Determine number of columns and create table\n"
                        L"  -s <delim>    Specify delimiter characters (e.g. -s, for CSV)\n");
                return 0;
            } else if (token[0] != L'-' && token[0] != L'/') {
                wcscpy_s(filePath, _countof(filePath), token);
            }
        }
    }

    FILE *f = stdin;
    if (filePath[0] && wcscmp(filePath, L"-") != 0) {
        const wchar_t *openMode = (wcsncmp(filePath, L"\\\\.\\", 4) == 0) ? L"rt" : L"rt, ccs=UTF-8";
        if (_wfopen_s(&f, filePath, openMode) != 0 || !f) {
            wprintf(L"column: cannot open %s\n", filePath);
            return 1;
        }
    }

    typedef struct {
        wchar_t **cols;
        size_t colCount;
    } ColumnRow;

    size_t rowCap = 512, rowCount = 0;
    ColumnRow *rows = (ColumnRow *)calloc(rowCap, sizeof(ColumnRow));
    size_t colMaxCap = 64;
    size_t *maxColWidth = (size_t *)calloc(colMaxCap, sizeof(size_t));
    if (!rows || !maxColWidth) {
        free(rows);
        free(maxColWidth);
        if (f != stdin) fclose(f);
        return 1;
    }

    wchar_t *line = NULL;
    size_t lineCap = 0;
    while (!g_Interrupted && ReadWideLine(f, &line, &lineCap) > 0) {
        size_t l = wcslen(line);
        while (l > 0 && (line[l - 1] == L'\r' || line[l - 1] == L'\n')) line[--l] = L'\0';
        if (l == 0) continue;

        if (rowCount >= rowCap) {
            size_t newCap = rowCap * 2;
            ColumnRow *newRows = (ColumnRow *)realloc(rows, newCap * sizeof(ColumnRow));
            if (!newRows) break;
            rows = newRows;
            rowCap = newCap;
        }

        size_t colCount = 0, colCap = 16;
        wchar_t **cols = (wchar_t **)calloc(colCap, sizeof(wchar_t *));
        if (!cols) break;

        wchar_t *p = line;
        while (*p) {
            if (!sep[0]) {
                while (*p && iswspace(*p)) p++;
                if (!*p) break;
            }
            wchar_t *colStart = p;
            if (sep[0]) {
                wchar_t *hit = wcsstr(p, sep);
                if (hit) {
                    *hit = L'\0';
                    p = hit + wcslen(sep);
                } else {
                    p += wcslen(p);
                }
            } else {
                while (*p && !iswspace(*p)) p++;
                if (*p) {
                    *p = L'\0';
                    p++;
                    while (*p && iswspace(*p)) p++;
                }
            }

            if (colCount >= colCap) {
                colCap *= 2;
                wchar_t **newCols = (wchar_t **)realloc(cols, colCap * sizeof(wchar_t *));
                if (!newCols) break;
                cols = newCols;
            }
            cols[colCount] = _wcsdup(colStart);
            size_t cLen = wcslen(colStart);
            if (colCount >= colMaxCap) {
                size_t newMaxCap = colMaxCap * 2;
                size_t *newWidths = (size_t *)realloc(maxColWidth, newMaxCap * sizeof(size_t));
                if (newWidths) {
                    maxColWidth = newWidths;
                    for (size_t i = colMaxCap; i < newMaxCap; i++) maxColWidth[i] = 0;
                    colMaxCap = newMaxCap;
                }
            }
            if (colCount < colMaxCap && cLen > maxColWidth[colCount]) {
                maxColWidth[colCount] = cLen;
            }
            colCount++;
        }

        rows[rowCount].cols = cols;
        rows[rowCount].colCount = colCount;
        rowCount++;
    }

    if (f != stdin) fclose(f);
    free(line);

    /* Print aligned table */
    for (size_t r = 0; r < rowCount; r++) {
        for (size_t c = 0; c < rows[r].colCount; c++) {
            if (c > 0) wprintf(L"  ");
            if (c + 1 < rows[r].colCount) {
                wprintf(L"%-*s", (int)maxColWidth[c], rows[r].cols[c] ? rows[r].cols[c] : L"");
            } else {
                wprintf(L"%s", rows[r].cols[c] ? rows[r].cols[c] : L"");
            }
            free(rows[r].cols[c]);
        }
        free(rows[r].cols);
        wprintf(L"\n");
    }

    free(rows);
    free(maxColWidth);
    return 0;
}

/* ========================================================================= */
/* TS - Timestamp input lines in real-time                                   */
/* ========================================================================= */

int Builtin_Ts(wchar_t *args) {
    wchar_t fmt[64] = L"[%Y-%m-%d %H:%M:%S]";
    wchar_t filePath[MAX_PATH_LEN] = {0};

    if (args && *args) {
        wchar_t *cursor = args;
        wchar_t token[MAX_PATH_LEN];
        while (ReadTokenEx(&cursor, token, _countof(token), true)) {
            if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"--help") == 0) {
                wprintf(L"Usage: ts [format] [file]\n"
                        L"  Timestamp standard input line-by-line.\n"
                        L"  Default format: [%%Y-%%m-%%d %%H:%%M:%%S]\n"
                        L"  Examples: ping localhost | ts\n"
                        L"            build.bat | ts \"[%%H:%%M:%%S]\"\n");
                return 0;
            } else if (token[0] == L'[' || wcschr(token, L'%') != NULL) {
                wcsncpy_s(fmt, _countof(fmt), token, _TRUNCATE);
            } else if (token[0] != L'-') {
                wcsncpy_s(filePath, _countof(filePath), token, _TRUNCATE);
            }
        }
    }

    FILE *f = stdin;
    if (filePath[0] && wcscmp(filePath, L"-") != 0) {
        const wchar_t *openMode = (wcsncmp(filePath, L"\\\\.\\", 4) == 0) ? L"rt" : L"rt, ccs=UTF-8";
        if (_wfopen_s(&f, filePath, openMode) != 0 || !f) {
            wprintf(L"ts: cannot open %s\n", filePath);
            return 1;
        }
    }

    wchar_t *line = NULL;
    size_t lineCap = 0;
    while (!g_Interrupted && ReadWideLine(f, &line, &lineCap) > 0) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t timeBuf[128] = {0};

        if (wcscmp(fmt, L"[%Y-%m-%d %H:%M:%S]") == 0) {
            swprintf_s(timeBuf, _countof(timeBuf), L"[%04u-%02u-%02u %02u:%02u:%02u] ",
                       st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        } else if (wcscmp(fmt, L"[%H:%M:%S]") == 0) {
            swprintf_s(timeBuf, _countof(timeBuf), L"[%02u:%02u:%02u] ",
                       st.wHour, st.wMinute, st.wSecond);
        } else {
            time_t rawtime;
            time(&rawtime);
            struct tm t;
            localtime_s(&t, &rawtime);
            if (wcsftime(timeBuf, _countof(timeBuf) - 2, fmt, &t) > 0) {
                wcscat_s(timeBuf, _countof(timeBuf), L" ");
            } else {
                wcscpy_s(timeBuf, _countof(timeBuf), L"[invalid-fmt] ");
            }
        }

        wprintf(L"%s%s", timeBuf, line);
        fflush(stdout);
    }

    if (f != stdin) fclose(f);
    free(line);
    return 0;
}

/* ========================================================================= */
/* ENVSUBST - Environment variable template expander                         */
/* ========================================================================= */

int Builtin_Envsubst(wchar_t *args) {
    wchar_t filePath[MAX_PATH_LEN] = {0};

    if (args && *args) {
        wchar_t *cursor = args;
        wchar_t token[MAX_PATH_LEN];
        while (ReadTokenEx(&cursor, token, _countof(token), true)) {
            if (_wcsicmp(token, L"/?") == 0 || _wcsicmp(token, L"--help") == 0) {
                wprintf(L"Usage: envsubst [file]\n"
                        L"  Substitute environment variables in format $VAR or ${VAR}.\n");
                return 0;
            } else if (token[0] != L'-') {
                wcscpy_s(filePath, _countof(filePath), token);
            }
        }
    }

    FILE *f = stdin;
    if (filePath[0] && wcscmp(filePath, L"-") != 0) {
        const wchar_t *openMode = (wcsncmp(filePath, L"\\\\.\\", 4) == 0) ? L"rt" : L"rt, ccs=UTF-8";
        if (_wfopen_s(&f, filePath, openMode) != 0 || !f) {
            wprintf(L"envsubst: cannot open %s\n", filePath);
            return 1;
        }
    }

    wchar_t *line = NULL;
    size_t lineCap = 0;
    int lineStatus = 0;
    while (!g_Interrupted && (lineStatus = ReadWideLine(f, &line, &lineCap)) > 0) {
        CmdcStringBuilder out;
        CmdcSbInit(&out, wcslen(line) + 1);
        const wchar_t *p = line;

        while (*p) {
            if (*p == L'$') {
                if (*(p + 1) == L'$') {
                    CmdcSbAppendChar(&out, L'$');
                    p += 2;
                } else if (*(p + 1) == L'{') {
                    p += 2;
                    wchar_t varName[256] = {0};
                    size_t vi = 0;
                    while (*p && *p != L'}' && vi + 1 < _countof(varName)) {
                        varName[vi++] = *p++;
                    }
                    if (*p == L'}') p++;
                    varName[vi] = L'\0';
                    wchar_t val[MAX_CMD_LEN] = {0};
                    if (GetEnvironmentVariableW(varName, val, _countof(val)) > 0) {
                        CmdcSbAppend(&out, val);
                    }
                } else if (iswalpha(*(p + 1)) || *(p + 1) == L'_') {
                    p++;
                    wchar_t varName[256] = {0};
                    size_t vi = 0;
                    while (*p && (iswalnum(*p) || *p == L'_') && vi + 1 < _countof(varName)) {
                        varName[vi++] = *p++;
                    }
                    varName[vi] = L'\0';
                    wchar_t val[MAX_CMD_LEN] = {0};
                    if (GetEnvironmentVariableW(varName, val, _countof(val)) > 0) {
                        CmdcSbAppend(&out, val);
                    }
                } else {
                    CmdcSbAppendChar(&out, *p++);
                }
            } else {
                CmdcSbAppendChar(&out, *p++);
            }
        }
        wprintf(L"%s", out.data ? out.data : L"");
        fflush(stdout);
        CmdcSbFree(&out);
    }

    free(line);
    if (f != stdin) fclose(f);
    return lineStatus < 0 ? 1 : 0;
}
