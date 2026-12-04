<img width="500" height="256" alt="image" src="https://github.com/user-attachments/assets/034147a7-dc1f-43ef-ba7e-009d9f45156c" />

# CommandCore (`cmdc`)

**CommandCore (`cmdc.exe`)** is a standalone, zero-dependency Windows command processor, coreutils toolkit, and hybrid **DOS Batch + POSIX `sh`** shell written in pure C against the native Win32 API.

It brings together familiar Windows batch workflows, a POSIX `sh` scripting engine, **220+ built-in commands**, native compression (`tar`, `zip`, `unzip`, `gzip`), hashing (`sha256`, `md5`, `crc32`), networking (`curl`, `ping`, `netstat`, `ipconfig`), a full-screen console editor (`cedit`), and enterprise filesystem safety guards—all in a single ~1.1 MB executable.

> **Clean-Room Implementation**: Written from scratch against documented Win32 APIs and public POSIX/IETF RFCs. **No source code from FreeDOS, DR-DOS, Microsoft `cmd.exe`, or ReactOS was used.**

---

## Supported Systems

CommandCore is a native x64 Win32 binary with **no external runtime dependencies** (no WSL, MSYS2, Cygwin, Python, or .NET required):

| Edition | Supported Versions |
| :--- | :--- |
| **Windows Desktop** | Windows 7, Windows 8, Windows 8.1, Windows 10, Windows 11 |
| **Windows Server** | Windows Server 2016, 2019, 2022, 2025 (**Server Core** & **Desktop Experience**) |

> Ideal for **Windows Server Core** and minimal/headless environments where a full POSIX + Windows toolkit is needed in a single portable `.exe`.

---

## Quick Start & Installation

### 1. Download & Extract
Download `CommandCore-v2.6.6-2026-windows-x64.zip` from the Releases page and extract it to a folder.

### 2. Install

**Option A: System-Wide Install (Recommended — requires Admin)**
Installs to `C:\Program Files\CommandCore`, adds `cmdc` to the machine `PATH`, and registers a Windows Terminal profile:
```cmd
install.bat
```
*(Or in PowerShell: `powershell -ExecutionPolicy Bypass -File .\install.ps1`)*

**Option B: Current-User Install (No Admin Required)**
Installs to `%LOCALAPPDATA%\Programs\CommandCore` and updates your user `PATH`:
```powershell
powershell -ExecutionPolicy Bypass -File .\install.ps1 -User
```

**Option C: Portable Use**
Run `bin\cmdc.exe` directly from any folder or USB drive—no installation needed.

### 3. Uninstall
```cmd
uninstall.bat
```
*(Or `powershell -ExecutionPolicy Bypass -File .\install.ps1 -Uninstall`)*

---

## Quick Examples

Launch the interactive shell (with Tab completion, `Ctrl+R` reverse history search, and `$K` Git branch prompt):
```cmd
cmdc
```

Run a POSIX `sh` pipeline on Windows:
```cmd
cmdc /c "sh -c 'seq 1 5 | while read -r n; do echo item:$((n * 10)); done | awk -F: \"{ sum += \$2 } END { print sum }\"'"
```

Use here-strings and `IFS` field splitting:
```cmd
cmdc /c "sh -c 'IFS=: read -r host port path <<< localhost:8080:/api/v1; echo $host -> $port ($path)'"
```

Inspect directories with NTFS allocation telemetry and JSON export:
```cmd
cmdc /c "xdir /o:-s /newer:7d --json src\modules"
```

Preview a directory mirror or secure delete safely with `/dryrun`:
```cmd
cmdc /c "filesync /e /mir /hash /dryrun .\src .\backup\src"
cmdc /c "xdel /o:dod /dryrun temp_secret.key"
```

---

## What's Included

- **Hybrid Scripting (`*.sh`, `*.bat`, `*.cmd`)**:
  - **POSIX `sh` (`sh`, `bash`, `source`)**: `if/elif/else/fi`, `case`, `for`, `while`, `until`, `[ ... ]` / `[[ ... ]]`, indexed arrays, `${VAR:-def}` parameter expansions, `$((...))` arithmetic, `<(cmd)` process substitution, `$(cmd)` command substitution, heredocs (`<<EOF`), `local`/`readonly`, `getopts`, and `trap`.
  - **Enhanced Batch**: `SETLOCAL`/`ENDLOCAL`, `SET /A`, `SET /P`, `FOR /F|/L|/R|/D`, `GOSUB`/`RETURN`, and `ON ERROR GOTO`.
