/*
 * CommandCore (cmdc)
 * Module: cmdc_deflate.h - Standalone RFC 1951 Deflate Decompressor Engine
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_DEFLATE_H
#define CMDC_DEFLATE_H

#include "cmdc_core.h"

#define CMDC_DEFLATE_OK          0
#define CMDC_DEFLATE_ERR_DATA   -1
#define CMDC_DEFLATE_ERR_MEM    -2

/* Compresses raw byte buffer using RFC 1951 fixed-Huffman + LZ77 deflate */
int CmdcDeflateCompress(const uint8_t *in, size_t inLen,
                        uint8_t **outBuf, size_t *outLen, size_t *outCap);

/* Decompresses raw RFC 1951 deflate byte buffer (stored, fixed, and dynamic Huffman blocks) */
int CmdcDeflateDecompress(const uint8_t *in, size_t inLen,
                          uint8_t **outBuf, size_t *outLen, size_t *outCap);

/* Decompresses a GZIP file stream to output file, computing CRC-32 and uncompressed size */
int CmdcGzipDecompressStream(FILE *in, FILE *out, uint32_t *outCrc, uint32_t *outSize);

/* Decompresses a ZIP file entry stream (Deflate or Stored) to output file */
int CmdcZipDecompressStream(FILE *in, uint32_t compSize, uint16_t method, FILE *out, uint32_t *outCrc);

/* Computes IEEE 802.3 CRC-32 checksum */
uint32_t CmdcCrc32(const uint8_t *buf, size_t len, uint32_t crc);

#endif /* CMDC_DEFLATE_H */
