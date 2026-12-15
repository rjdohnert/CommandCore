/*
 * CommandCore (cmdc)
 * Module: cmdc_cedit.c - Visual Text Editor, REPL Line Editor, History & Tab Completion
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cmdc_cedit.h"
#include "cmdc_ansi_fallback.h"

#define CEDIT_LINE_CAP  512

/* Dynamic line structure for unlimited line length */
typedef struct EditorLine {
    wchar_t *chars;
    size_t length;
    size_t capacity;
} EditorLine;

static EditorLine *EditorLineCreate(size_t initialCap);
static void EditorLineFree(EditorLine *line);

/* Dynamic line array with growth */
typedef struct EditorLineArray {
    EditorLine **lines;
    size_t count;
    size_t capacity;
} EditorLineArray;

static EditorLineArray *EditorLineArrayCreate(size_t initialCap) {
    EditorLineArray *arr = (EditorLineArray *)calloc(1, sizeof(EditorLineArray));
    if (!arr) return NULL;
    arr->capacity = (initialCap > 0) ? initialCap : 64;
    arr->lines = (EditorLine **)calloc(arr->capacity, sizeof(EditorLine *));
    if (!arr->lines) {
        free(arr);
        return NULL;
    }
    arr->count = 0;
    return arr;
}

static void EditorLineArrayFree(EditorLineArray *arr) {
    if (arr) {
        for (size_t i = 0; i < arr->count; i++) EditorLineFree(arr->lines[i]);
        free(arr->lines);
        free(arr);
    }
}

static bool EditorLineArrayEnsureCapacity(EditorLineArray *arr, size_t needed) {
    if (needed <= arr->capacity) return true;
    if (needed > SIZE_MAX / sizeof(EditorLine *) / 2) return false;
    size_t newCap = arr->capacity ? arr->capacity * 2 : 64;
    while (newCap < needed) newCap *= 2;
    EditorLine **newLines = (EditorLine **)realloc(arr->lines, newCap * sizeof(EditorLine *));
    if (!newLines) return false;
    /* Zero the new slots */
    for (size_t i = arr->capacity; i < newCap; i++) newLines[i] = NULL;
    arr->lines = newLines;
    arr->capacity = newCap;
    return true;
}

static bool EditorLineArrayInsert(EditorLineArray *arr, size_t pos, EditorLine *line) {
    if (pos > arr->count) return false;
    if (!EditorLineArrayEnsureCapacity(arr, arr->count + 1)) return false;
    memmove(&arr->lines[pos + 1], &arr->lines[pos], (arr->count - pos) * sizeof(EditorLine *));
    arr->lines[pos] = line;
    arr->count++;
    return true;
}

static bool EditorLineArrayDelete(EditorLineArray *arr, size_t pos) {
    if (pos >= arr->count) return false;
    EditorLineFree(arr->lines[pos]);
    memmove(&arr->lines[pos], &arr->lines[pos + 1], (arr->count - pos - 1) * sizeof(EditorLine *));
    arr->count--;
    arr->lines[arr->count] = NULL;
    return true;
}

static EditorLine *EditorLineCreate(size_t initialCap) {
    EditorLine *line = (EditorLine *)calloc(1, sizeof(EditorLine));
    if (!line) return NULL;
    line->capacity = (initialCap > 0) ? initialCap : 64;
    line->chars = (wchar_t *)calloc(line->capacity, sizeof(wchar_t));
    if (!line->chars) {
        free(line);
        return NULL;
    }
    line->length = 0;
    return line;
}

static void EditorLineFree(EditorLine *line) {
    if (line) {
        free(line->chars);
        free(line);
    }
}

static bool EditorLineEnsureCapacity(EditorLine *line, size_t needed) {
    if (needed <= line->capacity) return true;
    if (needed > SIZE_MAX / sizeof(wchar_t) / 2) return false;
    size_t newCap = line->capacity ? line->capacity * 2 : 64;
    while (newCap < needed) newCap *= 2;
    wchar_t *newChars = (wchar_t *)realloc(line->chars, newCap * sizeof(wchar_t));
    if (!newChars) return false;
    line->chars = newChars;
    line->capacity = newCap;
    return true;
}

static bool EditorLineInsertChar(EditorLine *line, size_t pos, wchar_t ch) {
    if (pos > line->length) return false;
    if (!EditorLineEnsureCapacity(line, line->length + 2)) return false;
    memmove(&line->chars[pos + 1], &line->chars[pos], (line->length - pos + 1) * sizeof(wchar_t));
    line->chars[pos] = ch;
    line->length++;
    return true;
}

static bool EditorLineDeleteChar(EditorLine *line, size_t pos) {
    if (pos >= line->length) return false;
    memmove(&line->chars[pos], &line->chars[pos + 1], (line->length - pos) * sizeof(wchar_t));
    line->length--;
    return true;
}

static bool EditorLineAppend(EditorLine *line, const wchar_t *text, size_t textLen) {
    if (!EditorLineEnsureCapacity(line, line->length + textLen + 1)) return false;
    memcpy(&line->chars[line->length], text, textLen * sizeof(wchar_t));
    line->length += textLen;
    line->chars[line->length] = L'\0';
    return true;
}

static void EditorLineSet(EditorLine *line, const wchar_t *text) {
    size_t len = wcslen(text);
    if (EditorLineEnsureCapacity(line, len + 1)) {
        wcscpy_s(line->chars, line->capacity, text);
        line->length = len;
    }
}

/* Case-insensitive substring search helper */
static const wchar_t *CaseInsensitiveSubStr(const wchar_t *str, const wchar_t *sub) {
    if (!sub || !*sub) return str;
    if (!str) return NULL;
    size_t subLen = wcslen(sub);
    while (*str) {
        if (_wcsnicmp(str, sub, subLen) == 0) return str;
        str++;
    }
    return NULL;
}

static bool SaveCeditBuffer(const wchar_t *filePath, EditorLine **lines, size_t lineCount) {
    FILE *f = NULL;
    if (_wfopen_s(&f, filePath, L"wt, ccs=UTF-8") != 0 || !f) return false;
    bool ok = true;
    for (size_t i = 0; ok && i < lineCount; i++) {
        if (fputws(lines[i] ? lines[i]->chars : L"", f) == WEOF) ok = false;
        else if (fputwc(L'\n', f) == WEOF) ok = false;
    }
    if (fclose(f) != 0) ok = false;
    return ok;
}

/* ========================================================================= */
/* MULTI-LANGUAGE SYNTAX HIGHLIGHTING ENGINE (18 LANGUAGES)                  */
/* ========================================================================= */

typedef enum SyntaxLang {
    LANG_NONE = 0,
    LANG_C,
    LANG_CPP,
    LANG_BASIC,
    LANG_JAVA,
    LANG_CSHARP,
    LANG_SWIFT,
    LANG_OBJC,
    LANG_FORTRAN,
    LANG_PASCAL,
    LANG_COBOL,
    LANG_HTML,
    LANG_XML,
    LANG_SQL,
    LANG_BAT,
    LANG_CMD,
    LANG_SH,
    LANG_GO,
    LANG_RUST
} SyntaxLang;

static SyntaxLang DetectSyntaxLang(const wchar_t *filePath) {
    if (!filePath || !*filePath) return LANG_NONE;
    const wchar_t *ext = wcsrchr(filePath, L'.');
    if (!ext) return LANG_NONE;
    ext++;

    if (_wcsicmp(ext, L"c") == 0 || _wcsicmp(ext, L"h") == 0) return LANG_C;
    if (_wcsicmp(ext, L"cpp") == 0 || _wcsicmp(ext, L"cxx") == 0 || _wcsicmp(ext, L"cc") == 0 ||
        _wcsicmp(ext, L"hpp") == 0 || _wcsicmp(ext, L"hxx") == 0 || _wcsicmp(ext, L"hh") == 0) return LANG_CPP;
    if (_wcsicmp(ext, L"bas") == 0 || _wcsicmp(ext, L"vbs") == 0 || _wcsicmp(ext, L"vb") == 0) return LANG_BASIC;
    if (_wcsicmp(ext, L"java") == 0) return LANG_JAVA;
    if (_wcsicmp(ext, L"cs") == 0) return LANG_CSHARP;
    if (_wcsicmp(ext, L"swift") == 0) return LANG_SWIFT;
    if (_wcsicmp(ext, L"m") == 0 || _wcsicmp(ext, L"mm") == 0) return LANG_OBJC;
    if (_wcsicmp(ext, L"f") == 0 || _wcsicmp(ext, L"for") == 0 || _wcsicmp(ext, L"f90") == 0 ||
        _wcsicmp(ext, L"f95") == 0 || _wcsicmp(ext, L"f03") == 0 || _wcsicmp(ext, L"f08") == 0) return LANG_FORTRAN;
    if (_wcsicmp(ext, L"pas") == 0 || _wcsicmp(ext, L"pp") == 0 || _wcsicmp(ext, L"inc") == 0) return LANG_PASCAL;
    if (_wcsicmp(ext, L"cbl") == 0 || _wcsicmp(ext, L"cob") == 0 || _wcsicmp(ext, L"cpy") == 0) return LANG_COBOL;
    if (_wcsicmp(ext, L"html") == 0 || _wcsicmp(ext, L"htm") == 0) return LANG_HTML;
    if (_wcsicmp(ext, L"xml") == 0 || _wcsicmp(ext, L"xsd") == 0 || _wcsicmp(ext, L"svg") == 0 ||
        _wcsicmp(ext, L"xaml") == 0) return LANG_XML;
    if (_wcsicmp(ext, L"sql") == 0) return LANG_SQL;
    if (_wcsicmp(ext, L"bat") == 0) return LANG_BAT;
    if (_wcsicmp(ext, L"cmd") == 0) return LANG_CMD;
    if (_wcsicmp(ext, L"sh") == 0 || _wcsicmp(ext, L"bash") == 0 || _wcsicmp(ext, L"zsh") == 0) return LANG_SH;
    if (_wcsicmp(ext, L"go") == 0) return LANG_GO;
    if (_wcsicmp(ext, L"rs") == 0) return LANG_RUST;

    return LANG_NONE;
}

static const wchar_t *GetSyntaxLangName(SyntaxLang lang) {
    switch (lang) {
        case LANG_C: return L"C";
        case LANG_CPP: return L"C++";
        case LANG_BASIC: return L"BASIC";
        case LANG_JAVA: return L"Java";
        case LANG_CSHARP: return L"C#";
        case LANG_SWIFT: return L"Swift";
        case LANG_OBJC: return L"Objective-C";
        case LANG_FORTRAN: return L"Fortran";
        case LANG_PASCAL: return L"Pascal";
        case LANG_COBOL: return L"COBOL";
        case LANG_HTML: return L"HTML";
        case LANG_XML: return L"XML";
        case LANG_SQL: return L"SQL";
        case LANG_BAT: return L"Batch";
        case LANG_CMD: return L"CMD";
        case LANG_SH: return L"Shell";
        case LANG_GO: return L"Go";
        case LANG_RUST: return L"Rust";
        default: return L"Plain Text";
    }
}

