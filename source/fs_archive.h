#ifndef OPENVIII_FS_ARCHIVE_H
#define OPENVIII_FS_ARCHIVE_H

#include "zzz.h"
#include <stddef.h>

typedef struct { uint8_t *data; size_t size; } FsBuffer;

typedef struct {
    FsBuffer index, names, contents;
    FILE *file;
    uint64_t base;
    size_t length;
} FsArchive;

uint16_t fs_u16(const uint8_t *p);
uint32_t fs_u32(const uint8_t *p);
void fs_buffer_free(FsBuffer *buffer);
bool fs_open_zzz(FsArchive *archive, const ZzzArchive *zzz, const char *stem);
bool fs_open_nested(FsArchive *archive, const FsArchive *parent, const char *stem);
void fs_close(FsArchive *archive);
bool fs_read(const FsArchive *archive, const char *basename, FsBuffer *result);
size_t fs_lzss(const uint8_t *data, size_t size, uint8_t *out, size_t capacity);

#endif
