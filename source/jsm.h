#ifndef OPENVIII_JSM_H
#define OPENVIII_JSM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    JSM_TEMP_COUNT = 8, JSM_MAX_BYTES = 4096, JSM_STACK_LIMIT = 32,
    JSM_FIELD_VAR_BYTES = 1280,
};

typedef enum {
    JSM_OK,
    JSM_INVALID,
    JSM_UNSUPPORTED,
    JSM_BUDGET_EXHAUSTED,
} JsmResult;

// Execute a bounded block of little-endian JSM operations.
// Commit the temporary registers only on successful RET.
JsmResult jsm_run(const uint8_t *code, size_t size, int32_t temp[JSM_TEMP_COUNT]);

typedef enum {
    JSM_FIELD_NONE,
    JSM_FIELD_MOVIE,
    JSM_FIELD_MAP_JUMP,
} JsmFieldEventType;

typedef struct {
    JsmFieldEventType type;
    uint16_t id;
    uint16_t triangle;
    bool movie_flag;
} JsmFieldEvent;

typedef struct {
    int32_t temp[JSM_TEMP_COUNT];
    int64_t stack[JSM_STACK_LIMIT];
    int pc;
    unsigned depth;
} JsmMachine;

typedef struct {
    const uint8_t *operations;
    uint16_t entry_offsets[3];
    unsigned entry;
    unsigned unsupported_opcode;
    JsmResult failure;
    JsmMachine machine;
    uint8_t variables[JSM_FIELD_VAR_BYTES];
    uint16_t party_members;
    uint16_t switchable_members;
    uint16_t selectable_members;
    uint8_t party[3];
    int model_id;
    int base_animation;
    uint16_t first_frame, last_frame;
    uint8_t character;
    uint16_t battle_music;
    uint16_t movie_id;
    bool movie_flag;
    bool movie_ready;
    bool movie_started;
    bool visible;
    bool player_control;
    bool battles_enabled;
    bool salary_enabled;
    bool map_fade;
    bool party_switch;
    bool finished;
} JsmField;

// Initialize the single-object opening field. Keep the source buffer alive
// until execution finishes or a map jump hands control to the next field.
JsmResult jsm_field_start(JsmField *field, const uint8_t *data, size_t size);
// Run the constructor and startup script to the next event. Resume after the
// external movie has finished (or was skipped). A map jump ends this field.
JsmResult jsm_field_run(JsmField *field, JsmFieldEvent *event);

// Optional platform operations for bounded field script sections.
typedef JsmResult (*JsmSectionOp)(JsmMachine *machine, unsigned opcode, int parameter,
                                  void *context, bool *stop);
JsmResult jsm_field_run_section(JsmField *field, const uint8_t *code, size_t size,
                                JsmSectionOp op, void *context);

#endif
