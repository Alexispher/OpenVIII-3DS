/*
 * Derived from OpenVIII's Core/Archive/ZZZ/{Header,FileData}.cs.
 * Copyright (c) 2019 OpenVIII team. MIT license in ../vendor/OpenVIII-LICENSE.
 */
#include "zzz.h"

#include <string.h>

enum { MAX_PATH_BYTES = 1024, MAX_ENTRIES = 131072 };

static uint32_t read_le32(const unsigned char *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
        ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static bool read_entry(FILE *file, char *name, ZzzEntry *entry)
{
    unsigned char data[12];
    if (fread(data, 1, 4, file) != 4) {
        return false;
    }
    const uint32_t size = read_le32(data);
    if (size == 0 || size > MAX_PATH_BYTES ||
        fread(name, 1, size, file) != size || memchr(name, 0, size) ||
        fread(data, 1, sizeof(data), file) != sizeof(data)) {
        return false;
    }
    name[size] = '\0';
    entry->offset = read_le32(data) | ((uint64_t)read_le32(data + 4) << 32);
    entry->size = read_le32(data + 8);
    return true;
}

bool zzz_open(ZzzArchive *archive, FILE *file)
{
    *archive = (ZzzArchive){0};
    unsigned char header[4];
    long length;
    if (!file || fseek(file, 0, SEEK_END) || (length = ftell(file)) < 4 ||
        fseek(file, 0, SEEK_SET) || fread(header, 1, sizeof(header), file) != sizeof(header)) {
        return false;
    }

    const uint64_t file_length = (uint64_t)length;
    const uint32_t count = read_le32(header);
    if (count == 0 || count > MAX_ENTRIES || count > (file_length - 4) / 17) {
        return false;
    }
    uint64_t first_payload = file_length;
    for (uint32_t i = 0; i < count; ++i) {
        char name[MAX_PATH_BYTES + 1];
        ZzzEntry entry;
        if (!read_entry(file, name, &entry) || entry.offset > file_length ||
            entry.size > file_length - entry.offset) {
            return false;
        }
        if (entry.offset < first_payload) {
            first_payload = entry.offset;
        }
    }

    const long directory_end = ftell(file);
    if (directory_end < 0 || (uint64_t)directory_end > first_payload) {
        return false;
    }
    *archive = (ZzzArchive){file, count, file_length, (uint64_t)directory_end};
    return true;
}

static unsigned char path_byte(unsigned char byte)
{
    if (byte >= 'A' && byte <= 'Z') {
        return byte + ('a' - 'A');
    }
    return byte == '\\' ? '/' : byte;
}

static bool same_path(const char *left, const char *right)
{
    while (*left && path_byte(*left) == path_byte(*right)) {
        ++left;
        ++right;
    }
    return *left == *right;
}

bool zzz_find(const ZzzArchive *archive, const char *path, ZzzEntry *result)
{
    if (!archive->file || !path || !*path || !result ||
        fseek(archive->file, 4, SEEK_SET)) {
        return false;
    }
    bool found = false;
    for (uint32_t i = 0; i < archive->count; ++i) {
        char name[MAX_PATH_BYTES + 1];
        ZzzEntry entry;
        if (!read_entry(archive->file, name, &entry) ||
            entry.offset < archive->directory_end || entry.offset > archive->length ||
            entry.size > archive->length - entry.offset) {
            return false;
        }
        const long position = ftell(archive->file);
        if (position < 0 || (uint64_t)position > archive->directory_end) {
            return false;
        }
        if (same_path(name, path)) {
            if (found) {
                return false;
            }
            *result = entry;
            found = true;
        }
    }
    return found;
}
