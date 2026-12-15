/*
 * Derived from OpenVIII's Core/Field/Background implementation.
 * Copyright (c) 2019 OpenVIII team. MIT license in ../vendor/OpenVIII-LICENSE.
 */
#include "field_image.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

enum {
    TILE_SIZE = 16, TILE_BYTES = 16, MAX_TILES = 8192,
    PALETTE_BYTES = 512, PAGE_BYTES = 128, PAGE_HEIGHT = 256,
    HALF_ADD = 0, ADD = 1, SUBTRACT = 2, QUARTER_ADD = 3, OPAQUE = 4,
};

typedef struct {
    int x, y;
    unsigned z, index;
    unsigned source_x, source_y, page, depth, palette, blend;
} Tile;

typedef struct {
    unsigned palettes, skipped_palettes, pages;
} MimLayout;

static uint16_t read_le16(const uint8_t *bytes)
{
    return (uint16_t)(bytes[0] | (unsigned)bytes[1] << 8);
}

static int signed_le16(const uint8_t *bytes)
{
    const unsigned value = read_le16(bytes);
    return value <= INT16_MAX ? (int)value : (int)value - 65536;
}

static int draw_order(const void *a, const void *b)
{
    const Tile *left = a, *right = b;
    if (left->z != right->z) {
        return (int)right->z - (int)left->z;
    }
    return (int)right->index - (int)left->index;
}

static unsigned pixel_offset(unsigned x, unsigned depth)
{
    return depth == 0 ? x / 2 : x << (depth - 1);
}

static bool tile_in_bounds(const Tile *tile, const MimLayout *layout, size_t mim_size)
{
    if (tile->blend > OPAQUE || tile->depth > 2 || tile->source_y + TILE_SIZE > PAGE_HEIGHT) {
        return false;
    }
    const unsigned x = tile->source_x + TILE_SIZE - 1;
    const unsigned y = tile->source_y + TILE_SIZE - 1;
    const size_t end = layout->palettes * PALETTE_BYTES +
        (y * layout->pages + tile->page) * PAGE_BYTES + pixel_offset(x, tile->depth) +
        (tile->depth == 2 ? 2 : 1);
    return end <= mim_size;
}

static uint16_t tile_color(const uint8_t *mim, const MimLayout *layout, const Tile *tile,
                           unsigned x, unsigned y)
{
    const unsigned true_x = tile->source_x + x;
    const unsigned true_y = tile->source_y + y;
    const size_t offset = layout->palettes * PALETTE_BYTES +
        (true_y * layout->pages + tile->page) * PAGE_BYTES + pixel_offset(true_x, tile->depth);
    if (tile->depth == 2) {
        return read_le16(mim + offset);
    }
    unsigned color_key = mim[offset];
    if (tile->depth == 0) {
        color_key = (color_key >> (4 * (true_x & 1))) & 15;
    }
    const size_t palette = (tile->palette + layout->skipped_palettes) * PALETTE_BYTES;
    return read_le16(mim + palette + color_key * 2);
}

static unsigned blend_channel(unsigned old, unsigned value, unsigned mode, unsigned max)
{
    if (mode == SUBTRACT) {
        return old > value ? old - value : 0;
    }
    const unsigned shift = mode == QUARTER_ADD ? 2 : mode == HALF_ADD ? 1 : 0;
    value = old + (value >> shift);
    return value > max ? max : value;
}

static uint16_t compose(uint16_t old, uint16_t color, unsigned mode)
{
    unsigned red = color & 31;
    unsigned green = (color >> 5) & 31;
    unsigned blue = (color >> 10) & 31;
    green = (green << 1) | (green >> 4);
    if (mode != OPAQUE) {
        red = blend_channel(old >> 11, red, mode, 31);
        green = blend_channel((old >> 5) & 63, green, mode, 63);
        blue = blend_channel(old & 31, blue, mode, 31);
    }
    return (uint16_t)((red << 11) | (green << 5) | blue);
}

