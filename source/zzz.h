#ifndef OPENVIII_ZZZ_H
#define OPENVIII_ZZZ_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
    FILE *file;
    uint32_t count;
    uint64_t length;
    uint64_t directory_end;
} ZzzArchive;

typedef struct {
    uint64_t offset;
    uint32_t size;
} ZzzEntry;

// The caller owns the stream and serializes access.
bool zzz_open(ZzzArchive *archive, FILE *file);
// Compare a full archive path, folding ASCII case and directory separators.
bool zzz_find(const ZzzArchive *archive, const char *path, ZzzEntry *result);

#endif
