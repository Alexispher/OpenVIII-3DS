/* Derived from OpenVIII Core/Archive/{ArchiveMap,FI,FL}.cs and Compression/LZSS.cs.
 * Copyright (c) 2019 OpenVIII team. MIT license in ../vendor/OpenVIII-LICENSE.
 * LZSS algorithm by Haruhiko Okumura (1989), freely distributable and modifiable.
 */
#include "fs_archive.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_FS_MEMBER = 12 * 1024 * 1024, MAX_FS_INDEX = 512 * 1024 };

uint16_t fs_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

uint32_t fs_u32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
        ((uint32_t)p[3] << 24);
}

void fs_buffer_free(FsBuffer *buffer)
{
    free(buffer->data);
    *buffer = (FsBuffer){0};
}

void fs_close(FsArchive *archive)
{
    fs_buffer_free(&archive->index);
    fs_buffer_free(&archive->names);
    fs_buffer_free(&archive->contents);
    *archive = (FsArchive){0};
}

static bool file_read(FILE *file, uint64_t offset, size_t size, uint8_t *out)
{
    return offset <= LONG_MAX && fseek(file, (long)offset, SEEK_SET) == 0 &&
        fread(out, 1, size, file) == size;
}

static bool read_range(const FsArchive *archive, size_t offset, size_t size, uint8_t *out)
{
    if (offset > archive->length || size > archive->length - offset) {
        return false;
    }
    if (archive->file) {
        return file_read(archive->file, archive->base + offset, size, out);
    }
    memcpy(out, archive->contents.data + offset, size);
    return true;
}

static bool read_zzz_buffer(const ZzzArchive *zzz, const char *name, FsBuffer *buffer)
{
    ZzzEntry entry;
    if (!zzz_find(zzz, name, &entry) || !entry.size || entry.size > MAX_FS_INDEX) {
        return false;
    }
    buffer->data = malloc(entry.size);
    buffer->size = entry.size;
    return buffer->data && file_read(zzz->file, entry.offset, entry.size, buffer->data);
}

static bool make_name(char name[128], const char *stem, const char *ext)
{
    const int length = snprintf(name, 128, "%s.%s", stem, ext);
    return length > 0 && length < 128;
}

static bool valid_index(const FsArchive *archive)
{
    return archive->length && archive->index.size && archive->index.size % 12 == 0 &&
        archive->index.size <= MAX_FS_INDEX && archive->names.size &&
        archive->names.size <= MAX_FS_INDEX;
}

bool fs_open_zzz(FsArchive *archive, const ZzzArchive *zzz, const char *stem)
{
    FsArchive opened = {0};
    char name[128];
    ZzzEntry entry;
    if (!make_name(name, stem, "fs") || !zzz_find(zzz, name, &entry)) {
        return false;
    }
    opened.file = zzz->file;
    opened.base = entry.offset;
    opened.length = entry.size;
    if (!make_name(name, stem, "fi") || !read_zzz_buffer(zzz, name, &opened.index) ||
        !make_name(name, stem, "fl") || !read_zzz_buffer(zzz, name, &opened.names) ||
        !valid_index(&opened)) {
        fs_close(&opened);
        return false;
    }
    *archive = opened;
    return true;
}

bool fs_open_nested(FsArchive *archive, const FsArchive *parent, const char *stem)
{
    FsArchive opened = {0};
    char name[128];
    if (!make_name(name, stem, "fi") || !fs_read(parent, name, &opened.index) ||
        !make_name(name, stem, "fl") || !fs_read(parent, name, &opened.names) ||
        !make_name(name, stem, "fs") || !fs_read(parent, name, &opened.contents)) {
        fs_close(&opened);
        return false;
    }
    opened.length = opened.contents.size;
    if (!valid_index(&opened)) {
        fs_close(&opened);
        return false;
    }
    *archive = opened;
    return true;
}

static unsigned fold(unsigned c)
{
    return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c;
}

static bool find_member(const FsArchive *archive, const char *basename, const uint8_t **record)
{
    const size_t wanted = strlen(basename);
    const uint8_t *name = archive->names.data;
    size_t left = archive->names.size;
    for (size_t i = 0; i < archive->index.size; i += 12) {
        if (!left) {
            return false;
        }
        const uint8_t *newline = memchr(name, '\n', left);
        const size_t line = newline ? (size_t)(newline - name) : left;
        size_t end = line;
        if (end && name[end - 1] == '\r') {
            --end;
        }
        size_t start = end;
        while (start && name[start - 1] != '\\' && name[start - 1] != '/') {
            --start;
        }
        if (end - start == wanted) {
            size_t j = 0;
            while (j < wanted && fold(name[start + j]) == fold((uint8_t)basename[j])) {
                ++j;
            }
            if (j == wanted && fs_u32(archive->index.data + i)) {
                if (*record) {
                    return false;
                }
                *record = archive->index.data + i;
            }
        }
        const size_t consumed = line + (newline != NULL);
        name += consumed;
        left -= consumed;
    }
    return *record != NULL;
}

