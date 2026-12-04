/*
 * CommandCore (cmdc)
 * Module: cmdc_archive.c - Tar, Zip, Unzip and Gzip Archive Utilities
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_archive.h"
#include "cmdc_core_utils.h"

bool IsPathSafeForExtraction(const wchar_t *baseDir, const wchar_t *relPath) {
    if (!baseDir || !*baseDir) return false;
    if (!relPath || !*relPath) return false;

    /* Reject leading slashes/backslashes (absolute or UNC paths) */
    if (relPath[0] == L'/' || relPath[0] == L'\\') return false;

    /* Strip trailing slashes from relative path */
    if (wcslen(relPath) >= MAX_PATH_LEN) return false;
    wchar_t cleanRel[MAX_PATH_LEN];
    wcscpy_s(cleanRel, _countof(cleanRel), relPath);
    size_t relLen = wcslen(cleanRel);
    while (relLen > 0 && (cleanRel[relLen - 1] == L'/' || cleanRel[relLen - 1] == L'\\')) {
        cleanRel[--relLen] = L'\0';
    }
    if (relLen == 0) return false;

    /* Reject colons to prevent drive-letter or NTFS alternate data stream injection */
    if (wcschr(cleanRel, L':') != NULL) return false;

    /* Reject any '..' path traversal segment and DOS reserved device names */
    const wchar_t *seg = cleanRel;
    while (*seg) {
        if (seg[0] == L'.' && seg[1] == L'.' &&
            (seg[2] == L'/' || seg[2] == L'\\' || seg[2] == L'\0')) {
            return false;
        }
        const wchar_t *next = seg;
        while (*next && *next != L'/' && *next != L'\\') next++;
        size_t segLen = (size_t)(next - seg);
        size_t baseLen = 0;
        while (baseLen < segLen && seg[baseLen] != L'.') baseLen++;
        if (baseLen == 3) {
            if (_wcsnicmp(seg, L"CON", 3) == 0 || _wcsnicmp(seg, L"PRN", 3) == 0 ||
                _wcsnicmp(seg, L"AUX", 3) == 0 || _wcsnicmp(seg, L"NUL", 3) == 0) {
                return false;
            }
        } else if (baseLen == 4) {
            if ((_wcsnicmp(seg, L"COM", 3) == 0 || _wcsnicmp(seg, L"LPT", 3) == 0) &&
                seg[3] >= L'1' && seg[3] <= L'9') {
                return false;
            }
        }
        while (*next == L'/' || *next == L'\\') next++;
        seg = next;
    }

    /* Build combined path and resolve to canonical form */
    wchar_t combined[MAX_PATH_LEN];
    wchar_t canonical[MAX_PATH_LEN];
    wchar_t canonicalBase[MAX_PATH_LEN];

    if (swprintf_s(combined, _countof(combined), L"%s\\%s", baseDir, cleanRel) < 0) return false;
    if (!GetFullPathNameW(baseDir, _countof(canonicalBase), canonicalBase, NULL)) return false;
    if (!GetFullPathNameW(combined, _countof(canonical), canonical, NULL)) return false;

    /* Ensure canonical path starts with canonical base + separator */
    size_t baseLen = wcslen(canonicalBase);
    while (baseLen > 0 && (canonicalBase[baseLen - 1] == L'\\' || canonicalBase[baseLen - 1] == L'/')) {
        canonicalBase[--baseLen] = L'\0';
    }
    if (_wcsnicmp(canonical, canonicalBase, baseLen) != 0) return false;
    if (canonical[baseLen] != L'\\' && canonical[baseLen] != L'\0') return false;

    return true;
}

/* ========================================================================= */
/* POSIX USTAR ARCHIVE (TAR) ENGINE                                          */
/* ========================================================================= */

#pragma pack(push, 1)
typedef struct TarHeader {
    char name[100];
    char mode[8];
    char uid[8];
    char gid[8];
    char size[12];
    char mtime[12];
    char chksum[8];
    char typeflag;
    char linkname[100];
    char magic[6];
    char version[2];
    char uname[32];
    char gname[32];
    char devmajor[8];
    char devminor[8];
    char prefix[155];
    char pad[12];
} TarHeader;
#pragma pack(pop)

static void WriteTarHeader(FILE *archive, const wchar_t *arcPath, uint64_t size, bool isDir) {
    TarHeader hdr;
    memset(&hdr, 0, sizeof(hdr));

    char utf8Name[100] = {0};
    WideCharToMultiByte(CP_UTF8, 0, arcPath, -1, utf8Name, sizeof(utf8Name) - 1, NULL, NULL);
    for (size_t i = 0; utf8Name[i]; i++) if (utf8Name[i] == '\\') utf8Name[i] = '/';
    strncpy_s(hdr.name, sizeof(hdr.name), utf8Name, _TRUNCATE);

    sprintf_s(hdr.mode, sizeof(hdr.mode), "%07o", isDir ? 0755 : 0644);
    sprintf_s(hdr.uid, sizeof(hdr.uid), "%07o", 0);
    sprintf_s(hdr.gid, sizeof(hdr.gid), "%07o", 0);
    sprintf_s(hdr.size, sizeof(hdr.size), "%011llo", isDir ? 0ULL : size);
    sprintf_s(hdr.mtime, sizeof(hdr.mtime), "%011llo", (unsigned long long)time(NULL));
    hdr.typeflag = isDir ? '5' : '0';
    memcpy(hdr.magic, "ustar\0", 6);
    memcpy(hdr.version, "00", 2);

    memset(hdr.chksum, ' ', 8);
    unsigned int sum = 0;
    const unsigned char *p = (const unsigned char *)&hdr;
    for (size_t i = 0; i < sizeof(hdr); i++) sum += p[i];
    sprintf_s(hdr.chksum, sizeof(hdr.chksum), "%06o", sum);

    fwrite(&hdr, 1, sizeof(hdr), archive);
}

