# CommandCore (`cmdc`) Command Reference

**CommandCore (`cmdc.exe`)** provides over 160 native built-in commands, text filters, archive engines, cryptographic utilities, networking diagnostics, and job control facilities. Every utility is self-contained in the binary with zero external DLL dependencies beyond standard Windows system libraries.

---

## Command Categories Quick Index

- [1. File & Directory Management](#1-file--directory-management)
- [2. Text Processing & Stream Filters](#2-text-processing--stream-filters)
- [3. Archives & Compression](#3-archives--compression)
- [4. Cryptography, Checksums & Encoding](#4-cryptography-checksums--encoding)
- [5. Networking & Connectivity Diagnostics](#5-networking--connectivity-diagnostics)
- [6. System Diagnostics & Process Administration](#6-system-diagnostics--process-administration)
- [7. Job Control & Process Synchronization](#7-job-control--process-synchronization)
- [8. Shell Environment, Scripting & Configuration](#8-shell-environment-scripting--configuration)
- [9. Console Text Editor (`cedit`)](#9-console-text-editor-cedit)

---

## 1. File & Directory Management

### `attrib` (alias: `chmod`)
Displays or changes file and directory attributes.
- **Syntax**: `attrib [+r|-r] [+a|-a] [+s|-s] [+h|-h] [path]`
- **Flags**:
  - `+r` / `-r`: Set or clear Read-Only attribute.
  - `+a` / `-a`: Set or clear Archive attribute.
  - `+s` / `-s`: Set or clear System attribute.
  - `+h` / `-h`: Set or clear Hidden attribute.
- **Example**: `attrib +h secret.txt`

### `basename`
Extracts the trailing filename component from a path, optionally stripping a suffix.
- **Syntax**: `basename <path> [suffix]`
- **Example**: `basename C:\projects\core\main.c .c` (outputs: `main`)

### `cd` (alias: `chdir`, `pwd`)
Displays the current working directory or changes location. Supports drive switching (e.g. `cd /d D:\data`).
- **Syntax**: `cd [/d] [path]`
- **Example**: `cd /d D:\workspace`

### `copy` (aliases: `cp`, `xcopy`)
Copies one or more files or directory trees to a destination with progress telemetry, overwrite confirmation, no-clobber protection, and dry-run preview. Honors `COPYCMD=/-Y`.
- **Syntax**: `copy [-r | /s] [/-y | -i | /confirm] [-n | --no-clobber] [/dryrun] [--progress | -q] <source> <destination>`
- **Flags**:
  - `-r`, `/s`, `/e`: Recursively copy directories and subdirectories.
  - `/y`, `-f`: Suppress prompting to confirm overwriting an existing destination file.
  - `/-y`, `-i`, `/p`, `/confirm`: Prompt `[Y]es, [N]o, [A]ll, [C]ancel` before overwriting an existing destination file.
  - `-n`, `/n`, `--no-clobber`: Do not overwrite an existing file.
  - `/dryrun`, `--dry-run`, `/whatif`: Preview copy operations without modifying disk state.
- **Example**: `copy -r /dryrun src\ backup\src\`

### `del` (aliases: `erase`, `rm`)
Deletes one or more files or directory trees with built-in dry-run preview, confirmation/cancel controls, Recycle Bin support, and drive-root/system directory protection.
- **Syntax**: `del [/s | -r] [/f | -f | /q] [/p | -i] [/confirm] [/dryrun | /whatif] [/recycle | --trash] <path ...>`
- **Flags**:
  - `/s`, `-r`, `-R`: Recursive deletion of matching files or directories.
  - `/f`, `-f`, `/q`, `/y`: Force deletion of read-only files and suppress confirmation prompts.
  - `/p`, `-i`: Prompt `[Y]es, [N]o, [A]ll, [C]ancel` before deleting each file.
  - `/confirm`, `--confirm`, `/c`: Prompt for global confirmation `[Y]es, [N]o, [C]ancel` before executing deletion.
  - `/dryrun`, `--dry-run`, `/whatif`, `--what-if`: Preview files and directories that would be deleted without modifying disk state.
  - `/recycle`, `--recycle`, `--trash`: Send deleted files/directories to the Windows Recycle Bin instead of permanent unlinking.
- **Example**: `del /dryrun /s build\*.tmp`

### `deltree`
Unconditionally deletes a directory, all its subdirectories, and files in one operation, automatically stripping Win32 Read-Only, Hidden, and System attributes to prevent "Access is denied" deletion failures. Includes drive-root and system directory guards, dry-run preview, and `[C]ancel` support.
- **Syntax**: `deltree [/y] [/confirm] [/dryrun | /whatif] <path ...>`
- **Flags**:
  - `/y`: Suppresses confirmation prompt.
  - `/confirm`, `--confirm`, `/c`: Explicitly prompt `[Y]es, [N]o, [C]ancel` before deleting each target.
  - `/dryrun`, `--dry-run`, `/whatif`, `--what-if`: Preview directory trees that would be deleted without modifying disk state.
- **Example**: `deltree /y build\`

### `delq` (alias: `eraq`)
Interactive query file deletion utility with full CommandCore functional capabilities. Prompts for confirmation `[Y]es, [N]o, [A]ll, [Q]uit/[C]ancel` before deleting each matching file, with full recursive cancellation propagation and root/system directory protection.
- **Syntax**: `delq [/s] [/dryrun | /whatif] <file_pattern ...>` or `eraq [/s] [/dryrun] <file_pattern ...>`
- **Flags**:
  - `/s`: Recurse into subdirectories.
  - `/dryrun`, `--dry-run`, `/whatif`, `--what-if`: Preview matching files without deleting.
- **Example**: `delq *.tmp *.bak`

### `dir` (alias: `ls`)
Lists files and subdirectories in the target directory with file sizes, timestamps, attributes, file ownership, and alternate data streams. Fully compatible with `cmd.exe` options and formatting conventions.
- **Syntax**: `dir [/a[[:]attribs]] [/b] [/l] [/o[[:]sortorder]] [/p] [/q] [/r] [/s] [/t[[:]timefield]] [/w] [drive:][path][filename]`
- **Flags**:
  - `/b`: Bare format. Outputs filenames only, one per line (no volume headers, summary footers, or `.`/`..` entries). When combined with `/s`, outputs fully-qualified paths.
  - `/w`: Wide list format. Organizes entries in multi-column layout formatted to the current console buffer width; directory names are enclosed in brackets `[dirname]`.
  - `/s`: Recursive traversal. Recursively lists all matching files and subdirectories, printing directory headers and a grand total summary footer.
  - `/p`: Pauses after each screenful of information (`Press any key to continue . . .`). Automatically bypassed when output is redirected to a pipe or file.
  - `/q`: Displays the owner (`DOMAIN\User` or machine user) for each file and directory.
  - `/r`: Displays NTFS Alternate Data Streams associated with each file (e.g. `filename:stream:$DATA`) along with stream sizes.
  - `/t[[:]timefield]`: Controls which timestamp is displayed and used when sorting by date (`/o:d`):
    - `w`: Last Written (default)
    - `c`: Creation
    - `a`: Last Access
  - `/o[[:]sortorder]`: Sort directory entries by one or more sort keys (prefix with `-` to reverse order):
    - `n`: By name (alphabetic, default)
    - `s`: By size (smallest first)
    - `e`: By extension (alphabetic)
    - `d`: By date/time (oldest first, using time field selected by `/t`)
    - `g`: Group directories before files
    - Example: `/o:-s` (largest first), `/o:g-n` (directories first, reverse alphabetical)
  - `/a[[:]attributes]`: Filter entries by file attributes (prefix with `-` to exclude):
    - `d`: Directories only (`/a:-d` files only)
    - `h`: Hidden files (`/a:-h` non-hidden only)
    - `s`: System files (`/a:-s` non-system only)
    - `r`: Read-only files (`/a:-r` non-read-only only)
    - `/a` without attributes lists all files including hidden and system files
  - `/l`: Lowercase output. Displays all file and directory names in lowercase.
  - `/?`: Displays help and usage information.
- **Examples**:
  - `dir /b *.c`
  - `dir /s /b *.log`
  - `dir /q`
  - `dir /r`
  - `dir /t:c /o:d`
  - `dir /p`
  - `dir /w /o:g`
  - `dir /a:d /o:-d`
  - `dir /a:-d /o:s /l`

### `dirname`
Prints the parent directory portion of a given file path.
- **Syntax**: `dirname <path>`
- **Example**: `dirname C:\tools\bin\cmdc.exe` (outputs: `C:\tools\bin`)

### `dirs`
Displays the list of currently remembered directories on the `pushd` / `popd` stack.
- **Syntax**: `dirs`
- **Example**: `dirs`

### `du`
Summarizes recursive disk usage for directories or files in kilobytes.
- **Syntax**: `du [-s] [path]`
- **Flags**:
  - `-s`: Summary display showing grand total only.
- **Example**: `du -s src`

### `filesync`
Synchronizes files and directory trees across local drives or network shares (UNC paths) with verification, similar to `rsync`. Transfers only new or modified files, verifies data integrity after transfer, and provides detailed progress and summary statistics.
- **Syntax**: `filesync <source> <destination> [options]`
- **Flags**:
  - `/s`, `/r`, `-r`: Recursive directory tree synchronization.
  - `/u`, `-u`: Update mode: transfers files only when source is newer or file size differs.
  - `/c`, `-c`: Checksum verification: performs full data integrity verification after copy.
  - `/d`, `--delete`: Mirror mode: deletes files/directories in destination that do not exist in source.
  - `/n`, `-n`: Dry-run simulation: analyzes and prints actions without modifying destination.
  - `/p`, `-p`: Preserves original file timestamps and Win32 attributes (default ON).
  - `/b`, `-b`: Creates a `.bak` backup of existing destination files before overwriting.
  - `/x <pattern>`, `-x <pattern>`: Excludes files matching wildcard pattern.
  - `/v`, `-v`: Verbose telemetry showing per-file transfer details and transfer rates.
  - `/q`, `-q`: Quiet mode: suppresses summary output, reporting errors only.
- **Examples**:
  - `filesync D:\Data \\backup-server\share\Data /s /u /c`
  - `filesync src\ \\nas\builds\src /s /d /c /v`
  - `filesync report.pdf E:\Archive\ /c`
  - `filesync C:\Project D:\Project_Backup /s /n` (dry run simulation)

### `find` (DOS string search & POSIX directory crawler)
Searches for text strings in files or standard input with full DOS/cmd parity, or recursively crawls directories matching file patterns when `-name` or `-type` is provided.
- **Syntax (DOS/cmd)**: `find [/v] [/c] [/n] [/i] "string" [[drive:][path]filename[ ...]]`
- **Syntax (POSIX)**: `find [directory] [-name <pattern>] [-type f|d]`
- **Flags (DOS/cmd)**:
  - `/v`: Displays all lines NOT containing the specified string.
  - `/c`: Displays only the count of lines containing the string.
  - `/n`: Displays line numbers with matching lines.
  - `/i`: Case-insensitive search.
- **Examples**:
  - `echo Hello World | find "World"`
  - `find /i /n "error" app.log`
  - `find . -name "*.h" -type f`

### `ln` (alias: `mklink`)
Creates symbolic links or filesystem hard links.
- **Syntax**: `ln [-s] <target> <link_name>`
- **Flags**:
  - `-s`: Create a symbolic link (default creates a hard link).
- **Example**: `ln -s config.json current_config.json`

### `md` (alias: `mkdir`)
Creates a new directory. Automatically creates parent directories when required.
- **Syntax**: `md [-p] <directory_path>`
- **Example**: `md -p build\obj\release`

### `move` (alias: `mv`)
Moves or renames files and directories.
- **Syntax**: `move <source> <destination>`
- **Example**: `move temp.log logs\archive.log`

### `popd`
Changes the current directory to the location saved most recently by `pushd`.
- **Syntax**: `popd`
- **Example**: `popd`

### `pushd`
Stores the current working directory on an internal stack (up to 16 levels) and navigates to the specified directory.
- **Syntax**: `pushd <directory_path>`
- **Example**: `pushd C:\Windows\System32`

### `rd` (alias: `rmdir`)
Removes an empty directory, or removes a complete directory tree when `/s` or `-r` is specified. Includes drive-root and system directory protection, confirmation/cancel prompts, and dry-run preview.
- **Syntax**: `rd [/s | -r] [/q | /y] [/confirm | /p] [/dryrun | /whatif] <directory_path ...>`
- **Flags**:
  - `/s`, `-r`: Remove directory tree recursively.
  - `/q`, `/y`: Quiet mode; suppress confirmation prompts.
  - `/confirm`, `--confirm`, `/c`, `/p`, `-i`: Prompt `[Y]es, [N]o, [C]ancel` before removing directory.
  - `/dryrun`, `--dry-run`, `/whatif`, `--what-if`: Preview directory removal without modifying disk state.
- **Example**: `rd /s /confirm temp_folder`

### `realpath`
Resolves relative paths, directory traversals (`..`), and symbolic links to their absolute canonical path.
- **Syntax**: `realpath <path>`
- **Example**: `realpath ..\bin\cmdc.exe`

### `ren` (alias: `rename`)
Renames a file or directory without moving it across drives.
- **Syntax**: `ren <source> <new_name>`
- **Example**: `ren release.txt release_v1.txt`

### `rendir`
Atomic directory renaming utility with CommandCore safety guarantees. Renames existing directories safely and strictly validates that destination cannot nest inside existing directory paths.
- **Syntax**: `rendir <old_dir> <new_dir>`
- **Example**: `rendir build_v1 build_v2`

### `replace`
Selective file replacement and update utility originating from MS-DOS, PC-DOS, and FreeDOS. Replaces destination files or selectively adds missing files from source.
- **Syntax**: `replace <source> [destination] [/a] [/u] [/p] [/s] [/r] [/w]`
- **Flags**:
  - `/a`: Add new files to destination directory without overwriting existing files (mutually exclusive with `/u`).
  - `/u`: Update only files that are older than source files.
  - `/p`: Prompt for confirmation before replacing or adding each file.
  - `/s`: Search and replace files across all subdirectories of destination directory.
  - `/r`: Replace read-only files as well as unprotected files.
  - `/w`: Wait for user confirmation before starting file scan.
- **Example**: `replace C:\staging\* D:\backup\ /u /s`

### `robocopy`
High-performance directory replication and file mirroring with retry, attribute preservation, dry-run list-only preview, confirmation controls, and mirror/purge root protection.
- **Syntax**: `robocopy <source> <destination> [/s] [/e] [/mir] [/purge] [/l | /dryrun] [/confirm]`
- **Flags**:
  - `/s`: Copy subdirectories excluding empty ones.
  - `/e`: Copy subdirectories including empty ones.
  - `/mir`: Mirror a directory tree (equivalent to `/e` plus `/purge`).
  - `/purge`: Delete destination files and directories that no longer exist in source.
  - `/l`, `/dryrun`, `--dry-run`, `/whatif`: List only (dry-run); preview copies and extra deletions without modifying disk state.
  - `/confirm`, `--confirm`, `/c`: Prompt `[Y]es, [N]o, [C]ancel` before executing replication or purge.
- **Example**: `robocopy src\ D:\Backup\src /mir /l`

### `split`
Splits a large text file into smaller line-bounded chunks.
- **Syntax**: `split [-l lines_per_file] <filename> [output_prefix]`
- **Example**: `split -l 1000 big_log.txt chunk_`

### `stat`
Displays comprehensive metadata for a file or directory: size, Win32 attributes, allocation details, and ISO-8601 creation/modification/access timestamps.
- **Syntax**: `stat <file_or_directory>`
- **Example**: `stat bin\cmdc.exe`

### `subst`
Associates a local directory with a virtual DOS drive letter, enumerates active substitutions, or deletes a virtual drive.
- **Syntax**:
  - `subst` (displays active substitutions)
  - `subst <drive:> <path>` (creates substitution)
  - `subst <drive:> /d` (deletes substitution)
- **Example**:
  - `subst X: C:\Github\CommandCore`
  - `subst X: /d`

### `touch`
Updates access and modification timestamps of an existing file, or creates an empty 0-byte file if it does not exist.
- **Syntax**: `touch <file ...>`
- **Example**: `touch .build_timestamp ready.flag`

### `tree`
Graphically displays the folder structure of a drive or path with full `cmd.exe` visual and behavioral parity.
- **Syntax**: `tree [drive:][path] [/f] [/a] [-L depth] [-I pattern]`
- **Flags**:
  - `/f`: Display the names of the files in each folder (sorted alphabetically, listed before subdirectories).
  - `/a`: Use ASCII characters (`+---`, `\---`, `|`) instead of extended box-drawing characters (`├───`, `└───`, `│`).
  - `-L <n>` / `/l <n>`: Limit directory recursion depth to maximum `n` levels.
  - `-I <pat>` / `/x <pat>`: Exclude directories or files matching wildcard pattern (e.g. `tree -I *node_modules*`, `tree -I .git`).
- **Example**: `tree src /f /a -L 2 -I *test*`

### `truename`
Resolves `subst` virtual drives, NTFS junctions, symbolic links, and relative path traversals into their true canonical filesystem path.
- **Syntax**: `truename [path]`
- **Example**: `truename X:\src\main.c`

### `truncate`
Shrinks or extends a file to a specified byte size.
- **Syntax**: `truncate -s <size_in_bytes> <filename>`
- **Example**: `truncate -s 0 error.log`

### `vinfo`
Deep volume & filesystem telemetry utility with full FreeDOS functional parity. Reports serial number, volume label, filesystem type (NTFS/FAT32/exFAT/ReFS), sector and cluster allocation, cluster space usage percentage, and complete filesystem capabilities (ACLs, Unicode, compression, quotas, sparse files, junctions, EFS, ADS, Object IDs).
- **Syntax**: `vinfo [drive:]`
- **Example**: `vinfo C:`

### `where` (alias: `which`)
Locates executables, scripts, aliases, or built-in verbs matching the target name across `PATH` and active alias tables.
- **Syntax**: `where [-a] [-q] <command_name>` or `which [-a] [-q] <command_name>`
- **Flags**:
  - `-a` / `/a`: Multi-match mode; searches and enumerates every matching executable across all directories in `%PATH%` and current folder (default for `where`).
  - `-q` / `/q`: Quiet mode; suppresses console output, returning exit code 0 if found and 1 if not.
- **Example**: `where -a notepad` or `which -a cmdc`

### `xdel`
CommandCore extended file and directory deletion utility. Supports recursive path sweeping, global and per-file confirmation/cancellation prompting, non-destructive dry-run previews, forced deletion of read-only files, automatic removal of emptied directories, multi-pass secure wiping (DoD 5220.22-M), NTFS junction / reparse point safety guards, drive-root/system directory protections, age/date filtering, and wildcard exclusions.
- **Syntax**: `xdel [/s] [/p] [/r] [/d] [/o[[:]passes]] [/n | /y] [/confirm] [/dryrun] [/exclude:p] [/older:N] [/newer:N] [/before:YYYY-MM-DD] [/after:YYYY-MM-DD] [@filelist] [filespec ...]`
- **Flags**:
  - `/s`: Recursive deletion; process matching files in subdirectories.
  - `/p`: Prompt for confirmation before deleting each individual file (`[Y]es, [N]o, [A]ll, [C]ancel`). Selecting `C` or `Q` immediately aborts the entire operation across all subdirectories.
  - `/confirm`, `--confirm`, `/c`: Force a global pre-execution `[Y]es, [N]o, [C]ancel` prompt before processing each target specification (also triggered automatically on interactive wildcard mass-deletions unless `/y` or `/n` is specified).
  - `/dryrun`, `--dry-run`, `/whatif`, `--what-if`, `/t`: Preview mode. Enumerates and prints all files and directories that would be wiped, deleted, or removed without modifying anything on disk.
  - `/r`: Force deletion of read-only files (clears read-only attribute automatically).
  - `/d`: Remove empty subdirectories after file deletion. Safely unlinks NTFS junction points without deleting target contents.
  - `/o[:passes]`: Overwrite file contents before deleting (secure wipe/shred). Defaults to 1-pass zero fill; `/o:3` or `/o:dod` runs DoD 5220.22-M 3-pass wiping (0x00, 0xFF, pseudo-random); `/o:<N>` runs N passes.
  - `/n`, `/y`: Suppress confirmation prompts; delete immediately without warnings.
  - `/exclude:p` / `-x p`: Exclude files matching wildcard pattern or semicolon-separated pattern list (e.g. `/exclude:*.keep;*.bak`).
  - `/older:N[d|h]`: Delete files older than N days (default) or hours (e.g. `/older:10d`, `/older:24h`).
  - `/newer:N[d|h]`: Delete files newer than N days or hours.
  - `/before:YYYY-MM-DD`: Delete files modified strictly before the specified date.
  - `/after:YYYY-MM-DD`: Delete files modified strictly after the specified date.
  - `@filelist`: Read target paths/patterns from a text file (one path per line).
- **Security & Reparse Point Guards**:
  - Directories marked as NTFS reparse points / junctions are never traversed recursively, preventing accidental destruction of target trees. When `/d` is specified, the junction link itself is safely removed with `RemoveDirectoryW`.
  - Built-in root and system protection blocks recursive wildcard mass-deletion on drive roots (e.g. `C:\*.*`) and critical Windows directories (`%SystemRoot%`, `System32`).
- **Examples**:
  - `xdel /dryrun /s /d build\*.tmp`
  - `xdel /confirm /s /d build\*.tmp`
  - `xdel /s /d /y build\*.tmp`
  - `xdel /o:dod /y confidential.pdf`
  - `xdel /s /d /r /exclude:*.keep /older:30d C:\Logs\*.*`

### `xdir`
CommandCore extended directory browser with modern NTFS physical storage telemetry. Displays file attributes (`R,H,S,A,D,C,E,L`), logical byte size, physical disk allocation (`GetCompressedFileSizeW`), cluster slack waste, and formatted timestamps. Dynamic column sizing accommodates long filenames and symlink/junction targets without truncation. Supports structured machine-readable export (`--json`, `--csv`), sorting, age filtering, and wildcard exclusions.
- **Syntax**: `xdir [path ...] [/s] [/t] [/b] [/a[[:]attrib]] [/o[[:]sortorder]] [/ix] [/iw] [/h] [/p] [/exclude:p] [/older:N] [/newer:N] [/before:YYYY-MM-DD] [/after:YYYY-MM-DD] [--json] [--csv]`
- **Flags**:
  - `/s`: Recursive directory traversal.
  - `/t`: Display cluster slack overhead telemetry, disk waste percentage, and top slack space consumers.
  - `/b`: Bare format (one full path per line).
  - `/a` / `/a:attrib`: Display all files including hidden/system, or filter by attribute (`D` directories, `R` read-only, `-` prefix to negate).
  - `/o` / `/o:sortorder`: Sort output by `N` (name), `E` (extension), `S` (file size), `D` (date/time), `W` (cluster slack waste), or `G` (group directories first). Prefix `-` to invert order.
  - `/ix`: Extension sort shorthand (equivalent to `/o:e`).
  - `/iw`: Sort by cluster slack waste (equivalent to `/o:w`).
  - `/h` / `--human`: Display file and allocated sizes in human-readable units (B, KB, MB, GB, TB).
  - `/p`: Pauses output after each screenful of information.
  - `/exclude:p` / `-x p`: Exclude files matching wildcard pattern or semicolon-separated pattern list (e.g. `/exclude:*.tmp;node_modules`).
  - `/older:N[d|h]`: Include files older than N days (default) or hours (e.g. `/older:7d`).
  - `/newer:N[d|h]`: Include files newer than N days (default) or hours (e.g. `/newer:12h`).
  - `/before:YYYY-MM-DD`: Include files modified before the given date.
  - `/after:YYYY-MM-DD`: Include files modified after the given date.
  - `--json`: Export directory contents as a structured JSON array of objects (`name`, `path`, `type`, `size`, `allocated_size`, `modified`, `attributes`, `target`).
  - `--csv`: Export directory contents as standard comma-separated values (CSV) with headers.
- **Examples**:
  - `xdir C:\Windows /t /o:-s /h`
  - `xdir --json src > files.json`
  - `xdir --csv C:\Projects /exclude:*.obj;*.pdb > report.csv`
  - `xdir /older:30d /s C:\Temp`

### `open` (alias: `explore`)
Opens a target file with its registered default application, opens a folder in Windows Explorer, or opens a URL in the system default web browser.
- **Syntax**: `open [file | directory | url]` or `explore [directory]`
- **Examples**:
  - `open .` (opens the current directory in Windows Explorer)
  - `open document.pdf` (opens document in default PDF reader)
  - `open https://github.com` (opens URL in default browser)

---

## 2. Text Processing & Stream Filters

### `awk`
Pattern-scanning and field-processing language for structured text streams and files.
- **Syntax**: `awk [-F <sep>] [-v var=val] '<program>' [file ...]`
- **Features**:
  - `-F <sep>` / `-F<sep>`: Custom field separator (default: whitespace).
  - `-v var=val`: Assign variable before `BEGIN` execution.
  - Blocks & Patterns: `BEGIN { ... }`, `END { ... }`, `/pattern/ { ... }`, and relational/equality expressions (`$3 > 100`, `$1 == "ok"`, `$2 ~ /err/`).
  - Built-in Variables: `$0` (entire record), `$1..$NF` (fields), `NR` (record number), `NF` (field count), `FS`, `OFS`.
  - Actions: `print`, `printf`, arithmetic and accumulator assignments (`+=`, `-=`, `*=`, `/=`, `++`, `--`, `=`).
- **Example**: `awk -F: -v bonus=5 'BEGIN { sum=bonus } { sum += $2; print $1, $2 } END { printf "TOTAL=%d\n", sum }' items.csv`

### `cut`
Extracts byte sections or delimited fields from lines of a file or standard input.
- **Syntax**: `cut [-d <delimiter>] -f <fields> [file]`
- **Example**: `type users.csv | cut -d "," -f 1,3`

### `comp`
Compares the contents of two binary or text files byte-by-byte and displays differing file offsets, mismatch counts, and byte values in hex or decimal.
- **Syntax**: `comp <file1> <file2> [/d] [/a] [/n=count]`
- **Flags**:
  - `/d`: Display differences in decimal numbers rather than hexadecimal.
  - `/a`: Display differences as ASCII characters.
  - `/n=count`: Compare up to the specified mismatch count (default: 10).
- **Example**: `comp bin1.exe bin2.exe /d`

### `diff` (aliases: `fc`, `cmp`)
Compares two files line-by-line and highlights additions, deletions, and differences.
- **Syntax**: `diff <file1> <file2>`
- **Example**: `diff config.orig.ini config.ini`

### `dos2unix`
Converts Windows CRLF (`\r\n`) line endings in a text file to POSIX LF (`\n`).
- **Syntax**: `dos2unix <filename>`
- **Example**: `dos2unix deploy.sh`

### `findstr` (alias: `grep`)
Searches files or standard input for lines matching a pattern or string.
- **Syntax**: `findstr [/b] [/e] [/s] [/i] [/x] [/v] [/n] [/m] [/c:string] <pattern> [file ...]`
- **Flags**:
  - `/b`: Match pattern if at the beginning of a line.
  - `/e`: Match pattern if at the end of a line.
  - `/s`: Search for matching files in the current directory and all subdirectories.
  - `/i`: Case-insensitive search.
  - `/x`: Print lines that match exactly (`/b` and `/e`).
  - `/v`: Invert match (print only lines that do NOT match).
  - `/n`: Print line numbers preceding each matching line.
  - `/m`: Print only the filename if a file contains a match.
  - `/c:<string>`: Treat string literally as search pattern.
- **Notes**:
  - Supports wildcard file patterns (`*.txt`, `src\*.c`) and dynamic file lists.
  - When invoked as `findstr`, if no matches are found across input streams or files, emits an explicit diagnostic error message (`FINDSTR: Pattern not found: <pattern>`) with exit code 1.
  - When invoked as `grep`, silent return with exit code 1 on non-match is preserved for standard UNIX compatibility.
- **Examples**:
  - `findstr /i /n "error" server.log`
  - `findstr /s /m "TODO" *.c`
  - `findstr /b /i "warning" *.log`

### `head`
Outputs the first *N* lines of a file or standard input.
- **Syntax**: `head [-n count] [file]`
- **Example**: `type server.log | head -n 20`

### `hexdump` (alias: `xxd`)
Produces a hexadecimal and ASCII side-by-side dump of binary or text data.
- **Syntax**: `hexdump [-l length] [file]`
- **Example**: `hexdump -l 128 firmware.bin`

### `ini`
Reads, queries, or sets keys and sections in standard Windows `.ini` configuration files.
- **Syntax**:
  - `ini get <file.ini> <section> <key>`
  - `ini set <file.ini> <section> <key> <value>`
- **Example**: `ini get config.ini database host`

### `json` (alias: `jq`)
Parses JSON from a file or standard input and queries values by dot-notation object paths or array indexes.
- **Syntax**: `json <key_path> [file.json]`
- **Example**: `json user.profile.email response.json`

### `more` (alias: `less`)
Paginates text output one screen at a time with interactive scrolling prompts.
- **Syntax**: `more [file]`
- **Example**: `type large_manual.txt | more`

### `nl`
Numbers lines of text from a file or standard input.
- **Syntax**: `nl [file]`
- **Example**: `nl main.c`

### `printf`
Formats and prints text using standard C-style escape sequences (`\n`, `\t`, `\xHH`) and format specifiers (`%s`, `%d`, `%x`).
- **Syntax**: `printf <format_string> [arguments ...]`
- **Example**: `printf "Status: %s\tCode: %04d\n" OK 200`

### `rev`
Reverses the character order of each line from standard input or a file.
- **Syntax**: `rev [file]`
- **Example**: `echo 12345 | rev` (outputs: `54321`)

### `sed`
Stream editor for performing regex-like or literal search-and-replace text transformations.
- **Syntax**: `sed [-i] s/<search>/<replace>/[g] [file]`
- **Flags**:
  - `-i`: In-place file modification.
  - `g`: Global replacement across every occurrence on each line.
- **Example**: `sed -i s/localhost/127.0.0.1/g settings.conf`

### `sort`
Sorts lines of text from a file or standard input. Fully compatible with Windows `cmd.exe` `sort.exe` options and formatting conventions while preserving Unix extension flags.
- **Syntax**: `sort [/r] [/+n] [/o outputfile] [-u] [-n] [-i] [drive:][path]filename`
- **Flags**:
  - `/r`, `/reverse`, `-r`: Reverse sort order (Z to A, 9 to 0).
  - `+n`, `+offset`, `/+n`: Specifies 1-based character position to begin each comparison. Lines shorter than `n` characters collate before other lines.
  - `/o outputfile`, `-o outputfile`, `/o:outputfile`: Writes the sorted output directly to the specified file rather than standard output.
  - `-u`, `/u`: Unique lines only (discards duplicate lines from output).
  - `-n`, `/n`: Numeric sort order (sorts numbers by arithmetic value).
  - `-i`, `/i`: Ignore case completely during comparison.
  - `/?`: Displays help and usage information.
- **Examples**:
  - `sort /r data.txt`
  - `sort /+15 access.log`
  - `sort records.txt /o sorted_records.txt`
  - `(echo banana && echo apple) | sort /reverse`
  - `type numbers.txt | sort -n -u`

### `strings`
Extracts and prints printable ASCII string sequences (minimum length 4 by default) from binary files.
- **Syntax**: `strings [-n min_len] <binary_file>`
- **Example**: `strings -n 6 bin\cmdc.exe`

### `strip` (alias: `trim`)
In-place whitespace and line-break sanitizer utility with full FreeDOS functional parity. Removes trailing whitespace, trailing blank lines, and normalizes CRLF line endings.
- **Syntax**: `strip [/t] [/b] [/c] <file ...>` or `trim [/t] [/b] [/c] <file ...>`
- **Flags**:
  - `/t`: Strip trailing spaces and tabs from every line.
  - `/b`: Strip trailing blank/empty lines at end of file.
  - `/c`: Normalize line endings to Windows standard CRLF (`\r\n`).
  - Running without switches enables all three sanitizations.
- **Example**: `strip /t /b source.c headers.h`

### `tail`
Outputs the last *N* lines of a file or standard input.
- **Syntax**: `tail [-n count] [file]`
- **Example**: `tail -n 50 debug.log`

### `tee`
Duplicates standard input to both standard output and one or more target files.
- **Syntax**: `tee [-a] <file>`
- **Flags**:
  - `-a`: Append to destination file rather than overwriting.
- **Example**: `build.bat | tee -a build.log`

### `tr`
Translates, squeezes, or deletes characters from standard input.
- **Syntax**: `tr [-d] <set1> [set2]`
- **Flags**:
  - `-d`: Delete characters in `set1`.
- **Example**: `echo hello | tr a-z A-Z` (outputs: `HELLO`)

### `type` (alias: `cat`)
Displays the contents of one or more text files to standard output.
- **Syntax**: `type [file ...]`
- **Example**: `type header.h main.c`

### `uniq`
Filters or reports repeated adjacent lines from sorted input.
- **Syntax**: `uniq [-c] [-i] [-d] [file]`
- **Flags**:
  - `-c`: Prefix lines by the number of occurrences.
  - `-i`: Case-insensitive comparison.
  - `-d`: Only print duplicate lines.
- **Example**: `type log.txt | sort | uniq -c`

### `unix2dos`
Converts POSIX LF (`\n`) line endings to Windows CRLF (`\r\n`).
- **Syntax**: `unix2dos <filename>`
- **Example**: `unix2dos README.txt`

### `wc`
Counts lines, words, and byte/character counts from standard input or files.
- **Syntax**: `wc [-l] [-w] [-c] [file]`
- **Flags**:
  - `-l`: Count lines.
  - `-w`: Count words.
  - `-c`: Count bytes.
- **Example**: `wc -l src\modules\*.c`

### `column`
Formats input into aligned multi-column tables, measuring token widths across rows.
- **Syntax**: `column [-t] [-s <delimiter>] [file]`
- **Flags**:
  - `-t`: Format input into aligned columns automatically.
  - `-s <delim>`: Specify column delimiter character(s) (e.g. `-s,` for CSV). Defaults to whitespace.
- **Example**: `(echo name,age,city && echo alice,30,newyork) | column -s, -t`

### `envsubst`
Substitutes environment variable references in `$VAR` or `${VAR}` format into text streams or template files. Supports `$$` to produce a literal dollar sign.
- **Syntax**: `envsubst [file]`
- **Example**: `cat config.template | envsubst > config.yaml`

### `ts`
Prepends real-time ISO-8601 or custom timestamps to each line of a streaming pipe with unbuffered stdout flushing.
- **Syntax**: `ts [format] [file]`
- **Format**: Default: `[%Y-%m-%d %H:%M:%S]` or custom format string (e.g. `ts "[%H:%M:%S]"`).
- **Example**: `ping 1.1.1.1 | ts`

---

## 3. Archives & Compression

### `gzip` (alias: `gunzip`)
Compresses or decompresses files using the standard RFC 1952 Gzip container and RFC 1951 Deflate engine.
- **Syntax**: `gzip [-d] [-k] <file>`
- **Flags**:
  - `-d`: Decompress (`.gz` -> original file).
  - `-k`: Keep original input file after compression/decompression.
- **Example**:
  - `gzip data.csv` (creates `data.csv.gz`)
  - `gunzip -k data.csv.gz` (restores `data.csv`, preserving archive)

### `tar`
Creates, lists, or extracts standard POSIX `ustar` tarball archives.
- **Syntax**:
  - `tar -cf <archive.tar> <files_or_directories ...>` (Create)
  - `tar -tf <archive.tar>` (List contents)
  - `tar -xf <archive.tar> [-C destination]` (Extract)
- **Example**:
  - `tar -cf release.tar bin\ docs\`
  - `tar -xf release.tar -C C:\Deployment\`

### `zip`
Compresses files and entire directory trees into a standard `.zip` archive.
- **Syntax**: `zip [-r] <archive.zip> <files_or_directories ...>`
- **Flags**:
  - `-r`: Recursively include subdirectories and files.
- **Example**: `zip -r backup.zip src\ config\ *.md`

### `unzip`
Inspects or extracts files from a `.zip` archive with built-in path-traversal (Zip-Slip) security sanitization.
- **Syntax**: `unzip [-l] <archive.zip> [-d destination]`
- **Flags**:
  - `-l`: List files inside archive without extracting.
  - `-d`: Target directory for extracted files.
- **Example**: `unzip -l backup.zip`

---

## 4. Cryptography, Checksums & Encoding

### `base64`
Encodes binary/text data to RFC 4648 Base64 or decodes Base64 data back to raw bytes.
- **Syntax**: `base64 [-d] [file]`
- **Flags**:
  - `-d`: Decode Base64 input.
- **Example**: `echo Administrator:Pass | base64`

### `crc32`
Computes the IEEE 802.3 32-bit cyclic redundancy check checksum of a file.
- **Syntax**: `crc32 <file>`
- **Example**: `crc32 firmware.bin`

### `md5`
Computes the RFC 1321 MD5 128-bit cryptographic hash digest of a file.
- **Syntax**: `md5 <file>`
- **Example**: `md5 package.iso`

### `random`
Generates a cryptographically seeded pseudo-random integer between minimum and maximum bounds (inclusive).
- **Syntax**: `random [min] [max]`
- **Example**: `random 1000 9999`

### `sha256` (alias: `checksum`)
Computes the FIPS 180-4 SHA-256 256-bit cryptographic hash digest of a file.
- **Syntax**: `sha256 <file>`
- **Example**: `sha256 bin\cmdc.exe`

### `uuidgen`
Generates a canonical RFC 4122 version 4 random UUID string.
- **Syntax**: `uuidgen`
- **Example**: `uuidgen` (outputs: `4b09c54e-4b2e-4efb-8664-9271a2eb3a9c`)

---

## 5. Networking & Connectivity Diagnostics

### `arp`
Displays the system IPv4-to-physical (MAC) address translation table.
- **Syntax**: `arp [-a]`
- **Example**: `arp -a`

### `curl` (aliases: `http`, `wget`, `fetch`)
Transfers data to or from HTTP/HTTPS servers using standard WinINet secure transport.
- **Syntax**: `curl [-X method] [-H "Header: value"] [-d "body"] [-o file] <url>`
- **Flags**:
  - `-X`: HTTP verb (GET, POST, PUT, DELETE, HEAD). Default is GET.
  - `-H`: Custom HTTP request header.
  - `-d`: Request body payload for POST/PUT.
  - `-o`: Save response payload directly to a file.
- **Example**: `curl -o release.json https://api.github.com/repos/user/project/releases/latest`

### `dns` (aliases: `nslookup`, `resolve`)
Performs DNS hostname-to-IP resolution using standard Winsock `getaddrinfo`.
- **Syntax**: `dns <hostname>`
- **Example**: `dns github.com`

### `ipconfig` (alias: `ifconfig`)
Queries and displays all network adapter configurations, IPv4/IPv6 addresses, subnet masks, default gateways, and DNS telemetry. Fully compatible with Windows `cmd.exe` `ipconfig.exe` options and formatting conventions.
- **Syntax**: `ipconfig [/all] [/flushdns] [/displaydns] [/?] [adapter_pattern]`
- **Flags**:
  - `/all`: Display full configuration information including Host Name, Node Type, Physical (MAC) Address, DHCP, and DNS servers.
  - `/flushdns`: Purges the local DNS Resolver Cache.
  - `/displaydns`: Displays the contents of the DNS Resolver Cache.
  - `/?`: Displays help and usage information.
  - `adapter_pattern`: Optional connection name filter supporting wildcards (`*` and `?`).
- **Examples**:
  - `ipconfig`
  - `ipconfig /all`
  - `ipconfig Wi*`
  - `ipconfig /flushdns`

### `netstat`
Inspects active TCP network connections, listening ports, and owning Process IDs (PIDs).
- **Syntax**: `netstat [-a]`
- **Flags**:
  - `-a`: Show all listening sockets and established connections.
- **Example**: `netstat -a`

### `ping`
Sends ICMP echo request packets to a remote host or IP address and measures round-trip latency.
- **Syntax**: `ping [-n count] <hostname_or_ip>`
- **Flags**:
  - `-n`: Number of ICMP requests to transmit (default: 4).
- **Example**: `ping -n 4 8.8.8.8`

### `testport` (alias: `nc`)
Performs a direct TCP socket connection test against a remote host and port, reporting connectivity status and connection latency.
- **Syntax**: `testport <host> <port>`
- **Example**: `testport 192.168.1.100 22`

---

## 6. System Diagnostics & Process Administration

### `date` / `time`
Prints the current system date and high-resolution local time.
- **Syntax**: `date` / `time`
- **Example**: `date`

### `debug`
Interactive hex machine debugger and memory inspector originating from MS-DOS and PC-DOS. Allows inspecting memory buffers, dumping hex bytes, entering and modifying bytes, filling memory regions, searching byte patterns, inspecting processor architecture and registers, and writing modified buffers to disk.
- **Syntax**: `debug [file]`
- **Commands**:
  - `d [offset] [length]`: Dump memory/file contents in hex and ASCII.
  - `e <offset> <bytes ...>`: Enter byte sequence into buffer.
  - `f <offset> <length> <byte>`: Fill memory region with a constant byte.
  - `s <offset> <length> <pattern>`: Search for ASCII string or hex pattern.
  - `r`: Display architecture, processor count, page size, and memory stats.
  - `w [filename]`: Write buffer to disk.
  - `q`: Quit debugger.
- **Example**: `debug firmware.bin`

### `df` (alias: `drives`)
Displays all attached volume drives, file system types (NTFS, FAT32), total capacity, and free available storage.
- **Syntax**: `df`
- **Example**: `df`

### `hostname`
Displays the local Windows computer hostname.
- **Syntax**: `hostname`
- **Example**: `hostname`

### `kill`
Terminates a running process by its numeric Process ID (PID) or executable name.
- **Syntax**: `kill [-f] <pid|process_name>`
- **Flags**:
  - `-f`: Force immediate termination.
- **Example**: `kill 14820` or `kill -f notepad.exe`

### `mem`
Displays an authentic DOS-style breakdown of 64-bit Windows system memory (Physical RAM, Pagefile / Commit Charge, Virtual Address Space) and CommandCore shell process telemetry (Working Set, Peak Working Set, Private Bytes, Handle count).
- **Syntax**: `mem [/c|/d]`
- **Example**: `mem`

### `osver`
Displays the underlying Windows operating system version, build number, and kernel architecture.
- **Syntax**: `osver`
- **Example**: `osver`

### `ps`
Lists all running system processes with Process IDs (PIDs), thread counts, and executable names. Supports optional text filtering.
- **Syntax**: `ps [filter]`
- **Example**: `ps clang`

### `tasklist`
Displays currently running processes in Windows `cmd` format with full support for `/M`, `/SVC`, `/V`, `/FI`, `/FO`, `/NH`, `/S`, `/U`, `/P`, and `/?` qualifiers.
- **Syntax**: `tasklist [/S system [/U username [/P [password]]]] [/M [module] | /SVC | /V] [/FI filter] [/FO TABLE|LIST|CSV] [/NH]`
- **Example**: `tasklist /V /FI "STATUS eq RUNNING" /FO CSV`

### `taskkill`
Terminates processes by PID (`/PID`), image name (`/IM`), or filter (`/FI`) with support for `/T` (process tree) and `/F` (forceful termination).
- **Syntax**: `taskkill [/S system [/U username [/P [password]]]] { [/FI filter] [/PID processid | /IM imagename] } [/T] [/F]`
- **Example**: `taskkill /F /IM notepad.exe /T`

### `reg`
Queries, sets, or deletes keys and values in the Windows Registry.
- **Syntax**:
  - `reg query <key_path> [/v <value_name>]`
  - `reg add <key_path> /v <value_name> /t <REG_SZ|REG_DWORD> /d <data>`
  - `reg delete <key_path> [/v <value_name>] [/f]`
- **Example**: `reg query "HKCU\Software\Microsoft\Windows\CurrentVersion\Run"`

### `services` (alias: `sc`)
Lists installed Windows system services, service display names, and their execution state (RUNNING, STOPPED).
- **Syntax**: `services [filter]`
- **Example**: `services wuauserv`

### `shutdown`
Initiates a system shutdown, reboot, or aborts a pending shutdown sequence.
- **Syntax**: `shutdown [/s|/r|/a] [/t seconds]`
- **Flags**:
  - `/s`: Power off system.
  - `/r`: Restart system.
  - `/a`: Abort pending shutdown.
  - `/t`: Delay in seconds.
- **Example**: `shutdown /a`

### `sysinfo` (aliases: `free`, `uptime`)
Displays system uptime, physical memory total/free/utilization statistics, and processor architecture.
- **Syntax**: `sysinfo`
- **Example**: `sysinfo`

### `whoami`
Displays the currently logged-on Windows domain and username.
- **Syntax**: `whoami`
- **Example**: `whoami`

### `sudo` (alias: `elevate`)
Executes a command or opens an interactive CommandCore shell with elevated Administrator privileges via a native Windows User Account Control (UAC) prompt.
- **Syntax**: `sudo [command ...]` or `elevate [command ...]`
- **Details**: Uses `ShellExecuteExW` with verb `runas`. When a command is passed, runs `cmdc.exe /c <command>` elevated, monitors execution, and captures the process exit code. If run without arguments, spawns an elevated CommandCore console.
- **Example**: `sudo net stop wuauserv`

---

## 7. Job Control & Process Synchronization

### Trailing `&` (Background Execution Operator)
Executes an external binary, script, or built-in command asynchronously in the background. CommandCore adds the job to the internal job table and prints `[job_id] process_id`.
- **Syntax**: `<command> &`
- **Example**:
  - `sleep 5 &`
  - `cmdc.exe /c "ping -n 10 127.0.0.1" &`

### `jobs`
Lists all background jobs tracked by the current shell session with Job ID, status (`Running`, `Stopped`, `Done`), PID, and original command line.
- **Syntax**: `jobs`
- **Example Output**:
  ```text
  [1]+  Running    (PID: 4988)  sleep 10
  [2]-  Running    (PID: 5120)  ping 127.0.0.1 -n 30
  ```

### `fg`
Brings a background or suspended job to the foreground, prints its command line, resumes thread execution if stopped, and waits for process completion. Ctrl+C delegates an interrupt to the foreground job.
- **Syntax**: `fg [%job_id]`
- **Arguments**:
  - `%job_id` or `job_id`: Target job number. If omitted, targets the current job (`+`).
- **Example**: `fg %1`

### `bg`
Resumes a suspended job in the background and prints `[id]+ command &`.
- **Syntax**: `bg [%job_id]`
- **Example**: `bg %1`

### `wait`
Synchronizes the shell by waiting for background processes to finish.
- **Syntax**: `wait [%job_id | pid ...]`
- **Behavior**:
  - With no arguments: Waits for **all** currently active background jobs to complete.
  - With arguments: Waits specifically for the specified job IDs or operating system PIDs.
- **Example**: `wait %1` or `wait`

### `detach`
Spawns an autonomous background process detached from the console session (OS/2 style). The detached process has no attached console window, does not inherit standard handles, and continues running independently even after CommandCore terminates.
- **Syntax**: `detach <command ...>`
- **Example**: `detach python -m http.server 8080`

---

## 8. Shell Environment, Scripting & Configuration

### `alias` / `unalias`
Defines shorthand command aliases, lists all defined aliases, or removes an alias.
- **Syntax**:
  - `alias [name=value]`
  - `unalias <name>`
- **Example**:
  - `alias ll=dir /w`
  - `unalias ll`

### `assoc` / `ftype`
Queries or modifies Windows file extension associations and registered file type open commands.
- **Syntax**:
  - `assoc [.ext[=fileType]]`
  - `ftype [fileType[=openCommand]]`
- **Example**: `assoc .py`

### `beep`
Generates a hardware tone through the system audio speaker with specified frequency and duration.
- **Syntax**: `beep [frequency_hz] [duration_ms]`
- **Example**: `beep 800 250`

### `calc` (alias: `bc`)
Evaluates floating-point, fractional arithmetic, power/exponentiation, mathematical functions, and constants. Also reads expressions from stdin pipelines.
- **Syntax**: `calc [-p <precision>] <expression>`
- **Supported Operators**: `+`, `-`, `*`, `/`, `%` (modulo), `^` or `**` (power), `(`, `)`
- **Functions**: `sqrt(x)`, `abs(x)`, `sin(x)`, `cos(x)`, `tan(x)`, `log(x)`, `log10(x)`, `exp(x)`, `round(x)`, `floor(x)`, `ceil(x)`
- **Constants**: `pi` (3.14159265...), `e` (2.71828182...)
- **Flags**:
  - `-p <n>`: Formats output rounded to `n` decimal places.
- **Examples**:
  - `calc 100 * 45 / 3.1415` -> `1432.436734`
  - `calc -p 2 22 / 7` -> `3.14`
  - `calc sqrt(144) + 2.5 ** 3` -> `27.625`
  - `echo 2.5 * 4 | calc` -> `10`
  - `bc 10 / 4` -> `2.5`

### `expr`
Evaluates integer and fractional mathematical expressions.
- **Syntax**: `expr <expression>`
- **Example**: `expr 5.5 + 3.2` -> `8.7`

### `chcp`
Displays or modifies the active console code page.
- **Syntax**: `chcp [codepage_number]`
- **Example**: `chcp 65001` (sets UTF-8 code page)

### `choice`
Prompts the user to make a single-key choice from a specified list of valid keys.
- **Syntax**: `choice [/c choices] [/m message]`
- **Example**: `choice /c YN /m "Do you want to proceed?"`

### `clip` / `paste`
Interacts directly with the Windows system clipboard without third-party utilities.
- **Syntax**:
  - `clip [file]` (Copies stdin or file contents to clipboard)
  - `paste` (Outputs clipboard contents to stdout)
- **Example**: `cat id_rsa.pub | clip`

### `cls` (alias: `clear`)
Clears the active console screen buffer.
- **Syntax**: `cls`
- **Example**: `cls`

### `color`
Sets console foreground and background colors using standard Windows 2-digit hex attributes (e.g. `0A` = black background, light green text).
- **Syntax**: `color [hex_attribute]`
- **Example**: `color 0A`

### `command`
Executes a command or queries utility location/type bypassing user-defined shell functions (POSIX standard).
- **Syntax**:
  - `command <utility> [argument ...]`
  - `command -v <utility ...>`
  - `command -V <utility ...>`
- **Flags**:
  - `-v`: Writes the pathname of the utility if external, the alias definition if aliased, or the utility name if a shell builtin or shell function. Returns exit code 0 if found, 1 if not found.
  - `-V`: Writes a verbose description of how the command would be interpreted (e.g. `echo is a shell builtin`, `my_fn is a shell function`, `cmd is C:\path\cmd.exe`).
  - *(none)*: Runs the specified command directly, bypassing any user-defined shell function with the same name.
- **Examples**:
  - `if command -v git >/dev/null 2>&1; then echo "git found"; fi`
  - `command -V ls`
  - `command echo "Runs builtin echo even if echo() function is defined"`

### `cursor`
Console cursor appearance and visibility control utility with CommandCore console enhancements.
- **Syntax**: `cursor [BLOCK | UNDERLINE | LINE | ON | OFF | SIZE <1-100>]`
- **Options**:
  - `BLOCK`: Sets a full block cursor (100% height).
  - `UNDERLINE`: Sets an underline cursor (25% height).
  - `LINE`: Sets a thin line cursor (10% height).
  - `ON` / `OFF`: Enables or disables cursor visibility.
  - `SIZE <n>`: Sets cursor height percentage (1 to 100).
- **Example**: `cursor block` or `cursor size 50`

### `mode`
Configures console display buffer dimensions (columns and lines), changes active console code pages, or queries console device geometry.
- **Syntax**:
  - `mode con: [/status]`
  - `mode con: cols=<columns> lines=<lines>`
  - `mode con: cp select=<codepage>`
- **Example**:
  - `mode con: cols=120 lines=40`
  - `mode con: /status`

### `msgbox`
Displays a native Windows graphical dialog box (ReactOS style) and sets `ERRORLEVEL` based on the clicked button.
- **Syntax**: `msgbox ["title"] "message" [/ok|/okcancel|/yesno|/yesnocancel|/retrycancel] [/icon:info|warn|error|question]`
- **Exit Codes (`ERRORLEVEL`)**:
  - `1`: OK (`IDOK`)
  - `2`: Cancel (`IDCANCEL`)
  - `4`: Retry (`IDRETRY`)
  - `6`: Yes (`IDYES`)
  - `7`: No (`IDNO`)
- **Example**: `msgbox "Deploy" "Proceed to production?" /yesno /icon:warn`

### `doskey`
Manages command line history, recalls commands, and assigns macros.
- **Syntax**: `doskey [macro_name=macro_definition]`
- **Example**: `doskey np=notepad.exe $*`

### `echo`
Prints messages to standard output or turns command echoing on/off in batch scripts.
- **Syntax**: `echo [ON|OFF|message]`
- **Example**: `echo Hello World`

### `exit`
Terminates the CommandCore shell process with an optional exit code.
- **Syntax**: `exit [/b] [exit_code]`
- **Flags**:
  - `/b`: Exit current batch script only without terminating the parent shell.
- **Example**: `exit 0`

### `for`
Executes a specified command for each item in a set, directory tree, numeric sequence, or file stream.
- **Syntax**:
  - Standard: `for %variable in (set) do <command>`
  - Directories only: `for /d %variable in (set) do <command>`
  - Recursive: `for /r [[drive:]path] %variable in (set) do <command>`
  - Numeric sequence: `for /l %variable in (start,step,end) do <command>`
  - File/Command stream: `for /f ["options"] %variable in (filenameset | "string" | 'command') do <command>`
- **`FOR /F` Options**:
  - `tokens=x,y,m-n,*`: Specifies which tokenized columns are assigned to `%variable` and subsequent variables.
  - `delims=xxx`: Specifies delimiter character set (default: space and tab).
  - `usebackq`: Modifies quoting semantics:
    - Backtick string (`` `command` ``): Executes command and tokenizes its output.
    - Single-quote string (`'literal'`): Tokenizes the literal string content.
    - Double-quote string (`"filename"`): Treats quoted string as a file path containing spaces.
- **Parameter & Variable Modifiers** (usable on `%0`–`%9` and loop variables `%i` / `%%i`):
  - `%~i`: Expands variable stripping surrounding quotation marks.
  - `%~fi`: Expands variable to a fully-qualified path.
  - `%~di`: Expands variable to a drive letter only.
  - `%~pi`: Expands variable to a directory path only.
  - `%~ni`: Expands variable to a file base name only.
  - `%~xi`: Expands variable to a file extension only.
  - `%~si`: Expands variable to a short 8.3 FAT/NTFS path.
  - `%~ai`: Expands variable to file attribute flags.
  - `%~ti`: Expands variable to file last-modification timestamp.
  - `%~zi`: Expands variable to file size in bytes.
  - Combined modifiers: `%~dpi` (drive + path), `%~nxi` (name + extension), `%~dpnxi`.
- **Scripting Engine Capabilities**:
  - **Caret Line Continuation**: A trailing `^` at the end of a script line joins the following physical line into a single logical command buffer.
  - **International Unicode / UTF-8**: Native UTF-8 (with or without BOM) and UTF-16LE script decoding.
- **Examples**:
  - `for /l %i in (1,1,5) do echo Step %i`
  - `for /r %f in (*.c) do echo %~nxf: %~zf bytes`
  - `for /f "usebackq tokens=1,2" %a in (`dir /b`) do echo %a -> %b`

### `gosub` / `return`
Executes structured in-process batch subroutines without spawning subshells or creating new variable scopes. `gosub` pushes the return line and file position onto an internal call stack (up to 64 levels deep) and jumps to `:<label>`. When `return` is reached, execution resumes on the line immediately following `gosub`.
- **Syntax**:
  - `gosub <label>` or `gosub :<label>`
  - `return [exit_code]`
- **Options**:
  - `[exit_code]`: Optional integer return code assigned to `ERRORLEVEL`.
- **Error Handling**:
  - Executing `return` without an active matching `gosub` prints `[CommandCore] RETURN without matching GOSUB.` and sets `ERRORLEVEL` to 1.
- **Example**:
  ```bat
  @echo off
  echo Starting main task...
  gosub :worker
  echo Worker returned with code: %ERRORLEVEL%
  goto :eof

  :worker
  echo Executing subroutine logic...
  return 0
  ```

### `history`
Lists all commands entered in the current interactive session with history index numbers, or manages the persistent history cache.
- **Syntax**: `history [count | -c | -d <index>]`
- **Options**:
  - `history`: Lists entire command history.
  - `history <n>`: Displays only the last `n` commands.
  - `history -c`: Clears all in-memory command history and empties the persistent `.cmdc_history` file.
  - `history -d <index>`: Deletes the command entry at the specified history index.
- **Interactive Shortcut**: Press `Ctrl + R` in the shell to invoke reverse incremental history search (`reverse-i-search`).
- **Security**: Sensitive environment assignments (passwords, tokens, secret keys) are automatically sanitized and masked with `***` prior to disk persistence.
- **Example**: `history 10`

### `pause`
Suspends execution of a batch script until a key is pressed, displaying `Press any key to continue . . .`.
- **Syntax**: `pause`
- **Example**: `pause`

### `prompt`
Customizes the CommandCore shell prompt string supporting standard prompt code tokens:
- `$P`: Current drive and working directory path.
- `$G`: Greater-than sign (`>`).
- `$L`: Less-than sign (`<`).
- `$B`: Pipe symbol (`|`).
- `$A`: Ampersand (`&`).
- `$E`: Escape character (`\x1b`) for ANSI escape formatting.
- `$D`: Current system date (`YYYY-MM-DD`).
- `$T`: Current system time (`HH:MM:SS`).
- `$V`: CommandCore shell version string.
- `$K` / `$k`: Git branch prompt token formatted as ` (branch_name)` using pure Win32 `.git/HEAD` reader without spawning subprocesses (omitted if not in a repository).
- `$*`: Raw Git branch name without surrounding parentheses.
- `$_`: Newline character.
- `$$`: Literal dollar sign.
- **Syntax**: `prompt [text]`
- **Example**: `prompt $P$K$G ` or `prompt $E[32m$P$E[36m$K$E[0m$G `

### `read`
Reads input from standard input and splits it across one or more environment variables using `$IFS` (defaulting to space, tab, and newline).
- **Syntax**: `read [-r] [-s] [-p "prompt"] [-n count] [-d delim] [var1 var2 ...]`
- **Flags**:
  - `-r`: Raw mode (do not treat backslashes `\` as escape characters).
  - `-p <prompt>`: Display prompt string before reading.
  - `-n <count>`: Read at most `count` characters.
  - `-d <delim>`: Continue reading until the first character of `delim` instead of newline.
  - `-s`: Silent mode.
- **Examples**:
  - `read -p "Enter server address: " SERVER_IP`
  - `IFS=: read -r host port path <<< "localhost:8080:/api/v1"`

### `rem` (alias: `::`)
Records comments (remarks) in scripts or the interactive shell without executing any action.
- **Syntax**: `rem [comment_text]` or `:: [comment_text]`
- **Example**: `rem Initialize environment variables`

### `set`
Displays all environment variables, searches by variable prefix, defines variables, prompts for user input (`/p`), or performs 64-bit integer arithmetic evaluation (`/a`).
- **Syntax**:
  - `set` (list all variables)
  - `set <prefix>` (list all variables starting with prefix, e.g. `set P`)
  - `set <VAR>=<value>`
  - `set /p <VAR>=Prompt message: `
  - `set /a <VAR>=<math_expression>`
- **Example**: `set /a TOTAL=(15 + 5) * 4`

### `setlocal` / `endlocal`
Localizes environment variable changes and directory navigation within batch scripts.
- **Syntax**: `setlocal [EnableDelayedExpansion|DisableDelayedExpansion]` / `endlocal`
- **Example**:
  ```bat
  setlocal EnableDelayedExpansion
  set VAR=Initial
  endlocal
  ```

### `setx`
Sets an environment variable persistently in the Windows user or system registry.
- **Syntax**: `setx [/m] <variable_name> <value>`
- **Flags**:
  - `/m`: Set machine-wide (system) variable instead of user profile.
- **Example**: `setx EDITOR cedit`

### `shift`
Shifts the position of replaceable parameters (`%0`–`%9`) in a batch file. Supports an optional starting index `/n` to keep earlier parameters pinned.
- **Syntax**: `shift [/n]`
- **Options**:
  - `/n`: Zero-based index at which shifting begins (0 to 8).
    - Default (`shift` or `shift /1`): Shifts `%1 <- %2`, `%2 <- %3`, etc. leaving `%0` unchanged.
    - `shift /0`: Shifts `%0 <- %1`, `%1 <- %2`, etc.
    - `shift /2`: Leaves `%0` and `%1` unchanged, shifting `%2 <- %3`, `%3 <- %4`, etc.
  - Automatically reconstructs `%*` to reflect remaining arguments.
- **Example**: `shift /2`

### `on error`
Installs an automated runtime error trap that jumps to a label whenever a script command returns a non-zero exit code.
- **Syntax**:
  - `on error goto <label>` or `on error goto :<label>`
  - `on error off`
- **Example**:
  ```bat
  @echo off
  on error goto :failed
  curl -s -f https://example.com/api/data
  echo Download succeeded!
  goto :eof

  :failed
  echo Error encountered (Code: %ERRORLEVEL%). Aborting.
  exit /b 1
  ```

### `trap`
Intercepts signals and script termination events to execute cleanup handlers or commands.
- **Syntax**:
  - `trap "<command>"` `<signal ...>`
  - `trap - <signal ...>` (clears trap for specified signals)
  - `trap` (lists active traps)
- **Supported Signals**:
  - `EXIT`: Executes when the script terminates normally or via `exit /b`.
  - `INT`: Executes when the user interrupts execution (`Ctrl + C`).
  - `ERR`: Executes when any script command produces a non-zero exit code.
- **Example**: `trap "del /q %TEMP%\staging_*.tmp" EXIT INT`

### `sh` (alias: `bash`)
Executes POSIX shell commands or `.sh` script files with variable expansion, line continuations, control flags, POSIX loops, indexed arrays, and shell functions.
- **Syntax**:
  - `sh -c "<command_string>" [$0 $1 ...]`
  - `sh <script.sh> [arguments ...]`
- **Supported Shell Features**:
  - **Trailing Backslash (`\`)**: Multi-line command continuation.
  - **`set -e` / `set -x` / `set -u` / `set -o pipefail`**: Exit on error (`errexit`), trace execution (`xtrace`), error on unbound variables (`nounset`), and propagate pipeline stage failures (`pipefail`).
  - **Parameter & Array Expansion**: `${VAR:-default}`, `${VAR:=default}`, `${VAR:+alternative}`, `${#VAR}` (string length), trimming (`${VAR#pattern}`, `${VAR##pattern}`, `${VAR%pattern}`, `${VAR%%pattern}`), substring slicing (`${VAR:offset:length}`), pattern replacement (`${VAR/pat/rep}`, `${VAR//pat/rep}`, `${VAR/#pat/rep}`, `${VAR/%pat/rep}`), case modifiers (`${VAR^^}`, `${VAR^}`, `${VAR,,}`, `${VAR,}`), and indexed arrays (`arr=(a b c)`, `arr[i]=val`, `${arr[i]}`, `${arr[@]}`, `${#arr[@]}`).
  - **Variable Expansions**: `$VAR`, `${VAR}`, `$?` (last exit code), `$#` (argument count), `$*` / `$@`, `$0` through `$9`, and `\$` escaped dollar.
  - **Control Flow & Compound Blocks**: `if/elif/else/fi`, `case ... in ... esac` (multi-pattern `|` and globbing), `[[ ... ]]` extended tests (`&&`, `||`, `==`, `!=`, `=~`, `-nt`, `-ot`, `-ef`), `for var in list; do ... done`, C-style `for (( init; cond; step )); do ... done`, `while <cond>; do ... done`, `until <cond>; do ... done`, piped compound loops (`cmd | while read -r line; do ...; done`), `{ cmd1; cmd2; }` command groups, `break [N]`, and `continue [N]`.
  - **Shell Functions & Built-ins**: `func() { ... }`, `local`, `return [code]`, `command` (`-v`/`-V`), `eval`, `readonly`, `getopts` (`OPTIND`/`OPTARG`), `mktemp` (`-d`/`-p`/`-t`), `awk` (`-F`/`-v`/`BEGIN`/`END`), and inline prefix assignments (`IFS=: read a b`).
  - **Here-Docs & Here-Strings**: `<< EOF`, `<<- EOF`, `<< 'EOF'`, and `cmd <<< "string"`.
  - **Command Substitution & Arithmetic**: `$(command)`, `` `command` ``, `$((expression))` (including ternary `cond ? a : b`, `+=`, `++`/`--`), `(( expr ))`, and `let`.
- **Examples**:
  - `sh -c "echo Current user: $USERNAME, Port: ${PORT:-8080}"`
  - `sh -c "seq 1 3 | while read -r n; do echo Item $n; done"`
  - `sh build.sh --release`

### `sleep` (alias: `timeout`)
Pauses execution for a specified number of seconds.
- **Syntax**: `sleep <seconds>`
- **Example**: `sleep 2`

### `start`
Spawns a program, file, document, or URL in a separate window or background process.
- **Syntax**: `start ["title"] [/b] [/wait] <command>`
- **Flags**:
  - `/b`: Run without creating a new console window.
  - `/wait`: Wait for application to finish before returning.
- **Example**: `start https://github.com`

### `timeit`
Executes a command and measures its execution elapsed duration in milliseconds.
- **Syntax**: `timeit <command ...>`
- **Example**: `timeit find . -name "*.log"`

### `timer`
Controls up to 10 persistent, high-precision hardware stopwatches (IDs 0–9, default: 1) using `QueryPerformanceCounter` (ReactOS/4DOS style). Enables multi-step profiling across separate script lines and interactive sessions.
- **Syntax**: `timer [id] [on|off|elapsed|reset]`
- **Subcommands**:
  - `on` / `start`: Starts or resumes the stopwatch.
  - `off` / `stop`: Stops the stopwatch and prints formatted elapsed time (`HH:MM:SS.mmm`).
  - `elapsed`: Queries the current split without stopping.
  - `reset`: Clears the stopwatch.
- **Example**:
  - `timer 1 on`
  - `timer 1 off`

### `title`
Sets the console window title bar text.
- **Syntax**: `title <new_window_title>`
- **Example**: `title CommandCore Development Console`

### `unset`
Removes an environment variable from the active process table.
- **Syntax**: `unset <variable_name>`
- **Example**: `unset TEMP_FLAG`

### `ver`
Displays the official CommandCore version and copyright information.
- **Syntax**: `ver`
- **Example**: `ver`

### `watch`
Periodically executes a command at a defined interval (default: 2.0s) and displays the refreshed output in the console.
- **Syntax**: `watch [-n seconds] <command ...>`
- **Example**: `watch -n 1 netstat -a`

---

## 9. Console Text Editor (`cedit`)

CommandCore includes an integrated, full-screen interactive TUI text editor:

- **Launch Syntax**: `cedit [filename]` (alias: `edit`)
- **Keybindings**:
  - `Ctrl + S`: Save file.
  - `Ctrl + Q` / `ESC`: Quit editor (prompts to confirm if changes are unsaved).
  - `Ctrl + F`: Search for string in document.
  - Arrow keys: Navigate cursor.
- **Syntax Highlighting (18 Languages)**:
  - Automatically identifies file extensions and applies colorized formatting for keywords, strings, comments, numbers, preprocessor directives, and tags across:
    - **C & C++** (`.c`, `.h`, `.cpp`, `.cxx`, `.cc`, `.hpp`, `.hxx`, `.hh`)
    - **C#** (`.cs`)
    - **Java** (`.java`)
    - **Swift** (`.swift`)
    - **Objective-C** (`.m`, `.mm`)
    - **Go** (`.go`)
    - **Rust** (`.rs`)
    - **BASIC** (`.bas`, `.vbs`, `.vb`)
    - **Pascal** (`.pas`, `.pp`, `.inc`)
    - **Fortran** (`.f`, `.for`, `.f90`, `.f95`, `.f03`, `.f08`)
    - **COBOL** (`.cbl`, `.cob`, `.cpy`)
    - **HTML & XML** (`.html`, `.htm`, `.xml`, `.xsd`, `.svg`, `.xaml`)
    - **SQL** (`.sql`)
    - **Batch & CMD** (`.bat`, `.cmd`)
    - **Shell** (`.sh`, `.bash`, `.zsh`)
- **Scriptable Modes**:
  - `cedit -w <file>`: Read standard input and write to file.
  - `cedit -a <file>`: Read standard input and append to file.

---

## 10. Pipeline Syntax, Redirection & Parser Mechanics

CommandCore features a high-performance tokenizer state machine supporting POSIX and DOS shell idioms:

### Pipeline Execution
- Supports multi-stage streaming pipelines separated by `|` (up to 32 concurrent stages).
- Implemented with pure Win32 anonymous pipes (`CreatePipe`) without temporary disk files, enabling true parallel concurrent streaming and zero disk I/O overhead.
- Quoted strings (`"alpha | beta"`) and caret-escaped characters (`^|`) protect literal pipe characters from splitting stages.
- Parenthesized groups can participate in pipelines: `(echo row1 && echo row2) | grep row`.

### File & Descriptor Redirection
- **Standard Output**: `> file` (overwrite) and `>> file` (append), or `1> file` / `1>> file`.
- **Standard Input**: `< file` (redirects stdin from file).
- **Standard Error**: `2> file` (redirects stderr) and `2>> file` (appends stderr).
- **Descriptor Merging & Duplication**:
  - `2>&1` or `>&1`: Merges standard error into standard output.
  - `1>&2` or `>&2`: Routes standard output into standard error.
- **Combined Redirection**: Commands support simultaneous input and output redirection in any position: `tr a-z A-Z < input.txt > output.txt`.
- **Parenthesized Group Redirection**:
  - Entire command groups can be redirected together: `(dir && ver) > log.txt 2>&1`.

### Caret (`^`) Escaping
- Outside quotes, the caret `^` escapes the immediately following character as a literal:
  - `^^` -> produces a single literal `^`
  - `^|` -> treats `|` as a literal character rather than a pipeline separator
  - `^>` / `^<` -> treats `>` and `<` as literals rather than redirection operators
  - `^&` -> treats `&` as literal rather than background or conditional chaining
  - `^(` / `^)` -> treats parentheses as literal characters

### Extended Long Path Support (>260 Characters)
- CommandCore uses dynamic `MAX_PATH_LEN` (4096) buffers throughout all core file manipulation, text filtering, archive, and crypto engines.
- Paths longer than the traditional Win32 260-character limit are automatically resolved and prefixed with the extended-length identifier (`\\?\`) where appropriate, enabling deep directory traversal and file manipulation without truncation.

### Direct CLI Command Invocation
- Commands can be invoked directly from external terminals or scripts without explicitly prefixing `/c`:
  - `cmdc ver` -> runs `ver` and exits
  - `cmdc cedit document.txt` -> directly launches the editor
  - `cmdc dir src` -> outputs directory listing and exits
  - Existing `.bat`, `.cmd`, and `.sh` files on disk are automatically executed as scripts.

---

## 11. POSIX Shell Script Runner (`sh`, `bash`) & Windows Compatibility Shims

CommandCore includes a native Windows POSIX `.sh` script execution engine designed to execute cross-platform build, setup, and test scripts (`build.sh`, `setup.sh`) without requiring Git Bash, MSYS2, Cygwin, or WSL:

### Invocation & Commands
- **Inline Script Execution**: `sh -c "<command>"` or `bash -c "<command>"`
- **File Execution**: `sh script.sh [args...]` or `cmdc script.sh`
- **Dot-Sourcing**: `source script.sh [args...]` or `. script.sh [args...]` executes the target script directly within the current process environment without spawning a separate subshell, persisting all exported environment variables.
- **Relative Tool Execution**: `./tool` or `.\tool` resolves against `tool.sh`, `tool.bat`, `tool.cmd`, or extensionless scripts containing a shebang (`#!/bin/sh` or `#!/bin/bash`).

### Control Flow & Conditional Blocks
- **Multi-line and Single-line `if / then / elif / else / fi`**: Full POSIX conditional branching supporting arbitrary test commands and nested blocks:
  ```sh
  if [ "$BUILD_TYPE" = "release" ]; then
      CFLAGS="-O3"
  elif [ "$BUILD_TYPE" = "debug" ]; then
      CFLAGS="-g"
  else
      echo "Unknown build type"
      exit 1
  fi
  ```
- **Compound `[` / `test` & `[[ ... ]]` Expressions**: Supports `-a` / `&&`, `-o` / `||`, `!`, parenthesized groups `( ... )`, wildcard pattern matching (`==`, `!=`), substring/regex matching (`=~`), lexical `<` and `>`, 64-bit integer comparisons (`-eq`, `-ne`, `-gt`, `-ge`, `-lt`, `-le`), and file predicates (`-e`, `-f`, `-d`, `-s`, `-r`, `-w`, `-x`, `-L`, `-h`).
- **`case <word> in ... esac` Pattern Matching**: Multi-branch wildcard pattern dispatch (`*`, `?`, `pat1|pat2)`) in both multi-line and single-line scripts:
  ```sh
  case "$ARCH" in
      x64|amd64) TARGET="x86_64" ;;
      arm*)      TARGET="aarch64" ;;
      *)         TARGET="unknown" ;;
  esac
  ```
- **Standalone Arithmetic `(( expr ))` & `let`**: Supports C-style arithmetic statements including pre/post `++`/`--`, compound assignments (`+=`, `-=`, `*=`, `/=`, `%=`, `=`), relational/equality operators, and logical `&&`/`||`.
- **Single-Line Compound Conditionals**: Supports inline conditionals formatted as `if <cond>; then <cmd>; [else <cmd>;] fi` (e.g. in `sh -c`).

### POSIX Loops (`for`, `while`, `until`)
- **`for` Loops**: Iterates over explicit word lists or wildcard glob patterns (e.g., `*.c`, `*.txt`). Supports both multi-line scripts and single-line compound lines:
  ```sh
  for item in apple banana cherry; do
      echo fruit=$item
  done

  # Single-line syntax with wildcard matching:
  for f in *.h; do echo Header: $f; done
  ```
- **`while` Loops**: Evaluates condition command before each iteration, continuing until non-zero status:
  ```sh
  count=3
  while [ $count -gt 0 ]; do
      echo count=$count
      count=$((count - 1))
  done
  ```
- **`until` Loops**: Evaluates condition command before each iteration, continuing until zero status:
  ```sh
  retry=0
  until [ $retry -ge 3 ]; do
      retry=$((retry + 1))
  done
  ```
- **Loop Control**: `break [N]` terminates `N` enclosing loop levels (default: 1); `continue [N]` skips to the next iteration of the `N`-th enclosing loop.

### Shell Functions
- **Definition Syntax**: Supports standard POSIX and Bash declaration syntax:
  ```sh
  # POSIX syntax:
  calc_total() {
      item_price=$1
      qty=$2
      return $((item_price * qty))
  }

  # Bash syntax:
  function greet {
      echo "Hello, $1!"
  }
  ```
- **Positional Parameter Isolation**: Functions receive their own isolated argument frames (`$1` through `$9`, `$#`, `$@`, `$*`). Caller arguments are automatically saved on call and restored on exit.
- **Return Codes**: `return [code]` terminates function execution early and propagates the return code to `$?`.
- **Direct Variable Assignment**: Native `NAME=value` POSIX assignments without requiring `set` or `export`.
- **Single-line Definitions**: Functions defined on a single line can be followed immediately by chained commands:
  ```sh
  greet() { echo greeting=$1; return 7; }; greet Orbit; echo code=$?
  ```

### Here-Documents (`<<`) & Here-Strings (`<<<`)
- **Arbitrary Stream Ingestion (`<<`)**: Captures multi-line text blocks directly to standard input until a closing delimiter line is reached:
  ```sh
  cat << 'EOF' > settings.json
  {
      "service": "api",
      "port": 8080
  }
  EOF
  ```
- **Here-Strings (`<<<`)**: Feeds a single expanded string directly to a command's standard input (`cat <<< "hello"`).
- **Variable Expansion**: Unquoted delimiters (`<< EOF`) expand `$VAR` and `${VAR}` expressions; quoted delimiters (`<< 'EOF'` or `<< "EOF"`) preserve literal text.
- **Leading Tab Stripping**: `<<- EOF` automatically strips leading tab characters from every line.

### Execution Flags
- `set -e` / `set +e` / `set -o errexit`: Abort script execution immediately on non-zero exit code (`errexit`).
- `set -x` / `set +x` / `set -o xtrace`: Trace and print executed commands prefixed with `+ ` (`xtrace`).
- `set -u` / `set +u` / `set -o nounset`: Treat unset/unbound variables during expansion as an error and abort the current command/script (`nounset`).
- `set -o pipefail` / `set +o pipefail`: Return the rightmost non-zero exit code across all stages of a pipeline, or `0` only if all stages succeed.

### Parameter Expansions
- **String Length**: `${#VAR}`
- **Default Values**: `${VAR:-default}` (expand default) and `${VAR:=default}` (assign & expand default).
- **Alternative Values**: `${VAR:+alt}`
- **Error If Unset**: `${VAR:?message}`
- **Prefix Trimming**: `${VAR#pattern}` (shortest) and `${VAR##pattern}` (longest).
- **Suffix Trimming**: `${VAR%pattern}` (shortest) and `${VAR%%pattern}` (longest).
- **Substring Slicing**: `${VAR:offset:length}` and `${VAR:offset}`.

### Process Substitution (`<(command)`)
Streams the standard output of a subcommand asynchronously through anonymous Win32 named pipes (`\\.\pipe\cmdc_procsub_<pid>_<seq>`), allowing commands that accept file paths to consume live command outputs.
- **Syntax**: `<(command)`
- **Mechanism**: Dedicated background worker threads stream captured stdout into named pipes with execution depth guards preventing premature pipe cleanup.
- **Examples**:
  - `diff <(dir /b dir1) <(dir /b dir2)`
  - `type <(echo Hello From Process Substitution)`

### Windows $\leftrightarrow$ Unix Compatibility Shims
- **`/dev/null` $\to$ `NUL`**: Redirections (`> /dev/null`, `2> /dev/null`, `>/dev/null 2>&1`) automatically redirect to Windows `NUL` without creating rogue directories.
- **`/tmp` $\to$ `%TEMP%`**: Paths directed to `/tmp/...` automatically resolve into the Windows `%TEMP%` directory.
- **Unix Drive Syntax**: Paths formatted as `/c/...` or `/d/...` automatically resolve to `C:\...` or `D:\...`.
- **Environment Bridging**: `$HOME` automatically falls back to `%USERPROFILE%`, and `$USER` falls back to `%USERNAME%`.
- **Line Ending Tolerance**: Automatically strips `\r` line endings, allowing scripts checked out with Windows CRLF line endings to run without error.
