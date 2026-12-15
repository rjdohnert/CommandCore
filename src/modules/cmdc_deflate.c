/*
 * CommandCore (cmdc)
 * Module: cmdc_deflate.c - Standalone RFC 1951 Deflate Decompressor Engine
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_deflate.h"

static const uint16_t kLenBase[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const uint8_t kLenExtra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const uint16_t kDistBase[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};
static const uint8_t kDistExtra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};
static const uint8_t kClOrder[19] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

typedef struct {
    const uint8_t *in;
    size_t inLen;
    size_t inPos;
    uint32_t bitBuf;
    int bitCount;
} BitReader;

static void InitBitReader(BitReader *br, const uint8_t *data, size_t len) {
    br->in = data;
    br->inLen = len;
    br->inPos = 0;
    br->bitBuf = 0;
    br->bitCount = 0;
}

static int ReadBit(BitReader *br) {
    while (br->bitCount < 1) {
        if (br->inPos >= br->inLen) return -1;
        br->bitBuf |= ((uint32_t)br->in[br->inPos++]) << br->bitCount;
        br->bitCount += 8;
    }
    int bit = (int)(br->bitBuf & 1);
    br->bitBuf >>= 1;
    br->bitCount--;
    return bit;
}

static uint32_t ReadBits(BitReader *br, int n) {
    while (br->bitCount < n) {
        if (br->inPos >= br->inLen) return 0xFFFFFFFFu;
        br->bitBuf |= ((uint32_t)br->in[br->inPos++]) << br->bitCount;
        br->bitCount += 8;
    }
    uint32_t val = br->bitBuf & ((1u << n) - 1u);
    br->bitBuf >>= n;
    br->bitCount -= n;
    return val;
}

static void AlignByte(BitReader *br) {
    int unusedBytes = br->bitCount / 8;
    if (unusedBytes > 0 && br->inPos >= (size_t)unusedBytes) {
        br->inPos -= (size_t)unusedBytes;
    }
    br->bitBuf = 0;
    br->bitCount = 0;
}

typedef struct {
    uint16_t counts[16];
    uint16_t symbols[288];
} HuffmanTree;

static int BuildHuffman(HuffmanTree *tree, const uint8_t *lens, int numSymbols) {
    memset(tree->counts, 0, sizeof(tree->counts));
    for (int i = 0; i < numSymbols; i++) {
        if (lens[i] > 15) return -1;
        tree->counts[lens[i]]++;
    }
    tree->counts[0] = 0;

    uint16_t offsets[16];
    offsets[1] = 0;
    for (int i = 1; i < 15; i++) {
        offsets[i + 1] = offsets[i] + tree->counts[i];
    }
    for (int i = 0; i < numSymbols; i++) {
        if (lens[i]) {
            tree->symbols[offsets[lens[i]]++] = (uint16_t)i;
        }
    }
    return 0;
}

static int DecodeSymbol(BitReader *br, const HuffmanTree *tree) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        int b = ReadBit(br);
        if (b < 0) return -1;
        code = (code << 1) | b;
        int count = tree->counts[len];
        if (code - first < count) {
            return tree->symbols[index + (code - first)];
        }
        index += count;
        first = (first + count) << 1;
    }
    return -1;
}

/* Maximum in-memory decompressed size per entry, to limit zip-bomb expansion. */
#define CMDC_DEFLATE_MAX_OUTPUT ((size_t)1024 * 1024 * 1024)

static bool AppendOutByte(uint8_t **outBuf, size_t *outLen, size_t *outCap, uint8_t b) {
    if (*outLen >= *outCap) {
        if (*outLen >= CMDC_DEFLATE_MAX_OUTPUT) return false;
        size_t newCap = (*outCap == 0) ? 65536 : (*outCap * 2);
        if (newCap > CMDC_DEFLATE_MAX_OUTPUT) newCap = CMDC_DEFLATE_MAX_OUTPUT;
        if (newCap <= *outLen) return false;
        uint8_t *newBuf = (uint8_t *)realloc(*outBuf, newCap);
        if (!newBuf) return false;
        *outBuf = newBuf;
        *outCap = newCap;
    }
    (*outBuf)[(*outLen)++] = b;
    return true;
}

