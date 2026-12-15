/*
 * CommandCore (cmdc)
 * Module: cmdc_dispatcher.c - Command Dispatcher, Pipeline & External Process Launcher
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_dispatcher.h"
#include "cmdc_core_utils.h"
#include "cmdc_ansi_fallback.h"
#include "cmdc_fs_ops.h"
#include "cmdc_fs_advanced.h"
#include "cmdc_text_filters.h"
#include "cmdc_sys_net.h"
#include "cmdc_archive.h"
#include "cmdc_crypto.h"
#include "cmdc_script_engine.h"
#include "cmdc_cedit.h"
#include "cmdc_worker.h"
#include "cmdc_terminal.h"

/* Global Builtin Verb Registry */
const wchar_t *g_AllBuiltinVerbs[] = {
    L"ver", L"cls", L"clear", L"echo", L"cd", L"chdir", L"pwd", L"dir", L"ls",
    L"type", L"cat", L"findstr", L"grep", L"wc", L"sort", L"uniq", L"cut", L"tr",
    L"tee", L"diff", L"fc", L"filecomp", L"filesync", L"cmp", L"sha256", L"checksum", L"crc32", L"md5",
    L"xxd", L"hexdump", L"base64", L"strings", L"head", L"tail", L"find", L"tree",
    L"del", L"erase", L"rm", L"md", L"mkdir", L"rd", L"rmdir", L"copy", L"cp",
    L"xcopy", L"move", L"mv", L"ren", L"rename", L"where", L"which", L"touch",
    L"sleep", L"test", L"[", L"if", L"for", L"goto", L"call", L"source", L".", L"sh", L"bash",
    L"shift", L"pause", L"history", L"osver", L"ps", L"tasklist", L"kill",
    L"taskkill", L"whoami", L"hostname", L"date", L"time", L"sysinfo", L"free",
    L"uptime", L"df", L"drives", L"du", L"stat", L"attrib", L"chmod", L"pushd",
    L"popd", L"dirs", L"set", L"env", L"export", L"unset", L"read", L"alias", L"unalias",
    L"basename", L"dirname", L"realpath", L"expr", L"calc", L"bc", L"sed", L"replace", L"seq",
    L"nl", L"rev", L"printf", L"more", L"less", L"clip", L"paste", L"timeit",
    L"watch", L"uuidgen", L"random", L"color", L"beep", L"http", L"fetch",
    L"wget", L"curl", L"dns", L"nslookup", L"resolve", L"testport", L"nc",
    L"ipconfig", L"ifconfig", L"reg", L"services", L"sc", L"ln", L"mklink",
    L"dos2unix", L"unix2dos", L"truncate", L"split", L"xargs", L"cedit", L"edit",
    L"tar", L"zip", L"unzip", L"gzip", L"gunzip", L"json", L"jq", L"ini",
    L"ping", L"netstat", L"arp", L"start", L"path", L"prompt", L"setlocal",
    L"endlocal", L"vol", L"label", L"verify", L"break", L"keys", L"chcp",
    L"choice", L"timeout", L"assoc", L"ftype", L"robocopy", L"doskey", L"setx",
    L"shutdown", L"jobs", L"fg", L"bg", L"wait", L"true", L"false", L"help", L"title", L"exit",
    L"rem",
    L"comp", L"mem", L"mode", L"subst", L"truename",
    L"deltree", L"detach", L"msgbox", L"timer",
    L"cursor", L"debug", L"delq", L"eraq", L"rendir",
    L"strip", L"trim", L"vinfo", L"xdel", L"xdir",
    L"gosub", L"return",
    L"on", L"trap",
    L"continue", L"while", L"until", L"done", L"local",
    L"awk", L"case", L"esac", L"let", L"[[",
    L"eval", L"readonly", L"export", L"getopts", L"mktemp", L"command", L"{", L"}"
};

const size_t g_AllBuiltinVerbsCount = sizeof(g_AllBuiltinVerbs) / sizeof(g_AllBuiltinVerbs[0]);

int Builtin_Ver(void) {
    wprintf(L"CommandCore Shell [Version %s]\n", CMDC_VERSION);
    wprintf(L"(c)2026, PC/OpenSystems LLC. All Rights Reserved\n");
    return 0;
}

static bool s_BypassFunctions = false;

#define PATH_CACHE_SIZE 256

typedef struct {
    wchar_t name[128];
    wchar_t resolved[MAX_PATH_LEN];
    bool valid;
} PathCacheEntry;

static PathCacheEntry s_PathCache[PATH_CACHE_SIZE];

static unsigned int HashPathName(const wchar_t *s) {
    unsigned int h = 2166136261u;
    while (*s) {
        h ^= (unsigned int)towlower(*s++);
        h *= 16777619u;
    }
    return h % PATH_CACHE_SIZE;
}

void CmdcClearPathCache(void) {
    memset(s_PathCache, 0, sizeof(s_PathCache));
}

static bool ResolveExecutablePath(const wchar_t *name, wchar_t *outPath, size_t outSize) {
    if (!name || !*name) return false;

    /* Check in-memory PATH lookup cache for hot executables */
    bool canCache = (wcslen(name) < 128);
    unsigned int h = 0;
    if (canCache) {
        h = HashPathName(name);
        if (s_PathCache[h].valid && _wcsicmp(s_PathCache[h].name, name) == 0) {
            if (GetFileAttributesW(s_PathCache[h].resolved) != INVALID_FILE_ATTRIBUTES) {
                wcscpy_s(outPath, outSize, s_PathCache[h].resolved);
                return true;
            }
            s_PathCache[h].valid = false;
        }
    }

    const wchar_t *lastSlash = wcsrchr(name, L'\\');
    const wchar_t *lastFwdSlash = wcsrchr(name, L'/');
    const wchar_t *base = name;
    if (lastSlash && lastSlash + 1 > base) base = lastSlash + 1;
    if (lastFwdSlash && lastFwdSlash + 1 > base) base = lastFwdSlash + 1;
    bool hasExt = (wcschr(base, L'.') != NULL);

    if (hasExt) {
        if (SearchPathW(NULL, name, NULL, (DWORD)outSize, outPath, NULL)) {
            if (canCache) {
                wcscpy_s(s_PathCache[h].name, 128, name);
                wcscpy_s(s_PathCache[h].resolved, MAX_PATH_LEN, outPath);
                s_PathCache[h].valid = true;
            }
            return true;
        }
    }

    wchar_t pathExt[1024] = {0};
    if (!GetEnvironmentVariableW(L"PATHEXT", pathExt, _countof(pathExt)) || !*pathExt) {
        wcscpy_s(pathExt, _countof(pathExt), L".COM;.EXE;.BAT;.CMD;.SH");
    } else if (!wcsstr(pathExt, L".SH") && !wcsstr(pathExt, L".sh")) {
        wcscat_s(pathExt, _countof(pathExt), L";.SH");
    }

    wchar_t extBuf[1024];
    wcscpy_s(extBuf, _countof(extBuf), pathExt);
    wchar_t *pExtCtx = NULL;
    for (wchar_t *ext = wcstok_s(extBuf, L";", &pExtCtx); ext; ext = wcstok_s(NULL, L";", &pExtCtx)) {
        if (*ext) {
            if (SearchPathW(NULL, name, ext, (DWORD)outSize, outPath, NULL)) {
                if (canCache) {
                    wcscpy_s(s_PathCache[h].name, 128, name);
                    wcscpy_s(s_PathCache[h].resolved, MAX_PATH_LEN, outPath);
                    s_PathCache[h].valid = true;
                }
                return true;
            }
        }
    }
    return false;
}

int Builtin_Command(wchar_t *args) {
    if (!args) return 0;
    wchar_t *trimmed = TrimWhitespace(args);
    if (!*trimmed) return 0;

    bool flagV = false;
    bool flagVerbose = false;
    wchar_t *p = trimmed;

    while (*p == L'-') {
        if (wcscmp(p, L"--") == 0) {
            p += 2;
            while (*p == L' ' || *p == L'\t') p++;
            break;
        }
        if (p[1] == L'v' && (p[2] == L' ' || p[2] == L'\t' || p[2] == L'\0')) {
            flagV = true;
            p += 2;
            while (*p == L' ' || *p == L'\t') p++;
        } else if (p[1] == L'V' && (p[2] == L' ' || p[2] == L'\t' || p[2] == L'\0')) {
            flagVerbose = true;
            p += 2;
            while (*p == L' ' || *p == L'\t') p++;
        } else if (p[1] == L'p' && (p[2] == L' ' || p[2] == L'\t' || p[2] == L'\0')) {
            p += 2;
            while (*p == L' ' || *p == L'\t') p++;
        } else if (p[1] == L'p' && p[2] == L'v' && (p[3] == L' ' || p[3] == L'\t' || p[3] == L'\0')) {
            flagV = true;
            p += 3;
            while (*p == L' ' || *p == L'\t') p++;
        } else if (p[1] == L'v' && p[2] == L'p' && (p[3] == L' ' || p[3] == L'\t' || p[3] == L'\0')) {
            flagV = true;
            p += 3;
            while (*p == L' ' || *p == L'\t') p++;
        } else {
            break;
        }
    }

    if (!*p) return 0;

    if (!flagV && !flagVerbose) {
        bool savedBypass = s_BypassFunctions;
        s_BypassFunctions = true;
        int rc = DispatchCommandInternal(p);
        s_BypassFunctions = savedBypass;
        return rc;
    }

    int overallRc = 0;
    wchar_t *cursor = p;
    wchar_t token[MAX_PATH_LEN];
    while (ReadPathToken(&cursor, token, MAX_PATH_LEN)) {
        if (!token[0]) continue;

        /* 1. Check Alias */
        bool found = false;
        for (size_t i = 0; i < _countof(g_Aliases); i++) {
            if (g_Aliases[i].used && _wcsicmp(g_Aliases[i].name, token) == 0) {
                if (flagV) {
                    wprintf(L"%s\n", g_Aliases[i].value);
                } else {
                    wprintf(L"%s is an alias for %s\n", g_Aliases[i].name, g_Aliases[i].value);
                }
                found = true;
                break;
            }
        }
        if (found) continue;

        /* 2. Check Shell Function */
        ShellFunction *fn = FindShellFunction(token);
        if (fn) {
            if (flagV) {
                wprintf(L"%s\n", token);
            } else {
                wprintf(L"%s is a shell function\n", token);
            }
            continue;
        }

        /* 3. Check Builtin */
        bool isBuiltin = false;
        for (size_t i = 0; i < g_AllBuiltinVerbsCount; i++) {
            if (_wcsicmp(token, g_AllBuiltinVerbs[i]) == 0) {
                isBuiltin = true;
                break;
            }
        }
        if (isBuiltin) {
            if (flagV) {
                wprintf(L"%s\n", token);
            } else {
                wprintf(L"%s is a shell builtin\n", token);
            }
            continue;
        }

        /* 4. Check External Executable in PATH */
        wchar_t exePath[MAX_PATH_LEN] = {0};
        if (ResolveExecutablePath(token, exePath, _countof(exePath))) {
            if (flagV) {
                wprintf(L"%s\n", exePath);
            } else {
                wprintf(L"%s is %s\n", token, exePath);
            }
            continue;
        }

        /* 5. Not found */
        if (flagVerbose) {
            wprintf(L"sh: command: %s: not found\n", token);
        }
        overallRc = 1;
    }

    return overallRc;
}

