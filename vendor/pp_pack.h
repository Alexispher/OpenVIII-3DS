#ifndef PP_PACK_H
#define PP_PACK_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Caller owns the stream and destination buffer. No heap allocations. */
typedef struct { FILE *file; uint64_t base; uint32_t count, length; } PPPack;
typedef struct { uint32_t id, offset, size, crc; } PPPackRecord;
int pp_pack_open(PPPack *pack, FILE *file);
/* Open a pack stored inside a validated byte range in a larger file. */
int pp_pack_open_range(PPPack *pack, FILE *file, uint64_t offset, uint32_t size);
/* Cache the validated directory in caller-owned storage for streaming. Pass
 * offset=0 and size=0 for a whole file. No memory is allocated. */
int pp_pack_open_indexed(PPPack *pack, FILE *file, uint64_t offset, uint32_t size,
                         PPPackRecord *records, size_t capacity);
/* Returns 1 on success, 0 on missing/corrupt/oversize resource or I/O failure.
 * A failed read may have modified dst. Never consume dst unless it succeeds.
 * Caller serializes access to the shared FILE. */
int pp_pack_size(PPPack *pack, uint32_t id, uint32_t *size);
int pp_pack_read(PPPack *pack, uint32_t id, void *dst, size_t capacity);
int pp_pack_read_entry(PPPack *pack, const PPPackRecord *record, void *dst, size_t capacity);
#endif
