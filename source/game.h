#ifndef OPENVIII_GAME_H
#define OPENVIII_GAME_H

#include "field_image.h"
#include "fs_archive.h"

enum { GAME_START_FIELD = 74, GAME_SAVE_SLOTS = 2, GAME_SAVES_PER_SLOT = 30 };

typedef struct {
    FsArchive fields;
    FsBuffer maplist, initial_state, script;
    uint16_t field_id, triangle;
    int16_t x, y;
    uint8_t direction;
    char field_name[32];
} Game;

typedef struct {
    uint16_t field, triangle;
    int16_t x, y;
    uint8_t direction;
} SavedField;

typedef enum { SAVE_OK, SAVE_MISSING, SAVE_INVALID, SAVE_UNSUPPORTED } SaveResult;

bool game_init(Game *game, const ZzzArchive *main);
void game_close(Game *game);
bool game_field(Game *game, uint16_t id, uint16_t triangle,
                uint16_t pixels[FIELD_WIDTH * FIELD_HEIGHT]);
void game_scan_saves(const char *root, bool slots[GAME_SAVE_SLOTS][GAME_SAVES_PER_SLOT]);
SaveResult game_read_save(const char *root, unsigned slot, unsigned index, SavedField *field);

#endif