void Builtin_Help(const wchar_t *topic) {
    if (!topic || wcslen(topic) == 0) {
        wprintf(L"CommandCore Shell Command Architecture & Built-in Index:\n");
        wprintf(L"===============================================================================\n\n");

        wprintf(L"[ CMD & WINDOWS SHELL UTILITIES ]\n");
        wprintf(L"-------------------------------------------------------------------------------\n");
        wprintf(L"ASSOC [.ext[=type]]  Displays or modifies file extension associations.\n");
        wprintf(L"ATTRIB [+-rhsa] [p]  Displays or changes file attributes (alias: CHMOD).\n");
        wprintf(L"CD [dir]             Displays or changes the current directory (alias: CHDIR).\n");
        wprintf(L"CEDIT <file>         Built-in interactive console text editor (alias: EDIT).\n");
        wprintf(L"CHCP [nnn]           Displays or sets the active console code page.\n");
        wprintf(L"CHOICE [/C c] [/M m] Prompts user to select from a list of single-key choices.\n");
        wprintf(L"CLIP [file]          Copies file or stdin text to the Windows clipboard.\n");
        wprintf(L"CLS                  Clears the console screen buffer (alias: CLEAR).\n");
        wprintf(L"COLOR [hex_attr]     Sets console foreground/background colors (e.g. COLOR 0A).\n");
        wprintf(L"COMP <f1> <f2> [opts] Compares two files byte-by-byte (offsets and differences).\n");
        wprintf(L"COPY [-r] <s> <d>    Copies files or directory trees (aliases: CP, XCOPY).\n");
        wprintf(L"CURSOR [opts]        Controls console cursor shape and visibility.\n");
        wprintf(L"DATE / TIME          Displays the current local date and timestamp.\n");
        wprintf(L"DEBUG [file]         Interactive hex machine debugger and memory inspector.\n");
        wprintf(L"DEL [-rf] <path>     Deletes files or directories (aliases: ERASE, RM).\n");
        wprintf(L"DELQ [/s] <files>    Interactive query file deletion (alias: ERAQ).\n");
        wprintf(L"DELTREE [/y] <dir>   Unconditionally removes directory trees and stripped attributes.\n");
        wprintf(L"DIR [path]           Lists files and subdirectories.\n");
        wprintf(L"LS [options] [path]  Lists files in Unix style (BSD flags).\n");
        wprintf(L"DOSKEY [opts]        Edits command lines, recalls commands, and creates macros.\n");
        wprintf(L"ECHO [message]       Displays a message or controls script echoing.\n");
        wprintf(L"FILESYNC <src> <dst>  Synchronizes files/directories locally or across network.\n");
        wprintf(L"FIND [dir] [opts]    Recursively searches directories (-name <pat>, -type f|d).\n");
        wprintf(L"FINDSTR [opts] <pat> [file ...] Native in-memory line search (alias: GREP).\n");
        wprintf(L"FTYPE [type[=cmd]]   Displays or modifies file type open commands.\n");
        wprintf(L"HELP [command]       Displays built-in command help.\n");
        wprintf(L"KEYS [ON|OFF]        Enables or disables keyboard command editing.\n");
        wprintf(L"LABEL [d:][label]    Creates, changes, or deletes the volume label of a disk.\n");
        wprintf(L"MD [-p] <dir>        Creates directories (alias: MKDIR).\n");
        wprintf(L"MEM                  Displays system physical, commit, and process memory stats.\n");
        wprintf(L"MODE [con:] [opts]   Displays or configures console screen dimensions and code page.\n");
        wprintf(L"MORE [file]          Paginates output one console screen at a time (alias: LESS).\n");
        wprintf(L"MOVE <src> <dst>     Moves a file or directory (alias: MV).\n");
        wprintf(L"MSGBOX [t] m [opts]  Displays native Win32 dialog and sets ERRORLEVEL to button.\n");
        wprintf(L"OPEN [path|url]      Opens a file, directory, or URL with default app (alias: EXPLORE).\n");
        wprintf(L"OSVER                Displays the detected Windows and kernel version.\n");
        wprintf(L"PASTE                Writes current Windows clipboard text to stdout.\n");
        wprintf(L"PATH [path[;...]]    Displays or sets the search path for executable files.\n");
        wprintf(L"PAUSE                Waits for a key or redirected input before continuing.\n");
        wprintf(L"PROMPT [text]        Changes the CommandCore command prompt.\n");
        wprintf(L"RD [/s] <dir>        Removes a directory (alias: RMDIR).\n");
        wprintf(L"REG <op> <key> [...] Queries, sets, or deletes Windows Registry values.\n");
        wprintf(L"REN <src> <dst>      Renames a file or directory (alias: RENAME).\n");
        wprintf(L"RENDIR <old> <new>   Renames directories without nesting side effects.\n");
        wprintf(L"REPLACE <s> <d> [o]  Replaces or selectively adds files across directories.\n");
        wprintf(L"ROBOCOPY <s> <d> ... Robust file and directory tree copy utility.\n");
        wprintf(L"SERVICES [filter]    Lists Windows services and states (alias: SC).\n");
        wprintf(L"SET [/A|/P] [v=val]  Lists, sets, prompts (/P), or evaluates (/A) variables.\n");
        wprintf(L"SETLOCAL / ENDLOCAL  Begins or restores local environment changes in scripts.\n");
        wprintf(L"SETX [/M] <var> <val> Sets environment variables persistently in user/system registry.\n");
        wprintf(L"SHUTDOWN [/s|/r|/a]   Powers down, restarts, or aborts system shutdown.\n");
        wprintf(L"START [opts] <prog>  Starts a separate window or runs a program or document.\n");
        wprintf(L"STRIP [/t][/b][/c] f In-place whitespace and line-break sanitizer (alias: TRIM).\n");
        wprintf(L"SUBST [d: path | /d] Maps a local directory to a virtual drive letter or deletes it.\n");
        wprintf(L"SUDO [command ...]   Executes a command with elevated UAC privileges (alias: ELEVATE).\n");
        wprintf(L"TIMEOUT [/T] <sec>   Pauses the command processor for the specified seconds.\n");
        wprintf(L"TITLE [string]       Sets the console window title.\n");
        wprintf(L"TREE [dir]           Renders a visual hierarchy of directories and files.\n");
        wprintf(L"TRUENAME [path]      Resolves virtual drives, junctions, and relative paths.\n");
        wprintf(L"TYPE [file]          Displays a file or stdin contents (alias: CAT).\n");
        wprintf(L"VER                  Displays the CommandCore version.\n");
        wprintf(L"VERIFY [ON|OFF]      Tells CommandCore whether to verify file writes.\n");
        wprintf(L"VINFO [drive:]       Extended filesystem telemetry and cluster allocation report.\n");
        wprintf(L"VOL [drive:]         Displays a disk volume label and serial number.\n");
        wprintf(L"WHERE <command>      Locates a built-in, alias, or PATH binary (alias: WHICH).\n");
        wprintf(L"XDEL [/s][/p][/r] ... Extended file and directory deletion with secure wipe.\n");
        wprintf(L"XDIR [/s][/t][/b] ... Extended directory browser with attributes and cluster stats.\n\n");

        wprintf(L"[ BATCH SCRIPT ENGINE & FLOW CONTROL ]\n");
        wprintf(L"-------------------------------------------------------------------------------\n");
        wprintf(L"CALL <script> [...]  Executes a nested script in-process (aliases: SOURCE, .).\n");
        wprintf(L"FOR %%v IN (...) DO c Iterates over a word list or wildcard pattern.\n");
        wprintf(L"GOSUB <label>        Executes an internal batch subroutine saving return position.\n");
        wprintf(L"GOTO <label>         Jumps to :label inside a batch or shell script.\n");
        wprintf(L"IF [NOT] <cond> <c>  Conditionally executes a command (EXIST, ERRORLEVEL, ==).\n");
        wprintf(L"ON ERROR GOTO <lbl>  Installs automatic error trap jump on command failure.\n");
        wprintf(L"RETURN [code]        Returns from an internal subroutine to calling script line.\n");
        wprintf(L"SHIFT [/n]           Shifts positional script arguments starting at index n.\n\n");

        wprintf(L"[ POSIX & UNIX UTILITIES ]\n");
        wprintf(L"-------------------------------------------------------------------------------\n");
        wprintf(L"ALIAS [name=value]   Defines or lists command aliases (see also: UNALIAS).\n");
        wprintf(L"AWK [-F sep] <prg> [f] Pattern scanning and text processing language.\n");
        wprintf(L"BASE64 [-d] [file]   Encodes or decodes Base64 data from a file or stdin.\n");
        wprintf(L"BASENAME <p> [suf]   Strips directory and optional suffix from a path.\n");
        wprintf(L"CAL                  Displays formatted monthly calendar grid.\n");
        wprintf(L"CALC [-p n] <expr>   Evaluates floating-point and fractional math (alias: BC).\n");
        wprintf(L"COLUMN [-t] [-s c] f Formats delimited input into aligned table columns.\n");
        wprintf(L"COMMAND [-v|-V] <c>  Runs utility bypassing functions or identifies command location.\n");
        wprintf(L"CUT -f list [-s] [-d delim] [file ...] Extracts delimited fields (BSD cut).\n");
        wprintf(L"DF                   Lists mounted drives and free/total capacity (alias: DRIVES).\n");
        wprintf(L"DIFF <f1> <f2>       Compares two files and displays differences (aliases: FC, CMP).\n");
        wprintf(L"DIRNAME <path>       Prints the parent directory portion of a path.\n");
        wprintf(L"DIRS                 Lists the current pushd/popd directory stack.\n");
        wprintf(L"DOS2UNIX <file>      Converts CRLF line endings to LF (see also: UNIX2DOS).\n");
        wprintf(L"DU [-s] [path]       Summarizes recursive directory disk usage in KB.\n");
        wprintf(L"ENVSUBST [file]      Substitutes environment variables ($VAR / ${VAR}) in text streams.\n");
        wprintf(L"EXPR <a> <op> <b>    Evaluates 64-bit integer arithmetic (+, -, *, /, %%).\n");
        wprintf(L"GREP [-i][-v][-n] ... Searches text for regex/string matches (alias: FINDSTR).\n");
        wprintf(L"GZIP [-d] [-k] <f>   Compresses or decompresses (-d) a .gz file (alias: GUNZIP).\n");
        wprintf(L"HEAD [-n count] [f]  Prints the first lines of a file or stdin.\n");
        wprintf(L"HISTORY              Lists commands entered in this interactive session.\n");
        wprintf(L"KILL <pid|name>      Terminates a process by PID or name.\n");
        wprintf(L"LN [-s] <tgt> <link> Creates hard or symbolic (-s) links (alias: MKLINK).\n");
        wprintf(L"NL [file]            Numbers lines from a file or stdin.\n");
        wprintf(L"PRINTF <fmt> [...]   Formats and prints text with escape sequences.\n");
        wprintf(L"PS [filter]          Lists running processes and PIDs.\n");
        wprintf(L"PUSHD / POPD <dir>   Pushes directory onto stack or pops back to previous directory.\n");
        wprintf(L"PWD                  Displays the current directory.\n");
        wprintf(L"READ [-p prm] <var>  Reads a line from stdin into an environment variable.\n");
        wprintf(L"REALPATH <path>      Resolves and prints the canonical full path.\n");
        wprintf(L"REV [file]           Reverses characters on each line from a file or stdin.\n");
        wprintf(L"SED [-i] s/a/b/g [f] Stream search-and-replace on a file or stdin.\n");
        wprintf(L"SEQ [-w] [-s sep] [fst [stp]] <l>  Prints a numeric sequence of integers.\n");
        wprintf(L"SH [-c cmd] [file]   Executes POSIX shell scripts or commands inline (alias: BASH).\n");
        wprintf(L"SLEEP <seconds>      Delays for a whole number of seconds.\n");
        wprintf(L"SORT [-r][-u][-i][-n] Sorts lines textually or numerically (-n).\n");
        wprintf(L"SPLIT [-l n] <f> [p] Splits a text file into line-bounded chunks.\n");
        wprintf(L"STAT <path>          Displays detailed file size, attributes, and timestamps.\n");
        wprintf(L"STRINGS [-n len] <f> Prints printable ASCII strings found in a binary file.\n");
        wprintf(L"SYSINFO              Displays CPU, RAM, and uptime stats (aliases: FREE, UPTIME).\n");
        wprintf(L"TAIL [-n count] [f]  Prints the last lines of a file or stdin.\n");
        wprintf(L"TAR -cf|-tf|-xf <f>  Creates, lists, or extracts POSIX ustar .tar archives.\n");
        wprintf(L"TASKKILL [/PID|/IM]  Terminates tasks by PID, image name, or filter (/F, /T).\n");
        wprintf(L"TASKLIST [/FO fmt]   Displays running processes with cmd-compatible qualifiers.\n");
        wprintf(L"TEE [-a] <file>      Copies stdin to both stdout and a file.\n");
        wprintf(L"TEST <expr>          Evaluates a POSIX-style condition (alias: [).\n");
        wprintf(L"TIMEIT <cmd ...>     Measures command execution time in milliseconds.\n");
        wprintf(L"TIMER [id] [on|off]  Hardware-timed persistent stopwatches (0-9) for profiling.\n");
        wprintf(L"TOUCH <file> [...]   Creates files or updates their timestamps.\n");
        wprintf(L"TR [-Ccdsu] <s1> [s2]  Translates, deletes, squeezes, or complements characters.\n");
        wprintf(L"TRAP <cmd> <sig>     Installs signal and event trap handler (EXIT, INT, ERR).\n");
        wprintf(L"TRUE / FALSE         Returns exit status 0 (TRUE) or 1 (FALSE).\n");
        wprintf(L"TS [fmt] [file]      Prepends real-time ISO/custom timestamps to streaming input.\n");
        wprintf(L"UNALIAS <name>       Removes a defined command alias.\n");
        wprintf(L"UNIQ [-c][-i][-d][-u] [file] Filters adjacent duplicate lines from a file or stdin.\n");
        wprintf(L"UNIX2DOS <file>      Converts LF line endings to CRLF (see also: DOS2UNIX).\n");
        wprintf(L"UNSET <var>          Removes an environment variable.\n");
        wprintf(L"UNTIL <cond>; DO ... Executes loop body until condition evaluates to true (POSIX).\n");
        wprintf(L"UNZIP [-l] <f> [-d]  Lists or extracts files from a .zip archive.\n");
        wprintf(L"WATCH [-n sec] <cmd> Repeatedly executes a command at a fixed interval.\n");
        wprintf(L"WC [-l][-w][-c] [f]  Counts lines, words, and characters in a file or stdin.\n");
        wprintf(L"WHILE <cond>; DO ... Executes loop body while condition evaluates to true (POSIX).\n");
        wprintf(L"WHOAMI               Displays the current domain and user identity.\n");
        wprintf(L"XARGS [cmd ...]      Appends items from stdin as arguments to a command.\n");
        wprintf(L"XXD [-l len] [file]  Prints a canonical hex + ASCII dump (alias: HEXDUMP).\n");
        wprintf(L"ZIP [-r] <f.zip> ... Creates a .zip archive from files or directories.\n\n");

        wprintf(L"[ CRYPTO & HASHING ]\n");
        wprintf(L"-------------------------------------------------------------------------------\n");
        wprintf(L"CRC32 <file>         Computes the IEEE 802.3 CRC-32 checksum of a file.\n");
        wprintf(L"MD5 <file>           Computes the RFC 1321 MD5 hex digest of a file.\n");
        wprintf(L"RANDOM [min] [max]   Generates a pseudo-random integer.\n");
        wprintf(L"SHA256 <file>        Computes the FIPS 180-4 SHA-256 digest (alias: CHECKSUM).\n");
        wprintf(L"UUIDGEN              Generates a random RFC 4122 version 4 UUID.\n\n");

        wprintf(L"[ NETWORKING & SYSTEM DIAGNOSTICS ]\n");
        wprintf(L"-------------------------------------------------------------------------------\n");
        wprintf(L"ARP [-a]             Displays the IPv4-to-MAC physical address table.\n");
        wprintf(L"BEEP [freq] [ms]     Plays a tone through the system speaker.\n");
        wprintf(L"CURL [opts] <url>    Transfers data from or to an HTTP/HTTPS server (alias: HTTP).\n");
        wprintf(L"DNS <hostname>       Resolves IPv4/IPv6 addresses for a host (alias: NSLOOKUP).\n");
        wprintf(L"HOSTNAME             Displays the system computer name.\n");
        wprintf(L"INI <get|set> <f>..  Reads or writes values in .ini configuration files.\n");
        wprintf(L"IPCONFIG             Displays local host and bound IPv4/IPv6 addresses.\n");
        wprintf(L"JSON <path> [file]   Queries fields from JSON files or stdin (alias: JQ).\n");
        wprintf(L"NETSTAT [-a]         Displays active TCP connections, UDP ports, and PIDs.\n");
        wprintf(L"PING [-n c] <host>   Sends ICMP echo requests and measures round-trip latency.\n");
        wprintf(L"TESTPORT <h> <port>  Tests TCP connectivity and latency (alias: NC).\n\n");

        wprintf(L"[ JOB CONTROL & SHELL EXECUTION ]\n");
        wprintf(L"-------------------------------------------------------------------------------\n");
        wprintf(L"BG [job_spec]        Resumes a stopped job in the background.\n");
        wprintf(L"BREAK [ON|OFF]       Sets Ctrl+C checking (DOS) or terminates enclosing loop (POSIX).\n");
        wprintf(L"CONTINUE [n]         Skips to next iteration of enclosing loop (POSIX).\n");
        wprintf(L"DETACH <cmd ...>     Spawns an autonomous background daemon detached from console.\n");
        wprintf(L"EXIT [code]          Quits CommandCore with an optional exit code.\n");
        wprintf(L"FG [job_spec]        Brings a background job to the foreground.\n");
        wprintf(L"JOBS                 Lists active background jobs and their states.\n");
        wprintf(L"WAIT [job_spec|pid]  Waits for background jobs to complete.\n\n");

        wprintf(L"Embedded Script Interpreters & Expansions:\n");
        wprintf(L"  *.bat / *.cmd  Native DOS batch processor (REM, ::, :label, GOTO, IF, FOR, CALL, SHIFT, @ECHO, %%VAR%%, %%0-%%9, %%*)\n");
        wprintf(L"  *.sh           Native POSIX shell runner (#!, export, for/while/until loops, break/continue, func() {}, set -e/-x, ${VAR:-def})\n");
        wprintf(L"  $(cmd) / `cmd` Inline command output substitution; $((expr)) inline 64-bit arithmetic expansion.\n");
        wprintf(L"  <(cmd)         Process substitution via Win32 named pipes (streams command stdout to pipe).\n");
        wprintf(L"Interactive Console: Up/Down arrows navigate history; Tab autocompletes commands/files.\n");
        wprintf(L"Operators: | for pipelines; &&, ||, &, ; for chaining; <, >, >> for redirection.\n");
        wprintf(L"Scripts return the last command's status; built-ins return 0 on success, 1 on failure.\n");
    } else {
        if (_wcsicmp(topic, L"alias") == 0 || _wcsicmp(topic, L"unalias") == 0) {
            wprintf(L"ALIAS [name=value] defines or lists command aliases; UNALIAS <name> removes one.\n");
        } else if (_wcsicmp(topic, L"arp") == 0) {
            wprintf(L"ARP [-a] displays the IPv4-to-MAC physical address translation table.\n");
        } else if (_wcsicmp(topic, L"attrib") == 0 || _wcsicmp(topic, L"chmod") == 0) {
            wprintf(L"ATTRIB [+r|-r] [+h|-h] [+s|-s] [+a|-a] [path] views or modifies file attributes.\n");
        } else if (_wcsicmp(topic, L"base64") == 0) {
            wprintf(L"BASE64 [-d] [file] encodes or decodes (-d) Base64 from a file or stdin.\n");
        } else if (_wcsicmp(topic, L"basename") == 0) {
            wprintf(L"BASENAME <path> [suffix] prints the terminal filename with optional suffix removed.\n");
        } else if (_wcsicmp(topic, L"beep") == 0) {
            wprintf(L"BEEP [frequency_hz] [duration_ms] emits a system tone (default 750Hz, 200ms).\n");
        } else if (_wcsicmp(topic, L"call") == 0 || _wcsicmp(topic, L"source") == 0 ||
                   wcscmp(topic, L".") == 0) {
            wprintf(L"CALL <script | :label> [args ...] runs a script or jumps to :subroutine in current shell.\n");
        } else if (_wcsicmp(topic, L"cd") == 0 || _wcsicmp(topic, L"chdir") == 0 ||
                   _wcsicmp(topic, L"pwd") == 0) {
            wprintf(L"CD [directory] changes the current directory; CD or PWD displays it.\n");
        } else if (_wcsicmp(topic, L"cedit") == 0 || _wcsicmp(topic, L"edit") == 0) {
            wprintf(L"CEDIT <file> opens the built-in console text editor (alias: EDIT).\n");
            wprintf(L"Shortcuts: Ctrl+S saves, Ctrl+Q/ESC exits, Arrow/Home/End/PgUp/PgDn navigate.\n");
            wprintf(L"Script mode: CEDIT -w <file> <line...> writes lines; CEDIT -a <file> <line> appends.\n");
        } else if (_wcsicmp(topic, L"clip") == 0 || _wcsicmp(topic, L"paste") == 0) {
            wprintf(L"CLIP [file] copies text to the Windows clipboard; PASTE prints clipboard text.\n");
        } else if (_wcsicmp(topic, L"cls") == 0 || _wcsicmp(topic, L"clear") == 0) {
            wprintf(L"CLS clears the console screen buffer.\n");
        } else if (_wcsicmp(topic, L"color") == 0) {
            wprintf(L"COLOR [hex_attr] sets console foreground/background colors (or resets with no args).\n");
        } else if (_wcsicmp(topic, L"column") == 0) {
            wprintf(L"COLUMN [-t] [-s delimiter] [file]\n"
                    L"Formats input lines into an aligned multi-column table.\n"
                    L"  -t            Determine number of columns and create table.\n"
                    L"  -s <delim>    Specify delimiter characters (e.g. -s, for CSV).\n");
        } else if (_wcsicmp(topic, L"comp") == 0) {
            wprintf(L"COMP <file1> <file2> [/d] [/a] [/n=count]\n");
            wprintf(L"Compares the contents of two files byte-by-byte.\n");
            wprintf(L"  /d         Displays differences in decimal format.\n");
            wprintf(L"  /a         Displays differences as ASCII characters.\n");
            wprintf(L"  /n=count   Compares only up to the specified mismatch count (default: 10).\n");
        } else if (_wcsicmp(topic, L"copy") == 0 || _wcsicmp(topic, L"cp") == 0 ||
                   _wcsicmp(topic, L"xcopy") == 0) {
            wprintf(L"COPY [-r] <source> <destination> copies a file or directory tree (with -r or /s).\n");
        } else if (_wcsicmp(topic, L"crc32") == 0) {
            wprintf(L"CRC32 <file> computes and prints the 32-bit IEEE 802.3 CRC hex digest of a file.\n");
        } else if (_wcsicmp(topic, L"cut") == 0) {
            wprintf(L"CUT -f list [-s] [-d delim] [file ...] selects delimited fields; -c list selects characters.\n"
                    L"  list is N, N-M, N-, -M, or a comma-separated combination (1-based).\n");
        } else if (_wcsicmp(topic, L"cursor") == 0) {
            wprintf(L"CURSOR [BLOCK | UNDERLINE | LINE | ON | OFF | SIZE <1-100>]\n"
                    L"Configures console cursor appearance and visibility.\n");
        } else if (_wcsicmp(topic, L"date") == 0 || _wcsicmp(topic, L"time") == 0) {
            wprintf(L"DATE / TIME prints the current local timestamp (YYYY-MM-DD HH:MM:SS).\n");
        } else if (_wcsicmp(topic, L"debug") == 0) {
            wprintf(L"DEBUG [file]\n"
                    L"Interactive machine debugger and hex memory inspector (d, e, f, s, r, w, q).\n");
        } else if (_wcsicmp(topic, L"del") == 0 || _wcsicmp(topic, L"erase") == 0 ||
                   _wcsicmp(topic, L"rm") == 0) {
            wprintf(L"DEL [-r] [-f] <path> [...] deletes files or directories (alias: RM).\n");
        } else if (_wcsicmp(topic, L"delq") == 0 || _wcsicmp(topic, L"eraq") == 0) {
            wprintf(L"DELQ [/s] <filespec>\n"
                    L"Interactive query file deletion prompting before each removal (alias: ERAQ).\n");
        } else if (_wcsicmp(topic, L"deltree") == 0) {
            wprintf(L"DELTREE [/Y] <directory_or_file ...>\n");
            wprintf(L"Deletes a directory and all subdirectories, resetting read-only/hidden attributes.\n");
            wprintf(L"  /Y    Suppresses prompting for confirmation.\n");
        } else if (_wcsicmp(topic, L"detach") == 0) {
            wprintf(L"DETACH <command ...>\n");
            wprintf(L"Launches an autonomous daemon process detached from the current console.\n");
            wprintf(L"Runs with no console window and continues running even after CommandCore exits.\n");
        } else if (_wcsicmp(topic, L"df") == 0 || _wcsicmp(topic, L"drives") == 0) {
            wprintf(L"DF [-h | -H | -k | -m | -P] lists mounted drives with filesystem type and total, used, and available space.\n");
            wprintf(L"-h human-readable (1024), -H human-readable (1000), -k 1K blocks (default), -m 1M blocks.\n");
        } else if (_wcsicmp(topic, L"diff") == 0 || _wcsicmp(topic, L"fc") == 0 ||
                   _wcsicmp(topic, L"filecomp") == 0 ||
                   _wcsicmp(topic, L"cmp") == 0) {
            wprintf(L"FILECOMP [/A] [/B] [/C] [/L] [/N] [/W] <file1> <file2>\n"
                    L"Compares two files or sets of files and displays the differences.\n"
                    L"Switches:\n"
                    L"  /A  Abbreviate output to first and last lines of difference blocks\n"
                    L"  /B  Binary comparison (byte-by-byte)\n"
                    L"  /C  Ignore case\n"
                    L"  /L  ASCII line comparison\n"
                    L"  /N  Display line numbers\n"
                    L"  /W  Compress whitespace (tabs and spaces)\n");
        } else if (_wcsicmp(topic, L"dir") == 0) {
            wprintf(L"DIR [path] lists matching files and subdirectories.\n");
        } else if (_wcsicmp(topic, L"ls") == 0) {
            wprintf(L"LS [-1ABCFRSTabcdfhiklmpqrstuwx] [file ...] lists files in Unix style (BSD flags). LS /? shows details.\n");
        } else if (_wcsicmp(topic, L"dirname") == 0) {
            wprintf(L"DIRNAME <path> prints the parent directory portion of a path.\n");
        } else if (_wcsicmp(topic, L"dirs") == 0) {
            wprintf(L"DIRS prints the active directory stack managed by PUSHD and POPD.\n");
        } else if (_wcsicmp(topic, L"dns") == 0 || _wcsicmp(topic, L"nslookup") == 0 ||
                   _wcsicmp(topic, L"resolve") == 0) {
            wprintf(L"DNS <hostname> resolves IPv4 and IPv6 addresses for a hostname.\n");
        } else if (_wcsicmp(topic, L"dos2unix") == 0 || _wcsicmp(topic, L"unix2dos") == 0) {
            wprintf(L"DOS2UNIX / UNIX2DOS <file> converts line endings between CRLF and LF in-place.\n");
        } else if (_wcsicmp(topic, L"doskey") == 0) {
            wprintf(L"DOSKEY [macroname=command]  Defines or updates a command macro.\n");
            wprintf(L"DOSKEY /history             Displays command history (equivalent to HISTORY).\n");
            wprintf(L"DOSKEY /macros              Displays defined macros (equivalent to ALIAS).\n");
        } else if (_wcsicmp(topic, L"du") == 0) {
            wprintf(L"DU [-s] [path] recursively sums file sizes in KB (-s for summary only).\n");
        } else if (_wcsicmp(topic, L"echo") == 0) {
            wprintf(L"ECHO [ON | OFF] controls script command echoing; ECHO <message> prints text.\n");
        } else if (_wcsicmp(topic, L"exit") == 0) {
            wprintf(L"EXIT [/B] [code] exits CommandCore or exits current batch script (/B) with code.\n");
        } else if (_wcsicmp(topic, L"calc") == 0 || _wcsicmp(topic, L"bc") == 0) {
            wprintf(L"CALC [-p precision] <expression> (alias: bc)\n");
            wprintf(L"Evaluates floating-point, fractional math, power (^), functions and constants.\n");
            wprintf(L"Functions: sqrt(x), abs(x), sin(x), cos(x), tan(x), log(x), exp(x), round(x), floor(x), ceil(x)\n");
            wprintf(L"Constants: pi (3.14159...), e (2.71828...)\n");
            wprintf(L"Options:   -p <n> : round result to n decimal places\n");
            wprintf(L"Stdin:     Supports piped input stream (e.g. echo 2.5 * 4 | calc)\n");
        } else if (_wcsicmp(topic, L"expr") == 0) {
            wprintf(L"EXPR <expression> evaluates arithmetic and fractional expressions.\n");
        } else if (_wcsicmp(topic, L"envsubst") == 0) {
            wprintf(L"ENVSUBST [file]\n"
                    L"Substitutes environment variables in format $VAR or ${VAR} from stdin or file.\n");
        } else if (_wcsicmp(topic, L"filesync") == 0) {
            wprintf(L"FILESYNC <source> <destination> [options]\n"
                    L"Synchronizes files and directory trees across local disks or network shares with verification.\n\n"
                    L"Options:\n"
                    L"  /S, /R, -r         Recursive directory synchronization.\n"
                    L"  /U, -u             Update: copy only if source file is newer or size differs.\n"
                    L"  /C, -c             Verify: perform cryptographic checksum verification after copy.\n"
                    L"  /D, --delete       Delete destination files that do not exist in source (mirroring).\n"
                    L"  /N, -n             Dry-run: simulate execution without writing changes.\n"
                    L"  /P, -p             Preserve original file timestamps and attributes.\n"
                    L"  /B, -b             Backup: rename existing destination files before overwriting.\n"
                    L"  /X <pat>, -x <pat> Exclude files matching wildcard pattern.\n"
                    L"  /V, -v             Verbose: display detailed per-file transfer metrics.\n"
                    L"  /Q, -q             Quiet: suppress informational output, show errors only.\n"
                    L"  /?                 Display this help information.\n");
        } else if (_wcsicmp(topic, L"find") == 0) {
            wprintf(L"FIND [dir] [-name pattern] [-type f|d] recursively searches for files or folders.\n");
        } else if (_wcsicmp(topic, L"for") == 0) {
            wprintf(L"FOR %%v IN (set) DO <cmd>              Iterates over items or wildcard files.\n");
            wprintf(L"FOR /D %%v IN (dir_pat) DO <cmd>        Matches directory names only.\n");
            wprintf(L"FOR /R [dir] %%v IN (pat) DO <cmd>     Recursively walks directory tree.\n");
            wprintf(L"FOR /L %%v IN (start,step,end) DO <cmd> Numeric loop from start to end.\n");
            wprintf(L"FOR /F %%v IN ('command') DO <cmd>      Iterates over output lines of a command.\n");
            wprintf(L"FOR <var> IN <words>; DO <cmd>; DONE   POSIX loop syntax over word list or wildcards.\n");
        } else if (_wcsicmp(topic, L"while") == 0) {
            wprintf(L"WHILE <condition>; DO <command>; DONE\n"
                    L"Repeatedly executes loop body while <condition> evaluates to exit code 0.\n");
        } else if (_wcsicmp(topic, L"until") == 0) {
            wprintf(L"UNTIL <condition>; DO <command>; DONE\n"
                    L"Repeatedly executes loop body until <condition> evaluates to exit code 0.\n");
        } else if (_wcsicmp(topic, L"continue") == 0) {
            wprintf(L"CONTINUE [n]\n"
                    L"Skips the remainder of the current iteration in an enclosing for, while, or until loop.\n");
        } else if (_wcsicmp(topic, L"where") == 0 || _wcsicmp(topic, L"which") == 0) {
            wprintf(L"WHERE <command> identifies aliases, built-ins, or PATH binaries via PATHEXT.\n");
        } else if (_wcsicmp(topic, L"findstr") == 0 || _wcsicmp(topic, L"grep") == 0) {
            wprintf(L"FINDSTR [/b] [/e] [/s] [/i] [/x] [/v] [/n] [/m] [/c:string] <pattern> [file ...]\n");
            wprintf(L"Searches for strings in files (alias: GREP).\n");
            wprintf(L"Flags:\n");
            wprintf(L"  /B         Matches pattern if at the beginning of a line.\n");
            wprintf(L"  /E         Matches pattern if at the end of a line.\n");
            wprintf(L"  /S         Searches matching files in current directory and subdirectories.\n");
            wprintf(L"  /I         Case-insensitive search.\n");
            wprintf(L"  /X         Prints lines that match exactly.\n");
            wprintf(L"  /V         Prints only lines that do not match.\n");
            wprintf(L"  /N         Prints line numbers before matching lines.\n");
            wprintf(L"  /M         Prints only filenames containing matches.\n");
            wprintf(L"  /C:string  Specifies literal search string.\n");
            wprintf(L"Wildcards (*, ?) and stdin streams are fully supported.\n");
            wprintf(L"GNU-style grep: grep [-e pattern] [-h] [-o] [-i] [-n] [-v] [-c] [-l] [-r] [-x] <pattern> [file ...]\n");
        } else if (_wcsicmp(topic, L"gosub") == 0) {
            wprintf(L"CommandCore GOSUB - Batch Subroutine Call\n"
                    L"-------------------------------------------------------------------------------\n"
                    L"Calls an internal batch subroutine, pushing the return line position onto the\n"
                    L"subroutine call stack. Execution branches to :<label> and continues until a\n"
                    L"matching RETURN command is executed.\n\n"
                    L"Syntax:\n"
                    L"  GOSUB <label>\n"
                    L"  GOSUB :<label>\n\n"
                    L"Notes:\n"
                    L"  Subroutines can be nested up to 64 levels deep. RETURN pops the return\n"
                    L"  address and resumes on the line immediately following GOSUB.\n");
        } else if (_wcsicmp(topic, L"goto") == 0) {
            wprintf(L"GOTO <label> jumps execution to :label within a script.\n");
        } else if (_wcsicmp(topic, L"gzip") == 0 || _wcsicmp(topic, L"gunzip") == 0) {
            wprintf(L"GZIP [-d] [-k] <file> compresses or decompresses (-d / GUNZIP) RFC 1952 .gz files.\n");
        } else if (_wcsicmp(topic, L"head") == 0 || _wcsicmp(topic, L"tail") == 0) {
            wprintf(L"%s [-n count] [file] prints lines from a UTF-8 text file or stdin.\n", topic);
            wprintf(L"The default count is 10; count may also follow the file name.\n");
        } else if (_wcsicmp(topic, L"help") == 0) {
            wprintf(L"HELP [command] displays the built-in command index or help for a command.\n");
        } else if (_wcsicmp(topic, L"history") == 0) {
            wprintf(L"HISTORY lists recently executed commands (saved persistently in ~/.cmdc_history).\n");
        } else if (_wcsicmp(topic, L"hostname") == 0) {
            wprintf(L"HOSTNAME prints the local computer name.\n");
        } else if (_wcsicmp(topic, L"http") == 0 || _wcsicmp(topic, L"fetch") == 0 ||
                   _wcsicmp(topic, L"curl") == 0 || _wcsicmp(topic, L"wget") == 0) {
            wprintf(L"CURL [options] <url> (aliases: HTTP, FETCH, WGET)\n");
            wprintf(L"Options:\n");
            wprintf(L"  -X <METHOD>      Specify HTTP request method (GET, POST, PUT, DELETE, etc.)\n");
            wprintf(L"  -d <data>        Send HTTP POST/request body data (auto-sets JSON or form Content-Type)\n");
            wprintf(L"  -H \"Hdr: Val\"    Pass custom request header(s)\n");
            wprintf(L"  -I, --head       Fetch and display HTTP response headers only (HEAD)\n");
            wprintf(L"  -i, --include    Include HTTP response headers in the output\n");
            wprintf(L"  -o <file>        Write output to <file> instead of stdout\n");
            wprintf(L"  -O               Write output to a file named after the remote URL filename\n");
            wprintf(L"  -s, --silent     Silent mode (suppress status messages)\n");
            wprintf(L"  -k, --insecure   Allow insecure SSL/TLS server connections\n");
            wprintf(L"  -A <agent>       Specify custom User-Agent string\n");
        } else if (_wcsicmp(topic, L"if") == 0) {
            wprintf(L"IF [/I] [NOT] <string1> == <string2> <command> [ELSE <command>]\n");
            wprintf(L"IF [/I] [NOT] <val1> EQU|NEQ|LSS|LEQ|GTR|GEQ <val2> <command> [ELSE <command>]\n");
            wprintf(L"IF [NOT] EXIST <filename> <command> [ELSE <command>]\n");
            wprintf(L"IF [NOT] DEFINED <variable> <command> [ELSE <command>]\n");
            wprintf(L"IF [NOT] ERRORLEVEL <number> <command> [ELSE <command>]\n");
        } else if (_wcsicmp(topic, L"ini") == 0) {
            wprintf(L"INI <get|set> <file.ini> <section> <key> [value] reads or updates INI settings.\n");
        } else if (_wcsicmp(topic, L"ipconfig") == 0 || _wcsicmp(topic, L"ifconfig") == 0) {
            wprintf(L"IPCONFIG displays the local computer name and bound IPv4/IPv6 addresses.\n");
        } else if (_wcsicmp(topic, L"json") == 0 || _wcsicmp(topic, L"jq") == 0) {
            wprintf(L"JSON <key.path> [file] extracts nested keys/array items from JSON (alias: JQ).\n");
        } else if (_wcsicmp(topic, L"kill") == 0) {
            wprintf(L"KILL <pid | process_name> terminates a running process.\n");
        } else if (_wcsicmp(topic, L"taskkill") == 0) {
            Builtin_Taskkill(L"/?");
        } else if (_wcsicmp(topic, L"ln") == 0 || _wcsicmp(topic, L"mklink") == 0) {
            wprintf(L"LN [-s] <target> <link> creates a hard link or symbolic link (-s).\n");
        } else if (_wcsicmp(topic, L"md") == 0 || _wcsicmp(topic, L"mkdir") == 0) {
            wprintf(L"MD [-p] <directory> [...] creates directories, optionally including parents.\n");
        } else if (_wcsicmp(topic, L"md5") == 0) {
            wprintf(L"MD5 <file> computes and prints the RFC 1321 MD5 128-bit hex digest of a file.\n");
        } else if (_wcsicmp(topic, L"mem") == 0) {
            wprintf(L"MEM [/C | /D]\n");
            wprintf(L"Displays summary of physical RAM, pagefile/commit, and CommandCore process memory.\n");
        } else if (_wcsicmp(topic, L"mode") == 0) {
            wprintf(L"MODE CON[:] [COLS=c] [LINES=n] [CP SELECT=cp] [/STATUS]\n");
            wprintf(L"Displays or configures console screen buffer geometry and active code page.\n");
        } else if (_wcsicmp(topic, L"more") == 0 || _wcsicmp(topic, L"less") == 0) {
            wprintf(L"MORE [file] paginates text from a file or stdin one screen at a time.\n");
        } else if (_wcsicmp(topic, L"netstat") == 0) {
            wprintf(L"NETSTAT [-a] lists active IPv4 TCP connections, UDP endpoints, states, and PIDs.\n");
        } else if (_wcsicmp(topic, L"nl") == 0) {
            wprintf(L"NL [-b a|t] [file] prints lines from a file or stdin prefixed with line numbers (-b t: non-empty lines only, the default; -b a: all lines).\n");
        } else if (_wcsicmp(topic, L"open") == 0 || _wcsicmp(topic, L"explore") == 0) {
            wprintf(L"OPEN [file | directory | url] (alias: EXPLORE)\n"
                    L"Opens a target file, directory, or URL with its default Windows application.\n");
        } else if (_wcsicmp(topic, L"ping") == 0) {
            wprintf(L"PING [-n count] <host> sends ICMP echo requests and reports round-trip latency.\n");
        } else if (_wcsicmp(topic, L"printf") == 0) {
            wprintf(L"PRINTF <format> [args ...] prints formatted text supporting \\n, \\t, %%s, %%d, %%x.\n");
        } else if (_wcsicmp(topic, L"random") == 0) {
            wprintf(L"RANDOM [min] [max] prints a random integer (default 0..32767).\n");
        } else if (_wcsicmp(topic, L"rd") == 0 || _wcsicmp(topic, L"rmdir") == 0) {
            wprintf(L"RD [/s] [/q] <directory> removes a directory (recursively with /s or -r).\n");
        } else if (_wcsicmp(topic, L"read") == 0) {
            wprintf(L"READ [-p prompt] <variable> reads a line from stdin into an environment variable.\n");
        } else if (_wcsicmp(topic, L"realpath") == 0) {
            wprintf(L"REALPATH <path> resolves and prints the full absolute path.\n");
        } else if (_wcsicmp(topic, L"reg") == 0) {
            wprintf(L"REG <query|set|delete> <HKCU\\SubKey> [value] [data] inspects or updates Registry values.\n");
        } else if (_wcsicmp(topic, L"rev") == 0) {
            wprintf(L"REV [file] reverses the characters of each line from a file or stdin.\n");
        } else if (_wcsicmp(topic, L"rendir") == 0) {
            wprintf(L"RENDIR <old_dir> <new_dir>\n"
                    L"Safely renames an existing directory without nesting.\n");
        } else if (_wcsicmp(topic, L"replace") == 0) {
            wprintf(L"REPLACE <source> [dest] [/a] [/u] [/p] [/s] [/r] [/w]\n"
                    L"Replaces destination files or selectively adds missing files from source.\n");
        } else if (_wcsicmp(topic, L"return") == 0) {
            wprintf(L"CommandCore RETURN - Subroutine & Function Return\n"
                    L"-------------------------------------------------------------------------------\n"
                    L"Returns from an internal subroutine (GOSUB) or shell function (func() {}) back\n"
                    L"to the caller with an optional return exit code.\n\n"
                    L"Syntax:\n"
                    L"  RETURN [exit_code]\n\n"
                    L"Options:\n"
                    L"  [exit_code]   Optional integer exit code assigned to ERRORLEVEL / $?.\n\n"
                    L"Errors:\n"
                    L"  If RETURN is executed without a matching active GOSUB or function,\n"
                    L"  CommandCore reports a 'RETURN without matching GOSUB' error.\n");
        } else if (_wcsicmp(topic, L"sed") == 0) {
            wprintf(L"SED [-i] \"s/<old>/<new>/[g][i]\" [file] performs substring substitution.\n");
        } else if (_wcsicmp(topic, L"seq") == 0) {
            wprintf(L"SEQ [-w] [-s string] [first [step]] <last> prints a sequence of integers.\n");
        } else if (_wcsicmp(topic, L"services") == 0 || _wcsicmp(topic, L"sc") == 0) {
            wprintf(L"SERVICES [filter] lists Win32 services, PIDs, and states (RUNNING/STOPPED).\n");
        } else if (_wcsicmp(topic, L"sh") == 0 || _wcsicmp(topic, L"bash") == 0) {
            wprintf(L"SH [-c \"command\"] [script.sh [args ...]]\n"
                    L"Executes shell commands or POSIX script files with parameter expansion and control options.\n\n"
                    L"Options:\n"
                    L"  -c <cmd>    Execute string command in POSIX shell mode.\n\n"
                    L"Supported Features:\n"
                    L"  Loops:       for ... in ...; do ... done, while <cond>; do ... done, until <cond>; do ... done\n"
                    L"  Loop Flow:   break, continue\n"
                    L"  Functions:   name() { ... }, function name { ... }, return [code]\n"
                    L"  Variables:   $VAR, ${VAR}, ${VAR:-def}, ${VAR:=def}, ${#VAR}, ${VAR#pat}, ${VAR:off:len}\n"
                    L"  Expansions:  $(cmd), `cmd`, $((expr)) 64-bit integer and floating-point math\n"
                    L"  Heredocs:    << EOF, << 'EOF', <<- EOF\n"
                    L"  Execution:   set -e (errexit), set -x (xtrace), trailing \\ continuation\n"
                    L"  Windows Shims: /dev/null -> NUL, /tmp -> %%TEMP%%, $HOME -> %%USERPROFILE%%\n");
        } else if (_wcsicmp(topic, L"shift") == 0) {
            wprintf(L"CommandCore SHIFT - Positional Parameter Shift\n"
                    L"-------------------------------------------------------------------------------\n"
                    L"Shifts the position of replaceable parameters in a batch file.\n\n"
                    L"Syntax: SHIFT [/n]\n\n"
                    L"Options:\n"
                    L"  /n    Specifies the zero-based index at which to begin shifting (0 to 8).\n"
                    L"        Defaults to 1 (shifting %%1<-%%2, etc., leaving %%0 unchanged).\n"
                    L"        Using /0 shifts %%0<-%%1; using /2 keeps %%0 and %%1 unchanged.\n");
        } else if (_wcsicmp(topic, L"split") == 0) {
            wprintf(L"SPLIT [-l lines] <file> [prefix] splits a text file into chunks (xaa, xab, ...).\n");
        } else if (_wcsicmp(topic, L"pause") == 0) {
            wprintf(L"PAUSE waits for a key in the console, or a line when input is redirected.\n");
        } else if (_wcsicmp(topic, L"ps") == 0) {
            wprintf(L"PS [filter] lists running processes with PID, PPID, thread count, and image name.\n");
        } else if (_wcsicmp(topic, L"tasklist") == 0) {
            Builtin_Tasklist(L"/?");
        } else if (_wcsicmp(topic, L"set") == 0 || _wcsicmp(topic, L"env") == 0) {
            wprintf(L"SET [/A|/P] [var[=value]] lists, sets, prompts (/P), or evaluates math (/A).\n");
        } else if (_wcsicmp(topic, L"setx") == 0) {
            wprintf(L"SETX [/M] <variable> [value]\n");
            wprintf(L"Sets an environment variable persistently in the user (HKCU) or system (/M) registry.\n");
        } else if (_wcsicmp(topic, L"shutdown") == 0) {
            wprintf(L"SHUTDOWN [/s | /r | /l | /a | /h] [/f] [/t <seconds>] [/c \"comment\"]\n");
            wprintf(L"  /s           Shuts down the local computer.\n");
            wprintf(L"  /r           Restarts the local computer.\n");
            wprintf(L"  /l           Logs off the current user.\n");
            wprintf(L"  /a           Aborts a scheduled system shutdown.\n");
            wprintf(L"  /h           Puts the local computer into hibernation.\n");
            wprintf(L"  /f           Forces running applications to close without warning.\n");
            wprintf(L"  /t <seconds> Sets the time-out period before shutdown to <seconds> (default: 30).\n");
        } else if (_wcsicmp(topic, L"sha256") == 0 || _wcsicmp(topic, L"checksum") == 0) {
            wprintf(L"SHA256 <file> computes and prints the SHA-256 hex digest of a file.\n");
        } else if (_wcsicmp(topic, L"sleep") == 0) {
            wprintf(L"SLEEP <seconds> waits for a whole number of seconds (0 through 4294967).\n");
        } else if (_wcsicmp(topic, L"sort") == 0) {
            wprintf(L"SORT [-r] [-u] [-i] [-n] [file] sorts lines from a file or stdin (-n: numeric, -r: reverse, -u: unique, -i: ignore case).\n");
        } else if (_wcsicmp(topic, L"stat") == 0) {
            wprintf(L"STAT <path> displays file type, exact byte size, attributes, and timestamps.\n");
        } else if (_wcsicmp(topic, L"subst") == 0) {
            wprintf(L"SUBST [drive1: [drive2:]path]\n");
            wprintf(L"SUBST drive1: /D\n");
            wprintf(L"Associates a path with a drive letter, lists active substitutions, or removes a drive.\n");
        } else if (_wcsicmp(topic, L"sudo") == 0 || _wcsicmp(topic, L"elevate") == 0) {
            wprintf(L"SUDO [command ...] (alias: ELEVATE)\n"
                    L"Executes a command with elevated Administrator privileges via a UAC prompt.\n"
                    L"If no command is provided, an elevated shell console is opened.\n");
        } else if (_wcsicmp(topic, L"strings") == 0) {
            wprintf(L"STRINGS [-n min_len] <file> extracts printable ASCII sequences from a file.\n");
        } else if (_wcsicmp(topic, L"strip") == 0 || _wcsicmp(topic, L"trim") == 0) {
            wprintf(L"STRIP [/t] [/b] [/c] <file> [...] (alias: TRIM)\n"
                    L"Sanitizes files in-place by removing trailing whitespace, blank lines, and normalizing CRLF.\n");
        } else if (_wcsicmp(topic, L"sysinfo") == 0 || _wcsicmp(topic, L"free") == 0 ||
                   _wcsicmp(topic, L"uptime") == 0) {
            wprintf(L"SYSINFO displays logical CPU count, physical RAM usage, and system uptime.\n");
        } else if (_wcsicmp(topic, L"tar") == 0) {
            wprintf(L"TAR -cf <archive.tar> <files...> | -tf <archive.tar> | -xf <archive.tar> [-C dir]\n");
        } else if (_wcsicmp(topic, L"tee") == 0) {
            wprintf(L"TEE [-a] <file> reads from stdin and writes to both stdout and <file>.\n");
        } else if (_wcsicmp(topic, L"test") == 0 || _wcsicmp(topic, L"[") == 0) {
            wprintf(L"TEST expr or [ expr ] returns status 0 for true, 1 for false, 2 for invalid.\n");
            wprintf(L"Supports -e/-f/-d/-r/-w, -n/-z, =/!=, integer -eq/-ne/-gt/-ge/-lt/-le, and !.\n");
        } else if (_wcsicmp(topic, L"testport") == 0 || _wcsicmp(topic, L"nc") == 0) {
            wprintf(L"TESTPORT <host> <port> tests TCP connectivity and prints round-trip connect time.\n");
        } else if (_wcsicmp(topic, L"timeit") == 0) {
            wprintf(L"TIMEIT <command ...> runs a command and prints elapsed execution time in ms.\n");
        } else if (_wcsicmp(topic, L"timer") == 0) {
            wprintf(L"TIMER [id] [ON | OFF | RESET | ELAPSED]\n");
            wprintf(L"Controls up to 10 persistent hardware-timed stopwatches (id 0-9, default: 1).\n");
            wprintf(L"  ON / START   Starts or resumes the specified stopwatch.\n");
            wprintf(L"  OFF / STOP   Stops the stopwatch and displays elapsed duration.\n");
            wprintf(L"  RESET        Clears the stopwatch.\n");
        } else if (_wcsicmp(topic, L"title") == 0) {
            wprintf(L"TITLE <string> sets the console window title.\n");
        } else if (_wcsicmp(topic, L"touch") == 0) {
            wprintf(L"TOUCH <file> [file ...] creates missing files and updates access/write times.\n");
            wprintf(L"Quote paths containing spaces.\n");
        } else if (_wcsicmp(topic, L"tr") == 0) {
            wprintf(L"TR [-Ccdsu] <set1> [set2] translates, deletes (-d), squeezes (-s), or complements (-c/-C) characters from stdin.\n");
        } else if (_wcsicmp(topic, L"ts") == 0) {
            wprintf(L"TS [format] [file]\n"
                    L"Prepends timestamps to each streaming line from stdin or a file.\n"
                    L"Default format: [%%Y-%%m-%%d %%H:%%M:%%S]. Example: ping localhost | ts\n");
        } else if (_wcsicmp(topic, L"tree") == 0) {
            wprintf(L"TREE [drive:][path] [/F] [/A]\n");
            wprintf(L"Displays the folder structure of a drive or path graphically.\n");
            wprintf(L"  /F   Display the names of the files in each folder.\n");
            wprintf(L"  /A   Use ASCII instead of extended characters.\n");
        } else if (_wcsicmp(topic, L"trap") == 0) {
            wprintf(L"CommandCore TRAP - Signal and Event Trapping\n"
                    L"-------------------------------------------------------------------------------\n"
                    L"Intercepts signals and script termination events to execute cleanup handlers.\n\n"
                    L"Syntax:\n"
                    L"  TRAP <command> <signal ...>   Installs a trap handler\n"
                    L"  TRAP - <signal ...>           Clears traps for specified signals\n"
                    L"  TRAP                          Lists currently active traps\n\n"
                    L"Signals:\n"
                    L"  EXIT    Triggered when the script terminates (normal or exit /b)\n"
                    L"  INT     Triggered on user interrupt (Ctrl+C)\n"
                    L"  ERR     Triggered when any command returns a non-zero exit code\n");
        } else if (_wcsicmp(topic, L"truename") == 0) {
            wprintf(L"TRUENAME [path]\n");
            wprintf(L"Resolves SUBST virtual drives, junctions, symbolic links, and relative paths to canonical path.\n");
        } else if (_wcsicmp(topic, L"truncate") == 0) {
            wprintf(L"TRUNCATE [-c] (-s size | -r rfile) file ... sets each file to an exact byte length.\n");
            wprintf(L"Size accepts K/M/G/T suffixes and +/- for relative resizing. -c skips missing files.\n");
        } else if (_wcsicmp(topic, L"true") == 0 || _wcsicmp(topic, L"false") == 0) {
            wprintf(L"TRUE returns exit code 0; FALSE returns exit code 1.\n");
        } else if (_wcsicmp(topic, L"type") == 0) {
            wprintf(L"TYPE [file] writes the contents of a file or stdin to standard output.\n");
        } else if (_wcsicmp(topic, L"cat") == 0) {
            wprintf(L"CAT [-benstuv] [file ...] writes files or stdin to standard output (BSD cat).\n");
        } else if (_wcsicmp(topic, L"uniq") == 0) {
            wprintf(L"UNIQ [-c] [-i] [-d] [-u] [file] filters adjacent duplicate lines from a file or stdin (-d: only duplicates, -u: only unique lines).\n");
        } else if (_wcsicmp(topic, L"unset") == 0) {
            wprintf(L"UNSET <variable> removes an environment variable.\n");
        } else if (_wcsicmp(topic, L"unzip") == 0) {
            wprintf(L"UNZIP [-l] <archive.zip> [-d dir] lists or extracts files from a .zip archive.\n");
        } else if (_wcsicmp(topic, L"uuidgen") == 0) {
            wprintf(L"UUIDGEN generates a random RFC 4122 v4 UUID.\n");
        } else if (_wcsicmp(topic, L"ver") == 0) {
            wprintf(L"VER displays the CommandCore version banner.\n");
        } else if (_wcsicmp(topic, L"watch") == 0) {
            wprintf(L"WATCH [-n seconds] <command ...> repeatedly executes a command until Ctrl+C.\n");
        } else if (_wcsicmp(topic, L"wc") == 0) {
            wprintf(L"WC [-l] [-w] [-c] [file] counts lines, words, and characters in a file or stdin.\n");
        } else if (_wcsicmp(topic, L"whoami") == 0) {
            wprintf(L"WHOAMI prints the active domain and username.\n");
        } else if (_wcsicmp(topic, L"xargs") == 0) {
            wprintf(L"XARGS [command ...] reads items from stdin and appends them to <command>.\n");
        } else if (_wcsicmp(topic, L"xdel") == 0) {
            wprintf(L"XDEL [/S] [/P] [/R] [/D] [/O[[:]passes]] [/N | /Y] [/CONFIRM] [/DRYRUN]\n"
                    L"     [/EXCLUDE:pattern] [/OLDER:N[d|h]] [/NEWER:N[d|h]]\n"
                    L"     [/BEFORE:YYYY-MM-DD] [/AFTER:YYYY-MM-DD] [@filelist] [filespec ...]\n"
                    L"Extended file and directory deletion utility.\n"
                    L"  /S         Recursive deletion; process matching files in subdirectories.\n"
                    L"  /P         Prompt for confirmation ([Y]es/[N]o/[A]ll/[C]ancel) per file.\n"
                    L"  /CONFIRM   Prompt for global confirmation/cancellation before execution (/C).\n"
                    L"  /DRYRUN    Preview files and directories that would be deleted (/WHATIF, /T).\n"
                    L"  /R         Force deletion of read-only files.\n"
                    L"  /D         Remove empty subdirectories after file deletion.\n"
                    L"  /O[:passes] Overwrite file contents before deleting (secure wipe/shred).\n"
                    L"             /O or /O:1 (1-pass zeros), /O:3 or /O:dod (3-pass DoD 5220.22-M).\n"
                    L"  /N, /Y     Delete without confirmation warnings (suppress prompt).\n"
                    L"  /EXCLUDE:p Exclude files matching wildcard pattern (or -x pattern).\n"
                    L"  /OLDER:N   Delete files older than N days (default) or hours (e.g. 5d, 12h).\n"
                    L"  /NEWER:N   Delete files newer than N days or hours.\n"
                    L"  /BEFORE:dt Delete files modified before YYYY-MM-DD.\n"
                    L"  /AFTER:dt  Delete files modified after YYYY-MM-DD.\n"
                    L"  @filelist  Process targets listed in a text file (one path per line).\n");
        } else if (_wcsicmp(topic, L"xdir") == 0) {
            wprintf(L"XDIR [path ...] [/S] [/T] [/B] [/A[[:]attrib]] [/O[[:]sortorder]] [/IX] [/IW]\n"
                    L"     [/H] [/P] [/EXCLUDE:pattern] [/OLDER:N[d|h]] [/NEWER:N[d|h]]\n"
                    L"     [/BEFORE:YYYY-MM-DD] [/AFTER:YYYY-MM-DD] [--json] [--csv]\n"
                    L"Extended directory browser showing file attributes, exact byte size, and disk allocation.\n"
                    L"  /S         Recursive directory scan.\n"
                    L"  /T         Display cluster slack overhead and top space waste telemetry.\n"
                    L"  /B         Bare format.\n"
                    L"  /A         Display hidden/system files or filter by attribute (D,R,H,S).\n"
                    L"  /O         List files in sorted order (N, E, S, D, W, G, and - prefix).\n"
                    L"  /IX        Extension sort shorthand (equivalent to /O:E).\n"
                    L"  /IW        Cluster slack sort shorthand (equivalent to /O:W).\n"
                    L"  /H         Human-readable size format (B, KB, MB, GB, TB).\n"
                    L"  /P         Pauses after each screenful of information.\n"
                    L"  /EXCLUDE:p Exclude files matching wildcard pattern (or -x pattern).\n"
                    L"  /OLDER:N   Include files older than N days (default) or hours (e.g. 5d, 12h).\n"
                    L"  /NEWER:N   Include files newer than N days or hours.\n"
                    L"  /BEFORE:dt Include files modified before YYYY-MM-DD.\n"
                    L"  /AFTER:dt  Include files modified after YYYY-MM-DD.\n"
                    L"  --json     Export directory entries in structured JSON format.\n"
                    L"  --csv      Export directory entries in comma-separated values (CSV) format.\n");
        } else if (_wcsicmp(topic, L"xxd") == 0 || _wcsicmp(topic, L"hexdump") == 0) {
            wprintf(L"XXD [-l bytes] [file] prints a 16-byte-per-line hex and ASCII dump.\n");
        } else if (_wcsicmp(topic, L"zip") == 0) {
            wprintf(L"ZIP [-r] <archive.zip> <file_or_dir ...> packs files into a .zip archive.\n");
        } else if (_wcsicmp(topic, L"on") == 0) {
            wprintf(L"CommandCore ON - Automated Script Event & Error Trapping\n"
                    L"-------------------------------------------------------------------------------\n"
                    L"Configures automated script jumps when commands encounter runtime errors.\n\n"
                    L"Syntax:\n"
                    L"  ON ERROR GOTO <label>   Jumps to :<label> whenever a command returns non-zero\n"
                    L"  ON ERROR OFF            Disables automatic error jump handling\n");
        } else if (_wcsicmp(topic, L"osver") == 0) {
            wprintf(L"OSVER reports the Windows product, Windows NT kernel version/build,\n");
            wprintf(L"service pack, product type/SKU, and native processor architecture.\n");
        } else if (_wcsicmp(topic, L"move") == 0 || _wcsicmp(topic, L"mv") == 0) {
            wprintf(L"MOVE <source> <destination> moves a file or directory.\n");
            wprintf(L"Quote paths containing spaces. Destination may be an existing directory.\n");
            wprintf(L"mv also accepts -t DIR (move all sources into DIR), -T (destination is never a directory),\n");
            wprintf(L"-v (report each move) and -u (move only when the source is newer than the destination).\n");
            wprintf(L"MSGBOX [\"title\"] \"message\" [options]\n");
            wprintf(L"Displays a native Windows graphical dialog box and sets ERRORLEVEL to clicked button.\n");
            wprintf(L"Buttons: /ok (1), /okcancel (2), /yesno (Yes=6, No=7), /yesnocancel, /retrycancel\n");
            wprintf(L"Icons:   /icon:info, /icon:warn, /icon:error, /icon:question\n");
        } else if (_wcsicmp(topic, L"ren") == 0 || _wcsicmp(topic, L"rename") == 0) {
            wprintf(L"REN <source> <destination> renames a file or directory.\n");
            wprintf(L"Wildcards are allowed (e.g. ren *.txt *.bak). Options: /C confirm, /H accepted (DR-DOS).\n");
            wprintf(L"Quote paths containing spaces. An existing destination is never overwritten.\n");
        } else if (_wcsicmp(topic, L"pushd") == 0) {
            wprintf(L"PUSHD <directory> saves the current directory, then changes to the target.\n");
            wprintf(L"Quote paths containing spaces. The directory stack holds up to 16 entries.\n");
        } else if (_wcsicmp(topic, L"popd") == 0) {
            wprintf(L"POPD changes to and removes the most recently saved directory.\n");
        } else if (_wcsicmp(topic, L"start") == 0) {
            wprintf(L"START [\"title\"] [/D dir] [/MIN] [/MAX] [/WAIT] <program|document> [args]\n");
            wprintf(L"Starts a separate window or runs a program, batch script, or associated document.\n");
        } else if (_wcsicmp(topic, L"path") == 0) {
            wprintf(L"PATH displays or sets the search path for executable files.\n");
            wprintf(L"Type PATH ; to clear all search-path settings and direct CommandCore to search\n");
            wprintf(L"only the current directory.\n");
        } else if (_wcsicmp(topic, L"prompt") == 0) {
            wprintf(L"PROMPT [text] changes the CommandCore command prompt.\n");
            wprintf(L"Special codes: $P (path), $G (>), $L (<), $B (|), $Q (=), $T (time), $D (date),\n");
            wprintf(L"$V (version), $_ (newline), $E (escape code), $+ (depth of pushd stack).\n");
        } else if (_wcsicmp(topic, L"setlocal") == 0) {
            wprintf(L"SETLOCAL begins localization of environment and directory changes in a batch script.\n");
            wprintf(L"Environment changes made after SETLOCAL are local to the script.\n");
        } else if (_wcsicmp(topic, L"endlocal") == 0) {
            wprintf(L"ENDLOCAL ends localization of environment changes in a batch script, restoring\n");
            wprintf(L"environment variables and the current directory to their pre-SETLOCAL values.\n");
        } else if (_wcsicmp(topic, L"vinfo") == 0) {
            wprintf(L"VINFO [drive:]\n"
                    L"Displays deep volume geometry, cluster usage, and filesystem capabilities.\n");
        } else if (_wcsicmp(topic, L"vol") == 0) {
            wprintf(L"VOL [drive:] displays the disk volume label and serial number, if they exist.\n");
        } else if (_wcsicmp(topic, L"label") == 0) {
            wprintf(L"LABEL [drive:][label] creates, changes, or deletes the volume label of a disk.\n");
        } else if (_wcsicmp(topic, L"verify") == 0) {
            wprintf(L"VERIFY [ON | OFF] tells CommandCore whether to verify that your files are\n");
            wprintf(L"written correctly to a disk.\n");
        } else if (_wcsicmp(topic, L"break") == 0) {
            wprintf(L"BREAK [ON | OFF] sets or clears extended CTRL+C checking on DOS systems.\n"
                    L"Inside loops (for, while, until), terminates loop execution immediately.\n");
        } else if (_wcsicmp(topic, L"keys") == 0) {
            wprintf(L"KEYS [ON | OFF] enables or disables keyboard command line editing.\n");
        } else if (_wcsicmp(topic, L"chcp") == 0) {
            wprintf(L"CHCP [nnn] displays or sets the active console code page number (e.g. 65001 for UTF-8).\n");
        } else if (_wcsicmp(topic, L"choice") == 0) {
            wprintf(L"CHOICE [/C choices] [/N] [/CS] [/T timeout /D choice] [/M text]\n");
            wprintf(L"Prompts the user to select one key from a list of choices and returns its index.\n");
        } else if (_wcsicmp(topic, L"timeout") == 0) {
            wprintf(L"TIMEOUT [/T] timeout [/NOBREAK]\n");
            wprintf(L"Pauses the command processor for the specified number of seconds or until a key is pressed.\n");
        } else if (_wcsicmp(topic, L"assoc") == 0) {
            wprintf(L"ASSOC [.ext[=[fileType]]]\n");
            wprintf(L"Displays or modifies file extension associations.\n");
        } else if (_wcsicmp(topic, L"ftype") == 0) {
            wprintf(L"FTYPE [fileType[=[openCommandString]]]\n");
            wprintf(L"Displays or modifies file types used in file extension associations.\n");
        } else if (_wcsicmp(topic, L"robocopy") == 0) {
            wprintf(L"ROBOCOPY <source> <destination> [file [file ...]] [options]\n");
            wprintf(L"Options:\n");
            wprintf(L"  /S       Copy subdirectories, excluding empty ones.\n");
            wprintf(L"  /E       Copy subdirectories, including empty ones.\n");
            wprintf(L"  /MIR     Mirror directory tree (equivalent to /E plus /PURGE).\n");
            wprintf(L"  /PURGE   Delete dest files/dirs that no longer exist in source.\n");
            wprintf(L"  /MOVE    Move files and dirs (delete from source after copying).\n");
            wprintf(L"  /L       List only - don't copy, timestamp or delete any files.\n");
            wprintf(L"  /V       Produce verbose output showing skipped files.\n");
        } else {
            wprintf(L"No built-in help is available for '%s'.\n", topic);
        }
    }
}

