/* Based on OpenVIII Core/Field/JSM source: group format, service operations and
 * stack conventions. Copyright (c) 2019 OpenVIII team. MIT license.
 */
#include "infirmary.h"

#include <string.h>

enum {
    INFIRMARY_FIELD = 180, BUILTIN_ENTRY = 54, LBL = 5, REQEW = 22, WAIT = 60,
    FADEIN = 165, MUSICCHANGE = 180, MUSICLOAD = 181, MUSICVOL = 192,
    MUSICVOLTRANS = 193, DCOLADD = 233, FCOLADD = 237, COLSYNC = 239,
    SETPLACE = 307, PREMAPJUMP2 = 374, ASK_ACTOR_SCRIPT = 49, AASK = 111,
    PSHN_L = 7,
};

typedef struct { const uint8_t *data; size_t size; } ScriptSection;
typedef struct {
    InfirmaryEntry entry;
    bool music_loaded, music_running, color_started, actor_requested;
    uint16_t music_pending;
} EntryRun;

static bool get_section(const FsBuffer *source, unsigned label, ScriptSection *section)
{
    if (!source->data || source->size < 8) return false;
    const uint8_t *file = source->data;
    const unsigned groups = file[0] + file[1] + file[2] + file[3];
    const unsigned scripts = fs_u16(file + 4), operations = fs_u16(file + 6);
    if (!groups || scripts < 8 + 2 * groups || operations < scripts ||
        operations > source->size || (source->size - operations) % 4) return false;

    unsigned index = 0, entry_in_group = 0;
    bool found = false;
    for (unsigned i = 0; i < groups; ++i) {
        const unsigned group = fs_u16(file + 8 + 2 * i);
        const unsigned first = group >> 7, count = (group & 127u) + 1;
        if (first + count <= label) index += count;
        if (first > label || label - first >= count) continue;
        if (found) return false;
        found = true;
        entry_in_group = label - first;
    }
    if (!found) return false;
    index += entry_in_group;
    if (2 * (index + 2) > operations - scripts) return false;
    const unsigned start = fs_u16(file + scripts + 2 * index) & 0x7fff;
    const unsigned end = fs_u16(file + scripts + 2 * (index + 1)) & 0x7fff;
    if (start >= end || end > (source->size - operations) / 4) return false;
    const uint8_t *start_op = file + operations + 4 * start;
    if (start_op[3] != LBL || start_op[2] || fs_u16(start_op) != label) return false;
    *section = (ScriptSection){start_op, 4 * (end - start)};
    return true;
}

static bool parameters(JsmMachine *machine, unsigned length, uint16_t *args)
{
    if (machine->depth < length) return false;
    const unsigned base = machine->depth - length;
    for (unsigned i = 0; i < length; ++i) {
        int64_t value = machine->stack[base + i];
        if (value < 0 || value > UINT16_MAX) return false;
        args[i] = (uint16_t)value;
    }
    machine->depth = base;
    return true;
}

static JsmResult entry_op(JsmMachine *machine, unsigned opcode, int parameter,
                          void *context, bool *stop)
{
    EntryRun *run = context;
    InfirmaryEntry *entry = &run->entry;
    uint16_t args[7];
    switch (opcode) {
    case MUSICLOAD:
        if (!parameters(machine, 1, args)) return JSM_INVALID;
        run->music_pending = args[0];
        run->music_loaded = true;
        break;
    case MUSICCHANGE:
        if (!run->music_loaded) return JSM_INVALID;
        entry->music_id = run->music_pending;
        run->music_running = true;
        break;
    case MUSICVOL:
        if (!parameters(machine, 2, args) || args[0] || args[1] > 127) return JSM_INVALID;
        entry->music_initial = entry->music_target = (uint8_t)args[1];
        break;
    case MUSICVOLTRANS:
        if (!parameters(machine, 3, args) || args[0] || args[2] > 127) return JSM_INVALID;
        entry->music_fade_ticks = args[1];
        entry->music_target = (uint8_t)args[2];
        break;
    case DCOLADD:
    case FCOLADD: {
        const unsigned count = opcode == DCOLADD ? 3 : 7;
        if (!parameters(machine, count, args)) return JSM_INVALID;
        for (unsigned i = 0; i < 3; ++i) {
            const unsigned destination = count == 3 ? args[i] : args[i + 3];
            if (args[i] > 255 || destination > 255) return JSM_INVALID;
            entry->palette_from[i] = (uint8_t)args[i];
            entry->palette_to[i] = (uint8_t)destination;
        }
        entry->palette_fade_ticks = count == 3 ? 0 : args[6];
        run->color_started = true;
        break;
    }
    case COLSYNC:
        if (!run->color_started) return JSM_INVALID;
        break;
    case WAIT:
        if (!parameters(machine, 1, args) || args[0] > UINT16_MAX - entry->pause_ticks) {
            return JSM_INVALID;
        }
        entry->pause_ticks += args[0];
        break;
    case SETPLACE:
    case PREMAPJUMP2:
        if (!parameters(machine, 1, args)) return JSM_INVALID;
        if (opcode == SETPLACE) entry->place_id = args[0];
        else entry->next_destination = args[0];
        break;
    case REQEW:
        if (!parameters(machine, 2, args) || args[0] > 6 || parameter < 0 || parameter > UINT16_MAX) {
            return JSM_INVALID;
        }
        entry->next_actor = (uint16_t)parameter;
        entry->next_script = args[1];
        run->actor_requested = true;
        *stop = true;
        break;
    case FADEIN:
        // This generic fade requires the field renderer's current fade state.
        return JSM_UNSUPPORTED;
    default:
        return JSM_UNSUPPORTED;
    }
    return JSM_OK;
}