bool field_render(const uint8_t *mim, size_t mim_size,
                  const uint8_t *map, size_t map_size,
                  uint16_t pixels[FIELD_WIDTH * FIELD_HEIGHT])
{
    static const MimLayout layouts[] = {{24, 8, 13}, {16, 0, 12}};
    const MimLayout *layout = NULL;
    for (size_t i = 0; i < sizeof(layouts) / sizeof(layouts[0]); ++i) {
        const MimLayout *candidate = &layouts[i];
        if (mim_size == candidate->palettes * PALETTE_BYTES +
                        candidate->pages * PAGE_BYTES * PAGE_HEIGHT) {
            layout = candidate;
            break;
        }
    }
    if (!mim || !map || !pixels || !layout || map_size < TILE_BYTES ||
        map_size > (MAX_TILES + 1) * TILE_BYTES) {
        return false;
    }

    Tile *tiles = malloc(map_size / TILE_BYTES * sizeof(*tiles));
    if (!tiles) {
        return false;
    }
    size_t count = 0;
    int left = INT_MAX, top = INT_MAX, right = INT_MIN, bottom = INT_MIN;
    const bool type1 = layout == &layouts[0];
    for (size_t pos = 0; pos < map_size; pos += TILE_BYTES) {
        if (map_size - pos < 2) {
            free(tiles);
            return false;
        }
        const uint8_t *record = map + pos;
        const int x = signed_le16(record);
        if (x == INT16_MAX) {
            break;
        }
        if (map_size - pos < TILE_BYTES) {
            free(tiles);
            return false;
        }
        const unsigned flags = read_le16(record + (type1 ? 6 : 10));
        if (!(flags & 0x10) || (record[14] != 255 && record[15] != 0)) {
            continue;
        }
        const Tile tile = {
            .x = x, .y = signed_le16(record + 2), .index = (unsigned)(pos / TILE_BYTES),
            .z = read_le16(record + (type1 ? 4 : 8)),
            .source_x = type1 ? record[10] : read_le16(record + 4),
            .source_y = type1 ? record[11] : read_le16(record + 6),
            .page = flags & 15, .depth = (flags >> 7) & 3,
            .palette = (read_le16(record + (type1 ? 8 : 12)) >> 6) & 15,
            .blend = type1 ? record[13] : (flags & 0x20) ? ADD : OPAQUE,
        };
        if (!tile_in_bounds(&tile, layout, mim_size)) {
            free(tiles);
            return false;
        }
        tiles[count++] = tile;
        if (left > tile.x) left = tile.x;
        if (top > tile.y) top = tile.y;
        if (right < tile.x + TILE_SIZE) right = tile.x + TILE_SIZE;
        if (bottom < tile.y + TILE_SIZE) bottom = tile.y + TILE_SIZE;
    }
    if (!count) {
        free(tiles);
        return false;
    }
    qsort(tiles, count, sizeof(*tiles), draw_order);

    const int width = right - left, height = bottom - top;
    int fit_width = width, fit_height = height;
    if (width > FIELD_WIDTH || height > FIELD_HEIGHT) {
        if (width * FIELD_HEIGHT >= height * FIELD_WIDTH) {
            fit_width = FIELD_WIDTH;
            fit_height = height * FIELD_WIDTH / width;
        } else {
            fit_width = width * FIELD_HEIGHT / height;
            fit_height = FIELD_HEIGHT;
        }
    }
    if (!fit_width || !fit_height) {
        free(tiles);
        return false;
    }
    int sample_x[FIELD_WIDTH], sample_y[FIELD_HEIGHT];
    for (int x = 0; x < fit_width; ++x) sample_x[x] = x * width / fit_width + left;
    for (int y = 0; y < fit_height; ++y) sample_y[y] = y * height / fit_height + top;
    memset(pixels, 0, FIELD_WIDTH * FIELD_HEIGHT * sizeof(*pixels));
    uint16_t *centered = pixels + (FIELD_HEIGHT - fit_height) / 2 * FIELD_WIDTH +
                        (FIELD_WIDTH - fit_width) / 2;

    for (size_t i = 0; i < count; ++i) {
        const Tile *tile = &tiles[i];
        const int min_x = ((tile->x - left) * fit_width + width - 1) / width;
        const int max_x = ((tile->x - left + TILE_SIZE) * fit_width + width - 1) / width;
        const int min_y = ((tile->y - top) * fit_height + height - 1) / height;
        const int max_y = ((tile->y - top + TILE_SIZE) * fit_height + height - 1) / height;
        for (int y = min_y; y < max_y; ++y) {
            for (int x = min_x; x < max_x; ++x) {
                const uint16_t color = tile_color(mim, layout, tile,
                    (unsigned)(sample_x[x] - tile->x), (unsigned)(sample_y[y] - tile->y));
                if (color) {
                    uint16_t *dest = centered + y * FIELD_WIDTH + x;
                    *dest = compose(*dest, color, tile->blend);
                }
            }
        }
    }
    free(tiles);
    return true;
}
