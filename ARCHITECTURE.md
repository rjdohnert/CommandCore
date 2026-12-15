# CommandCore (`cmdc`) Architecture

CommandCore is a standalone Windows command processor and POSIX-hybrid shell written in C (`UNICODE` / `wchar_t`) with no external runtime dependencies beyond standard Win32 and CRT libraries.

---

## 1. Source Organization & Amalgamation

The codebase is authored as modular `.c`/`.h` pairs under `src/modules/` and amalgamated into a single-file distribution (`src/cmdc.c`) by `tools/amalgamate.ps1` (similar to SQLite's amalgamation).

| Module | Responsibility |
| :--- | :--- |
| `cmdc_core.h` | Core constants (`CMDC_VERSION`, `MAX_CMD_LEN = 8192`, `MAX_PATH_LEN = 4096`, `MAX_PIPE_STAGES = 32`, `MAX_JOBS = 64`), `ScriptContext`, `AliasEntry`, `SetlocalFrame`, `JobEntry`, and global state declarations. |
| `cmdc_core_utils.c/.h` | String trimming, quote-aware tokenization (`ReadTokenEx`), integer/path parsing, wildcard matching, `CmdcStringBuilder`, POSIX-to-Win32 path normalization (`NormalizePosixPath`), and UTF-8 ↔ UTF-16 helpers. |
| `cmdc_ansi_fallback.c/.h` | Virtual Terminal (`ENABLE_VIRTUAL_TERMINAL_PROCESSING`) initialization, ANSI SGR escape parsing/stripping, legacy `SetConsoleTextAttribute` fallback, and `cursor` builtin. |
| `cmdc_deflate.c/.h` | Standalone RFC 1951 deflate decompressor (`CmdcDeflateDecompress`), fixed-Huffman + LZ77 deflate compressor (`CmdcDeflateCompress`), GZIP/ZIP stream helpers, and IEEE 802.3 CRC-32 (`CmdcCrc32`). |
| `cmdc_crypto.c/.h` | RFC 1321 MD5 (`md5`), FIPS 180-4 SHA-256 (`sha256`), `crc32`, RFC 4648 `base64`, and `BCryptGenRandom`-seeded `uuidgen` / `random`. |
| `cmdc_archive.c/.h` | Path-traversal-hardened `tar` (USTAR), `zip`/`unzip` (stored + deflated), and `gzip`/`gunzip` engines (`IsPathSafeForExtraction`, `maxExtractBytes` limits). |
| `cmdc_fs_ops.c/.h` | Core filesystem built-ins (`dir`, `ls`, `cd`, `copy`, `move`, `del`, `md`, `rd`, `ren`, `tree`, `df`, `du`, `touch`, `ln`, `chmod`, `stat`, etc.). |
| `cmdc_fs_advanced.c/.h` | Advanced filesystem & search utilities (`robocopy`, `filesync`, `xdir`, `xdel`, `where`, `find`, `deltree`, `replace`, `vinfo`, `subst`, `truename`). |
| `cmdc_text_filters.c/.h` | Stream/text utilities (`type`, `cat`, `head`, `tail`, `findstr`, `grep`, `wc`, `sort`, `uniq`, `cut`, `tr`, `tee`, `diff`/`cmp`, `xxd`, `strings`, `sed`, `seq`, `nl`, `rev`, `printf`, `dos2unix`/`unix2dos`, `split`, `more`, `strip`, `awk`, `column`, `ts`, `envsubst`). |
| `cmdc_sys_net.c/.h` | System, process, job-control, and network utilities (`ps`, `kill`, `whoami`, `sysinfo`, `mem`, `dns`, `ipconfig`, `ping`, `netstat`, `arp`, `reg`, `services`, `json`, `ini`, `jobs`, `fg`, `bg`, `suspend`, `wait`, `detach`, `debug`, `sudo`, `open`). |
| `cmdc_http.c` | Dynamic WinINet-based HTTP/HTTPS `curl` client (`Builtin_Http`), supporting custom headers, POST bodies, cookies, SOCKS/HTTP proxies, and redirect resolution. |
| `cmdc_script_engine.c/.h` | Dual Batch/POSIX variable & arithmetic expansion (`ExpandDualVariables`), script execution (`ExecuteScript`, `ExecuteScriptFromMemory`), `for`/`while`/`until`/`if`/`case`, shell functions, `local`/`readonly` scoping, heredocs, and `<(...)` process substitution. |
| `cmdc_cedit.c/.h` | Interactive line editor (`ReadInteractiveLine`, tab completion, reverse-i-search, `RenderShellPrompt` with Git branch support) and full-screen syntax-highlighted terminal editor (`Builtin_Cedit`). |
| `cmdc_dispatcher.c/.h` | Command chaining (`;`, `&`, `&&`, `||`), pipeline orchestration (`ExecutePipelineSegment`), I/O redirection (`ExecuteSingleWithRedirection`), alias/builtin dispatch, and Win32 external process spawning (`SpawnExternalProcessEx`). |
| `cmdc_selftest.c/.h` | Built-in regression test runner (`--selftest`) covering unit helpers, command execution, process substitution DACLs, security checks, and a 5,000-iteration heap/handle leak check. |
| `cmdc_main.c` | Process entry point (`wmain`), CRT invalid-parameter/purecall handlers, DLL search-order hardening, CLI switch parsing (`/c`, `/k`, `/q`, `/d`, `/v:on|off`, `--selftest`, `--register-*`), startup `.cmdcrc`, and interactive REPL. |

---

## 2. Command Execution & Dispatch Pipeline

```
  wmain (REPL / /c / script)
     │
     ▼
  ExecuteCommand()              ── splits ';', '&&', '||', '&' (spawns BgJobThreadProc on '&')
     │
     ▼
  ExecutePipelineSegment()      ── splits '|'; spawns staged child processes with Win32 pipes
     │                             (supports backgrounding via JobsAdd)
     ▼
  ExecuteSingleWithRedirection() ── expands variables (ExpandDualVariables), parses <, >, >>, 2>, <<<,
     │                             acquires s_RedirLock around _dup/_dup2, restores handles
     ▼
  DispatchCommandInternalEx()   ── strips BOM/'@', expands aliases, dispatches built-ins,
                                   shell functions, drive switches, or SpawnExternalProcessEx()
```

### External Process Spawning
- `SpawnExternalProcessEx` resolves executables via `SearchPathW` (`.exe`, `.cmd`, `.bat`) without invoking `cmd.exe`, and uses `STARTUPINFOEXW` with `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` so only the intended `stdin`/`stdout`/`stderr` handles are inherited.

---

## 3. Script & Expansion Engine

- **Dual-Mode Expansion (`ExpandDualVariables`)**:
  - Batch syntax: `%VAR%`, `%VAR:a=b%`, `%VAR:~off,len%`, and delayed `!VAR!` when `/v:on` or `setlocal EnableDelayedExpansion` is active.
  - POSIX syntax: `$VAR`, `${VAR:-def}`, `${VAR:=def}`, `${VAR:+alt}`, `${VAR/pat/rep}`, `${#VAR}`, `$((...))` arithmetic, `` `cmd` `` / `$(cmd)` command substitution, and `<(cmd)` process substitution.
- **Process Substitution (`<(cmd)`)**:
  - Captures subcommand output, creates an overlapped Win32 named pipe (`\\.\pipe\cmdc_procsub_<pid>_<seq>`), and streams the buffer from `ProcSubServerThread` until consumed or cleaned up by `CleanupProcessSubstitutions`.

---

## 4. Concurrency & Security Model

- **DLL & Search Path Hardening**: `wmain` calls `SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)` and `SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT)` at startup.
- **CRT Resilience**: `_set_invalid_parameter_handler` and `_set_purecall_handler` prevent process aborts on malformed user input while returning errors cleanly.
- **Thread Safety**:
  - `g_Jobs` is protected by `JobsLock()` / `JobsUnlock()` across job creation, status polling, `jobs`, `fg`, `bg`, `suspend`, `wait`, and cleanup.
  - Process-wide `_dup2` redirections are serialized by `s_RedirLock` (`CRITICAL_SECTION`).
  - Recursion guards (`s_DispatchDepth`, `s_ExecDepth`, `s_ExpandDepth`) use `__declspec(thread)` storage so background job threads maintain independent call-depth budgets.
- **Filesystem & Archive Safety**:
  - `IsPathSafeForExtraction` blocks absolute/UNC paths, `..` traversal, `:`, and DOS reserved device names (`CON`, `PRN`, `AUX`, `NUL`, `COM1`-`COM9`, `LPT1`-`LPT9`) during `tar` and `unzip` extraction.
  - `tar`, `unzip`, and `CmdcDeflateDecompress` enforce per-entry and cumulative extraction size caps.
