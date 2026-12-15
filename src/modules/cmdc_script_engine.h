/*
 * CommandCore (cmdc)
 * Module: cmdc_script_engine.h - Batch/POSIX Scripting, Variable Expansion & Flow Control
 *
 * Copyright (c) 2026, CommandCore Contributors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef CMDC_SCRIPT_ENGINE_H
#define CMDC_SCRIPT_ENGINE_H

#include "cmdc_core.h"

void ExpandDualVariables(const wchar_t *src, wchar_t *dst, size_t dstSize);
void ExpandBatchPercentVariables(const wchar_t *src, wchar_t *dst, size_t dstSize);
bool EvaluateMathExpr(const wchar_t *expr, long long *outResult);
bool EvaluateFloatExpr(const wchar_t *expr, double *outResult);

/* Basic regular expressions (BRE subset used by expr and nl -b pREGEX). */
typedef struct RegexProgram RegexProgram;
RegexProgram *RegexCompile(const wchar_t *re);
void RegexFree(RegexProgram *prog);
int RegexSearch(const RegexProgram *prog, const wchar_t *str);

bool StartProcessSubstitution(const wchar_t *subCmd, wchar_t *outPipePath, size_t outPipePathCap);
void CleanupProcessSubstitutions(void);
DWORD ProcSubPipeGetDacl(const wchar_t *pipePath, PACL *outDacl, PSECURITY_DESCRIPTOR *outSd);

int Builtin_Calc(wchar_t *args);
int Builtin_Echo(wchar_t *args);
int Builtin_Expr(wchar_t *args);
int Builtin_Set(wchar_t *args);
int Builtin_Setx(wchar_t *args);
int Builtin_Setlocal(wchar_t *args);
int Builtin_Endlocal(void);
int Builtin_Unset(wchar_t *args);
int Builtin_Export(wchar_t *args);
int Builtin_Alias(wchar_t *args);
int Builtin_Unalias(wchar_t *args);
int Builtin_Doskey(wchar_t *args);
int Builtin_Shift(wchar_t *args);
int Builtin_On(wchar_t *args);
int Builtin_Trap(wchar_t *args);
int Builtin_Call(wchar_t *args, bool defaultPosix);
int Builtin_Goto(wchar_t *args);
int Builtin_Gosub(wchar_t *args);
int Builtin_Return(wchar_t *args);
int Builtin_If(wchar_t *args);
int Builtin_For(wchar_t *args);
int Builtin_Test(wchar_t *args, bool bracketMode);
int Builtin_Prompt(wchar_t *args);
int Builtin_Path(wchar_t *args);
int Builtin_Verify(wchar_t *args);
int Builtin_Break(wchar_t *args);
int Builtin_Continue(wchar_t *args);
int Builtin_While(wchar_t *args);
int Builtin_Until(wchar_t *args);
int Builtin_Case(wchar_t *args);
int Builtin_Let(wchar_t *args);
int Builtin_Eval(wchar_t *args);
int Builtin_Readonly(wchar_t *args);
int Builtin_Getopts(wchar_t *args);
int Builtin_Sh(wchar_t *args);
int Builtin_Source(wchar_t *args);
int Builtin_Local(wchar_t *args);
bool IsReadonlyVar(const wchar_t *name);
void MarkReadonlyVar(const wchar_t *name);
bool ParseAndExecuteArrayAssign(const wchar_t *line);
int ExecutePosixForArith(const wchar_t *initExpr, const wchar_t *condExpr, const wchar_t *stepExpr, const wchar_t *loopBody);
int ExecuteScript(const wchar_t *filepath, const wchar_t *scriptArgs, bool isPosix);
int ExecuteScriptFromMemory(const wchar_t *memScript, bool isPosix);
bool ShellGetVariable(const wchar_t *name, wchar_t *outValue, size_t outSize);
bool ShellVariableExists(const wchar_t *name);
bool ShellVariableIsExported(const wchar_t *name);
bool ShellSetVariable(const wchar_t *name, const wchar_t *value, bool forceExport);
void ShellMarkExported(const wchar_t *name);
void ShellUnsetVariable(const wchar_t *name);
void *ShellSaveVariableState(void);
void ShellRestoreVariableState(void *savedState);
LPWCH ShellCreateProcessEnvironment(void);
void ShellDestroyProcessEnvironment(LPWCH environment);

/* Shell Function & POSIX Loop Architecture */
typedef struct ShellFunction {
    wchar_t name[128];
    wchar_t *body;
    bool used;
} ShellFunction;

extern int g_FunctionDepth;
extern bool g_FunctionReturnRequested;
extern int g_FunctionReturnCode;
extern int g_PosixLoopDepth;
extern bool g_PosixLoopBreak;
extern bool g_PosixLoopContinue;
extern int g_PosixLoopBreakLevels;
extern int g_PosixLoopContinueLevels;
extern bool g_PosixNounsetError;

ShellFunction *FindShellFunction(const wchar_t *name);
bool DefineShellFunction(const wchar_t *name, const wchar_t *body);
int ExecuteShellFunction(ShellFunction *fn, const wchar_t *args);
bool CheckFunctionDeclaration(const wchar_t *line, wchar_t *outName, size_t nameMax, const wchar_t **pAfterOpenBrace);
int ExecutePosixFor(const wchar_t *varName, const wchar_t *wordsStr, const wchar_t *loopBody);
int ExecutePosixWhileUntil(const wchar_t *condition, const wchar_t *loopBody, bool isUntil);
int ExecutePosixCase(const wchar_t *wordExpr, const wchar_t *clausesBody);

#endif /* CMDC_SCRIPT_ENGINE_H */