uint32_t CmdcCrc32(const uint8_t *buf, size_t len, uint32_t crc) {
    uint32_t c = ~crc;
    for (size_t i = 0; i < len; i++) {
        c ^= buf[i];
        for (int b = 0; b < 8; b++) {
            c = (c >> 1) ^ (0xEDB88320u & (-(int32_t)(c & 1)));
        }
    }
    return ~c;
}

int CmdcDeflateDecompress(const uint8_t *in, size_t inLen,
                          uint8_t **outBuf, size_t *outLen, size_t *outCap) {
    BitReader br;
    InitBitReader(&br, in, inLen);
    *outLen = 0;
    if (!*outBuf && *outCap > 0) {
        *outBuf = (uint8_t *)malloc(*outCap);
        if (!*outBuf) return CMDC_DEFLATE_ERR_MEM;
    }

    int bfinal = 0;
    while (!bfinal) {
        bfinal = ReadBit(&br);
        if (bfinal < 0) return CMDC_DEFLATE_ERR_DATA;
        uint32_t btype = ReadBits(&br, 2);
        if (btype == 0xFFFFFFFFu) return CMDC_DEFLATE_ERR_DATA;

        if (btype == 0) { /* Stored / Uncompressed block */
            AlignByte(&br);
            if (br.inPos + 4 > br.inLen) return CMDC_DEFLATE_ERR_DATA;
            uint16_t len = (uint16_t)(br.in[br.inPos] | (br.in[br.inPos + 1] << 8));
            uint16_t nlen = (uint16_t)(br.in[br.inPos + 2] | (br.in[br.inPos + 3] << 8));
            br.inPos += 4;
            if ((uint16_t)len != (uint16_t)~nlen) return CMDC_DEFLATE_ERR_DATA;
            if (br.inPos + len > br.inLen) return CMDC_DEFLATE_ERR_DATA;
            for (size_t i = 0; i < len; i++) {
                if (!AppendOutByte(outBuf, outLen, outCap, br.in[br.inPos++])) return CMDC_DEFLATE_ERR_MEM;
            }
        } else if (btype == 1 || btype == 2) { /* 1: Fixed Huffman, 2: Dynamic Huffman */
            HuffmanTree litTree, distTree;
            if (btype == 1) {
                uint8_t litLens[288];
                for (int i = 0; i <= 143; i++) litLens[i] = 8;
                for (int i = 144; i <= 255; i++) litLens[i] = 9;
                for (int i = 256; i <= 279; i++) litLens[i] = 7;
                for (int i = 280; i <= 287; i++) litLens[i] = 8;
                BuildHuffman(&litTree, litLens, 288);

                uint8_t distLens[32];
                for (int i = 0; i < 32; i++) distLens[i] = 5;
                BuildHuffman(&distTree, distLens, 32);
            } else {
                uint32_t hlit = ReadBits(&br, 5);
                uint32_t hdist = ReadBits(&br, 5);
                uint32_t hclen = ReadBits(&br, 4);
                if (hlit == 0xFFFFFFFFu || hdist == 0xFFFFFFFFu || hclen == 0xFFFFFFFFu) return CMDC_DEFLATE_ERR_DATA;
                hlit += 257;
                hdist += 1;
                hclen += 4;

                uint8_t clLens[19] = {0};
                for (uint32_t i = 0; i < hclen; i++) {
                    uint32_t val = ReadBits(&br, 3);
                    if (val == 0xFFFFFFFFu) return CMDC_DEFLATE_ERR_DATA;
                    clLens[kClOrder[i]] = (uint8_t)val;
                }
                HuffmanTree clTree;
                if (BuildHuffman(&clTree, clLens, 19) != 0) return CMDC_DEFLATE_ERR_DATA;

                uint8_t allLens[320];
                size_t totalCodes = hlit + hdist;
                size_t idx = 0;
                while (idx < totalCodes) {
                    int sym = DecodeSymbol(&br, &clTree);
                    if (sym < 0) return CMDC_DEFLATE_ERR_DATA;
                    if (sym < 16) {
                        allLens[idx++] = (uint8_t)sym;
                    } else if (sym == 16) {
                        if (idx == 0) return CMDC_DEFLATE_ERR_DATA;
                        uint32_t rep = ReadBits(&br, 2);
                        if (rep == 0xFFFFFFFFu) return CMDC_DEFLATE_ERR_DATA;
                        rep += 3;
                        uint8_t prev = allLens[idx - 1];
                        while (rep-- > 0 && idx < totalCodes) allLens[idx++] = prev;
                    } else if (sym == 17) {
                        uint32_t rep = ReadBits(&br, 3);
                        if (rep == 0xFFFFFFFFu) return CMDC_DEFLATE_ERR_DATA;
                        rep += 3;
                        while (rep-- > 0 && idx < totalCodes) allLens[idx++] = 0;
                    } else if (sym == 18) {
                        uint32_t rep = ReadBits(&br, 7);
                        if (rep == 0xFFFFFFFFu) return CMDC_DEFLATE_ERR_DATA;
                        rep += 11;
                        while (rep-- > 0 && idx < totalCodes) allLens[idx++] = 0;
                    }
                }
                if (BuildHuffman(&litTree, allLens, (int)hlit) != 0) return CMDC_DEFLATE_ERR_DATA;
                if (BuildHuffman(&distTree, allLens + hlit, (int)hdist) != 0) return CMDC_DEFLATE_ERR_DATA;
            }

            /* Decompress block symbols */
            while (1) {
                int sym = DecodeSymbol(&br, &litTree);
                if (sym < 0) return CMDC_DEFLATE_ERR_DATA;
                if (sym < 256) {
                    if (!AppendOutByte(outBuf, outLen, outCap, (uint8_t)sym)) return CMDC_DEFLATE_ERR_MEM;
                } else if (sym == 256) {
                    break; /* End of block */
                } else if (sym <= 285) {
                    int lenIdx = sym - 257;
                    uint32_t matchLen = kLenBase[lenIdx];
                    int extraBits = kLenExtra[lenIdx];
                    if (extraBits > 0) {
                        uint32_t extra = ReadBits(&br, extraBits);
                        if (extra == 0xFFFFFFFFu) return CMDC_DEFLATE_ERR_DATA;
                        matchLen += extra;
                    }

                    int distSym = DecodeSymbol(&br, &distTree);
                    if (distSym < 0 || distSym > 29) return CMDC_DEFLATE_ERR_DATA;
                    uint32_t dist = kDistBase[distSym];
                    int distExtraBits = kDistExtra[distSym];
                    if (distExtraBits > 0) {
                        uint32_t extra = ReadBits(&br, distExtraBits);
                        if (extra == 0xFFFFFFFFu) return CMDC_DEFLATE_ERR_DATA;
                        dist += extra;
                    }

                    if (dist > *outLen) return CMDC_DEFLATE_ERR_DATA;
                    size_t srcPos = *outLen - dist;
                    for (uint32_t k = 0; k < matchLen; k++) {
                        uint8_t b = (*outBuf)[srcPos + k];
                        if (!AppendOutByte(outBuf, outLen, outCap, b)) return CMDC_DEFLATE_ERR_MEM;
                    }
                } else {
                    return CMDC_DEFLATE_ERR_DATA;
                }
            }
        } else {
            return CMDC_DEFLATE_ERR_DATA;
        }
    }
    return CMDC_DEFLATE_OK;
}

