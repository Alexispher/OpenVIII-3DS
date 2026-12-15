#include "pp_pack.h"
#include <string.h>

#define HEADER 12u
#define ENTRY 48u
#define MAX_ENTRIES 4096u
#define MAX_ASSET (32u * 1024u * 1024u)
#define MAX_PACK 0x7fffffffu

static uint32_t le32(const unsigned char *b) {
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}
static int valid_entry(const PPPack *p, const PPPackRecord *r) {
    return r->id && r->size && r->size <= MAX_ASSET &&
           r->offset >= HEADER + p->count * ENTRY && r->offset <= p->length &&
           r->size <= p->length - r->offset;
}
static int next_entry(PPPack *p, PPPackRecord *r) {
    unsigned char b[ENTRY];
    if (fread(b, 1, ENTRY, p->file) != ENTRY) return 0;
    r->id = le32(b); r->offset = le32(b + 4);
    r->size = le32(b + 8); r->crc = le32(b + 12);
    return valid_entry(p, r);
}
static int at(PPPack *p, uint32_t i, PPPackRecord *r) {
    return p && p->file && i < p->count &&
        !fseek(p->file, (long)(p->base + HEADER + i * ENTRY), SEEK_SET) && next_entry(p, r);
}
static int open_pack(PPPack *p, FILE *file, uint64_t base, uint32_t size, int whole_file,
                     PPPackRecord *records, size_t capacity) {
    unsigned char h[HEADER];
    long length;
    uint32_t i, prev = 0;
    PPPackRecord r;
    if (!p) return 0;
    memset(p, 0, sizeof(*p));
    if (!file || fseek(file, 0, SEEK_END) || (length = ftell(file)) < (long)HEADER) return 0;
    if (whole_file) {
        if ((uint64_t)length > MAX_PACK) return 0;
        size = (uint32_t)length;
    }
    if (size < HEADER || size > MAX_PACK || base > (uint64_t)length ||
        size > (uint64_t)length - base || fseek(file, (long)base, SEEK_SET) ||
        fread(h, 1, HEADER, file) != HEADER || memcmp(h, "PPPACK1\0", 8)) return 0;
    p->count = le32(h + 8); p->length = size; p->file = file; p->base = base;
    if (!p->count || p->count > MAX_ENTRIES || HEADER + p->count * ENTRY > p->length ||
        (records && p->count > capacity)) goto bad;
    for (i = 0; i < p->count; ++i) {
        if (!next_entry(p, &r) || r.id <= prev) goto bad;
        prev = r.id;
        if (records) records[i] = r;
    }
    return 1;
bad:
    memset(p, 0, sizeof(*p)); return 0;
}
int pp_pack_open(PPPack *p, FILE *file) {
    return open_pack(p, file, 0, 0, 1, NULL, 0);
}
int pp_pack_open_range(PPPack *p, FILE *file, uint64_t base, uint32_t size) {
    return open_pack(p, file, base, size, 0, NULL, 0);
}
int pp_pack_open_indexed(PPPack *p, FILE *file, uint64_t base, uint32_t size,
                         PPPackRecord *records, size_t capacity) {
    return records && open_pack(p, file, base, size, base == 0 && size == 0, records, capacity);
}
static int find(PPPack *p, uint32_t id, PPPackRecord *r) {
    uint32_t lo = 0, hi;
    if (!p || !p->file || !id) return 0;
    hi = p->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (!at(p, mid, r)) return 0;
        if (r->id == id) return 1;
        if (r->id < id) lo = mid + 1; else hi = mid;
    }
    return 0;
}
int pp_pack_size(PPPack *p, uint32_t id, uint32_t *size) {
    PPPackRecord r;
    if (!size || !find(p, id, &r)) return 0;
    *size = r.size; return 1;
}
int pp_pack_read(PPPack *p, uint32_t id, void *dst, size_t capacity) {
    PPPackRecord r;
    return find(p, id, &r) && pp_pack_read_entry(p, &r, dst, capacity);
}
int pp_pack_read_entry(PPPack *p, const PPPackRecord *r, void *dst, size_t capacity) {
    /* Two four-bit lookups replace eight bit steps per byte during streaming. */
    static const uint32_t crc_nibble[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu,
    };
    uint32_t crc = 0xffffffffu, i;
    unsigned char *bytes = dst;
    if (!p || !p->file || !r || !dst || !valid_entry(p, r) || r->size > capacity ||
        fseek(p->file, (long)(p->base + r->offset), SEEK_SET) ||
        fread(dst, 1, r->size, p->file) != r->size) return 0;
    for (i = 0; i < r->size; ++i) {
        crc ^= bytes[i];
        crc = (crc >> 4) ^ crc_nibble[crc & 15u];
        crc = (crc >> 4) ^ crc_nibble[crc & 15u];
    }
    return (crc ^ 0xffffffffu) == r->crc;
}