int SpawnExternalProcess(wchar_t *cmdLine) {
    return SpawnExternalProcessEx(cmdLine, false);
}

static bool PrivilegedResolveExecutable(const wchar_t *name, wchar_t *outPath,
                                        size_t outSize) {
    if (!name || !*name || !outPath || outSize == 0) return false;

    const wchar_t *systemRoot = _wgetenv(L"SystemRoot");
    if (!systemRoot || !*systemRoot) systemRoot = L"C:\\Windows";

    if (wcspbrk(name, L"\\/:") != NULL) {
        wchar_t absolute[MAX_PATH_LEN] = {0};
        if (!GetFullPathNameW(name, _countof(absolute), absolute, NULL)) {
            return false;
        }
        DWORD attributes = GetFileAttributesW(absolute);
        if (attributes != INVALID_FILE_ATTRIBUTES &&
            !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            return wcscpy_s(outPath, outSize, absolute) == 0;
        }
        return false;
    }

    wchar_t safePath[MAX_PATH_LEN] = {0};
    if (swprintf_s(safePath, _countof(safePath),
                   L"%s\\System32;%s\\SysWOW64;%s\\System32\\WindowsPowerShell\\v1.0;%s",
                   systemRoot, systemRoot, systemRoot, systemRoot) < 0) {
        return false;
    }
    const wchar_t *extensions[] = { L".exe", L".cmd", L".bat", NULL };
    for (size_t i = 0; i < _countof(extensions); i++) {
        DWORD result = SearchPathW(safePath, name, extensions[i],
                                   (DWORD)outSize, outPath, NULL);
        if (result > 0 && result < outSize) return true;
    }
    return false;
}

