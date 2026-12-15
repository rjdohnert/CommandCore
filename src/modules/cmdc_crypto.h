/*
 * CommandCore (cmdc)
 * Module: cmdc_crypto.h - Cryptographic Hashing, Encoding & Random Generation
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_CRYPTO_H
#define CMDC_CRYPTO_H

#include "cmdc_core.h"

void CmdcSha256(const uint8_t *data, size_t len, uint8_t outDigest[32]);
void CmdcHmacSha256(const uint8_t *key, size_t keyLen,
                    const uint8_t *data, size_t dataLen,
                    uint8_t outMac[32]);

int Builtin_Md5(wchar_t *args);
int Builtin_Sha256(wchar_t *args);
int Builtin_Crc32(wchar_t *args);
int Builtin_Base64(wchar_t *args);
int Builtin_Uuidgen(void);
int Builtin_Random(wchar_t *args);

#endif /* CMDC_CRYPTO_H */
