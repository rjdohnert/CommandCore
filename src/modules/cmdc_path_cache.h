/*
 * CommandCore bounded, thread-safe path translation and glob cache.
 */

#ifndef CMDC_PATH_CACHE_H
#define CMDC_PATH_CACHE_H

#include "cmdc_core.h"

typedef struct CmdcPathCacheStats {
    size_t pathHits;
    size_t pathMisses;
    size_t globHits;
    size_t globMisses;
    size_t pathEntries;
    size_t globEntries;
    size_t globBytes;
    size_t generation;
} CmdcPathCacheStats;

typedef bool (*CmdcPathCacheGlobSink)(void *context, const wchar_t *path);

bool CmdcPathCacheTranslate(const wchar_t *path, wchar_t *output, size_t outputSize);
int CmdcPathCacheGlob(const wchar_t *pattern, CmdcPathCacheGlobSink sink, void *context);
void CmdcPathCacheInvalidate(void);
void CmdcPathCacheInvalidateCurrentDirectory(void);
void CmdcPathCacheReset(void);
void CmdcPathCacheGetStats(CmdcPathCacheStats *stats);

#endif /* CMDC_PATH_CACHE_H */