static bool TarAddEntryRecursive(FILE *archive, const wchar_t *fsPath, const wchar_t *arcPath, bool verbose, int depth) {
    if (depth > 32 || g_Interrupted) return false;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(fsPath, GetFileExInfoStandard, &fad)) return false;
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return true;

    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        if (verbose) wprintf(L"a %s/\n", arcPath);
        WriteTarHeader(archive, arcPath, 0, true);

        wchar_t search[MAX_PATH_LEN];
        swprintf_s(search, _countof(search), L"%s\\*", fsPath);
        WIN32_FIND_DATAW fd;
        HANDLE hFind = FindFirstFileW(search, &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (g_Interrupted) break;
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                wchar_t subFs[MAX_PATH_LEN], subArc[MAX_PATH_LEN];
                swprintf_s(subFs, _countof(subFs), L"%s\\%s", fsPath, fd.cFileName);
                swprintf_s(subArc, _countof(subArc), L"%s/%s", arcPath, fd.cFileName);
                TarAddEntryRecursive(archive, subFs, subArc, verbose, depth + 1);
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
        return true;
    }

    if (verbose) wprintf(L"a %s\n", arcPath);
    ULARGE_INTEGER sz;
    sz.HighPart = fad.nFileSizeHigh;
    sz.LowPart = fad.nFileSizeLow;
    FILE *in = NULL;
    if (_wfopen_s(&in, fsPath, L"rb") != 0 || !in) return false;

    WriteTarHeader(archive, arcPath, sz.QuadPart, false);
    uint8_t buf[4096];
    uint64_t totalWritten = 0;
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        fwrite(buf, 1, n, archive);
        totalWritten += n;
    }
    fclose(in);

    size_t rem = (size_t)(totalWritten % 512);
    if (rem != 0) {
        uint8_t zero[512] = {0};
        fwrite(zero, 1, 512 - rem, archive);
    }
    return true;
}

/* Writes an RFC 1952 gzip stream of `in`, compressing with RFC 1951 deflate when <= 64MB */
static bool GzipStoreStream(FILE *in, FILE *out) {
    /* RFC 1952 GZIP 10-byte header */
    uint8_t hdr[10] = { 0x1f, 0x8b, 0x08, 0x00, 0, 0, 0, 0, 0x00, 0x0b };
    fwrite(hdr, 1, sizeof(hdr), out);

    uint32_t crc = 0, totalSize = 0;
    long curPos = ftell(in);
    if (curPos >= 0 && fseek(in, 0, SEEK_END) == 0) {
        long endPos = ftell(in);
        fseek(in, curPos, SEEK_SET);
        if (endPos > curPos && (endPos - curPos) <= 64L * 1024L * 1024L) {
            size_t rawLen = (size_t)(endPos - curPos);
            uint8_t *rawBuf = (uint8_t *)malloc(rawLen);
            if (rawBuf) {
                if (fread(rawBuf, 1, rawLen, in) == rawLen) {
                    crc = CmdcCrc32(rawBuf, rawLen, 0);
                    totalSize = (uint32_t)rawLen;
                    uint8_t *compBuf = NULL;
                    size_t compLen = 0, compCap = rawLen + 64;
                    if (CmdcDeflateCompress(rawBuf, rawLen, &compBuf, &compLen, &compCap) == CMDC_DEFLATE_OK && compBuf) {
                        fwrite(compBuf, 1, compLen, out);
                        free(compBuf);
                        free(rawBuf);
                        fwrite(&crc, 1, 4, out);
                        fwrite(&totalSize, 1, 4, out);
                        return true;
                    }
                    free(compBuf);
                }
                free(rawBuf);
                fseek(in, curPos, SEEK_SET);
            }
        }
    }

    bool compSuccess = false;
    uint8_t *buf = (uint8_t *)malloc(32768);
    crc = 0;
    totalSize = 0;
    if (buf) {
        while (1) {
            size_t n = fread(buf, 1, 32768, in);
            int isFinal = (n < 32768 || feof(in)) ? 1 : 0;
            uint8_t bhdr[5];
            bhdr[0] = (uint8_t)isFinal;
            uint16_t len16 = (uint16_t)n;
            uint16_t nlen16 = (uint16_t)~len16;
            memcpy(&bhdr[1], &len16, 2);
            memcpy(&bhdr[3], &nlen16, 2);
            fwrite(bhdr, 1, 5, out);
            if (n > 0) {
                fwrite(buf, 1, n, out);
                crc = CmdcCrc32(buf, n, crc);
                totalSize += (uint32_t)n;
            }
            if (isFinal) {
                compSuccess = true;
                break;
            }
        }
        free(buf);
    }
    fwrite(&crc, 1, 4, out);
    fwrite(&totalSize, 1, 4, out);
    return compSuccess;
}