size_t fs_lzss(const uint8_t *data, size_t size, uint8_t *out, size_t capacity)
{
    uint8_t window[4096] = {0};
    size_t cursor = 4096 - 18, src = 0, dst = 0;
    while (src < size) {
        const unsigned flags = data[src++];
        for (unsigned bit = 0; bit < 8 && src < size; ++bit) {
            if (flags & (1u << bit)) {
                if (dst == capacity) {
                    return 0;
                }
                out[dst++] = window[cursor] = data[src++];
                cursor = (cursor + 1) & 4095;
            } else {
                if (size - src < 2) {
                    return 0;
                }
                const unsigned lo = data[src++], hi = data[src++];
                unsigned from = lo | ((hi & 0xf0) << 4);
                const size_t count = (hi & 15) + 3;
                if (count > capacity - dst) {
                    return 0;
                }
                for (size_t i = 0; i < count; ++i) {
                    out[dst++] = window[cursor] = window[from];
                    cursor = (cursor + 1) & 4095;
                    from = (from + 1) & 4095;
                }
            }
        }
    }
    return dst;
}

static bool lz4_count(const uint8_t **input, const uint8_t *end, size_t *count)
{
    if (*count != 15) {
        return true;
    }
    unsigned next;
    do {
        if (*input == end) {
            return false;
        }
        next = *(*input)++;
        *count += next;
    } while (next == 255);
    return true;
}

static bool lz4_block(const uint8_t *input, size_t size, uint8_t *out, size_t expected)
{
    const uint8_t *end = input + size;
    size_t pos = 0;
    while (input < end) {
        const unsigned token = *input++;
        size_t literal = token >> 4;
        if (!lz4_count(&input, end, &literal) || literal > (size_t)(end - input) ||
            literal > expected - pos) {
            return false;
        }
        memcpy(out + pos, input, literal);
        pos += literal;
        input += literal;
        if (input == end) {
            return pos == expected;
        }
        if (end - input < 2) {
            return false;
        }
        const size_t offset = fs_u16(input);
        input += 2;
        size_t match = token & 15;
        if (!offset || offset > pos || !lz4_count(&input, end, &match) ||
            match + 4 > expected - pos) {
            return false;
        }
        for (size_t i = 0; i < match + 4; ++i, ++pos) {
            out[pos] = out[pos - offset];
        }
    }
    return false;
}

static bool read_compressed(const FsArchive *archive, size_t offset, uint32_t codec,
                            size_t span, FsBuffer *out)
{
    uint8_t header[12];
    const size_t header_size = codec == 1 ? 4 : sizeof(header);
    if ((codec != 1 && codec != 2) || header_size > span ||
        !read_range(archive, offset, header_size, header)) {
        return false;
    }
    const size_t stored = fs_u32(header);
    if (stored <= header_size - 4 || stored > MAX_FS_MEMBER || stored > span - 4 ||
        (codec == 2 && (memcmp(header + 4, "4ZL_", 4) || fs_u32(header + 8) != out->size))) {
        return false;
    }
    const size_t packed_size = stored - (header_size - 4);
    uint8_t *packed = malloc(packed_size);
    const bool ok = packed && read_range(archive, offset + header_size, packed_size, packed) &&
        (codec == 1 ? fs_lzss(packed, packed_size, out->data, out->size) == out->size :
            lz4_block(packed, packed_size, out->data, out->size));
    free(packed);
    return ok;
}

bool fs_read(const FsArchive *archive, const char *basename, FsBuffer *result)
{
    const uint8_t *record = NULL;
    if (!find_member(archive, basename, &record)) {
        return false;
    }
    const size_t size = fs_u32(record), offset = fs_u32(record + 4);
    const uint32_t codec = fs_u32(record + 8);
    if (size > MAX_FS_MEMBER || offset >= archive->length) {
        return false;
    }
    size_t end = archive->length;
    for (size_t i = 0; i < archive->index.size; i += 12) {
        const uint8_t *other = archive->index.data + i;
        const size_t next = fs_u32(other + 4);
        if (fs_u32(other) && next > offset && next < end) {
            end = next;
        }
    }
    FsBuffer out = {malloc(size), size};
    if (!out.data || !(codec ? read_compressed(archive, offset, codec, end - offset, &out) :
                       size <= end - offset && read_range(archive, offset, size, out.data))) {
        fs_buffer_free(&out);
        return false;
    }
    *result = out;
    return true;
}
