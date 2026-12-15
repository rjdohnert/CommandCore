/*
 * CommandCore (cmdc)
 * Module: cmdc_posix_portable.c - Platform-neutral POSIX lexical core
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_posix_portable.h"

#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#define CMDC_POSIX_WORD_CAPACITY 8192

bool CmdcPosixReadToken(wchar_t **cursor, wchar_t *output, size_t outputSize,
                        bool stripQuotes) {
    if (!cursor || !*cursor || !**cursor || !output || outputSize == 0) return false;

    wchar_t *p = *cursor;
    while (*p == L' ' || *p == L'\t') p++;
    if (!*p) {
        *cursor = p;
        return false;
    }

    size_t outputIndex = 0;
    wchar_t quote = L'\0';
    while (*p && (quote != L'\0' || (*p != L' ' && *p != L'\t'))) {
        if (*p == L'\\' && quote != L'\'' && p[1] != L'\0') {
            wchar_t *slash = p;
            while (*p == L'\\') p++;
            size_t slashCount = (size_t)(p - slash);
            bool special = (iswspace(*p) ||
                            wcschr(L"'\"$`;&|()<>?*[]{}#~\\", *p) != NULL);
            if (special) {
                size_t emitted = slashCount / 2;
                bool literal = (slashCount % 2) != 0;
                while (emitted-- && outputIndex < outputSize - 1) {
                    output[outputIndex++] = L'\\';
                }
                if (!stripQuotes && literal && outputIndex < outputSize - 1) {
                    output[outputIndex++] = L'\\';
                }
                if (literal && outputIndex < outputSize - 1) {
                    output[outputIndex++] = *p;
                }
                if (!literal && outputIndex < outputSize - 1 &&
                    (*p == L'\"' || *p == L'\'')) {
                    if (quote == L'\0') quote = *p;
                    else if (quote == *p) quote = L'\0';
                    if (!stripQuotes) output[outputIndex++] = *p;
                }
                if (*p) p++;
                continue;
            }
            p = slash;
        }
        if (*p == L'\"' || *p == L'\'') {
            if (quote == L'\0') {
                quote = *p;
            } else if (quote == *p) {
                quote = L'\0';
            } else if (outputIndex < outputSize - 1) {
                output[outputIndex++] = *p;
                p++;
                continue;
            }
            if (!stripQuotes && outputIndex < outputSize - 1) {
                output[outputIndex++] = *p;
            }
            p++;
            continue;
        }
        if (outputIndex < outputSize - 1) output[outputIndex++] = *p;
        p++;
    }

    output[outputIndex] = L'\0';
    while (*p == L' ' || *p == L'\t') p++;
    *cursor = p;
    return true;
}

bool CmdcPosixMatchWildcard(const wchar_t *pattern, const wchar_t *text) {
    if (!pattern || !text) return false;

    const wchar_t *starPattern = NULL;
    const wchar_t *starText = NULL;
    while (*text) {
        if (*pattern == L'*') {
            starPattern = ++pattern;
            starText = text;
        } else if (*pattern == L'[') {
            const wchar_t *p = pattern + 1;
            bool negate = (*p == L'!' || *p == L'^');
            if (negate) p++;

            bool matched = false;
            const wchar_t *start = p;
            while (*p && *p != L']') {
                wchar_t low = *p++;
                if (p[0] == L'-' && p[1] && p[1] != L']') {
                    wchar_t high = p[1];
                    p += 2;
                    if (*text >= low && *text <= high) {
                        matched = true;
                    }
                } else if (*text == low) {
                    matched = true;
                }
            }
            if (p == start || *p != L']' || (negate ? matched : !matched)) {
                if (starPattern) {
                    pattern = starPattern;
                    text = ++starText;
                    continue;
                }
                return false;
            }
            pattern = p + 1;
            text++;
        } else if (*pattern == L'?' || *pattern == *text) {
            pattern++;
            text++;
        } else if (starPattern) {
            pattern = starPattern;
            text = ++starText;
        } else {
            return false;
        }
    }
    while (*pattern == L'*') pattern++;
    return *pattern == L'\0';
}

static bool CmdcPosixAppend(wchar_t *output, size_t outputSize, size_t *position,
                            const wchar_t *word, size_t wordLength) {
    if (!output || !position || !word || *position + wordLength >= outputSize) {
        return false;
    }
    memcpy(output + *position, word, wordLength * sizeof(wchar_t));
    *position += wordLength;
    output[*position] = L'\0';
    return true;
}

typedef struct CmdcPosixOutput {
    wchar_t *data;
    size_t capacity;
    size_t position;
} CmdcPosixOutput;

static bool CmdcPosixEmitQuoted(void *context, const wchar_t *word) {
    CmdcPosixOutput *output = (CmdcPosixOutput *)context;
    if (output->position != 0) {
        if (output->position + 1 >= output->capacity) return false;
        output->data[output->position++] = L' ';
    }

    size_t length = wcslen(word);
    bool needsQuotes = (length == 0);
    for (size_t i = 0; i < length; i++) {
        if (iswspace(word[i]) ||
            wcschr(L"'\"\\$`;&|()<>?*[]{}#~", word[i]) != NULL) {
            needsQuotes = true;
            break;
        }
    }
    if (!needsQuotes) {
        return CmdcPosixAppend(output->data, output->capacity,
                               &output->position, word, length);
    }

    if (output->position + 1 >= output->capacity) return false;
    output->data[output->position++] = L'\"';
    size_t slashes = 0;
    for (size_t i = 0; i < length; i++) {
        if (word[i] == L'\\') {
            slashes++;
            continue;
        }
        if (word[i] == L'\"') {
            for (size_t n = 0; n < slashes * 2 + 1; n++) {
                if (output->position + 1 >= output->capacity) return false;
                output->data[output->position++] = L'\\';
            }
        } else {
            if (output->position + slashes >= output->capacity) return false;
            for (size_t n = 0; n < slashes; n++) {
                output->data[output->position++] = L'\\';
            }
        }
        if (output->position + 1 >= output->capacity) return false;
        output->data[output->position++] = word[i];
        slashes = 0;
    }
    if (output->position + slashes * 2 + 2 >= output->capacity) return false;
    for (size_t n = 0; n < slashes * 2; n++) {
        output->data[output->position++] = L'\\';
    }
    output->data[output->position++] = L'\"';
    output->data[output->position] = L'\0';
    return true;
}

static bool CmdcPosixEmitOperator(CmdcPosixOutput *output,
                                  const wchar_t *operatorText,
                                  size_t operatorLength) {
    if (output->position != 0) {
        if (output->position + 1 >= output->capacity) return false;
        output->data[output->position++] = L' ';
    }
    if (!CmdcPosixAppend(output->data, output->capacity, &output->position,
                         operatorText, operatorLength)) {
        return false;
    }
    return true;
}

bool CmdcPosixExpandWords(const wchar_t *source, wchar_t *output,
                          size_t outputSize, const wchar_t *ifs,
                          CmdcPosixGlob glob, void *globContext) {
    if (!source || !output || outputSize == 0) return false;
    output[0] = L'\0';

    wchar_t token[CMDC_POSIX_WORD_CAPACITY] = {0};
    bool tokenWildcard[CMDC_POSIX_WORD_CAPACITY] = {0};
    size_t tokenLength = 0;
    bool tokenStarted = false;
    bool tokenSuppressed = false;
    bool assignmentWord = false;
    wchar_t quote = L'\0';
    CmdcPosixOutput result = {output, outputSize, 0};
    const wchar_t *separators = ifs ? ifs : L" \t\n";

    for (const wchar_t *p = source;; p++) {
        bool atEnd = (*p == L'\0');
        bool quoted = false;
        bool operator = (!atEnd && quote == L'\0' &&
                         wcschr(L";&|<>", *p) != NULL);
        bool boundary = (!atEnd && quote == L'\0' &&
                         (iswspace(*p) ||
                          operator ||
                          (!assignmentWord && wcschr(separators, *p) != NULL)));

        if (!atEnd && *p == L'\xFDD0') {
            tokenStarted = true;
            tokenSuppressed = true;
            continue;
        }

        if (!atEnd && *p == L'\\' && quote != L'\'' && p[1] != L'\0' &&
            (iswspace(p[1]) ||
             wcschr(L"'\"$`;&|()<>?*[]{}#~", p[1]) != NULL)) {
            p++;
            tokenStarted = true;
            quoted = true;
            if (tokenLength >= CMDC_POSIX_WORD_CAPACITY - 1) return false;
            token[tokenLength++] = *p;
            tokenWildcard[tokenLength - 1] = true;
            continue;
        }
        if (!atEnd && (*p == L'\'' || *p == L'\"')) {
            if (quote == L'\0') {
                quote = *p;
                tokenStarted = true;
                continue;
            }
            if (quote == *p) {
                quote = L'\0';
                continue;
            }
            quoted = true;
        }

        if (atEnd || boundary) {
            if (tokenStarted && !(tokenSuppressed && tokenLength == 0)) {
                token[tokenLength] = L'\0';
                bool expandable = false;
                for (size_t i = 0; i < tokenLength; i++) {
                    if (!tokenWildcard[i] &&
                        (token[i] == L'*' || token[i] == L'?' ||
                         token[i] == L'[')) {
                        expandable = true;
                        break;
                    }
                }

                bool emitted = false;
                if (expandable && glob) {
                    int globResult = glob(globContext, token,
                                          CmdcPosixEmitQuoted, &result);
                    if (globResult < 0) return false;
                    emitted = globResult > 0;
                }
                if (!emitted && !CmdcPosixEmitQuoted(&result, token)) {
                    return false;
                }

                tokenLength = 0;
            }
            tokenLength = 0;
            tokenStarted = false;
            tokenSuppressed = false;
            assignmentWord = false;
            memset(tokenWildcard, 0, sizeof(tokenWildcard));
            if (operator) {
                size_t operatorLength = 1;
                if ((*p == L'&' && p[1] == L'&') ||
                    (*p == L'|' && p[1] == L'|') ||
                    (*p == L'>' && p[1] == L'>') ||
                    (*p == L'<' && p[1] == L'<')) {
                    operatorLength = 2;
                }
                if (!CmdcPosixEmitOperator(&result, p, operatorLength)) {
                    return false;
                }
                if (operatorLength == 2) p++;
            }
            if (atEnd) break;
            continue;
        }

        if (tokenLength >= CMDC_POSIX_WORD_CAPACITY - 1) return false;
        tokenStarted = true;
        token[tokenLength++] = *p;
        tokenWildcard[tokenLength - 1] = (quote != L'\0' || quoted);
        if (*p == L'=' && quote == L'\0' && !assignmentWord) {
            bool validName = tokenLength > 1 &&
                             (iswalpha(token[0]) || token[0] == L'_');
            for (size_t i = 1; validName && i + 1 < tokenLength; i++) {
                if (!iswalnum(token[i]) && token[i] != L'_') {
                    validName = false;
                }
            }
            assignmentWord = validName;
        }
    }
    return quote == L'\0';
}