int Builtin_Tar(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    bool modeCreate = false, modeList = false, modeExtract = false, verbose = false;
    bool noClobber = false, overwriteAll = false, promptOverwrite = false, dryRun = false;
    bool gzipped = false, badOpt = false;
    unsigned long long maxExtractBytes = 1ULL << 30;
    unsigned long long extractedBytes = 0;
    wchar_t outDir[MAX_PATH_LEN] = L".";
    wchar_t archivePath[MAX_PATH_LEN] = {0};
    size_t inputCapacity = 32;
    size_t inputCount = 0;
    wchar_t **inputs = (wchar_t **)malloc(inputCapacity * sizeof(wchar_t *));

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (wcscmp(token, L"-C") == 0) {
            ReadPathToken(&cursor, outDir, _countof(outDir));
        } else if (_wcsicmp(token, L"--keep-old-files") == 0 || _wcsicmp(token, L"--no-clobber") == 0 ||
                   _wcsicmp(token, L"-k") == 0 || _wcsicmp(token, L"-n") == 0 || _wcsicmp(token, L"/n") == 0) {
            noClobber = true;
        } else if (_wcsicmp(token, L"--overwrite") == 0 || _wcsicmp(token, L"-o") == 0 ||
                   _wcsicmp(token, L"/y") == 0 || _wcsicmp(token, L"-y") == 0) {
            overwriteAll = true;
        } else if (_wcsicmp(token, L"/confirm") == 0 || _wcsicmp(token, L"--confirm") == 0 ||
                   _wcsicmp(token, L"/p") == 0 || _wcsicmp(token, L"-i") == 0) {
            promptOverwrite = true;
        } else if (_wcsicmp(token, L"/dryrun") == 0 || _wcsicmp(token, L"--dry-run") == 0 ||
                   _wcsicmp(token, L"/whatif") == 0 || _wcsicmp(token, L"--what-if") == 0) {
            dryRun = true;
        } else if (_wcsicmp(token, L"--max-size") == 0) {
            wchar_t sizeTok[64];
            unsigned long long limit = 0;
            if (!ReadTokenEx(&cursor, sizeTok, _countof(sizeTok), true) ||
                !ParseUnsignedCount(sizeTok, &limit) || limit == 0) {
                wprintf(L"tar: --max-size requires a positive byte count\n");
                badOpt = true;
            } else {
                maxExtractBytes = limit;
            }
        } else if (token[0] == L'-') {
            bool needFileNext = false;
            for (size_t i = 1; token[i]; i++) {
                if (token[i] == L'c') modeCreate = true;
                else if (token[i] == L't') modeList = true;
                else if (token[i] == L'x') modeExtract = true;
                else if (token[i] == L'v') verbose = true;
                else if (token[i] == L'k') noClobber = true;
                else if (token[i] == L'f') needFileNext = true;
                else if (token[i] == L'z') gzipped = true;
                else {
                    wprintf(L"tar: unsupported option -%c\n", token[i]);
                    badOpt = true;
                }
            }
            if (needFileNext && !archivePath[0]) {
                ReadPathToken(&cursor, archivePath, _countof(archivePath));
            }
        } else if (!archivePath[0]) {
            wcscpy_s(archivePath, _countof(archivePath), token);
        } else if (inputs) {
            if (inputCount >= inputCapacity) {
                size_t newCap = inputCapacity * 2;
                wchar_t **newInputs = (wchar_t **)realloc(inputs, newCap * sizeof(wchar_t *));
                if (newInputs) {
                    inputs = newInputs;
                    inputCapacity = newCap;
                }
            }
            if (inputCount < inputCapacity) {
                inputs[inputCount] = _wcsdup(token);
                if (inputs[inputCount]) inputCount++;
            }
        }
    }

    if (!archivePath[0] || (!modeCreate && !modeList && !modeExtract) || badOpt) {
        wprintf(L"Usage: tar -cf <archive.tar> <files...> | tar -tf <archive.tar> | tar -xf <archive.tar> [-v] [-z] [-C dir] [-k|-n] [-i|/confirm] [/dryrun] [--max-size <bytes>]\n");
        if (inputs) {
            for (size_t i = 0; i < inputCount; i++) free(inputs[i]);
            free(inputs);
            inputs = NULL;
            inputCount = 0;
        }
        return 1;
    }

    if (modeCreate) {
        if (inputCount == 0) {
            wprintf(L"tar: cowards refuse to create an empty archive.\n");
            if (inputs) free(inputs);
            return 1;
        }
        wchar_t tarPath[MAX_PATH_LEN];
        if (gzipped) {
            if (swprintf_s(tarPath, _countof(tarPath), L"%s.tmp", archivePath) < 0) {
                wprintf(L"tar: archive path too long\n");
                if (inputs) {
                    for (size_t i = 0; i < inputCount; i++) free(inputs[i]);
                    free(inputs);
                }
                return 1;
            }
        } else wcscpy_s(tarPath, _countof(tarPath), archivePath);
        FILE *arc = NULL;
        if (_wfopen_s(&arc, tarPath, L"wb") != 0 || !arc) {
            wprintf(L"tar: cannot open %s for writing.\n", archivePath);
            if (inputs) {
                for (size_t i = 0; i < inputCount; i++) free(inputs[i]);
                free(inputs);
            }
            return 1;
        }
        for (size_t i = 0; i < inputCount; i++) {
            TarAddEntryRecursive(arc, inputs[i], inputs[i], verbose, 0);
        }
        uint8_t eofBlocks[1024] = {0};
        fwrite(eofBlocks, 1, sizeof(eofBlocks), arc);
        fclose(arc);
        if (inputs) {
            for (size_t i = 0; i < inputCount; i++) free(inputs[i]);
            free(inputs);
            inputs = NULL;
            inputCount = 0;
        }
        if (!gzipped) return 0;

        FILE *tarIn = NULL, *gzOut = NULL;
        bool ok = _wfopen_s(&tarIn, tarPath, L"rb") == 0 && tarIn != NULL;
        if (ok) {
            ok = _wfopen_s(&gzOut, archivePath, L"wb") == 0 && gzOut != NULL;
            if (ok) ok = GzipStoreStream(tarIn, gzOut);
            if (gzOut) fclose(gzOut);
            fclose(tarIn);
        }
        DeleteFileW(tarPath);
        if (!ok) {
            wprintf(L"tar: cannot write %s\n", archivePath);
            return 1;
        }
        return 0;
    }

    if (inputs) {
        for (size_t i = 0; i < inputCount; i++) free(inputs[i]);
        free(inputs);
    }

    wchar_t readPath[MAX_PATH_LEN];
    if (gzipped) {
        if (swprintf_s(readPath, _countof(readPath), L"%s.tmp", archivePath) < 0) {
            wprintf(L"tar: archive path too long\n");
            return 1;
        }
        FILE *gzIn = NULL, *tarOut = NULL;
        bool ok = _wfopen_s(&gzIn, archivePath, L"rb") == 0 && gzIn != NULL;
        if (ok) {
            ok = _wfopen_s(&tarOut, readPath, L"wb") == 0 && tarOut != NULL;
            if (ok) ok = CmdcGzipDecompressStream(gzIn, tarOut, NULL, NULL) == CMDC_DEFLATE_OK;
            if (tarOut) fclose(tarOut);
            fclose(gzIn);
        }
        if (!ok) {
            DeleteFileW(readPath);
            wprintf(L"tar: cannot read gzip archive %s\n", archivePath);
            return 1;
        }
    } else {
        wcscpy_s(readPath, _countof(readPath), archivePath);
    }

    FILE *arc = NULL;
    if (_wfopen_s(&arc, readPath, L"rb") != 0 || !arc) {
        if (gzipped) DeleteFileW(readPath);
        wprintf(L"tar: cannot open %s\n", archivePath);
        return 1;
    }

    TarHeader hdr;
    while (!g_Interrupted && fread(&hdr, 1, sizeof(hdr), arc) == sizeof(hdr)) {
        if (hdr.name[0] == '\0') break;
        char sizeBuf[13] = {0};
        memcpy(sizeBuf, hdr.size, 12);
        unsigned long long fileSize = strtoull(sizeBuf, NULL, 8);
        if (fileSize > (1ULL << 40)) {
            wprintf(L"tar: corrupted or oversized entry in archive.\n");
            break;
        }
        char nameBuf[101] = {0};
        memcpy(nameBuf, hdr.name, 100);
        wchar_t wName[MAX_PATH_LEN] = {0};
        MultiByteToWideChar(CP_UTF8, 0, nameBuf, -1, wName, _countof(wName));
        uint64_t skip = ((fileSize + 511ULL) / 512ULL) * 512ULL;

        if (modeList) {
            if (verbose) wprintf(L"%10llu  %s\n", fileSize, wName);
            else wprintf(L"%s\n", wName);
            if (_fseeki64(arc, (long long)skip, SEEK_CUR) != 0) break;
        } else if (modeExtract) {
            if (!IsPathSafeForExtraction(outDir, wName)) {
                wprintf(L"tar: skipping dangerous entry with path traversal: %s\n", wName);
                if (_fseeki64(arc, (long long)skip, SEEK_CUR) != 0) break;
                continue;
            }
            if (dryRun) {
                wprintf(L"  [DRY-RUN] Would extract: %s\n", wName);
                if (_fseeki64(arc, (long long)skip, SEEK_CUR) != 0) break;
                continue;
            }
            if (verbose) wprintf(L"%s\n", wName);
            if (wcslen(outDir) + 1 + wcslen(wName) >= MAX_PATH_LEN) {
                wprintf(L"tar: skipping %s (path exceeds MAX_PATH_LEN)\n", wName);
                if (_fseeki64(arc, (long long)skip, SEEK_CUR) != 0) break;
                continue;
            }
            wchar_t fullOut[MAX_PATH_LEN];
            swprintf_s(fullOut, _countof(fullOut), L"%s\\%s", outDir, wName);
            for (wchar_t *p = fullOut; *p; p++) if (*p == L'/') *p = L'\\';

            if (hdr.typeflag == '5' || (wName[0] && wName[wcslen(wName) - 1] == L'/')) {
                EnsureParentDirectories(fullOut);
                CreateDirectoryW(fullOut, NULL);
            } else {
                DWORD existAttr = GetFileAttributesW(fullOut);
                if (existAttr != INVALID_FILE_ATTRIBUTES && !(existAttr & FILE_ATTRIBUTE_DIRECTORY)) {
                    if (noClobber) {
                        if (_fseeki64(arc, (long long)skip, SEEK_CUR) != 0) break;
                        continue;
                    }
                    if (promptOverwrite && !overwriteAll) {
                        wprintf(L"tar: Overwrite '%s'? [Y]es, [N]o, [A]ll, [C]ancel: ", fullOut);
                        fflush(stdout);
                        wchar_t ch = XdelReadChoice();
                        if (ch == L'c' || ch == L'C' || ch == L'q' || ch == L'Q') {
                            wprintf(L"tar: Operation cancelled.\n");
                            fclose(arc);
                            if (gzipped) DeleteFileW(readPath);
                            return 1;
                        }
                        if (ch == L'a' || ch == L'A') {
                            overwriteAll = true;
                        } else if (ch != L'y' && ch != L'Y') {
                            if (_fseeki64(arc, (long long)skip, SEEK_CUR) != 0) break;
                            continue;
                        }
                    }
                }
                if (fileSize > maxExtractBytes - extractedBytes) {
                    wprintf(L"tar: extraction exceeds %llu byte limit at %s (use --max-size to raise it)\n",
                            maxExtractBytes, wName);
                    fclose(arc);
                    if (gzipped) DeleteFileW(readPath);
                    return 1;
                }
                EnsureParentDirectories(fullOut);
                FILE *out = NULL;
                if (_wfopen_s(&out, fullOut, L"wb") == 0 && out) {
                    uint64_t rem = fileSize;
                    uint64_t written = 0;
                    uint8_t buf[512];
                    bool readOk = true;
                    while (rem > 0) {
                        size_t chunk = (rem > 512) ? 512 : (size_t)rem;
                        if (fread(buf, 1, 512, arc) != 512) {
                            readOk = false;
                            break;
                        }
                        fwrite(buf, 1, chunk, out);
                        rem -= chunk;
                        written += chunk;
                    }
                    fclose(out);
                    extractedBytes += written;
                    if (!readOk) {
                        wprintf(L"tar: unexpected EOF while extracting %s\n", wName);
                        DeleteFileW(fullOut);
                        break;
                    }
                } else {
                    if (_fseeki64(arc, (long long)skip, SEEK_CUR) != 0) break;
                }
            }
        }
    }
    fclose(arc);
    if (gzipped) DeleteFileW(readPath);
    return 0;
}