static bool IsSyntaxKeyword(SyntaxLang lang, const wchar_t *word) {
    if (!word || !*word) return false;

    switch (lang) {
        case LANG_C:
        case LANG_CPP: {
            static const wchar_t *kws[] = {
                L"auto", L"bool", L"break", L"case", L"catch", L"char", L"class", L"const",
                L"constexpr", L"continue", L"default", L"delete", L"do", L"double", L"dynamic_cast",
                L"else", L"enum", L"explicit", L"export", L"extern", L"false", L"float", L"for",
                L"friend", L"goto", L"if", L"inline", L"int", L"long", L"mutable", L"namespace",
                L"new", L"noexcept", L"nullptr", L"operator", L"override", L"private", L"protected",
                L"public", L"register", L"reinterpret_cast", L"return", L"short", L"signed",
                L"sizeof", L"static", L"static_cast", L"struct", L"switch", L"template", L"this",
                L"throw", L"true", L"try", L"typedef", L"typename", L"union", L"unsigned", L"using",
                L"virtual", L"void", L"volatile", L"while"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (wcscmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        case LANG_CSHARP: {
            static const wchar_t *kws[] = {
                L"abstract", L"as", L"async", L"await", L"base", L"bool", L"break", L"byte",
                L"case", L"catch", L"char", L"checked", L"class", L"const", L"continue", L"decimal",
                L"default", L"delegate", L"do", L"double", L"else", L"enum", L"event", L"explicit",
                L"extern", L"false", L"finally", L"fixed", L"float", L"for", L"foreach", L"get",
                L"goto", L"if", L"implicit", L"in", L"int", L"interface", L"internal", L"is",
                L"lock", L"long", L"namespace", L"new", L"null", L"object", L"operator", L"out",
                L"override", L"params", L"private", L"protected", L"public", L"readonly", L"record",
                L"ref", L"return", L"sbyte", L"sealed", L"set", L"short", L"sizeof", L"stackalloc",
                L"static", L"string", L"struct", L"switch", L"this", L"throw", L"true", L"try",
                L"typeof", L"uint", L"ulong", L"unchecked", L"unsafe", L"ushort", L"using",
                L"var", L"virtual", L"void", L"volatile", L"while", L"yield"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (wcscmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        case LANG_JAVA: {
            static const wchar_t *kws[] = {
                L"abstract", L"assert", L"boolean", L"break", L"byte", L"case", L"catch", L"char",
                L"class", L"const", L"continue", L"default", L"do", L"double", L"else", L"enum",
                L"extends", L"false", L"final", L"finally", L"float", L"for", L"goto", L"if",
                L"implements", L"import", L"instanceof", L"int", L"interface", L"long", L"native",
                L"new", L"null", L"package", L"private", L"protected", L"public", L"record",
                L"return", L"short", L"static", L"strictfp", L"super", L"switch", L"synchronized",
                L"this", L"throw", L"throws", L"transient", L"true", L"try", L"var", L"void",
                L"volatile", L"while"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (wcscmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        case LANG_SWIFT: {
            static const wchar_t *kws[] = {
                L"Any", L"as", L"associatedtype", L"break", L"case", L"catch", L"class", L"continue",
                L"default", L"defer", L"deinit", L"do", L"else", L"enum", L"extension", L"fallthrough",
                L"false", L"fileprivate", L"for", L"func", L"guard", L"if", L"import", L"in",
                L"init", L"inout", L"internal", L"is", L"let", L"nil", L"open", L"operator",
                L"private", L"protocol", L"public", L"repeat", L"rethrows", L"return", L"self",
                L"Self", L"static", L"struct", L"subscript", L"super", L"switch", L"throw",
                L"throws", L"true", L"try", L"typealias", L"var", L"where", L"while"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (wcscmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        case LANG_OBJC: {
            static const wchar_t *kws[] = {
                L"auto", L"bool", L"break", L"case", L"char", L"const", L"continue", L"default",
                L"do", L"double", L"else", L"enum", L"extern", L"float", L"for", L"goto",
                L"if", L"inline", L"int", L"long", L"register", L"return", L"short", L"signed",
                L"sizeof", L"static", L"struct", L"switch", L"typedef", L"union", L"unsigned",
                L"void", L"volatile", L"while", L"BOOL", L"YES", L"NO", L"nil", L"Nil",
                L"id", L"self", L"super", L"instancetype"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (wcscmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        case LANG_GO: {
            static const wchar_t *kws[] = {
                L"break", L"case", L"chan", L"const", L"continue", L"default", L"defer", L"else",
                L"fallthrough", L"for", L"func", L"go", L"goto", L"if", L"import", L"interface",
                L"map", L"package", L"range", L"return", L"select", L"struct", L"switch", L"type",
                L"var", L"true", L"false", L"nil", L"iota", L"string", L"bool", L"byte", L"error",
                L"int", L"int8", L"int16", L"int32", L"int64", L"uint", L"uint8", L"uint16",
                L"uint32", L"uint64", L"float32", L"float64"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (wcscmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        case LANG_RUST: {
            static const wchar_t *kws[] = {
                L"as", L"async", L"await", L"break", L"const", L"continue", L"crate", L"dyn",
                L"else", L"enum", L"extern", L"false", L"fn", L"for", L"if", L"impl",
                L"in", L"let", L"loop", L"match", L"mod", L"move", L"mut", L"pub",
                L"ref", L"return", L"self", L"Self", L"static", L"struct", L"super", L"trait",
                L"true", L"type", L"unsafe", L"use", L"where", L"while", L"bool", L"char",
                L"str", L"u8", L"u16", L"u32", L"u64", L"u128", L"usize", L"i8",
                L"i16", L"i32", L"i64", L"i128", L"isize", L"f32", L"f64", L"Option",
                L"Result", L"Some", L"None", L"Ok", L"Err"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (wcscmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        case LANG_BASIC: {
            static const wchar_t *kws[] = {
                L"as", L"boolean", L"byref", L"byval", L"call", L"case", L"const", L"dim",
                L"do", L"double", L"each", L"else", L"elseif", L"end", L"error", L"exit",
                L"false", L"for", L"function", L"gosub", L"goto", L"if", L"input", L"integer",
                L"let", L"long", L"loop", L"next", L"not", L"on", L"open", L"print",
                L"redim", L"rem", L"resume", L"return", L"select", L"set", L"single", L"step",
                L"stop", L"string", L"sub", L"then", L"to", L"true", L"until", L"wend",
                L"while"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (_wcsicmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        case LANG_PASCAL: {
            static const wchar_t *kws[] = {
                L"and", L"array", L"begin", L"boolean", L"case", L"char", L"const", L"div",
                L"do", L"downto", L"else", L"end", L"false", L"file", L"for", L"function",
                L"goto", L"if", L"implementation", L"in", L"integer", L"interface", L"mod",
                L"nil", L"not", L"of", L"or", L"procedure", L"program", L"real", L"record",
                L"repeat", L"set", L"shl", L"shr", L"string", L"then", L"to", L"true",
                L"type", L"unit", L"until", L"uses", L"var", L"while", L"with", L"xor"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (_wcsicmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        case LANG_FORTRAN: {
            static const wchar_t *kws[] = {
                L"allocate", L"call", L"case", L"character", L"close", L"common", L"complex",
                L"contains", L"continue", L"cycle", L"data", L"deallocate", L"default",
                L"dimension", L"do", L"double", L"else", L"elseif", L"end", L"enddo",
                L"endif", L"exit", L"format", L"function", L"goto", L"if", L"implicit",
                L"in", L"inout", L"integer", L"intent", L"logical", L"module", L"none",
                L"open", L"out", L"parameter", L"precision", L"print", L"program", L"read",
                L"real", L"return", L"select", L"stop", L"subroutine", L"then", L"use",
                L"where", L"while", L"write"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (_wcsicmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        case LANG_COBOL: {
            static const wchar_t *kws[] = {
                L"accept", L"add", L"all", L"and", L"by", L"call", L"close", L"compute",
                L"data", L"display", L"divide", L"division", L"else", L"end", L"end-evaluate",
                L"end-if", L"end-perform", L"environment", L"equal", L"evaluate", L"exit",
                L"fd", L"from", L"giving", L"goback", L"greater", L"identification", L"if",
                L"in", L"into", L"is", L"less", L"move", L"multiply", L"not", L"of",
                L"open", L"or", L"perform", L"pic", L"picture", L"procedure", L"program-id",
                L"read", L"run", L"section", L"set", L"stop", L"subtract", L"than",
                L"through", L"thru", L"to", L"until", L"value", L"varying", L"when",
                L"working-storage", L"write", L"zero", L"zeros"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (_wcsicmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        case LANG_SQL: {
            static const wchar_t *kws[] = {
                L"add", L"all", L"alter", L"and", L"as", L"asc", L"avg", L"between",
                L"by", L"case", L"cast", L"check", L"column", L"count", L"create", L"cross",
                L"default", L"delete", L"desc", L"distinct", L"drop", L"else", L"end",
                L"exists", L"foreign", L"from", L"full", L"group", L"having", L"in",
                L"index", L"inner", L"insert", L"into", L"is", L"join", L"key", L"left",
                L"like", L"limit", L"max", L"min", L"not", L"null", L"offset", L"on",
                L"or", L"order", L"outer", L"primary", L"references", L"right", L"select",
                L"set", L"sum", L"table", L"then", L"union", L"unique", L"update", L"values",
                L"view", L"when", L"where"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (_wcsicmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        case LANG_BAT:
        case LANG_CMD: {
            static const wchar_t *kws[] = {
                L"call", L"cd", L"cls", L"copy", L"del", L"defined", L"dir", L"do",
                L"echo", L"else", L"endlocal", L"erase", L"errorlevel", L"exist", L"exit",
                L"for", L"goto", L"if", L"in", L"md", L"move", L"not", L"pause",
                L"prompt", L"rd", L"rem", L"ren", L"set", L"setlocal", L"shift",
                L"start", L"title"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (_wcsicmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        case LANG_SH: {
            static const wchar_t *kws[] = {
                L"case", L"do", L"done", L"elif", L"else", L"esac", L"eval", L"exec",
                L"exit", L"export", L"fi", L"for", L"function", L"if", L"in", L"local",
                L"readonly", L"return", L"select", L"set", L"shift", L"source", L"then",
                L"time", L"trap", L"until", L"unset", L"while"
            };
            for (size_t i = 0; i < _countof(kws); i++) {
                if (wcscmp(word, kws[i]) == 0) return true;
            }
            return false;
        }
        default:
            return false;
    }
}

static void HighlightSyntaxLine(SyntaxLang lang, const wchar_t *line, size_t lineLen, WORD *attrs, WORD defaultAttr) {
    WORD bg = defaultAttr & (BACKGROUND_BLUE | BACKGROUND_GREEN | BACKGROUND_RED | BACKGROUND_INTENSITY);
    WORD cDefault = defaultAttr;
    WORD cComment = (FOREGROUND_INTENSITY) | bg;
    WORD cKeyword = (FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY) | bg;
    WORD cString  = (FOREGROUND_GREEN | FOREGROUND_INTENSITY) | bg;
    WORD cNumber  = (FOREGROUND_RED | FOREGROUND_BLUE | FOREGROUND_INTENSITY) | bg;
    WORD cPreproc = (FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY) | bg;
    WORD cTag     = (FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY) | bg;
    WORD cAttr    = (FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY) | bg;

    for (size_t k = 0; k < lineLen; k++) attrs[k] = cDefault;
    if (lang == LANG_NONE || lineLen == 0) return;

    size_t i = 0;

    /* HTML / XML tags and attributes */
    if (lang == LANG_HTML || lang == LANG_XML) {
        while (i < lineLen) {
            if (line[i] == L'<' && i + 3 < lineLen && line[i+1] == L'!' && line[i+2] == L'-' && line[i+3] == L'-') {
                while (i < lineLen) {
                    attrs[i++] = cComment;
                    if (i >= 3 && line[i-3] == L'-' && line[i-2] == L'-' && line[i-1] == L'>') break;
                }
                continue;
            }
            if (line[i] == L'<') {
                attrs[i++] = cTag;
                if (i < lineLen && line[i] == L'/') attrs[i++] = cTag;
                while (i < lineLen && !iswspace(line[i]) && line[i] != L'>' && line[i] != L'/') {
                    attrs[i++] = cTag;
                }
                while (i < lineLen && line[i] != L'>') {
                    if (iswspace(line[i])) {
                        attrs[i++] = cDefault;
                        continue;
                    }
                    if (line[i] == L'"' || line[i] == L'\'') {
                        wchar_t q = line[i];
                        attrs[i++] = cString;
                        while (i < lineLen) {
                            attrs[i++] = cString;
                            if (line[i-1] == q) break;
                        }
                        continue;
                    }
                    if (line[i] == L'=') {
                        attrs[i++] = cDefault;
                        continue;
                    }
                    if (line[i] == L'/') {
                        attrs[i++] = cTag;
                        continue;
                    }
                    attrs[i++] = cAttr;
                }
                if (i < lineLen && line[i] == L'>') attrs[i++] = cTag;
                continue;
            }
            i++;
        }
        return;
    }

    /* Fortran column comments */
    if (lang == LANG_FORTRAN) {
        size_t nonWs = 0;
        while (nonWs < lineLen && iswspace(line[nonWs])) nonWs++;
        if (nonWs == 0 && (line[0] == L'C' || line[0] == L'c' || line[0] == L'*')) {
            for (size_t k = 0; k < lineLen; k++) attrs[k] = cComment;
            return;
        }
    } else if (lang == LANG_COBOL) {
        if (lineLen >= 7 && (line[6] == L'*' || line[6] == L'/')) {
            for (size_t k = 0; k < lineLen; k++) attrs[k] = cComment;
            return;
        }
        const wchar_t *cobCmt = wcsstr(line, L"*>");
        if (cobCmt) {
            size_t cPos = (size_t)(cobCmt - line);
            for (size_t k = cPos; k < lineLen; k++) attrs[k] = cComment;
            lineLen = cPos;
        }
    }

    /* Batch file label or :: comment */
    if (lang == LANG_BAT || lang == LANG_CMD) {
        size_t firstNonWs = 0;
        while (firstNonWs < lineLen && iswspace(line[firstNonWs])) firstNonWs++;
        if (firstNonWs + 1 < lineLen && line[firstNonWs] == L':' && line[firstNonWs + 1] == L':') {
            for (size_t k = 0; k < lineLen; k++) attrs[k] = cComment;
            return;
        }
        if (firstNonWs < lineLen && line[firstNonWs] == L':' && (firstNonWs + 1 == lineLen || !iswspace(line[firstNonWs + 1]))) {
            for (size_t k = firstNonWs; k < lineLen; k++) attrs[k] = cPreproc;
            return;
        }
    }

    /* Token scanner */
    while (i < lineLen) {
        if (iswspace(line[i])) {
            i++;
            continue;
        }

        /* Line comments */
        if (line[i] == L'/' && i + 1 < lineLen && line[i+1] == L'/' &&
            (lang == LANG_C || lang == LANG_CPP || lang == LANG_CSHARP || lang == LANG_JAVA ||
             lang == LANG_SWIFT || lang == LANG_OBJC || lang == LANG_GO || lang == LANG_RUST || lang == LANG_PASCAL)) {
            while (i < lineLen) attrs[i++] = cComment;
            break;
        }

        /* Block comment */
        if (line[i] == L'/' && i + 1 < lineLen && line[i+1] == L'*' &&
            (lang == LANG_C || lang == LANG_CPP || lang == LANG_CSHARP || lang == LANG_JAVA ||
             lang == LANG_SWIFT || lang == LANG_OBJC || lang == LANG_GO || lang == LANG_RUST || lang == LANG_SQL)) {
            attrs[i++] = cComment;
            attrs[i++] = cComment;
            while (i < lineLen) {
                attrs[i++] = cComment;
                if (i >= 2 && line[i-2] == L'*' && line[i-1] == L'/') break;
            }
            continue;
        }

        /* Shell comment */
        if (line[i] == L'#' && (lang == LANG_SH || (lang == LANG_FORTRAN && i == 0))) {
            while (i < lineLen) attrs[i++] = cComment;
            break;
        }

        /* Fortran comment */
        if (line[i] == L'!' && lang == LANG_FORTRAN) {
            while (i < lineLen) attrs[i++] = cComment;
            break;
        }

        /* SQL comment */
        if (line[i] == L'-' && i + 1 < lineLen && line[i+1] == L'-' && lang == LANG_SQL) {
            while (i < lineLen) attrs[i++] = cComment;
            break;
        }

        /* Basic comment */
        if (line[i] == L'\'' && lang == LANG_BASIC) {
            while (i < lineLen) attrs[i++] = cComment;
            break;
        }

        /* Pascal comment */
        if (lang == LANG_PASCAL) {
            if (line[i] == L'{') {
                while (i < lineLen) {
                    attrs[i++] = cComment;
                    if (line[i-1] == L'}') break;
                }
                continue;
            }
            if (line[i] == L'(' && i + 1 < lineLen && line[i+1] == L'*') {
                attrs[i++] = cComment;
                attrs[i++] = cComment;
                while (i < lineLen) {
                    attrs[i++] = cComment;
                    if (i >= 2 && line[i-2] == L'*' && line[i-1] == L')') break;
                }
                continue;
            }
        }

        /* Preprocessor # */
        if (line[i] == L'#' && (lang == LANG_C || lang == LANG_CPP || lang == LANG_CSHARP || lang == LANG_OBJC)) {
            while (i < lineLen) {
                if (line[i] == L'/' && i + 1 < lineLen && line[i+1] == L'/') break;
                attrs[i++] = cPreproc;
            }
            continue;
        }

        /* Objective-C @directives */
        if (line[i] == L'@' && lang == LANG_OBJC && i + 1 < lineLen && iswalpha(line[i+1])) {
            while (i < lineLen && iswalnum(line[i])) {
                attrs[i++] = cKeyword;
            }
            continue;
        }

        /* Batch variables: %VAR%, !VAR! */
        if ((lang == LANG_BAT || lang == LANG_CMD) && (line[i] == L'%' || line[i] == L'!')) {
            wchar_t delim = line[i];
            attrs[i++] = cPreproc;
            while (i < lineLen && line[i] != delim && !iswspace(line[i])) {
                attrs[i++] = cPreproc;
            }
            if (i < lineLen && line[i] == delim) attrs[i++] = cPreproc;
            continue;
        }

        /* Shell variables: $VAR, ${VAR} */
        if (lang == LANG_SH && line[i] == L'$') {
            attrs[i++] = cPreproc;
            if (i < lineLen && line[i] == L'{') {
                while (i < lineLen && line[i] != L'}') attrs[i++] = cPreproc;
                if (i < lineLen) attrs[i++] = cPreproc;
            } else {
                while (i < lineLen && (iswalnum(line[i]) || line[i] == L'_')) attrs[i++] = cPreproc;
            }
            continue;
        }

        /* Strings: double quotes */
        if (line[i] == L'\"') {
            attrs[i++] = cString;
            while (i < lineLen) {
                if (line[i] == L'\\' && i + 1 < lineLen) {
                    attrs[i++] = cString;
                    attrs[i++] = cString;
                    continue;
                }
                attrs[i++] = cString;
                if (line[i-1] == L'\"') break;
            }
            continue;
        }

        /* Strings: single quotes */
        if (line[i] == L'\'') {
            attrs[i++] = cString;
            while (i < lineLen) {
                if (line[i] == L'\\' && i + 1 < lineLen) {
                    attrs[i++] = cString;
                    attrs[i++] = cString;
                    continue;
                }
                attrs[i++] = cString;
                if (line[i-1] == L'\'') break;
            }
            continue;
        }

        /* Go raw string `...` */
        if (lang == LANG_GO && line[i] == L'`') {
            attrs[i++] = cString;
            while (i < lineLen) {
                attrs[i++] = cString;
                if (line[i-1] == L'`') break;
            }
            continue;
        }

        /* Numbers */
        if (iswdigit(line[i]) || (line[i] == L'.' && i + 1 < lineLen && iswdigit(line[i+1]))) {
            if (line[i] == L'0' && i + 1 < lineLen && (line[i+1] == L'x' || line[i+1] == L'X' || line[i+1] == L'b' || line[i+1] == L'B')) {
                attrs[i++] = cNumber;
                attrs[i++] = cNumber;
                while (i < lineLen && (iswxdigit(line[i]) || line[i] == L'_' || iswalnum(line[i]))) {
                    attrs[i++] = cNumber;
                }
            } else {
                while (i < lineLen && (iswdigit(line[i]) || line[i] == L'.' || line[i] == L'_' ||
                                       line[i] == L'e' || line[i] == L'E' || line[i] == L'f' || line[i] == L'F' ||
                                       line[i] == L'u' || line[i] == L'U' || line[i] == L'l' || line[i] == L'L')) {
                    attrs[i++] = cNumber;
                }
            }
            continue;
        }

        /* Identifiers / Keywords */
        if (iswalpha(line[i]) || line[i] == L'_') {
            size_t wStart = i;
            wchar_t word[128] = {0};
            size_t wLen = 0;
            while (i < lineLen && (iswalnum(line[i]) || line[i] == L'_' ||
                  ((lang == LANG_COBOL || lang == LANG_BAT || lang == LANG_CMD) && line[i] == L'-'))) {
                if (wLen + 1 < _countof(word)) word[wLen++] = line[i];
                i++;
            }
            word[wLen] = L'\0';

            if ((lang == LANG_BAT || lang == LANG_CMD || lang == LANG_BASIC) && _wcsicmp(word, L"rem") == 0) {
                for (size_t k = wStart; k < lineLen; k++) attrs[k] = cComment;
                break;
            }

            if (IsSyntaxKeyword(lang, word)) {
                for (size_t k = wStart; k < i; k++) attrs[k] = cKeyword;
            }
            continue;
        }

        i++;
    }
}

int Builtin_Cedit(wchar_t *args) {
    wchar_t *cursor = args;
    wchar_t firstTok[MAX_PATH_LEN] = {0};
    if (!ReadTokenEx(&cursor, firstTok, _countof(firstTok), true)) {
        wprintf(L"Usage: cedit <file>  (or: cedit -w <file> <line...>, cedit -a <file> <line>)\n");
        return 1;
    }

    /* Scripting non-interactive write (-w) or append (-a) */
    if (_wcsicmp(firstTok, L"-w") == 0 || _wcsicmp(firstTok, L"-a") == 0) {
        bool appendMode = (_wcsicmp(firstTok, L"-a") == 0);
        wchar_t targetPath[MAX_PATH_LEN] = {0};
        if (!ReadPathToken(&cursor, targetPath, _countof(targetPath))) {
            wprintf(L"Usage: cedit %s <file> <line ...>\n", firstTok);
            return 1;
        }
        FILE *f = NULL;
        if (_wfopen_s(&f, targetPath, appendMode ? L"at, ccs=UTF-8" : L"wt, ccs=UTF-8") != 0 || !f) {
            wprintf(L"Could not open %s for writing.\n", targetPath);
            return 1;
        }
        wchar_t lineTok[MAX_CMD_LEN];
        bool wroteAny = false;
        while (ReadTokenEx(&cursor, lineTok, _countof(lineTok), true)) {
            fputws(lineTok, f);
            fputwc(L'\n', f);
            wroteAny = true;
        }
        if (!wroteAny) fputwc(L'\n', f);
        fclose(f);
        return 0;
    }

    wchar_t filePath[MAX_PATH_LEN] = {0};
    wcscpy_s(filePath, _countof(filePath), firstTok);
    SyntaxLang lang = DetectSyntaxLang(filePath);

    EditorLineArray *lineArr = EditorLineArrayCreate(256);
    if (!lineArr) return 1;

    FILE *inFile = NULL;
    if (_wfopen_s(&inFile, filePath, L"rt, ccs=UTF-8") == 0 && inFile) {
        wchar_t *lineBuf = NULL;
        size_t lineCap = 0;
        while (ReadWideLine(inFile, &lineBuf, &lineCap) > 0) {
            size_t l = wcslen(lineBuf);
            while (l > 0 && (lineBuf[l - 1] == L'\n' || lineBuf[l - 1] == L'\r')) lineBuf[--l] = L'\0';
            EditorLine *line = EditorLineCreate(l + 1);
            if (line) {
                EditorLineSet(line, lineBuf);
                if (!EditorLineArrayInsert(lineArr, lineArr->count, line)) EditorLineFree(line);
            }
        }
        free(lineBuf);
        fclose(inFile);
    }
    if (lineArr->count == 0) {
        EditorLine *blank = EditorLineCreate(64);
        if (!blank || !EditorLineArrayInsert(lineArr, 0, blank)) {
            EditorLineFree(blank);
            EditorLineArrayFree(lineArr);
            wprintf(L"cedit: out of memory\n");
            return 1;
        }
    }

    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO origCsbi;
    bool isConsole = (hOut != INVALID_HANDLE_VALUE && hOut != NULL && GetConsoleScreenBufferInfo(hOut, &origCsbi));
    bool openedConOut = false;
    if (!isConsole) {
        HANDLE hCon = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (hCon != INVALID_HANDLE_VALUE) {
            if (GetConsoleScreenBufferInfo(hCon, &origCsbi)) {
                hOut = hCon;
                isConsole = true;
                openedConOut = true;
            } else {
                CloseHandle(hCon);
            }
        }
    }

    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    DWORD inType = (hIn && hIn != INVALID_HANDLE_VALUE) ? GetFileType(hIn) : FILE_TYPE_UNKNOWN;
    bool isInputPiped = ((inType & ~FILE_TYPE_REMOTE) == FILE_TYPE_PIPE ||
                         (inType & ~FILE_TYPE_REMOTE) == FILE_TYPE_DISK);

    if (isInputPiped || !isConsole) {
        wchar_t *inLine = NULL;
        size_t inCap = 0;
        while (ReadWideLine(stdin, &inLine, &inCap) > 0) {
            size_t l = wcslen(inLine);
            while (l > 0 && (inLine[l - 1] == L'\n' || inLine[l - 1] == L'\r')) inLine[--l] = L'\0';
            if (wcscmp(inLine, L".") == 0) break;
            EditorLine *line = EditorLineCreate(l + 1);
            if (line) {
                EditorLineSet(line, inLine);
                if (!EditorLineArrayInsert(lineArr, lineArr->count, line)) EditorLineFree(line);
            }
        }
        free(inLine);
        bool ok = SaveCeditBuffer(filePath, lineArr->lines, lineArr->count);
        EditorLineArrayFree(lineArr);
        if (openedConOut) CloseHandle(hOut);
        return ok ? 0 : 1;
    }

    /* Use alternate screen buffer to eliminate coordinate drift from window scrolling */
    HANDLE hAltBuffer = CreateConsoleScreenBuffer(
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL,
        CONSOLE_TEXTMODE_BUFFER,
        NULL
    );
    if (hAltBuffer == INVALID_HANDLE_VALUE) {
        /* Fallback to original buffer if alt buffer creation fails */
        hAltBuffer = hOut;
    } else {
        SetConsoleActiveScreenBuffer(hAltBuffer);
    }

    /* Disable VT input to receive raw scancodes via _getwch */
    DWORD origInMode = 0;
    BOOL gotInMode = GetConsoleMode(hIn, &origInMode);
    if (gotInMode) {
        SetConsoleMode(hIn, origInMode & ~0x0200u /* ENABLE_VIRTUAL_TERMINAL_INPUT */);
    }

    CONSOLE_SCREEN_BUFFER_INFO csbi;
    GetConsoleScreenBufferInfo(hAltBuffer, &csbi);

    size_t curRow = 0, curCol = 0, topRow = 0, leftCol = 0;
    bool modified = false;
    bool confirmDiscard = false;
    wchar_t statusMsg[128] = L"Ctrl+S: Save | Ctrl+Q or ESC: Exit";

    while (1) {
        GetConsoleScreenBufferInfo(hAltBuffer, &csbi);
        SHORT winWidth = (SHORT)(csbi.srWindow.Right - csbi.srWindow.Left + 1);
        SHORT winHeight = (SHORT)(csbi.srWindow.Bottom - csbi.srWindow.Top + 1);
        if (winWidth < 20) winWidth = 80;
        if (winHeight < 6) winHeight = 25;
        size_t editRows = (size_t)(winHeight - 2);

        if (curRow < topRow) topRow = curRow;
        if (curRow >= topRow + editRows) topRow = curRow - editRows + 1;

        wchar_t rowBuf[512];
        DWORD written = 0;
        SHORT capWidth = (winWidth < (SHORT)_countof(rowBuf)) ? winWidth : (SHORT)(_countof(rowBuf) - 1);
        size_t availWidth = (capWidth > 7) ? (size_t)(capWidth - 7) : 1;
        if (curCol < leftCol) leftCol = curCol;
        if (curCol >= leftCol + availWidth) leftCol = curCol - availWidth + 1;

        /* Top header - always at row 0 of alt buffer */
        _snwprintf_s(rowBuf, _countof(rowBuf), _TRUNCATE, L" CEDIT - %s [%s]%s", filePath, GetSyntaxLangName(lang), modified ? L" [Modified]" : L"");
        size_t rlen = wcslen(rowBuf);
        while (rlen < (size_t)capWidth && rlen + 1 < _countof(rowBuf)) rowBuf[rlen++] = L' ';
        rowBuf[rlen] = L'\0';
        COORD cTop = { 0, 0 };
        WriteConsoleOutputCharacterW(hAltBuffer, rowBuf, (DWORD)capWidth, cTop, &written);
        FillConsoleOutputAttribute(hAltBuffer, BACKGROUND_BLUE | BACKGROUND_GREEN | BACKGROUND_RED, (DWORD)winWidth, cTop, &written);

        /* Lines - relative to row 1 of alt buffer */
        for (size_t r = 0; r < editRows; r++) {
            size_t docLine = topRow + r;
            COORD cLine = { 0, (SHORT)(1 + (SHORT)r) };
            WORD attrBuf[512];
            for (SHORT k = 0; k < capWidth; k++) attrBuf[k] = csbi.wAttributes;

            if (docLine < lineArr->count && lineArr->lines[docLine]) {
                /* Clamp formatted string to visible width with horizontal scroll offset */
                size_t dLen = lineArr->lines[docLine]->length;
                const wchar_t *visPtr = (leftCol < dLen) ? (lineArr->lines[docLine]->chars + leftCol) : L"";
                size_t availChars = (capWidth > 7) ? (size_t)(capWidth - 7) : 0;
                _snwprintf_s(rowBuf, _countof(rowBuf), _TRUNCATE, L"%4zu | %.*s",
                             docLine + 1, (int)availChars, visPtr);
                /* Gutter color */
                for (size_t k = 0; k < 7 && k < (size_t)capWidth; k++) {
                    attrBuf[k] = (FOREGROUND_INTENSITY) | (csbi.wAttributes & (BACKGROUND_BLUE | BACKGROUND_GREEN | BACKGROUND_RED | BACKGROUND_INTENSITY));
                }
                /* Syntax highlight code - highlight up to leftCol + availChars (clamped to CEDIT_LINE_CAP) */
                size_t renderLen = (dLen > leftCol + availChars) ? (leftCol + availChars) : dLen;
                if (renderLen > CEDIT_LINE_CAP) renderLen = CEDIT_LINE_CAP;
                WORD synAttrs[CEDIT_LINE_CAP];
                HighlightSyntaxLine(lang, lineArr->lines[docLine]->chars, renderLen, synAttrs, csbi.wAttributes);
                for (size_t k = 0; (leftCol + k) < renderLen && (7 + k) < (size_t)capWidth; k++) {
                    attrBuf[7 + k] = synAttrs[leftCol + k];
                }
            } else {
                wcscpy_s(rowBuf, _countof(rowBuf), L"   ~ |");
                for (size_t k = 0; k < 6 && k < (size_t)capWidth; k++) {
                    attrBuf[k] = (FOREGROUND_INTENSITY) | (csbi.wAttributes & (BACKGROUND_BLUE | BACKGROUND_GREEN | BACKGROUND_RED | BACKGROUND_INTENSITY));
                }
            }
            size_t l = wcslen(rowBuf);
            while (l < (size_t)winWidth && l + 1 < _countof(rowBuf)) rowBuf[l++] = L' ';
            rowBuf[l] = L'\0';
            WriteConsoleOutputCharacterW(hAltBuffer, rowBuf, (DWORD)capWidth, cLine, &written);
            WriteConsoleOutputAttribute(hAltBuffer, attrBuf, (DWORD)capWidth, cLine, &written);
        }

        /* Status bar - at bottom row of alt buffer */
        _snwprintf_s(rowBuf, _countof(rowBuf), _TRUNCATE, L" Ln %zu/%zu, Col %zu | %s | %s",
                     curRow + 1, lineArr->count, curCol + 1, GetSyntaxLangName(lang), statusMsg);
        rlen = wcslen(rowBuf);
        while (rlen < (size_t)capWidth && rlen + 1 < _countof(rowBuf)) rowBuf[rlen++] = L' ';
        rowBuf[rlen] = L'\0';
        COORD cBot = { 0, (SHORT)(winHeight - 1) };
        WriteConsoleOutputCharacterW(hAltBuffer, rowBuf, (DWORD)capWidth, cBot, &written);
        FillConsoleOutputAttribute(hAltBuffer, BACKGROUND_BLUE | BACKGROUND_GREEN | BACKGROUND_RED, (DWORD)winWidth, cBot, &written);

        SHORT screenX = (SHORT)(7 + (curCol - leftCol));
        if (screenX >= capWidth) screenX = (SHORT)(capWidth - 1);
        COORD cCur = { screenX, (SHORT)(1 + (SHORT)(curRow - topRow)) };
        SetConsoleCursorPosition(hAltBuffer, cCur);


        wint_t ch = _getwch();
        int ext = -1;

        /* Parse VT escape sequences (ESC [ x) for ConPTY/Windows Terminal */
        if (ch == 0x1B) {
            if (_kbhit()) {
                wint_t s1 = _getwch();
                if (s1 == L'[' || s1 == L'O') {
                    wint_t s2 = _getwch();
                    switch (s2) {
                        case L'A': ext = 72; break; /* Up */
                        case L'B': ext = 80; break; /* Down */
                        case L'C': ext = 77; break; /* Right */
                        case L'D': ext = 75; break; /* Left */
                        case L'H': ext = 71; break; /* Home */
                        case L'F': ext = 79; break; /* End */
                        case L'3': /* Delete: ESC [ 3 ~ */
                            if (_kbhit()) (void)_getwch(); /* consume ~ */
                            ext = 83;
                            break;
                        default:
                            ext = -1; /* Unknown sequence, treat as ESC */
                            break;
                    }
                }
            }
            if (ext == -1) {
                /* Lone ESC or unknown sequence: treat as ESC keypress */
                ch = 27;
            } else {
                ch = 0; /* Mark as extended key */
            }
        }

        if (ch == 19) { /* Ctrl+S */
            if (SaveCeditBuffer(filePath, lineArr->lines, lineArr->count)) {
                modified = false;
                swprintf_s(statusMsg, _countof(statusMsg), L"Saved %zu line(s) to %s", lineArr->count, filePath);
            } else {
                wcscpy_s(statusMsg, _countof(statusMsg), L"Error: Could not save file!");
            }
            continue;
        }
        if (ch == 17 || ch == 27) { /* Ctrl+Q or ESC */
            if (modified && !confirmDiscard) {
                wcscpy_s(statusMsg, _countof(statusMsg), L"Unsaved changes! Press Ctrl+Q/ESC again to discard, or Ctrl+S to save.");
                confirmDiscard = true;
                continue;
            }
            break;
        }
        confirmDiscard = false;
        if (ch == 6) { /* Ctrl+F: In-file find */
            size_t fLen = 0;
            wchar_t findTerm[128] = {0};
            while (1) {
                _snwprintf_s(rowBuf, _countof(rowBuf), _TRUNCATE, L" Find: %s_", findTerm);
                rlen = wcslen(rowBuf);
                while (rlen < (size_t)capWidth && rlen + 1 < _countof(rowBuf)) rowBuf[rlen++] = L' ';
                rowBuf[rlen] = L'\0';
                WriteConsoleOutputCharacterW(hAltBuffer, rowBuf, (DWORD)capWidth, cBot, &written);
                FillConsoleOutputAttribute(hAltBuffer, BACKGROUND_BLUE | BACKGROUND_GREEN | BACKGROUND_RED, (DWORD)winWidth, cBot, &written);
                wint_t fKey = _getwch();
                if (fKey == 27 || fKey == 3) { /* Esc or Ctrl+C */
                    swprintf_s(statusMsg, _countof(statusMsg), L"Find cancelled");
                    break;
                }
                if (fKey == L'\r' || fKey == L'\n') {
                    if (fLen > 0) {
                        bool found = false;
                        for (size_t i = 0; i < lineArr->count; i++) {
                            size_t checkRow = (curRow + 1 + i) % lineArr->count;
                            const wchar_t *match = CaseInsensitiveSubStr(lineArr->lines[checkRow]->chars, findTerm);
                            if (match) {
                                curRow = checkRow;
                                curCol = (size_t)(match - lineArr->lines[checkRow]->chars);
                                swprintf_s(statusMsg, _countof(statusMsg), L"Found '%s' at line %zu, col %zu", findTerm, curRow + 1, curCol + 1);
                                found = true;
                                break;
                            }
                        }
                        if (!found) {
                            swprintf_s(statusMsg, _countof(statusMsg), L"Pattern '%s' not found", findTerm);
                        }
                    }
                    break;
                }
                if (fKey == L'\b' || fKey == 127) {
                    if (fLen > 0) findTerm[--fLen] = L'\0';
                    continue;
                }
                if (iswprint(fKey) && fLen + 1 < _countof(findTerm)) {
                    findTerm[fLen++] = (wchar_t)fKey;
                    findTerm[fLen] = L'\0';
                }
            }
            continue;
        }
        if (ch == 0 || ch == 0xE0) {
            if (ext == -1) ext = _getwch(); /* Classic scancode path */
            if (ext == 72) { /* Up */
                if (curRow > 0) curRow--;
                size_t l = lineArr->lines[curRow]->length;
                if (curCol > l) curCol = l;
            } else if (ext == 80) { /* Down */
                if (curRow + 1 < lineArr->count) curRow++;
                size_t l = lineArr->lines[curRow]->length;
                if (curCol > l) curCol = l;
            } else if (ext == 75) { /* Left */
                if (curCol > 0) curCol--;
                else if (curRow > 0) {
                    curRow--;
                    curCol = lineArr->lines[curRow]->length;
                }
            } else if (ext == 77) { /* Right */
                size_t l = lineArr->lines[curRow]->length;
                if (curCol < l) curCol++;
                else if (curRow + 1 < lineArr->count) {
                    curRow++;
                    curCol = 0;
                }
            } else if (ext == 83) { /* Delete */
                if (curCol < lineArr->lines[curRow]->length) {
                    EditorLineDeleteChar(lineArr->lines[curRow], curCol);
                    modified = true;
                }
            }
            continue;
        }
        if (ch == L'\r' || ch == L'\n') {
            EditorLine *newLine = EditorLineCreate(64);
            if (newLine) {
                size_t l = lineArr->lines[curRow]->length;
                if (curCol < l) {
                    EditorLineSet(newLine, &lineArr->lines[curRow]->chars[curCol]);
                    lineArr->lines[curRow]->chars[curCol] = L'\0';
                    lineArr->lines[curRow]->length = curCol;
                }
                if (EditorLineArrayInsert(lineArr, curRow + 1, newLine)) {
                    curRow++;
                    curCol = 0;
                    modified = true;
                } else {
                    EditorLineFree(newLine);
                }
            }
            continue;
        }
        if (ch == L'\b' || ch == 127) {
            if (curCol > 0) {
                EditorLineDeleteChar(lineArr->lines[curRow], curCol - 1);
                curCol--;
                modified = true;
            } else if (curRow > 0) {
                size_t prevLen = lineArr->lines[curRow - 1]->length;
                size_t curLen = lineArr->lines[curRow]->length;
                if (EditorLineEnsureCapacity(lineArr->lines[curRow - 1], prevLen + curLen + 1)) {
                    EditorLineAppend(lineArr->lines[curRow - 1], lineArr->lines[curRow]->chars, curLen);
                    EditorLineArrayDelete(lineArr, curRow);
                    curRow--;
                    curCol = prevLen;
                    modified = true;
                }
            }
            continue;
        }
        if (iswprint(ch)) {
            if (EditorLineInsertChar(lineArr->lines[curRow], curCol, (wchar_t)ch)) {
                curCol++;
                modified = true;
            }
        }
    }

    /* Restore original screen buffer and input mode */
    if (hAltBuffer != hOut) {
        SetConsoleActiveScreenBuffer(hOut);
        CloseHandle(hAltBuffer);
    }
    if (gotInMode) {
        SetConsoleMode(hIn, origInMode);
    }

    /* Restore cursor position and original text attributes */
    SetConsoleCursorPosition(hOut, origCsbi.dwCursorPosition);
    SetConsoleTextAttribute(hOut, origCsbi.wAttributes);

    if (openedConOut) CloseHandle(hOut);

    EditorLineArrayFree(lineArr);
    CmdcInitConsole();
    return 0;
}

/* ========================================================================= */
/* COMMAND HISTORY SERVICES                                                  */
/* ========================================================================= */

void HistoryCleanup(void) {
    for (size_t i = 0; i < HISTORY_SIZE; i++) {
        free(g_CommandHistory[i]);
        g_CommandHistory[i] = NULL;
    }
    g_HistoryStart = 0;
    g_HistoryCount = 0;
}

void AddHistoryEntry(const wchar_t *cmd) {
    if (!cmd || !*cmd) return;
    if (g_HistoryCount > 0) {
        size_t lastSlot = (g_HistoryStart + g_HistoryCount - 1) % HISTORY_SIZE;
        if (g_CommandHistory[lastSlot] && wcscmp(g_CommandHistory[lastSlot], cmd) == 0) return;
    }
    wchar_t *copy = _wcsdup(cmd);
    if (!copy) return;
    if (g_HistoryCount < HISTORY_SIZE) {
        size_t slot = (g_HistoryStart + g_HistoryCount) % HISTORY_SIZE;
        free(g_CommandHistory[slot]);
        g_CommandHistory[slot] = copy;
        g_HistoryCount++;
    } else {
        free(g_CommandHistory[g_HistoryStart]);
        g_CommandHistory[g_HistoryStart] = copy;
        g_HistoryStart = (g_HistoryStart + 1) % HISTORY_SIZE;
    }
}

void LoadHistoryFile(void) {
    wchar_t path[MAX_PATH_LEN];
    wchar_t userProfile[MAX_PATH_LEN];
    if (!GetEnvironmentVariableW(L"USERPROFILE", userProfile, _countof(userProfile))) return;
    swprintf_s(path, _countof(path), L"%s\\.cmdc_history", userProfile);

    FILE *f = NULL;
    if (_wfopen_s(&f, path, L"rt, ccs=UTF-8") != 0 || !f) return;
    wchar_t line[MAX_CMD_LEN];
    while (fgetws(line, MAX_CMD_LEN, f)) {
        size_t l = wcslen(line);
        while (l > 0 && (line[l - 1] == L'\n' || line[l - 1] == L'\r')) line[--l] = L'\0';
        if (l > 0) AddHistoryEntry(line);
    }
    fclose(f);
}

static bool IsSensitiveHistoryLine(const wchar_t *cmd, wchar_t *outMasked, size_t maxLen) {
    if (!cmd || !*cmd) return false;
    wcscpy_s(outMasked, maxLen, cmd);

    const wchar_t *prefix = NULL;
    if (_wcsnicmp(cmd, L"set ", 4) == 0) prefix = cmd + 4;
    else if (_wcsnicmp(cmd, L"export ", 7) == 0) prefix = cmd + 7;

    if (prefix) {
        const wchar_t *eq = wcschr(prefix, L'=');
        if (eq) {
            wchar_t varName[128] = {0};
            size_t vLen = (size_t)(eq - prefix);
            if (vLen >= _countof(varName)) vLen = _countof(varName) - 1;
            wcsncpy_s(varName, _countof(varName), prefix, vLen);
            if (CaseInsensitiveSubStr(varName, L"PASS") ||
                CaseInsensitiveSubStr(varName, L"TOKEN") ||
                CaseInsensitiveSubStr(varName, L"SECRET") ||
                CaseInsensitiveSubStr(varName, L"APIKEY") ||
                CaseInsensitiveSubStr(varName, L"API_KEY") ||
                CaseInsensitiveSubStr(varName, L"AUTH")) {
                size_t pfxLen = (size_t)(eq - cmd) + 1;
                if (pfxLen + 4 < maxLen) {
                    wcsncpy_s(outMasked, maxLen, cmd, pfxLen);
                    outMasked[pfxLen] = L'\0';
                    wcscat_s(outMasked, maxLen, L"***");
                    return true;
                }
            }
        }
    }
    return false;
}

void SaveHistoryFile(void) {
    wchar_t path[MAX_PATH_LEN];
    wchar_t userProfile[MAX_PATH_LEN];
    if (!GetEnvironmentVariableW(L"USERPROFILE", userProfile, _countof(userProfile))) return;
    swprintf_s(path, _countof(path), L"%s\\.cmdc_history", userProfile);

    FILE *f = NULL;
    if (_wfopen_s(&f, path, L"wt, ccs=UTF-8") != 0 || !f) return;
    for (size_t i = 0; i < g_HistoryCount; i++) {
        size_t slot = (g_HistoryStart + i) % HISTORY_SIZE;
        if (!g_CommandHistory[slot]) continue;
        wchar_t masked[MAX_CMD_LEN];
        if (IsSensitiveHistoryLine(g_CommandHistory[slot], masked, _countof(masked))) {
            fputws(masked, f);
        } else {
            fputws(g_CommandHistory[slot], f);
        }
        fputwc(L'\n', f);
    }
    fclose(f);
}

int Builtin_History(wchar_t *args) {
    if (args) {
        wchar_t *trimmed = TrimWhitespace(args);
        if (_wcsicmp(trimmed, L"-c") == 0 || _wcsicmp(trimmed, L"/c") == 0) {
            HistoryCleanup();
            SaveHistoryFile();
            wprintf(L"Command history cleared.\n");
            return 0;
        }
        if (_wcsnicmp(trimmed, L"-d ", 3) == 0 || _wcsnicmp(trimmed, L"/d ", 3) == 0) {
            long long entryNum = 0;
            if (ParseSignedInteger(TrimWhitespace(trimmed + 3), &entryNum) && entryNum >= 1 && (size_t)entryNum <= g_HistoryCount) {
                size_t delIdx = (size_t)entryNum - 1;
                size_t delSlot = (g_HistoryStart + delIdx) % HISTORY_SIZE;
                free(g_CommandHistory[delSlot]);
                for (size_t i = delIdx; i + 1 < g_HistoryCount; i++) {
                    size_t s1 = (g_HistoryStart + i) % HISTORY_SIZE;
                    size_t s2 = (g_HistoryStart + i + 1) % HISTORY_SIZE;
                    g_CommandHistory[s1] = g_CommandHistory[s2];
                }
                size_t lastSlot = (g_HistoryStart + g_HistoryCount - 1) % HISTORY_SIZE;
                g_CommandHistory[lastSlot] = NULL;
                g_HistoryCount--;
                SaveHistoryFile();
                return 0;
            } else {
                wprintf(L"Invalid history entry number.\n");
                return 1;
            }
        }
        long long n = 0;
        if (ParseSignedInteger(trimmed, &n) && n > 0) {
            size_t start = (g_HistoryCount > (size_t)n) ? (g_HistoryCount - (size_t)n) : 0;
            for (size_t i = start; i < g_HistoryCount; i++) {
                size_t slot = (g_HistoryStart + i) % HISTORY_SIZE;
                if (g_CommandHistory[slot]) {
                    wprintf(L"%5zu  %s\n", i + 1, g_CommandHistory[slot]);
                }
            }
            return 0;
        }
    }

    for (size_t i = 0; i < g_HistoryCount; i++) {
        size_t slot = (g_HistoryStart + i) % HISTORY_SIZE;
        if (g_CommandHistory[slot]) {
            wprintf(L"%5zu  %s\n", i + 1, g_CommandHistory[slot]);
        }
    }
    return 0;
}

/* ========================================================================= */
/* SHELL PROMPT RENDERING                                                    */
/* ========================================================================= */

static bool GetGitBranch(wchar_t *outBranch, size_t maxLen) {
    if (!outBranch || maxLen == 0) return false;
    outBranch[0] = L'\0';

    wchar_t dir[MAX_PATH_LEN];
    if (!GetCurrentDirectoryW(MAX_PATH_LEN, dir)) return false;

    while (dir[0]) {
        wchar_t gitPath[MAX_PATH_LEN];
        if (swprintf_s(gitPath, _countof(gitPath), L"%s\\.git", dir) > 0) {
            DWORD attr = GetFileAttributesW(gitPath);
            if (attr != INVALID_FILE_ATTRIBUTES) {
                wchar_t headPath[MAX_PATH_LEN];
                if (attr & FILE_ATTRIBUTE_DIRECTORY) {
                    swprintf_s(headPath, _countof(headPath), L"%s\\HEAD", gitPath);
                } else {
                    /* .git is a file (e.g. worktree or submodule pointing to gitdir: <path>) */
                    HANDLE hFile = CreateFileW(gitPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                    if (hFile == INVALID_HANDLE_VALUE) return false;
                    char buf[512] = {0};
                    DWORD bytesRead = 0;
                    ReadFile(hFile, buf, sizeof(buf) - 1, &bytesRead, NULL);
                    CloseHandle(hFile);
                    char *gd = strstr(buf, "gitdir:");
                    if (!gd) return false;
                    gd += 7;
                    while (*gd == ' ' || *gd == '\t') gd++;
                    char *end = gd;
                    while (*end && *end != '\r' && *end != '\n') end++;
                    *end = '\0';
                    wchar_t wgd[MAX_PATH_LEN] = {0};
                    if (MultiByteToWideChar(CP_UTF8, 0, gd, -1, wgd, _countof(wgd)) <= 0) return false;
                    if (wgd[1] == L':' || (wgd[0] == L'\\' && wgd[1] == L'\\')) {
                        swprintf_s(headPath, _countof(headPath), L"%s\\HEAD", wgd);
                    } else {
                        swprintf_s(headPath, _countof(headPath), L"%s\\%s\\HEAD", dir, wgd);
                    }
                }

                HANDLE hHead = CreateFileW(headPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                if (hHead == INVALID_HANDLE_VALUE) return false;
                char hbuf[512] = {0};
                DWORD hBytes = 0;
                ReadFile(hHead, hbuf, sizeof(hbuf) - 1, &hBytes, NULL);
                CloseHandle(hHead);

                while (hBytes > 0 && (hbuf[hBytes - 1] == '\r' || hbuf[hBytes - 1] == '\n' || hbuf[hBytes - 1] == ' ')) {
                    hbuf[--hBytes] = '\0';
                }

                const char *refPrefix = "ref: refs/heads/";
                if (strncmp(hbuf, refPrefix, strlen(refPrefix)) == 0) {
                    const char *bname = hbuf + strlen(refPrefix);
                    MultiByteToWideChar(CP_UTF8, 0, bname, -1, outBranch, (int)maxLen);
                    return true;
                } else if (hBytes >= 7) {
                    /* Detached HEAD, show short commit hash */
                    hbuf[7] = '\0';
                    MultiByteToWideChar(CP_UTF8, 0, hbuf, -1, outBranch, (int)maxLen);
                    return true;
                }
                return false;
            }
        }

        /* Walk to parent directory */
        wchar_t *lastSlash = wcsrchr(dir, L'\\');
        if (!lastSlash) break;
        if (lastSlash == dir + 2 && dir[1] == L':') {
            dir[3] = L'\0';
            break;
        } else if (lastSlash == dir) {
            dir[1] = L'\0';
            break;
        } else {
            *lastSlash = L'\0';
        }
    }
    return false;
}

void RenderShellPrompt(void) {
    wchar_t pVal[512] = {0};
    DWORD len = GetEnvironmentVariableW(L"PROMPT", pVal, _countof(pVal));
    if (len == 0 || !pVal[0]) wcscpy_s(pVal, _countof(pVal), L"$P$G");

    for (size_t i = 0; pVal[i]; i++) {
        if (pVal[i] == L'$' && pVal[i + 1]) {
            i++;
            wchar_t code = pVal[i];
            switch (code) {
                case L'P':
                case L'p': {
                    wchar_t cur[MAX_PATH_LEN] = {0};
                    GetCurrentDirectoryW(MAX_PATH_LEN, cur);
                    CmdcWriteConsoleAnsi(cur);
                    break;
                }
                case L'G':
                case L'g': CmdcWriteConsoleAnsi(L">"); break;
                case L'L':
                case L'l': CmdcWriteConsoleAnsi(L"<"); break;
                case L'B':
                case L'b': CmdcWriteConsoleAnsi(L"|"); break;
                case L'A':
                case L'a': CmdcWriteConsoleAnsi(L"&"); break;
                case L'E':
                case L'e': CmdcWriteConsoleAnsi(L"\x1b"); break;
                case L'Q':
                case L'q': CmdcWriteConsoleAnsi(L"="); break;
                case L'H':
                case L'h': CmdcWriteConsoleAnsi(L"\b"); break;
                case L'_': CmdcWriteConsoleAnsi(L"\n"); break;
                case L'$': CmdcWriteConsoleAnsi(L"$"); break;
                case L'K':
                case L'k': {
                    wchar_t branch[128] = {0};
                    if (GetGitBranch(branch, _countof(branch))) {
                        CmdcWriteConsoleAnsi(L" (");
                        CmdcWriteConsoleAnsi(branch);
                        CmdcWriteConsoleAnsi(L")");
                    }
                    break;
                }
                case L'*': {
                    wchar_t branch[128] = {0};
                    if (GetGitBranch(branch, _countof(branch))) {
                        CmdcWriteConsoleAnsi(branch);
                    }
                    break;
                }
                case L'D':
                case L'd': {
                    SYSTEMTIME st;
                    GetLocalTime(&st);
                    wchar_t dbuf[64];
                    swprintf_s(dbuf, _countof(dbuf), L"%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
                    CmdcWriteConsoleAnsi(dbuf);
                    break;
                }
                case L'T':
                case L't': {
                    SYSTEMTIME st;
                    GetLocalTime(&st);
                    wchar_t tbuf[64];
                    swprintf_s(tbuf, _countof(tbuf), L"%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
                    CmdcWriteConsoleAnsi(tbuf);
                    break;
                }
                case L'V':
                case L'v': CmdcWriteConsoleAnsi(L"CommandCore " CMDC_VERSION); break;
                default:
                    putwchar(L'$');
                    putwchar(code);
                    break;
            }
        } else {
            wchar_t single[2] = { pVal[i], L'\0' };
            CmdcWriteConsoleAnsi(single);
        }
    }
}

/* ========================================================================= */
/* EXTENDED TAB COMPLETION ENGINE                                            */
/* ========================================================================= */

static wchar_t s_tabMatches[128][MAX_PATH_LEN];
static size_t s_tabMatchCount = 0;
static size_t s_tabTokStart = 0;
static size_t s_tabLastLen = 0;

static int CompareTabMatches(const void *a, const void *b) {
    const wchar_t *sa = (const wchar_t *)a;
    const wchar_t *sb = (const wchar_t *)b;
    size_t la = wcslen(sa);
    size_t lb = wcslen(sb);
    bool aIsDir = (la > 0 && (sa[la - 1] == L'\\' || sa[la - 1] == L'/' || (la > 1 && sa[la - 1] == L'"' && (sa[la - 2] == L'\\' || sa[la - 2] == L'/'))));
    bool bIsDir = (lb > 0 && (sb[lb - 1] == L'\\' || sb[lb - 1] == L'/' || (lb > 1 && sb[lb - 1] == L'"' && (sb[lb - 2] == L'\\' || sb[lb - 2] == L'/'))));
    if (aIsDir != bIsDir) return aIsDir ? -1 : 1;
    return _wcsicmp(sa, sb);
}

bool CmdcTabComplete(wchar_t *buffer, size_t *pLen, size_t maxLen, size_t *pTabCycleIndex) {
    if (*pTabCycleIndex == 0) {
        size_t len = *pLen;

        /* Find argument start taking quotes into account */
        size_t tokStart = 0;
        bool inQuotes = false;
        for (size_t i = 0; i < len; i++) {
            if (buffer[i] == L'"') {
                inQuotes = !inQuotes;
                if (inQuotes) tokStart = i;
            } else if ((buffer[i] == L' ' || buffer[i] == L'\t') && !inQuotes) {
                tokStart = i + 1;
            }
        }

        size_t prefLen = len - tokStart;
        if (tokStart == 0 && prefLen == 0) return false;
        if (prefLen >= MAX_PATH_LEN - 2) return false;

        bool hasLeadingQuote = (prefLen > 0 && buffer[tokStart] == L'"');
        wchar_t prefix[MAX_PATH_LEN] = {0};
        if (hasLeadingQuote) {
            if (prefLen > 1) {
                wcsncpy_s(prefix, MAX_PATH_LEN, &buffer[tokStart + 1], prefLen - 1);
            }
        } else if (prefLen > 0) {
            wcsncpy_s(prefix, MAX_PATH_LEN, &buffer[tokStart], prefLen);
        }

        s_tabMatchCount = 0;
        s_tabTokStart = tokStart;

        bool hasPathSep = (wcschr(prefix, L'\\') != NULL || wcschr(prefix, L'/') != NULL);
        /* Mode 1: Environment Variables (%VAR% or $VAR) without path separator */
        if (!hasPathSep && (prefix[0] == L'%' || prefix[0] == L'$')) {
            bool isPercent = (prefix[0] == L'%');
            const wchar_t *searchVar = isPercent ? (prefix + 1) : (prefix[1] == L'{' ? prefix + 2 : prefix + 1);
            size_t svLen = wcslen(searchVar);

            LPWCH envBlock = GetEnvironmentStringsW();
            if (envBlock) {
                LPWCH p = envBlock;
                while (*p && s_tabMatchCount < _countof(s_tabMatches)) {
                    if (*p != L'=') {
                        wchar_t varName[256] = {0};
                        size_t vi = 0;
                        while (p[vi] && p[vi] != L'=' && vi < 255) {
                            varName[vi] = p[vi];
                            vi++;
                        }
                        varName[vi] = L'\0';
                        if (_wcsnicmp(varName, searchVar, svLen) == 0) {
                            if (isPercent) {
                                swprintf_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, L"%%%s%%", varName);
                            } else if (prefix[1] == L'{') {
                                swprintf_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, L"${%s}", varName);
                            } else {
                                swprintf_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, L"$%s", varName);
                            }
                        }
                    }
                    while (*p) p++;
                    p++;
                }
                FreeEnvironmentStringsW(envBlock);
            }
        }

        /* Mode 2: Command Verbs & Aliases (at start of line or after command separators) */
        if (s_tabMatchCount == 0 && prefLen > 0 &&
            (tokStart == 0 || buffer[tokStart - 1] == L'|' || buffer[tokStart - 1] == L'&' || buffer[tokStart - 1] == L';')) {
            /* Check built-in verbs */
            for (size_t i = 0; i < g_AllBuiltinVerbsCount && s_tabMatchCount < _countof(s_tabMatches); i++) {
                if (_wcsnicmp(g_AllBuiltinVerbs[i], prefix, prefLen) == 0) {
                    wcscpy_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, g_AllBuiltinVerbs[i]);
                }
            }
            /* Check aliases */
            for (size_t i = 0; i < _countof(g_Aliases) && s_tabMatchCount < _countof(s_tabMatches); i++) {
                if (g_Aliases[i].used && _wcsnicmp(g_Aliases[i].name, prefix, prefLen) == 0) {
                    wcscpy_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, g_Aliases[i].name);
                }
            }
        }

        /* Mode 2b: Switch / Flag Completion for built-in verbs (e.g. xdir, xdel) */
        if (s_tabMatchCount == 0 && prefLen > 0 && (prefix[0] == L'/' || prefix[0] == L'-')) {
            size_t segStart = 0;
            for (size_t i = 0; i < tokStart; i++) {
                if (buffer[i] == L'|' || buffer[i] == L'&' || buffer[i] == L';') {
                    segStart = i + 1;
                }
            }
            while (segStart < tokStart && (buffer[segStart] == L' ' || buffer[segStart] == L'\t')) segStart++;
            wchar_t cmdVerb[64] = {0};
            size_t cvLen = 0;
            while (segStart + cvLen < tokStart && buffer[segStart + cvLen] != L' ' && buffer[segStart + cvLen] != L'\t' && cvLen < 63) {
                cmdVerb[cvLen] = buffer[segStart + cvLen];
                cvLen++;
            }
            cmdVerb[cvLen] = L'\0';

            if (_wcsicmp(cmdVerb, L"xdir") == 0) {
                static const wchar_t *s_xdirFlags[] = {
                    L"/s", L"/t", L"/b", L"/a", L"/a:d", L"/a:-d", L"/a:r", L"/a:-r",
                    L"/o:n", L"/o:s", L"/o:e", L"/o:d", L"/o:w", L"/o:g", L"/ix", L"/iw",
                    L"/h", L"/p", L"/exclude:", L"/older:", L"/newer:", L"/before:", L"/after:",
                    L"--json", L"--csv", L"--help",
                    L"-s", L"-t", L"-b", L"-a", L"-o", L"-ix", L"-iw", L"-h", L"-p", L"-x"
                };
                for (size_t i = 0; i < _countof(s_xdirFlags) && s_tabMatchCount < _countof(s_tabMatches); i++) {
                    if (_wcsnicmp(s_xdirFlags[i], prefix, prefLen) == 0) {
                        wcscpy_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, s_xdirFlags[i]);
                    }
                }
            } else if (_wcsicmp(cmdVerb, L"xdel") == 0) {
                static const wchar_t *s_xdelFlags[] = {
                    L"/s", L"/p", L"/r", L"/d", L"/o", L"/o:3", L"/o:dod",
                    L"/n", L"/y", L"/confirm", L"/c", L"/dryrun", L"/whatif", L"/t", L"/recycle",
                    L"/exclude:", L"/older:", L"/newer:", L"/before:", L"/after:",
                    L"--help", L"--confirm", L"--dry-run", L"--what-if", L"--trash",
                    L"-s", L"-p", L"-r", L"-d", L"-o", L"-n", L"-y", L"-x", L"-c", L"-t"
                };
                for (size_t i = 0; i < _countof(s_xdelFlags) && s_tabMatchCount < _countof(s_tabMatches); i++) {
                    if (_wcsnicmp(s_xdelFlags[i], prefix, prefLen) == 0) {
                        wcscpy_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, s_xdelFlags[i]);
                    }
                }
            } else if (_wcsicmp(cmdVerb, L"del") == 0 || _wcsicmp(cmdVerb, L"erase") == 0 || _wcsicmp(cmdVerb, L"rm") == 0) {
                static const wchar_t *s_delFlags[] = {
                    L"/s", L"/f", L"/q", L"/p", L"/y", L"/confirm", L"/c", L"/dryrun", L"/whatif", L"/recycle",
                    L"--confirm", L"--dry-run", L"--what-if", L"--trash",
                    L"-r", L"-f", L"-rf", L"-i", L"-q", L"-y"
                };
                for (size_t i = 0; i < _countof(s_delFlags) && s_tabMatchCount < _countof(s_tabMatches); i++) {
                    if (_wcsnicmp(s_delFlags[i], prefix, prefLen) == 0) {
                        wcscpy_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, s_delFlags[i]);
                    }
                }
            } else if (_wcsicmp(cmdVerb, L"rd") == 0 || _wcsicmp(cmdVerb, L"rmdir") == 0) {
                static const wchar_t *s_rdFlags[] = {
                    L"/s", L"/q", L"/y", L"/confirm", L"/c", L"/p", L"/dryrun", L"/whatif",
                    L"--confirm", L"--dry-run", L"--what-if",
                    L"-r", L"-rf", L"-q", L"-y", L"-i"
                };
                for (size_t i = 0; i < _countof(s_rdFlags) && s_tabMatchCount < _countof(s_tabMatches); i++) {
                    if (_wcsnicmp(s_rdFlags[i], prefix, prefLen) == 0) {
                        wcscpy_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, s_rdFlags[i]);
                    }
                }
            } else if (_wcsicmp(cmdVerb, L"deltree") == 0) {
                static const wchar_t *s_dtFlags[] = {
                    L"/y", L"/confirm", L"/c", L"/p", L"/dryrun", L"/whatif",
                    L"--confirm", L"--dry-run", L"--what-if", L"-y"
                };
                for (size_t i = 0; i < _countof(s_dtFlags) && s_tabMatchCount < _countof(s_tabMatches); i++) {
                    if (_wcsnicmp(s_dtFlags[i], prefix, prefLen) == 0) {
                        wcscpy_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, s_dtFlags[i]);
                    }
                }
            } else if (_wcsicmp(cmdVerb, L"delq") == 0 || _wcsicmp(cmdVerb, L"eraq") == 0) {
                static const wchar_t *s_dqFlags[] = {
                    L"/s", L"/dryrun", L"/whatif", L"--dry-run", L"--what-if", L"--help", L"-s", L"-h"
                };
                for (size_t i = 0; i < _countof(s_dqFlags) && s_tabMatchCount < _countof(s_tabMatches); i++) {
                    if (_wcsnicmp(s_dqFlags[i], prefix, prefLen) == 0) {
                        wcscpy_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, s_dqFlags[i]);
                    }
                }
            } else if (_wcsicmp(cmdVerb, L"robocopy") == 0) {
                static const wchar_t *s_rcFlags[] = {
                    L"/s", L"/e", L"/mir", L"/purge", L"/l", L"/confirm", L"/c", L"/dryrun", L"/whatif",
                    L"--confirm", L"--dry-run", L"--what-if", L"-s", L"-e", L"-mir", L"-purge", L"-l"
                };
                for (size_t i = 0; i < _countof(s_rcFlags) && s_tabMatchCount < _countof(s_tabMatches); i++) {
                    if (_wcsnicmp(s_rcFlags[i], prefix, prefLen) == 0) {
                        wcscpy_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, s_rcFlags[i]);
                    }
                }
            } else if (_wcsicmp(cmdVerb, L"filesync") == 0) {
                static const wchar_t *s_fsFlags[] = {
                    L"/s", L"/r", L"/u", L"/c", L"/d", L"/n", L"/p", L"/b", L"/v", L"/q", L"/x:",
                    L"/confirm", L"/dryrun", L"/whatif", L"/progress",
                    L"--recursive", L"--update", L"--checksum", L"--verify", L"--delete",
                    L"--dry-run", L"--what-if", L"--confirm", L"--backup", L"--verbose", L"--quiet",
                    L"--progress", L"--no-progress", L"--exclude="
                };
                for (size_t i = 0; i < _countof(s_fsFlags) && s_tabMatchCount < _countof(s_tabMatches); i++) {
                    if (_wcsnicmp(s_fsFlags[i], prefix, prefLen) == 0) {
                        wcscpy_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, s_fsFlags[i]);
                    }
                }
            } else if (_wcsicmp(cmdVerb, L"copy") == 0 || _wcsicmp(cmdVerb, L"cp") == 0 ||
                       _wcsicmp(cmdVerb, L"xcopy") == 0 || _wcsicmp(cmdVerb, L"move") == 0 ||
                       _wcsicmp(cmdVerb, L"mv") == 0 || _wcsicmp(cmdVerb, L"replace") == 0) {
                static const wchar_t *s_cpFlags[] = {
                    L"/y", L"/-y", L"/n", L"/p", L"/s", L"/e", L"/q", L"/confirm", L"/dryrun", L"/whatif",
                    L"--confirm", L"--dry-run", L"--what-if", L"--no-clobber", L"--progress", L"--no-progress",
                    L"-r", L"-f", L"-i", L"-n", L"-q", L"-P"
                };
                for (size_t i = 0; i < _countof(s_cpFlags) && s_tabMatchCount < _countof(s_tabMatches); i++) {
                    if (_wcsnicmp(s_cpFlags[i], prefix, prefLen) == 0) {
                        wcscpy_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, s_cpFlags[i]);
                    }
                }
            }
        }

        /* Mode 3: File System & Directory Paths */
        if (s_tabMatchCount == 0) {
            /* Check if command only accepts directories */
            bool isDirOnly = false;
            wchar_t verb[64] = {0};
            size_t vStart = 0;
            while (vStart < tokStart && (buffer[vStart] == L' ' || buffer[vStart] == L'\t')) vStart++;
            size_t vLen = 0;
            while (vStart + vLen < tokStart && buffer[vStart + vLen] != L' ' && buffer[vStart + vLen] != L'\t' && vLen < 63) {
                verb[vLen] = buffer[vStart + vLen];
                vLen++;
            }
            verb[vLen] = L'\0';
            if (_wcsicmp(verb, L"cd") == 0 || _wcsicmp(verb, L"chdir") == 0 ||
                _wcsicmp(verb, L"pushd") == 0 || _wcsicmp(verb, L"rd") == 0 ||
                _wcsicmp(verb, L"rmdir") == 0 || _wcsicmp(verb, L"md") == 0 ||
                _wcsicmp(verb, L"mkdir") == 0) {
                isDirOnly = true;
            }

            wchar_t effectivePrefix[MAX_PATH_LEN] = {0};
            wchar_t envPrefixPart[MAX_PATH_LEN] = {0};
            bool usedEnvPrefix = false;
            if (wcschr(prefix, L'%') != NULL) {
                const wchar_t *p2 = wcschr(wcschr(prefix, L'%') + 1, L'%');
                if (p2 && (*(p2 + 1) == L'\\' || *(p2 + 1) == L'/')) {
                    size_t envLen = (size_t)(p2 + 1 - prefix);
                    wcsncpy_s(envPrefixPart, _countof(envPrefixPart), prefix, envLen);
                    ExpandEnvironmentStringsW(prefix, effectivePrefix, _countof(effectivePrefix));
                    usedEnvPrefix = true;
                }
            }
            if (!usedEnvPrefix) {
                wcscpy_s(effectivePrefix, _countof(effectivePrefix), prefix);
            }

            wchar_t dirPart[MAX_PATH_LEN] = {0};
            const wchar_t *filePart = effectivePrefix;
            const wchar_t *lastSlash = wcsrchr(effectivePrefix, L'\\');
            const wchar_t *lastFwdSlash = wcsrchr(effectivePrefix, L'/');
            if (lastFwdSlash > lastSlash) lastSlash = lastFwdSlash;

            if (lastSlash) {
                size_t dLen = (size_t)(lastSlash - effectivePrefix + 1);
                wcsncpy_s(dirPart, MAX_PATH_LEN, effectivePrefix, dLen);
                filePart = lastSlash + 1;
            }

            wchar_t searchPattern[MAX_PATH_LEN];
            if (dirPart[0]) {
                swprintf_s(searchPattern, MAX_PATH_LEN, L"%s*", dirPart);
            } else {
                wcscpy_s(searchPattern, MAX_PATH_LEN, L"*");
            }

            size_t fpLen = wcslen(filePart);
            bool queryIsHidden = (fpLen > 0 && filePart[0] == L'.');
            bool showHiddenInTab = queryIsHidden ||
                                   (wcsstr(buffer, L"-h") != NULL) ||
                                   (wcsstr(buffer, L"/h") != NULL) ||
                                   (wcsstr(buffer, L"-a") != NULL) ||
                                   (wcsstr(buffer, L"/a") != NULL);

            WIN32_FIND_DATAW fd;
            HANDLE hFind = FindFirstFileW(searchPattern, &fd);
            if (hFind != INVALID_HANDLE_VALUE) {
                do {
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                    bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                    if (isDirOnly && !isDir) continue;

                    /* Hide hidden files unless query explicitly starts with '.' or -h was used */
                    bool isHidden = (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0 ||
                                    fd.cFileName[0] == L'.';
                    if (isHidden && !showHiddenInTab) continue;

                    /* Match prefix */
                    if (fpLen > 0 && _wcsnicmp(fd.cFileName, filePart, fpLen) != 0) continue;

                    wchar_t candidate[MAX_PATH_LEN];
                    if (usedEnvPrefix) {
                        const wchar_t *prefSlash = wcsrchr(prefix, L'\\');
                        const wchar_t *prefFwdSlash = wcsrchr(prefix, L'/');
                        if (prefFwdSlash > prefSlash) prefSlash = prefFwdSlash;
                        if (prefSlash) {
                            int dirLen = (int)(prefSlash - prefix + 1);
                            swprintf_s(candidate, MAX_PATH_LEN, L"%.*s%s%s", dirLen, prefix, fd.cFileName, isDir ? L"\\" : L"");
                        } else {
                            swprintf_s(candidate, MAX_PATH_LEN, L"%s%s", fd.cFileName, isDir ? L"\\" : L"");
                        }
                    } else if (dirPart[0]) {
                        swprintf_s(candidate, MAX_PATH_LEN, L"%s%s%s", dirPart, fd.cFileName, isDir ? L"\\" : L"");
                    } else {
                        swprintf_s(candidate, MAX_PATH_LEN, L"%s%s", fd.cFileName, isDir ? L"\\" : L"");
                    }

                    if (hasLeadingQuote || wcschr(candidate, L' ') != NULL) {
                        swprintf_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, L"\"%s\"", candidate);
                    } else {
                        wcscpy_s(s_tabMatches[s_tabMatchCount++], MAX_PATH_LEN, candidate);
                    }
                } while (FindNextFileW(hFind, &fd) && s_tabMatchCount < _countof(s_tabMatches));
                FindClose(hFind);
            }

            if (s_tabMatchCount > 1) {
                qsort(s_tabMatches, s_tabMatchCount, sizeof(s_tabMatches[0]), CompareTabMatches);
            }
        }

        if (s_tabMatchCount == 0) return false;

        /* Erase visual prefix on console */
        for (size_t i = 0; i < prefLen; i++) wprintf(L"\b \b");
        s_tabLastLen = 0;
    } else {
        if (s_tabMatchCount == 0) return false;
        /* Erase previously inserted match */
        for (size_t i = 0; i < s_tabLastLen; i++) wprintf(L"\b \b");
    }

    size_t chosenIdx = (*pTabCycleIndex) % s_tabMatchCount;
    (*pTabCycleIndex)++;

    const wchar_t *match = s_tabMatches[chosenIdx];
    size_t mLen = wcslen(match);

    *pLen = s_tabTokStart;
    for (size_t i = 0; i < mLen && *pLen + 1 < maxLen; i++) {
        buffer[(*pLen)++] = match[i];
        putwchar(match[i]);
    }
    buffer[*pLen] = L'\0';
    s_tabLastLen = *pLen - s_tabTokStart;
    return true;
}

/* ========================================================================= */
/* REPL CONSOLE LINE EDITOR (HISTORY + TAB COMPLETION + ARROWS)              */
/* ========================================================================= */

static void ClearVisualLine(size_t curPos, size_t totalLen) {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (hOut != INVALID_HANDLE_VALUE && hOut != NULL && GetConsoleScreenBufferInfo(hOut, &csbi)) {
        SHORT width = csbi.dwSize.X;
        if (width > 0) {
            /* Clamp curPos so we never step before the line into the prompt */
            if (curPos > totalLen) curPos = totalLen;
            size_t totalChars = (size_t)csbi.dwCursorPosition.Y * (size_t)width + (size_t)csbi.dwCursorPosition.X;
            size_t startChars = (totalChars >= curPos) ? (totalChars - curPos) : 0;
            SHORT startY = (SHORT)(startChars / (size_t)width);
            SHORT startX = (SHORT)(startChars % (size_t)width);

            /* Erase only the typed characters, not the entire rest of the buffer */
            DWORD charsToClear = (DWORD)totalLen;
            COORD startCoord = { startX, startY };
            DWORD written = 0;
            if (charsToClear > 0) {
                FillConsoleOutputCharacterW(hOut, L' ', charsToClear, startCoord, &written);
                FillConsoleOutputAttribute(hOut, csbi.wAttributes, charsToClear, startCoord, &written);
            }
            SetConsoleCursorPosition(hOut, startCoord);
            return;
        }
    }
    /* Fallback for non-console output */
    if (curPos > totalLen) curPos = totalLen;
    for (size_t i = 0; i < curPos; i++) putwchar(L'\b');
    for (size_t i = 0; i < totalLen; i++) putwchar(L' ');
    for (size_t i = 0; i < totalLen; i++) putwchar(L'\b');
    fflush(stdout);
}

static void LineEditCursor(HANDLE hOut, size_t anchorChars, SHORT width, size_t curPos) {
    size_t target = anchorChars + curPos;
    COORD coord = { (SHORT)(target % (size_t)width), (SHORT)(target / (size_t)width) };
    SetConsoleCursorPosition(hOut, coord);
}

static void LineEditRedraw(HANDLE hOut, size_t *pAnchorChars, SHORT width,
                           const wchar_t *outBuf, size_t len, size_t curPos, size_t *displayedLen) {
    size_t anchorChars = *pAnchorChars;
    COORD start = { (SHORT)(anchorChars % (size_t)width), (SHORT)(anchorChars / (size_t)width) };
    DWORD written = 0;
    SetConsoleCursorPosition(hOut, start);
    if (len > 0) {
        WriteConsoleW(hOut, outBuf, (DWORD)len, &written, NULL);
    }
    if (*displayedLen > len) {
        DWORD extra = (DWORD)(*displayedLen - len);
        size_t endChars = anchorChars + len;
        COORD endCoord = { (SHORT)(endChars % (size_t)width), (SHORT)(endChars / (size_t)width) };
        FillConsoleOutputCharacterW(hOut, L' ', extra, endCoord, &written);
    }
    /* Writing near the buffer bottom may scroll; detect scroll and update *pAnchorChars */
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (GetConsoleScreenBufferInfo(hOut, &csbi)) {
        SHORT conW = csbi.dwSize.X;
        size_t liveChars = (size_t)csbi.dwCursorPosition.Y * (size_t)conW + (size_t)csbi.dwCursorPosition.X;
        size_t expectedEnd = anchorChars + len;
        if (liveChars < expectedEnd && (expectedEnd - liveChars) % (size_t)conW == 0) {
            size_t scrolled = expectedEnd - liveChars;
            if (scrolled <= anchorChars) {
                anchorChars -= scrolled;
            } else {
                anchorChars = 0;
            }
            *pAnchorChars = anchorChars;
        }
        size_t tail = len - curPos;
        size_t target = (liveChars >= tail) ? (liveChars - tail) : 0;
        COORD cur = { (SHORT)(target % (size_t)conW), (SHORT)(target / (size_t)conW) };
        SetConsoleCursorPosition(hOut, cur);
    }
    *displayedLen = len;
}

static bool RunReverseHistorySearch(wchar_t *outBuf, size_t *pLen, size_t *pCurPos, size_t maxLen) {
    size_t origLen = *pLen;
    size_t origCurPos = *pCurPos;
    wchar_t origBuf[MAX_CMD_LEN];
    wcscpy_s(origBuf, MAX_CMD_LEN, outBuf);

    ClearVisualLine(origCurPos, origLen);

    wchar_t searchTerm[256] = {0};
    size_t searchLen = 0;
    size_t searchHistIdx = g_HistoryCount;
    wchar_t matchedCmd[MAX_CMD_LEN] = {0};
    bool foundMatch = false;
    size_t prevPromptLen = 0;

    while (1) {
        for (size_t i = 0; i < prevPromptLen; i++) wprintf(L"\b \b");

        wchar_t promptLine[MAX_CMD_LEN + 64];
        if (searchLen == 0) {
            _snwprintf_s(promptLine, _countof(promptLine), _TRUNCATE, L"(reverse-i-search)`': ");
        } else if (foundMatch) {
            _snwprintf_s(promptLine, _countof(promptLine), _TRUNCATE, L"(reverse-i-search)`%s': %s", searchTerm, matchedCmd);
        } else {
            _snwprintf_s(promptLine, _countof(promptLine), _TRUNCATE, L"(failed reverse-i-search)`%s': ", searchTerm);
        }
        wprintf(L"%s", promptLine);
        fflush(stdout);
        prevPromptLen = wcslen(promptLine);

        wint_t key = _getwch();

        /* Translate VT arrow sequences (ESC [ x) so they are not mistaken for
           a lone ESC cancel when ENABLE_VIRTUAL_TERMINAL_INPUT is active */
        int vtExt = -1;
        if (key == 27 && _kbhit()) {
            wint_t s1 = _getwch();
            if (s1 == L'[' || s1 == L'O') {
                wint_t s2 = _getwch();
                switch (s2) {
                    case L'A': vtExt = 72; break;
                    case L'B': vtExt = 80; break;
                    case L'C': vtExt = 77; break;
                    case L'D': vtExt = 75; break;
                    case L'H': vtExt = 71; break;
                    case L'F': vtExt = 79; break;
                    default: break;
                }
                if (vtExt != -1) key = 0;
            }
        }

        if (key == 18) { /* Ctrl+R: cycle backwards */
            if (foundMatch && searchHistIdx > 0) {
                bool nextFound = false;
                for (size_t i = searchHistIdx; i > 0; i--) {
                    size_t slot = (g_HistoryStart + i - 1) % HISTORY_SIZE;
                    if (g_CommandHistory[slot] && CaseInsensitiveSubStr(g_CommandHistory[slot], searchTerm) != NULL) {
                        searchHistIdx = i - 1;
                        wcscpy_s(matchedCmd, MAX_CMD_LEN, g_CommandHistory[slot]);
                        foundMatch = true;
                        nextFound = true;
                        break;
                    }
                }
                if (!nextFound && g_HistoryCount > 0) {
                    /* Wrap around from top */
                    for (size_t i = g_HistoryCount; i > searchHistIdx + 1; i--) {
                        size_t slot = (g_HistoryStart + i - 1) % HISTORY_SIZE;
                        if (g_CommandHistory[slot] && CaseInsensitiveSubStr(g_CommandHistory[slot], searchTerm) != NULL) {
                            searchHistIdx = i - 1;
                            wcscpy_s(matchedCmd, MAX_CMD_LEN, g_CommandHistory[slot]);
                            foundMatch = true;
                            break;
                        }
                    }
                }
            }
            continue;
        }

        if (key == 27 || key == 7 || key == 3) { /* ESC, Ctrl+G, Ctrl+C: Cancel */
            for (size_t i = 0; i < prevPromptLen; i++) wprintf(L"\b \b");
            wprintf(L"%s", origBuf);
            for (size_t i = origLen; i > origCurPos; i--) wprintf(L"\b");
            fflush(stdout);
            *pLen = origLen;
            *pCurPos = origCurPos;
            wcscpy_s(outBuf, maxLen, origBuf);
            return false;
        }

        if (key == L'\r' || key == L'\n') { /* Enter: Accept & Execute */
            for (size_t i = 0; i < prevPromptLen; i++) wprintf(L"\b \b");
            if (foundMatch) {
                wcscpy_s(outBuf, maxLen, matchedCmd);
            } else {
                wcscpy_s(outBuf, maxLen, origBuf);
            }
            *pLen = wcslen(outBuf);
            *pCurPos = *pLen;
            wprintf(L"%s\n", outBuf);
            fflush(stdout);
            return true;
        }

        if (key == L'\b' || key == 127) { /* Backspace */
            if (searchLen > 0) {
                searchTerm[--searchLen] = L'\0';
                foundMatch = false;
                if (searchLen > 0) {
                    for (size_t i = g_HistoryCount; i > 0; i--) {
                        size_t slot = (g_HistoryStart + i - 1) % HISTORY_SIZE;
                        if (g_CommandHistory[slot] && CaseInsensitiveSubStr(g_CommandHistory[slot], searchTerm) != NULL) {
                            searchHistIdx = i - 1;
                            wcscpy_s(matchedCmd, MAX_CMD_LEN, g_CommandHistory[slot]);
                            foundMatch = true;
                            break;
                        }
                    }
                } else {
                    matchedCmd[0] = L'\0';
                }
            }
            continue;
        }

        if (key == 0 || key == 0xE0) { /* Special/arrow key: Accept match and switch to editing */
            wint_t ext = (vtExt != -1) ? (wint_t)vtExt : _getwch();
            for (size_t i = 0; i < prevPromptLen; i++) wprintf(L"\b \b");
            if (foundMatch) {
                wcscpy_s(outBuf, maxLen, matchedCmd);
            } else {
                wcscpy_s(outBuf, maxLen, origBuf);
            }
            *pLen = wcslen(outBuf);
            *pCurPos = *pLen;
            wprintf(L"%s", outBuf);
            if (ext == 75 && *pCurPos > 0) { /* Left arrow */
                (*pCurPos)--;
                wprintf(L"\b");
            } else if (ext == 71) { /* Home */
                while (*pCurPos > 0) {
                    wprintf(L"\b");
                    (*pCurPos)--;
                }
            }
            fflush(stdout);
            return false;
        }

        if (iswprint(key) && searchLen + 1 < _countof(searchTerm)) {
            searchTerm[searchLen++] = (wchar_t)key;
            searchTerm[searchLen] = L'\0';
            foundMatch = false;
            for (size_t i = g_HistoryCount; i > 0; i--) {
                size_t slot = (g_HistoryStart + i - 1) % HISTORY_SIZE;
                if (g_CommandHistory[slot] && CaseInsensitiveSubStr(g_CommandHistory[slot], searchTerm) != NULL) {
                    searchHistIdx = i - 1;
                    wcscpy_s(matchedCmd, MAX_CMD_LEN, g_CommandHistory[slot]);
                    foundMatch = true;
                    break;
                }
            }
            continue;
        }
    }
}

bool ReadInteractiveLine(wchar_t *outBuf, size_t maxLen) {
    if (!outBuf || maxLen == 0) return false;
    outBuf[0] = L'\0';
    if (!_isatty(_fileno(stdin))) {
        char narrowBuf[MAX_CMD_LEN];
        if (!fgets(narrowBuf, sizeof(narrowBuf), stdin)) return false;
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, narrowBuf, -1, outBuf, (int)maxLen)) {
            if (!MultiByteToWideChar(CP_ACP, 0, narrowBuf, -1, outBuf, (int)maxLen)) {
                outBuf[0] = L'\0';
            }
        }
        outBuf[maxLen - 1] = L'\0';
        size_t l = wcslen(outBuf);
        while (l > 0 && (outBuf[l - 1] == L'\r' || outBuf[l - 1] == L'\n')) {
            outBuf[--l] = L'\0';
        }
        return true;
    }

    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    bool useConsole = (hOut != INVALID_HANDLE_VALUE && hOut != NULL &&
                       GetConsoleScreenBufferInfo(hOut, &csbi));
    SHORT conWidth = useConsole ? csbi.dwSize.X : (SHORT)80;
    size_t anchorChars = 0;
    if (useConsole) {
        anchorChars = (size_t)csbi.dwCursorPosition.Y * (size_t)conWidth + (size_t)csbi.dwCursorPosition.X;
    }

    size_t len = 0;
    size_t curPos = 0;
    outBuf[0] = L'\0';
    size_t histIdx = g_HistoryCount;
    size_t tabCycleIndex = 0;
    size_t displayedLen = 0;
    wchar_t prefixFilter[MAX_CMD_LEN] = {0};
    bool hasPrefix = false;

    while (1) {
        if (useConsole && GetConsoleScreenBufferInfo(hOut, &csbi)) {
            SHORT liveWidth = csbi.dwSize.X;
            if (liveWidth != conWidth && liveWidth > 0) {
                conWidth = liveWidth;
                LineEditRedraw(hOut, &anchorChars, conWidth, outBuf, len, curPos, &displayedLen);
            }
        }
        wint_t ch = _getwch();
        if (ch != L'\t') tabCycleIndex = 0;

        /* Normalize extended keys: classic 0/E0 + scancode, or VT sequence
           (ESC [ x) delivered when ENABLE_VIRTUAL_TERMINAL_INPUT is active */
        int ext = -1;
        if (ch == 0 || ch == 0xE0) {
            ext = _getwch();
        } else if (ch == 0x1B) {
            if (_kbhit()) {
                wint_t s1 = _getwch();
                if (s1 == L'[' || s1 == L'O') {
                    wint_t s2 = _getwch();
                    switch (s2) {
                        case L'A': ext = 72; break; /* Up */
                        case L'B': ext = 80; break; /* Down */
                        case L'C': ext = 77; break; /* Right */
                        case L'D': ext = 75; break; /* Left */
                        case L'H': ext = 71; break; /* Home */
                        case L'F': ext = 79; break; /* End */
                        case L'3': if (_kbhit()) (void)_getwch(); ext = 83; break; /* Delete */
                        case L'1':
                            if (_kbhit()) {
                                wint_t s2 = _getwch();
                                if (s2 == L'~') {
                                    ext = 71; /* Home */
                                } else if (s2 == L';' && _kbhit()) {
                                    (void)_getwch();
                                    if (_kbhit()) {
                                        wint_t s5 = _getwch();
                                        if (s5 == L'C') ext = 116; /* Ctrl+Right */
                                        else if (s5 == L'D') ext = 115; /* Ctrl+Left */
                                    }
                                }
                            }
                            break;
                        default: break;
                    }
                }
            }
            if (ext == -1) continue; /* Lone ESC or unknown sequence: ignore */
        }



        if (ext != -1) {
            if (ext == 72) { /* Up arrow */
                if (g_HistoryCount > 0) {
                    if (!hasPrefix && histIdx == g_HistoryCount) {
                        if (curPos > 0) {
                            size_t copyLen = curPos < (_countof(prefixFilter) - 1) ? curPos : (_countof(prefixFilter) - 1);
                            wcsncpy_s(prefixFilter, _countof(prefixFilter), outBuf, copyLen);
                            hasPrefix = true;
                        } else {
                            prefixFilter[0] = L'\0';
                            hasPrefix = false;
                        }
                    }
                    size_t cand = histIdx;
                    bool found = false;
                    while (cand > 0) {
                        cand--;
                        size_t slot = (g_HistoryStart + cand) % HISTORY_SIZE;
                        if (g_CommandHistory[slot] && (!hasPrefix || _wcsnicmp(g_CommandHistory[slot], prefixFilter, wcslen(prefixFilter)) == 0)) {
                            histIdx = cand;
                            found = true;
                            break;
                        }
                    }
                    if (found) {
                        if (!useConsole) ClearVisualLine(curPos, len);
                        size_t slot = (g_HistoryStart + histIdx) % HISTORY_SIZE;
                        if (g_CommandHistory[slot]) {
                            wcscpy_s(outBuf, maxLen, g_CommandHistory[slot]);
                        }
                        len = wcslen(outBuf);
                        curPos = len;
                        if (useConsole) {
                            LineEditRedraw(hOut, &anchorChars, conWidth, outBuf, len, curPos, &displayedLen);
                        } else {
                            wprintf(L"%s", outBuf);
                            fflush(stdout);
                        }
                    }
                }
            } else if (ext == 80) { /* Down arrow */
                if (histIdx < g_HistoryCount) {
                    size_t cand = histIdx;
                    bool found = false;
                    while (cand + 1 < g_HistoryCount) {
                        cand++;
                        size_t slot = (g_HistoryStart + cand) % HISTORY_SIZE;
                        if (g_CommandHistory[slot] && (!hasPrefix || _wcsnicmp(g_CommandHistory[slot], prefixFilter, wcslen(prefixFilter)) == 0)) {
                            histIdx = cand;
                            found = true;
                            break;
                        }
                    }
                    if (!useConsole) ClearVisualLine(curPos, len);
                    if (found) {
                        size_t slot = (g_HistoryStart + histIdx) % HISTORY_SIZE;
                        if (g_CommandHistory[slot]) {
                            wcscpy_s(outBuf, maxLen, g_CommandHistory[slot]);
                        }
                        len = wcslen(outBuf);
                        curPos = len;
                    } else {
                        histIdx = g_HistoryCount;
                        if (hasPrefix) {
                            wcscpy_s(outBuf, maxLen, prefixFilter);
                            len = wcslen(outBuf);
                            curPos = len;
                        } else {
                            len = 0;
                            curPos = 0;
                            outBuf[0] = L'\0';
                        }
                    }
                    if (useConsole) {
                        LineEditRedraw(hOut, &anchorChars, conWidth, outBuf, len, curPos, &displayedLen);
                    } else {
                        wprintf(L"%s", outBuf);
                        fflush(stdout);
                    }
                }
            } else if (ext == 115) { /* Ctrl+Left: word backward */
                if (curPos > 0) {
                    while (curPos > 0 && iswspace(outBuf[curPos - 1])) curPos--;
                    while (curPos > 0 && !iswspace(outBuf[curPos - 1])) curPos--;
                    if (useConsole) LineEditCursor(hOut, anchorChars, conWidth, curPos);
                    else LineEditRedraw(hOut, &anchorChars, conWidth, outBuf, len, curPos, &displayedLen);
                }
            } else if (ext == 116) { /* Ctrl+Right: word forward */
                if (curPos < len) {
                    while (curPos < len && !iswspace(outBuf[curPos])) curPos++;
                    while (curPos < len && iswspace(outBuf[curPos])) curPos++;
                    if (useConsole) LineEditCursor(hOut, anchorChars, conWidth, curPos);
                    else LineEditRedraw(hOut, &anchorChars, conWidth, outBuf, len, curPos, &displayedLen);
                }
            } else if (ext == 75) { /* Left arrow */
                if (curPos > 0) {
                    curPos--;
                    if (useConsole) LineEditCursor(hOut, anchorChars, conWidth, curPos);
                    else { wprintf(L"\b"); fflush(stdout); }
                }
            } else if (ext == 77) { /* Right arrow */
                if (curPos < len) {
                    if (useConsole) {
                        curPos++;
                        LineEditCursor(hOut, anchorChars, conWidth, curPos);
                    } else {
                        putwchar(outBuf[curPos]);
                        fflush(stdout);
                        curPos++;
                    }
                }
            } else if (ext == 71) { /* Home */
                if (useConsole) {
                    curPos = 0;
                    LineEditCursor(hOut, anchorChars, conWidth, curPos);
                } else {
                    while (curPos > 0) { wprintf(L"\b"); curPos--; }
                    fflush(stdout);
                }
            } else if (ext == 79) { /* End */
                if (useConsole) {
                    curPos = len;
                    LineEditCursor(hOut, anchorChars, conWidth, curPos);
                } else {
                    while (curPos < len) { putwchar(outBuf[curPos]); curPos++; }
                    fflush(stdout);
                }
            } else if (ext == 83) { /* Delete */
                if (curPos < len) {
                    memmove(&outBuf[curPos], &outBuf[curPos + 1], (len - curPos) * sizeof(wchar_t));
                    len--;
                    if (useConsole) {
                        LineEditCursor(hOut, anchorChars, conWidth, curPos);
                        DWORD written = 0;
                        if (len > curPos) {
                            WriteConsoleW(hOut, &outBuf[curPos], (DWORD)(len - curPos), &written, NULL);
                        }
                        WriteConsoleW(hOut, L" ", 1, &written, NULL);
                        LineEditCursor(hOut, anchorChars, conWidth, curPos);
                        displayedLen = len;
                    } else {
                        for (size_t i = curPos; i < len; i++) putwchar(outBuf[i]);
                        wprintf(L" ");
                        for (size_t i = curPos; i <= len; i++) wprintf(L"\b");
                        fflush(stdout);
                    }
                }
            }
            continue;
        }

        if (ch == 4) { /* Ctrl+D */
            if (len == 0) return false;
            continue;
        }
        if (ch == 18) { /* Ctrl+R: Reverse incremental history search */
            if (RunReverseHistorySearch(outBuf, &len, &curPos, maxLen)) {
                return true;
            }
            displayedLen = len;
            continue;
        }
        if (ch == WEOF) {
            /* Console I/O glitch or temporary error: do not abort interactive shell */
            Sleep(10);
            continue;
        }
        if (ch == 23) { /* Ctrl+W: delete word backward */
            if (curPos > 0) {
                size_t wordStart = curPos;
                while (wordStart > 0 && iswspace(outBuf[wordStart - 1])) wordStart--;
                while (wordStart > 0 && !iswspace(outBuf[wordStart - 1])) wordStart--;
                size_t delLen = curPos - wordStart;
                memmove(&outBuf[wordStart], &outBuf[curPos], (len - curPos + 1) * sizeof(wchar_t));
                len -= delLen;
                curPos = wordStart;
                if (useConsole) {
                    LineEditRedraw(hOut, &anchorChars, conWidth, outBuf, len, curPos, &displayedLen);
                } else {
                    ClearVisualLine(curPos + delLen, len + delLen);
                    wprintf(L"%s", outBuf);
                    fflush(stdout);
                }
            }
            continue;
        }
        if (ch == 21) { /* Ctrl+U: kill line before cursor */
            if (curPos > 0) {
                size_t delLen = curPos;
                memmove(&outBuf[0], &outBuf[curPos], (len - curPos + 1) * sizeof(wchar_t));
                len -= delLen;
                curPos = 0;
                if (useConsole) {
                    LineEditRedraw(hOut, &anchorChars, conWidth, outBuf, len, curPos, &displayedLen);
                } else {
                    ClearVisualLine(delLen, len + delLen);
                    wprintf(L"%s", outBuf);
                    fflush(stdout);
                }
            }
            continue;
        }
        if (ch == 11) { /* Ctrl+K: kill line after cursor */
            if (curPos < len) {
                size_t oldLen = len;
                len = curPos;
                outBuf[len] = L'\0';
                if (useConsole) {
                    LineEditRedraw(hOut, &anchorChars, conWidth, outBuf, len, curPos, &displayedLen);
                } else {
                    ClearVisualLine(curPos, oldLen);
                    wprintf(L"%s", outBuf);
                    fflush(stdout);
                }
            }
            continue;
        }
        if (ch == 3) { /* Ctrl+C */
            wprintf(L"^C\n");
            fflush(stdout);
            outBuf[0] = L'\0';
            return true;
        }
        if (ch == L'\r' || ch == L'\n') {
            size_t caretCount = 0;
            while (len > caretCount && outBuf[len - 1 - caretCount] == L'^') {
                caretCount++;
            }
            if ((caretCount % 2) == 1) {
                len--;
                outBuf[len] = L'\0';
                curPos = len;
                wprintf(L"\nMore? ");
                fflush(stdout);
                if (useConsole && GetConsoleScreenBufferInfo(hOut, &csbi)) {
                    anchorChars = (size_t)csbi.dwCursorPosition.Y * (size_t)conWidth + (size_t)csbi.dwCursorPosition.X;
                }
                displayedLen = 0;
                continue;
            }

            /* Smart continuation: trailing backslash (POSIX line continuation),
               without hijacking Windows paths like 'cd E:\' or 'cd E:\Github\' */
            bool isTrailingBackslashCont = false;
            if (len > 0 && outBuf[len - 1] == L'\\') {
                if (len >= 2 && iswspace(outBuf[len - 2])) {
                    const wchar_t *t = outBuf;
                    while (*t && iswspace(*t)) t++;
                    if (_wcsnicmp(t, L"cd ", 3) != 0 && _wcsnicmp(t, L"chdir ", 6) != 0 &&
                        _wcsnicmp(t, L"pushd ", 6) != 0 && _wcsnicmp(t, L"dir ", 4) != 0 &&
                        _wcsnicmp(t, L"ls ", 3) != 0) {
                        isTrailingBackslashCont = true;
                    }
                }
            }
            if (isTrailingBackslashCont) {
                len--;
                outBuf[len] = L'\0';
                curPos = len;
                wprintf(L"\n> ");
                fflush(stdout);
                if (useConsole && GetConsoleScreenBufferInfo(hOut, &csbi)) {
                    anchorChars = (size_t)csbi.dwCursorPosition.Y * (size_t)conWidth + (size_t)csbi.dwCursorPosition.X;
                }
                displayedLen = 0;
                continue;
            }

            /* Smart continuation: unclosed quotes or parentheses/braces */
            bool inDoubleQuote = false;
            bool inSingleQuote = false;
            int parenDepth = 0;
            int braceDepth = 0;
            for (size_t i = 0; i < len; i++) {
                if (outBuf[i] == L'^' && !inDoubleQuote && !inSingleQuote && i + 1 < len) {
                    i++;
                    continue;
                }
                if (outBuf[i] == L'"' && !inSingleQuote) inDoubleQuote = !inDoubleQuote;
                else if (outBuf[i] == L'\'' && !inDoubleQuote) inSingleQuote = !inSingleQuote;
                else if (!inDoubleQuote && !inSingleQuote) {
                    if (outBuf[i] == L'(') parenDepth++;
                    else if (outBuf[i] == L')' && parenDepth > 0) parenDepth--;
                    else if (outBuf[i] == L'{') braceDepth++;
                    else if (outBuf[i] == L'}' && braceDepth > 0) braceDepth--;
                }
            }

            if ((inDoubleQuote || inSingleQuote || parenDepth > 0 || braceDepth > 0) && len + 1 < maxLen) {
                outBuf[len++] = L'\n';
                outBuf[len] = L'\0';
                curPos = len;
                if (inDoubleQuote) {
                    wprintf(L"\ndquote> ");
                } else if (inSingleQuote) {
                    wprintf(L"\nsquote> ");
                } else {
                    wprintf(L"\n...> ");
                }
                fflush(stdout);
                if (useConsole && GetConsoleScreenBufferInfo(hOut, &csbi)) {
                    anchorChars = (size_t)csbi.dwCursorPosition.Y * (size_t)conWidth + (size_t)csbi.dwCursorPosition.X;
                }
                displayedLen = 0;
                continue;
            }

            wprintf(L"\n");
            fflush(stdout);
            outBuf[len] = L'\0';
            return true;
        }
        if (ch == L'\b' || ch == 127) {
            if (curPos > 0) {
                memmove(&outBuf[curPos - 1], &outBuf[curPos], (len - curPos + 1) * sizeof(wchar_t));
                len--;
                curPos--;
                if (useConsole) {
                    if (curPos == len) {
                        /* Fast in-place end-of-line delete: never repaint or wipe */
                        LineEditCursor(hOut, anchorChars, conWidth, curPos);
                        DWORD written = 0;
                        WriteConsoleW(hOut, L" ", 1, &written, NULL);
                        LineEditCursor(hOut, anchorChars, conWidth, curPos);
                        displayedLen = len;
                    } else {
                        /* In-place mid-line delete: redraw tail and blank 1 trailing char */
                        LineEditCursor(hOut, anchorChars, conWidth, curPos);
                        DWORD written = 0;
                        WriteConsoleW(hOut, &outBuf[curPos], (DWORD)(len - curPos), &written, NULL);
                        WriteConsoleW(hOut, L" ", 1, &written, NULL);
                        LineEditCursor(hOut, anchorChars, conWidth, curPos);
                        displayedLen = len;
                    }
                } else if (curPos == len) {
                    wprintf(L"\b \b");
                    fflush(stdout);
                } else {
                    wprintf(L"\b");
                    for (size_t i = curPos; i < len; i++) putwchar(outBuf[i]);
                    wprintf(L" ");
                    for (size_t i = curPos; i <= len; i++) wprintf(L"\b");
                    fflush(stdout);
                }
            }
            continue;
        }
        if (ch == L'\t') {
            if (CmdcTabComplete(outBuf, &len, maxLen, &tabCycleIndex)) {
                curPos = len;
                displayedLen = len;
            }
            fflush(stdout);
            continue;
        }
        hasPrefix = false;
        if (iswprint(ch) && len + 1 < maxLen) {
            memmove(&outBuf[curPos + 1], &outBuf[curPos], (len - curPos + 1) * sizeof(wchar_t));
            outBuf[curPos] = (wchar_t)ch;
            len++;
            curPos++;
            if (useConsole) {
                if (curPos == len) {
                    DWORD written = 0;
                    WriteConsoleW(hOut, &outBuf[curPos - 1], 1, &written, NULL);
                    displayedLen = len;
                    if (GetConsoleScreenBufferInfo(hOut, &csbi)) {
                        size_t liveChars = (size_t)csbi.dwCursorPosition.Y * (size_t)conWidth + (size_t)csbi.dwCursorPosition.X;
                        size_t expectedEnd = anchorChars + curPos;
                        if (liveChars < expectedEnd && (expectedEnd - liveChars) % (size_t)conWidth == 0) {
                            size_t scrolled = expectedEnd - liveChars;
                            if (scrolled <= anchorChars) anchorChars -= scrolled;
                            else anchorChars = 0;
                        }
                    }
                } else {
                    LineEditRedraw(hOut, &anchorChars, conWidth, outBuf, len, curPos, &displayedLen);
                }
            } else if (curPos == len) {
                putwchar((wchar_t)ch);
                fflush(stdout);
            } else {
                putwchar((wchar_t)ch);
                for (size_t i = curPos; i < len; i++) putwchar(outBuf[i]);
                for (size_t i = curPos; i < len; i++) wprintf(L"\b");
                fflush(stdout);
            }
        }
    }
}
