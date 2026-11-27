# CommandCore (`cmdc`) User Guide

**CommandCore (`cmdc.exe`)** is a lightweight, zero-dependency command interpreter and hybrid Windows Batch / POSIX shell written in standard C for the Win32 API. It unifies the familiar syntax of `cmd.exe` with POSIX shell ergonomics, native archive handling, cryptography, networking diagnostics, background job control, and an in-terminal text editor—all packaged in a standalone ~470 KB binary.

---

## Table of Contents

1. [Architecture & Philosophy](#1-architecture--philosophy)
2. [Installation & Getting Started](#2-installation--getting-started)
3. [Interactive Shell Features](#3-interactive-shell-features)
4. [Operators, Redirection & Pipelines](#4-operators-redirection--pipelines)
5. [Job Control & Multitasking](#5-job-control--multitasking)
6. [DOS Batch Scripting Guide](#6-dos-batch-scripting-guide)
7. [POSIX Shell Scripting Guide](#7-posix-shell-scripting-guide)
8. [Built-in Text Editor (`cedit`)](#8-built-in-text-editor-cedit)
9. [Configuration & Startup Script (`.cmdcrc`)](#9-configuration--startup-script-cmdcrc)
10. [Building from Source & Amalgamation](#10-building-from-source--amalgamation)

---

## 1. Architecture & Philosophy

Traditional Windows systems often require installing separate environments (such as Git Bash, Cygwin, MSYS2, or bulky scripting runtimes) just to perform basic tasks like hashing a file (`sha256sum`), creating tarballs (`tar`), transferring files over HTTP (`curl`), or editing configuration files in the terminal (`nano`).

CommandCore solves this by embedding modern systems utilities directly into the shell binary:

- **Zero External Dependencies**: Links exclusively against core Windows system DLLs (`kernel32`, `user32`, `advapi32`, `shell32`, `ws2_32`, `wininet`). It runs out-of-the-box on clean Windows 7/10/11 and Windows Server installations without installing any runtimes.
- **Dual Modular + Amalgamation Source**:
  - Developers work with domain-focused modules in `src/modules/` (`cmdc_crypto.c`, `cmdc_archive.c`, `cmdc_sys_net.c`, etc.).
  - A build script automatically generates a SQLite-style single-file amalgamation (`src/cmdc.c`) allowing instant one-command compilation with any C99+ compiler.
- **Hybrid Script Execution**: Seamlessly executes Windows Batch scripts (`*.bat`, `*.cmd`) with DOS semantics and POSIX shell scripts (`*.sh`) with Unix semantics in the same shell host.

---

## 2. Installation & Getting Started

### System-Wide Installation

CommandCore provides an automated installer script in `bin/` that installs `cmdc` system-wide for all users and permanently configures the machine `PATH`:

```cmd
# Run from Command Prompt or PowerShell (auto-requests elevation if needed):
.\bin\install.bat

# Or directly via PowerShell:
powershell -ExecutionPolicy Bypass -File .\bin\install.ps1
```

The installer:
1. Copies `cmdc.exe`, documentation, and `commandcore.png` into `%ProgramFiles%\CommandCore` (or `%LOCALAPPDATA%\Programs\CommandCore` with `-User`).
2. Registers `%ProgramFiles%\CommandCore` in the machine-wide `PATH` (`[EnvironmentVariableTarget]::Machine`).
3. Registers a Windows Terminal profile fragment with the `commandcore.png` icon for seamless auto-discovery.
4. Broadcasts a Win32 `WM_SETTINGCHANGE` message on `Environment` so all newly opened console sessions instantly have `cmdc` available without requiring a system reboot.
5. Verifies the installation with `cmdc /c ver`.

To remove the installation:
```cmd
.\bin\uninstall.bat
# or: powershell -ExecutionPolicy Bypass -File .\bin\install.ps1 -Uninstall
```

### Windows Terminal Profile Configuration

CommandCore integrates natively into **Windows Terminal**. The installer automatically registers a fragment extension so "CommandCore" appears with its dedicated icon in your Windows Terminal profile list.

If you prefer to configure your profile manually within Windows Terminal (`settings.json` under `profiles.list`):

```json
{
  "name": "CommandCore",
  "commandline": "\"%ProgramFiles%\\CommandCore\\cmdc.exe\"",
  "icon": "%ProgramFiles%\\CommandCore\\commandcore.png",
  "startingDirectory": "%USERPROFILE%"
}
```

If installed per-user (`-User`):

```json
{
  "name": "CommandCore",
  "commandline": "\"%LOCALAPPDATA%\\Programs\\CommandCore\\cmdc.exe\"",
  "icon": "%LOCALAPPDATA%\\Programs\\CommandCore\\commandcore.png",
  "startingDirectory": "%USERPROFILE%"
}
```

### Launching CommandCore

Once installed, simply run `cmdc` from any Command Prompt, PowerShell, or Windows Terminal profile. You can also run the local build directly:

```powershell
# Interactive REPL mode
cmdc
# Or from local repository:
.\bin\cmdc.exe
```

### Command-Line Arguments

CommandCore supports standard Windows command-processor flags:

| Parameter | Description |
| :--- | :--- |
| `/c <command>` | Executes the specified command or pipeline and terminates immediately. |
| `/k <command>` | Executes the specified command and remains in the interactive shell session. |
| `/q` | Quiet mode: suppresses version banner and sets `echo off`. |
| `/d` | Disables execution of the auto-run profile (`%USERPROFILE%\.cmdcrc`). |
| `/v:on` / `/v:off` | Enables or disables delayed variable expansion (`!VAR!`). |
| `/e:on` / `/e:off` | Enables or disables command extensions (enabled by default). |
| `<script.bat\|sh> [args]` | Runs a batch script or shell script with arguments and exits with its return code. |

#### Examples

```powershell
# Run a pipeline and return exit code
cmdc.exe /c "echo Production Ready | tr a-z A-Z | rev"

# Run a batch script with parameters
cmdc.exe deploy.bat --stage production --verbose

# Run a POSIX shell script
cmdc.exe backup.sh /var/data
```

---

## 3. Interactive Shell Features

### Keyboard Navigation & Line Editing

CommandCore includes a full-featured readline-style command editor:

- **Left / Right Arrows**: Move cursor character by character.
- **Ctrl + Left / Ctrl + Right**: Jump backward or forward by word.
- **Home / End**: Jump to beginning or end of line.
- **Backspace / Delete**: Delete character before or at cursor.
- **Ctrl + C**: Cancel the current command line and print a fresh prompt.

### Command History & Reverse Search

- **Up / Down Arrows**: Navigate backward and forward through previous commands.
- **Ctrl + R**: Interactive reverse incremental search (`reverse-i-search`). Type characters to instantly match and recall commands; press `Ctrl + R` again to cycle through earlier matches, and press `Enter` to run.
- **`history` Command**: View indexed session history.
  - `history <n>`: Show only the last `n` entries (e.g., `history 10`).
  - `history -c`: Clear all command history from memory and disk.
  - `history -d <index>`: Delete a specific entry by its index number.
- **Credential Protection**: Sensitive environment variables containing tokens, secrets, or passwords (e.g., `set API_KEY=...`) are automatically redacted to `***` before writing to `%USERPROFILE%\.cmdc_history`.
- **History Storage**: History automatically persists between sessions in `%USERPROFILE%\.cmdc_history`.

### Smart Tab Completion

Pressing `Tab` dynamically autocompletes:
1. Built-in command verbs (`dir`, `grep`, `sha256`, `curl`, `cedit`, etc.).
2. Executable programs on `PATH`.
3. Local file and directory paths (directories automatically append a trailing slash).

### Adaptive Console Colors

- Modern consoles (Windows Terminal, Windows 10/11 conhost) render full 24-bit / ANSI VT100 escape sequences.
- Legacy consoles (Windows 7/8) automatically translate ANSI sequences to Win32 `SetConsoleTextAttribute` calls.
- When output is redirected to files or pipes, ANSI color codes are automatically stripped to guarantee clean plaintext logs.

### Network & Disk File Synchronization (`filesync`)

CommandCore includes `filesync`, a native file and directory synchronization tool inspired by `rsync`. It operates seamlessly across local drives and Windows network shares (`\\server\share\...`) with post-transfer verification:

```cmd
# Synchronize a directory to a network share with update mode and verification:
filesync C:\Projects \\nas\backups\Projects /s /u /c

# Mirror source to destination, deleting extraneous files on target:
filesync D:\Data E:\Data_Mirror /s /d /c /v

# Simulate a synchronization without copying files (dry-run):
filesync C:\App D:\Backup\App /s /n
```

Key features:
- **Fast Delta Detection (`/u`)**: Compares timestamp and size, transferring only modified or new files.
- **Data Integrity Verification (`/c`)**: Automatically reads back copied data and verifies byte-level integrity against the source.
- **Network UNC Ready**: Fully compatible with SMB/CIFS network paths (`\\server\share`).
- **Mirror Pruning (`/d` / `--delete`)**: Deletes orphaned files and folders on the destination that have been removed from source.
- **Safety Backups (`/b`)**: Automatically renames destination files to `.bak` prior to overwriting.

### Extended Directory Telemetry & Deletion (`xdir` and `xdel`)

CommandCore provides powerful extended directory browsing (`xdir`) and deletion (`xdel`) utilities designed for system administration, forensic cleanup, and automated workflows.

#### Advanced Storage Telemetry & Structured Export (`xdir`)
Unlike standard directory listings, `xdir` provides direct NTFS storage telemetry using `GetCompressedFileSizeW` to show actual allocated disk footprint alongside logical byte counts:

```cmd
# Inspect filesystem slack waste, human-readable sizes, sorted by disk footprint:
xdir C:\Projects /t /h /o:s

# Export directory metadata to valid JSON for automation or auditing:
xdir --json C:\Projects > inventory.json

# Export directory report to CSV excluding temporary and build files:
xdir --csv C:\Projects /exclude:*.obj;*.pdb;*.tmp > report.csv

# Find files modified within the past 24 hours:
xdir /newer:24h C:\Logs
```

#### Multi-Pass Secure Wiping, Confirmation & Dry-Run Safety (`xdel` & All Destructive Commands)
`xdel` and all destructive filesystem commands in CommandCore (`del`/`erase`/`rm`, `rmdir`/`rd`, `deltree`, `delq`/`eraq`, `robocopy`, and `filesync`) share a unified suite of safety controls:
- **Dry-Run / Preview Mode** (`/dryrun`, `--dry-run`, `/whatif`, `--what-if`, plus `/t` in `xdel`, `/l` in `robocopy`, and `/n` in `filesync`): Simulates the operation and logs every file or directory that would be removed without modifying the disk.
- **Confirm & Cancel Controls** (`/confirm`, `--confirm`, `/c`, and per-file `/p` / `-i`): Prompts `[Y]es, [N]o, [C]ancel` (or `[Y]es, [N]o, [A]ll, [C]ancel`) interactively or via piped `stdin`. Selecting `C` or `Q` immediately unwinds all recursive directory frames and aborts remaining targets with a non-zero exit code.
- **Drive-Root & `System32` Protection Guard**: Automatically blocks accidental mass deletion or mirror-purging on drive roots (`C:\`) and Windows system directories (`%SystemRoot%`, `System32`).
- **NTFS Junction & Reparse Point Guard**: Unlinks junction points directly without traversing into junction target directories, preventing circular loops and unintended external volume deletion.
- **`Ctrl+C` Interrupt Safety**: Polls `g_Interrupted` at every directory entry so `Ctrl+C` halts recursive sweeps immediately without corrupting parent directory attributes.
- **Overwrite Protection (`/-y`, `-i`, `-n`, `COPYCMD=/-Y`)**: `copy` (`cp`), `move` (`mv`), `replace`, `unzip`, and `tar -xf` support interactive overwrite prompts (`[Y]es, [N]o, [A]ll, [C]ancel`), no-clobber (`-n` / `--no-clobber`), and `/dryrun` simulation.
- **Extraction Size Limit (`tar -xf --max-size <bytes>`)**: `tar -xf` stops with an error when the total extracted size would exceed the limit (default 1 GB). The oversized entry is rejected before its file is created, and entries extracted earlier are kept. Gzip-wrapped archives (`-z`) are also bounded by the 256 MB in-memory decompression cap.
- **Recycle Bin Mode (`/recycle` / `--trash`)**: `xdel` and `del` support `/recycle` (`--trash`) to send files to the Windows Recycle Bin (`FOF_ALLOWUNDO`) instead of permanently unlinking them.
- **In-Place Backup & Truncate Safety**: `sed -i.bak` automatically creates backup files before in-place editing, and `truncate` supports `/confirm`, `/dryrun`, and `System32` path protection.
- **Audit Logging (`CMDC_AUDIT_LOG`)**: Setting `set CMDC_AUDIT_LOG=C:\Logs\cmdc_audit.log` records timestamped entries (`[ISO-8601] [user=...] [cmd=...] [action=...] <path>`) for all file deletions, wipes, recycles, truncations, and in-place edits.

```cmd
# Preview recursive deletion & secure wiping without touching disk:
xdel /dryrun /s /d /o:dod C:\BuildArtifacts\*.*

# Prompt for global Confirm / Cancel before executing deletion:
xdel /confirm /s /d C:\BuildArtifacts\*.tmp
del /confirm /s C:\BuildArtifacts\*.obj
rmdir /s /confirm C:\BuildArtifacts\staging
robocopy C:\Src D:\Mirror /mir /l
filesync C:\Src D:\Mirror /s /d /confirm

# Securely wipe confidential documents using DoD 5220.22-M 3-pass shredding:
xdel /o:dod /y confidential_report.pdf

# Prune build artifacts older than 14 days, preserving critical files:
xdel /s /d /r /exclude:*.keep /older:14d C:\BuildArtifacts\*.*

# Clean directories with junction points safely (unlinks junction without touching target files):
xdel /s /d /y C:\App\Workspace\*.*
```

Both `xdir` and `xdel` feature interactive tab completion in the CommandCore REPL: typing `/` or `-` after either command allows cycling through all supported switches.

### Prompt Customization

Use the `prompt` command to format the prompt:

```text
prompt $P$G
```

Special codes:
- `$P`: Current drive and working directory.
- `$G`: `>` character.
- `$L`: `<` character.
- `$B`: `|` character.
- `$A`: `&` character.
- `$D`: Current system date.
- `$T`: Current local time.
- `$V`: CommandCore shell version.
- `$K` / `$k`: Git branch name formatted as ` (branch)` via fast pure Win32 `.git/HEAD` reader (omitted if not in a git repo).
- `$*`: Raw Git branch name without surrounding parentheses.
- `$E`: ESC character (for embedding ANSI color codes).
- `$_`: Newline character.
- `$$`: Literal `$` character.

Example Git-aware prompt:
```text
prompt $P$K$G 
```

### UAC Privilege Escalation (`sudo` / `elevate`) & Launcher (`open` / `explore`)

CommandCore includes built-in privilege escalation and executive launchers to streamline everyday Windows administration:

- **`sudo` (alias: `elevate`)**: Relaunches commands in an elevated Administrator security context via a native Win32 UAC prompt, waiting for completion and returning the elevated exit code:
  ```cmd
  sudo net stop wuauserv
  sudo # Opens a new elevated CommandCore console
  ```
- **`open` (alias: `explore`)**: Opens any file with its registered default application, opens folders in Explorer, or navigates to URLs in the default browser without cumbersome `start ""` syntax:
  ```cmd
  open .                  # Opens current directory in Windows Explorer
  open document.pdf       # Opens document in default PDF reader
  open https://github.com # Navigates to URL in default browser
  ```

---

## 4. Operators, Redirection & Pipelines

CommandCore supports standard shell operators for chaining and stream redirection.

### Redirection Operators

| Operator | Purpose | Example |
| :--- | :--- | :--- |
| `> file` or `1> file` | Overwrite file with standard output | `dir /b > filelist.txt` |
| `>> file` or `1>> file` | Append standard output to file | `echo Log entry >> app.log` |
| `< file` | Read standard input from file | `sort < unsorted.txt` |
| `2> file` | Overwrite file with standard error | `build.bat 2> errors.log` |
| `2>> file` | Append standard error to file | `build.bat 2>> errors.log` |
| `2>&1` or `>&1` | Merge standard error into standard output | `test.exe > all.log 2>&1` |
| `1>&2` or `>&2` | Route standard output into standard error | `echo Warning notice 1>&2` |

### Caret (`^`) Escaping

CommandCore supports native DOS/CMD caret escaping to protect control characters outside quotes:
- `^^` -> produces a literal `^`
- `^|` -> treats `|` as a literal character without splitting pipelines
- `^>` / `^<` -> treats redirection arrows as literal characters
- `^&` -> treats `&` as a literal character without triggering background or conditional chaining

### Parenthesized Command Groups

Commands grouped in parentheses execute with collective redirection:

```text
(echo Header && dir src && echo Done) > build_manifest.txt 2>&1
```

### Process Substitution (`<(command)`)

CommandCore implements native Win32 named pipes (`\\.\pipe\cmdc_procsub_<pid>_<seq>`) to bring Bash-style process substitution to Windows without requiring external POSIX layers. Subcommand standard output is streamed asynchronously into FIFO named pipes, allowing commands that expect file arguments to consume live command streams:

```text
# Compare directory listings or outputs directly in RAM:
diff <(dir /b dir1) <(dir /b dir2)

# Stream command outputs to file-consuming utilities:
type <(echo Hello From Process Substitution)
```

### Deep Directory & Long Path Support

CommandCore incorporates dynamic 4096-character (`MAX_PATH_LEN`) path buffers across its engine. Paths exceeding the traditional 260-character Windows limit are automatically canonicalized and extended with `\\?\` prefixing where appropriate, allowing seamless file manipulation across arbitrarily deep directory hierarchies.

### Pipelines (`|`)

Chain commands so the standard output of one command feeds into the standard input of the next. CommandCore utilizes pure Win32 anonymous pipes (`CreatePipe`) to stream data concurrently between pipeline stages in RAM, eliminating temporary disk files and enabling parallel multi-stage throughput across up to 32 concurrent pipeline stages:

```text
type server.log | grep -i error | cut -d " " -f 1,2 | sort | uniq -c
```

### Stream Searching with `findstr` & `grep`

CommandCore provides full text and pattern searching using `findstr` (and UNIX alias `grep`):

```text
# Search recursively for symbols across source files with line numbers
findstr /s /n "Builtin_Findstr" *.c

# Filter case-insensitively and output only matching filenames
findstr /s /m /i "copyright" *.h

# Line anchoring (/b for beginning of line, /e for end of line, /x for exact line match)
type list.txt | findstr /b /i "active"

# When a requested pattern is not found, findstr emits an explicit error message and returns exit code 1:
findstr "missing_token" config.ini
# Output: FINDSTR: Pattern not found: missing_token
```

### Conditional Execution & Sequencing

- **`&&` (Logical AND)**: Runs the second command only if the first succeeds (exit code 0):
  ```text
  build.bat && run_tests.bat
  ```
- **`||` (Logical OR)**: Runs the second command only if the first fails (non-zero exit code):
  ```text
  test.exe || echo Test suite encountered failures!
  ```
- **`;` or `&` (Sequential Execution)**: Runs commands sequentially regardless of success:
  ```text
  cd src & nmake & cd ..
  ```

---

## 5. Job Control & Multitasking

CommandCore features complete POSIX/BSD-style job control natively implemented using Win32 processes and worker threads.

### 1. Launching Background Jobs (`&`)

Append a trailing `&` to any internal or external command:

```text
# Run an external program in background
ping 127.0.0.1 -n 30 &

# Run built-in delay in background
sleep 10 &
```

CommandCore registers the job, assigns a numeric Job ID, prints `[id] pid`, and immediately returns to the shell prompt:

```text
[1] 14820
C:\projects>
```

### 2. Inspecting Active Jobs (`jobs`)

The `jobs` command displays all running, stopped, and recently completed tasks:

```text
C:\projects> jobs
[1]+  Running    (PID: 14820)  sleep 10
[2]-  Running    (PID: 15304)  ping 127.0.0.1 -n 30
```

- `+`: Denotes the current default job (targeted if no Job ID is provided to `fg`/`bg`).
- `-`: Denotes the previous job.

### 3. Bringing Jobs to Foreground (`fg`)

Bring a background task to the foreground to view its output and wait for completion:

```text
C:\projects> fg %1
sleep 10
```

Pressing `Ctrl + C` while a job is in the foreground terminates the running child task cleanly.

### 4. Resuming Background Jobs (`bg`)

If a job was suspended, resume execution in the background:

```text
C:\projects> bg %1
[1]+ sleep 10 &
```

### 5. Synchronizing Processes (`wait`)

Wait for specific jobs or all background tasks to complete before proceeding:

```text
# Wait for job 1
wait %1

# Wait for a specific process ID
wait 14820

# Wait for all running background tasks to finish
wait
```

### 6. Automatic Completion Notifications

When background jobs finish, CommandCore reaps the process handles and displays a status notification right before rendering your next interactive prompt:

```text
[1]+  Done(0)                 sleep 10
C:\projects>
```

---

## 6. DOS Batch Scripting Guide

CommandCore features a high-compatibility DOS Batch execution engine for `.bat` and `.cmd` scripts.

### Variables & Parameter Modifiers

- Read variables using `%VAR%`.
- Script arguments: `%0` (script path), `%1` to `%9` (positional arguments), `%*` (all arguments).
- Argument modifiers:
  - `%~f1`: Full absolute path of `%1`.
  - `%~d1`: Drive letter of `%1`.
  - `%~p1`: Directory path of `%1`.
  - `%~n1`: Base filename of `%1`.
  - `%~x1`: Extension of `%1`.
  - `%~dp0`: Directory containing the currently executing script.

### Delayed Variable Expansion (`!VAR!`)

Standard CMD batch files evaluate `%VAR%` when a block is parsed rather than at runtime. Enable delayed expansion for loops:

```bat
@echo off
setlocal EnableDelayedExpansion

set COUNT=0
for /L %%i in (1,1,5) do (
    set /a COUNT+=1
    echo Current count: !COUNT!
)
endlocal
```

### Control Flow: `IF` & `FOR`

#### Conditional `IF` Statements

```bat
if exist build\ (
    rd /s build
)

if /i "%ENV%" == "production" (
    echo Deploying to production server...
) else (
    echo Staging deployment...
)

if errorlevel 1 echo Last command returned failure!
```

#### Iteration Loops (`FOR`)

- **Word / File Pattern**: `for %%f in (*.c *.h) do echo %%f`
- **Arithmetic Counter (`/L`)**: `for /L %%i in (1,1,10) do echo Iteration %%i`
- **Directory Traversal (`/R`)**: `for /R src %%f in (*.c) do echo Found: %%f`
- **Directory Names Only (`/D`)**: `for /D %%d in (*) do echo Folder: %%d`
- **File Parsing (`/F`)**: `for /F "tokens=1,2 delims=," %%a in (data.csv) do echo %%a -> %%b`

### Subroutines & Labels

```bat
@echo off
call :build_target x64 Release
exit /b %ERRORLEVEL%

:build_target
echo Compiling %1 in %2 configuration...
exit /b 0
```

---

## 7. POSIX Shell Scripting Guide

CommandCore natively interprets Unix-style shell scripts (`*.sh`) without requiring MSYS2, Cygwin, or WSL.

### POSIX Features Supported

- **Shebang Awareness**: Honors `#!/bin/sh` headers.
- **Variables**: `$VAR`, `${VAR}`, and default fallback expansion `${VAR:-default_value}`.
- **Positional Parameters**: `$0`, `$1`, `$#` (argument count), `$?` (last exit code).
- **Command Substitution**:
  ```sh
  CURRENT_USER=$(whoami)
  GIT_COMMIT=`git rev-parse --short HEAD`
  ```
- **Integer & Floating-Point Arithmetic (`$((expr))`)**:
  ```sh
  A=15
  B=4
  echo "Integer Result: $(( (A + B) * 2 ))"
  echo "Fractional Result: $(( 3.14 * 2 ))"
  ```
- **Built-in Scientific Calculator (`calc` / `bc`)**:
  ```cmd
  calc 100 * 45 / 3.1415
  calc -p 4 22 / 7
  calc sqrt(144) + 2.5 ** 3
  echo 2.5 * 4 | calc
  ```
- **POSIX Conditionals (`test`, `[`, `[[ ... ]]`, and `case ... esac`)**:
  ```sh
  if [[ "$ENV" == prod* && -f "config.json" ]]; then
      echo "Production configuration exists"
  fi

  case "$ARCH" in
      x64|amd64) echo "64-bit x86" ;;
      arm*)      echo "ARM architecture" ;;
      *)         echo "Other" ;;
  esac
  ```
- **Standalone Arithmetic (`(( expr ))` & `let`), Loop Unwinding (`break N` / `continue N`), Here-Strings (`<<<`), and Strict Execution (`set -u`, `set -o pipefail`)**:
  ```sh
  set -eu -o pipefail
  (( count += 1 ))
  let "total = count * 10"
  cat <<< "inline stream payload"
  ```
- **Built-in `awk` Stream Processor**:
  ```sh
  awk -F: -v base=10 'BEGIN { s=base } { s += $2; print $1, $2 } END { printf "SUM=%d\n", s }' data.txt
  ```
- **Built-in POSIX Commands**: `export`, `unset`, `read`, `source` (or `.`), `shift`, `let`, `awk`.

---

## 8. Built-in Text Editor (`cedit`)

Need to tweak a script or configuration file inside a terminal session? CommandCore includes `cedit` (alias: `edit`), an interactive, full-screen console text editor.

### Launching the Editor

```text
cedit server.conf
```

### Keyboard Shortcuts

| Shortcut | Action |
| :--- | :--- |
| `Ctrl + S` | Save file to disk |
| `Ctrl + Q` / `ESC` | Quit editor (prompts if unsaved changes exist) |
| `Ctrl + F` | Interactive text search across file |
| `Home` / `End` | Jump to start / end of current line |
| `Arrow Keys` | Move cursor up, down, left, right |

### Multi-Language Syntax Highlighting

`cedit` includes native color syntax highlighting for **18 programming, scripting, markup, and database languages**:

- **Systems & Application Languages**: C, C++, C#, Java, Go, Rust, Swift, Objective-C
- **Classic & Enterprise Languages**: BASIC, Pascal, Fortran, COBOL
- **Web & Data Formats**: HTML, XML
- **Databases**: SQL
- **Scripting & Shells**: Batch (`.bat`), CMD (`.cmd`), POSIX Shell (`.sh`, `.bash`, `.zsh`)

Keywords appear in bright yellow, string literals in green, comments in dim gray, numeric constants in magenta, preprocessor/shell variables in cyan, and XML/HTML tags in cyan with yellow attributes. The active language is automatically detected from the file extension and displayed in the editor title bar and status line.

### Scriptable Pipe Modes

`cedit` can also be used in automated scripts to write or append standard input directly to files:

```text
# Write stdin directly to file
echo ServerAddress=10.0.0.1 | cedit -w config.ini

# Append stdin to file
echo NewSetting=Enabled | cedit -a config.ini
```

---

## 9. Configuration & Startup Script (`.cmdcrc`)

CommandCore automatically checks for a user configuration script at startup:

```text
%USERPROFILE%\.cmdcrc
```

When present, CommandCore executes this file before displaying the first prompt (unless launched with the `/d` flag).

### Example `.cmdcrc`

```bat
@echo off
:: Set custom colors (Light Aqua text on Black)
color 0B

:: Define ergonomic aliases
alias ll=dir /w
alias gs=git status
alias gco=git checkout
alias la=dir /a
alias c=cls

:: Environment defaults
set PATH=%PATH%;C:\tools\bin
set EDITOR=cedit

:: Custom prompt: [HH:MM] C:\path>
prompt [$T] $P$G 
```

---

## 10. Building from Source & Amalgamation

CommandCore features a dual-mode build architecture designed for zero maintenance overhead.

### Prerequisites

Any standard C compiler installed on Windows:
- **LLVM Clang** (`clang.exe`)
- **Microsoft Visual Studio Build Tools** (`cl.exe`)
- **MinGW-w64 GCC** (`gcc.exe`)

### Automated Build Script (`build.ps1` / `build.bat`)

The primary build script automatically synchronizes the amalgamation file and builds both configurations:

```powershell
# Build release binaries (verifies both amalgamation and modular sources)
.\build.bat

# Build modular sources only
.\build.bat modular

# Build debug configuration with debug symbols
.\build.bat debug

# Clean build artifacts
.\build.bat clean
```

### Built-in Regression Self-Test (`--selftest`)

`cmdc.exe --selftest` runs the built-in regression suite and exits 0 only if every check passes. It covers in-process helpers, shell health (exit codes, unknown commands, quoting, `&` chaining, missing scripts), end-to-end runs of commands in child processes (file operations, pipes, hashing, archives, script execution), extended directory listing and secure delete (`xdir`, `xdel`), `find -exec` and `xargs` with their metacharacter filters, background job control (`sleep &`, `wait`), `filesync`, `robocopy`, and a leak check. The leak check repeats silent builtins for 5000 iterations and fails if process heap usage grows by more than 64 KB or any OS handles leak. The suite also checks that the process-substitution named pipe is created with a DACL containing a single owner-only (`OW`) allow ACE, so other local users cannot connect to it. The end-to-end cases use a temporary scratch directory, which is removed afterward.

```powershell
.\bin\cmdc.exe --selftest
```

The suite is implemented in `src\modules\cmdc_selftest.c`.

### Direct Single-File Compilation

Because `src/cmdc.c` is fully amalgamated and self-contained, you can compile the entire shell directly with one command:

#### LLVM Clang / MinGW GCC
```powershell
clang -O2 -Wall -Wextra src/cmdc.c -o bin/cmdc.exe -lws2_32 -lwininet -ladvapi32 -luser32 -lshell32
```

#### Microsoft Visual C++ (`cl.exe`)
```powershell
cl /O2 /W4 /utf-8 src\cmdc.c /Fe:bin\cmdc.exe /link ws2_32.lib wininet.lib advapi32.lib user32.lib shell32.lib
```

### Running Automated Regression Tests

Verify all command processors, pipelines, cryptography, file operations, batch scripts, and job control:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\run_tests.ps1
```