int CmdcGzipDecompressStream(FILE *in, FILE *out, uint32_t *outCrc, uint32_t *outSize) {
    uint8_t hdr[10];
    if (fread(hdr, 1, 10, in) != 10 || hdr[0] != 0x1f || hdr[1] != 0x8b || hdr[2] != 8) {
        return CMDC_DEFLATE_ERR_DATA;
    }
    uint8_t flg = hdr[3];
    if (flg & 0x04) { /* FEXTRA */
        uint16_t xlen = 0;
        if (fread(&xlen, 1, 2, in) != 2) return CMDC_DEFLATE_ERR_DATA;
        if (fseek(in, xlen, SEEK_CUR) != 0) return CMDC_DEFLATE_ERR_DATA;
    }
    if (flg & 0x08) { int c; while ((c = fgetc(in)) != 0 && c != EOF) {} } /* FNAME */
    if (flg & 0x10) { int c; while ((c = fgetc(in)) != 0 && c != EOF) {} } /* FCOMMENT */
    if (flg & 0x02) { if (fseek(in, 2, SEEK_CUR) != 0) return CMDC_DEFLATE_ERR_DATA; } /* FHCRC */

    long dataStart = ftell(in);
    if (dataStart < 0 || fseek(in, 0, SEEK_END) != 0) return CMDC_DEFLATE_ERR_DATA;
    long fileEnd = ftell(in);
    if (fileEnd < 0 || fileEnd <= dataStart + 8) return CMDC_DEFLATE_ERR_DATA;
    size_t compLen = (size_t)(fileEnd - dataStart - 8);
    if (compLen > CMDC_DEFLATE_MAX_OUTPUT) return CMDC_DEFLATE_ERR_DATA;

    if (fseek(in, fileEnd - 8, SEEK_SET) != 0) return CMDC_DEFLATE_ERR_DATA;
    uint32_t expectCrc = 0, expectSize = 0;
    if (fread(&expectCrc, 1, 4, in) != 4 || fread(&expectSize, 1, 4, in) != 4) return CMDC_DEFLATE_ERR_DATA;

    if (fseek(in, dataStart, SEEK_SET) != 0) return CMDC_DEFLATE_ERR_DATA;
    uint8_t *compBuf = (uint8_t *)malloc(compLen);
    if (!compBuf) return CMDC_DEFLATE_ERR_MEM;
    if (fread(compBuf, 1, compLen, in) != compLen) {
        free(compBuf);
        return CMDC_DEFLATE_ERR_DATA;
    }

    uint8_t *decBuf = NULL;
    size_t decCap = (expectSize > 0 && expectSize <= 0x10000000) ? (size_t)expectSize : 65536;
    size_t decLen = 0;
    int rc = CmdcDeflateDecompress(compBuf, compLen, &decBuf, &decLen, &decCap);
    free(compBuf);

    if (rc != CMDC_DEFLATE_OK || !decBuf) {
        free(decBuf);
        return rc;
    }

    uint32_t actualCrc = CmdcCrc32(decBuf, decLen, 0);
    if (actualCrc != expectCrc || (uint32_t)decLen != expectSize) {
        free(decBuf);
        return CMDC_DEFLATE_ERR_DATA;
    }

    if (fwrite(decBuf, 1, decLen, out) != decLen) {
        free(decBuf);
        return CMDC_DEFLATE_ERR_MEM;
    }

    if (outCrc) *outCrc = actualCrc;
    if (outSize) *outSize = (uint32_t)decLen;
    free(decBuf);
    return CMDC_DEFLATE_OK;
}

