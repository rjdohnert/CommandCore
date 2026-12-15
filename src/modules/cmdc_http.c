/*
 * CommandCore (cmdc)
 * Module: cmdc_http.c - HTTP / cURL Client Utility
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_sys_net.h"
#include "cmdc_core_utils.h"
#include "cmdc_crypto.h"

typedef LPVOID (WINAPI *PFN_InternetOpenW)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
typedef LPVOID (WINAPI *PFN_InternetConnectW)(LPVOID, LPCWSTR, WORD, LPCWSTR, LPCWSTR, DWORD, DWORD, DWORD_PTR);
typedef LPVOID (WINAPI *PFN_HttpOpenRequestW)(LPVOID, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR *, DWORD, DWORD_PTR);
typedef BOOL   (WINAPI *PFN_HttpSendRequestW)(LPVOID, LPCWSTR, DWORD, LPVOID, DWORD);
typedef BOOL   (WINAPI *PFN_HttpQueryInfoW)(LPVOID, DWORD, LPVOID, LPDWORD, LPDWORD);
typedef BOOL   (WINAPI *PFN_InternetSetOptionW)(LPVOID, DWORD, LPVOID, DWORD);
typedef BOOL   (WINAPI *PFN_InternetReadFile)(LPVOID, LPVOID, DWORD, LPDWORD);
typedef BOOL   (WINAPI *PFN_InternetCloseHandle)(LPVOID);

static void ApplyRequestCredentials(PFN_InternetSetOptionW setOption,
                                    LPVOID request, wchar_t *userPass) {
    if (!setOption || !request || !userPass || !*userPass) return;
    wchar_t *colon = wcschr(userPass, L':');
    if (!colon) return;
    *colon = L'\0';
    setOption(request, 40, userPass,
              (DWORD)(wcslen(userPass) + 1) * sizeof(wchar_t));
    setOption(request, 41, colon + 1,
              (DWORD)(wcslen(colon + 1) + 1) * sizeof(wchar_t));
    *colon = L':';
}

static void BytesToHexLower(const uint8_t *bytes, size_t len, char *outHex) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        outHex[i * 2 + 0] = hex[(bytes[i] >> 4) & 0x0F];
        outHex[i * 2 + 1] = hex[bytes[i] & 0x0F];
    }
    outHex[len * 2] = '\0';
}

/* Computes AWS Signature Version 4 headers using pure-C SHA-256 & HMAC-SHA256. */
static bool ApplyAwsSigV4Headers(const wchar_t *sigv4Spec, const wchar_t *methodW,
                                  const wchar_t *hostW, WORD port, const wchar_t *urlPathW,
                                  const char *body, DWORD bodyLen,
                                  const wchar_t *userPassW,
                                  wchar_t *customHeaders, size_t headersCap) {
    if (!sigv4Spec || !*sigv4Spec || !methodW || !hostW || !urlPathW || !customHeaders) return false;

    /* Parse aws:amz:<region>:<service> or <region>:<service> */
    char specA[256] = {0};
    WideCharToMultiByte(CP_UTF8, 0, sigv4Spec, -1, specA, (int)sizeof(specA), NULL, NULL);
    const char *region = NULL;
    const char *service = NULL;
    char *parts[4] = {0};
    int partCount = 0;
    char *p = specA;
    while (p && partCount < 4) {
        parts[partCount++] = p;
        char *c = strchr(p, ':');
        if (c) { *c = '\0'; p = c + 1; } else { p = NULL; }
    }
    if (partCount >= 4) {
        region = parts[2];
        service = parts[3];
    } else if (partCount == 2) {
        region = parts[0];
        service = parts[1];
    } else {
        return false;
    }
    if (!region || !*region || !service || !*service) return false;

    /* Read credentials from -u ACCESS:SECRET or environment variables */
    char accessKey[256] = {0};
    char secretKey[512] = {0};
    char sessionToken[2048] = {0};
    if (userPassW && *userPassW) {
        char upA[768] = {0};
        WideCharToMultiByte(CP_UTF8, 0, userPassW, -1, upA, (int)sizeof(upA), NULL, NULL);
        char *colon = strchr(upA, ':');
        if (colon) {
            *colon = '\0';
            strncpy_s(accessKey, sizeof(accessKey), upA, _TRUNCATE);
            strncpy_s(secretKey, sizeof(secretKey), colon + 1, _TRUNCATE);
        }
    }
    if (!accessKey[0]) GetEnvironmentVariableA("AWS_ACCESS_KEY_ID", accessKey, (DWORD)sizeof(accessKey));
    if (!secretKey[0]) GetEnvironmentVariableA("AWS_SECRET_ACCESS_KEY", secretKey, (DWORD)sizeof(secretKey));
    GetEnvironmentVariableA("AWS_SESSION_TOKEN", sessionToken, (DWORD)sizeof(sessionToken));
    if (!accessKey[0] || !secretKey[0]) {
        fwprintf(stderr, L"curl: --aws-sigv4 requires AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY (or -u ACCESS:SECRET)\n");
        return false;
    }

    SYSTEMTIME st;
    GetSystemTime(&st);
    char amzDate[32], dateStamp[16];
    _snprintf_s(amzDate, sizeof(amzDate), _TRUNCATE, "%04d%02d%02dT%02d%02d%02dZ",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    _snprintf_s(dateStamp, sizeof(dateStamp), _TRUNCATE, "%04d%02d%02d",
                st.wYear, st.wMonth, st.wDay);

    uint8_t payloadHash[32];
    CmdcSha256(body ? (const uint8_t *)body : (const uint8_t *)"", body ? (size_t)bodyLen : 0, payloadHash);
    char payloadHex[65];
    BytesToHexLower(payloadHash, 32, payloadHex);

    char methodA[32] = {0}, hostA[512] = {0}, fullPathA[2048] = {0};
    WideCharToMultiByte(CP_UTF8, 0, methodW, -1, methodA, (int)sizeof(methodA), NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, hostW, -1, hostA, (int)sizeof(hostA), NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, urlPathW, -1, fullPathA, (int)sizeof(fullPathA), NULL, NULL);

    char hostHdr[544];
    if (port != 80 && port != 443) {
        _snprintf_s(hostHdr, sizeof(hostHdr), _TRUNCATE, "%s:%u", hostA, (unsigned)port);
    } else {
        strncpy_s(hostHdr, sizeof(hostHdr), hostA, _TRUNCATE);
    }

    char *qmark = strchr(fullPathA, '?');
    const char *canonUri = fullPathA[0] ? fullPathA : "/";
    const char *canonQuery = "";
    if (qmark) {
        *qmark = '\0';
        canonQuery = qmark + 1;
    }

    char canonHeaders[3072];
    char signedHeaders[128];
    if (sessionToken[0]) {
        _snprintf_s(canonHeaders, sizeof(canonHeaders), _TRUNCATE,
                    "host:%s\nx-amz-content-sha256:%s\nx-amz-date:%s\nx-amz-security-token:%s\n",
                    hostHdr, payloadHex, amzDate, sessionToken);
        strcpy_s(signedHeaders, sizeof(signedHeaders), "host;x-amz-content-sha256;x-amz-date;x-amz-security-token");
    } else {
        _snprintf_s(canonHeaders, sizeof(canonHeaders), _TRUNCATE,
                    "host:%s\nx-amz-content-sha256:%s\nx-amz-date:%s\n",
                    hostHdr, payloadHex, amzDate);
        strcpy_s(signedHeaders, sizeof(signedHeaders), "host;x-amz-content-sha256;x-amz-date");
    }

    char canonReq[4096];
    _snprintf_s(canonReq, sizeof(canonReq), _TRUNCATE, "%s\n%s\n%s\n%s\n%s\n%s",
                methodA, canonUri, canonQuery, canonHeaders, signedHeaders, payloadHex);
    uint8_t canonReqHash[32];
    CmdcSha256((const uint8_t *)canonReq, strlen(canonReq), canonReqHash);
    char canonReqHex[65];
    BytesToHexLower(canonReqHash, 32, canonReqHex);

    char scope[256];
    _snprintf_s(scope, sizeof(scope), _TRUNCATE, "%s/%s/%s/aws4_request", dateStamp, region, service);
    char strToSign[512];
    _snprintf_s(strToSign, sizeof(strToSign), _TRUNCATE, "AWS4-HMAC-SHA256\n%s\n%s\n%s",
                amzDate, scope, canonReqHex);

    char aws4Secret[520];
    _snprintf_s(aws4Secret, sizeof(aws4Secret), _TRUNCATE, "AWS4%s", secretKey);
    uint8_t kDate[32], kRegion[32], kService[32], kSigning[32], sig[32];
    CmdcHmacSha256((const uint8_t *)aws4Secret, strlen(aws4Secret), (const uint8_t *)dateStamp, strlen(dateStamp), kDate);
    CmdcHmacSha256(kDate, 32, (const uint8_t *)region, strlen(region), kRegion);
    CmdcHmacSha256(kRegion, 32, (const uint8_t *)service, strlen(service), kService);
    CmdcHmacSha256(kService, 32, (const uint8_t *)"aws4_request", 12, kSigning);
    CmdcHmacSha256(kSigning, 32, (const uint8_t *)strToSign, strlen(strToSign), sig);
    SecureZeroMemory(aws4Secret, sizeof(aws4Secret));
    SecureZeroMemory(secretKey, sizeof(secretKey));

    char sigHex[65];
    BytesToHexLower(sig, 32, sigHex);

    char authLineA[4096];
    _snprintf_s(authLineA, sizeof(authLineA), _TRUNCATE,
                "X-Amz-Date: %s\r\nX-Amz-Content-Sha256: %s\r\n%s%s%s"
                "Authorization: AWS4-HMAC-SHA256 Credential=%s/%s, SignedHeaders=%s, Signature=%s\r\n",
                amzDate, payloadHex,
                sessionToken[0] ? "X-Amz-Security-Token: " : "",
                sessionToken[0] ? sessionToken : "",
                sessionToken[0] ? "\r\n" : "",
                accessKey, scope, signedHeaders, sigHex);

    wchar_t authLineW[4096] = {0};
    MultiByteToWideChar(CP_UTF8, 0, authLineA, -1, authLineW, (int)_countof(authLineW));
    if (wcslen(customHeaders) + wcslen(authLineW) + 1 < headersCap) {
        wcscat_s(customHeaders, headersCap, authLineW);
        return true;
    }
    return false;
}

/* Executes an HTTP/1.1 request over a Windows named pipe (e.g. Docker Engine). */
static int ExecuteNamedPipeHttpRequest(const wchar_t *socketPath, const wchar_t *methodW,
                                       const wchar_t *hostW, const wchar_t *urlPathW,
                                       const wchar_t *customHeadersW, const char *body, DWORD bodyLen,
                                       const wchar_t *outPath, bool includeHeaders,
                                       bool headOnly, bool failOnError, bool silent) {
    wchar_t pipePath[MAX_PATH_LEN] = {0};
    if (_wcsicmp(socketPath, L"/var/run/docker.sock") == 0 ||
        _wcsnicmp(socketPath, L"npipe:////./pipe/", 17) == 0) {
        if (_wcsnicmp(socketPath, L"npipe:////./pipe/", 17) == 0) {
            swprintf_s(pipePath, _countof(pipePath), L"\\\\.\\pipe\\%s", socketPath + 17);
        } else {
            wcscpy_s(pipePath, _countof(pipePath), L"\\\\.\\pipe\\docker_engine");
        }
    } else {
        wcscpy_s(pipePath, _countof(pipePath), socketPath);
    }

    HANDLE hPipe = CreateFileW(pipePath, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (hPipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
        if (WaitNamedPipeW(pipePath, 5000)) {
            hPipe = CreateFileW(pipePath, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        }
    }
    if (hPipe == INVALID_HANDLE_VALUE) {
        if (!silent) fwprintf(stderr, L"curl: failed to connect to pipe '%s' (error %lu)\n", pipePath, GetLastError());
        return 7;
    }

    char methodA[32] = {0}, hostA[512] = {0}, pathA[2048] = {0}, hdrsA[4096] = {0};
    WideCharToMultiByte(CP_UTF8, 0, methodW, -1, methodA, (int)sizeof(methodA), NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, hostW[0] ? hostW : L"localhost", -1, hostA, (int)sizeof(hostA), NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, urlPathW[0] ? urlPathW : L"/", -1, pathA, (int)sizeof(pathA), NULL, NULL);
    if (customHeadersW && *customHeadersW) {
        WideCharToMultiByte(CP_UTF8, 0, customHeadersW, -1, hdrsA, (int)sizeof(hdrsA), NULL, NULL);
    }

    char reqHead[8192];
    int reqHeadLen = _snprintf_s(reqHead, sizeof(reqHead), _TRUNCATE,
                                 "%s %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n%s%s\r\n",
                                 methodA, pathA, hostA,
                                 bodyLen > 0 ? "" : "",
                                 hdrsA);
    if (bodyLen > 0) {
        char clLine[64];
        _snprintf_s(clLine, sizeof(clLine), _TRUNCATE, "Content-Length: %lu\r\n", (unsigned long)bodyLen);
        reqHeadLen = _snprintf_s(reqHead, sizeof(reqHead), _TRUNCATE,
                                 "%s %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n%s%s\r\n",
                                 methodA, pathA, hostA, clLine, hdrsA);
    }

    DWORD written = 0;
    if (reqHeadLen <= 0 || !WriteFile(hPipe, reqHead, (DWORD)reqHeadLen, &written, NULL) ||
        (bodyLen > 0 && body && !WriteFile(hPipe, body, bodyLen, &written, NULL))) {
        CloseHandle(hPipe);
        if (!silent) fwprintf(stderr, L"curl: write failed on pipe '%s'\n", pipePath);
        return 55;
    }

    size_t cap = 65536, total = 0;
    char *resp = (char *)malloc(cap);
    if (!resp) { CloseHandle(hPipe); return 1; }
    DWORD nRead = 0;
    char buf[8192];
    while (ReadFile(hPipe, buf, sizeof(buf), &nRead, NULL) && nRead > 0) {
        if (total + nRead + 1 > cap) {
            size_t newCap = cap * 2;
            while (newCap < total + nRead + 1) newCap *= 2;
            char *tmp = (char *)realloc(resp, newCap);
            if (!tmp) { free(resp); CloseHandle(hPipe); return 1; }
            resp = tmp;
            cap = newCap;
        }
        memcpy(resp + total, buf, nRead);
        total += nRead;
    }
    resp[total] = '\0';
    CloseHandle(hPipe);

    char *hdrEnd = strstr(resp, "\r\n\r\n");
    size_t hdrBytes = hdrEnd ? (size_t)(hdrEnd - resp + 4) : total;
    const char *respBody = hdrEnd ? (hdrEnd + 4) : "";
    size_t respBodyLen = hdrEnd ? (total - hdrBytes) : 0;

    int statusCode = 200;
    const char *sp = strchr(resp, ' ');
    if (sp) statusCode = atoi(sp + 1);
    if (failOnError && statusCode >= 400) {
        free(resp);
        if (!silent) fwprintf(stderr, L"curl: (22) The requested URL returned error: %d\n", statusCode);
        return 22;
    }

    FILE *outF = NULL;
    if (outPath && *outPath) {
        if (_wfopen_s(&outF, outPath, L"wb") != 0 || !outF) {
            free(resp);
            return 23;
        }
    } else {
        outF = stdout;
    }

    if (includeHeaders || headOnly) {
        fwrite(resp, 1, hdrBytes, outF);
    }
    if (!headOnly && respBodyLen > 0) {
        /* Handle chunked transfer encoding if present */
        bool isChunked = false;
        for (size_t i = 0; i + 17 < hdrBytes; i++) {
            if (_strnicmp(resp + i, "Transfer-Encoding:", 18) == 0) {
                const char *eol = strstr(resp + i, "\r\n");
                size_t lineLen = eol ? (size_t)(eol - (resp + i)) : (hdrBytes - i);
                for (size_t j = 0; j + 6 < lineLen; j++) {
                    if (_strnicmp(resp + i + j, "chunked", 7) == 0) { isChunked = true; break; }
                }
            }
        }
        if (isChunked) {
            const char *cp = respBody;
            const char *cend = respBody + respBodyLen;
            while (cp < cend) {
                char *next = NULL;
                unsigned long chunkSz = strtoul(cp, &next, 16);
                if (!next || next == cp) break;
                const char *crlf = strstr(next, "\r\n");
                if (!crlf) break;
                cp = crlf + 2;
                if (chunkSz == 0 || cp + chunkSz > cend) break;
                fwrite(cp, 1, chunkSz, outF);
                cp += chunkSz + 2;
            }
        } else {
            fwrite(respBody, 1, respBodyLen, outF);
        }
    }

    if (outPath && *outPath) fclose(outF);
    free(resp);
    return 0;
}

/* Rejects names that could escape the target directory or address a Windows device. */
static bool IsSafeRemoteFileName(const wchar_t *name) {
    if (name[0] == L'\0' || name[0] == L'.' || wcspbrk(name, L"/\\:")) {
        return false;
    }
    wchar_t baseCheck[16] = {0};
    size_t bi = 0;
    while (name[bi] && name[bi] != L'.' && bi < 15) {
        baseCheck[bi] = (wchar_t)towupper(name[bi]);
        bi++;
    }
    static const wchar_t *reserved[] = { L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"COM2", L"COM3", L"COM4",
                                         L"COM5", L"COM6", L"COM7", L"COM8", L"COM9", L"LPT1", L"LPT2",
                                         L"LPT3", L"LPT4", L"LPT5", L"LPT6", L"LPT7", L"LPT8", L"LPT9" };
    for (size_t r = 0; r < _countof(reserved); r++) {
        if (wcscmp(baseCheck, reserved[r]) == 0) {
            return false;
        }
    }
    return true;
}

static void FilterRedirectHeaders(const wchar_t *source, wchar_t *out, size_t outCap) {
    out[0] = L'\0';
    const wchar_t *line = source;
    while (line && *line) {
        const wchar_t *end = wcsstr(line, L"\r\n");
        size_t lineLen = end ? (size_t)(end - line) : wcslen(line);
        bool sensitive =
            (lineLen >= 14 && _wcsnicmp(line, L"Authorization:", 14) == 0) ||
            (lineLen >= 20 && _wcsnicmp(line, L"Proxy-Authorization:", 20) == 0) ||
            (lineLen >= 7 && _wcsnicmp(line, L"Cookie:", 7) == 0);
        if (!sensitive) {
            size_t used = wcslen(out);
            size_t needed = lineLen + (end ? 2 : 0);
            if (used + needed + 1 <= outCap) {
                wmemcpy(out + used, line, lineLen);
                used += lineLen;
                if (end) {
                    out[used++] = L'\r';
                    out[used++] = L'\n';
                }
                out[used] = L'\0';
            }
        }
        if (!end) break;
        line = end + 2;
    }
}

static bool IsSupportedHttpOption(const wchar_t *option, bool *takesValue) {
    static const wchar_t *withValue[] = {
        L"-o", L"--output", L"-X", L"--request", L"-d", L"--data", L"--data-raw",
        L"-H", L"--header", L"-m", L"--max-time", L"--connect-timeout", L"-c",
        L"--cookie-jar", L"-b", L"--cookie", L"-D", L"--dump-header", L"-e",
        L"--referer", L"-r", L"--range", L"-u", L"--user", L"-x", L"--proxy",
        L"-U", L"--proxy-user", L"-A", L"--user-agent", L"-w", L"--write-out",
        L"-T", L"--upload-file", L"-C", L"--continue-at",
        L"--help", L"-h", L"--url", L"--unix-socket", L"--aws-sigv4",
        L"--oauth2-bearer"
    };
    static const wchar_t *withoutValue[] = {
        L"-O", L"--remote-name", L"-I", L"--head", L"-i", L"--include", L"-s",
        L"--silent", L"-sS", L"-v", L"--verbose", L"--no-progress", L"-k",
        L"--insecure", L"-L", L"--location", L"-f", L"--fail", L"-S",
        L"--show-error", L"-R", L"--remote-time", L"-J", L"--remote-header-name",
        L"-G", L"--get", L"-a", L"--append", L"-#", L"--progress-bar",
        L"-V", L"--version", L"--create-dirs", L"--compressed", L"--k8s-incluster"
    };
    for (size_t i = 0; i < _countof(withValue); i++) {
        if (wcscmp(option, withValue[i]) == 0) {
            *takesValue = true;
            return true;
        }
    }
    for (size_t i = 0; i < _countof(withoutValue); i++) {
        if (wcscmp(option, withoutValue[i]) == 0) {
            *takesValue = false;
            return true;
        }
    }
    *takesValue = false;
    return false;
}

int Builtin_Http(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t token[MAX_CMD_LEN];
    wchar_t url[2048] = {0};
    wchar_t outPath[MAX_PATH_LEN] = {0};
    wchar_t method[32] = L"GET";
    wchar_t userAgent[256] = L"CommandCore-curl/1.0";
    wchar_t customHeaders[4096] = {0};
    wchar_t postDataW[MAX_CMD_LEN] = {0};
    bool hasPostData = false;
    bool headOnly = false;
    bool includeHeaders = false;
    bool silent = false;
    bool insecure = false;
    bool autoOutName = false;
    bool methodExplicit = false;
    bool verbose = false;
    bool showProgress = false;
    bool failOnError = false; /* -f: fail fast on HTTP errors */
    bool showError = false;   /* -S: show error even in silent mode */
    bool followRedirects = false; /* -L: follow redirects */
    bool remoteTime = false;  /* -R: set remote file time */
    bool remoteHeaderName = false; /* -J: use header-provided filename */
    long maxTime = 0;         /* -m: max transfer time in seconds */
    long connectTimeout = 0;  /* --connect-timeout */
    wchar_t cookieJar[MAX_PATH_LEN] = {0}; /* -c: save cookies */
    wchar_t cookieData[4096] = {0};        /* -b: send cookies */
    wchar_t dumpHeader[MAX_PATH_LEN] = {0}; /* -D: dump headers to file */
    wchar_t referer[2048] = {0};           /* -e: referer URL */
    wchar_t range[256] = {0};              /* -r: byte range */
    wchar_t userPass[512] = {0};           /* -u: user:password */
    wchar_t proxy[2048] = {0};             /* -x: proxy */
    wchar_t proxyUser[512] = {0};          /* -U: proxy user:pass */
    bool useGet = false;                   /* -G: put post data in URL */
    bool appendMode = false;               /* -a: append to file */
    wchar_t uploadFile[MAX_PATH_LEN] = {0}; /* -T: upload file */
    bool listOnly = false;                 /* -l: list only (FTP) */
    bool useAscii = false;                 /* -B: ASCII transfer */
    wchar_t timeCond[256] = {0};           /* -z: time condition */
    long speedLimit = 0;                   /* -Y: speed limit */
    long speedTime = 0;                    /* -y: speed time */
    bool noBuffer = false;                 /* -N: no buffering */
    bool globOff = false;                  /* -g: disable globbing */
    bool disableCurlrc = false;            /* -q: disable .curlrc */
    bool junkSessionCookies = false;       /* -j: ignore session cookies */
    bool createDirs = false;               /* --create-dirs */
    bool compressed = false;               /* --compressed */
    bool anyAuth = false;                  /* --anyauth */
    bool basicAuth = false;                /* --basic */
    bool digestAuth = false;               /* --digest */
    bool ntlmAuth = false;                 /* --ntlm */
    bool negotiateAuth = false;            /* --negotiate */
    wchar_t caCert[MAX_PATH_LEN] = {0};    /* --cacert */
    wchar_t caPath[MAX_PATH_LEN] = {0};    /* --capath */
    wchar_t clientCert[MAX_PATH_LEN] = {0}; /* -E: client cert */
    wchar_t certType[64] = {0};            /* --cert-type */
    wchar_t ciphers[512] = {0};            /* --ciphers */
    wchar_t curves[512] = {0};             /* --curves */
    bool certStatus = false;               /* --cert-status */
    bool falseStart = false;               /* --false-start */
    bool tlsv1 = false, tlsv11 = false, tlsv12 = false, tlsv13 = false; /* TLS versions */
    bool sslv2 = false, sslv3 = false;     /* SSL versions (insecure) */
    wchar_t writeOut[1024] = {0};          /* -w: write-out format */
    bool versionOnly = false;              /* -V: show version */
    bool helpOnly = false;                 /* -h: show help */
    wchar_t helpSubject[256] = {0};        /* -h subject */
    bool manual = false;                   /* -M: manual */
    bool netrc = false;                    /* -n: read .netrc */
    bool proxyTunnel = false;              /* -p: proxy tunnel */
    wchar_t quoteCmd[1024] = {0};          /* -Q: quote command */
    wchar_t telnetOpt[512] = {0};          /* -t: telnet option */
    bool parallel = false;                 /* -Z: parallel transfers */
    long parallelMax = 0;                  /* --parallel-max */
    bool happyEyeballs = false;            /* --happy-eyeballs-timeout-ms */
    long happyEyeballsTimeout = 0;
    wchar_t dnsInterface[256] = {0};       /* --dns-interface */
    wchar_t dnsIpv4[64] = {0};             /* --dns-ipv4-addr */
    wchar_t dnsIpv6[64] = {0};             /* --dns-ipv6-addr */
    wchar_t dnsServers[512] = {0};         /* --dns-servers */
    bool dohInsecure = false;              /* --doh-insecure */
    wchar_t dohUrl[2048] = {0};            /* --doh-url */
    bool disallowUsernameInUrl = false;    /* --disallow-username-in-url */
    bool ftpSkipPasvIp = false;            /* --ftp-skip-pasv-ip */
    bool ftpSslCcc = false;                /* --ftp-ssl-ccc */
    wchar_t ftpSslCccMode[64] = {0};       /* --ftp-ssl-ccc-mode */
    bool ftpSslControl = false;            /* --ftp-ssl-control */
    wchar_t ftpAccount[256] = {0};         /* --ftp-account */
    wchar_t ftpAlternativeToUser[256] = {0}; /* --ftp-alternative-to-user */
    bool ftpCreateDirs = false;            /* --ftp-create-dirs */
    wchar_t ftpMethod[64] = {0};           /* --ftp-method */
    bool ftpPasv = false;                  /* --ftp-pasv */
    wchar_t ftpPort[256] = {0};            /* -P: ftp port */
    bool ftpPret = false;                  /* --ftp-pret */
    wchar_t engine[256] = {0};             /* --engine */
    wchar_t egdFile[MAX_PATH_LEN] = {0};   /* --egd-file */
    wchar_t crlFile[MAX_PATH_LEN] = {0};   /* --crlfile */
    bool crlf = false;                     /* --crlf */
    wchar_t configFile[MAX_PATH_LEN] = {0}; /* -K: config file */
    wchar_t connectTo[512] = {0};          /* --connect-to */
    long continueAt = 0;                   /* -C: continue-at */
    bool createFileMode = false;           /* --create-file-mode */
    long createFileModeVal = 0;
    wchar_t dataAscii[MAX_CMD_LEN] = {0};  /* --data-ascii */
    wchar_t dataBinary[MAX_CMD_LEN] = {0}; /* --data-binary */
    wchar_t dataUrlencode[MAX_CMD_LEN] = {0}; /* --data-urlencode */
    wchar_t delegation[64] = {0};          /* --delegation */
    bool disableEprt = false;              /* --disable-eprt */
    bool disableEpsv = false;              /* --disable-epsv */
    wchar_t etagCompare[MAX_PATH_LEN] = {0}; /* --etag-compare */
    wchar_t etagSave[MAX_PATH_LEN] = {0};  /* --etag-save */
    long expect100Timeout = 0;             /* --expect100-timeout */
    bool failEarly = false;                /* --fail-early */
    bool failWithBody = false;             /* --fail-with-body */
    bool followSpec = false;               /* --follow */
    wchar_t form[MAX_CMD_LEN] = {0};       /* -F: form data */
    bool formEscape = false;               /* --form-escape */
    wchar_t formString[MAX_CMD_LEN] = {0}; /* --form-string */
    wchar_t haproxyClientip[64] = {0};     /* --haproxy-clientip */
    bool haproxyProtocol = false;          /* --haproxy-protocol */
    wchar_t hostpubmd5[64] = {0};          /* --hostpubmd5 */
    wchar_t interface[256] = {0};          /* --interface */
    bool ipv4 = false, ipv6 = false;       /* -4, -6 */
    bool keepalive = false;                /* --keepalive */
    long keepaliveTime = 0;                /* --keepalive-time */
    wchar_t key[MAX_PATH_LEN] = {0};       /* --key */
    wchar_t keyType[64] = {0};             /* --key-type */
    bool krb4 = false;                     /* --krb4 */
    wchar_t krb4Level[64] = {0};
    bool libcurl = false;                  /* --libcurl */
    wchar_t libcurlFile[MAX_PATH_LEN] = {0};
    bool limitRate = false;                /* --limit-rate */
    long limitRateVal = 0;
    wchar_t localPort[64] = {0};           /* --local-port */
    bool locationTrusted = false;          /* --location-trusted */
    long maxFilesize = 0;                  /* --max-filesize */
    long maxRedirs = 0;                    /* --max-redirs */
    wchar_t metalink[MAX_PATH_LEN] = {0};  /* --metalink */
    bool negotiate = false;                /* --negotiate */
    bool netrcOptional = false;            /* --netrc-optional */
    wchar_t netrcFile[MAX_PATH_LEN] = {0}; /* --netrc-file */
    bool next = false;                     /* --next */
    bool noAlpn = false;                   /* --no-alpn */
    bool noKeepalive = false;              /* --no-keepalive */
    bool noNpn = false;                    /* --no-npn */
    bool noSessionid = false;              /* --no-sessionid */
    bool noproxy = false;                  /* --noproxy */
    wchar_t noproxyList[1024] = {0};
    bool oauth2Bearer = false;             /* --oauth2-bearer */
    wchar_t oauth2Token[512] = {0};
    wchar_t awsSigv4Spec[256] = {0};        /* --aws-sigv4 */
    bool k8sIncluster = false;             /* --k8s-incluster */
    wchar_t outputDir[MAX_PATH_LEN] = {0}; /* --output-dir */
    bool pathAsIs = false;                 /* --path-as-is */
    bool pinnedpubkey = false;             /* --pinnedpubkey */
    wchar_t pinnedpubkeyList[512] = {0};
    bool post301 = false, post302 = false, post303 = false; /* --post301/2/3 */
    bool preproxy = false;                 /* --preproxy */
    wchar_t preproxyUrl[2048] = {0};
    bool progressBar = false;              /* -#: progress bar */
    bool proto = false;                    /* --proto */
    wchar_t protoList[512] = {0};
    bool protoDefault = false;             /* --proto-default */
    wchar_t protoDefaultList[512] = {0};
    bool protoRedir = false;               /* --proto-redir */
    wchar_t protoRedirList[512] = {0};
    bool proxyAnyauth = false;             /* --proxy-anyauth */
    bool proxyBasic = false;               /* --proxy-basic */
    bool proxyDigest = false;              /* --proxy-digest */
    bool proxyNegotiate = false;           /* --proxy-negotiate */
    bool proxyNtlm = false;                /* --proxy-ntlm */
    wchar_t proxyCacert[MAX_PATH_LEN] = {0}; /* --proxy-cacert */
    wchar_t proxyCapath[MAX_PATH_LEN] = {0}; /* --proxy-capath */
    wchar_t proxyCert[MAX_PATH_LEN] = {0}; /* --proxy-cert */
    wchar_t proxyCertType[64] = {0};       /* --proxy-cert-type */
    wchar_t proxyCiphers[512] = {0};       /* --proxy-ciphers */
    wchar_t proxyCrlfile[MAX_PATH_LEN] = {0}; /* --proxy-crlfile */
    bool proxyInsecure = false;            /* --proxy-insecure */
    wchar_t proxyKey[MAX_PATH_LEN] = {0};  /* --proxy-key */
    wchar_t proxyKeyType[64] = {0};        /* --proxy-key-type */
    wchar_t proxyPass[512] = {0};          /* --proxy-pass */
    wchar_t proxyPinnedpubkey[512] = {0};  /* --proxy-pinnedpubkey */
    wchar_t proxyServiceName[256] = {0};   /* --proxy-service-name */
    bool proxySslAllowBeast = false;       /* --proxy-ssl-allow-beast */
    bool proxySslAutoClientCert = false;   /* --proxy-ssl-auto-client-cert */
    wchar_t proxyTls13Ciphers[512] = {0};  /* --proxy-tls13-ciphers */
    wchar_t proxyTlsauthtype[64] = {0};    /* --proxy-tlsauthtype */
    wchar_t proxyTlspassword[512] = {0};   /* --proxy-tlspassword */
    wchar_t proxyTlsuser[256] = {0};       /* --proxy-tlsuser */
    bool proxyTlsv1 = false;               /* --proxy-tlsv1 */
    bool proxyTlsv11 = false;              /* --proxy-tlsv1.1 */
    bool proxyTlsv12 = false;              /* --proxy-tlsv1.2 */
    bool proxyTlsv13 = false;              /* --proxy-tlsv1.3 */
    wchar_t proxyUserPwd[512] = {0};       /* --proxy-user */
    bool proxy1 = false;                   /* --proxy1.0 */
    wchar_t proxy1Url[2048] = {0};
    bool randomFile = false;               /* --random-file */
    wchar_t randomFilePath[MAX_PATH_LEN] = {0};
    bool raw = false;                      /* --raw */
    bool remoteNameAll = false;            /* --remote-name-all */
    bool requestTarget = false;            /* --request-target */
    wchar_t requestTargetPath[2048] = {0};
    bool resolve = false;                  /* --resolve */
    wchar_t resolveList[1024] = {0};
    bool retry = false;                    /* --retry */
    long retryCount = 0;
    long retryDelay = 0;                   /* --retry-delay */
    long retryMaxTime = 0;                 /* --retry-max-time */
    bool saslAuthzid = false;              /* --sasl-authzid */
    wchar_t saslAuthzidVal[256] = {0};
    bool saslIr = false;                   /* --sasl-ir */
    bool serviceName = false;              /* --service-name */
    wchar_t serviceNameVal[256] = {0};
    bool socks4 = false, socks4a = false, socks5 = false, socks5Hostname = false; /* SOCKS */
    wchar_t socksProxy[2048] = {0};
    bool socks5Basic = false;              /* --socks5-basic */
    bool socks5Gssapi = false;             /* --socks5-gssapi */
    wchar_t socks5GssapiNec[64] = {0};     /* --socks5-gssapi-nec */
    wchar_t socks5GssapiService[256] = {0}; /* --socks5-gssapi-service */
    bool ssl = false;                      /* --ssl */
    bool sslAllowBeast = false;            /* --ssl-allow-beast */
    bool sslAutoClientCert = false;        /* --ssl-auto-client-cert */
    bool sslNoRevoke = false;              /* --ssl-no-revoke */
    bool sslRevokeBestEffort = false;      /* --ssl-revoke-best-effort */
    bool sslv2_ = false, sslv3_ = false;   /* --sslv2, --sslv3 */
    bool stderrRedirect = false;             /* --stderr */
    wchar_t stderrFile[MAX_PATH_LEN] = {0};
    bool styledOutput = false;             /* --styled-output */
    bool suppressConnectHeaders = false;   /* --suppress-connect-headers */
    bool tcpFastopen = false;              /* --tcp-fastopen */
    bool tcpNodelay = false;               /* --tcp-nodelay */
    bool telnet = false;                   /* --telnet */
    wchar_t telnetOptions[512] = {0};
    bool tftpBlksize = false;              /* --tftp-blksize */
    long tftpBlksizeVal = 0;
    bool tftpNoOptions = false;            /* --tftp-no-options */
    bool timeCond_ = false;                /* --time-cond */
    wchar_t timeCondVal[256] = {0};
    bool tlsMax = false;                   /* --tls-max */
    wchar_t tlsMaxVersion[64] = {0};
    bool tls13Ciphers = false;             /* --tls13-ciphers */
    wchar_t tls13CiphersList[512] = {0};
    bool tlsauthtype = false;              /* --tlsauthtype */
    wchar_t tlsauthtypeVal[64] = {0};
    bool tlspassword = false;              /* --tlspassword */
    wchar_t tlspasswordVal[512] = {0};
    bool tlsuser = false;                  /* --tlsuser */
    wchar_t tlsuserVal[256] = {0};
    bool tlsv1_ = false, tlsv11_ = false, tlsv12_ = false, tlsv13_ = false; /* TLS */
    bool trEncoding = false;               /* --tr-encoding */
    bool trace = false;                    /* --trace */
    wchar_t traceFile[MAX_PATH_LEN] = {0};
    bool traceAscii = false;               /* --trace-ascii */
    wchar_t traceAsciiFile[MAX_PATH_LEN] = {0};
    bool traceTime = false;                /* --trace-time */
    bool unixSocket = false;               /* --unix-socket */
    wchar_t unixSocketPath[MAX_PATH_LEN] = {0};
    bool upload = false;                   /* --upload */
    wchar_t uploadFlags[256] = {0};
    bool urlFlag = false;                    /* --url */
    wchar_t urlVal[2048] = {0};
    bool useAscii_ = false;                  /* --use-ascii */
    bool userFlag = false;                   /* --user */
    wchar_t userVal[512] = {0};
    bool userAgentFlag = false;              /* --user-agent */
    wchar_t userAgentVal[512] = {0};
    bool verbose_ = false;                   /* --verbose */
    bool version = false;                    /* --version */
    bool writeOut_ = false;                  /* --write-out */
    wchar_t writeOutVal[1024] = {0};
    bool xattr = false;                      /* --xattr */
    bool xml = false;                        /* --xml */

    wchar_t *preflight = args;
    wchar_t preflightToken[MAX_CMD_LEN];
    bool skipOptionValue = false;
    while (ReadTokenEx(&preflight, preflightToken, _countof(preflightToken), true)) {
        if (skipOptionValue) {
            skipOptionValue = false;
            continue;
        }
        if (preflightToken[0] == L'-' && preflightToken[1] != L'\0') {
            bool takesValue = false;
            if (!IsSupportedHttpOption(preflightToken, &takesValue)) {
                fwprintf(stderr, L"curl: option '%s' is not supported by the CommandCore HTTP backend\n",
                         preflightToken);
                return 2;
            }
            skipOptionValue = takesValue;
        }
    }

    /* Suppress unused variable warnings for parsed-but-not-yet-implemented options */
    (void)anyAuth; (void)basicAuth; (void)certStatus; (void)continueAt; (void)createFileMode;
    (void)createFileModeVal; (void)crlf; (void)digestAuth; (void)disableCurlrc; (void)disableEprt;
    (void)disableEpsv; (void)disallowUsernameInUrl; (void)dohInsecure; (void)expect100Timeout;
    (void)failEarly; (void)failWithBody; (void)falseStart; (void)followRedirects; (void)followSpec;
    (void)formEscape; (void)ftpCreateDirs; (void)ftpPasv; (void)ftpPret; (void)ftpSkipPasvIp;
    (void)ftpSslCcc; (void)ftpSslControl; (void)globOff; (void)happyEyeballs; (void)happyEyeballsTimeout;
    (void)haproxyProtocol; (void)helpOnly; (void)ipv4; (void)ipv6; (void)junkSessionCookies;
    (void)keepalive; (void)keepaliveTime; (void)krb4; (void)libcurl; (void)limitRate;
    (void)limitRateVal; (void)listOnly; (void)locationTrusted; (void)manual; (void)maxFilesize;
    (void)maxRedirs; (void)negotiate; (void)negotiateAuth; (void)netrc; (void)netrcOptional;
    (void)next; (void)noAlpn; (void)noBuffer; (void)noKeepalive; (void)noNpn; (void)noproxy;
    (void)noSessionid; (void)ntlmAuth; (void)parallel; (void)parallelMax;
    (void)pathAsIs; (void)pinnedpubkey; (void)post301; (void)post302; (void)post303;
    (void)preproxy; (void)progressBar; (void)proto; (void)protoDefault; (void)protoRedir;
    (void)proxy1; (void)proxyAnyauth; (void)proxyBasic; (void)proxyDigest; (void)proxyInsecure;
    (void)proxyNegotiate; (void)proxyNtlm; (void)proxySslAllowBeast; (void)proxySslAutoClientCert;
    (void)proxyTlsv1; (void)proxyTlsv11; (void)proxyTlsv12; (void)proxyTlsv13; (void)proxyTunnel;
    (void)randomFile; (void)raw; (void)remoteNameAll; (void)requestTarget; (void)resolve;
    (void)retry; (void)retryCount; (void)retryDelay; (void)retryMaxTime; (void)saslAuthzid;
    (void)saslIr; (void)serviceName; (void)socks4; (void)socks4a; (void)socks5; (void)socks5Basic;
    (void)socks5Gssapi; (void)socks5Hostname; (void)speedLimit; (void)speedTime; (void)ssl;
    (void)sslAllowBeast; (void)sslAutoClientCert; (void)sslNoRevoke; (void)sslRevokeBestEffort;
    (void)sslv2; (void)sslv2_; (void)sslv3; (void)sslv3_; (void)stderrRedirect; (void)styledOutput;
    (void)suppressConnectHeaders; (void)tcpFastopen; (void)tcpNodelay; (void)telnet; (void)tftpBlksize;
    (void)tftpBlksizeVal; (void)tftpNoOptions; (void)timeCond_; (void)tls13Ciphers; (void)tlsauthtype;
    (void)tlsMax; (void)tlspassword; (void)tlsuser; (void)tlsv1; (void)tlsv1_; (void)tlsv11;
    (void)tlsv11_; (void)tlsv12; (void)tlsv12_; (void)tlsv13; (void)tlsv13_; (void)trace;
    (void)traceAscii; (void)traceTime; (void)trEncoding; (void)upload;
    (void)urlFlag; (void)useAscii; (void)useAscii_; (void)useGet; (void)userFlag; (void)verbose_;
    (void)version; (void)versionOnly; (void)writeOut_; (void)xattr; (void)xml;

    while (ReadTokenEx(&cursor, token, _countof(token), true)) {
        if (wcscmp(token, L"-o") == 0 || wcscmp(token, L"--output") == 0) {
            if (!ReadTokenEx(&cursor, outPath, _countof(outPath), true)) {
                wprintf(L"Error: -o requires an output filename.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-O") == 0 || wcscmp(token, L"--remote-name") == 0) {
            autoOutName = true;
        } else if (wcscmp(token, L"-X") == 0 || wcscmp(token, L"--request") == 0) {
            if (!ReadTokenEx(&cursor, method, _countof(method), true)) {
                wprintf(L"Error: -X requires an HTTP method.\n");
                return 1;
            }
            /* WinINet requires uppercase HTTP verbs */
            for (wchar_t *m = method; *m; m++) *m = (wchar_t)towupper(*m);
            methodExplicit = true;
        } else if (wcscmp(token, L"-d") == 0 || wcscmp(token, L"--data") == 0 || wcscmp(token, L"--data-raw") == 0) {
            if (!ReadTokenEx(&cursor, postDataW, _countof(postDataW), true)) {
                wprintf(L"Error: -d requires request body data.\n");
                return 1;
            }
            hasPostData = true;
            if (!methodExplicit) wcscpy_s(method, _countof(method), L"POST");
        } else if (wcscmp(token, L"-H") == 0 || wcscmp(token, L"--header") == 0) {
            wchar_t hdr[1024];
            if (!ReadTokenEx(&cursor, hdr, _countof(hdr), true)) {
                wprintf(L"Error: -H requires a header string.\n");
                return 1;
            }
            if (wcslen(customHeaders) + wcslen(hdr) + 3 < _countof(customHeaders)) {
                wcscat_s(customHeaders, _countof(customHeaders), hdr);
                wcscat_s(customHeaders, _countof(customHeaders), L"\r\n");
            }
        } else if (wcscmp(token, L"-I") == 0 || wcscmp(token, L"--head") == 0) {
            headOnly = true;
            includeHeaders = true;
            if (!methodExplicit) wcscpy_s(method, _countof(method), L"HEAD");
        } else if (wcscmp(token, L"-i") == 0 || wcscmp(token, L"--include") == 0) {
            includeHeaders = true;
        } else if (wcscmp(token, L"-s") == 0 ||
                   wcscmp(token, L"--silent") == 0 ||
                   wcscmp(token, L"-sS") == 0) {
            silent = true;
            showProgress = false;
            if (wcscmp(token, L"-sS") == 0) showError = true;
        } else if (wcscmp(token, L"-v") == 0 || wcscmp(token, L"--verbose") == 0) {
            verbose = true;
        } else if (wcscmp(token, L"--no-progress") == 0) {
            showProgress = false;
            showProgress = false;
        } else if (wcscmp(token, L"-k") == 0 || wcscmp(token, L"--insecure") == 0) {
            insecure = true;
        } else if (wcscmp(token, L"-L") == 0 || wcscmp(token, L"--location") == 0) {
            followRedirects = true;
            /* WinINet only follows redirects within the same protocol scheme.
               For HTTP->HTTPS or HTTPS->HTTP, we must handle manually. */
        } else if (wcscmp(token, L"-f") == 0 || wcscmp(token, L"--fail") == 0) {
            failOnError = true;
        } else if (wcscmp(token, L"-S") == 0 || wcscmp(token, L"--show-error") == 0) {
            showError = true;
        } else if (wcscmp(token, L"-R") == 0 || wcscmp(token, L"--remote-time") == 0) {
            remoteTime = true;
        } else if (wcscmp(token, L"-J") == 0 || wcscmp(token, L"--remote-header-name") == 0) {
            remoteHeaderName = true;
        } else if (wcscmp(token, L"-m") == 0 || wcscmp(token, L"--max-time") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: -m requires a timeout in seconds.\n");
                return 1;
            }
            maxTime = _wtol(token);
        } else if (wcscmp(token, L"--connect-timeout") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --connect-timeout requires a timeout in seconds.\n");
                return 1;
            }
            connectTimeout = _wtol(token);
        } else if (wcscmp(token, L"-c") == 0 || wcscmp(token, L"--cookie-jar") == 0) {
            if (!ReadTokenEx(&cursor, cookieJar, _countof(cookieJar), true)) {
                wprintf(L"Error: -c requires a cookie jar filename.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-b") == 0 || wcscmp(token, L"--cookie") == 0) {
            if (!ReadTokenEx(&cursor, cookieData, _countof(cookieData), true)) {
                wprintf(L"Error: -b requires cookie data or filename.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-D") == 0 || wcscmp(token, L"--dump-header") == 0) {
            if (!ReadTokenEx(&cursor, dumpHeader, _countof(dumpHeader), true)) {
                wprintf(L"Error: -D requires a header dump filename.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-e") == 0 || wcscmp(token, L"--referer") == 0) {
            if (!ReadTokenEx(&cursor, referer, _countof(referer), true)) {
                wprintf(L"Error: -e requires a referer URL.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-C") == 0 || wcscmp(token, L"--continue-at") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: -C requires offset or '-' for auto resume.\n");
                return 1;
            }
            if (wcscmp(token, L"-") == 0) {
                continueAt = -1;
            } else {
                continueAt = _wtoi64(token);
            }
        } else if (wcscmp(token, L"-r") == 0 || wcscmp(token, L"--range") == 0) {
            if (!ReadTokenEx(&cursor, range, _countof(range), true)) {
                wprintf(L"Error: -r requires a byte range (e.g. 0-1023).\n");
                return 1;
            }
        } else if (wcscmp(token, L"-u") == 0 || wcscmp(token, L"--user") == 0) {
            if (!ReadTokenEx(&cursor, userPass, _countof(userPass), true)) {
                wprintf(L"Error: -u requires user:password.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-x") == 0 || wcscmp(token, L"--proxy") == 0) {
            if (!ReadTokenEx(&cursor, proxy, _countof(proxy), true)) {
                wprintf(L"Error: -x requires a proxy URL.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-U") == 0 || wcscmp(token, L"--proxy-user") == 0) {
            if (!ReadTokenEx(&cursor, proxyUser, _countof(proxyUser), true)) {
                wprintf(L"Error: -U requires proxy user:password.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-G") == 0 || wcscmp(token, L"--get") == 0) {
            useGet = true;
        } else if (wcscmp(token, L"-a") == 0 || wcscmp(token, L"--append") == 0) {
            appendMode = true;
        } else if (wcscmp(token, L"-T") == 0 || wcscmp(token, L"--upload-file") == 0) {
            if (!ReadTokenEx(&cursor, uploadFile, _countof(uploadFile), true)) {
                wprintf(L"Error: -T requires an upload filename.\n");
                return 1;
            }
            if (!methodExplicit) wcscpy_s(method, _countof(method), L"PUT");
        } else if (wcscmp(token, L"-l") == 0 || wcscmp(token, L"--list-only") == 0) {
            listOnly = true;
        } else if (wcscmp(token, L"-B") == 0 || wcscmp(token, L"--use-ascii") == 0) {
            useAscii = true;
        } else if (wcscmp(token, L"-z") == 0 || wcscmp(token, L"--time-cond") == 0) {
            if (!ReadTokenEx(&cursor, timeCond, _countof(timeCond), true)) {
                wprintf(L"Error: -z requires a time condition.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-Y") == 0 || wcscmp(token, L"--speed-limit") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: -Y requires a speed limit.\n");
                return 1;
            }
            speedLimit = _wtol(token);
        } else if (wcscmp(token, L"-y") == 0 || wcscmp(token, L"--speed-time") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: -y requires a speed time.\n");
                return 1;
            }
            speedTime = _wtol(token);
        } else if (wcscmp(token, L"-N") == 0 || wcscmp(token, L"--no-buffer") == 0) {
            noBuffer = true;
        } else if (wcscmp(token, L"-g") == 0 || wcscmp(token, L"--globoff") == 0) {
            globOff = true;
        } else if (wcscmp(token, L"-q") == 0 || wcscmp(token, L"--disable") == 0) {
            disableCurlrc = true;
        } else if (wcscmp(token, L"-j") == 0 || wcscmp(token, L"--junk-session-cookies") == 0) {
            junkSessionCookies = true;
        } else if (wcscmp(token, L"--create-dirs") == 0) {
            createDirs = true;
        } else if (wcscmp(token, L"--compressed") == 0) {
            compressed = true;
        } else if (wcscmp(token, L"--anyauth") == 0) {
            anyAuth = true;
        } else if (wcscmp(token, L"--basic") == 0) {
            basicAuth = true;
        } else if (wcscmp(token, L"--digest") == 0) {
            digestAuth = true;
        } else if (wcscmp(token, L"--ntlm") == 0) {
            ntlmAuth = true;
        } else if (wcscmp(token, L"--negotiate") == 0) {
            negotiateAuth = true;
        } else if (wcscmp(token, L"--cacert") == 0) {
            if (!ReadTokenEx(&cursor, caCert, _countof(caCert), true)) {
                wprintf(L"Error: --cacert requires a CA certificate file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--capath") == 0) {
            if (!ReadTokenEx(&cursor, caPath, _countof(caPath), true)) {
                wprintf(L"Error: --capath requires a CA directory.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-E") == 0 || wcscmp(token, L"--cert") == 0) {
            if (!ReadTokenEx(&cursor, clientCert, _countof(clientCert), true)) {
                wprintf(L"Error: -E requires a client certificate file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--cert-type") == 0) {
            if (!ReadTokenEx(&cursor, certType, _countof(certType), true)) {
                wprintf(L"Error: --cert-type requires a certificate type.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ciphers") == 0) {
            if (!ReadTokenEx(&cursor, ciphers, _countof(ciphers), true)) {
                wprintf(L"Error: --ciphers requires a cipher list.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--curves") == 0) {
            if (!ReadTokenEx(&cursor, curves, _countof(curves), true)) {
                wprintf(L"Error: --curves requires a curve list.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--cert-status") == 0) {
            certStatus = true;
        } else if (wcscmp(token, L"--false-start") == 0) {
            falseStart = true;
        } else if (wcscmp(token, L"--tlsv1") == 0) {
            tlsv1 = true;
        } else if (wcscmp(token, L"--tlsv1.1") == 0) {
            tlsv11 = true;
        } else if (wcscmp(token, L"--tlsv1.2") == 0) {
            tlsv12 = true;
        } else if (wcscmp(token, L"--tlsv1.3") == 0) {
            tlsv13 = true;
        } else if (wcscmp(token, L"--sslv2") == 0) {
            sslv2 = true;
        } else if (wcscmp(token, L"--sslv3") == 0) {
            sslv3 = true;
        } else if (wcscmp(token, L"-w") == 0 || wcscmp(token, L"--write-out") == 0) {
            if (!ReadTokenEx(&cursor, writeOut, _countof(writeOut), true)) {
                wprintf(L"Error: -w requires a write-out format.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-V") == 0 || wcscmp(token, L"--version") == 0) {
            versionOnly = true;
        } else if (wcscmp(token, L"-h") == 0) {
            helpOnly = true;
            helpSubject[0] = L'\0';
        } else if (wcscmp(token, L"--help") == 0) {
            helpOnly = true;
            helpSubject[0] = L'\0';
            wchar_t *peek = cursor;
            wchar_t subj[256];
            if (ReadTokenEx(&peek, subj, _countof(subj), true) && subj[0] != L'-') {
                ReadTokenEx(&cursor, helpSubject, _countof(helpSubject), true);
            }
        } else if (wcscmp(token, L"-M") == 0 || wcscmp(token, L"--manual") == 0) {
            manual = true;
        } else if (wcscmp(token, L"-n") == 0 || wcscmp(token, L"--netrc") == 0) {
            netrc = true;
        } else if (wcscmp(token, L"-p") == 0 || wcscmp(token, L"--proxytunnel") == 0) {
            proxyTunnel = true;
        } else if (wcscmp(token, L"-Q") == 0 || wcscmp(token, L"--quote") == 0) {
            if (!ReadTokenEx(&cursor, quoteCmd, _countof(quoteCmd), true)) {
                wprintf(L"Error: -Q requires a quote command.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-t") == 0 || wcscmp(token, L"--telnet-option") == 0) {
            if (!ReadTokenEx(&cursor, telnetOpt, _countof(telnetOpt), true)) {
                wprintf(L"Error: -t requires a telnet option.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-Z") == 0 || wcscmp(token, L"--parallel") == 0) {
            parallel = true;
        } else if (wcscmp(token, L"--parallel-max") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --parallel-max requires a number.\n");
                return 1;
            }
            parallelMax = _wtol(token);
        } else if (wcscmp(token, L"--happy-eyeballs-timeout-ms") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --happy-eyeballs-timeout-ms requires a timeout.\n");
                return 1;
            }
            happyEyeballsTimeout = _wtol(token);
            happyEyeballs = true;
        } else if (wcscmp(token, L"--dns-interface") == 0) {
            if (!ReadTokenEx(&cursor, dnsInterface, _countof(dnsInterface), true)) {
                wprintf(L"Error: --dns-interface requires an interface.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--dns-ipv4-addr") == 0) {
            if (!ReadTokenEx(&cursor, dnsIpv4, _countof(dnsIpv4), true)) {
                wprintf(L"Error: --dns-ipv4-addr requires an IPv4 address.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--dns-ipv6-addr") == 0) {
            if (!ReadTokenEx(&cursor, dnsIpv6, _countof(dnsIpv6), true)) {
                wprintf(L"Error: --dns-ipv6-addr requires an IPv6 address.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--dns-servers") == 0) {
            if (!ReadTokenEx(&cursor, dnsServers, _countof(dnsServers), true)) {
                wprintf(L"Error: --dns-servers requires DNS server addresses.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--doh-insecure") == 0) {
            dohInsecure = true;
        } else if (wcscmp(token, L"--doh-url") == 0) {
            if (!ReadTokenEx(&cursor, dohUrl, _countof(dohUrl), true)) {
                wprintf(L"Error: --doh-url requires a DoH URL.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--disallow-username-in-url") == 0) {
            disallowUsernameInUrl = true;
        } else if (wcscmp(token, L"--ftp-skip-pasv-ip") == 0) {
            ftpSkipPasvIp = true;
        } else if (wcscmp(token, L"--ftp-ssl-ccc") == 0) {
            ftpSslCcc = true;
        } else if (wcscmp(token, L"--ftp-ssl-ccc-mode") == 0) {
            if (!ReadTokenEx(&cursor, ftpSslCccMode, _countof(ftpSslCccMode), true)) {
                wprintf(L"Error: --ftp-ssl-ccc-mode requires a mode.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ftp-ssl-control") == 0) {
            ftpSslControl = true;
        } else if (wcscmp(token, L"--ftp-account") == 0) {
            if (!ReadTokenEx(&cursor, ftpAccount, _countof(ftpAccount), true)) {
                wprintf(L"Error: --ftp-account requires an account.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ftp-alternative-to-user") == 0) {
            if (!ReadTokenEx(&cursor, ftpAlternativeToUser, _countof(ftpAlternativeToUser), true)) {
                wprintf(L"Error: --ftp-alternative-to-user requires a command.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ftp-create-dirs") == 0) {
            ftpCreateDirs = true;
        } else if (wcscmp(token, L"--ftp-method") == 0) {
            if (!ReadTokenEx(&cursor, ftpMethod, _countof(ftpMethod), true)) {
                wprintf(L"Error: --ftp-method requires a method.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ftp-pasv") == 0) {
            ftpPasv = true;
        } else if (wcscmp(token, L"-P") == 0 || wcscmp(token, L"--ftp-port") == 0) {
            if (!ReadTokenEx(&cursor, ftpPort, _countof(ftpPort), true)) {
                wprintf(L"Error: -P requires an FTP port address.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ftp-pret") == 0) {
            ftpPret = true;
        } else if (wcscmp(token, L"--engine") == 0) {
            if (!ReadTokenEx(&cursor, engine, _countof(engine), true)) {
                wprintf(L"Error: --engine requires a crypto engine.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--egd-file") == 0) {
            if (!ReadTokenEx(&cursor, egdFile, _countof(egdFile), true)) {
                wprintf(L"Error: --egd-file requires an EGD socket path.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--crlfile") == 0) {
            if (!ReadTokenEx(&cursor, crlFile, _countof(crlFile), true)) {
                wprintf(L"Error: --crlfile requires a CRL file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--crlf") == 0) {
            crlf = true;
        } else if (wcscmp(token, L"-K") == 0 || wcscmp(token, L"--config") == 0) {
            if (!ReadTokenEx(&cursor, configFile, _countof(configFile), true)) {
                wprintf(L"Error: -K requires a config file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--connect-to") == 0) {
            if (!ReadTokenEx(&cursor, connectTo, _countof(connectTo), true)) {
                wprintf(L"Error: --connect-to requires a host mapping.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-C") == 0 || wcscmp(token, L"--continue-at") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: -C requires an offset.\n");
                return 1;
            }
            continueAt = _wtol(token);
        } else if (wcscmp(token, L"--create-file-mode") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --create-file-mode requires a mode.\n");
                return 1;
            }
            createFileModeVal = _wtol(token);
            createFileMode = true;
        } else if (wcscmp(token, L"--data-ascii") == 0) {
            if (!ReadTokenEx(&cursor, dataAscii, _countof(dataAscii), true)) {
                wprintf(L"Error: --data-ascii requires data.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--data-binary") == 0) {
            if (!ReadTokenEx(&cursor, dataBinary, _countof(dataBinary), true)) {
                wprintf(L"Error: --data-binary requires data.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--data-urlencode") == 0) {
            if (!ReadTokenEx(&cursor, dataUrlencode, _countof(dataUrlencode), true)) {
                wprintf(L"Error: --data-urlencode requires data.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--delegation") == 0) {
            if (!ReadTokenEx(&cursor, delegation, _countof(delegation), true)) {
                wprintf(L"Error: --delegation requires a level.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--disable-eprt") == 0) {
            disableEprt = true;
        } else if (wcscmp(token, L"--disable-epsv") == 0) {
            disableEpsv = true;
        } else if (wcscmp(token, L"--etag-compare") == 0) {
            if (!ReadTokenEx(&cursor, etagCompare, _countof(etagCompare), true)) {
                wprintf(L"Error: --etag-compare requires a file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--etag-save") == 0) {
            if (!ReadTokenEx(&cursor, etagSave, _countof(etagSave), true)) {
                wprintf(L"Error: --etag-save requires a file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--expect100-timeout") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --expect100-timeout requires a timeout.\n");
                return 1;
            }
            expect100Timeout = _wtol(token);
        } else if (wcscmp(token, L"--fail-early") == 0) {
            failEarly = true;
        } else if (wcscmp(token, L"--fail-with-body") == 0) {
            failWithBody = true;
        } else if (wcscmp(token, L"--follow") == 0) {
            followSpec = true;
        } else if (wcscmp(token, L"-F") == 0 || wcscmp(token, L"--form") == 0) {
            if (!ReadTokenEx(&cursor, form, _countof(form), true)) {
                wprintf(L"Error: -F requires form data.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--form-escape") == 0) {
            formEscape = true;
        } else if (wcscmp(token, L"--form-string") == 0) {
            if (!ReadTokenEx(&cursor, formString, _countof(formString), true)) {
                wprintf(L"Error: --form-string requires form data.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--haproxy-clientip") == 0) {
            if (!ReadTokenEx(&cursor, haproxyClientip, _countof(haproxyClientip), true)) {
                wprintf(L"Error: --haproxy-clientip requires an IP.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--haproxy-protocol") == 0) {
            haproxyProtocol = true;
        } else if (wcscmp(token, L"--hostpubmd5") == 0) {
            if (!ReadTokenEx(&cursor, hostpubmd5, _countof(hostpubmd5), true)) {
                wprintf(L"Error: --hostpubmd5 requires an MD5 hash.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--interface") == 0) {
            if (!ReadTokenEx(&cursor, interface, _countof(interface), true)) {
                wprintf(L"Error: --interface requires an interface.\n");
                return 1;
            }
        } else if (wcscmp(token, L"-4") == 0 || wcscmp(token, L"--ipv4") == 0) {
            ipv4 = true;
        } else if (wcscmp(token, L"-6") == 0 || wcscmp(token, L"--ipv6") == 0) {
            ipv6 = true;
        } else if (wcscmp(token, L"--keepalive") == 0) {
            keepalive = true;
        } else if (wcscmp(token, L"--keepalive-time") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --keepalive-time requires a time.\n");
                return 1;
            }
            keepaliveTime = _wtol(token);
        } else if (wcscmp(token, L"--key") == 0) {
            if (!ReadTokenEx(&cursor, key, _countof(key), true)) {
                wprintf(L"Error: --key requires a key file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--key-type") == 0) {
            if (!ReadTokenEx(&cursor, keyType, _countof(keyType), true)) {
                wprintf(L"Error: --key-type requires a key type.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--krb4") == 0) {
            if (!ReadTokenEx(&cursor, krb4Level, _countof(krb4Level), true)) {
                wprintf(L"Error: --krb4 requires a level.\n");
                return 1;
            }
            krb4 = true;
        } else if (wcscmp(token, L"--libcurl") == 0) {
            if (!ReadTokenEx(&cursor, libcurlFile, _countof(libcurlFile), true)) {
                wprintf(L"Error: --libcurl requires a file.\n");
                return 1;
            }
            libcurl = true;
        } else if (wcscmp(token, L"--limit-rate") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --limit-rate requires a rate.\n");
                return 1;
            }
            limitRateVal = _wtol(token);
            limitRate = true;
        } else if (wcscmp(token, L"--local-port") == 0) {
            if (!ReadTokenEx(&cursor, localPort, _countof(localPort), true)) {
                wprintf(L"Error: --local-port requires a port.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--location-trusted") == 0) {
            locationTrusted = true;
        } else if (wcscmp(token, L"--max-filesize") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --max-filesize requires a size.\n");
                return 1;
            }
            maxFilesize = _wtol(token);
        } else if (wcscmp(token, L"--max-redirs") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --max-redirs requires a number.\n");
                return 1;
            }
            maxRedirs = _wtol(token);
        } else if (wcscmp(token, L"--metalink") == 0) {
            if (!ReadTokenEx(&cursor, metalink, _countof(metalink), true)) {
                wprintf(L"Error: --metalink requires a file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--negotiate") == 0) {
            negotiate = true;
        } else if (wcscmp(token, L"--netrc-optional") == 0) {
            netrcOptional = true;
        } else if (wcscmp(token, L"--netrc-file") == 0) {
            if (!ReadTokenEx(&cursor, netrcFile, _countof(netrcFile), true)) {
                wprintf(L"Error: --netrc-file requires a file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--next") == 0) {
            next = true;
        } else if (wcscmp(token, L"--no-alpn") == 0) {
            noAlpn = true;
        } else if (wcscmp(token, L"--no-keepalive") == 0) {
            noKeepalive = true;
        } else if (wcscmp(token, L"--no-npn") == 0) {
            noNpn = true;
        } else if (wcscmp(token, L"--no-sessionid") == 0) {
            noSessionid = true;
        } else if (wcscmp(token, L"--noproxy") == 0) {
            if (!ReadTokenEx(&cursor, noproxyList, _countof(noproxyList), true)) {
                wprintf(L"Error: --noproxy requires a no-proxy list.\n");
                return 1;
            }
            noproxy = true;
        } else if (wcscmp(token, L"--aws-sigv4") == 0) {
            if (!ReadTokenEx(&cursor, awsSigv4Spec, _countof(awsSigv4Spec), true)) {
                wprintf(L"Error: --aws-sigv4 requires a provider spec (e.g. aws:amz:us-east-1:s3).\n");
                return 1;
            }
        } else if (wcscmp(token, L"--k8s-incluster") == 0) {
            k8sIncluster = true;
        } else if (wcscmp(token, L"--oauth2-bearer") == 0) {
            if (!ReadTokenEx(&cursor, oauth2Token, _countof(oauth2Token), true)) {
                wprintf(L"Error: --oauth2-bearer requires a token.\n");
                return 1;
            }
            oauth2Bearer = true;
        } else if (wcscmp(token, L"--output-dir") == 0) {
            if (!ReadTokenEx(&cursor, outputDir, _countof(outputDir), true)) {
                wprintf(L"Error: --output-dir requires a directory.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--path-as-is") == 0) {
            pathAsIs = true;
        } else if (wcscmp(token, L"--pinnedpubkey") == 0) {
            if (!ReadTokenEx(&cursor, pinnedpubkeyList, _countof(pinnedpubkeyList), true)) {
                wprintf(L"Error: --pinnedpubkey requires a public key.\n");
                return 1;
            }
            pinnedpubkey = true;
        } else if (wcscmp(token, L"--post301") == 0) {
            post301 = true;
        } else if (wcscmp(token, L"--post302") == 0) {
            post302 = true;
        } else if (wcscmp(token, L"--post303") == 0) {
            post303 = true;
        } else if (wcscmp(token, L"--preproxy") == 0) {
            if (!ReadTokenEx(&cursor, preproxyUrl, _countof(preproxyUrl), true)) {
                wprintf(L"Error: --preproxy requires a proxy URL.\n");
                return 1;
            }
            preproxy = true;
        } else if (wcscmp(token, L"-#") == 0 || wcscmp(token, L"--progress-bar") == 0) {
            progressBar = true;
        } else if (wcscmp(token, L"--proto") == 0) {
            if (!ReadTokenEx(&cursor, protoList, _countof(protoList), true)) {
                wprintf(L"Error: --proto requires a protocol list.\n");
                return 1;
            }
            proto = true;
        } else if (wcscmp(token, L"--proto-default") == 0) {
            if (!ReadTokenEx(&cursor, protoDefaultList, _countof(protoDefaultList), true)) {
                wprintf(L"Error: --proto-default requires a protocol list.\n");
                return 1;
            }
            protoDefault = true;
        } else if (wcscmp(token, L"--proto-redir") == 0) {
            if (!ReadTokenEx(&cursor, protoRedirList, _countof(protoRedirList), true)) {
                wprintf(L"Error: --proto-redir requires a protocol list.\n");
                return 1;
            }
            protoRedir = true;
        } else if (wcscmp(token, L"--proxy-anyauth") == 0) {
            proxyAnyauth = true;
        } else if (wcscmp(token, L"--proxy-basic") == 0) {
            proxyBasic = true;
        } else if (wcscmp(token, L"--proxy-digest") == 0) {
            proxyDigest = true;
        } else if (wcscmp(token, L"--proxy-negotiate") == 0) {
            proxyNegotiate = true;
        } else if (wcscmp(token, L"--proxy-ntlm") == 0) {
            proxyNtlm = true;
        } else if (wcscmp(token, L"--proxy-cacert") == 0) {
            if (!ReadTokenEx(&cursor, proxyCacert, _countof(proxyCacert), true)) {
                wprintf(L"Error: --proxy-cacert requires a CA certificate file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-capath") == 0) {
            if (!ReadTokenEx(&cursor, proxyCapath, _countof(proxyCapath), true)) {
                wprintf(L"Error: --proxy-capath requires a CA directory.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-cert") == 0) {
            if (!ReadTokenEx(&cursor, proxyCert, _countof(proxyCert), true)) {
                wprintf(L"Error: --proxy-cert requires a client certificate file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-cert-type") == 0) {
            if (!ReadTokenEx(&cursor, proxyCertType, _countof(proxyCertType), true)) {
                wprintf(L"Error: --proxy-cert-type requires a certificate type.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-ciphers") == 0) {
            if (!ReadTokenEx(&cursor, proxyCiphers, _countof(proxyCiphers), true)) {
                wprintf(L"Error: --proxy-ciphers requires a cipher list.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-crlfile") == 0) {
            if (!ReadTokenEx(&cursor, proxyCrlfile, _countof(proxyCrlfile), true)) {
                wprintf(L"Error: --proxy-crlfile requires a CRL file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-insecure") == 0) {
            proxyInsecure = true;
        } else if (wcscmp(token, L"--proxy-key") == 0) {
            if (!ReadTokenEx(&cursor, proxyKey, _countof(proxyKey), true)) {
                wprintf(L"Error: --proxy-key requires a key file.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-key-type") == 0) {
            if (!ReadTokenEx(&cursor, proxyKeyType, _countof(proxyKeyType), true)) {
                wprintf(L"Error: --proxy-key-type requires a key type.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-pass") == 0) {
            if (!ReadTokenEx(&cursor, proxyPass, _countof(proxyPass), true)) {
                wprintf(L"Error: --proxy-pass requires a password.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-pinnedpubkey") == 0) {
            if (!ReadTokenEx(&cursor, proxyPinnedpubkey, _countof(proxyPinnedpubkey), true)) {
                wprintf(L"Error: --proxy-pinnedpubkey requires a public key.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-service-name") == 0) {
            if (!ReadTokenEx(&cursor, proxyServiceName, _countof(proxyServiceName), true)) {
                wprintf(L"Error: --proxy-service-name requires a service name.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-ssl-allow-beast") == 0) {
            proxySslAllowBeast = true;
        } else if (wcscmp(token, L"--proxy-ssl-auto-client-cert") == 0) {
            proxySslAutoClientCert = true;
        } else if (wcscmp(token, L"--proxy-tls13-ciphers") == 0) {
            if (!ReadTokenEx(&cursor, proxyTls13Ciphers, _countof(proxyTls13Ciphers), true)) {
                wprintf(L"Error: --proxy-tls13-ciphers requires a cipher list.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-tlsauthtype") == 0) {
            if (!ReadTokenEx(&cursor, proxyTlsauthtype, _countof(proxyTlsauthtype), true)) {
                wprintf(L"Error: --proxy-tlsauthtype requires an auth type.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-tlspassword") == 0) {
            if (!ReadTokenEx(&cursor, proxyTlspassword, _countof(proxyTlspassword), true)) {
                wprintf(L"Error: --proxy-tlspassword requires a password.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-tlsuser") == 0) {
            if (!ReadTokenEx(&cursor, proxyTlsuser, _countof(proxyTlsuser), true)) {
                wprintf(L"Error: --proxy-tlsuser requires a user.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy-tlsv1") == 0) {
            proxyTlsv1 = true;
        } else if (wcscmp(token, L"--proxy-tlsv1.1") == 0) {
            proxyTlsv11 = true;
        } else if (wcscmp(token, L"--proxy-tlsv1.2") == 0) {
            proxyTlsv12 = true;
        } else if (wcscmp(token, L"--proxy-tlsv1.3") == 0) {
            proxyTlsv13 = true;
        } else if (wcscmp(token, L"--proxy-user") == 0) {
            if (!ReadTokenEx(&cursor, proxyUserPwd, _countof(proxyUserPwd), true)) {
                wprintf(L"Error: --proxy-user requires user:password.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--proxy1.0") == 0) {
            if (!ReadTokenEx(&cursor, proxy1Url, _countof(proxy1Url), true)) {
                wprintf(L"Error: --proxy1.0 requires a proxy URL.\n");
                return 1;
            }
            proxy1 = true;
        } else if (wcscmp(token, L"--random-file") == 0) {
            if (!ReadTokenEx(&cursor, randomFilePath, _countof(randomFilePath), true)) {
                wprintf(L"Error: --random-file requires a file.\n");
                return 1;
            }
            randomFile = true;
        } else if (wcscmp(token, L"--raw") == 0) {
            raw = true;
        } else if (wcscmp(token, L"--remote-name-all") == 0) {
            remoteNameAll = true;
        } else if (wcscmp(token, L"--request-target") == 0) {
            if (!ReadTokenEx(&cursor, requestTargetPath, _countof(requestTargetPath), true)) {
                wprintf(L"Error: --request-target requires a path.\n");
                return 1;
            }
            requestTarget = true;
        } else if (wcscmp(token, L"--resolve") == 0) {
            if (!ReadTokenEx(&cursor, resolveList, _countof(resolveList), true)) {
                wprintf(L"Error: --resolve requires a host:port:address list.\n");
                return 1;
            }
            resolve = true;
        } else if (wcscmp(token, L"--retry") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --retry requires a retry count.\n");
                return 1;
            }
            retryCount = _wtol(token);
            retry = true;
        } else if (wcscmp(token, L"--retry-delay") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --retry-delay requires a delay.\n");
                return 1;
            }
            retryDelay = _wtol(token);
        } else if (wcscmp(token, L"--retry-max-time") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --retry-max-time requires a time.\n");
                return 1;
            }
            retryMaxTime = _wtol(token);
        } else if (wcscmp(token, L"--sasl-authzid") == 0) {
            if (!ReadTokenEx(&cursor, saslAuthzidVal, _countof(saslAuthzidVal), true)) {
                wprintf(L"Error: --sasl-authzid requires an authzid.\n");
                return 1;
            }
            saslAuthzid = true;
        } else if (wcscmp(token, L"--sasl-ir") == 0) {
            saslIr = true;
        } else if (wcscmp(token, L"--service-name") == 0) {
            if (!ReadTokenEx(&cursor, serviceNameVal, _countof(serviceNameVal), true)) {
                wprintf(L"Error: --service-name requires a service name.\n");
                return 1;
            }
            serviceName = true;
        } else if (wcscmp(token, L"--socks4") == 0) {
            if (!ReadTokenEx(&cursor, socksProxy, _countof(socksProxy), true)) {
                wprintf(L"Error: --socks4 requires a proxy.\n");
                return 1;
            }
            socks4 = true;
        } else if (wcscmp(token, L"--socks4a") == 0) {
            if (!ReadTokenEx(&cursor, socksProxy, _countof(socksProxy), true)) {
                wprintf(L"Error: --socks4a requires a proxy.\n");
                return 1;
            }
            socks4a = true;
        } else if (wcscmp(token, L"--socks5") == 0) {
            if (!ReadTokenEx(&cursor, socksProxy, _countof(socksProxy), true)) {
                wprintf(L"Error: --socks5 requires a proxy.\n");
                return 1;
            }
            socks5 = true;
        } else if (wcscmp(token, L"--socks5-hostname") == 0) {
            if (!ReadTokenEx(&cursor, socksProxy, _countof(socksProxy), true)) {
                wprintf(L"Error: --socks5-hostname requires a proxy.\n");
                return 1;
            }
            socks5Hostname = true;
        } else if (wcscmp(token, L"--socks5-basic") == 0) {
            socks5Basic = true;
        } else if (wcscmp(token, L"--socks5-gssapi") == 0) {
            socks5Gssapi = true;
        } else if (wcscmp(token, L"--socks5-gssapi-nec") == 0) {
            if (!ReadTokenEx(&cursor, socks5GssapiNec, _countof(socks5GssapiNec), true)) {
                wprintf(L"Error: --socks5-gssapi-nec requires a NEC mode.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--socks5-gssapi-service") == 0) {
            if (!ReadTokenEx(&cursor, socks5GssapiService, _countof(socks5GssapiService), true)) {
                wprintf(L"Error: --socks5-gssapi-service requires a service name.\n");
                return 1;
            }
        } else if (wcscmp(token, L"--ssl") == 0) {
            ssl = true;
        } else if (wcscmp(token, L"--ssl-allow-beast") == 0) {
            sslAllowBeast = true;
        } else if (wcscmp(token, L"--ssl-auto-client-cert") == 0) {
            sslAutoClientCert = true;
        } else if (wcscmp(token, L"--ssl-no-revoke") == 0) {
            sslNoRevoke = true;
        } else if (wcscmp(token, L"--ssl-revoke-best-effort") == 0) {
            sslRevokeBestEffort = true;
        } else if (wcscmp(token, L"--sslv2") == 0) {
            sslv2_ = true;
        } else if (wcscmp(token, L"--sslv3") == 0) {
            sslv3_ = true;
        } else if (wcscmp(token, L"--stderr") == 0) {
            if (!ReadTokenEx(&cursor, stderrFile, _countof(stderrFile), true)) {
                wprintf(L"Error: --stderr requires a file.\n");
                return 1;
            }
            stderrRedirect = true;
        } else if (wcscmp(token, L"--styled-output") == 0) {
            styledOutput = true;
        } else if (wcscmp(token, L"--suppress-connect-headers") == 0) {
            suppressConnectHeaders = true;
        } else if (wcscmp(token, L"--tcp-fastopen") == 0) {
            tcpFastopen = true;
        } else if (wcscmp(token, L"--tcp-nodelay") == 0) {
            tcpNodelay = true;
        } else if (wcscmp(token, L"--telnet") == 0) {
            if (!ReadTokenEx(&cursor, telnetOptions, _countof(telnetOptions), true)) {
                wprintf(L"Error: --telnet requires options.\n");
                return 1;
            }
            telnet = true;
        } else if (wcscmp(token, L"--tftp-blksize") == 0) {
            if (!ReadTokenEx(&cursor, token, _countof(token), true)) {
                wprintf(L"Error: --tftp-blksize requires a block size.\n");
                return 1;
            }
            tftpBlksizeVal = _wtol(token);
            tftpBlksize = true;
        } else if (wcscmp(token, L"--tftp-no-options") == 0) {
            tftpNoOptions = true;
        } else if (wcscmp(token, L"--time-cond") == 0) {
            if (!ReadTokenEx(&cursor, timeCondVal, _countof(timeCondVal), true)) {
                wprintf(L"Error: --time-cond requires a time condition.\n");
                return 1;
            }
            timeCond_ = true;
        } else if (wcscmp(token, L"--tls-max") == 0) {
            if (!ReadTokenEx(&cursor, tlsMaxVersion, _countof(tlsMaxVersion), true)) {
                wprintf(L"Error: --tls-max requires a TLS version.\n");
                return 1;
            }
            tlsMax = true;
        } else if (wcscmp(token, L"--tls13-ciphers") == 0) {
            if (!ReadTokenEx(&cursor, tls13CiphersList, _countof(tls13CiphersList), true)) {
                wprintf(L"Error: --tls13-ciphers requires a cipher list.\n");
                return 1;
            }
            tls13Ciphers = true;
        } else if (wcscmp(token, L"--tlsauthtype") == 0) {
            if (!ReadTokenEx(&cursor, tlsauthtypeVal, _countof(tlsauthtypeVal), true)) {
                wprintf(L"Error: --tlsauthtype requires an auth type.\n");
                return 1;
            }
            tlsauthtype = true;
        } else if (wcscmp(token, L"--tlspassword") == 0) {
            if (!ReadTokenEx(&cursor, tlspasswordVal, _countof(tlspasswordVal), true)) {
                wprintf(L"Error: --tlspassword requires a password.\n");
                return 1;
            }
            tlspassword = true;
        } else if (wcscmp(token, L"--tlsuser") == 0) {
            if (!ReadTokenEx(&cursor, tlsuserVal, _countof(tlsuserVal), true)) {
                wprintf(L"Error: --tlsuser requires a user.\n");
                return 1;
            }
            tlsuser = true;
        } else if (wcscmp(token, L"--tlsv1") == 0) {
            tlsv1_ = true;
        } else if (wcscmp(token, L"--tlsv1.1") == 0) {
            tlsv11_ = true;
        } else if (wcscmp(token, L"--tlsv1.2") == 0) {
            tlsv12_ = true;
        } else if (wcscmp(token, L"--tlsv1.3") == 0) {
            tlsv13_ = true;
        } else if (wcscmp(token, L"--tr-encoding") == 0) {
            trEncoding = true;
        } else if (wcscmp(token, L"--trace") == 0) {
            if (!ReadTokenEx(&cursor, traceFile, _countof(traceFile), true)) {
                wprintf(L"Error: --trace requires a file.\n");
                return 1;
            }
            trace = true;
        } else if (wcscmp(token, L"--trace-ascii") == 0) {
            if (!ReadTokenEx(&cursor, traceAsciiFile, _countof(traceAsciiFile), true)) {
                wprintf(L"Error: --trace-ascii requires a file.\n");
                return 1;
            }
            traceAscii = true;
        } else if (wcscmp(token, L"--trace-time") == 0) {
            traceTime = true;
        } else if (wcscmp(token, L"--unix-socket") == 0) {
            if (!ReadTokenEx(&cursor, unixSocketPath, _countof(unixSocketPath), true)) {
                wprintf(L"Error: --unix-socket requires a socket path.\n");
                return 1;
            }
            unixSocket = true;
        } else if (wcscmp(token, L"--upload") == 0) {
            if (!ReadTokenEx(&cursor, uploadFlags, _countof(uploadFlags), true)) {
                wprintf(L"Error: --upload requires flags.\n");
                return 1;
            }
            upload = true;
        } else if (wcscmp(token, L"--url") == 0) {
            if (!ReadTokenEx(&cursor, urlVal, _countof(urlVal), true)) {
                wprintf(L"Error: --url requires a URL.\n");
                return 1;
            }
            urlFlag = true;
        } else if (wcscmp(token, L"--use-ascii") == 0) {
            useAscii_ = true;
        } else if (wcscmp(token, L"--user") == 0) {
            if (!ReadTokenEx(&cursor, userVal, _countof(userVal), true)) {
                wprintf(L"Error: --user requires user:password.\n");
                return 1;
            }
            userFlag = true;
        } else if (wcscmp(token, L"--user-agent") == 0) {
            if (!ReadTokenEx(&cursor, userAgentVal, _countof(userAgentVal), true)) {
                wprintf(L"Error: --user-agent requires a user agent.\n");
                return 1;
            }
            userAgentFlag = true;
        } else if (wcscmp(token, L"--verbose") == 0) {
            verbose = true;
            verbose_ = true;
        } else if (wcscmp(token, L"--version") == 0) {
            version = true;
        } else if (wcscmp(token, L"--write-out") == 0) {
            if (!ReadTokenEx(&cursor, writeOutVal, _countof(writeOutVal), true)) {
                wprintf(L"Error: --write-out requires a format.\n");
                return 1;
            }
            writeOut_ = true;
        } else if (wcscmp(token, L"--xattr") == 0) {
            xattr = true;
        } else if (wcscmp(token, L"--xml") == 0) {
            xml = true;
        } else if (!url[0]) {
            wcscpy_s(url, _countof(url), token);
        }
    }

    if (versionOnly || version) {
        wprintf(L"CommandCore curl-compatible HTTP client %s\n"
                L"Protocols: http https (WinINet backend)\n", CMDC_VERSION);
        return 0;
    }

    if (helpOnly) {
        if (helpSubject[0] && _wcsicmp(helpSubject, L"all") == 0) {
            wprintf(L"Usage: curl [options...] <url>\n"
                    L"Options:\n"
                    L"  -X, --request <method>   Specify request method to use\n"
                    L"  -d, --data <data>        HTTP POST data\n"
                    L"  -H, --header <header>    Pass custom header(s) to server\n"
                    L"  -I, --head               Show document info only\n"
                    L"  -i, --include            Include protocol response headers in the output\n"
                    L"  -o, --output <file>      Write to file instead of stdout\n"
                    L"  -O, --remote-name        Write output to file named as remote file\n"
                    L"  -s, --silent             Silent mode\n"
                    L"  -v, --verbose            Make the operation more talkative\n"
                    L"  --no-progress            Suppress progress bar\n"
                    L"  -k, --insecure           Allow insecure server connections\n"
                    L"  -A, --user-agent <name>  Send User-Agent <name> to server\n"
                    L"  -f, --fail               Fail fast on HTTP errors\n"
                    L"  -S, --show-error         Show error even in silent mode\n"
                    L"  -L, --location           Follow redirects\n"
                    L"  -R, --remote-time        Set remote file time on local output\n"
                    L"  -J, --remote-header-name Use header-provided filename\n"
                    L"  -m, --max-time <sec>     Maximum transfer time\n"
                    L"  --connect-timeout <sec>  Maximum connection time\n"
                    L"  -c, --cookie-jar <file>  Save cookies to file\n"
                    L"  -b, --cookie <data>      Send cookies from string/file\n"
                    L"  -D, --dump-header <file> Write headers to file\n"
                    L"  -e, --referer <URL>      Set Referer header\n"
                    L"  -r, --range <range>      Retrieve byte range\n"
                    L"  -u, --user <user:pass>   Server authentication\n"
                    L"  -x, --proxy <url>        Use proxy\n"
                    L"  -U, --proxy-user <u:p>   Proxy authentication\n"
                    L"  -G, --get                Put post data in URL and use GET\n"
                    L"  -a, --append             Append to target file when uploading\n"
                    L"  -T, --upload-file <file> Transfer local FILE to destination\n"
                    L"  -#, --progress-bar       Show progress bar\n"
                    L"  -w, --write-out <fmt>    Output format after completion\n"
                    L"  -V, --version            Show version number and quit\n"
                    L"  -h, --help <subject>     Get help for commands\n");
        } else {
            wprintf(L"Usage: curl [options...] <url>\n"
                    L" -d, --data <data>            HTTP POST data\n"
                    L" -f, --fail                   Fail fast with no output on HTTP errors\n"
                    L" -h, --help <subject>         Get help for commands\n"
                    L" -H, --header <header/@file>  Pass custom header(s) to server\n"
                    L" -I, --head                   Show document info only\n"
                    L" -i, --include                Include protocol response headers in the output\n"
                    L" -k, --insecure               Allow insecure server connections\n"
                    L" -L, --location               Follow redirects\n"
                    L" -o, --output <file>          Write to file instead of stdout\n"
                    L" -O, --remote-name            Write output to file named as remote file\n"
                    L" -s, --silent                 Silent mode\n"
                    L" -u, --user <user:password>   Server user and password\n"
                    L" -A, --user-agent <name>      Send User-Agent <name> to server\n"
                    L" -v, --verbose                Make the operation more talkative\n"
                    L" -V, --version                Show version number and quit\n\n"
                    L"This is not the full help; this menu shows common options.\n"
                    L"Use 'curl --help all' to list all supported options.\n");
        }
        return 0;
    }

    if (manual) {
        wprintf(L"Manual not available in this build. Use --help for option list.\n");
        return 0;
    }

    if (upload || parallel || retry || parallelMax != 0 || tlsv1 || tlsv11 || tlsv12 || tlsv13 ||
        sslv2 || sslv3 || tlsauthtype || tlsMax || anyAuth || digestAuth || ntlmAuth ||
        negotiateAuth || basicAuth) {
        fwprintf(stderr, L"curl: one or more requested options are not supported by the CommandCore HTTP backend\n");
        return 2;
    }

    if (!url[0] && urlFlag && urlVal[0]) {
        wcscpy_s(url, _countof(url), urlVal);
    }
    if (!userPass[0] && userFlag && userVal[0]) {
        wcscpy_s(userPass, _countof(userPass), userVal);
    }
    if (k8sIncluster) {
        wchar_t saTokenPath[MAX_PATH_LEN] = L"\\var\\run\\secrets\\kubernetes.io\\serviceaccount\\token";
        const wchar_t *sysDrive = _wgetenv(L"SystemDrive");
        wchar_t altSaPath[MAX_PATH_LEN] = {0};
        if (sysDrive && *sysDrive) {
            swprintf_s(altSaPath, _countof(altSaPath), L"%s\\var\\run\\secrets\\kubernetes.io\\serviceaccount\\token", sysDrive);
        }
        FILE *tf = NULL;
        if (_wfopen_s(&tf, saTokenPath, L"rt") != 0 || !tf) {
            if (altSaPath[0]) _wfopen_s(&tf, altSaPath, L"rt");
        }
        if (tf) {
            char tokA[2048] = {0};
            size_t tn = fread(tokA, 1, sizeof(tokA) - 1, tf);
            fclose(tf);
            while (tn > 0 && (tokA[tn - 1] == '\r' || tokA[tn - 1] == '\n' || tokA[tn - 1] == ' ')) {
                tokA[--tn] = '\0';
            }
            if (tn > 0) {
                MultiByteToWideChar(CP_UTF8, 0, tokA, -1, oauth2Token, (int)_countof(oauth2Token));
                oauth2Bearer = true;
            }
        }
        if (url[0] == L'/') {
            const wchar_t *kHost = _wgetenv(L"KUBERNETES_SERVICE_HOST");
            const wchar_t *kPort = _wgetenv(L"KUBERNETES_SERVICE_PORT");
            if (kHost && *kHost) {
                wchar_t fullK8s[2048];
                swprintf_s(fullK8s, _countof(fullK8s), L"https://%s:%s%s",
                           kHost, (kPort && *kPort) ? kPort : L"443", url);
                wcscpy_s(url, _countof(url), fullK8s);
            }
        }
    }
    if (!url[0]) {
        fwprintf(stderr, L"curl: try 'curl --help' for more information\n");
        return 2;
    }
    if (useGet && hasPostData) {
        size_t urlLen = wcslen(url);
        size_t dataLen = wcslen(postDataW);
        if (urlLen + dataLen + 2 >= _countof(url)) {
            fwprintf(stderr, L"curl: URL is too long after applying -G\n");
            return 3;
        }
        wcscat_s(url, _countof(url), wcschr(url, L'?') ? L"&" : L"?");
        wcscat_s(url, _countof(url), postDataW);
        wcscpy_s(method, _countof(method), L"GET");
        hasPostData = false;
    }

    bool isHttps = false;
    const wchar_t *p = url;
    if (_wcsnicmp(p, L"https://", 8) == 0) {
        isHttps = true;
        p += 8;
    } else if (_wcsnicmp(p, L"http://", 7) == 0) {
        isHttps = false;
        p += 7;
    }

    wchar_t host[512] = {0};
    WORD port = isHttps ? 443 : 80;
    wchar_t urlPath[2048] = L"/";

    const wchar_t *slash = wcschr(p, L'/');
    size_t hostPortLen = slash ? (size_t)(slash - p) : wcslen(p);
    if (slash) {
        wcscpy_s(urlPath, _countof(urlPath), slash);
    }

    wchar_t hostPort[512] = {0};
    wcsncpy_s(hostPort, _countof(hostPort), p, hostPortLen < _countof(hostPort) ? hostPortLen : _countof(hostPort) - 1);
    wchar_t *atSign = wcschr(hostPort, L'@');
    wchar_t *hostStart = atSign ? (atSign + 1) : hostPort;
    wchar_t *colon = wcschr(hostStart, L':');
    if (colon) {
        *colon = L'\0';
        port = (WORD)_wtoi(colon + 1);
    }
    wcscpy_s(host, _countof(host), hostStart);

    if (autoOutName && !outPath[0]) {
        const wchar_t *lastSlash = wcsrchr(urlPath, L'/');
        if (lastSlash && *(lastSlash + 1)) {
            wcscpy_s(outPath, _countof(outPath), lastSlash + 1);
            wchar_t *q = wcschr(outPath, L'?');
            if (q) *q = L'\0';
            wchar_t *h = wcschr(outPath, L'#');
            if (h) *h = L'\0';
        }
        if (!IsSafeRemoteFileName(outPath)) wcscpy_s(outPath, _countof(outPath), L"index.html");
    }

    HMODULE hInet = LoadLibraryW(L"wininet.dll");
    if (!hInet) {
        wprintf(L"Could not load wininet.dll.\n");
        return 1;
    }
    PFN_InternetOpenW pOpen = (PFN_InternetOpenW)(void *)GetProcAddress(hInet, "InternetOpenW");
    PFN_InternetConnectW pConnect = (PFN_InternetConnectW)(void *)GetProcAddress(hInet, "InternetConnectW");
    PFN_HttpOpenRequestW pOpenReq = (PFN_HttpOpenRequestW)(void *)GetProcAddress(hInet, "HttpOpenRequestW");
    PFN_HttpSendRequestW pSendReq = (PFN_HttpSendRequestW)(void *)GetProcAddress(hInet, "HttpSendRequestW");
    PFN_HttpQueryInfoW pQueryInfo = (PFN_HttpQueryInfoW)(void *)GetProcAddress(hInet, "HttpQueryInfoW");
    PFN_InternetSetOptionW pSetOpt = (PFN_InternetSetOptionW)(void *)GetProcAddress(hInet, "InternetSetOptionW");
    PFN_InternetReadFile pRead = (PFN_InternetReadFile)(void *)GetProcAddress(hInet, "InternetReadFile");
    PFN_InternetCloseHandle pClose = (PFN_InternetCloseHandle)(void *)GetProcAddress(hInet, "InternetCloseHandle");

    if (!pOpen || !pConnect || !pOpenReq || !pSendReq || !pRead || !pClose) {
        FreeLibrary(hInet);
        return 1;
    }

    if (!proxy[0]) {
        if (proxy1Url[0]) {
            wcscpy_s(proxy, _countof(proxy), proxy1Url);
        } else {
            const wchar_t *envProxy = _wgetenv(isHttps ? L"https_proxy" : L"http_proxy");
            if (!envProxy) envProxy = _wgetenv(isHttps ? L"HTTPS_PROXY" : L"HTTP_PROXY");
            if (!envProxy) envProxy = _wgetenv(L"ALL_PROXY");
            if (!envProxy) envProxy = _wgetenv(L"all_proxy");
            if (envProxy) {
                wcscpy_s(proxy, _countof(proxy), envProxy);
            }
        }
    }

    if (socksProxy[0]) {
        const wchar_t *sp = socksProxy;
        if (_wcsnicmp(sp, L"socks5://", 9) == 0) sp += 9;
        else if (_wcsnicmp(sp, L"socks4://", 9) == 0) sp += 9;
        else if (_wcsnicmp(sp, L"socks://", 8) == 0) sp += 8;
        swprintf_s(proxy, _countof(proxy), L"socks=%s", sp);
    } else if (_wcsnicmp(proxy, L"socks5://", 9) == 0) {
        wchar_t tmp[2048];
        wcscpy_s(tmp, _countof(tmp), proxy + 9);
        swprintf_s(proxy, _countof(proxy), L"socks=%s", tmp);
    } else if (_wcsnicmp(proxy, L"socks://", 8) == 0) {
        wchar_t tmp[2048];
        wcscpy_s(tmp, _countof(tmp), proxy + 8);
        swprintf_s(proxy, _countof(proxy), L"socks=%s", tmp);
    }

    if (userAgentFlag && userAgentVal[0]) {
        wcscpy_s(userAgent, _countof(userAgent), userAgentVal);
    }
    wchar_t credentialHost[512] = {0};
    wcscpy_s(credentialHost, _countof(credentialHost), host);
    WORD credentialPort = port;
    bool credentialHttps = isHttps;

    DWORD accessType = proxy[0] ? 3 /* INTERNET_OPEN_TYPE_PROXY */ : 0 /* INTERNET_OPEN_TYPE_PRECONFIG */;
    LPVOID hSession = pOpen(userAgent, accessType, proxy[0] ? proxy : NULL, NULL, 0);
    if (!hSession) {
        FreeLibrary(hInet);
        if (!silent) wprintf(L"Failed to initialize HTTP session.\n");
        return 1;
    }

    if (verbose) {
        wprintf(L"* Host %s:%u was resolved.\n", host, port);
        wprintf(L"*   Trying %s:%u...\n", host, port);
    }

    LPVOID hConnect = pConnect(hSession, host, port, NULL, NULL, 3, 0, 0);
    if (!hConnect) {
        DWORD err = GetLastError();
        pClose(hSession);
        FreeLibrary(hInet);
        if (!silent || showError) {
            if (err == 12007) {
                fwprintf(stderr, L"curl: (6) Could not resolve host: %s\n", host);
            } else if (err == 12029) {
                fwprintf(stderr, L"curl: (7) Failed to connect to %s port %u: Connection refused\n", host, port);
            } else {
                fwprintf(stderr, L"curl: (7) Failed to connect to host: %s (Error %lu)\n", host, err);
            }
        }
        return (err == 12007) ? 6 : 7;
    }

    if (verbose) {
        wprintf(L"* Established connection to %s port %u\n", host, port);
    }

    DWORD reqFlags = 0x80000000u | 0x04000000u;
    if (isHttps) {
        reqFlags |= 0x00800000u;
        if (insecure) {
            reqFlags |= 0x00001000u | 0x00002000u;
        }
    }

    LPVOID hReq = pOpenReq(hConnect, method, urlPath, NULL, NULL, NULL, reqFlags, 0);
    if (!hReq) {
        pClose(hConnect);
        pClose(hSession);
        FreeLibrary(hInet);
        if (!silent || showError) fwprintf(stderr, L"curl: (2) Failed to create HTTP request.\n");
        return 2;
    }

    if (verbose) {
        wprintf(L"> %s %s HTTP/1.1\n", method, urlPath);
        wprintf(L"> Host: %s\n", host);
        wprintf(L"> User-Agent: %s\n", userAgent);
        wprintf(L"> Accept: */*\n");
        if (customHeaders[0]) {
            wprintf(L"> %s", customHeaders);
        }
        wprintf(L"> \n");
    }

    if (isHttps && insecure && pSetOpt) {
        DWORD secFlags = 0x00000100u | 0x00001000u | 0x00002000u | 0x00000080u;
        pSetOpt(hReq, 31, &secFlags, sizeof(secFlags));
    }

    if (pSetOpt) {
        /* WinINet sends "Accept-Encoding: gzip, deflate" by default but only
           decodes the response when INTERNET_OPTION_HTTP_DECODING (65) is set. */
        BOOL httpDecoding = TRUE;
        pSetOpt(hReq, 65, &httpDecoding, sizeof(httpDecoding));

        /* Disable automatic redirects so we can handle cross-protocol redirects manually */
        if (followRedirects) {
            DWORD redirectPolicy = 1; /* INTERNET_OPTION_REDIRECT_POLICY_NEVER */
            pSetOpt(hReq, 88, &redirectPolicy, sizeof(redirectPolicy));
        }

        /* Set timeouts if specified */
        if (connectTimeout > 0) {
            DWORD timeoutMs = (DWORD)(connectTimeout * 1000);
            pSetOpt(hSession, 2, &timeoutMs, sizeof(timeoutMs)); /* INTERNET_OPTION_CONNECT_TIMEOUT */
        }
        if (maxTime > 0) {
            DWORD timeoutMs = (DWORD)(maxTime * 1000);
            pSetOpt(hSession, 3, &timeoutMs, sizeof(timeoutMs)); /* INTERNET_OPTION_SEND_TIMEOUT */
            pSetOpt(hSession, 4, &timeoutMs, sizeof(timeoutMs)); /* INTERNET_OPTION_RECEIVE_TIMEOUT */
        }

        /* Set proxy auth if specified */
        if (proxyUser[0]) {
            pSetOpt(hSession, 43, proxyUser, (DWORD)(wcslen(proxyUser) + 1) * sizeof(wchar_t)); /* INTERNET_OPTION_PROXY_USERNAME */
        }

        /* Set authentication if specified */
        ApplyRequestCredentials(pSetOpt, hReq, userPass);
    }

    /* Build request headers */
    if (referer[0] && wcslen(customHeaders) + wcslen(referer) + 12 < _countof(customHeaders)) {
        wcscat_s(customHeaders, _countof(customHeaders), L"Referer: ");
        wcscat_s(customHeaders, _countof(customHeaders), referer);
        wcscat_s(customHeaders, _countof(customHeaders), L"\r\n");
    }

    if (continueAt == -1 && outPath[0]) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(outPath, GetFileExInfoStandard, &fad)) {
            LARGE_INTEGER sz;
            sz.HighPart = (LONG)fad.nFileSizeHigh;
            sz.LowPart = fad.nFileSizeLow;
            continueAt = sz.QuadPart;
        } else {
            continueAt = 0;
        }
    }
    if (continueAt > 0 && !range[0]) {
        wchar_t rangeHdr[128];
        swprintf_s(rangeHdr, _countof(rangeHdr), L"Range: bytes=%lld-\r\n", continueAt);
        if (wcslen(customHeaders) + wcslen(rangeHdr) + 1 < _countof(customHeaders)) {
            wcscat_s(customHeaders, _countof(customHeaders), rangeHdr);
            appendMode = true;
        }
    }

    if (range[0] && wcslen(customHeaders) + wcslen(range) + 17 < _countof(customHeaders)) {
        wcscat_s(customHeaders, _countof(customHeaders), L"Range: bytes=");
        wcscat_s(customHeaders, _countof(customHeaders), range);
        wcscat_s(customHeaders, _countof(customHeaders), L"\r\n");
    }
    if (cookieData[0] && wcslen(customHeaders) + wcslen(cookieData) + 12 < _countof(customHeaders)) {
        wcscat_s(customHeaders, _countof(customHeaders), L"Cookie: ");
        wcscat_s(customHeaders, _countof(customHeaders), cookieData);
        wcscat_s(customHeaders, _countof(customHeaders), L"\r\n");
    }
    if (oauth2Bearer && oauth2Token[0] &&
        wcslen(customHeaders) + wcslen(oauth2Token) + 25 < _countof(customHeaders)) {
        wcscat_s(customHeaders, _countof(customHeaders), L"Authorization: Bearer ");
        wcscat_s(customHeaders, _countof(customHeaders), oauth2Token);
        wcscat_s(customHeaders, _countof(customHeaders), L"\r\n");
    }
    if (compressed && wcslen(customHeaders) + 36 < _countof(customHeaders)) {
        wcscat_s(customHeaders, _countof(customHeaders), L"Accept-Encoding: gzip, deflate, br\r\n");
    }

    char *utf8Body = NULL;
    DWORD bodyLen = 0;
    if (hasPostData) {
        int needed = WideCharToMultiByte(CP_UTF8, 0, postDataW, -1, NULL, 0, NULL, NULL);
        if (needed > 1) {
            utf8Body = (char *)malloc((size_t)needed);
            if (utf8Body) {
                WideCharToMultiByte(CP_UTF8, 0, postDataW, -1, utf8Body, needed, NULL, NULL);
                bodyLen = (DWORD)(needed - 1);
            }
        }
        if (wcsstr(customHeaders, L"Content-Type:") == NULL && wcsstr(customHeaders, L"content-type:") == NULL) {
            if (postDataW[0] == L'{' || postDataW[0] == L'[') {
                if (wcslen(customHeaders) + 33 < _countof(customHeaders)) {
                    wcscat_s(customHeaders, _countof(customHeaders), L"Content-Type: application/json\r\n");
                }
            } else {
                if (wcslen(customHeaders) + 49 < _countof(customHeaders)) {
                    wcscat_s(customHeaders, _countof(customHeaders), L"Content-Type: application/x-www-form-urlencoded\r\n");
                }
            }
        }
    }
    if (uploadFile[0]) {
        if (hasPostData) {
            free(utf8Body);
            pClose(hReq);
            pClose(hConnect);
            pClose(hSession);
            FreeLibrary(hInet);
            fwprintf(stderr,
                     L"curl: cannot combine --upload-file with request data\n");
            return 2;
        }
        FILE *upload = NULL;
        if (_wfopen_s(&upload, uploadFile, L"rb") != 0 || !upload) {
            pClose(hReq);
            pClose(hConnect);
            pClose(hSession);
            FreeLibrary(hInet);
            fwprintf(stderr, L"curl: cannot open upload file: %s\n", uploadFile);
            return 26;
        }
        if (_fseeki64(upload, 0, SEEK_END) != 0) {
            fclose(upload);
            pClose(hReq);
            pClose(hConnect);
            pClose(hSession);
            FreeLibrary(hInet);
            return 26;
        }
        long long uploadSize = _ftelli64(upload);
        if (uploadSize < 0 || (unsigned long long)uploadSize > MAXDWORD ||
            _fseeki64(upload, 0, SEEK_SET) != 0) {
            fclose(upload);
            pClose(hReq);
            pClose(hConnect);
            pClose(hSession);
            FreeLibrary(hInet);
            fwprintf(stderr, L"curl: upload file is too large\n");
            return 63;
        }
        utf8Body = (char *)malloc(uploadSize ? (size_t)uploadSize : 1);
        if (!utf8Body ||
            fread(utf8Body, 1, (size_t)uploadSize, upload) !=
                (size_t)uploadSize) {
            free(utf8Body);
            fclose(upload);
            pClose(hReq);
            pClose(hConnect);
            pClose(hSession);
            FreeLibrary(hInet);
            fwprintf(stderr, L"curl: failed to read upload file\n");
            return 26;
        }
        fclose(upload);
        bodyLen = (DWORD)uploadSize;
        hasPostData = true;
    }

    if (awsSigv4Spec[0]) {
        if (!ApplyAwsSigV4Headers(awsSigv4Spec, method, host, port, urlPath,
                                  utf8Body, bodyLen, userPass,
                                  customHeaders, _countof(customHeaders))) {
            free(utf8Body);
            if (hReq) pClose(hReq);
            if (hConnect) pClose(hConnect);
            pClose(hSession);
            FreeLibrary(hInet);
            return 1;
        }
    }

    if (unixSocket && unixSocketPath[0]) {
        int pipeRc = ExecuteNamedPipeHttpRequest(unixSocketPath, method, host, urlPath,
                                                 customHeaders, utf8Body, bodyLen,
                                                 outPath, includeHeaders, headOnly,
                                                 failOnError, silent);
        free(utf8Body);
        if (hReq) pClose(hReq);
        if (hConnect) pClose(hConnect);
        pClose(hSession);
        FreeLibrary(hInet);
        return pipeRc;
    }

    wchar_t requestHeaders[4096] = {0};
    wcscpy_s(requestHeaders, _countof(requestHeaders), customHeaders);
    LPCWSTR hdrPtr = requestHeaders[0] ? requestHeaders : NULL;
    DWORD hdrLen = requestHeaders[0] ? (DWORD)wcslen(requestHeaders) : 0;

    /* Handle redirects manually for cross-protocol support */
    int redirectCount = 0;
    const int maxRedirects = 50;
    wchar_t currentUrl[2048];
    wcscpy_s(currentUrl, _countof(currentUrl), url);

redirect_loop:
    if (redirectCount > 0) {
        /* Parse the new URL */
        p = currentUrl;
        if (_wcsnicmp(p, L"https://", 8) == 0) {
            isHttps = true;
            p += 8;
        } else if (_wcsnicmp(p, L"http://", 7) == 0) {
            isHttps = false;
            p += 7;
        }

        slash = wcschr(p, L'/');
        hostPortLen = slash ? (size_t)(slash - p) : wcslen(p);
        if (slash) {
            wcscpy_s(urlPath, _countof(urlPath), slash);
        } else {
            wcscpy_s(urlPath, _countof(urlPath), L"/");
        }

        wcsncpy_s(hostPort, _countof(hostPort), p, hostPortLen < _countof(hostPort) ? hostPortLen : _countof(hostPort) - 1);
        wchar_t *atSignR = wcschr(hostPort, L'@');
        wchar_t *hostStartR = atSignR ? (atSignR + 1) : hostPort;
        colon = wcschr(hostStartR, L':');
        if (colon) {
            *colon = L'\0';
            port = (WORD)_wtoi(colon + 1);
        } else {
            port = isHttps ? 443 : 80;
        }
        wcscpy_s(host, _countof(host), hostStartR);

        /* Close old connection and create new one */
        if (hReq) { pClose(hReq); hReq = NULL; }
        if (hConnect) { pClose(hConnect); hConnect = NULL; }

        hConnect = pConnect(hSession, host, port, NULL, NULL, 3, 0, 0);
        if (!hConnect) {
            DWORD err = GetLastError();
            free(utf8Body);
            utf8Body = NULL;
            pClose(hSession);
            FreeLibrary(hInet);
            if (!silent || showError) {
                if (err == 12007) {
                    fwprintf(stderr, L"curl: (6) Could not resolve host: %s\n", host);
                } else if (err == 12029) {
                    fwprintf(stderr, L"curl: (7) Failed to connect to %s port %u: Connection refused\n", host, port);
                } else {
                    fwprintf(stderr, L"curl: (7) Failed to connect to host: %s (Error %lu)\n", host, err);
                }
            }
            return (err == 12007) ? 6 : 7;
        }

        reqFlags = 0x80000000u | 0x04000000u;
        if (isHttps) {
            reqFlags |= 0x00800000u;
            if (insecure) {
                reqFlags |= 0x00001000u | 0x00002000u;
            }
        }

        hReq = pOpenReq(hConnect, method, urlPath, NULL, NULL, NULL, reqFlags, 0);
        if (!hReq) {
            free(utf8Body);
            utf8Body = NULL;
            pClose(hConnect);
            pClose(hSession);
            FreeLibrary(hInet);
            if (!silent || showError) fwprintf(stderr, L"curl: (2) Failed to create HTTP request.\n");
            return 2;
        }

        if (isHttps && insecure && pSetOpt) {
            DWORD secFlags = 0x00000100u | 0x00001000u | 0x00002000u | 0x00000080u;
            pSetOpt(hReq, 31, &secFlags, sizeof(secFlags));
        }

        if (pSetOpt) {
            BOOL httpDecoding = TRUE;
            pSetOpt(hReq, 65, &httpDecoding, sizeof(httpDecoding));
            DWORD redirectPolicy = 1; /* INTERNET_OPTION_REDIRECT_POLICY_NEVER */
            pSetOpt(hReq, 88, &redirectPolicy, sizeof(redirectPolicy));
            if (credentialHttps == isHttps && credentialPort == port &&
                _wcsicmp(credentialHost, host) == 0) {
                ApplyRequestCredentials(pSetOpt, hReq, userPass);
            }
        }
    }

    if (!pSendReq(hReq, hdrPtr, hdrLen, utf8Body, bodyLen)) {
        DWORD err = GetLastError();
        free(utf8Body);
        utf8Body = NULL;
        pClose(hReq);
        pClose(hConnect);
        pClose(hSession);
        FreeLibrary(hInet);
        if (!silent || showError) {
            if (err == 12007) {
                fwprintf(stderr, L"curl: (6) Could not resolve host: %s\n", host);
            } else if (err == 12029) {
                fwprintf(stderr, L"curl: (7) Failed to connect to %s port %u: Connection refused\n", host, port);
            } else {
                fwprintf(stderr, L"curl: (35) Failed to send request to %s (Error %lu)\n", currentUrl, err);
            }
        }
        return (err == 12007) ? 6 : (err == 12029 ? 7 : 35);
    }
    /* Check for redirect */
    if (followRedirects && pQueryInfo) {
        wchar_t statusBuf[64] = {0};
        DWORD statusLen = sizeof(statusBuf);
        if (pQueryInfo(hReq, 19, statusBuf, &statusLen, NULL)) { /* HTTP_QUERY_STATUS_CODE */
            int statusCode = _wtoi(statusBuf);
            if (statusCode == 301 || statusCode == 302 || statusCode == 303 || statusCode == 307 || statusCode == 308) {
                wchar_t location[2048] = {0};
                DWORD locLen = sizeof(location);
                if (pQueryInfo(hReq, 33, location, &locLen, NULL)) { /* HTTP_QUERY_LOCATION */
                    if (redirectCount >= maxRedirects) {
                        pClose(hReq);
                        pClose(hConnect);
                        pClose(hSession);
                        free(utf8Body);
                        FreeLibrary(hInet);
                        if (!silent) wprintf(L"curl: Too many redirects (%d)\n", maxRedirects);
                        return 47; /* curl's too many redirects exit code */
                    }
                    bool oldHttps = isHttps;
                    wchar_t oldHost[512];
                    WORD oldPort = port;
                    wcscpy_s(oldHost, _countof(oldHost), host);
                    bool isAbsoluteRedirect =
                        _wcsnicmp(location, L"http://", 7) == 0 ||
                        _wcsnicmp(location, L"https://", 8) == 0;
                    bool newHttps = _wcsnicmp(location, L"https://", 8) == 0;
                    if (oldHttps && isAbsoluteRedirect && !newHttps) {
                        pClose(hReq);
                        pClose(hConnect);
                        pClose(hSession);
                        free(utf8Body);
                        FreeLibrary(hInet);
                        if (!silent || showError) {
                            fwprintf(stderr, L"curl: (47) Refusing HTTPS-to-HTTP redirect\n");
                        }
                        return 47;
                    }

                    redirectCount++;
                    if (location[0] == L'/') {
                        swprintf_s(currentUrl, _countof(currentUrl), L"%s://%s:%u%s",
                                   isHttps ? L"https" : L"http", host, (unsigned int)port, location);
                    } else if (_wcsnicmp(location, L"http://", 7) == 0 || _wcsnicmp(location, L"https://", 8) == 0) {
                        wcscpy_s(currentUrl, _countof(currentUrl), location);
                    } else {
                        free(utf8Body);
                        utf8Body = NULL;
                        pClose(hReq);
                        pClose(hConnect);
                        pClose(hSession);
                        FreeLibrary(hInet);
                        if (!silent || showError) fwprintf(stderr, L"curl: (1) Unsupported redirect protocol: %s\n", location);
                        return 1;
                    }
                    const wchar_t *originP = currentUrl;
                    if (_wcsnicmp(originP, L"https://", 8) == 0) originP += 8;
                    else if (_wcsnicmp(originP, L"http://", 7) == 0) originP += 7;
                    const wchar_t *originSlash = wcschr(originP, L'/');
                    size_t originHostLen = originSlash ? (size_t)(originSlash - originP) : wcslen(originP);
                    wchar_t originHostPort[512] = {0};
                    wcsncpy_s(originHostPort, _countof(originHostPort), originP,
                              originHostLen < _countof(originHostPort) ? originHostLen : _countof(originHostPort) - 1);
                    wchar_t *originAt = wcschr(originHostPort, L'@');
                    wchar_t *originHost = originAt ? originAt + 1 : originHostPort;
                    wchar_t *originColon = wcschr(originHost, L':');
                    WORD newPort = newHttps || (!isAbsoluteRedirect && oldHttps) ? 443 : 80;
                    if (originColon) {
                        *originColon = L'\0';
                        newPort = (WORD)_wtoi(originColon + 1);
                    }
                    bool originChanged = oldHttps != (newHttps || (!isAbsoluteRedirect && oldHttps)) ||
                                         _wcsicmp(oldHost, originHost) != 0 || oldPort != newPort;
                    if (originChanged) {
                        FilterRedirectHeaders(customHeaders, requestHeaders, _countof(requestHeaders));
                        hdrPtr = requestHeaders[0] ? requestHeaders : NULL;
                        hdrLen = requestHeaders[0] ? (DWORD)wcslen(requestHeaders) : 0;
                    }
                    if (!methodExplicit &&
                        (statusCode == 303 ||
                         ((statusCode == 301 || statusCode == 302) && _wcsicmp(method, L"POST") == 0))) {
                        wcscpy_s(method, _countof(method), L"GET");
                        bodyLen = 0;
                    }
                    if (verbose) {
                        wprintf(L"* Redirecting to %s\n", currentUrl);
                    }
                    goto redirect_loop;
                }
            }
        }
    }

    if (includeHeaders && pQueryInfo) {
        wchar_t rawHdrs[8192] = {0};
        DWORD rawLen = sizeof(rawHdrs);
        if (pQueryInfo(hReq, 22, rawHdrs, &rawLen, NULL)) {
            wprintf(L"%s", rawHdrs);
        }
    }

    if (verbose && pQueryInfo) {
        wchar_t statusBuf[256] = {0};
        DWORD statusLen = sizeof(statusBuf);
        if (pQueryInfo(hReq, 19, statusBuf, &statusLen, NULL)) { /* HTTP_QUERY_STATUS_TEXT */
            wprintf(L"< HTTP/1.1 %s\n", statusBuf);
        }
        wchar_t rawHdrs[8192] = {0};
        DWORD rawLen = sizeof(rawHdrs);
        if (pQueryInfo(hReq, 22, rawHdrs, &rawLen, NULL)) {
            /* Print each header line with < prefix */
            wchar_t *line = rawHdrs;
            while (*line) {
                wchar_t *eol = wcschr(line, L'\n');
                if (eol) *eol = L'\0';
                if (wcslen(line) > 0) wprintf(L"< %s\n", line);
                if (!eol) break;
                line = eol + 1;
            }
        }
        wprintf(L"< \n");
    }

    if (headOnly) {
        pClose(hReq);
        pClose(hConnect);
        pClose(hSession);
        free(utf8Body);
        FreeLibrary(hInet);
        return 0;
    }

    /* Check HTTP status code for -f (fail fast) */
    if (failOnError && pQueryInfo) {
        wchar_t statusBuf[64] = {0};
        DWORD statusLen = sizeof(statusBuf);
        if (pQueryInfo(hReq, 19, statusBuf, &statusLen, NULL)) { /* HTTP_QUERY_STATUS_CODE */
            int statusCode = _wtoi(statusBuf);
            if (statusCode >= 400) {
                pClose(hReq);
                pClose(hConnect);
                pClose(hSession);
                free(utf8Body);
                FreeLibrary(hInet);
                if (!silent || showError) {
                    fwprintf(stderr, L"curl: (22) The requested URL returned error: %d\n", statusCode);
                }
                return 22; /* curl's HTTP error exit code */
            }
        }
    }

    /* Dump headers to file if -D specified */
    if (dumpHeader[0] && pQueryInfo) {
        FILE *hdrFile = NULL;
        if (_wfopen_s(&hdrFile, dumpHeader, L"wt, ccs=UTF-8") == 0 && hdrFile) {
            wchar_t rawHdrs[8192] = {0};
            DWORD rawLen = sizeof(rawHdrs);
            if (pQueryInfo(hReq, 22, rawHdrs, &rawLen, NULL)) {
                fputws(rawHdrs, hdrFile);
            }
            fclose(hdrFile);
        }
    }

    /* Get content length for progress calculation */
    size_t contentLength = 0;
    if (pQueryInfo) {
        wchar_t clBuf[64] = {0};
        DWORD clLen = sizeof(clBuf);
        if (pQueryInfo(hReq, 5, clBuf, &clLen, NULL)) { /* HTTP_QUERY_CONTENT_LENGTH */
            contentLength = (size_t)_wtoi64(clBuf);
        }
    }

    /* Get remote filename from Content-Disposition if -J specified */
    if (remoteHeaderName && !outPath[0] && pQueryInfo) {
        wchar_t cdBuf[1024] = {0};
        DWORD cdLen = sizeof(cdBuf);
        if (pQueryInfo(hReq, 0x20000000, cdBuf, &cdLen, NULL)) { /* HTTP_QUERY_CONTENT_DISPOSITION */
            wchar_t *fn = wcsstr(cdBuf, L"filename=");
            if (fn) {
                fn += 9;
                if (*fn == L'\"') fn++;
                wchar_t *end = wcschr(fn, L'\"');
                if (!end) end = fn + wcslen(fn);
                size_t fnLen = (size_t)(end - fn);
                if (fnLen > 0 && fnLen < _countof(outPath)) {
                    wcsncpy_s(outPath, _countof(outPath), fn, fnLen);
                    if (!IsSafeRemoteFileName(outPath)) wcscpy_s(outPath, _countof(outPath), L"index.html");
                }
            }
        }
    }

    FILE *outFile = NULL;
    if (outPath[0]) {
        /* Create directories if --create-dirs specified */
        if (createDirs) {
            EnsureParentDirectories(outPath);
        }
        if (_wfopen_s(&outFile, outPath, appendMode ? L"ab" : L"wb") != 0 || !outFile) {
            pClose(hReq);
            pClose(hConnect);
            pClose(hSession);
            free(utf8Body);
            FreeLibrary(hInet);
            if (!silent || showError) fwprintf(stderr, L"curl: (23) Failed writing received data to disk/application: %s\n", outPath);
            return 23;
        }
    }

    /* Progress bar state */
    DWORD startTime = GetTickCount();
    DWORD lastProgressTime = 0;

    uint8_t buf[4096];
    uint8_t carry[4] = {0};
    size_t carryLen = 0;
    DWORD bytesRead = 0;
    size_t totalBytes = 0;
    DWORD readError = ERROR_SUCCESS;
    while (!g_Interrupted) {
        bytesRead = 0;
        if (!pRead(hReq, buf + carryLen, (DWORD)(sizeof(buf) - 1 - carryLen), &bytesRead)) {
            readError = GetLastError();
            break;
        }
        if (bytesRead == 0) break;
        totalBytes += bytesRead;
        if (outFile) {
            if (fwrite(buf + carryLen, 1, bytesRead, outFile) != bytesRead) {
                fclose(outFile);
                pClose(hReq);
                pClose(hConnect);
                pClose(hSession);
                free(utf8Body);
                FreeLibrary(hInet);
                if (!silent || showError) fwprintf(stderr, L"curl: (23) Failed writing body to %s\n", outPath);
                return 23;
            }
        } else {
            /* Write raw bytes to stdout without transcoding - binary safe */
            if (carryLen > 0) {
                memcpy(buf, carry, carryLen);
            }
            size_t validLen = carryLen + bytesRead;
            carryLen = 0;

            /* Check for incomplete multi-byte UTF-8 sequence at end of chunk */
            size_t back = 0;
            while (back < 3 && back < validLen && (buf[validLen - 1 - back] & 0xC0) == 0x80) {
                back++;
            }
            if (back < validLen && (buf[validLen - 1 - back] & 0x80) != 0) {
                uint8_t lead = buf[validLen - 1 - back];
                size_t expected = 0;
                if ((lead & 0xE0) == 0xC0) expected = 2;
                else if ((lead & 0xF0) == 0xE0) expected = 3;
                else if ((lead & 0xF8) == 0xF0) expected = 4;
                if (expected > 0 && back + 1 < expected) {
                    carryLen = back + 1;
                    memcpy(carry, &buf[validLen - carryLen], carryLen);
                    validLen -= carryLen;
                }
            }

            if (validLen > 0) {
                /* Write raw bytes directly to stdout - no UTF-8 transcoding */
                fwrite(buf, 1, validLen, stdout);
            }
        }

        /* Show progress bar like real curl */
        if (showProgress && !silent) {
            DWORD now = GetTickCount();
            /* Only update if 100ms elapsed OR download is complete (totalBytes > 0 and no more data) */
            bool shouldUpdate = (now - lastProgressTime >= 100) || (contentLength > 0 && totalBytes >= contentLength);
            if (shouldUpdate) {
                DWORD elapsed = now - startTime;
                if (elapsed == 0) elapsed = 1;
                size_t speed = (size_t)((totalBytes * 1000ULL) / elapsed);

                if (contentLength > 0) {
                    int pct = (int)((totalBytes * 100) / contentLength);
                    fwprintf(stderr, L"\r  %3d%% %10zu  %10zu  %8zu/s  %02d:%02d",
                            pct, totalBytes, contentLength, speed,
                            (int)(elapsed / 60000), (int)((elapsed % 60000) / 1000));
                } else {
                    fwprintf(stderr, L"\r  %10zu bytes  %8zu/s  %02d:%02d",
                            totalBytes, speed,
                            (int)(elapsed / 60000), (int)((elapsed % 60000) / 1000));
                }
                fflush(stderr);
                lastProgressTime = now;
            }
        }
    }
    if (!outFile && carryLen > 0) {
        /* Write remaining raw bytes without transcoding */
        fwrite(carry, 1, carryLen, stdout);
    }
    if (readError != ERROR_SUCCESS) {
        if (outFile) {
            fclose(outFile);
            outFile = NULL;
            DeleteFileW(outPath);
        }
        pClose(hReq);
        pClose(hConnect);
        pClose(hSession);
        free(utf8Body);
        FreeLibrary(hInet);
        if (!silent || showError) {
            fwprintf(stderr, L"curl: (56) Failure receiving network data (Error %lu)\n", readError);
        }
        return 56;
    }

    /* Final progress update */
    if (showProgress && !silent && totalBytes > 0) {
        DWORD elapsed = GetTickCount() - startTime;
        if (elapsed == 0) elapsed = 1;
        size_t speed = (size_t)((totalBytes * 1000ULL) / elapsed);
        if (contentLength > 0) {
            fwprintf(stderr, L"\r  100%% %10zu  %10zu  %8zu/s  %02d:%02d\n",
                    totalBytes, contentLength, speed,
                    (int)(elapsed / 60000), (int)((elapsed % 60000) / 1000));
        } else {
            fwprintf(stderr, L"\r  %10zu bytes  %8zu/s  %02d:%02d\n",
                    totalBytes, speed,
                    (int)(elapsed / 60000), (int)((elapsed % 60000) / 1000));
        }
        fflush(stderr);
    }

    if (outFile) {
        fclose(outFile);

        /* Set remote file time if -R specified */
        if (remoteTime && pQueryInfo) {
            wchar_t dateBuf[256] = {0};
            DWORD dateLen = sizeof(dateBuf);
            if (pQueryInfo(hReq, 9, dateBuf, &dateLen, NULL)) { /* HTTP_QUERY_DATE */
                /* Parse HTTP date and set file time */
                SYSTEMTIME st = {0};
                wchar_t monthStr[16] = {0};
                /* Simple HTTP date parsing: "Thu, 29 Oct 2026 21:30:37 GMT" */
                if (swscanf_s(dateBuf, L"%*[^,], %d %15s %d %d:%d:%d",
                              &st.wDay, monthStr, (unsigned)_countof(monthStr), &st.wYear,
                              &st.wHour, &st.wMinute, &st.wSecond) >= 6) {
                    /* Convert month name to number */
                    const wchar_t *months[] = { L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
                                                L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec" };
                    for (int m = 0; m < 12; m++) {
                        if (_wcsnicmp(monthStr, months[m], 3) == 0) {
                            st.wMonth = (WORD)(m + 1);
                            break;
                        }
                    }
                    FILETIME ft;
                    if (SystemTimeToFileTime(&st, &ft)) {
                        HANDLE hFile = CreateFileW(outPath, FILE_WRITE_ATTRIBUTES, 0, NULL,
                                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                        if (hFile != INVALID_HANDLE_VALUE) {
                            SetFileTime(hFile, NULL, NULL, &ft);
                            CloseHandle(hFile);
                        }
                    }
                }
            }
        }

    }

    /* Save cookies to jar if -c specified */
    if (cookieJar[0] && pQueryInfo) {
        FILE *jarFile = NULL;
        if (_wfopen_s(&jarFile, cookieJar, L"at, ccs=UTF-8") == 0 && jarFile) {
            wchar_t cookieBuf[4096] = {0};
            DWORD cookieLen = sizeof(cookieBuf);
            if (pQueryInfo(hReq, 0x20000001, cookieBuf, &cookieLen, NULL)) { /* HTTP_QUERY_SET_COOKIE */
                fputws(cookieBuf, jarFile);
                fputwc(L'\n', jarFile);
            }
            fclose(jarFile);
        }
    }

    /* Write-out format if -w specified */
    if (writeOut[0]) {
        DWORD elapsed = GetTickCount() - startTime;
        if (elapsed == 0) elapsed = 1;
        size_t speed = (size_t)((totalBytes * 1000ULL) / elapsed);

        /* Simple variable substitution for common curl write-out variables */
        wchar_t outBuf[4096] = {0};
        const wchar_t *src = writeOut;
        wchar_t *dst = outBuf;
        while (*src && (dst - outBuf) < (ptrdiff_t)(_countof(outBuf) - 64)) {
            if (*src == L'%' && *(src + 1) == L'{') {
                const wchar_t *end = wcschr(src + 2, L'}');
                if (end) {
                    wchar_t var[64] = {0};
                    wcsncpy_s(var, _countof(var), src + 2, (size_t)(end - src - 2));
                    if (wcscmp(var, L"http_code") == 0) {
                        wchar_t statusBuf[64] = {0};
                        DWORD statusLen = sizeof(statusBuf);
                        if (pQueryInfo && pQueryInfo(hReq, 19, statusBuf, &statusLen, NULL)) {
                            dst += swprintf_s(dst, _countof(outBuf) - (dst - outBuf), L"%s", statusBuf);
                        }
                    } else if (wcscmp(var, L"size_download") == 0) {
                        dst += swprintf_s(dst, _countof(outBuf) - (dst - outBuf), L"%zu", totalBytes);
                    } else if (wcscmp(var, L"speed_download") == 0) {
                        dst += swprintf_s(dst, _countof(outBuf) - (dst - outBuf), L"%zu", speed);
                    } else if (wcscmp(var, L"time_total") == 0) {
                        dst += swprintf_s(dst, _countof(outBuf) - (dst - outBuf), L"%.3f", elapsed / 1000.0);
                    } else if (wcscmp(var, L"url_effective") == 0) {
                        dst += swprintf_s(dst, _countof(outBuf) - (dst - outBuf), L"%s", url);
                    }
                    src = end + 1;
                    continue;
                }
            }
            *dst++ = *src++;
        }
        *dst = L'\0';
        wprintf(L"%s", outBuf);
    }

    pClose(hReq);
    pClose(hConnect);
    pClose(hSession);
    free(utf8Body);
    FreeLibrary(hInet);
    return 0;
}
