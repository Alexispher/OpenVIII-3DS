/* Derived from OpenVIII Core/{Field/Initializer,Field/Archive,Saves/Saves,Saves/Saves.Data}.cs.
 * Copyright (c) 2019 OpenVIII team. MIT license in ../vendor/OpenVIII-LICENSE.
 */
#include "game.h"

#include <dirent.h>
#include <string.h>

bool game_init(Game *game, const ZzzArchive *main)
{
    FsArchive mapdata = {0}, boot = {0};
    const bool ok = fs_open_zzz(&game->fields, main, "data/field") &&
        fs_open_nested(&mapdata, &game->fields, "mapdata") &&
        fs_read(&mapdata, "maplist", &game->maplist) &&
        fs_open_zzz(&boot, main, "data/lang-en/main") &&
        fs_read(&boot, "init.out", &game->initial_state);
    fs_close(&boot);
    fs_close(&mapdata);
    if (!ok) {
        game_close(game);
    }
    return ok;
}

void game_close(Game *game)
{
    fs_buffer_free(&game->script);
    fs_buffer_free(&game->initial_state);
    fs_buffer_free(&game->maplist);
    fs_close(&game->fields);
}

static bool get_field_name(const FsBuffer *maplist, uint16_t id, char name[32])
{
    const uint8_t *start = maplist->data;
    size_t remaining = maplist->size;
    while (id--) {
        const uint8_t *newline = memchr(start, '\n', remaining);
        if (!newline) {
            return false;
        }
        remaining -= (size_t)(newline + 1 - start);
        start = newline + 1;
    }
    const uint8_t *newline = memchr(start, '\n', remaining);
    size_t length = newline ? (size_t)(newline - start) : remaining;
    if (length && start[length - 1] == '\r') {
        --length;
    }
    if (!length || length >= 32) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        const uint8_t c = start[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
        name[i] = (char)c;
    }
    name[length] = '\0';
    return true;
}

bool game_field(Game *game, uint16_t id, uint16_t triangle,
                uint16_t pixels[FIELD_WIDTH * FIELD_HEIGHT])
{
    char name[32], member[40];
    FsArchive field = {0};
    FsBuffer mim = {0}, map = {0}, script = {0};
    if (!get_field_name(&game->maplist, id, name) ||
        !fs_open_nested(&field, &game->fields, name)) {
        return false;
    }
    snprintf(member, sizeof(member), "%s_en.jsm", name);
    if (!fs_read(&field, member, &script)) {
        snprintf(member, sizeof(member), "%s.jsm", name);
        fs_read(&field, member, &script);
    }
    snprintf(member, sizeof(member), "%s.mim", name);
    bool ok = fs_read(&field, member, &mim);
    snprintf(member, sizeof(member), "%s.map", name);
    ok = ok && fs_read(&field, member, &map) &&
        field_render(mim.data, mim.size, map.data, map.size, pixels);
    fs_buffer_free(&mim);
    fs_buffer_free(&map);
    fs_close(&field);
    if (!ok) {
        fs_buffer_free(&script);
        return false;
    }
    fs_buffer_free(&game->script);
    game->script = script;
    game->field_id = id;
    game->triangle = triangle;
    game->x = game->y = 0;
    game->direction = 0;
    memcpy(game->field_name, name, strlen(name) + 1);
    return true;
}

void game_scan_saves(const char *root, bool slots[GAME_SAVE_SLOTS][GAME_SAVES_PER_SLOT])
{
    memset(slots, 0, GAME_SAVE_SLOTS * sizeof(*slots));
    char path[128];
    snprintf(path, sizeof(path), "%ssaves", root);
    DIR *dir = opendir(path);
    if (!dir) {
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        unsigned slot, index;
        int length = 0;
        if (sscanf(entry->d_name, "slot%1u_save%2u.ff8%n", &slot, &index, &length) == 2 &&
            length && entry->d_name[length] == '\0' && slot >= 1 && slot <= GAME_SAVE_SLOTS &&
            index >= 1 && index <= GAME_SAVES_PER_SLOT) {
            char canonical[24];
            snprintf(canonical, sizeof(canonical), "slot%u_save%02u.ff8", slot, index);
            slots[slot - 1][index - 1] = strcmp(entry->d_name, canonical) == 0 ||
                slots[slot - 1][index - 1];
        }
    }
    closedir(dir);
}

SaveResult game_read_save(const char *root, unsigned slot, unsigned index, SavedField *field)
{
    // OpenVIII reads the PC payload at 0x184, skipping the first four bytes of its
    // save block. The offsets documented by Saves.Data are relative to that block.
    enum { PC_BASE = 0x180, MODULE = PC_BASE + 0xd50, FIELD_VARS = PC_BASE + 0xd70 };
    if (slot >= GAME_SAVE_SLOTS || index >= GAME_SAVES_PER_SLOT) {
        return SAVE_MISSING;
    }
    char path[128];
    snprintf(path, sizeof(path), "%ssaves/slot%u_save%02u.ff8", root, slot + 1, index + 1);
    FILE *file = fopen(path, "rb");
    if (!file) {
        return SAVE_MISSING;
    }
    uint8_t encoded[8192];
    const size_t read = fread(encoded, 1, sizeof(encoded), file);
    const bool eof = feof(file) && !ferror(file);
    fclose(file);
    if (!eof || read < 5 || fs_u32(encoded) != read - 4) {
        return SAVE_INVALID;
    }
    uint8_t data[8192];
    const size_t size = fs_lzss(encoded + 4, read - 4, data, sizeof(data));
    if (size < FIELD_VARS + 4 || memcmp(data + FIELD_VARS, "FF-8", 4)) {
        return SAVE_INVALID;
    }
    if (fs_u16(data + MODULE) != 1) {
        return SAVE_UNSUPPORTED;
    }
    *field = (SavedField){
        .field = fs_u16(data + MODULE + 2), .triangle = fs_u16(data + MODULE + 18),
        .x = (int16_t)fs_u16(data + MODULE + 6), .y = (int16_t)fs_u16(data + MODULE + 12),
        .direction = data[MODULE + 24],
    };
    return SAVE_OK;
}