int CmdcZipDecompressStream(FILE *in, uint32_t compSize, uint16_t method, FILE *out, uint32_t *outCrc) {
    if (method == 0) { /* Stored */
        uint8_t buf[4096];
        uint32_t rem = compSize;
        uint32_t crc = 0;
        while (rem > 0) {
            size_t chunk = (rem > sizeof(buf)) ? sizeof(buf) : rem;
            size_t got = fread(buf, 1, chunk, in);
            if (got == 0) return CMDC_DEFLATE_ERR_DATA;
            if (fwrite(buf, 1, got, out) != got) return CMDC_DEFLATE_ERR_MEM;
            crc = CmdcCrc32(buf, got, crc);
            rem -= (uint32_t)got;
        }
        if (outCrc) *outCrc = crc;
        return CMDC_DEFLATE_OK;
    }

    if (method == 8) { /* Deflated */
        if (compSize > CMDC_DEFLATE_MAX_OUTPUT) return CMDC_DEFLATE_ERR_DATA;
        size_t allocSize = compSize > 0 ? (size_t)compSize : 1;
        uint8_t *compBuf = (uint8_t *)malloc(allocSize);
        if (!compBuf) return CMDC_DEFLATE_ERR_MEM;
        if (compSize > 0 && fread(compBuf, 1, compSize, in) != compSize) {
            free(compBuf);
            return CMDC_DEFLATE_ERR_DATA;
        }

        uint8_t *decBuf = NULL;
        size_t decLen = 0, decCap = (size_t)compSize * 2 + 1024;
        if (decCap > CMDC_DEFLATE_MAX_OUTPUT) decCap = CMDC_DEFLATE_MAX_OUTPUT;
        int rc = CmdcDeflateDecompress(compBuf, compSize, &decBuf, &decLen, &decCap);
        free(compBuf);
        if (rc != CMDC_DEFLATE_OK || !decBuf) {
            free(decBuf);
            return rc;
        }

        if (fwrite(decBuf, 1, decLen, out) != decLen) {
            free(decBuf);
            return CMDC_DEFLATE_ERR_MEM;
        }

        if (outCrc) *outCrc = CmdcCrc32(decBuf, decLen, 0);
        free(decBuf);
        return CMDC_DEFLATE_OK;
    }

    return CMDC_DEFLATE_ERR_DATA;
}

