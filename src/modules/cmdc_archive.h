/*
 * CommandCore (cmdc)
 * Module: cmdc_archive.h - Tar, Zip, Unzip and Gzip Archive Utilities
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_ARCHIVE_H
#define CMDC_ARCHIVE_H

#include "cmdc_core.h"
#include "cmdc_deflate.h"

/* Path Traversal (Tar Slip & Zip Slip) Security Validator */
bool IsPathSafeForExtraction(const wchar_t *baseDir, const wchar_t *relPath);

/* Archive Built-ins */
int Builtin_Tar(wchar_t *args);
int Builtin_Zip(wchar_t *args);
int Builtin_Unzip(wchar_t *args);
int Builtin_Gzip(wchar_t *args, bool forceDecompress);

#endif /* CMDC_ARCHIVE_H */