/* ========================================================================= */
/* ZIP / UNZIP ARCHIVE ENGINE                                                */
/* ========================================================================= */

#pragma pack(push, 1)
typedef struct ZipLocalHeader {
    uint32_t signature;
    uint16_t versionNeeded;
    uint16_t flags;
    uint16_t method;
    uint16_t modTime;
    uint16_t modDate;
    uint32_t crc32;
    uint32_t compSize;
    uint32_t uncompSize;
    uint16_t nameLen;
    uint16_t extraLen;
} ZipLocalHeader;

typedef struct ZipCentralHeader {
    uint32_t signature;
    uint16_t versionMadeBy;
    uint16_t versionNeeded;
    uint16_t flags;
    uint16_t method;
    uint16_t modTime;
    uint16_t modDate;
    uint32_t crc32;
    uint32_t compSize;
    uint32_t uncompSize;
    uint16_t nameLen;
    uint16_t extraLen;
    uint16_t commentLen;
    uint16_t diskStart;
    uint16_t internalAttr;
    uint32_t externalAttr;
    uint32_t localHeaderOffset;
} ZipCentralHeader;

typedef struct ZipEndCentral {
    uint32_t signature;
    uint16_t diskNum;
    uint16_t diskStart;
    uint16_t totalEntriesDisk;
    uint16_t totalEntries;
    uint32_t centralSize;
    uint32_t centralOffset;
    uint16_t commentLen;
} ZipEndCentral;
#pragma pack(pop)