/* ========================================================================= */
/* RFC 1951 FIXED-HUFFMAN + LZ77 DEFLATE COMPRESSOR                          */
/* ========================================================================= */

typedef struct {
    uint8_t **outBuf;
    size_t *outLen;
    size_t *outCap;
    uint32_t bitBuf;
    int bitCount;
    bool oom;
} BitWriter;

static void BwWriteBits(BitWriter *bw, uint32_t val, int n) {
    if (bw->oom || n <= 0) return;
    bw->bitBuf |= (val & ((1u << n) - 1u)) << bw->bitCount;
    bw->bitCount += n;
    while (bw->bitCount >= 8) {
        if (!AppendOutByte(bw->outBuf, bw->outLen, bw->outCap, (uint8_t)(bw->bitBuf & 0xFFu))) {
            bw->oom = true;
            return;
        }
        bw->bitBuf >>= 8;
        bw->bitCount -= 8;
    }
}

static void BwWriteHuffmanRev(BitWriter *bw, uint32_t code, int len) {
    uint32_t rev = 0;
    for (int i = 0; i < len; i++) {
        rev = (rev << 1) | (code & 1u);
        code >>= 1;
    }
    BwWriteBits(bw, rev, len);
}

static void BwWriteLitLenSym(BitWriter *bw, int sym) {
    if (sym <= 143) {
        BwWriteHuffmanRev(bw, (uint32_t)(0x30 + sym), 8);
    } else if (sym <= 255) {
        BwWriteHuffmanRev(bw, (uint32_t)(0x190 + (sym - 144)), 9);
    } else if (sym <= 279) {
        BwWriteHuffmanRev(bw, (uint32_t)(sym - 256), 7);
    } else {
        BwWriteHuffmanRev(bw, (uint32_t)(0xC0 + (sym - 280)), 8);
    }
}

static void BwFlush(BitWriter *bw) {
    if (!bw->oom && bw->bitCount > 0) {
        if (!AppendOutByte(bw->outBuf, bw->outLen, bw->outCap, (uint8_t)(bw->bitBuf & 0xFFu))) {
            bw->oom = true;
        }
        bw->bitBuf = 0;
        bw->bitCount = 0;
    }
}

