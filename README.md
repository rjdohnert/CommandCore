# CommandCore (`cmdc`)

**CommandCore (`cmdc.exe`)** is a high-performance, zero-dependency Windows command processor, coreutils suite, and hybrid **DOS Batch + POSIX `sh`** shell written in pure C against the native Win32 API.

It unifies classic batch command compatibility with a rich POSIX `sh` scripting engine, **220+ built-in commands**, native archive & compression engines (`tar`, `zip`, `unzip`, `gzip`), cryptographic hashing (`sha256`, `md5`, `crc32`), networking & system diagnostics (`curl`, `ping`, `netstat`, `ipconfig`, `vinfo`), an interactive TUI text editor (`cedit`), a hex machine debugger (`debug`), and enterprise filesystem safety guards—all compiled into a single standalone executable (~940 KB) with **zero external runtime dependencies**.

> **Clean-Room Implementation & Provenance**: CommandCore is an original, clean-room implementation written from scratch against documented Win32 APIs and public POSIX/IETF RFC specifications. **No source code from FreeDOS, DR-DOS, Microsoft `cmd.exe`, or ReactOS was used.** AI-assisted development contributed to **19%** of the overall code written.

---

## Key Highlights

- **100% Clean-Room Win32 C Codebase**: Authored from the ground up with zero third-party or legacy OS source code (no FreeDOS, DR-DOS, `cmd.exe`, or ReactOS code; 81% human-written, 19% AI-contributed).
- **Zero External Dependencies**: Links exclusively against standard Windows system DLLs (`kernel32`, `user32`, `advapi32`, `shell32`, `ws2_32`, `wininet`). Requires no WSL, MSYS2, Cygwin, Python, or .NET runtime.
- **Dual Modular + Amalgamation Architecture**:
  - Maintain clean, domain-isolated C modules under `src/modules/*.c` and `src/modules/*.h`.
  - Automatically generates a SQLite-style single-file C amalgamation (`src/cmdc.c`) that compiles into `cmdc.exe` with a single `clang`, `gcc`, or `cl.exe` command.
- **220+ Native Built-in Commands**:
  - **Extended File & Directory Management**: `open`/`explore` (default app/Explorer launcher), `xdir` (physical allocation/slack telemetry, symlink target resolution, age filters, `--json`/`--csv` export), `xdel` (DoD 5220.22-M 3-pass shredding, `/recycle`, junction guards, age/wildcard exclusions), `filesync` (bidirectional/mirror directory sync with SHA-256 verification), `robocopy`, `dir`/`ls`, `copy`/`cp`/`xcopy`, `move`/`mv`, `del`/`rm`, `delq`/`eraq`, `deltree`, `rendir`, `replace`, `tree` (`-L`, `-I`), `find`, `stat`, `attrib`/`chmod`, `ln`/`mklink`, `subst`, `truename`, `touch`, `truncate`, `split`, `pushd`, `popd`, `dirs`.
  - **Text, Data & Stream Processing**: `column` (`-t`, `-s` aligned table formatter), `ts` (real-time stream timestamp filter), `envsubst` (environment variable template expander), `awk` (`-F`, `-v`, `BEGIN`/`END`, `$1..$NF`, `printf`), `sed` (stream and in-place `-i[.bak]` editing), `findstr`/`grep`, `json`/`jq`, `ini`, `type`/`cat`, `comp`, `diff`/`filecomp`/`fc`/`cmp`, `wc`, `sort` (`/+n`, `/O`, `-u`, `-n`, `-r`), `uniq`, `cut`, `tr`, `tee`, `strip`/`trim`, `head`, `tail`, `nl`, `rev`, `dos2unix`, `unix2dos`, `more`/`less`, `strings`, `xxd`/`hexdump`, `xargs`, `printf`, `seq`.
  - **Archives & Compression**: Native RFC 1951 DEFLATE compressor/decompressor with archive-bomb and path-traversal guards, POSIX `ustar` `tar` (`-cf`, `-tf`, `-xf`, `-z`), `zip` (`-r`), `unzip` (`-l`, `-d`, `-n`), and `gzip`/`gunzip`.
  - **Cryptography, Checksums & Encoding**: FIPS 180-4 `sha256` (`checksum`), RFC 1321 `md5`, IEEE 802.3 `crc32`, RFC 4648 `base64`, RFC 4122 v4 `uuidgen`, `random`.
  - **Networking, Hardware & System Telemetry**: `sudo`/`elevate` (UAC privilege escalation), `curl`/`http`/`wget`/`fetch`, `ping`, `dns`/`nslookup`/`resolve`, `testport`/`nc`, `ipconfig`/`ifconfig`, `netstat`, `arp`, `ps`/`tasklist`, `kill`/`taskkill`, `services`/`sc`, `reg`, `vinfo` (NTFS volume geometry & cluster telemetry), `mem`, `mode`, `sysinfo`/`free`/`uptime`, `df`/`drives`, `du`, `osver`, `whoami`, `hostname`.
  - **Job Control & Background Daemons**: Trailing `&` background operator, `jobs`, `fg`, `bg`, `wait`, `detach` (autonomous background daemons detached from console), `timer` (10 high-precision QPC stopwatches), and `msgbox` (native Win32 GUI dialogs).
  - **Interactive TUI Editor (`cedit`) & Machine Debugger (`debug`)**: Full-screen console text editor with syntax/line status bar and `Ctrl+S` save, plus a classic hex memory inspector and file patcher (`d`, `e`, `f`, `s`, `r`, `w`, `q`).