typedef struct ZipEntryMeta {
    char name[256];
    uint32_t crc32;
    uint32_t compSize;
    uint32_t size;
    uint16_t method;
    uint32_t offset;
} ZipEntryMeta;

static void ZipAddPathRecursive(FILE *zipFile, const wchar_t *fsPath, const wchar_t *arcPath,
                                ZipEntryMeta **entries, size_t *entryCount, size_t *entryCapacity, int depth,
                                bool quiet, bool junkPaths) {
    if (depth > 32 || g_Interrupted) return;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(fsPath, GetFileExInfoStandard, &fad)) return;
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return;

    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        wchar_t search[MAX_PATH_LEN];
        swprintf_s(search, _countof(search), L"%s\\*", fsPath);
        WIN32_FIND_DATAW fd;
        HANDLE hFind = FindFirstFileW(search, &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (g_Interrupted) break;
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                wchar_t subFs[MAX_PATH_LEN], subArc[MAX_PATH_LEN];
                swprintf_s(subFs, _countof(subFs), L"%s\\%s", fsPath, fd.cFileName);
                swprintf_s(subArc, _countof(subArc), L"%s/%s", arcPath, fd.cFileName);
                ZipAddPathRecursive(zipFile, subFs, subArc, entries, entryCount, entryCapacity, depth + 1, quiet, junkPaths);
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
        return;
    }

    FILE *in = NULL;
    if (_wfopen_s(&in, fsPath, L"rb") != 0 || !in) return;

    uint32_t crc = 0;
    uint32_t size = 0;
    uint8_t buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        crc = CmdcCrc32(buf, n, crc);
        size += (uint32_t)n;
    }
    fseek(in, 0, SEEK_SET);

    char utf8Name[256] = {0};
    const wchar_t *storeName = arcPath;
    if (junkPaths) {
        const wchar_t *slash = wcsrchr(arcPath, L'/');
        const wchar_t *bslash = wcsrchr(arcPath, L'\\');
        if (bslash && (!slash || bslash > slash)) slash = bslash;
        if (slash) storeName = slash + 1;
    }
    WideCharToMultiByte(CP_UTF8, 0, storeName, -1, utf8Name, sizeof(utf8Name) - 1, NULL, NULL);
    for (size_t i = 0; utf8Name[i]; i++) if (utf8Name[i] == '\\') utf8Name[i] = '/';
    uint16_t nameLen = (uint16_t)strlen(utf8Name);

    uint32_t localOffset = (uint32_t)ftell(zipFile);
    uint16_t method = 0;
    uint32_t compSize = size;
    uint8_t *compBuf = NULL;
    if (size > 0 && size <= 64u * 1024u * 1024u) {
        uint8_t *rawBuf = (uint8_t *)malloc(size);
        if (rawBuf) {
            if (fread(rawBuf, 1, size, in) == size) {
                size_t cLen = 0, cCap = (size_t)size + 64;
                if (CmdcDeflateCompress(rawBuf, size, &compBuf, &cLen, &cCap) == CMDC_DEFLATE_OK &&
                    compBuf && cLen < (size_t)size) {
                    method = 8;
                    compSize = (uint32_t)cLen;
                } else {
                    free(compBuf);
                    compBuf = NULL;
                }
            }
            free(rawBuf);
            fseek(in, 0, SEEK_SET);
        }
    }

    ZipLocalHeader lhdr = { 0x04034b50u, 20, 0, method, 0, 0, crc, compSize, size, nameLen, 0 };
    fwrite(&lhdr, 1, sizeof(lhdr), zipFile);
    fwrite(utf8Name, 1, nameLen, zipFile);

    if (compBuf && method == 8) {
        fwrite(compBuf, 1, compSize, zipFile);
        free(compBuf);
    } else {
        while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
            fwrite(buf, 1, n, zipFile);
        }
    }
    fclose(in);

    if (*entryCount >= *entryCapacity) {
        size_t newCap = (*entryCapacity == 0) ? 512 : (*entryCapacity * 2);
        ZipEntryMeta *newEntries = (ZipEntryMeta *)realloc(*entries, newCap * sizeof(ZipEntryMeta));
        if (!newEntries) return;
        *entries = newEntries;
        *entryCapacity = newCap;
    }

    ZipEntryMeta *meta = &(*entries)[(*entryCount)++];
    strncpy_s(meta->name, sizeof(meta->name), utf8Name, _TRUNCATE);
    meta->crc32 = crc;
    meta->compSize = compSize;
    meta->size = size;
    meta->method = method;
    meta->offset = localOffset;
    if (!quiet) wprintf(L"  adding: %S (%u -> %u bytes, %s)\n", utf8Name, size, compSize, method == 8 ? L"deflated" : L"stored");
}

