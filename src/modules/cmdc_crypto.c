/*
 * CommandCore (cmdc)
 * Module: cmdc_crypto.c - Cryptographic Hashing, Encoding & Random Generation
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_crypto.h"

/* ========================================================================= */
/* MD5 RFC 1321 ENGINE                                                       */
/* ========================================================================= */

static void Md5Transform(uint32_t state[4], const uint8_t block[64]) {
    static const uint32_t k[64] = {
        0xd76aa478u,0xe8c7b756u,0x242070dbu,0xc1bdceeeu,0xf57c0fafu,0x4787c62au,0xa8304613u,0xfd469501u,
        0x698098d8u,0x8b44f7afu,0xffff5bb1u,0x895cd7beu,0x6b901122u,0xfd987193u,0xa679438eu,0x49b40821u,
        0xf61e2562u,0xc040b340u,0x265e5a51u,0xe9b6c7aau,0xd62f105du,0x02441453u,0xd8a1e681u,0xe7d3fbc8u,
        0x21e1cde6u,0xc33707d6u,0xf4d50d87u,0x455a14edu,0xa9e3e905u,0xfcefa3f8u,0x676f02d9u,0x8d2a4c8au,
        0xfffa3942u,0x8771f681u,0x6d9d6122u,0xfde5380cu,0xa4beea44u,0x4bdecfa9u,0xf6bb4b60u,0xbebfbc70u,
        0x289b7ec6u,0xeaa127fau,0xd4ef3085u,0x04881d05u,0xd9d4d039u,0xe6db99e5u,0x1fa27cf8u,0xc4ac5665u,
        0xf4292244u,0x432aff97u,0xab9423a7u,0xfc93a039u,0x655b59c3u,0x8f0ccc92u,0xffeff47du,0x85845dd1u,
        0x6fa87e4fu,0xfe2ce6e0u,0xa3014314u,0x4e0811a1u,0xf7537e82u,0xbd3af235u,0x2ad7d2bbu,0xeb86d391u
    };
    static const uint8_t s[64] = {
        7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
        5, 9,14,20,5, 9,14,20,5, 9,14,20,5, 9,14,20,
        4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
        6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21
    };
    uint32_t m[16];
    for (int i = 0; i < 16; i++) {
        m[i] = (uint32_t)block[i * 4] | ((uint32_t)block[i * 4 + 1] << 8) |
               ((uint32_t)block[i * 4 + 2] << 16) | ((uint32_t)block[i * 4 + 3] << 24);
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f, g;
        if (i < 16) { f = (b & c) | ((~b) & d); g = (uint32_t)i; }
        else if (i < 32) { f = (d & b) | ((~d) & c); g = (uint32_t)((5 * i + 1) % 16); }
        else if (i < 48) { f = b ^ c ^ d; g = (uint32_t)((3 * i + 5) % 16); }
        else { f = c ^ (b | (~d)); g = (uint32_t)((7 * i) % 16); }
        uint32_t temp = d;
        d = c;
        c = b;
        uint32_t x = a + f + k[i] + m[g];
        b = b + ((x << s[i]) | (x >> (32 - s[i])));
        a = temp;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
}

int Builtin_Md5(wchar_t *args) {
    wchar_t filePath[MAX_PATH_LEN];
    if (!ParseSinglePath(args, filePath, _countof(filePath))) {
        wprintf(L"Usage: md5 <file>\n");
        return 1;
    }
    FILE *f = NULL;
    if (_wfopen_s(&f, filePath, L"rb") != 0 || !f) {
        wprintf(L"Could not open %s.\n", filePath);
        return 1;
    }

    uint32_t state[4] = { 0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u };
    uint64_t totalBytes = 0;
    uint8_t block[64];
    size_t n;
    while ((n = fread(block, 1, 64, f)) == 64) {
        Md5Transform(state, block);
        totalBytes += 64;
    }
    totalBytes += n;
    bool err = ferror(f) != 0;
    fclose(f);
    if (err) return 1;

    block[n++] = 0x80;
    if (n > 56) {
        while (n < 64) block[n++] = 0;
        Md5Transform(state, block);
        n = 0;
    }
    while (n < 56) block[n++] = 0;
    uint64_t bitLen = totalBytes * 8;
    for (int i = 0; i < 8; i++) block[56 + i] = (uint8_t)((bitLen >> (i * 8)) & 0xFF);
    Md5Transform(state, block);

    for (int i = 0; i < 4; i++) {
        wprintf(L"%02x%02x%02x%02x",
                state[i] & 0xFF, (state[i] >> 8) & 0xFF,
                (state[i] >> 16) & 0xFF, (state[i] >> 24) & 0xFF);
    }
    wprintf(L"  %s\n", filePath);
    return 0;
}

/* ========================================================================= */
/* SHA-256 FIPS 180-4 ENGINE                                                 */
/* ========================================================================= */

static uint32_t Sha256Rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

static void Sha256Transform(uint32_t state[8], const uint8_t block[64]) {
    static const uint32_t K[64] = {
        0x428a2f98UL,0x71374491UL,0xb5c0fbcfUL,0xe9b5dba5UL,0x3956c25bUL,0x59f111f1UL,0x923f82a4UL,0xab1c5ed5UL,
        0xd807aa98UL,0x12835b01UL,0x243185beUL,0x550c7dc3UL,0x72be5d74UL,0x80deb1feUL,0x9bdc06a7UL,0xc19bf174UL,
        0xe49b69c1UL,0xefbe4786UL,0x0fc19dc6UL,0x240ca1ccUL,0x2de92c6fUL,0x4a7484aaUL,0x5cb0a9dcUL,0x76f988daUL,
        0x983e5152UL,0xa831c66dUL,0xb00327c8UL,0xbf597fc7UL,0xc6e00bf3UL,0xd5a79147UL,0x06ca6351UL,0x14292967UL,
        0x27b70a85UL,0x2e1b2138UL,0x4d2c6dfcUL,0x53380d13UL,0x650a7354UL,0x766a0abbUL,0x81c2c92eUL,0x92722c85UL,
        0xa2bfe8a1UL,0xa81a664bUL,0xc24b8b70UL,0xc76c51a3UL,0xd192e819UL,0xd6990624UL,0xf40e3585UL,0x106aa070UL,
        0x19a4c116UL,0x1e376c08UL,0x2748774cUL,0x34b0bcb5UL,0x391c0cb3UL,0x4ed8aa4aUL,0x5b9cca4fUL,0x682e6ff3UL,
        0x748f82eeUL,0x78a5636fUL,0x84c87814UL,0x8cc70208UL,0x90befffaUL,0xa4506cebUL,0xbef9a3f7UL,0xc67178f2UL
    };
    uint32_t W[64];
    for (int i = 0; i < 16; i++) {
        W[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) | (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = Sha256Rotr(W[i - 15], 7) ^ Sha256Rotr(W[i - 15], 18) ^ (W[i - 15] >> 3);
        uint32_t s1 = Sha256Rotr(W[i - 2], 17) ^ Sha256Rotr(W[i - 2], 19) ^ (W[i - 2] >> 10);
        W[i] = W[i - 16] + s0 + W[i - 7] + s1;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = Sha256Rotr(e, 6) ^ Sha256Rotr(e, 11) ^ Sha256Rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + K[i] + W[i];
        uint32_t S0 = Sha256Rotr(a, 2) ^ Sha256Rotr(a, 13) ^ Sha256Rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;
        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

void CmdcSha256(const uint8_t *data, size_t len, uint8_t outDigest[32]) {
    uint32_t state[8] = {
        0x6a09e667UL, 0xbb67ae85UL, 0x3c6ef372UL, 0xa54ff53aUL,
        0x510e527fUL, 0x9b05688cUL, 0x1f83d9abUL, 0x5be0cd19UL
    };
    uint8_t block[64];
    size_t bufLen = 0;
    uint64_t totalBits = (uint64_t)len * 8ULL;
    for (size_t i = 0; i < len; i++) {
        block[bufLen++] = data[i];
        if (bufLen == 64) {
            Sha256Transform(state, block);
            bufLen = 0;
        }
    }
    block[bufLen++] = 0x80;
    if (bufLen > 56) {
        while (bufLen < 64) block[bufLen++] = 0;
        Sha256Transform(state, block);
        bufLen = 0;
    }
    while (bufLen < 56) block[bufLen++] = 0;
    for (int i = 7; i >= 0; i--) {
        block[bufLen++] = (uint8_t)((totalBits >> (i * 8)) & 0xFF);
    }
    Sha256Transform(state, block);
    for (int i = 0; i < 8; i++) {
        outDigest[i * 4 + 0] = (uint8_t)((state[i] >> 24) & 0xFF);
        outDigest[i * 4 + 1] = (uint8_t)((state[i] >> 16) & 0xFF);
        outDigest[i * 4 + 2] = (uint8_t)((state[i] >> 8) & 0xFF);
        outDigest[i * 4 + 3] = (uint8_t)(state[i] & 0xFF);
    }
}

void CmdcHmacSha256(const uint8_t *key, size_t keyLen,
                    const uint8_t *data, size_t dataLen,
                    uint8_t outMac[32]) {
    uint8_t kPad[64];
    memset(kPad, 0, sizeof(kPad));
    if (key && keyLen > 64) {
        CmdcSha256(key, keyLen, kPad);
    } else if (key && keyLen > 0) {
        memcpy(kPad, key, keyLen);
    }

    uint8_t innerInit[64];
    uint8_t outerInit[64];
    for (size_t i = 0; i < 64; i++) {
        innerInit[i] = kPad[i] ^ 0x36;
        outerInit[i] = kPad[i] ^ 0x5c;
    }

    uint8_t *innerBuf = (uint8_t *)malloc(64 + dataLen);
    if (!innerBuf) {
        memset(outMac, 0, 32);
        return;
    }
    memcpy(innerBuf, innerInit, 64);
    if (data && dataLen > 0) memcpy(innerBuf + 64, data, dataLen);

    uint8_t innerHash[32];
    CmdcSha256(innerBuf, 64 + dataLen, innerHash);
    SecureZeroMemory(innerBuf, 64 + dataLen);
    free(innerBuf);

    uint8_t outerBuf[64 + 32];
    memcpy(outerBuf, outerInit, 64);
    memcpy(outerBuf + 64, innerHash, 32);
    CmdcSha256(outerBuf, sizeof(outerBuf), outMac);
    SecureZeroMemory(kPad, sizeof(kPad));
    SecureZeroMemory(innerInit, sizeof(innerInit));
    SecureZeroMemory(outerInit, sizeof(outerInit));
    SecureZeroMemory(outerBuf, sizeof(outerBuf));
}

int Builtin_Sha256(wchar_t *args) {
    wchar_t target[MAX_PATH_LEN];
    if (!ParseSinglePath(args, target, MAX_PATH_LEN)) {
        wprintf(L"Usage: sha256 <file>\n");
        return 1;
    }
    FILE *f = NULL;
    if (_wfopen_s(&f, target, L"rb") != 0 || !f) {
        wprintf(L"Could not open %s.\n", target);
        return 1;
    }
    uint32_t state[8] = {
        0x6a09e667UL, 0xbb67ae85UL, 0x3c6ef372UL, 0xa54ff53aUL,
        0x510e527fUL, 0x9b05688cUL, 0x1f83d9abUL, 0x5be0cd19UL
    };
    uint8_t block[64];
    size_t bufLen = 0;
    uint64_t totalBits = 0;
    uint8_t chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) {
        totalBits += (uint64_t)n * 8ULL;
        for (size_t i = 0; i < n; i++) {
            block[bufLen++] = chunk[i];
            if (bufLen == 64) {
                Sha256Transform(state, block);
                bufLen = 0;
            }
        }
    }
    bool err = ferror(f) != 0;
    fclose(f);
    if (err) return 1;

    block[bufLen++] = 0x80;
    if (bufLen > 56) {
        while (bufLen < 64) block[bufLen++] = 0;
        Sha256Transform(state, block);
        bufLen = 0;
    }
    while (bufLen < 56) block[bufLen++] = 0;
    for (int i = 7; i >= 0; i--) {
        block[bufLen++] = (uint8_t)((totalBits >> (i * 8)) & 0xFF);
    }
    Sha256Transform(state, block);

    for (int i = 0; i < 8; i++) wprintf(L"%08x", state[i]);
    wprintf(L"  %s\n", target);
    return 0;
}

int Builtin_Crc32(wchar_t *args) {
    wchar_t filePath[MAX_PATH_LEN];
    if (!ParseSinglePath(args, filePath, _countof(filePath))) {
        wprintf(L"Usage: crc32 <file>\n");
        return 1;
    }
    FILE *f = NULL;
    if (_wfopen_s(&f, filePath, L"rb") != 0 || !f) {
        wprintf(L"Could not open %s.\n", filePath);
        return 1;
    }

    uint32_t crc = 0xFFFFFFFFu;
    uint8_t buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        for (size_t i = 0; i < n; i++) {
            crc ^= buf[i];
            for (int b = 0; b < 8; b++) {
                crc = (crc >> 1) ^ (0xEDB88320u & (-(int32_t)(crc & 1)));
            }
        }
    }
    bool err = ferror(f) != 0;
    fclose(f);
    if (err) return 1;
    wprintf(L"%08x  %s\n", ~crc, filePath);
    return 0;
}

/* ========================================================================= */
/* BASE64 RFC 4648 ENGINE                                                    */
/* ========================================================================= */

static const char kBase64Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int Base64CharVal(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

int Builtin_Base64(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_PATH_LEN];
    wchar_t filePath[MAX_PATH_LEN] = {0};
    bool decode = false;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (wcscmp(token, L"-d") == 0 || wcscmp(token, L"--decode") == 0) decode = true;
        else if (!filePath[0]) wcscpy_s(filePath, _countof(filePath), token);
    }

    FILE *f = stdin;
    if (filePath[0]) {
        if (_wfopen_s(&f, filePath, decode ? L"rt" : L"rb") != 0 || !f) {
            wprintf(L"Could not open %s.\n", filePath);
            return 1;
        }
    }

    if (!decode) {
        int oldInMode = (f == stdin) ? _setmode(_fileno(stdin), _O_BINARY) : -1;
        uint8_t in[3];
        size_t n;
        while ((n = fread(in, 1, 3, f)) > 0) {
            uint32_t v = ((uint32_t)in[0] << 16) |
                         (n > 1 ? ((uint32_t)in[1] << 8) : 0) |
                         (n > 2 ? (uint32_t)in[2] : 0);
            wprintf(L"%c%c%c%c",
                    (wchar_t)kBase64Alphabet[(v >> 18) & 0x3F],
                    (wchar_t)kBase64Alphabet[(v >> 12) & 0x3F],
                    n > 1 ? (wchar_t)kBase64Alphabet[(v >> 6) & 0x3F] : L'=',
                    n > 2 ? (wchar_t)kBase64Alphabet[v & 0x3F] : L'=');
        }
        wprintf(L"\n");
        if (oldInMode != -1) _setmode(_fileno(stdin), oldInMode);
    } else {
        fflush(stdout);
        int oldMode = _setmode(_fileno(stdout), _O_BINARY);
        int vals[4];
        int pad = 0, count = 0, ch;
        bool invalid = false;
        while ((ch = fgetc(f)) != EOF) {
            if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') continue;
            if (ch == '=') {
                if (count < 2 || pad >= 2) {
                    invalid = true;
                    break;
                }
                vals[count++] = 0;
                pad++;
            } else {
                int v = Base64CharVal(ch);
                if (v < 0 || pad > 0) {
                    invalid = true;
                    break;
                }
                vals[count++] = v;
            }
            if (count == 4) {
                if (pad == 2 && vals[2] != 0) {
                    invalid = true;
                    break;
                }
                if (pad == 1 && (vals[3] != 0)) {
                    invalid = true;
                    break;
                }
                uint32_t triple = ((uint32_t)vals[0] << 18) | ((uint32_t)vals[1] << 12) |
                                  ((uint32_t)vals[2] << 6) | (uint32_t)vals[3];
                fputc((int)((triple >> 16) & 0xFF), stdout);
                if (pad < 2) fputc((int)((triple >> 8) & 0xFF), stdout);
                if (pad < 1) fputc((int)(triple & 0xFF), stdout);
                count = 0;
                pad = 0;
            }
        }
        if (count != 0) invalid = true;
        fflush(stdout);
        if (oldMode != -1) _setmode(_fileno(stdout), oldMode);
        if (invalid) {
            fwprintf(stderr, L"base64: invalid input\n");
            if (f != stdin) fclose(f);
            return 1;
        }
    }

    if (f != stdin) fclose(f);
    return 0;
}

/* ========================================================================= */
/* UUID RFC 4122 V4 & PSEUDO-RANDOM NUMBER GENERATOR                         */
/* ========================================================================= */

static uint64_t s_RngState = 0;

static uint64_t NextRandom64(void) {
    if (s_RngState == 0) {
        uint64_t seed = 0;
        HMODULE hBcrypt = LoadLibraryW(L"bcrypt.dll");
        if (hBcrypt) {
            typedef LONG (WINAPI *pfnBCryptGenRandom)(LPVOID, PUCHAR, ULONG, ULONG);
            pfnBCryptGenRandom pGen = (pfnBCryptGenRandom)(void *)GetProcAddress(hBcrypt, "BCryptGenRandom");
            if (pGen) {
                pGen(NULL, (PUCHAR)&seed, sizeof(seed), 0x00000002 /* BCRYPT_USE_SYSTEM_PREFERRED_RNG */);
            }
            FreeLibrary(hBcrypt);
        }
        if (seed == 0) {
            LARGE_INTEGER qpc = {0};
            QueryPerformanceCounter(&qpc);
            seed = (uint64_t)qpc.QuadPart ^
                   ((uint64_t)GetTickCount64() << 16) ^
                   ((uint64_t)GetCurrentProcessId() << 32) ^
                   (uint64_t)GetCurrentThreadId() ^
                   0x853c49e6748fea9bULL;
        }
        seed = (seed ^ (seed >> 30)) * 0xbf58476d1ce4e5b9ULL;
        seed = (seed ^ (seed >> 27)) * 0x94d049bb133111ebULL;
        s_RngState = seed ^ (seed >> 31);
        if (s_RngState == 0) s_RngState = 0x853c49e6748fea9bULL;
    }
    s_RngState ^= s_RngState << 13;
    s_RngState ^= s_RngState >> 7;
    s_RngState ^= s_RngState << 17;
    return s_RngState;
}

int Builtin_Uuidgen(void) {
    uint64_t hi = NextRandom64();
    uint64_t lo = NextRandom64();
    hi = (hi & ~0x0000F000ULL) | 0x00004000ULL;
    lo = (lo & ~(0xC000ULL << 48)) | (0x8000ULL << 48);
    wprintf(L"%08x-%04x-%04x-%04x-%04x%08x\n",
            (uint32_t)(hi >> 32),
            (uint16_t)((hi >> 16) & 0xFFFF),
            (uint16_t)(hi & 0xFFFF),
            (uint16_t)(lo >> 48),
            (uint16_t)((lo >> 32) & 0xFFFF),
            (uint32_t)(lo & 0xFFFFFFFFu));
    return 0;
}

int Builtin_Random(wchar_t *args) {
    long long minVal = 0, maxVal = 32767;
    wchar_t *cursor = args;
    wchar_t t1[64], t2[64];
    if (ReadTokenEx(&cursor, t1, _countof(t1), true)) {
        if (ParseSignedInteger(t1, &minVal)) {
            if (ReadTokenEx(&cursor, t2, _countof(t2), true)) {
                ParseSignedInteger(t2, &maxVal);
            } else {
                maxVal = minVal;
                minVal = 0;
            }
        }
    }
    if (maxVal < minVal) {
        long long tmp = minVal;
        minVal = maxVal;
        maxVal = tmp;
    }
    uint64_t span = (uint64_t)maxVal - (uint64_t)minVal;
    uint64_t offset = (span == UINT64_MAX) ? NextRandom64() : NextRandom64() % (span + 1);
    long long val = (long long)((uint64_t)minVal + offset);
    wprintf(L"%lld\n", val);
    return 0;
}