int CmdcDeflateCompress(const uint8_t *in, size_t inLen,
                        uint8_t **outBuf, size_t *outLen, size_t *outCap) {
    if (!outBuf || !outLen || !outCap) return CMDC_DEFLATE_ERR_DATA;
    *outLen = 0;
    if (!*outBuf && *outCap > 0) {
        *outBuf = (uint8_t *)malloc(*outCap);
        if (!*outBuf) return CMDC_DEFLATE_ERR_MEM;
    }

    BitWriter bw = { outBuf, outLen, outCap, 0, 0, false };
    /* BFINAL = 1, BTYPE = 01 (Fixed Huffman) */
    BwWriteBits(&bw, 1, 1);
    BwWriteBits(&bw, 1, 2);

    if (in && inLen > 0) {
        enum { HASH_SIZE = 32768, WIN_SIZE = 32768, WIN_MASK = 32767, MAX_CHAIN = 32 };
        int32_t *head = (int32_t *)malloc(HASH_SIZE * sizeof(int32_t));
        int32_t *prev = (int32_t *)malloc(WIN_SIZE * sizeof(int32_t));
        if (!head || !prev) {
            free(head);
            free(prev);
            return CMDC_DEFLATE_ERR_MEM;
        }
        for (size_t i = 0; i < HASH_SIZE; i++) head[i] = -1;
        for (size_t i = 0; i < WIN_SIZE; i++) prev[i] = -1;

        size_t pos = 0;
        while (pos < inLen && !bw.oom) {
            size_t bestLen = 0;
            size_t bestDist = 0;

            if (pos + 3 <= inLen) {
                uint32_t h = (((uint32_t)in[pos] << 10) ^ ((uint32_t)in[pos + 1] << 5) ^ (uint32_t)in[pos + 2]) & (HASH_SIZE - 1);
                int32_t cand = head[h];
                int chain = 0;
                size_t maxMatch = inLen - pos;
                if (maxMatch > 258) maxMatch = 258;

                while (cand >= 0 && chain < MAX_CHAIN) {
                    size_t cpos = (size_t)cand;
                    if (pos <= cpos || pos - cpos > WIN_SIZE) break;
                    size_t dist = pos - cpos;
                    if (in[cpos] == in[pos] && in[cpos + bestLen] == in[pos + bestLen]) {
                        size_t m = 0;
                        while (m < maxMatch && in[cpos + m] == in[pos + m]) m++;
                        if (m >= 3 && m > bestLen) {
                            bestLen = m;
                            bestDist = dist;
                            if (bestLen == maxMatch) break;
                        }
                    }
                    cand = prev[cpos & WIN_MASK];
                    chain++;
                }

                prev[pos & WIN_MASK] = head[h];
                head[h] = (int32_t)pos;
            }

            if (bestLen >= 3) {
                int lenIdx = 28;
                while (lenIdx > 0 && kLenBase[lenIdx] > bestLen) lenIdx--;
                BwWriteLitLenSym(&bw, 257 + lenIdx);
                if (kLenExtra[lenIdx] > 0) {
                    BwWriteBits(&bw, (uint32_t)(bestLen - kLenBase[lenIdx]), kLenExtra[lenIdx]);
                }

                int distIdx = 29;
                while (distIdx > 0 && kDistBase[distIdx] > bestDist) distIdx--;
                BwWriteHuffmanRev(&bw, (uint32_t)distIdx, 5);
                if (kDistExtra[distIdx] > 0) {
                    BwWriteBits(&bw, (uint32_t)(bestDist - kDistBase[distIdx]), kDistExtra[distIdx]);
                }

                for (size_t k = 1; k < bestLen; k++) {
                    if (pos + k + 3 <= inLen) {
                        uint32_t h = (((uint32_t)in[pos + k] << 10) ^ ((uint32_t)in[pos + k + 1] << 5) ^ (uint32_t)in[pos + k + 2]) & (HASH_SIZE - 1);
                        prev[(pos + k) & WIN_MASK] = head[h];
                        head[h] = (int32_t)(pos + k);
                    }
                }
                pos += bestLen;
            } else {
                BwWriteLitLenSym(&bw, in[pos]);
                pos++;
            }
        }
        free(head);
        free(prev);
    }

    BwWriteLitLenSym(&bw, 256); /* End of block */
    BwFlush(&bw);
    return bw.oom ? CMDC_DEFLATE_ERR_MEM : CMDC_DEFLATE_OK;
}