int Builtin_Zip(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t archivePath[MAX_PATH_LEN] = {0};
    bool quiet = false, junkPaths = false, badOpt = false;
    size_t inputCapacity = 32;
    size_t inputCount = 0;
    wchar_t **inputs = (wchar_t **)malloc(inputCapacity * sizeof(wchar_t *));

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (token[0] == L'-' && token[1] != L'\0') {
            for (size_t i = 1; token[i]; i++) {
                switch (token[i]) {
                case L'r': break;
                case L'q': quiet = true; break;
                case L'j': junkPaths = true; break;
                default:
                    wprintf(L"zip: unsupported option -%c\n", token[i]);
                    badOpt = true;
                    break;
                }
            }
            continue;
        }
        if (!archivePath[0]) {
            wcscpy_s(archivePath, _countof(archivePath), token);
        } else if (inputs) {
            if (inputCount >= inputCapacity) {
                size_t newCap = inputCapacity * 2;
                wchar_t **newInputs = (wchar_t **)realloc(inputs, newCap * sizeof(wchar_t *));
                if (newInputs) {
                    inputs = newInputs;
                    inputCapacity = newCap;
                }
            }
            if (inputCount < inputCapacity) {
                inputs[inputCount] = _wcsdup(token);
                if (inputs[inputCount]) inputCount++;
            }
        }
    }

    if (!archivePath[0] || inputCount == 0 || badOpt) {
        wprintf(L"Usage: zip [-r] [-q] [-j] <archive.zip> <file_or_dir ...>\n");
        if (inputs) {
            for (size_t i = 0; i < inputCount; i++) free(inputs[i]);
            free(inputs);
            inputs = NULL;
            inputCount = 0;
        }
        return 1;
    }

    FILE *zipFile = NULL;
    if (_wfopen_s(&zipFile, archivePath, L"wb") != 0 || !zipFile) {
        wprintf(L"zip: could not create %s\n", archivePath);
        if (inputs) {
            for (size_t i = 0; i < inputCount; i++) free(inputs[i]);
            free(inputs);
            inputs = NULL;
            inputCount = 0;
        }
        return 1;
    }

    size_t entryCapacity = 512;
    ZipEntryMeta *entries = (ZipEntryMeta *)calloc(entryCapacity, sizeof(ZipEntryMeta));
    size_t entryCount = 0;
    if (entries) {
        for (size_t i = 0; i < inputCount; i++) {
            ZipAddPathRecursive(zipFile, inputs[i], inputs[i], &entries, &entryCount, &entryCapacity, 0, quiet, junkPaths);
        }
        uint32_t centralOffset = (uint32_t)ftell(zipFile);
        for (size_t i = 0; i < entryCount; i++) {
            uint16_t nameLen = (uint16_t)strlen(entries[i].name);
            ZipCentralHeader chdr = {
                0x02014b50u, 20, 20, 0, entries[i].method, 0, 0,
                entries[i].crc32, entries[i].compSize, entries[i].size,
                nameLen, 0, 0, 0, 0, 0, entries[i].offset
            };
            fwrite(&chdr, 1, sizeof(chdr), zipFile);
            fwrite(entries[i].name, 1, nameLen, zipFile);
        }
        uint32_t centralSize = (uint32_t)ftell(zipFile) - centralOffset;
        ZipEndCentral eocd = {
            0x06054b50u, 0, 0, (uint16_t)entryCount, (uint16_t)entryCount,
            centralSize, centralOffset, 0
        };
        fwrite(&eocd, 1, sizeof(eocd), zipFile);
        free(entries);
    }
    fclose(zipFile);
    if (inputs) {
        for (size_t i = 0; i < inputCount; i++) free(inputs[i]);
        free(inputs);
    }
    return 0;
}