JsmResult infirmary_entry(const Game *game, const JsmField *startup, InfirmaryEntry *entry)
{
    if (!game || !startup || !entry || game->field_id != INFIRMARY_FIELD || !game->script.data) {
        return JSM_INVALID;
    }
    JsmField field = *startup;
    EntryRun run = {.entry = {.music_initial = 127, .music_target = 127}};
    for (unsigned n = 0; n < 2; ++n) {
        ScriptSection section;
        if (!get_section(&game->script, BUILTIN_ENTRY + n, &section)) return JSM_INVALID;
        const JsmResult result = jsm_field_run_section(&field, section.data, section.size,
            entry_op, &run);
        if (result != JSM_OK) return result;
    }
    if (!run.actor_requested || !run.music_running || !run.color_started) return JSM_UNSUPPORTED;
    *entry = run.entry;
    return JSM_OK;
}

static bool read_question_args(ScriptSection section, InfirmaryQuestion *question)
{
    enum { QUESTION_ARGS = 8, OP_BYTES = 4 };
    bool found = false;
    for (size_t i = QUESTION_ARGS * OP_BYTES; i < section.size; i += OP_BYTES) {
        if (fs_u32(section.data + i) != AASK) continue;
        if (found) return false;
        uint16_t args[QUESTION_ARGS];
        for (size_t a = 0; a < QUESTION_ARGS; ++a) {
            const uint8_t *operand = section.data + i - (QUESTION_ARGS - a) * OP_BYTES;
            if (operand[3] != PSHN_L || operand[2]) return false;
            args[a] = fs_u16(operand);
        }
        if (args[2] > args[3] || args[4] < args[2] || args[4] > args[3] ||
            args[5] < args[2] || args[5] > args[3]) return false;
        *question = (InfirmaryQuestion){.message = args[1], .channel = args[0], .x = args[6],
            .y = args[7], .first_line = args[2], .last_line = args[3],
            .default_line = args[4], .cancel_line = args[5]};
        found = true;
    }
    return found;
}

static const char *dialogue_token(const uint8_t **cursor, const uint8_t *end, char glyph[2])
{
    // European code page and control tags from OpenVIII Encoding/Sources.
    static const char basic[] = " 0123456789%/:!?";
    static const char *const punctuation[] = {"…", "+", "-", "=", "*", "&", "「", "」",
        "(", ")", "·", ".", ",", "~", "“", "”", "‘", "#", "$", "\"", "_"};
    static const char *const names[] = {"Squall", "Zell", "Irvine", "Quistis", "Rinoa",
        "Selphie", "Seifer", "Edea", "Laguna", "Kiros", "Ward"};
    const unsigned code = *(*cursor)++;
    if (code == 0x01) return "\f";
    if (code == 0x02) return "\n";
    if (code == 0x03 || code == 0x06 || code == 0x0e) {
        if (*cursor == end) return NULL;
        const unsigned parameter = *(*cursor)++;
        if (code == 0x03) {
            return parameter >= 0x30 && parameter <= 0x3a ? names[parameter - 0x30] : NULL;
        }
        if (code == 0x06) return "";
        return parameter == 0x22 ? "Balamb" : NULL;
    }
    if (code >= 0x20 && code < 0x30) glyph[0] = basic[code - 0x20];
    else if (code >= 0x30 && code < 0x45) return punctuation[code - 0x30];
    else if (code >= 0x45 && code < 0x5f) glyph[0] = (char)('A' + code - 0x45);
    else if (code >= 0x5f && code < 0x79) glyph[0] = (char)('a' + code - 0x5f);
    else if (code == 0xae) return "«";
    else if (code == 0xaf) return "»";
    else return NULL;
    return glyph;
}

static bool message_text(const FsBuffer *buffer, unsigned index, char *text, size_t capacity)
{
    if (buffer->size < 4 || !capacity) return false;
    const size_t table = fs_u32(buffer->data), count = table / 4;
    if (table > buffer->size || table % 4 || index >= count) return false;
    const size_t start = fs_u32(buffer->data + 4 * index);
    const size_t next = index + 1 < count ? fs_u32(buffer->data + 4 * (index + 1)) : buffer->size;
    if (start < table || start >= next || next > buffer->size) return false;
    const uint8_t *cursor = buffer->data + start, *end = buffer->data + next;
    size_t used = 0;
    while (cursor < end && *cursor) {
        char glyph[2] = {0};
        const char *token = dialogue_token(&cursor, end, glyph);
        if (!token) return false;
        const size_t length = strlen(token);
        if (length >= capacity - used) return false;
        memcpy(text + used, token, length);
        used += length;
    }
    text[used] = '\0';
    return cursor < end;
}

bool infirmary_opening_question(const Game *game, InfirmaryQuestion *question)
{
    if (!game || !question || game->field_id != INFIRMARY_FIELD) return false;
    ScriptSection section;
    InfirmaryQuestion parsed;
    if (!get_section(&game->script, ASK_ACTOR_SCRIPT, &section) ||
        !read_question_args(section, &parsed)) return false;
    FsArchive field = {0};
    FsBuffer msd = {0};
    const bool decoded = fs_open_nested(&field, &game->fields, "bghoke_2") &&
        fs_read(&field, "bghoke_2_en.msd", &msd) &&
        message_text(&msd, parsed.message, parsed.text, sizeof(parsed.text));
    fs_buffer_free(&msd);
    fs_close(&field);
    if (!decoded) return false;

    unsigned lines = 1;
    for (const char *p = parsed.text; *p; ++p) {
        if (*p == '\n') ++lines;
        if (*p == '\f') return false;
    }
    if (parsed.last_line >= lines) return false;
    *question = parsed;
    return true;
}