- **Enterprise Destructive-Operation Safety & Audit Logging**:
  - **Root & System Guards**: Prevents accidental mass deletion or truncation of drive roots (`C:\`, `C:\*.*`, `\\?\C:\*.*`, `C:*.*`, `C:\**`) and critical Windows directories (`C:\Windows`, `C:\Program Files`, `C:\Users`).
  - **NTFS Junction & Symlink Loop Protection**: Never recurses destructively into `FILE_ATTRIBUTE_REPARSE_POINT` targets during `del /s`, `deltree`, `xdel`, `robocopy`, or `filesync`.
  - **Dry-Run, No-Clobber & Recycle Bin**: Supports `/dryrun` (`--dry-run`), interactive `confirm`/`cancel` verification for bulk operations, `-n` / `/-y` overwrite protection, `/recycle` soft-deletion, and structured operation logging via `CMDC_AUDIT_LOG`.

---

## Hybrid Scripting Engine (`*.sh`, `*.bat`, `*.cmd`)

### 1. Native POSIX `sh` / `bash` Runner (`sh`, `bash`, `.`, `source`)
Run `.sh` scripts and `sh -c "..."` one-liners directly on Windows without external Unix layers:
- **Compound Control Flow**: `if / elif / else / fi`, `case ... in ... esac` (multi-pattern `|`, wildcards, nesting), `for v in ...; do ... done`, C-style arithmetic `for (( i=0; i<N; i++ )); do ... done`, `while` / `until`, multi-level `break [N]` and `continue [N]`, piped compound loops (`cmd | while read -r line; do ...; done`), and `{ cmd1; cmd2; }` brace groups.
- **Extended Test & Conditional Expressions**: `test`, `[ ... ]`, and `[[ ... ]]` with `-e`, `-f`, `-d`, `-s`, `-r`, `-w`, `-x`, `-L`, `-z`, `-n`, numeric comparisons (`-eq`..`-ge`), file age & identity (`-nt`, `-ot`, `-ef`), glob matching (`==`, `!=`), regex/substring matching (`=~`), and `&&` / `||` short-circuiting.
- **Variables, Indexed Arrays & Parameter Expansion**:
  - Expansions: `${VAR:-default}`, `${VAR:=default}`, `${VAR:+alt}`, `${VAR:?err}`, `${#VAR}`, prefix/suffix pattern trimming (`#`, `##`, `%`, `%%`), and substring slicing (`${VAR:offset:length}`).
  - Indexed Arrays: `arr=(alpha beta gamma)`, `arr[1]=val`, `${arr[i]}`, `${arr[@]}`, `${arr[*]}`, and `${#arr[@]}`.
  - Scoping & Immutability: `local` function variables, `readonly` constants, `export`, `unset`, and inline prefix environment assignments (`IFS=: read -r k v`).
- **64-Bit Integer & Floating-Point Arithmetic**: `$(( ... ))`, standalone `(( ... ))`, `let`, `expr`, and `calc`/`bc` supporting ternary `cond ? a : b`, compound assignments (`+=`, `-=`, `*=`, `/=`, `%=`), `++`/`--`, bitwise/logical operators, and math functions (`sqrt`, `sin`, `cos`, `log`, `pow`).
- **POSIX Built-Ins & Redirection**: Process substitution `<(cmd)` via Win32 named pipes (`\\.\pipe\cmdc_procsub_*`), `eval`, `getopts` (`OPTIND`/`OPTARG`), `mktemp` (`-d`, `-p`, `-t`, `XXXXXX`), enhanced `read` (`-r`, `-p`, `-n`, `-d`, `-s`, `$IFS` field splitting), `trap` (`EXIT`, `INT`, `ERR`), `set -e` / `-x` / `-u` (`nounset`) / `-o pipefail`, here-docs (`<< EOF`, `<<- EOF`, `<< 'EOF'`), here-strings (`<<<`), `2>&1` / `1>&2`, and automatic Windows path shims for `/dev/null`, `/tmp`, `$HOME`, and `$USER`.

### 2. Enhanced DOS Batch Engine (`*.bat`, `*.cmd`)
- Full support for `SETLOCAL` / `ENDLOCAL` (`EnableDelayedExpansion`), `SET /A` and `SET /P`, `%VAR%` and `!VAR!` expansion, `%~dpnx0` / `%~z1` / `%~t1` path modifiers, `IF [/I] [NOT]`, and `FOR [/L | /F | /R | /D]` (`usebackq`, `tokens=`, `delims=`, `skip=`, `eol=`).
- Structured in-process subroutines via `GOSUB :label` and `RETURN [code]`, automated runtime error trapping via `ON ERROR GOTO :label`, signal/exit cleanup via `TRAP`, `SHIFT /n`, and caret `^` multi-line continuations.

---

## Quick Start & Installation

### Prebuilt Release Package
Download `CommandCore-v2.6.6-2026-windows-x64.zip` from the Releases page, extract it, and run either installer:

#### Option 1: System-Wide Installation (Recommended)
Installs to `C:\Program Files\CommandCore`, registers `cmdc` in machine `PATH`, installs the `commandcore.png` application icon, and automatically registers a Windows Terminal profile fragment:
```cmd
install.bat
```
*(Or from an elevated PowerShell prompt: `powershell -ExecutionPolicy Bypass -File .\install.ps1`)*

#### Option 2: Current-User Installation (No Admin Required)
Installs to `%LOCALAPPDATA%\Programs\CommandCore`, updates user `PATH`, copies the icon, and configures user-level Windows Terminal profile integration:
```powershell
powershell -ExecutionPolicy Bypass -File .\install.ps1 -User
```

#### Windows Terminal Profile Integration
The installer automatically registers a Windows Terminal profile fragment using the high-resolution `commandcore.png` icon. To configure a profile manually in Windows Terminal `settings.json`:
```json
{
  "name": "CommandCore",
  "commandline": "\"%ProgramFiles%\\CommandCore\\cmdc.exe\"",
  "icon": "%ProgramFiles%\\CommandCore\\commandcore.png",
  "startingDirectory": "%USERPROFILE%"
}
```

#### Uninstallation
```cmd
uninstall.bat
```
*(Or `powershell -ExecutionPolicy Bypass -File .\install.ps1 -Uninstall`)*

---

## Building from Source

### Using `build.bat` or `build.ps1`
`build.ps1` automatically synchronizes the single-file amalgamation (`src/cmdc.c`), detects `clang`, `cl` (MSVC), or `gcc`, and verifies both amalgamated and modular builds with zero warnings:

```powershell
# Default Release build (amalgamation + modular verification -> bin\cmdc.exe)
.\build.bat

# Build modular sources only
.\build.bat modular

# Build Debug configuration with symbols
.\build.bat debug

# Package distributable release archive into dist\
powershell -ExecutionPolicy Bypass -File .\tools\package_release.ps1
```

### Direct Single-File Compilation
Because `src/cmdc.c` is completely self-contained, you can compile `cmdc.exe` anywhere with a single compiler invocation:

```powershell
# LLVM Clang / MinGW GCC
clang -O2 -Wall -Wextra -municode src/cmdc.c -o bin/cmdc.exe -lws2_32 -lwininet -ladvapi32 -luser32 -lshell32

# Microsoft Visual C++ (cl.exe)
cl /O2 /W4 /utf-8 src\cmdc.c /Fe:bin\cmdc.exe
```

---

## Usage Examples

```powershell
# Launch interactive shell (supports Tab completion, Ctrl+R reverse history search, and $K Git branch prompt)
cmdc

# Execute a POSIX sh pipeline with compound loops, arrays, and awk
cmdc /c "sh -c 'seq 1 5 | while read -r n; do echo item:$((n * 10)); done | awk -F: \"{ sum += \$2 } END { print sum }\"'"

# Parse colon-delimited records with inline IFS and here-strings
cmdc /c "sh -c 'IFS=: read -r host port path <<< localhost:8080:/api/v1; echo $host -> $port ($path)'"

# Extended directory inspection with physical NTFS allocation telemetry & JSON export
cmdc /c "xdir /o:-s /newer:7d --json src\modules"

# Synchronize directories with SHA-256 verification and dry-run preview
cmdc /c "filesync /e /mir /hash /dryrun .\src .\backup\src"

# Secure 3-pass DoD 5220.22-M file shredding with dry-run preview
cmdc /c "xdel /o:dod /dryrun temp_secret.key"
```

---

## Repository Layout

```text
CommandCore/
├── bin/
│   └── cmdc.exe                    # Compiled standalone executable
├── dist/
│   └── CommandCore-*.zip           # Packaged release distribution archive
├── src/
│   ├── cmdc.c                      # Auto-generated single-file C amalgamation
│   └── modules/                    # Modular C source & header files
│       ├── cmdc_core.h             # Core limits, state structures & shared prototypes
│       ├── cmdc_core_utils.c/.h    # Tokenization, wildcard matching & path normalization
│       ├── cmdc_ansi_fallback.c/.h # VT100/ANSI console detection & Win32 fallback
│       ├── cmdc_deflate.c/.h       # RFC 1951 DEFLATE compressor/decompressor & CRC-32
│       ├── cmdc_crypto.c/.h        # SHA-256, MD5, CRC-32, Base64, UUIDv4 & PRNG
│       ├── cmdc_archive.c/.h       # TAR, ZIP, UNZIP, GZIP & path traversal guards
│       ├── cmdc_fs_ops.c/.h        # Filesystem ops, xdir, xdel, filesync & safety guards
│       ├── cmdc_text_filters.c/.h  # awk, sed, grep/findstr, sort, diff, json/jq, ini
│       ├── cmdc_sys_net.c/.h       # Process/service/reg tools, HTTP/Winsock, read, mktemp, debug
│       ├── cmdc_script_engine.c/.h # Batch & POSIX sh engine, arrays, math, loops & functions
│       ├── cmdc_cedit.c/.h         # Interactive TUI editor, REPL line editor & tab completion
│       ├── cmdc_dispatcher.c/.h    # Built-in router, redirection, pipelines & job control
│       └── cmdc_main.c             # Entry point, CLI flag parser & interactive REPL loop
├── tests/
│   └── run_tests.ps1               # 148-suite automated regression test runner
├── tools/
│   ├── amalgamate.ps1 / .bat       # Generates src/cmdc.c from src/modules/*
│   ├── package_release.ps1         # Builds and packages release zip archive
│   └── audit_resources.ps1         # Static memory/handle balance audit utility
├── command-reference.md            # Complete reference for all 220+ built-in commands
├── commandcore.png                 # Official CommandCore icon (Windows Terminal & UI)
├── user-guide.md                   # Architecture, workflows, scripting & administration guide
├── changelog.txt                   # Detailed release changelog
├── build.ps1 / build.bat           # Automated build scripts
└── LICENSE                         # BSD-style license
```

---

## Documentation & Testing

- **[Command Reference](command-reference.md)**: Complete syntax, flags, and examples for all 220+ built-in commands.
- **[User Guide](user-guide.md)**: Interactive shell ergonomics, pipeline mechanics, job control, POSIX `sh` & Batch scripting guides, and enterprise safety controls.
- **[Changelog](changelog.txt)**: Full history of features, security hardening, and bug fixes.

Run the full 148-test automated regression suite via PowerShell:
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\run_tests.ps1
```

---

## Clean-Room Implementation & Provenance

- **Clean-Room Engineering**: CommandCore (`cmdc`) is an independent, clean-room implementation developed against official Microsoft Win32 API documentation, POSIX.1-2017 shell specifications, and public IETF RFCs (RFC 1951 DEFLATE, RFC 1952 GZIP, RFC 1321 MD5, FIPS 180-4 SHA-256, IEEE 802.3 CRC-32, RFC 4122 UUID, RFC 4648 Base64). **No source code from FreeDOS, DR-DOS, Microsoft `cmd.exe`, or ReactOS was used.**
- **AI Contribution Disclosure**: AI-assisted coding tools contributed to **19%** of the overall code written across the project; the remaining **81%** was authored directly by the engineering team.

---

## License

Copyright (c) 2026, PC/OpenSystems LLC and CommandCore Contributors. Governed by a BSD-style license—see [LICENSE](LICENSE) for details.