int Builtin_Unzip(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t archivePath[MAX_PATH_LEN] = {0};
    wchar_t outDir[MAX_PATH_LEN] = L".";
    bool listOnly = false;
    bool noClobber = false;
    bool overwriteAll = false;
    bool promptOverwrite = false;
    bool dryRun = false;
    bool quiet = false;
    bool junkPaths = false;
    bool badOpt = false;
    unsigned long long maxExtractBytes = 1ULL << 30;
    unsigned long long extractedBytes = 0;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (wcscmp(token, L"-l") == 0) listOnly = true;
        else if (_wcsicmp(token, L"-n") == 0 || _wcsicmp(token, L"/n") == 0 || _wcsicmp(token, L"--no-clobber") == 0) noClobber = true;
        else if (_wcsicmp(token, L"-o") == 0 || _wcsicmp(token, L"/y") == 0 || _wcsicmp(token, L"-y") == 0) overwriteAll = true;
        else if (_wcsicmp(token, L"-i") == 0 || _wcsicmp(token, L"/p") == 0 ||
                 _wcsicmp(token, L"/confirm") == 0 || _wcsicmp(token, L"--confirm") == 0) promptOverwrite = true;
        else if (_wcsicmp(token, L"/dryrun") == 0 || _wcsicmp(token, L"--dry-run") == 0 ||
                 _wcsicmp(token, L"/whatif") == 0 || _wcsicmp(token, L"--what-if") == 0) dryRun = true;
        else if (token[0] == L'-' && token[1] != L'\0') {
            for (size_t i = 1; token[i]; i++) {
                switch (token[i]) {
                case L'l': listOnly = true; break;
                case L'n': noClobber = true; break;
                case L'o': overwriteAll = true; break;
                case L'i': promptOverwrite = true; break;
                case L'q': quiet = true; break;
                case L'j': junkPaths = true; break;
                case L'd': ReadPathToken(&cursor, outDir, _countof(outDir)); break;
                default:
                    wprintf(L"unzip: unsupported option -%c\n", token[i]);
                    badOpt = true;
                    break;
                }
            }
        }
        else if (!archivePath[0]) wcscpy_s(archivePath, _countof(archivePath), token);
    }

    if (!archivePath[0] || badOpt) {
        wprintf(L"Usage: unzip [-l] [-q] [-j] [-n] [-o] [-i|/confirm] [/dryrun] <archive.zip> [-d <dir>]\n");
        return 1;
    }

    FILE *zipFile = NULL;
    if (_wfopen_s(&zipFile, archivePath, L"rb") != 0 || !zipFile) {
        wprintf(L"unzip: cannot open %s\n", archivePath);
        return 1;
    }

    if (listOnly && !quiet) {
        wprintf(L"  Length      CRC-32    Name\n");
        wprintf(L"---------  ----------  ----\n");
    }

    ZipLocalHeader lhdr;
    while (!g_Interrupted && fread(&lhdr, 1, sizeof(lhdr), zipFile) == sizeof(lhdr)) {
        if (lhdr.signature != 0x04034b50u) break;
        char utf8Name[256] = {0};
        uint16_t readName = lhdr.nameLen < 255 ? lhdr.nameLen : 255;
        if (readName > 0 && fread(utf8Name, 1, readName, zipFile) != readName) break;
        if (lhdr.nameLen > readName && _fseeki64(zipFile, (long long)(lhdr.nameLen - readName), SEEK_CUR) != 0) break;
        if (lhdr.extraLen > 0 && _fseeki64(zipFile, (long long)lhdr.extraLen, SEEK_CUR) != 0) break;

        wchar_t wName[MAX_PATH_LEN] = {0};
        MultiByteToWideChar(CP_UTF8, 0, utf8Name, -1, wName, _countof(wName));

        if (listOnly) {
            wprintf(L"%9u    %08x  %s\n", lhdr.uncompSize, lhdr.crc32, wName);
            if (_fseeki64(zipFile, (long long)lhdr.compSize, SEEK_CUR) != 0) break;
        } else {
            if (lhdr.method != 0 && lhdr.method != 8) {
                wprintf(L"  skipping %s (unsupported compression method %u)\n", wName, lhdr.method);
                if (_fseeki64(zipFile, (long long)lhdr.compSize, SEEK_CUR) != 0) break;
                continue;
            }
            if (junkPaths) {
                size_t wl = wcslen(wName);
                if (wl == 0 || wName[wl - 1] == L'/' || wName[wl - 1] == L'\\') {
                    if (_fseeki64(zipFile, (long long)lhdr.compSize, SEEK_CUR) != 0) break;
                    continue;
                }
                wchar_t *base = wName;
                for (wchar_t *p = wName; *p; p++) if (*p == L'/' || *p == L'\\') base = p + 1;
                if (base != wName) memmove(wName, base, (wcslen(base) + 1) * sizeof(wchar_t));
            }
            if (!IsPathSafeForExtraction(outDir, wName)) {
                if (_fseeki64(zipFile, (long long)lhdr.compSize, SEEK_CUR) != 0) break;
                continue;
            }
            if (dryRun) {
                wprintf(L"  [DRY-RUN] Would extract: %s\n", wName);
                if (_fseeki64(zipFile, (long long)lhdr.compSize, SEEK_CUR) != 0) break;
                continue;
            }
            if (wcslen(outDir) + 1 + wcslen(wName) >= MAX_PATH_LEN) {
                wprintf(L"  skipping %s (path exceeds MAX_PATH_LEN)\n", wName);
                if (_fseeki64(zipFile, (long long)lhdr.compSize, SEEK_CUR) != 0) break;
                continue;
            }
            wchar_t fullOut[MAX_PATH_LEN];
            swprintf_s(fullOut, _countof(fullOut), L"%s\\%s", outDir, wName);
            for (wchar_t *p = fullOut; *p; p++) if (*p == L'/') *p = L'\\';

            if (wName[0] && (wName[wcslen(wName) - 1] == L'/' || wName[wcslen(wName) - 1] == L'\\')) {
                EnsureParentDirectories(fullOut);
                CreateDirectoryW(fullOut, NULL);
            } else {
                DWORD existAttr = GetFileAttributesW(fullOut);
                if (existAttr != INVALID_FILE_ATTRIBUTES && !(existAttr & FILE_ATTRIBUTE_DIRECTORY)) {
                    if (noClobber) {
                        if (_fseeki64(zipFile, (long long)lhdr.compSize, SEEK_CUR) != 0) break;
                        continue;
                    }
                    if (promptOverwrite && !overwriteAll) {
                        wprintf(L"  replace %s? [Y]es, [N]o, [A]ll, [C]ancel: ", fullOut);
                        fflush(stdout);
                        wchar_t ch = XdelReadChoice();
                        if (ch == L'c' || ch == L'C' || ch == L'q' || ch == L'Q') {
                            wprintf(L"unzip: Operation cancelled.\n");
                            fclose(zipFile);
                            return 1;
                        }
                        if (ch == L'a' || ch == L'A') {
                            overwriteAll = true;
                        } else if (ch != L'y' && ch != L'Y') {
                            if (_fseeki64(zipFile, (long long)lhdr.compSize, SEEK_CUR) != 0) break;
                            continue;
                        }
                    }
                }
                if (lhdr.uncompSize > maxExtractBytes - extractedBytes) {
                    wprintf(L"unzip: extraction exceeds %llu byte limit at %s\n", maxExtractBytes, wName);
                    fclose(zipFile);
                    return 1;
                }
                EnsureParentDirectories(fullOut);
                if (!quiet) wprintf(L"  extracting: %s\n", wName);
                FILE *out = NULL;
                if (_wfopen_s(&out, fullOut, L"wb") == 0 && out) {
                    uint32_t outCrc = 0;
                    int rc = CmdcZipDecompressStream(zipFile, lhdr.compSize, lhdr.method, out, &outCrc);
                    fclose(out);
                    if (rc != CMDC_DEFLATE_OK) {
                        wprintf(L"  error decompressing %s\n", wName);
                        DeleteFileW(fullOut);
                    } else if (lhdr.crc32 != 0 && outCrc != lhdr.crc32) {
                        wprintf(L"  unzip: CRC-32 checksum mismatch on %s (expected %08x, got %08x)\n", wName, lhdr.crc32, outCrc);
                        DeleteFileW(fullOut);
                    } else {
                        extractedBytes += lhdr.uncompSize;
                    }
                } else {
                    if (_fseeki64(zipFile, (long long)lhdr.compSize, SEEK_CUR) != 0) break;
                }
            }
        }
    }
    fclose(zipFile);
    return 0;
}

/* ========================================================================= */
/* GZIP / GUNZIP COMPRESSION ENGINE                                          */
/* ========================================================================= */