static void CloseOpenedSpawnHandles(STARTUPINFOW *startup, bool openedIn,
                                    bool openedOut, bool openedErr) {
    if (openedIn && startup->hStdInput != INVALID_HANDLE_VALUE)
        CloseHandle(startup->hStdInput);
    if (openedOut && startup->hStdOutput != INVALID_HANDLE_VALUE)
        CloseHandle(startup->hStdOutput);
    if (openedErr && startup->hStdError != INVALID_HANDLE_VALUE)
        CloseHandle(startup->hStdError);
}

int SpawnExternalProcessEx(wchar_t *cmdLine, bool inBackground) {
    STARTUPINFOW si = { 0 };
    si.cb = sizeof(si);
    si.dwFlags |= STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi = { 0 };
    DWORD exitCode = 1;

    g_Interrupted = FALSE;

    /* Sanitize std handles: ensure non-null and inheritable */
    bool openedIn = false, openedOut = false, openedErr = false;
    if (si.hStdInput == NULL || si.hStdInput == INVALID_HANDLE_VALUE) {
        si.hStdInput = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        openedIn = true;
    }
    if (si.hStdOutput == NULL || si.hStdOutput == INVALID_HANDLE_VALUE) {
        si.hStdOutput = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        openedOut = true;
    }
    if (si.hStdError == NULL || si.hStdError == INVALID_HANDLE_VALUE) {
        si.hStdError = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        openedErr = true;
    }
    /* Ensure HANDLE_FLAG_INHERIT is set on all three */
    SetHandleInformation(si.hStdInput, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    SetHandleInformation(si.hStdOutput, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    SetHandleInformation(si.hStdError, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);

    wchar_t safeCmd[MAX_CMD_LEN] = {0};
    wchar_t *pCmd = cmdLine;

    wchar_t *p = cmdLine;
    while (*p == L' ' || *p == L'\t') p++;
    if (g_PrivilegedMode) {
        wchar_t firstTok[MAX_PATH_LEN] = {0};
        const wchar_t *arguments = NULL;
        if (*p == L'\"') {
            const wchar_t *end = wcschr(p + 1, L'\"');
            if (!end || (size_t)(end - (p + 1)) >= _countof(firstTok)) {
                fwprintf(stderr, L"cmdc: invalid privileged command line\n");
                CloseOpenedSpawnHandles(&si, openedIn, openedOut, openedErr);
                return 1;
            }
            size_t nameLength = (size_t)(end - (p + 1));
            wmemcpy(firstTok, p + 1, nameLength);
            firstTok[nameLength] = L'\0';
            arguments = end + 1;
        } else {
            size_t nameLength = 0;
            while (p[nameLength] && !iswspace(p[nameLength]) &&
                   nameLength + 1 < _countof(firstTok)) {
                firstTok[nameLength] = p[nameLength];
                nameLength++;
            }
            firstTok[nameLength] = L'\0';
            arguments = p + nameLength;
        }

        wchar_t resolvedPath[MAX_PATH_LEN] = {0};
        if (!PrivilegedResolveExecutable(firstTok, resolvedPath,
                                         _countof(resolvedPath))) {
            fwprintf(stderr,
                     L"cmdc: privileged execution refused untrusted command '%s'\n",
                     firstTok);
            CloseOpenedSpawnHandles(&si, openedIn, openedOut, openedErr);
            return 1;
        }
        const wchar_t *extension = wcsrchr(resolvedPath, L'.');
        bool isBatch = extension &&
            (_wcsicmp(extension, L".cmd") == 0 ||
             _wcsicmp(extension, L".bat") == 0);
        int formatted = isBatch
            ? swprintf_s(safeCmd, _countof(safeCmd),
                         L"\"%s\\System32\\cmd.exe\" /d /s /c \"\"%s\" %s\"",
                         _wgetenv(L"SystemRoot") ? _wgetenv(L"SystemRoot") :
                                                   L"C:\\Windows",
                         resolvedPath, arguments)
            : swprintf_s(safeCmd, _countof(safeCmd), L"\"%s\" %s",
                         resolvedPath, arguments);
        if (formatted < 0) {
            fwprintf(stderr, L"cmdc: privileged command line too long\n");
            CloseOpenedSpawnHandles(&si, openedIn, openedOut, openedErr);
            return 1;
        }
        pCmd = safeCmd;
    } else if (*p != L'\"') {
        wchar_t firstTok[MAX_PATH_LEN] = {0};
        size_t ti = 0;
        while (p[ti] && !iswspace(p[ti]) && ti < MAX_PATH_LEN - 1) {
            firstTok[ti] = p[ti];
            ti++;
        }
        firstTok[ti] = L'\0';

        wchar_t resolvedPath[MAX_PATH_LEN] = {0};
        /* Try .exe first, then .cmd, then .bat (for npm, pip, etc.) */
        DWORD spRet = SearchPathW(NULL, firstTok, L".exe", _countof(resolvedPath), resolvedPath, NULL);
        if (spRet == 0 || spRet >= _countof(resolvedPath)) {
            spRet = SearchPathW(NULL, firstTok, L".cmd", _countof(resolvedPath), resolvedPath, NULL);
        }
        if (spRet == 0 || spRet >= _countof(resolvedPath)) {
            spRet = SearchPathW(NULL, firstTok, L".bat", _countof(resolvedPath), resolvedPath, NULL);
        }
        if (spRet > 0 && spRet < _countof(resolvedPath)) {
            const wchar_t *ext = wcsrchr(resolvedPath, L'.');
            bool isBatch = ext && (_wcsicmp(ext, L".cmd") == 0 || _wcsicmp(ext, L".bat") == 0);
            int formatted = isBatch
                ? swprintf_s(safeCmd, _countof(safeCmd), L"\"%s\\system32\\cmd.exe\" /d /s /c \"\"%s\" %s\"",
                             _wgetenv(L"SystemRoot") ? _wgetenv(L"SystemRoot") : L"C:\\Windows",
                             resolvedPath, p + ti)
                : swprintf_s(safeCmd, _countof(safeCmd), L"\"%s\" %s", resolvedPath, p + ti);
            if (formatted < 0) {
                if (openedIn && si.hStdInput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdInput);
                if (openedOut && si.hStdOutput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdOutput);
                if (openedErr && si.hStdError != INVALID_HANDLE_VALUE) CloseHandle(si.hStdError);
                fwprintf(stderr, L"cmdc: command line too long\n");
                return 1;
            }
            pCmd = safeCmd;
        } else {
            for (size_t i = ti; p[i] != L'\0'; i++) {
                if (iswspace(p[i])) {
                    wchar_t candidate[MAX_PATH_LEN] = {0};
                    if (i < _countof(candidate)) {
                        wcsncpy_s(candidate, _countof(candidate), p, i);
                        DWORD attr = GetFileAttributesW(candidate);
                        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
                            if (swprintf_s(safeCmd, _countof(safeCmd), L"\"%s\" %s", candidate, p + i) >= 0) {
                                pCmd = safeCmd;
                            }
                            break;
                        }
                        wchar_t candExe[MAX_PATH_LEN] = {0};
                        if (swprintf_s(candExe, _countof(candExe), L"%s.exe", candidate) >= 0) {
                            attr = GetFileAttributesW(candExe);
                            if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
                                if (swprintf_s(safeCmd, _countof(safeCmd), L"\"%s\" %s", candExe, p + i) >= 0) {
                                    pCmd = safeCmd;
                                }
                                break;
                            }
                        }
                        /* Try .cmd and .bat for npm, pip, etc. */
                        wchar_t candCmd[MAX_PATH_LEN] = {0};
                        if (swprintf_s(candCmd, _countof(candCmd), L"%s.cmd", candidate) >= 0) {
                            attr = GetFileAttributesW(candCmd);
                            if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
                                if (swprintf_s(safeCmd, _countof(safeCmd), L"\"%s\" %s", candCmd, p + i) >= 0) {
                                    pCmd = safeCmd;
                                }
                                break;
                            }
                        }
                        wchar_t candBat[MAX_PATH_LEN] = {0};
                        if (swprintf_s(candBat, _countof(candBat), L"%s.bat", candidate) >= 0) {
                            attr = GetFileAttributesW(candBat);
                            if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
                                const wchar_t *systemRoot = _wgetenv(L"SystemRoot");
                                if (swprintf_s(safeCmd, _countof(safeCmd),
                                               L"\"%s\\system32\\cmd.exe\" /d /s /c \"\"%s\" %s\"",
                                               systemRoot ? systemRoot : L"C:\\Windows",
                                               candBat, p + i) >= 0) {
                                    pCmd = safeCmd;
                                }
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    /* Execute without invoking external CMD - use explicit handle inheritance list */
    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &attrSize);
    PPROC_THREAD_ATTRIBUTE_LIST attrList = (PPROC_THREAD_ATTRIBUTE_LIST)malloc(attrSize);
    if (!attrList) {
        if (openedIn && si.hStdInput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdInput);
        if (openedOut && si.hStdOutput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdOutput);
        if (openedErr && si.hStdError != INVALID_HANDLE_VALUE) CloseHandle(si.hStdError);
        wprintf(L"Memory allocation failed for process attributes.\n");
        return 1;
    }
    if (!InitializeProcThreadAttributeList(attrList, 1, 0, &attrSize)) {
        free(attrList);
        if (openedIn && si.hStdInput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdInput);
        if (openedOut && si.hStdOutput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdOutput);
        if (openedErr && si.hStdError != INVALID_HANDLE_VALUE) CloseHandle(si.hStdError);
        return 1;
    }

    HANDLE inheritHandles[3] = { si.hStdInput, si.hStdOutput, si.hStdError };
    /* Deduplicate: if any two handles are the same, only include unique ones */
    size_t inheritCount = 3;
    if (inheritHandles[0] == inheritHandles[1]) {
        inheritHandles[1] = inheritHandles[2];
        inheritCount = 2;
    }
    if (inheritCount == 3 && inheritHandles[0] == inheritHandles[2]) {
        inheritCount = 2;
    }
    if (inheritCount == 3 && inheritHandles[1] == inheritHandles[2]) {
        inheritCount = 2;
    }
    if (inheritCount == 2 && inheritHandles[0] == inheritHandles[1]) {
        inheritCount = 1;
    }
    if (!UpdateProcThreadAttribute(
        attrList, 0,
        PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        inheritHandles, (DWORD)(inheritCount * sizeof(HANDLE)),
        NULL, NULL
    )) {
        DeleteProcThreadAttributeList(attrList);
        free(attrList);
        if (openedIn && si.hStdInput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdInput);
        if (openedOut && si.hStdOutput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdOutput);
        if (openedErr && si.hStdError != INVALID_HANDLE_VALUE) CloseHandle(si.hStdError);
        return 1;
    }

    STARTUPINFOEXW siEx = { 0 };
    siEx.StartupInfo = si;
    siEx.StartupInfo.cb = sizeof(STARTUPINFOEXW);
    siEx.lpAttributeList = attrList;

    LPWCH environment = ShellCreateProcessEnvironment();
    if (!environment) {
        DeleteProcThreadAttributeList(attrList);
        free(attrList);
        if (openedIn && si.hStdInput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdInput);
        if (openedOut && si.hStdOutput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdOutput);
        if (openedErr && si.hStdError != INVALID_HANDLE_VALUE) CloseHandle(si.hStdError);
        wprintf(L"Memory allocation failed for process environment.\n");
        return 1;
    }
    if (!g_PrivilegedMode &&
        CmdcTerminalCreateProcess(pCmd, si.hStdInput, si.hStdOutput, si.hStdError,
                                  !inBackground, environment, &pi)) {
        ShellDestroyProcessEnvironment(environment);
        DeleteProcThreadAttributeList(attrList);
        free(attrList);
        goto process_started;
    }
    wchar_t privilegedDirectory[MAX_PATH_LEN] = {0};
    const wchar_t *processDirectory = NULL;
    if (g_PrivilegedMode) {
        const wchar_t *root = _wgetenv(L"SystemRoot");
        swprintf_s(privilegedDirectory, _countof(privilegedDirectory),
                   L"%s\\System32", root && *root ? root : L"C:\\Windows");
        processDirectory = privilegedDirectory;
    }
    if (!CreateProcessW(NULL, pCmd, NULL, NULL, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                        environment, processDirectory, &siEx.StartupInfo, &pi)) {
        DWORD err = GetLastError();
        ShellDestroyProcessEnvironment(environment);
        DeleteProcThreadAttributeList(attrList);
        free(attrList);
        if (openedIn && si.hStdInput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdInput);
        if (openedOut && si.hStdOutput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdOutput);
        if (openedErr && si.hStdError != INVALID_HANDLE_VALUE) CloseHandle(si.hStdError);
        if (err == ERROR_FILE_NOT_FOUND) {
            wprintf(L"'%s' is not recognized as an internal or external command,\noperable program or batch file.\n", cmdLine);
        } else {
            wprintf(L"Execution failed with Windows System Error Code: %lu\n", err);
        }
        return (int)err;
    }
    ShellDestroyProcessEnvironment(environment);

    DeleteProcThreadAttributeList(attrList);
    free(attrList);

process_started:
    /* Close handles we opened for sanitization */
    if (openedIn && si.hStdInput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdInput);
    if (openedOut && si.hStdOutput != INVALID_HANDLE_VALUE) CloseHandle(si.hStdOutput);
    if (openedErr && si.hStdError != INVALID_HANDLE_VALUE) CloseHandle(si.hStdError);

    /* Wait for child process to finish */
    if (inBackground) {
        int jobId = JobsAdd(pi.dwProcessId, pi.hProcess, pi.hThread, cmdLine, JOB_RUNNING);
        if (jobId > 0) {
            wprintf(L"[%d] %lu\n", jobId, pi.dwProcessId);
            return 0;
        } else {
            wprintf(L"Failed to register background process %lu.\n", pi.dwProcessId);
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 5000);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            return 1;
        }
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &exitCode);

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)exitCode;
}

int ExecutePipelineSegment(wchar_t *pipelineCmd, bool inBackground);
int ExecuteSingleWithRedirection(wchar_t *rawSegment, bool inBackground);
int DispatchCommandInternalEx(wchar_t *cmdLine, bool inBackground);

typedef struct BgJobParam {
    wchar_t cmdLine[MAX_CMD_LEN];
    int jobId;
} BgJobParam;

static DWORD WINAPI BgJobThreadProc(LPVOID lpParam) {
    BgJobParam *param = (BgJobParam *)lpParam;
    if (!param) return 1;
    wchar_t localCmd[MAX_CMD_LEN];
    wcscpy_s(localCmd, _countof(localCmd), param->cmdLine);
    int jId = param->jobId;
    free(param);
    int rc = ExecutePipelineSegment(localCmd, false);
    JobsSetStatus(jId, JOB_DONE, rc);
    return (DWORD)rc;
}

int DispatchCommandInternal(wchar_t *cmdLine) {
    return DispatchCommandInternalEx(cmdLine, false);
}

/* Dispatch recursion (chained definitions, env-prefix assignments, nested ExecuteCommand) goes through
   DispatchCommandInternalEx; capping it here keeps the stack well inside safe limits even under ASan instrumentation. */
#define MAX_DISPATCH_DEPTH 16
static __declspec(thread) int s_DispatchDepth = 0;
static int DispatchCommandInternalExBody(wchar_t *cmdLine, bool inBackground);
static __declspec(thread) CmdcCommandInvocation s_CurrentCommand;
static __declspec(thread) CmdcCommandInvocation *s_CurrentCommandPtr = NULL;

const CmdcCommandInvocation *CmdcCurrentCommandInvocation(void) {
    return s_CurrentCommandPtr;
}

const CmdcPosixArgv *CmdcCurrentCommandArgv(void) {
    return s_CurrentCommandPtr ? s_CurrentCommandPtr->argv : NULL;
}

const wchar_t *CmdcCurrentCommandRaw(void) {
    return s_CurrentCommandPtr ? s_CurrentCommandPtr->raw : NULL;
}

static int DispatchCommandInternalExTransport(
    wchar_t *cmdLine, bool inBackground, const CmdcPosixArgv *transportArgv,
    const wchar_t *rawFallback) {
    if (s_DispatchDepth >= MAX_DISPATCH_DEPTH) {
        fwprintf(stderr, L"cmdc: command nesting too deep\n");
        return 1;
    }
    s_DispatchDepth++;
    CmdcPosixArgv *ownedArgv = transportArgv
                                   ? NULL
                                   : CmdcPosixArgvFromCommandLine(cmdLine);
    CmdcCommandInvocation previous = s_CurrentCommand;
    CmdcCommandInvocation *previousPtr = s_CurrentCommandPtr;
    s_CurrentCommand.argv = transportArgv ? transportArgv : ownedArgv;
    s_CurrentCommand.raw = rawFallback ? rawFallback : cmdLine;
    s_CurrentCommandPtr = s_CurrentCommand.argv ? &s_CurrentCommand : previousPtr;
    int rc = DispatchCommandInternalExBody(cmdLine, inBackground);
    CmdcPosixArgvDestroy(ownedArgv);
    s_CurrentCommand = previous;
    s_CurrentCommandPtr = previousPtr;
    s_DispatchDepth--;
    return rc;
}

int DispatchCommandInternalEx(wchar_t *cmdLine, bool inBackground) {
    return DispatchCommandInternalExTransport(cmdLine, inBackground, NULL, NULL);
}

int DispatchCommandArgv(const CmdcPosixArgv *argv, const wchar_t *rawCommand,
                        bool inBackground) {
    if (!argv) return 1;
    wchar_t raw[MAX_CMD_LEN] = {0};
    if (rawCommand) {
        if (wcslen(rawCommand) >= _countof(raw)) return 1;
        wcscpy_s(raw, _countof(raw), rawCommand);
    } else if (!CmdcPosixArgvToCommandLine(argv, raw, _countof(raw))) {
        return 1;
    }
    wchar_t dispatchLine[MAX_CMD_LEN] = {0};
    if (!CmdcPosixArgvToCommandLine(argv, dispatchLine,
                                    _countof(dispatchLine))) {
        return 1;
    }
    return DispatchCommandInternalExTransport(dispatchLine, inBackground,
                                              argv, raw);
}

static int DispatchCommandInternalExBody(wchar_t *cmdLine, bool inBackground) {
    cmdLine = TrimWhitespace(cmdLine);
    if (wcslen(cmdLine) == 0) return 0;

    /* Strip UTF-8 / UTF-16 BOM if present */
    while ((unsigned int)cmdLine[0] == 0xFEFF || (unsigned int)cmdLine[0] == 0xEFBB) {
        cmdLine = TrimWhitespace(cmdLine + 1);
    }
    if ((unsigned int)cmdLine[0] == 0xEF && (unsigned int)cmdLine[1] == 0xBB && (unsigned int)cmdLine[2] == 0xBF) {
        cmdLine = TrimWhitespace(cmdLine + 3);
    }

    /* Strip batch/shell '@' silent prefix */
    while (*cmdLine == L'@') {
        cmdLine = TrimWhitespace(cmdLine + 1);
    }
    if (wcslen(cmdLine) == 0) return 0;

    /* Standalone POSIX arithmetic evaluation: (( expr )) */
    if (cmdLine[0] == L'(' && cmdLine[1] == L'(') {
        size_t cl = wcslen(cmdLine);
        if (cl >= 4 && cmdLine[cl - 2] == L')' && cmdLine[cl - 1] == L')') {
            wchar_t exprBuf[MAX_CMD_LEN] = {0};
            wcsncpy_s(exprBuf, _countof(exprBuf), cmdLine + 2, cl - 4);
            wchar_t expExpr[MAX_CMD_LEN] = {0};
            ExpandDualVariables(TrimWhitespace(exprBuf), expExpr, _countof(expExpr));
            long long val = 0;
            if (!EvaluateMathExpr(TrimWhitespace(expExpr), &val)) {
                return 1;
            }
            return (val != 0) ? 0 : 1;
        }
    }

    /* POSIX command group: { cmd1; cmd2; } */
    if (cmdLine[0] == L'{' && (iswspace(cmdLine[1]) || cmdLine[1] == L';')) {
        size_t cl = wcslen(cmdLine);
        if (cl >= 2 && cmdLine[cl - 1] == L'}') {
            wchar_t innerBuf[MAX_CMD_LEN] = {0};
            wcsncpy_s(innerBuf, _countof(innerBuf), cmdLine + 1, cl - 2);
            wchar_t *inner = TrimWhitespace(innerBuf);
            size_t il = wcslen(inner);
            if (il > 0 && inner[il - 1] == L';') inner[il - 1] = L'\0';
            return ExecuteScriptFromMemory(TrimWhitespace(inner), true);
        }
    }

    /* POSIX array assignments: arr=(...) or arr[i]=val */
    if (ParseAndExecuteArrayAssign(cmdLine)) {
        return g_LastExitCode;
    }

    /* Check for single-line shell function declaration: fn() { ... } */
    wchar_t fnDeclName[128] = {0};
    const wchar_t *afterBrace = NULL;
    if (CheckFunctionDeclaration(cmdLine, fnDeclName, _countof(fnDeclName), &afterBrace)) {
        int bDepth = 1;
        const wchar_t *pClose = NULL;
        for (const wchar_t *sc = afterBrace; *sc; sc++) {
            if (*sc == L'"') {
                sc++;
                while (*sc && *sc != L'"') sc++;
                if (!*sc) break;
            } else if (*sc == L'\'') {
                sc++;
                while (*sc && *sc != L'\'') sc++;
                if (!*sc) break;
            } else if (*sc == L'{') {
                bDepth++;
            } else if (*sc == L'}') {
                bDepth--;
                if (bDepth == 0) {
                    pClose = sc;
                    break;
                }
            }
        }
        if (pClose) {
            size_t bLen = (size_t)(pClose - afterBrace);
            wchar_t bodyBuf[MAX_CMD_LEN];
            if (bLen < _countof(bodyBuf)) {
                wcsncpy_s(bodyBuf, _countof(bodyBuf), afterBrace, bLen);
                DefineShellFunction(fnDeclName, TrimWhitespace(bodyBuf));
                const wchar_t *postBrace = pClose + 1;
                while (*postBrace == L' ' || *postBrace == L'\t' || *postBrace == L';') postBrace++;
                if (*postBrace) {
                    wchar_t runAfter[MAX_CMD_LEN] = {0};
                    wcscpy_s(runAfter, _countof(runAfter), postBrace);
                    return ExecuteCommand(runAfter);
                }
                return 0;
            }
        }
    }

    /* Tokenize first argument (Command verb) */
    wchar_t verb[MAX_CMD_LEN] = {0};
    wchar_t *args = L"";
    wchar_t *cursor = cmdLine;

    if (ReadPathToken(&cursor, verb, _countof(verb))) {
        args = TrimWhitespace(cursor);
    } else {
        wchar_t *spacePos = cmdLine;
        while (*spacePos && !iswspace(*spacePos)) spacePos++;
        size_t verbLen = (size_t)(spacePos - cmdLine);
        if (verbLen >= _countof(verb)) verbLen = _countof(verb) - 1;
        wcsncpy_s(verb, _countof(verb), cmdLine, verbLen);
        args = *spacePos ? TrimWhitespace(spacePos + 1) : L"";
    }

    /* Expand user-defined alias (single-pass to avoid recursion loops) */
    wchar_t aliasExpanded[MAX_CMD_LEN] = {0};
    for (size_t i = 0; i < _countof(g_Aliases); i++) {
        if (g_Aliases[i].used && _wcsicmp(g_Aliases[i].name, verb) == 0) {
            if (args && *args) {
                if (swprintf_s(aliasExpanded, _countof(aliasExpanded), L"%s %s", g_Aliases[i].value, args) < 0) {
                    fwprintf(stderr, L"cmdc: expanded alias too long\n");
                    return 1;
                }
            } else {
                wcscpy_s(aliasExpanded, _countof(aliasExpanded), g_Aliases[i].value);
            }
            cmdLine = aliasExpanded;
            cursor = cmdLine;
            verb[0] = L'\0';
            if (ReadPathToken(&cursor, verb, _countof(verb))) {
                args = TrimWhitespace(cursor);
            }
            break;
        }
    }

    /* Drive letter switching (e.g. C:, D:, /c, /d, /c/, /d/) */
    wchar_t dChar = L'\0';
    if (iswalpha(verb[0]) && verb[1] == L':' && verb[2] == L'\0' && (!args || !*args)) {
        dChar = (wchar_t)towupper(verb[0]);
    } else if (verb[0] == L'/' && iswalpha(verb[1]) && (verb[2] == L'\0' || (verb[2] == L'/' && verb[3] == L'\0')) && (!args || !*args)) {
        dChar = (wchar_t)towupper(verb[1]);
    }
    if (dChar != L'\0') {
        wchar_t driveEnv[8] = { L'=', dChar, L':', L'\0' };
        wchar_t savedDir[MAX_PATH_LEN] = {0};
        if (GetEnvironmentVariableW(driveEnv, savedDir, MAX_PATH_LEN) > 0 && savedDir[0]) {
            if (SetCurrentDirectoryW(savedDir)) return 0;
        }
        wchar_t driveRoot[4] = { dChar, L':', L'\\', L'\0' };
        if (SetCurrentDirectoryW(driveRoot)) return 0;
        wprintf(L"The system cannot find the drive specified.\n");
        return 1;
    }

    /* Job control and shell control built-ins should not run asynchronously in the background */
    if (_wcsicmp(verb, L"jobs") == 0 ||
        _wcsicmp(verb, L"fg") == 0 ||
        _wcsicmp(verb, L"bg") == 0 ||
        _wcsicmp(verb, L"wait") == 0 ||
        _wcsicmp(verb, L"exit") == 0) {
        inBackground = false;
    }

    /* If background execution is requested, dispatch built-ins or scripts in a worker thread */
    if (inBackground) {
        bool isBuiltin = false;
        for (size_t i = 0; i < g_AllBuiltinVerbsCount; i++) {
            if (_wcsicmp(verb, g_AllBuiltinVerbs[i]) == 0) {
                isBuiltin = true;
                break;
            }
        }
        size_t vLen = wcslen(verb);
        bool isScript = (vLen > 4 && (_wcsicmp(&verb[vLen - 4], L".bat") == 0 || _wcsicmp(&verb[vLen - 4], L".cmd") == 0)) ||
                        (vLen > 3 && _wcsicmp(&verb[vLen - 3], L".sh") == 0);

        if (isBuiltin || isScript) {
            BgJobParam *param = (BgJobParam *)malloc(sizeof(BgJobParam));
            if (param) {
                wcscpy_s(param->cmdLine, _countof(param->cmdLine), cmdLine);
                DWORD tid = 0;
                HANDLE hThread = CreateThread(NULL, 0, BgJobThreadProc, param, CREATE_SUSPENDED, &tid);
                if (hThread) {
                    int jobId = JobsAdd(GetCurrentProcessId(), NULL, hThread, cmdLine, JOB_RUNNING);
                    if (jobId > 0) {
                        param->jobId = jobId;
                        ResumeThread(hThread);
                        wprintf(L"[%d] %lu\n", jobId, (DWORD)GetCurrentProcessId());
                        return 0;
                    }
                    TerminateThread(hThread, 1);
                    CloseHandle(hThread);
                }
                free(param);
            }
        }
    }

    /* Built-in evaluations */
    /* Check for direct variable assignment: VAR=val or inline prefix VAR=val cmd ... */
    const wchar_t *eqPos = wcschr(verb, L'=');
    if (eqPos && eqPos > verb && (iswalpha(verb[0]) || verb[0] == L'_')) {
        bool isIdent = true;
        for (const wchar_t *c = verb + 1; c < eqPos; c++) {
            if (!(iswalnum(*c) || *c == L'_')) { isIdent = false; break; }
        }
        if (isIdent) {
            if (args && *args) {
                wchar_t nextVerb[MAX_CMD_LEN] = {0};
                wchar_t *peekCur = args;
                if (ReadPathToken(&peekCur, nextVerb, _countof(nextVerb))) {
                    bool nextIsCmd = (FindShellFunction(nextVerb) != NULL);
                    if (!nextIsCmd) {
                        for (size_t bi = 0; bi < g_AllBuiltinVerbsCount; bi++) {
                            if (_wcsicmp(nextVerb, g_AllBuiltinVerbs[bi]) == 0) {
                                nextIsCmd = true;
                                break;
                            }
                        }
                    }
                    if (!nextIsCmd) {
                        const wchar_t *eq2 = wcschr(nextVerb, L'=');
                        if (eq2 && eq2 > nextVerb && (iswalpha(nextVerb[0]) || nextVerb[0] == L'_')) {
                            nextIsCmd = true;
                        }
                    }
                    if (nextIsCmd) {
                        wchar_t varName[128] = {0};
                        size_t nlen = (size_t)(eqPos - verb);
                        if (nlen >= _countof(varName)) nlen = _countof(varName) - 1;
                        wcsncpy_s(varName, _countof(varName), verb, nlen);
                        if (IsReadonlyVar(varName)) {
                            wprintf(L"sh: %s: readonly variable\n", varName);
                            return 1;
                        }
                        wchar_t oldVal[MAX_CMD_LEN] = {0};
                        bool hadOld = ShellGetVariable(varName, oldVal, _countof(oldVal));
                        if (!ShellSetVariable(varName, eqPos + 1, true)) return 1;
                        int rc = DispatchCommandInternalEx(args, inBackground);
                        if (hadOld) {
                            ShellSetVariable(varName, oldVal, true);
                        } else {
                            ShellUnsetVariable(varName);
                        }
                        return rc;
                    }
                }
            }
            return Builtin_Set(cmdLine);
        }
    }
    if (_wcsicmp(verb, L"rem") == 0 ||
        (_wcsnicmp(verb, L"rem", 3) == 0 && (verb[3] == L'\0' || wcschr(L"./\\:; ", verb[3])))) {
        return 0;
    }
    if (wcsncmp(verb, L"::", 2) == 0) {
        return 0;
    }

    /* Check for Shell Functions (functions override built-ins and external binaries in POSIX) */
    if (!s_BypassFunctions &&
        _wcsicmp(verb, L"command") != 0 &&
        _wcsicmp(verb, L"if") != 0 &&
        _wcsicmp(verb, L"for") != 0 &&
        _wcsicmp(verb, L"while") != 0 &&
        _wcsicmp(verb, L"until") != 0 &&
        _wcsicmp(verb, L"case") != 0 &&
        _wcsicmp(verb, L"return") != 0 &&
        _wcsicmp(verb, L"exit") != 0) {
        ShellFunction *fn = FindShellFunction(verb);
        if (fn) {
            return ExecuteShellFunction(fn, args);
        }
    }
    if (_wcsicmp(verb, L"ver") == 0)           { return Builtin_Ver(); }
    if (_wcsicmp(verb, L"cls") == 0 ||
        _wcsicmp(verb, L"clear") == 0)         { return Builtin_Cls(); }
    if (_wcsicmp(verb, L"echo") == 0)          { return Builtin_Echo(args); }
    if (_wcsnicmp(verb, L"echo", 4) == 0 && verb[4] != L'\0' && wcschr(L"./\\:([];,=+^", verb[4])) {
        wchar_t echoArg[MAX_CMD_LEN] = {0};
        const wchar_t *sub = verb + 5;
        if (*sub) {
            if (args && *args) {
                swprintf_s(echoArg, _countof(echoArg), L"%s %s", sub, args);
            } else {
                wcscpy_s(echoArg, _countof(echoArg), sub);
            }
            wprintf(L"%s\n", echoArg);
            return 0;
        } else if (args && *args) {
            wprintf(L"%s\n", args);
            return 0;
        } else {
            wprintf(L"\n");
            return 0;
        }
    }
    if (_wcsicmp(verb, L"printf") == 0)        { return Builtin_Printf(args); }
    if (_wcsicmp(verb, L"cd") == 0 ||
        _wcsicmp(verb, L"chdir") == 0)         { return Builtin_Cd(args); }
    if (_wcsnicmp(verb, L"cd.", 3) == 0 ||
        _wcsnicmp(verb, L"cd/", 3) == 0 ||
        _wcsnicmp(verb, L"cd\\", 3) == 0 ||
        _wcsnicmp(verb, L"chdir.", 6) == 0 ||
        _wcsnicmp(verb, L"chdir/", 6) == 0 ||
        _wcsnicmp(verb, L"chdir\\", 6) == 0) {
        wchar_t cdArg[MAX_PATH_LEN] = {0};
        const wchar_t *sub = (_wcsnicmp(verb, L"chdir", 5) == 0) ? (verb + 5) : (verb + 2);
        if (args && *args) {
            swprintf_s(cdArg, _countof(cdArg), L"%s %s", sub, args);
        } else {
            wcscpy_s(cdArg, _countof(cdArg), sub);
        }
        return Builtin_Cd(cdArg);
    }
    if (_wcsicmp(verb, L"pwd") == 0)           { return Builtin_Cd(L""); }
    if (_wcsicmp(verb, L"dir") == 0)           { return Builtin_Dir(args); }
    if (_wcsicmp(verb, L"ls") == 0)            { return Builtin_Ls(args); }
    if (_wcsicmp(verb, L"find") == 0)          { return Builtin_Find(args); }
    if (_wcsicmp(verb, L"tree") == 0)          { return Builtin_Tree(args); }
    if (_wcsicmp(verb, L"du") == 0)            { return Builtin_Du(args); }
    if (_wcsicmp(verb, L"stat") == 0)          { return Builtin_Stat(args); }
    if (_wcsicmp(verb, L"attrib") == 0)        { return Builtin_Attrib(args, false); }
    if (_wcsicmp(verb, L"chmod") == 0)         { return Builtin_Attrib(args, true); }
    if (_wcsicmp(verb, L"type") == 0)          { return Builtin_Type(args); }
    if (_wcsicmp(verb, L"cat") == 0)           { return Builtin_Cat(args); }
    if (_wcsicmp(verb, L"more") == 0 ||
        _wcsicmp(verb, L"less") == 0)          { return Builtin_More(args); }
    if (_wcsicmp(verb, L"findstr") == 0)       { return Builtin_Findstr(args, false); }
    if (_wcsicmp(verb, L"grep") == 0)          { return Builtin_Findstr(args, true); }
    if (_wcsicmp(verb, L"awk") == 0)           { return Builtin_Awk(args); }
    if (_wcsicmp(verb, L"sed") == 0)           { return Builtin_Sed(args); }
    if (_wcsicmp(verb, L"replace") == 0)       { return Builtin_Replace(args); }
    if (_wcsicmp(verb, L"wc") == 0)            { return Builtin_Wc(args); }
    if (_wcsicmp(verb, L"sort") == 0)          { return Builtin_Sort(args); }
    if (_wcsicmp(verb, L"uniq") == 0)          { return Builtin_Uniq(args); }
    if (_wcsicmp(verb, L"cut") == 0)           { return Builtin_Cut(args); }
    if (_wcsicmp(verb, L"tr") == 0)            { return Builtin_Tr(args); }
    if (_wcsicmp(verb, L"nl") == 0)            { return Builtin_Nl(args); }
    if (_wcsicmp(verb, L"rev") == 0)           { return Builtin_Rev(args); }
    if (_wcsicmp(verb, L"seq") == 0)           { return Builtin_Seq(args); }
    if (_wcsicmp(verb, L"tee") == 0)           { return Builtin_Tee(args); }
    if (_wcsicmp(verb, L"clip") == 0)          { return Builtin_Clip(args); }
    if (_wcsicmp(verb, L"paste") == 0)         { return Builtin_Paste(); }
    if (_wcsicmp(verb, L"column") == 0)        { return Builtin_Column(args); }
    if (_wcsicmp(verb, L"ts") == 0)            { return Builtin_Ts(args); }
    if (_wcsicmp(verb, L"envsubst") == 0)      { return Builtin_Envsubst(args); }
    if (_wcsicmp(verb, L"diff") == 0 ||
        _wcsicmp(verb, L"fc") == 0 ||
        _wcsicmp(verb, L"filecomp") == 0 ||
        _wcsicmp(verb, L"cmp") == 0)           { return Builtin_Diff(args); }
    if (_wcsicmp(verb, L"filesync") == 0)      { return Builtin_Filesync(args); }
    if (_wcsicmp(verb, L"comp") == 0)          { return Builtin_Comp(args); }
    if (_wcsicmp(verb, L"sha256") == 0 ||
        _wcsicmp(verb, L"checksum") == 0)      { return Builtin_Sha256(args); }
    if (_wcsicmp(verb, L"crc32") == 0)         { return Builtin_Crc32(args); }
    if (_wcsicmp(verb, L"md5") == 0)           { return Builtin_Md5(args); }
    if (_wcsicmp(verb, L"xxd") == 0 ||
        _wcsicmp(verb, L"hexdump") == 0)       { return Builtin_Xxd(args); }
    if (_wcsicmp(verb, L"base64") == 0)        { return Builtin_Base64(args); }
    if (_wcsicmp(verb, L"strings") == 0)       { return Builtin_Strings(args); }
    if (_wcsicmp(verb, L"head") == 0)          { return Builtin_HeadTail(args, false); }
    if (_wcsicmp(verb, L"tail") == 0)          { return Builtin_HeadTail(args, true); }
    if (_wcsicmp(verb, L"del") == 0 ||
        _wcsicmp(verb, L"erase") == 0)         { return Builtin_Del(args); }
    if (_wcsicmp(verb, L"rm") == 0)            { return Builtin_Rm(args); }
    if (_wcsicmp(verb, L"delq") == 0 ||
        _wcsicmp(verb, L"eraq") == 0)          { return Builtin_Delq(args); }
    if (_wcsicmp(verb, L"deltree") == 0)       { return Builtin_Deltree(args); }
    if (_wcsicmp(verb, L"detach") == 0)        { return Builtin_Detach(args); }
    if (_wcsicmp(verb, L"rendir") == 0)        { return Builtin_Rendir(args); }
    if (_wcsicmp(verb, L"xdel") == 0)          { return Builtin_Xdel(args); }
    if (_wcsicmp(verb, L"xdir") == 0)          { return Builtin_Xdir(args); }
    if (_wcsicmp(verb, L"md") == 0 ||
        _wcsicmp(verb, L"mkdir") == 0)         { return Builtin_Md(args); }
    if (_wcsicmp(verb, L"rd") == 0 ||
        _wcsicmp(verb, L"rmdir") == 0)         { return Builtin_Rd(args); }
    if (_wcsicmp(verb, L"copy") == 0)          { return Builtin_Copy(args, false); }
    if (_wcsicmp(verb, L"cp") == 0)            { return Builtin_Cp(args); }
    if (_wcsicmp(verb, L"xcopy") == 0)         { return Builtin_Copy(args, true); }
    if (_wcsicmp(verb, L"move") == 0)         { return Builtin_Move(args, false); }
    if (_wcsicmp(verb, L"mv") == 0)           { return Builtin_Mv(args); }
    if (_wcsicmp(verb, L"ren") == 0 ||
        _wcsicmp(verb, L"rename") == 0)        { return Builtin_Move(args, true); }
    if (_wcsicmp(verb, L"msgbox") == 0)        { return Builtin_Msgbox(args); }
    if (_wcsicmp(verb, L"where") == 0 ||
        _wcsicmp(verb, L"which") == 0)         { return Builtin_Where(verb, args); }
    if (_wcsicmp(verb, L"basename") == 0)      { return Builtin_Basename(args); }
    if (_wcsicmp(verb, L"dirname") == 0)       { return Builtin_Dirname(args); }
    if (_wcsicmp(verb, L"realpath") == 0)      { return Builtin_Realpath(args); }
    if (_wcsicmp(verb, L"truename") == 0)      { return Builtin_Truename(args); }
    if (_wcsicmp(verb, L"expr") == 0)          { return Builtin_Expr(args); }
    if (_wcsicmp(verb, L"calc") == 0 ||
        _wcsicmp(verb, L"bc") == 0)            { return Builtin_Calc(args); }
    if (_wcsicmp(verb, L"touch") == 0)         { return Builtin_Touch(args); }
    if (_wcsicmp(verb, L"sleep") == 0)         { return Builtin_Sleep(args); }
    if (_wcsicmp(verb, L"test") == 0)          { return Builtin_Test(args, false); }
    if (wcscmp(verb, L"[") == 0 ||
        wcscmp(verb, L"[[") == 0)             { return Builtin_Test(args, true); }
    if (_wcsicmp(verb, L"let") == 0)           { return Builtin_Let(args); }
    if (_wcsicmp(verb, L"eval") == 0)          { return Builtin_Eval(args); }
    if (_wcsicmp(verb, L"readonly") == 0)      { return Builtin_Readonly(args); }
    if (_wcsicmp(verb, L"export") == 0)        { return Builtin_Export(args); }
    if (_wcsicmp(verb, L"getopts") == 0)       { return Builtin_Getopts(args); }
    if (_wcsicmp(verb, L"mktemp") == 0)        { return Builtin_Mktemp(args); }
    if (_wcsicmp(verb, L"command") == 0)       { return Builtin_Command(args); }
    if (_wcsicmp(verb, L"case") == 0)          { return Builtin_Case(args); }
    if (_wcsicmp(verb, L"if") == 0)            { return Builtin_If(args); }
    if (_wcsicmp(verb, L"for") == 0)           { return Builtin_For(args); }
    if (_wcsicmp(verb, L"while") == 0)         { return Builtin_While(args); }
    if (_wcsicmp(verb, L"until") == 0)         { return Builtin_Until(args); }
    if (_wcsicmp(verb, L"continue") == 0)      { return Builtin_Continue(args); }
    if (_wcsicmp(verb, L"goto") == 0)          { return Builtin_Goto(args); }
    if (_wcsicmp(verb, L"gosub") == 0)         { return Builtin_Gosub(args); }
    if (_wcsicmp(verb, L"return") == 0)        { return Builtin_Return(args); }
    if (_wcsicmp(verb, L"call") == 0)          { return Builtin_Call(args, false); }
    if (_wcsicmp(verb, L"source") == 0 ||
        wcscmp(verb, L".") == 0)              { return Builtin_Call(args, true); }
    if (_wcsicmp(verb, L"sh") == 0 ||
        _wcsicmp(verb, L"bash") == 0)          { return Builtin_Sh(args); }
    if (_wcsicmp(verb, L"timeit") == 0)        { return Builtin_Timeit(args); }
    if (_wcsicmp(verb, L"timer") == 0)         { return Builtin_Timer(args); }
    if (_wcsicmp(verb, L"watch") == 0)         { return Builtin_Watch(args); }
    if (_wcsicmp(verb, L"uuidgen") == 0)       { return Builtin_Uuidgen(); }
    if (_wcsicmp(verb, L"random") == 0)        { return Builtin_Random(args); }
    if (_wcsicmp(verb, L"color") == 0)         { return Builtin_Color(args); }
    if (_wcsicmp(verb, L"cursor") == 0)        { return Builtin_Cursor(args); }
    if (_wcsicmp(verb, L"mode") == 0)          { return Builtin_Mode(args); }
    if (_wcsicmp(verb, L"beep") == 0)          { return Builtin_Beep(args); }
    if (_wcsicmp(verb, L"pause") == 0)         { return Builtin_Pause(); }
    if (_wcsicmp(verb, L"history") == 0)       { return Builtin_History(args); }
    if (_wcsicmp(verb, L"osver") == 0)         { return Builtin_Osver(); }
    if (_wcsicmp(verb, L"ps") == 0)            { return Builtin_Ps(args); }
    if (_wcsicmp(verb, L"tasklist") == 0)      { return Builtin_Tasklist(args); }
    if (_wcsicmp(verb, L"kill") == 0)          { return Builtin_Kill(args); }
    if (_wcsicmp(verb, L"taskkill") == 0)      { return Builtin_Taskkill(args); }
    if (_wcsicmp(verb, L"whoami") == 0)        { return Builtin_Whoami(); }
    if (_wcsicmp(verb, L"hostname") == 0)      { return Builtin_Hostname(); }
    if (_wcsicmp(verb, L"date") == 0)          { return Builtin_Date(args); }
    if (_wcsicmp(verb, L"time") == 0)          { return Builtin_Time(args); }
    if (_wcsicmp(verb, L"sysinfo") == 0 ||
        _wcsicmp(verb, L"free") == 0 ||
        _wcsicmp(verb, L"uptime") == 0)        { return Builtin_Sysinfo(); }
    if (_wcsicmp(verb, L"mem") == 0)           { return Builtin_Mem(args); }
    if (_wcsicmp(verb, L"debug") == 0)         { return Builtin_Debug(args); }
    if (_wcsicmp(verb, L"df") == 0 ||
        _wcsicmp(verb, L"drives") == 0)        { return Builtin_Df(args); }
    if (_wcsicmp(verb, L"subst") == 0)         { return Builtin_Subst(args); }
    if (_wcsicmp(verb, L"pushd") == 0)         { return Builtin_Pushd(args); }
    if (_wcsicmp(verb, L"popd") == 0)          { return Builtin_Popd(args); }
    if (_wcsicmp(verb, L"dirs") == 0)          { return Builtin_Dirs(); }
    if (_wcsicmp(verb, L"set") == 0 ||
        _wcsicmp(verb, L"env") == 0 ||
        _wcsicmp(verb, L"export") == 0 ||
        _wcsicmp(verb, L"local") == 0)        { return Builtin_Set(args); }
    if (_wcsicmp(verb, L"read") == 0)          { return Builtin_Read(args); }
    if (_wcsicmp(verb, L"unset") == 0)         { return Builtin_Unset(args); }
    if (_wcsicmp(verb, L"alias") == 0)         { return Builtin_Alias(args); }
    if (_wcsicmp(verb, L"unalias") == 0)       { return Builtin_Unalias(args); }
    if (_wcsicmp(verb, L"doskey") == 0)        { return Builtin_Doskey(args); }
    if (_wcsicmp(verb, L"shift") == 0)         { return Builtin_Shift(args); }
    if (_wcsicmp(verb, L"on") == 0)            { return Builtin_On(args); }
    if (_wcsicmp(verb, L"trap") == 0)          { return Builtin_Trap(args); }
    if (_wcsicmp(verb, L"xargs") == 0)         { return Builtin_Xargs(args); }
    if (_wcsicmp(verb, L"http") == 0 ||
        _wcsicmp(verb, L"fetch") == 0 ||
        _wcsicmp(verb, L"wget") == 0 ||
        _wcsicmp(verb, L"curl") == 0)          { return Builtin_Http(args); }
    if (_wcsicmp(verb, L"dns") == 0 ||
        _wcsicmp(verb, L"nslookup") == 0 ||
        _wcsicmp(verb, L"resolve") == 0)       { return Builtin_Dns(args); }
    if (_wcsicmp(verb, L"ipconfig") == 0 ||
        _wcsicmp(verb, L"ifconfig") == 0)      { return Builtin_Ipconfig(args); }
    if (_wcsicmp(verb, L"testport") == 0 ||
        _wcsicmp(verb, L"nc") == 0)            { return Builtin_Testport(args); }
    if (_wcsicmp(verb, L"reg") == 0)           { return Builtin_Reg(args); }
    if (_wcsicmp(verb, L"services") == 0 ||
        _wcsicmp(verb, L"sc") == 0)            { return Builtin_Services(args); }
    if (_wcsicmp(verb, L"ln") == 0)            { return Builtin_Ln(args); }
    if (_wcsicmp(verb, L"mklink") == 0)        { return Builtin_Mklink(args); }
    if (_wcsicmp(verb, L"dos2unix") == 0)      { return Builtin_LineEndings(args, false); }
    if (_wcsicmp(verb, L"unix2dos") == 0)      { return Builtin_LineEndings(args, true); }
    if (_wcsicmp(verb, L"strip") == 0 ||
        _wcsicmp(verb, L"trim") == 0)          { return Builtin_Strip(args); }
    if (_wcsicmp(verb, L"truncate") == 0)      { return Builtin_Truncate(args); }
    if (_wcsicmp(verb, L"split") == 0)         { return Builtin_Split(args); }
    if (_wcsicmp(verb, L"cedit") == 0 ||
        _wcsicmp(verb, L"edit") == 0)          { return Builtin_Cedit(args); }
    if (_wcsicmp(verb, L"tar") == 0)           { return Builtin_Tar(args); }
    if (_wcsicmp(verb, L"zip") == 0)           { return Builtin_Zip(args); }
    if (_wcsicmp(verb, L"unzip") == 0)         { return Builtin_Unzip(args); }
    if (_wcsicmp(verb, L"gzip") == 0)          { return Builtin_Gzip(args, false); }
    if (_wcsicmp(verb, L"gunzip") == 0)        { return Builtin_Gzip(args, true); }
    if (_wcsicmp(verb, L"json") == 0 ||
        _wcsicmp(verb, L"jq") == 0)            { return Builtin_Json(args); }
    if (_wcsicmp(verb, L"ini") == 0)           { return Builtin_Ini(args); }
    if (_wcsicmp(verb, L"ping") == 0)          { return Builtin_Ping(args); }
    if (_wcsicmp(verb, L"netstat") == 0)       { return Builtin_Netstat(args); }
    if (_wcsicmp(verb, L"arp") == 0)           { return Builtin_Arp(args); }
    if (_wcsicmp(verb, L"start") == 0)         { return Builtin_Start(args); }
    if (_wcsicmp(verb, L"open") == 0 ||
        _wcsicmp(verb, L"explore") == 0)       { return Builtin_Open(args); }
    if (_wcsicmp(verb, L"sudo") == 0 ||
        _wcsicmp(verb, L"elevate") == 0)       { return Builtin_Sudo(args); }
    if (_wcsicmp(verb, L"path") == 0)          { return Builtin_Path(args); }
    if (_wcsicmp(verb, L"prompt") == 0)        { return Builtin_Prompt(args); }
    if (_wcsicmp(verb, L"setlocal") == 0)      { return Builtin_Setlocal(args); }
    if (_wcsicmp(verb, L"endlocal") == 0)      { return Builtin_Endlocal(); }
    if (_wcsicmp(verb, L"vol") == 0)           { return Builtin_Vol(args); }
    if (_wcsicmp(verb, L"vinfo") == 0)         { return Builtin_Vinfo(args); }
    if (_wcsicmp(verb, L"label") == 0)         { return Builtin_Label(args); }
    if (_wcsicmp(verb, L"verify") == 0)        { return Builtin_Verify(args); }
    if (_wcsicmp(verb, L"break") == 0)         { return Builtin_Break(args); }
    if (_wcsicmp(verb, L"keys") == 0)          { return Builtin_Keys(args); }
    if (_wcsicmp(verb, L"chcp") == 0)          { return Builtin_Chcp(args); }
    if (_wcsicmp(verb, L"choice") == 0)        { return Builtin_Choice(args); }
    if (_wcsicmp(verb, L"timeout") == 0)       { return Builtin_Timeout(args); }
    if (_wcsicmp(verb, L"assoc") == 0)         { return Builtin_Assoc(args); }
    if (_wcsicmp(verb, L"ftype") == 0)         { return Builtin_Ftype(args); }
    if (_wcsicmp(verb, L"robocopy") == 0)      { return Builtin_Robocopy(args); }
    if (_wcsicmp(verb, L"setx") == 0)          { return Builtin_Setx(args); }
    if (_wcsicmp(verb, L"shutdown") == 0)      { return Builtin_Shutdown(args); }
    if (_wcsicmp(verb, L"local") == 0)          { return Builtin_Local(args); }
    if (_wcsicmp(verb, L"suspend") == 0)        { return Builtin_Suspend(args); }
    if (_wcsicmp(verb, L"jobs") == 0)          { return Builtin_Jobs(args); }
    if (_wcsicmp(verb, L"fg") == 0)            { return Builtin_Fg(args); }
    if (_wcsicmp(verb, L"bg") == 0)            { return Builtin_Bg(args); }
    if (_wcsicmp(verb, L"wait") == 0)          { return Builtin_Wait(args); }
    if (_wcsicmp(verb, L"true") == 0)          { return 0; }
    if (_wcsicmp(verb, L"false") == 0)         { return 1; }
    if (_wcsicmp(verb, L"help") == 0)          { Builtin_Help(args); return 0; }
    if (_wcsicmp(verb, L"title") == 0)         { return SetConsoleTitleW(args ? args : L"") ? 0 : 1; }
    if (_wcsicmp(verb, L"exit") == 0)          {
        wchar_t *cursor = args ? args : L"";
        wchar_t token[MAX_CMD_LEN];
        bool isExitB = false;
        int code = g_LastExitCode;
        while (ReadTokenEx(&cursor, token, _countof(token), true)) {
            if (_wcsicmp(token, L"/b") == 0 || _wcsicmp(token, L"-b") == 0) {
                isExitB = true;
            } else if (iswdigit(token[0]) || token[0] == L'-') {
                code = _wtoi(token);
            }
        }
        if (isExitB && g_CurrentScript && g_CurrentScript->active) {
            wcscpy_s(g_CurrentScript->gotoLabel, _countof(g_CurrentScript->gotoLabel), L"eof");
            g_LastExitCode = code;
            return code;
        }
        SaveHistoryFile();
        exit(code);
    }

    /* Intercept inline script files (.bat, .cmd, .sh) */
    size_t verbLen = wcslen(verb);
    if (verbLen > 4) {
        const wchar_t *ext = &verb[verbLen - 4];
        if (_wcsicmp(ext, L".bat") == 0 || _wcsicmp(ext, L".cmd") == 0) {
            return ExecuteScript(verb, args, false);
        }
    }
    if (verbLen > 3 && _wcsicmp(&verb[verbLen - 3], L".sh") == 0) {
        return ExecuteScript(verb, args, true);
    }

    size_t cmdLen = wcslen(cmdLine);
    if (cmdLen > 4) {
        const wchar_t *ext = &cmdLine[cmdLen - 4];
        if (_wcsicmp(ext, L".bat") == 0 || _wcsicmp(ext, L".cmd") == 0) {
            return ExecuteScript(cmdLine, L"", false);
        }
    }
    if (cmdLen > 3 && _wcsicmp(&cmdLine[cmdLen - 3], L".sh") == 0) {
        return ExecuteScript(cmdLine, L"", true);
    }

    /* POSIX/Windows relative script execution: ./tool or .\tool or script with shebang */
    if (wcsncmp(verb, L"./", 2) == 0 || wcsncmp(verb, L".\\", 2) == 0 ||
        (g_CurrentScript && g_CurrentScript->active && g_CurrentScript->isPosix)) {
        wchar_t testPath[MAX_PATH_LEN] = {0};
        wcscpy_s(testPath, _countof(testPath), verb);
        for (wchar_t *tp = testPath; *tp; tp++) {
            if (*tp == L'/') *tp = L'\\';
        }

        /* Check if testPath.sh exists */
        wchar_t candSh[MAX_PATH_LEN] = {0};
        swprintf_s(candSh, _countof(candSh), L"%s.sh", testPath);
        DWORD attrSh = GetFileAttributesW(candSh);
        if (attrSh != INVALID_FILE_ATTRIBUTES && !(attrSh & FILE_ATTRIBUTE_DIRECTORY)) {
            return ExecuteScript(candSh, args, true);
        }

        /* Check if testPath.bat or testPath.cmd exists */
        wchar_t candBat[MAX_PATH_LEN] = {0};
        swprintf_s(candBat, _countof(candBat), L"%s.bat", testPath);
        DWORD attrBat = GetFileAttributesW(candBat);
        if (attrBat != INVALID_FILE_ATTRIBUTES && !(attrBat & FILE_ATTRIBUTE_DIRECTORY)) {
            return ExecuteScript(candBat, args, false);
        }
        swprintf_s(candBat, _countof(candBat), L"%s.cmd", testPath);
        attrBat = GetFileAttributesW(candBat);
        if (attrBat != INVALID_FILE_ATTRIBUTES && !(attrBat & FILE_ATTRIBUTE_DIRECTORY)) {
            return ExecuteScript(candBat, args, false);
        }

        /* Check if testPath itself exists and has a shebang #! */
        DWORD attrExact = GetFileAttributesW(testPath);
        if (attrExact != INVALID_FILE_ATTRIBUTES && !(attrExact & FILE_ATTRIBUTE_DIRECTORY)) {
            FILE *fTest = NULL;
            if (_wfopen_s(&fTest, testPath, L"r") == 0 && fTest) {
                char magic[3] = {0};
                size_t nr = fread(magic, 1, 2, fTest);
                fclose(fTest);
                if (nr == 2 && magic[0] == '#' && magic[1] == '!') {
                    return ExecuteScript(testPath, args, true);
                }
            }
        }
    }

    /* Fallback: Spawn system binary */
    return SpawnExternalProcessEx(cmdLine, inBackground);
}

static bool ReadRedirectionTarget(wchar_t **pCursor, wchar_t *outTok, size_t maxLen) {
    if (!pCursor || !*pCursor || !**pCursor) return false;
    wchar_t *p = *pCursor;
    while (*p == L' ' || *p == L'\t') p++;
    if (!*p || *p == L'<' || *p == L'>' || *p == L'|' || *p == L'&' || *p == L';') {
        *pCursor = p;
        return false;
    }

    size_t ti = 0;
    bool inQuote = false;
    wchar_t qChar = 0;
    while (*p && ti < maxLen - 1) {
        if (!inQuote && (*p == L'"' || *p == L'\'')) {
            inQuote = true;
            qChar = *p++;
            continue;
        }
        if (inQuote && *p == qChar) {
            inQuote = false;
            p++;
            continue;
        }
        if (!inQuote && (*p == L' ' || *p == L'\t' || *p == L'<' || *p == L'>' || *p == L'|' || *p == L'&' || *p == L';')) {
            break;
        }
        outTok[ti++] = *p++;
    }
    outTok[ti] = L'\0';
    while (*p == L' ' || *p == L'\t') p++;
    *pCursor = p;
    return ti > 0;
}

static void ExpandPosixRedirectionValue(wchar_t *value, size_t capacity) {
    wchar_t expanded[MAX_CMD_LEN] = {0};
    wchar_t normalized[MAX_CMD_LEN] = {0};
    ExpandPosixCommandVariables(value, expanded, _countof(expanded));
    wchar_t *cursor = expanded;
    if (ReadPathToken(&cursor, normalized, _countof(normalized))) {
        wcscpy_s(value, capacity, normalized);
    } else {
        wcscpy_s(value, capacity, expanded);
    }
}

static INIT_ONCE s_RedirLockOnce = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION s_RedirLock;

static BOOL CALLBACK InitRedirLock(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&s_RedirLock);
    return TRUE;
}

static LPWCH CopyEnvironmentBlock(void) {
    LPWCH source = GetEnvironmentStringsW();
    if (!source) return NULL;
    size_t length = 0;
    while (source[length] != L'\0' || source[length + 1] != L'\0') length++;
    length += 2;
    LPWCH copy = (LPWCH)malloc(length * sizeof(wchar_t));
    if (copy) memcpy(copy, source, length * sizeof(wchar_t));
    FreeEnvironmentStringsW(source);
    return copy;
}

static void RestoreEnvironmentBlock(LPWCH saved) {
    if (!saved) return;
    LPWCH current = CopyEnvironmentBlock();
    if (current) {
        for (LPWCH entry = current; *entry; entry += wcslen(entry) + 1) {
            wchar_t *eq = (*entry == L'=') ? wcschr(entry + 1, L'=') : wcschr(entry, L'=');
            if (!eq) continue;
            size_t nameLen = (size_t)(eq - entry);
            wchar_t name[1024] = {0};
            if (nameLen >= _countof(name)) continue;
            wcsncpy_s(name, _countof(name), entry, nameLen);
            SetEnvironmentVariableW(name, NULL);
        }
        free(current);
    }
    for (LPWCH entry = saved; *entry; entry += wcslen(entry) + 1) {
        wchar_t *eq = (*entry == L'=') ? wcschr(entry + 1, L'=') : wcschr(entry, L'=');
        if (!eq) continue;
        size_t nameLen = (size_t)(eq - entry);
        wchar_t name[1024] = {0};
        if (nameLen >= _countof(name)) continue;
        wcsncpy_s(name, _countof(name), entry, nameLen);
        SetEnvironmentVariableW(name, eq + 1);
    }
    free(saved);
}

int ExecuteSingleWithRedirection(wchar_t *rawSegment, bool inBackground) {
    wchar_t *expanded = (wchar_t *)calloc(MAX_CMD_LEN, sizeof(wchar_t));
    wchar_t *cleanCmd = (wchar_t *)calloc(MAX_CMD_LEN, sizeof(wchar_t));
    if (!expanded || !cleanCmd) {
        free(expanded);
        free(cleanCmd);
        return 1;
    }
    enum RedirectionType {
        REDIR_INPUT,
        REDIR_OUTPUT,
        REDIR_ERROR,
        REDIR_ERROR_TO_OUTPUT,
        REDIR_OUTPUT_TO_ERROR
    };
    typedef struct {
        enum RedirectionType type;
        wchar_t path[MAX_PATH_LEN];
        bool append;
    } RedirectionOperation;
    RedirectionOperation redirections[8] = {0};
    size_t redirectionCount = 0;
    wchar_t tempHereStrFile[MAX_PATH_LEN] = {0};

    wchar_t *pRaw = TrimWhitespace(rawSegment);
    const wchar_t *loopDo = NULL;
    const wchar_t *loopDone = NULL;
    bool isLoop = false;
    bool isFunc = false;
    bool isCase = false;

    if ((wcsncmp(pRaw, L"for ", 4) == 0 || wcsncmp(pRaw, L"while ", 6) == 0 || wcsncmp(pRaw, L"until ", 6) == 0) &&
        ((loopDo = wcsstr(pRaw, L"; do")) != NULL || (loopDo = wcsstr(pRaw, L";do")) != NULL || (loopDo = wcsstr(pRaw, L" do ")) != NULL)) {
        loopDone = wcsstr(loopDo, L"; done");
        if (!loopDone) loopDone = wcsstr(loopDo, L";done");
        if (!loopDone) {
            size_t rl = wcslen(pRaw);
            if (rl >= 4 && wcscmp(pRaw + rl - 4, L"done") == 0 && (iswspace(pRaw[rl - 5]) || pRaw[rl - 5] == L';')) {
                loopDone = pRaw + rl - 4;
            }
        }
        if (loopDone) isLoop = true;
    } else if (pRaw[0] == L'{' && (iswspace(pRaw[1]) || pRaw[1] == L';') && pRaw[wcslen(pRaw) - 1] == L'}') {
        isLoop = true;
    } else if ((wcsncmp(pRaw, L"case ", 5) == 0 || wcsncmp(pRaw, L"case\t", 5) == 0) &&
               wcsstr(pRaw, L"esac") != NULL) {
        isCase = true;
    }

    wchar_t fnDecl[128] = {0};
    const wchar_t *fnBrace = NULL;
    if (CheckFunctionDeclaration(pRaw, fnDecl, _countof(fnDecl), &fnBrace)) {
        isFunc = true;
    }

    bool isPosixCommand = (g_CurrentScript && g_CurrentScript->active &&
                           g_CurrentScript->isPosix);
    bool deferBatchDelayedExpansion = false;
    if (!isPosixCommand) {
        wchar_t *batchStart = TrimWhitespace(pRaw);
        bool commandCanOpenBlock =
            (_wcsnicmp(batchStart, L"if", 2) == 0 &&
             (iswspace(batchStart[2]) || batchStart[2] == L'/' ||
              batchStart[2] == L'(')) ||
            (_wcsnicmp(batchStart, L"for", 3) == 0 &&
             (iswspace(batchStart[3]) || batchStart[3] == L'/' ||
              batchStart[3] == L'(')) ||
            (_wcsnicmp(batchStart, L"else", 4) == 0 &&
             (iswspace(batchStart[4]) || batchStart[4] == L'('));
        bool inDoubleQuotes = false;
        for (const wchar_t *scan = batchStart; *scan; scan++) {
            if (*scan == L'^' && scan[1] != L'\0') {
                scan++;
                continue;
            }
            if (*scan == L'"') {
                inDoubleQuotes = !inDoubleQuotes;
            } else if (!inDoubleQuotes && *scan == L'(' &&
                       (*batchStart == L'(' || commandCanOpenBlock)) {
                deferBatchDelayedExpansion = true;
                break;
            }
        }
    }
    if (isPosixCommand || isLoop || isFunc || isCase) {
        wcscpy_s(expanded, MAX_CMD_LEN, pRaw);
    } else if (deferBatchDelayedExpansion) {
        ExpandBatchPercentVariables(rawSegment, expanded, MAX_CMD_LEN);
    } else {
        ExpandDualVariables(rawSegment, expanded, MAX_CMD_LEN);
        if (g_PosixNounsetError) {
            free(expanded);
            free(cleanCmd);
            return 1;
        }
    }

    wchar_t *p = expanded;
    size_t ci = 0;
    bool inQuotes = false;
    bool inSingleQuotes = false;
    int doubleBracketDepth = 0;
    int arithDepth = 0;

    while (*p && ci < MAX_CMD_LEN - 1) {
        if (*p == L'^' && !inQuotes && !inSingleQuotes && *(p + 1) != L'\0') {
            p++;
            cleanCmd[ci++] = *p++;
            continue;
        }
        if (*p == L'"' && !inSingleQuotes) {
            inQuotes = !inQuotes;
            cleanCmd[ci++] = *p++;
            continue;
        }
        if (*p == L'\'' && !inQuotes) {
            if (inSingleQuotes || wcschr(p + 1, L'\'') != NULL) {
                inSingleQuotes = !inSingleQuotes;
                cleanCmd[ci++] = *p++;
                continue;
            }
        }

        if (!inQuotes && !inSingleQuotes) {
            if (p[0] == L'[' && p[1] == L'[' && (p == expanded || iswspace(*(p - 1))) && iswspace(p[2])) {
                doubleBracketDepth++;
            } else if (p[0] == L']' && p[1] == L']' && doubleBracketDepth > 0) {
                doubleBracketDepth--;
            } else if (p[0] == L'(' && p[1] == L'(') {
                arithDepth++;
            } else if (p[0] == L')' && p[1] == L')' && arithDepth > 0) {
                arithDepth--;
            }
        }

        if (!inQuotes && !inSingleQuotes && doubleBracketDepth == 0 && arithDepth == 0 && !isCase) {
            /* Check for Here-String: <<< word */
            if (p[0] == L'<' && p[1] == L'<' && p[2] == L'<') {
                p += 3;
                wchar_t hsVal[MAX_CMD_LEN] = {0};
                ReadRedirectionTarget(&p, hsVal, _countof(hsVal));
                if (isPosixCommand) ExpandPosixRedirectionValue(hsVal, _countof(hsVal));
                wchar_t tDir[MAX_PATH_LEN];
                GetTempPathW(_countof(tDir), tDir);
                if (GetTempFileNameW(tDir, L"chs", 0, tempHereStrFile) != 0) {
                    FILE *fHs = NULL;
                    if (_wfopen_s(&fHs, tempHereStrFile, L"w") == 0 && fHs) {
                        fputws(hsVal, fHs);
                        fputws(L"\n", fHs);
                        fclose(fHs);
                        if (redirectionCount < _countof(redirections)) {
                            redirections[redirectionCount].type = REDIR_INPUT;
                            wcscpy_s(redirections[redirectionCount++].path,
                                     MAX_PATH_LEN, tempHereStrFile);
                        }
                    }
                }
                continue;
            }
            /* Check for 2>&1 or >&1 or 2> &1 */
            if (p[0] == L'2' && p[1] == L'>') {
                const wchar_t *chk = p + 2;
                while (iswspace(*chk)) chk++;
                if (chk[0] == L'&' && chk[1] == L'1') {
                    if (redirectionCount < _countof(redirections)) {
                        redirections[redirectionCount++].type =
                            REDIR_ERROR_TO_OUTPUT;
                    }
                    p = (wchar_t *)(chk + 2);
                    continue;
                }
            } else if (p[0] == L'1' && p[1] == L'>') {
                const wchar_t *chk = p + 2;
                while (iswspace(*chk)) chk++;
                if (chk[0] == L'&' && chk[1] == L'2') {
                    if (redirectionCount < _countof(redirections)) {
                        redirections[redirectionCount++].type =
                            REDIR_OUTPUT_TO_ERROR;
                    }
                    p = (wchar_t *)(chk + 2);
                    continue;
                }
            } else if (p[0] == L'>') {
                const wchar_t *chk = p + 1;
                while (iswspace(*chk)) chk++;
                if (chk[0] == L'&' && chk[1] == L'1') {
                    p = (wchar_t *)(chk + 2);
                    continue;
                } else if (chk[0] == L'&' && chk[1] == L'2') {
                    if (redirectionCount < _countof(redirections)) {
                        redirections[redirectionCount++].type =
                            REDIR_OUTPUT_TO_ERROR;
                    }
                    p = (wchar_t *)(chk + 2);
                    continue;
                }
            }
            /* Check for 2>>file or 2>file */
            if (p[0] == L'2' && p[1] == L'>') {
                bool isApp = false;
                p += 2;
                if (*p == L'>') {
                    isApp = true;
                    p++;
                }
                wchar_t target[MAX_PATH_LEN] = {0};
                if (!ReadRedirectionTarget(&p, target, _countof(target))) {
                    wprintf(L"The syntax of the command is incorrect.\n");
                    if (tempHereStrFile[0]) _wremove(tempHereStrFile);
                    free(expanded);
                    free(cleanCmd);
                    return 1;
                }
                if (isPosixCommand) ExpandPosixRedirectionValue(target, _countof(target));
                wchar_t normTarget[MAX_PATH_LEN] = {0};
                NormalizePosixPath(target, normTarget, _countof(normTarget));
                if (redirectionCount < _countof(redirections)) {
                    redirections[redirectionCount].type = REDIR_ERROR;
                    redirections[redirectionCount].append = isApp;
                    wcscpy_s(redirections[redirectionCount++].path,
                             MAX_PATH_LEN, normTarget);
                }
                continue;
            }
            /* Check for 1> or > or < */
            if (*p == L'<' || *p == L'>' || (p[0] == L'1' && p[1] == L'>')) {
                bool isOutput = (*p == L'>' || (p[0] == L'1' && p[1] == L'>'));
                bool isAppend = false;
                if (p[0] == L'1' && p[1] == L'>') p += 2;
                else p++;

                if (isOutput && *p == L'>') {
                    isAppend = true;
                    p++;
                }
                wchar_t target[MAX_PATH_LEN] = {0};
                if (!ReadRedirectionTarget(&p, target, _countof(target))) {
                    wprintf(L"The syntax of the command is incorrect.\n");
                    if (tempHereStrFile[0]) _wremove(tempHereStrFile);
                    free(expanded);
                    free(cleanCmd);
                    return 1;
                }
                if (isPosixCommand) ExpandPosixRedirectionValue(target, _countof(target));
                wchar_t normTarget[MAX_PATH_LEN] = {0};
                NormalizePosixPath(target, normTarget, _countof(normTarget));
                if (redirectionCount < _countof(redirections)) {
                    redirections[redirectionCount].type =
                        isOutput ? REDIR_OUTPUT : REDIR_INPUT;
                    redirections[redirectionCount].append = isAppend;
                    wcscpy_s(redirections[redirectionCount++].path,
                             MAX_PATH_LEN, normTarget);
                }
                continue;
            }
        }
        cleanCmd[ci++] = *p++;
    }
    cleanCmd[ci] = L'\0';

    bool hasRedir = redirectionCount > 0;
    CmdcPosixDescriptors *descriptors = NULL;
    if (hasRedir) {
        InitOnceExecuteOnce(&s_RedirLockOnce, InitRedirLock, NULL, NULL);
        EnterCriticalSection(&s_RedirLock);
        descriptors = CmdcPosixDescriptorsCreate();
        if (!descriptors) {
            LeaveCriticalSection(&s_RedirLock);
            free(expanded);
            free(cleanCmd);
            if (tempHereStrFile[0]) _wremove(tempHereStrFile);
            return 1;
        }
    }

    for (size_t redirectionIndex = 0;
         descriptors && redirectionIndex < redirectionCount;
         redirectionIndex++) {
        RedirectionOperation *operation =
            &redirections[redirectionIndex];
        bool applied = false;
        if (operation->type == REDIR_INPUT) {
            applied = CmdcPosixDescriptorsRedirectFile(
                descriptors, 0, operation->path, false);
        } else if (operation->type == REDIR_OUTPUT) {
            applied = CmdcPosixDescriptorsRedirectFile(
                descriptors, 1, operation->path, operation->append);
        } else if (operation->type == REDIR_ERROR) {
            applied = CmdcPosixDescriptorsRedirectFile(
                descriptors, 2, operation->path, operation->append);
        } else if (operation->type == REDIR_ERROR_TO_OUTPUT) {
            applied = CmdcPosixDescriptorsDuplicate(descriptors, 2, 1);
        } else {
            applied = CmdcPosixDescriptorsDuplicate(descriptors, 1, 2);
        }
        if (!applied) {
            if (operation->path[0]) {
                wprintf(L"Could not apply redirection to %s\n",
                        operation->path);
            } else {
                wprintf(L"Could not apply file descriptor redirection.\n");
            }
            CmdcPosixDescriptorsDestroy(descriptors);
            LeaveCriticalSection(&s_RedirLock);
            if (tempHereStrFile[0]) _wremove(tempHereStrFile);
            free(expanded);
            free(cleanCmd);
            return 1;
        }
    }
    if (descriptors && !CmdcPosixDescriptorsApply(descriptors)) {
        CmdcPosixDescriptorsDestroy(descriptors);
        if (hasRedir) LeaveCriticalSection(&s_RedirLock);
        free(expanded);
        free(cleanCmd);
        if (tempHereStrFile[0]) _wremove(tempHereStrFile);
        return 1;
    }

    bool wasGroup = false;
    wchar_t *dispatchTarget = TrimWhitespace(cleanCmd);
    while (dispatchTarget[0] == L'(' && dispatchTarget[1] != L'(') {
        size_t dlen = wcslen(dispatchTarget);
        if (dlen >= 2 && dispatchTarget[dlen - 1] == L')') {
            int depth = 0;
            bool matched = true;
            for (size_t i = 0; i < dlen; i++) {
                if (dispatchTarget[i] == L'"') {
                    i++;
                    while (i < dlen && dispatchTarget[i] != L'"') i++;
                    if (i >= dlen) break;
                } else if (dispatchTarget[i] == L'(') {
                    depth++;
                } else if (dispatchTarget[i] == L')') {
                    depth--;
                    if (depth == 0 && i < dlen - 1) {
                        matched = false;
                        break;
                    }
                }
            }
            if (matched && depth == 0) {
                dispatchTarget[dlen - 1] = L'\0';
                dispatchTarget++;
                dispatchTarget = TrimWhitespace(dispatchTarget);
                wasGroup = true;
                continue;
            }
        }
        break;
    }

    bool hasTopLevelOp = false;
    if (wasGroup) {
        bool inQ = false;
        int pDepth = 0;
        for (const wchar_t *sc = dispatchTarget; *sc; sc++) {
            if (*sc == L'"') inQ = !inQ;
            else if (!inQ) {
                if (*sc == L'(') pDepth++;
                else if (*sc == L')' && pDepth > 0) pDepth--;
                else if (pDepth == 0 && (*sc == L'&' || *sc == L';' || *sc == L'|')) {
                    hasTopLevelOp = true;
                    break;
                }
            }
        }
    }
    int rc = 0;
    LPWCH savedEnvironment = wasGroup ? CopyEnvironmentBlock() : NULL;
    void *savedShellVars = wasGroup ? ShellSaveVariableState() : NULL;
    wchar_t savedDirectory[MAX_PATH_LEN] = {0};
    if (wasGroup) GetCurrentDirectoryW(_countof(savedDirectory), savedDirectory);
    if (wasGroup && (!savedEnvironment || !savedShellVars)) {
        free(savedEnvironment);
        savedEnvironment = NULL;
        if (savedShellVars) ShellRestoreVariableState(savedShellVars);
        savedShellVars = NULL;
        rc = 1;
    } else if (hasTopLevelOp) {
        rc = ExecuteCommand(dispatchTarget);
    } else {
        wchar_t expandedVariables[MAX_CMD_LEN] = {0};
        wchar_t expandedWords[MAX_CMD_LEN] = {0};
        bool isPosix = isPosixCommand;
        if (isPosix) {
            ExpandPosixCommandVariables(dispatchTarget, expandedVariables,
                                        _countof(expandedVariables));
        }
        if (isPosix && (g_PosixNounsetError ||
                        !ExpandPosixCommandWords(expandedVariables, expandedWords,
                                                 _countof(expandedWords)))) {
            fwprintf(stderr, L"sh: syntax error in command expansion\n");
            rc = 2;
        } else {
            wchar_t *rawCommand = isPosix ? expandedWords : dispatchTarget;
            bool preserveBatchSyntax =
                !isPosix &&
                ((_wcsnicmp(rawCommand, L"for", 3) == 0 &&
                  iswspace(rawCommand[3])) ||
                 (_wcsnicmp(rawCommand, L"if", 2) == 0 &&
                  (iswspace(rawCommand[2]) || rawCommand[2] == L'/')));
            if (preserveBatchSyntax) {
                rc = DispatchCommandInternalEx(rawCommand, inBackground);
            } else {
                CmdcPosixArgv *argv =
                    CmdcPosixArgvFromCommandLine(rawCommand);
                if (argv) {
                    rc = DispatchCommandArgv(argv, rawCommand, inBackground);
                    CmdcPosixArgvDestroy(argv);
                } else {
                    fwprintf(stderr, L"cmdc: command argument parsing failed\n");
                    rc = 1;
                }
            }
        }
    }
    if (wasGroup) {
        if (savedDirectory[0]) SetCurrentDirectoryW(savedDirectory);
        RestoreEnvironmentBlock(savedEnvironment);
        ShellRestoreVariableState(savedShellVars);
    }

    if (descriptors) {
        (void)CmdcPosixDescriptorsRestore(descriptors);
        CmdcPosixDescriptorsDestroy(descriptors);
        CmdcInitConsole();
    }
    if (hasRedir) {
        LeaveCriticalSection(&s_RedirLock);
    }

    if (tempHereStrFile[0]) {
        _wremove(tempHereStrFile);
    }
    free(expanded);
    free(cleanCmd);
    return rc;
}

int ExecutePipelineSegment(wchar_t *pipelineCmd, bool inBackground) {
    if (wcschr(pipelineCmd, L'|') == NULL) {
        return ExecuteSingleWithRedirection(pipelineCmd, inBackground);
    }

    if (inBackground) {
        BgJobParam *param = (BgJobParam *)malloc(sizeof(BgJobParam));
        if (!param) return 1;
        wcscpy_s(param->cmdLine, _countof(param->cmdLine), pipelineCmd);
        param->jobId = 0;
        HANDLE thread = CreateThread(NULL, 0, BgJobThreadProc, param, CREATE_SUSPENDED, NULL);
        if (!thread) {
            free(param);
            return 1;
        }
        int jobId = JobsAdd(GetCurrentProcessId(), NULL, thread, pipelineCmd, JOB_RUNNING);
        if (jobId <= 0) {
            TerminateThread(thread, 1);
            CloseHandle(thread);
            free(param);
            return 1;
        }
        param->jobId = jobId;
        ResumeThread(thread);
        wprintf(L"[%d] %lu\n", jobId, (unsigned long)GetCurrentProcessId());
        return 0;
    }

    wchar_t (*stages)[MAX_CMD_LEN] = (wchar_t (*)[MAX_CMD_LEN])calloc(MAX_PIPE_STAGES, sizeof(*stages));
    if (!stages) {
        return ExecuteSingleWithRedirection(pipelineCmd, inBackground);
    }

    size_t stageCount = 0;
    size_t si = 0;
    bool inQuotes = false;
    bool inSingleQuotes = false;
    int parenDepth = 0;
    int caseDepth = 0;
    int loopDepth = 0;
    int ifDepth = 0;
    int braceDepth = 0;
    int doubleBracketDepth = 0;
    const wchar_t *p = pipelineCmd;

    while (1) {
        if (*p == L'^' && !inQuotes && !inSingleQuotes && *(p + 1) != L'\0') {
            if (si < MAX_CMD_LEN - 2) {
                stages[stageCount][si++] = *p++;
                stages[stageCount][si++] = *p++;
            } else {
                p += 2;
            }
            continue;
        }
        if (*p == L'"' && !inSingleQuotes) {
            inQuotes = !inQuotes;
            if (si < MAX_CMD_LEN - 1) stages[stageCount][si++] = *p;
            p++;
            continue;
        }
        if (*p == L'\'' && !inQuotes) {
            if (inSingleQuotes || wcschr(p + 1, L'\'') != NULL) {
                inSingleQuotes = !inSingleQuotes;
                if (si < MAX_CMD_LEN - 1) stages[stageCount][si++] = *p;
                p++;
                continue;
            }
        }
        if (!inQuotes && !inSingleQuotes) {
            if (p[0] == L'[' && p[1] == L'[' && (p == pipelineCmd || iswspace(*(p - 1))) && iswspace(p[2])) {
                doubleBracketDepth++;
            } else if (p[0] == L']' && p[1] == L']' && doubleBracketDepth > 0) {
                doubleBracketDepth--;
            } else if ((p == pipelineCmd || iswspace(*(p - 1)) || *(p - 1) == L';' || *(p - 1) == L'|') &&
                       wcsncmp(p, L"case", 4) == 0 && iswspace(p[4])) {
                caseDepth++;
            } else if ((p == pipelineCmd || iswspace(*(p - 1)) || *(p - 1) == L';') &&
                       wcsncmp(p, L"esac", 4) == 0 && (p[4] == L'\0' || iswspace(p[4]) || p[4] == L';')) {
                if (caseDepth > 0) caseDepth--;
            } else if ((p == pipelineCmd || iswspace(*(p - 1)) || *(p - 1) == L';' || *(p - 1) == L'|') &&
                       ((wcsncmp(p, L"while", 5) == 0 && iswspace(p[5])) ||
                        (wcsncmp(p, L"until", 5) == 0 && iswspace(p[5])) ||
                        (wcsncmp(p, L"for", 3) == 0 && iswspace(p[3])))) {
                if (wcsstr(p, L"; do") != NULL || wcsstr(p, L";do") != NULL || wcsstr(p, L" do ") != NULL) {
                    loopDepth++;
                }
            } else if ((p == pipelineCmd || iswspace(*(p - 1)) || *(p - 1) == L';') &&
                       wcsncmp(p, L"done", 4) == 0 && (p[4] == L'\0' || iswspace(p[4]) || p[4] == L';')) {
                if (loopDepth > 0) loopDepth--;
            } else if ((p == pipelineCmd || iswspace(*(p - 1)) || *(p - 1) == L';' || *(p - 1) == L'|') &&
                       wcsncmp(p, L"if", 2) == 0 && iswspace(p[2])) {
                if (wcsstr(p, L"; then") != NULL || wcsstr(p, L";then") != NULL) {
                    ifDepth++;
                }
            } else if ((p == pipelineCmd || iswspace(*(p - 1)) || *(p - 1) == L';') &&
                       wcsncmp(p, L"fi", 2) == 0 && (p[2] == L'\0' || iswspace(p[2]) || p[2] == L';')) {
                if (ifDepth > 0) ifDepth--;
            } else if (*p == L'{' && (p == pipelineCmd || iswspace(*(p - 1)) || *(p - 1) == L';' || *(p - 1) == L'|')) {
                braceDepth++;
            } else if (*p == L'}' && braceDepth > 0) {
                braceDepth--;
            } else if (caseDepth == 0 && *p == L'(' && (p == pipelineCmd || iswspace(*(p - 1)) || *(p - 1) == L'(' || *(p - 1) == L'=')) {
                parenDepth++;
            } else if (caseDepth == 0 && *p == L')' && parenDepth > 0) {
                parenDepth--;
            }
        }
        if (*p == L'\0' || (!inQuotes && !inSingleQuotes && parenDepth == 0 && caseDepth == 0 && loopDepth == 0 && ifDepth == 0 && braceDepth == 0 && doubleBracketDepth == 0 && *p == L'|' && p[1] != L'|')) {
            stages[stageCount][si] = L'\0';
            stageCount++;
            if (*p == L'\0' || stageCount >= MAX_PIPE_STAGES) break;
            p++;
            si = 0;
            continue;
        }
        if (si < MAX_CMD_LEN - 1) stages[stageCount][si++] = *p;
        p++;
    }

    if (stageCount <= 1) {
        free(stages);
        return ExecuteSingleWithRedirection(pipelineCmd, inBackground);
    }

    HANDLE hReadPipes[MAX_PIPE_STAGES] = {0};
    HANDLE hWritePipes[MAX_PIPE_STAGES] = {0};
    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    for (size_t i = 0; i + 1 < stageCount; i++) {
        /* Use 64KB pipe buffer to maximize throughput across streaming pipeline stages */
        if (!CreatePipe(&hReadPipes[i], &hWritePipes[i], &sa, 65536)) {
            for (size_t k = 0; k < i; k++) {
                CloseHandle(hReadPipes[k]);
                CloseHandle(hWritePipes[k]);
            }
            free(stages);
            return 1;
        }
        /* Prevent handle leaks into unrelated child processes: only the specific
           ends used by each stage are marked inheritable at spawn time */
        SetHandleInformation(hReadPipes[i], HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(hWritePipes[i], HANDLE_FLAG_INHERIT, 0);
    }

    CmdcWorkerLease *workers[MAX_PIPE_STAGES] = {0};
    int stageExitCodes[MAX_PIPE_STAGES] = {0};
    bool spawnFailed = false;
    LPWCH pipelineEnvironment = ShellCreateProcessEnvironment();
    if (!pipelineEnvironment) {
        for (size_t k = 0; k + 1 < stageCount; k++) {
            CloseHandle(hReadPipes[k]);
            CloseHandle(hWritePipes[k]);
        }
        free(stages);
        return 1;
    }

    for (size_t i = 0; i < stageCount; i++) {
        if (g_Interrupted) {
            spawnFailed = true;
            break;
        }

        HANDLE hIn = (i == 0) ? GetStdHandle(STD_INPUT_HANDLE) : hReadPipes[i - 1];
        HANDLE hOut = (i + 1 == stageCount) ? GetStdHandle(STD_OUTPUT_HANDLE) : hWritePipes[i];
        HANDLE hError = GetStdHandle(STD_ERROR_HANDLE);
        workers[i] = CmdcWorkerAcquire();
        bool submitted = workers[i] &&
            CmdcWorkerSubmitWithEnvironment(workers[i], stages[i],
                                            hIn, hOut, hError,
                                            pipelineEnvironment);
        if (!submitted && workers[i]) {
            int ignored = 0;
            CmdcWorkerWait(workers[i], &ignored);
            workers[i] = CmdcWorkerAcquire();
            submitted = workers[i] &&
                CmdcWorkerSubmitWithEnvironment(workers[i], stages[i],
                                                hIn, hOut, hError,
                                                pipelineEnvironment);
        }
        if (!submitted) {
            spawnFailed = true;
        }

        /* Close parent's copy of pipe ends after spawning each stage to prevent
           deadlocks: if the parent holds a write end open, the next stage's
           reader will never see EOF */
        if (i > 0 && hReadPipes[i - 1]) {
            CloseHandle(hReadPipes[i - 1]);
            hReadPipes[i - 1] = NULL;
        }
        if (i + 1 < stageCount && hWritePipes[i]) {
            CloseHandle(hWritePipes[i]);
            hWritePipes[i] = NULL;
        }

        if (spawnFailed) break;
    }
    ShellDestroyProcessEnvironment(pipelineEnvironment);

    int lastRc = 0;
    if (spawnFailed) {
        for (size_t k = 0; k < stageCount; k++) {
            if (workers[k]) {
                CmdcWorkerWait(workers[k], &stageExitCodes[k]);
            }
        }
        lastRc = 1;
    } else {
        for (size_t k = 0; k < stageCount; k++) {
            if (!CmdcWorkerWait(workers[k], &stageExitCodes[k])) {
                lastRc = 1;
            }
        }
        if (g_CurrentScript && g_CurrentScript->active && g_CurrentScript->pipefail) {
            lastRc = 0;
            for (size_t k = stageCount; k > 0; k--) {
                if (stageExitCodes[k - 1] != 0) {
                    lastRc = stageExitCodes[k - 1];
                    break;
                }
            }
        } else if (stageCount) {
            lastRc = stageExitCodes[stageCount - 1];
        }
    }

    for (size_t k = 0; k + 1 < stageCount; k++) {
        if (hReadPipes[k]) CloseHandle(hReadPipes[k]);
        if (hWritePipes[k]) CloseHandle(hWritePipes[k]);
    }

    free(stages);
    return lastRc;
}

typedef enum ChainOp {
    CHAIN_NONE = 0,
    CHAIN_SEQ,
    CHAIN_AND,
    CHAIN_OR,
    CHAIN_BG
} ChainOp;

static __declspec(thread) int s_ExecDepth = 0;

int ExecuteCommand(wchar_t *cmdLine) {
    cmdLine = TrimWhitespace(cmdLine);
    if (wcslen(cmdLine) == 0) return g_LastExitCode;

    if (s_ExecDepth >= MAX_DISPATCH_DEPTH * 4) {
        fwprintf(stderr, L"cmdc: command execution recursion limit exceeded\n");
        return 1;
    }
    s_ExecDepth++;

    size_t cmdLen = wcslen(cmdLine);
    if (cmdLen >= 2 && cmdLine[0] == L'"' && cmdLine[cmdLen - 1] == L'"') {
        const wchar_t *inner = wcschr(cmdLine + 1, L'"');
        if (inner == &cmdLine[cmdLen - 1] || (cmdLen >= 4 && cmdLine[1] == L'"' && cmdLine[cmdLen - 2] == L'"')) {
            cmdLine[cmdLen - 1] = L'\0';
            cmdLine++;
            cmdLine = TrimWhitespace(cmdLine);
        }
    }

    bool isPosixCommand = (g_CurrentScript && g_CurrentScript->active && g_CurrentScript->isPosix);
    while (!isPosixCommand && cmdLine[0] == L'(' && cmdLine[1] != L'(') {
        size_t cl = wcslen(cmdLine);
        if (cl >= 2 && cmdLine[cl - 1] == L')') {
            int depth = 0;
            bool matched = true;
            for (size_t i = 0; i < cl; i++) {
                if (cmdLine[i] == L'"') {
                    i++;
                    while (i < cl && cmdLine[i] != L'"') i++;
                    if (i >= cl) break;
                } else if (cmdLine[i] == L'(') {
                    depth++;
                } else if (cmdLine[i] == L')') {
                    depth--;
                    if (depth == 0 && i < cl - 1) {
                        matched = false;
                        break;
                    }
                }
            }
            if (matched && depth == 0) {
                cmdLine[cl - 1] = L'\0';
                cmdLine++;
                cmdLine = TrimWhitespace(cmdLine);
                continue;
            }
        }
        break;
    }

    wchar_t segment[MAX_CMD_LEN];
    size_t si = 0;
    bool inQuotes = false;
    bool inSingleQuotes = false;
    int parenDepth = 0;
    int posixIfDepth = 0;
    int posixLoopDepth = 0;
    int posixCaseDepth = 0;
    int posixBraceDepth = 0;
    int doubleBracketDepth = 0;
    ChainOp prevOp = CHAIN_NONE;
    const wchar_t *p = cmdLine;

    while (1) {
        if (*p == L'^' && !inQuotes && !inSingleQuotes && *(p + 1) != L'\0') {
            if (si < MAX_CMD_LEN - 2) {
                segment[si++] = *p++;
                segment[si++] = *p++;
            } else {
                p += 2;
            }
            continue;
        }
        if (*p == L'"' && !inSingleQuotes) {
            inQuotes = !inQuotes;
            if (si < MAX_CMD_LEN - 1) segment[si++] = *p;
            p++;
            continue;
        }
        if (*p == L'\'' && !inQuotes) {
            if (inSingleQuotes || wcschr(p + 1, L'\'') != NULL) {
                inSingleQuotes = !inSingleQuotes;
                if (si < MAX_CMD_LEN - 1) segment[si++] = *p;
                p++;
                continue;
            }
        }

        if (!inQuotes && !inSingleQuotes) {
            if (p[0] == L'[' && p[1] == L'[' && (p == cmdLine || iswspace(*(p - 1)) || *(p - 1) == L';') && iswspace(p[2])) {
                doubleBracketDepth++;
            } else if (p[0] == L']' && p[1] == L']' && doubleBracketDepth > 0) {
                doubleBracketDepth--;
            } else if (posixCaseDepth == 0 && *p == L'(' && (p == cmdLine || iswspace(*(p - 1)) || *(p - 1) == L'(' || *(p - 1) == L'=')) {
                parenDepth++;
            } else if (posixCaseDepth == 0 && *p == L')' && parenDepth > 0) {
                parenDepth--;
            } else if ((p == cmdLine || iswspace(*(p - 1)) || *(p - 1) == L';') &&
                       wcsncmp(p, L"case", 4) == 0 && iswspace(p[4])) {
                if (wcsstr(p, L"esac") != NULL) {
                    posixCaseDepth++;
                }
            } else if ((p == cmdLine || iswspace(*(p - 1)) || *(p - 1) == L';') &&
                       wcsncmp(p, L"esac", 4) == 0 &&
                       (iswspace(p[4]) || p[4] == L';' || p[4] == L'\0' || p[4] == L')')) {
                if (posixCaseDepth > 0) posixCaseDepth--;
            } else if ((p == cmdLine || iswspace(*(p - 1)) || *(p - 1) == L';') &&
                     wcsncmp(p, L"if", 2) == 0 && iswspace(p[2])) {
                if (wcsstr(p, L"; then") != NULL || wcsstr(p, L";then") != NULL) {
                    posixIfDepth++;
                }
            } else if ((p == cmdLine || iswspace(*(p - 1)) || *(p - 1) == L';') &&
                       wcsncmp(p, L"fi", 2) == 0 &&
                       (iswspace(p[2]) || p[2] == L';' || p[2] == L'\0' || p[2] == L')')) {
                if (posixIfDepth > 0) posixIfDepth--;
            } else if ((p == cmdLine || iswspace(*(p - 1)) || *(p - 1) == L';') &&
                       ((wcsncmp(p, L"while", 5) == 0 && iswspace(p[5])) ||
                        (wcsncmp(p, L"until", 5) == 0 && iswspace(p[5])) ||
                        (wcsncmp(p, L"for", 3) == 0 && iswspace(p[3])))) {
                if (wcsstr(p, L"; do") != NULL || wcsstr(p, L";do") != NULL || wcsstr(p, L" do ") != NULL) {
                    posixLoopDepth++;
                }
            } else if ((p == cmdLine || iswspace(*(p - 1)) || *(p - 1) == L';') &&
                       wcsncmp(p, L"done", 4) == 0 &&
                       (iswspace(p[4]) || p[4] == L';' || p[4] == L'\0' || p[4] == L')')) {
                if (posixLoopDepth > 0) posixLoopDepth--;
            } else if (*p == L'{' && (p == cmdLine || iswspace(*(p - 1)) || *(p - 1) == L';' || *(p - 1) == L'|')) {
                posixBraceDepth++;
            } else if (*p == L'}' && posixBraceDepth > 0) {
                posixBraceDepth--;
            }
        }

        ChainOp nextOp = CHAIN_NONE;
        size_t opLen = 0;
        if (!inQuotes && !inSingleQuotes && parenDepth == 0 && posixIfDepth == 0 && posixLoopDepth == 0 && posixCaseDepth == 0 && posixBraceDepth == 0 && doubleBracketDepth == 0) {
            if (p[0] == L'&' && p[1] == L'&') {
                nextOp = CHAIN_AND;
                opLen = 2;
            } else if (p[0] == L'|' && p[1] == L'|') {
                nextOp = CHAIN_OR;
                opLen = 2;
            } else if (p[0] == L';' && !(p > cmdLine && p[-1] == L'\\' && (p - 1 == cmdLine || iswspace(p[-2])))) {
                nextOp = CHAIN_SEQ;
                opLen = 1;
            } else if (p[0] == L'&') {
                /* Check if this '&' is part of redirection like >&1 or 2>&1 */
                bool isRedir = false;
                const wchar_t *back = p - 1;
                while (back >= cmdLine && iswspace(*back)) back--;
                if (back >= cmdLine && *back == L'>') {
                    isRedir = true;
                }
                if (!isRedir) {
                    const wchar_t *ahead = p + 1;
                    while (*ahead == L' ' || *ahead == L'\t') ahead++;
                    bool isTrailing = (*ahead == L'\0' || *ahead == L'\r' || *ahead == L'\n' || *ahead == L';' || *ahead == L')');
                    bool nextIsJobCtrl = false;
                    if (!isTrailing) {
                        if ((_wcsnicmp(ahead, L"jobs", 4) == 0 && (iswspace(ahead[4]) || ahead[4] == L'\0' || ahead[4] == L';' || ahead[4] == L'&')) ||
                            (_wcsnicmp(ahead, L"wait", 4) == 0 && (iswspace(ahead[4]) || ahead[4] == L'\0' || ahead[4] == L';' || ahead[4] == L'&')) ||
                            (_wcsnicmp(ahead, L"fg", 2) == 0 && (iswspace(ahead[2]) || ahead[2] == L'\0' || ahead[2] == L';' || ahead[2] == L'&')) ||
                            (_wcsnicmp(ahead, L"bg", 2) == 0 && (iswspace(ahead[2]) || ahead[2] == L'\0' || ahead[2] == L';' || ahead[2] == L'&'))) {
                            nextIsJobCtrl = true;
                        }
                    }
                    if (isTrailing || nextIsJobCtrl) {
                        nextOp = CHAIN_BG;
                    } else {
                        nextOp = CHAIN_SEQ;
                    }
                    opLen = 1;
                }
            }
        }

        if (*p == L'\0' || nextOp != CHAIN_NONE) {
            segment[si] = L'\0';
            wchar_t *trimmedSeg = TrimWhitespace(segment);
            if (*trimmedSeg != L'\0') {
                bool shouldRun = (prevOp == CHAIN_NONE || prevOp == CHAIN_SEQ || prevOp == CHAIN_BG) ||
                                 (prevOp == CHAIN_AND && g_LastExitCode == 0) ||
                                 (prevOp == CHAIN_OR && g_LastExitCode != 0);
                if (shouldRun) {
                    bool inBg = (nextOp == CHAIN_BG);
                    g_LastExitCode = ExecutePipelineSegment(trimmedSeg, inBg);
                }
            }
            if (*p == L'\0' || g_Interrupted || g_PosixLoopBreak || g_PosixLoopContinue || g_FunctionReturnRequested ||
                (g_CurrentScript && g_CurrentScript->active &&
                 (g_CurrentScript->gotoLabel[0] != L'\0' || g_CurrentScript->returnRequested))) {
                break;
            }
            if (g_LastExitCode != 0 && nextOp != CHAIN_AND && nextOp != CHAIN_OR &&
                g_CurrentScript && g_CurrentScript->active && g_CurrentScript->errexit) {
                break;
            }
            prevOp = nextOp;
            p += opLen;
            si = 0;
            continue;
        }

        if (si < MAX_CMD_LEN - 1) segment[si++] = *p;
        p++;
    }

    s_ExecDepth--;
    if (s_ExecDepth == 0) {
        CleanupProcessSubstitutions();
    }
    return g_LastExitCode;
}