- **File & Directory Tools**: `dir`/`ls`, `xdir`, `copy`/`cp`/`xcopy`, `move`/`mv`, `del`/`rm`, `xdel` (DoD 5220.22-M wipe & `/recycle`), `filesync`, `robocopy`, `tree`, `find`, `stat`, `touch`, `ln`/`mklink`, `pushd`/`popd`.
- **Text & Data Processing**: `awk`, `sed`, `grep`/`findstr` (with `/R` regex), `diff`/`fc` (with resync), `sort`, `uniq`, `cut`, `tr`, `head`, `tail`, `wc`, `nl`, `seq`, `strip`, `column`, `ts`, `json`/`jq`, `ini`, `xxd`, `strings`.
- **Archives & Crypto**: `tar` (`-cf`, `-tf`, `-xf`, `-z`), `zip`/`unzip`, `gzip`/`gunzip` (RFC 1951 DEFLATE), `sha256`, `md5`, `crc32`, `base64`, `uuidgen`, `random`.
- **Networking & System**: `curl`/`http`/`wget`, `ping`, `dns`, `testport`, `ipconfig`, `netstat`, `arp`, `ps`, `kill`, `services`, `reg`, `mem`, `vinfo`, `sudo`/`elevate`, `open`, `jobs`/`fg`/`bg`/`suspend`/`wait`/`detach`.
- **Console Tools & Safety**: Full-screen syntax-highlighted editor (`cedit`), hex debugger (`debug`), root/system-directory delete guards, NTFS reparse-point loop protection, `/dryrun`, and `CMDC_AUDIT_LOG`.

---

## Building & Testing from Source

### Prerequisites
- Windows x64 with **LLVM Clang** (with Visual Studio Build Tools / Windows SDK), **MSVC (`cl.exe`)**, or **MinGW-w64 GCC**.

### Build & Run Self-Tests
```powershell
# Build Release binary (syncs src\cmdc.c amalgamation and verifies modular sources)
.\build.bat

# Or build Debug configuration
.\build.bat debug

# Run the built-in 258-check regression & leak test suite
.\bin\cmdc.exe --selftest

# Create a distributable release archive in dist\
powershell -ExecutionPolicy Bypass -File .\tools\package_release.ps1
```

---

## Documentation

- **[User Guide](user-guide.md)** — Workflows, scripting guides, job control, and safety controls.
- **[Command Reference](command-reference.md)** — Complete syntax and flags for all 220+ built-in commands.
- **[Architecture](ARCHITECTURE.md)** — Module map, dispatch pipeline, scripting engine, and security model.
- **[Developer Guide](DEVELOPER.md)** — Building, adding modules, testing, fuzzing, and release packaging.
- **[Changelog](changelog.txt)** — Version history and release notes.

---

## Repository Layout

```text
CommandCore/
├── bin/cmdc.exe                    # Compiled standalone executable
├── dist/                           # Packaged release archives (.zip)
├── src/
│   ├── cmdc.c                      # Auto-generated single-file amalgamation
│   └── modules/                    # Modular C sources & headers
│       ├── cmdc_core.h             # Core constants, structs & prototypes
│       ├── cmdc_core_utils.c/.h    # Tokenization, path normalization & UTF-8 helpers
│       ├── cmdc_ansi_fallback.c/.h # VT100/ANSI console & Win32 fallback
│       ├── cmdc_deflate.c/.h       # RFC 1951 DEFLATE compressor/decompressor & CRC-32
│       ├── cmdc_crypto.c/.h        # SHA-256, MD5, CRC-32, Base64, UUIDv4
│       ├── cmdc_archive.c/.h       # TAR, ZIP/UNZIP, GZIP & path traversal guards
│       ├── cmdc_fs_ops.c/.h        # Filesystem ops, xdir, xdel, filesync, robocopy
│       ├── cmdc_text_filters.c/.h  # awk, sed, grep/findstr, sort, diff, json/jq
│       ├── cmdc_sys_net.c/.h       # Process/service/reg tools, Winsock, job control
│       ├── cmdc_http.c             # WinINet HTTP/HTTPS client (curl)
│       ├── cmdc_script_engine.c/.h # Batch & POSIX sh engine, arrays, math, functions
│       ├── cmdc_cedit.c/.h         # TUI editor, REPL line editor & tab completion
│       ├── cmdc_dispatcher.c/.h    # Command router, redirection, pipelines
│       ├── cmdc_selftest.c/.h      # Built-in --selftest regression & leak suite
│       └── cmdc_main.c             # Entry point & REPL loop
├── tests/                          # Parser fuzz harness (fuzz_parsers.c)
├── tools/                          # Amalgamation & release packaging scripts
├── ARCHITECTURE.md
├── DEVELOPER.md
├── command-reference.md
├── user-guide.md
├── changelog.txt
├── build.bat / build.ps1
└── LICENSE
```

---

## Provenance & License

- **Clean-Room Engineering**: Developed independently against Microsoft Win32 API documentation, POSIX.1-2017, and public IETF RFCs (81% human-written, 19% AI-assisted).
- **License**: Copyright (c) 2026, PC/OpenSystems LLC and CommandCore Contributors. Governed by a BSD-style license—see [LICENSE](LICENSE).