int Builtin_Gzip(wchar_t *args, bool forceDecompress) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t filePath[MAX_PATH_LEN] = {0};
    const wchar_t *cmdName = forceDecompress ? L"gunzip" : L"gzip";
    bool decompress = forceDecompress;
    bool keepOrig = false;
    bool toStdout = false;
    bool listOnly = false;
    bool testOnly = false;
    bool quiet = false;
    bool badOpt = false;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (token[0] == L'-' && token[1] != L'\0') {
            for (size_t i = 1; token[i]; i++) {
                switch (token[i]) {
                case L'd': decompress = true; break;
                case L'k': keepOrig = true; break;
                case L'c': toStdout = true; break;
                case L'l': listOnly = true; break;
                case L't': testOnly = true; break;
                case L'q': quiet = true; break;
                case L'f':
                case L'n':
                    break;
                default:
                    wprintf(L"%s: unsupported option -%c\n", cmdName, token[i]);
                    badOpt = true;
                    break;
                }
            }
        } else if (!filePath[0]) {
            wcscpy_s(filePath, _countof(filePath), token);
        }
    }

    if (!filePath[0] || badOpt) {
        wprintf(L"Usage: %s [-cdfklnqt] <file>\n", cmdName);
        return 1;
    }

    if (listOnly) {
        FILE *in = NULL;
        if (_wfopen_s(&in, filePath, L"rb") != 0 || !in) {
            if (!quiet) wprintf(L"%s: cannot open %s\n", cmdName, filePath);
            return 1;
        }
        uint8_t magic[2] = {0};
        uint32_t uncompSize = 0;
        bool ok = fread(magic, 1, 2, in) == 2 && magic[0] == 0x1f && magic[1] == 0x8b &&
                  _fseeki64(in, -4LL, SEEK_END) == 0 && fread(&uncompSize, 1, 4, in) == 4;
        long long compSize = ok ? _filelengthi64(_fileno(in)) : 0;
        fclose(in);
        if (!ok) {
            if (!quiet) wprintf(L"%s: %s: not in gzip format\n", cmdName, filePath);
            return 1;
        }

        wchar_t name[MAX_PATH_LEN];
        wcscpy_s(name, _countof(name), filePath);
        size_t nlen = wcslen(name);
        if (nlen > 3 && _wcsicmp(&name[nlen - 3], L".gz") == 0) name[nlen - 3] = L'\0';
        double ratio = uncompSize ? (1.0 - (double)compSize / (double)uncompSize) * 100.0 : 0.0;
        wprintf(L"%12s %12s %7s %s\n", L"compressed", L"uncompressed", L"ratio", L"uncompressed_name");
        wprintf(L"%12lld %12u %6.1f%% %s\n", compSize, uncompSize, ratio, name);
        return 0;
    }

    if (testOnly) {
        FILE *in = NULL;
        if (_wfopen_s(&in, filePath, L"rb") != 0 || !in) {
            if (!quiet) wprintf(L"%s: cannot open %s\n", cmdName, filePath);
            return 1;
        }
        FILE *nul = NULL;
        if (_wfopen_s(&nul, L"NUL", L"wb") != 0 || !nul) {
            fclose(in);
            return 1;
        }
        int rc = CmdcGzipDecompressStream(in, nul, NULL, NULL);
        fclose(in);
        fclose(nul);
        if (rc != CMDC_DEFLATE_OK) {
            if (!quiet) wprintf(L"%s: %s: invalid compressed data--format violated\n", cmdName, filePath);
            return 1;
        }
        return 0;
    }

    if (!decompress) {
        FILE *in = NULL;
        if (_wfopen_s(&in, filePath, L"rb") != 0 || !in) {
            if (!quiet) wprintf(L"gzip: cannot open %s\n", filePath);
            return 1;
        }
        wchar_t outPath[MAX_PATH_LEN] = {0};
        FILE *out = NULL;
        if (toStdout) {
            out = stdout;
        } else {
            if (swprintf_s(outPath, _countof(outPath), L"%s.gz", filePath) < 0) {
                fclose(in);
                return 1;
            }
            if (_wfopen_s(&out, outPath, L"wb") != 0 || !out) {
                fclose(in);
                return 1;
            }
        }

        int prevMode = toStdout ? _setmode(_fileno(stdout), _O_BINARY) : -1;
        bool compSuccess = GzipStoreStream(in, out);
        if (toStdout) {
            fflush(stdout);
            if (prevMode != -1) _setmode(_fileno(stdout), prevMode);
        } else {
            fclose(out);
        }
        fclose(in);

        if (!compSuccess) {
            if (!toStdout) DeleteFileW(outPath);
            return 1;
        }
        if (!keepOrig && !toStdout) DeleteFileW(filePath);
        return 0;
    } else {
        FILE *in = NULL;
        if (_wfopen_s(&in, filePath, L"rb") != 0 || !in) {
            if (!quiet) wprintf(L"%s: cannot open %s\n", cmdName, filePath);
            return 1;
        }

        wchar_t outPath[MAX_PATH_LEN] = {0};
        FILE *out = NULL;
        if (toStdout) {
            out = stdout;
        } else {
            wcscpy_s(outPath, _countof(outPath), filePath);
            size_t plen = wcslen(outPath);
            if (plen > 3 && _wcsicmp(&outPath[plen - 3], L".gz") == 0) {
                outPath[plen - 3] = L'\0';
            } else if (plen + 5 < _countof(outPath)) {
                wcscat_s(outPath, _countof(outPath), L".out");
            } else {
                fclose(in);
                return 1;
            }
            if (_wfopen_s(&out, outPath, L"wb") != 0 || !out) {
                fclose(in);
                return 1;
            }
        }

        int prevMode = toStdout ? _setmode(_fileno(stdout), _O_BINARY) : -1;
        uint32_t outCrc = 0, outSize = 0;
        int rc = CmdcGzipDecompressStream(in, out, &outCrc, &outSize);
        if (toStdout) {
            fflush(stdout);
            if (prevMode != -1) _setmode(_fileno(stdout), prevMode);
        } else {
            fclose(out);
        }
        fclose(in);

        if (rc != CMDC_DEFLATE_OK) {
            if (!quiet) wprintf(L"%s: decompression failed or format invalid: %s\n", cmdName, filePath);
            if (!toStdout) DeleteFileW(outPath);
            return 1;
        }

        if (!keepOrig && !toStdout) DeleteFileW(filePath);
        return 0;
    }
}
