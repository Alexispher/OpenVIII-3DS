#ifndef OPENVIII_INFIRMARY_H
#define OPENVIII_INFIRMARY_H

#include "game.h"
#include "jsm.h"

typedef struct {
    uint16_t message, channel, x, y;
    uint16_t first_line, last_line, default_line, cancel_line;
    char text[256];
} InfirmaryQuestion;

typedef struct {
    uint16_t music_id, music_fade_ticks;
    uint8_t music_initial, music_target;
    uint16_t palette_fade_ticks, pause_ticks, place_id;
    uint8_t palette_from[3], palette_to[3];
    uint16_t next_actor, next_script, next_destination;
} InfirmaryEntry;

// Read the actual field entry scripts, stopping at the first synchronous actor
// request. The caller drives the entry color, music and timing on the console.
JsmResult infirmary_entry(const Game *game, const JsmField *startup, InfirmaryEntry *entry);
// Read the opening AASK arguments and its corresponding English field message.
// The script scheduler displays the question only when the AASK executes.
bool infirmary_opening_question(const Game *game, InfirmaryQuestion *question);

#endif
