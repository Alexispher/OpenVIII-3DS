/*
 * Derived from the OpenVIII JSM Operation, CAL, PSHN_L, PSHI_L, and POPI_L code.
 * Copyright (c) 2019 OpenVIII team. MIT license in ../vendor/OpenVIII-LICENSE.
 */
#include "jsm.h"

#include <string.h>

enum { STEP_LIMIT = 4096 };
enum { NOP = 0, CAL = 1, JMP = 2, JPF = 3, LBL = 5, RET = 6,
       PSHN_L = 7, PSHI_L = 8, POPI_L = 9,
       PSHM_B = 10, POPM_B = 11, PSHM_W = 12, POPM_W = 13,
       PSHM_L = 14, POPM_L = 15, PSHSM_B = 16, PSHSM_W = 17, PSHSM_L = 18,
       HALT = 28, SETMODEL = 43, BASEANIME = 44, UCON = 77, UCOFF = 78,
       MOVIE = 79, MOVIESYNC = 80, SETPC = 81, MAPJUMPO = 92, SHOW = 96, HIDE = 97,
       BATTLEON = 107, BATTLEOFF = 108, CLEAR = 126, ADDPARTY = 134, ADDMEMBER = 140,
       MOVIEREADY = 163, SETBATTLEMUSIC = 203, MAPFADEOFF = 248, MAPFADEON = 249,
       SARALYOFF = 258, SARALYON = 259, HOLD = 305, PHSPOWER = 312 };

static unsigned read16(const uint8_t *bytes)
{
    return bytes[0] | ((unsigned)bytes[1] << 8);
}

static int64_t signed_value(uint64_t bits)
{
    return bits <= INT64_MAX ? (int64_t)bits : -(int64_t)(UINT64_MAX - bits) - 1;
}

static JsmResult calculate(int parameter, int64_t *stack, unsigned *depth)
{
    if (parameter < 0 || parameter > 15) {
        return JSM_UNSUPPORTED;
    }
    const unsigned operands = parameter == 5 || parameter == 15 ? 1 : 2;
    if (*depth < operands) {
        return JSM_INVALID;
    }
    const int64_t rhs = stack[--*depth];
    const int64_t lhs = operands == 2 ? stack[--*depth] : 0;
    int64_t result;
    switch (parameter) {
    case 0: result = signed_value((uint64_t)lhs + (uint64_t)rhs); break;
    case 1: result = signed_value((uint64_t)lhs - (uint64_t)rhs); break;
    case 2: result = signed_value((uint64_t)lhs * (uint64_t)rhs); break;
    case 3:
    case 4:
        if (rhs == 0 || (lhs == INT64_MIN && rhs == -1)) {
            return JSM_INVALID;
        }
        result = parameter == 3 ? lhs % rhs : lhs / rhs;
        break;
    case 5: result = signed_value(0 - (uint64_t)rhs); break;
    case 6: result = lhs == rhs; break;
    case 7: result = lhs > rhs; break;
    case 8: result = lhs >= rhs; break;
    case 9: result = lhs < rhs; break;
    case 10: result = lhs <= rhs; break;
    case 11: result = lhs != rhs; break;
    case 12: result = lhs & rhs; break;
    case 13: result = lhs | rhs; break;
    case 14: result = lhs ^ rhs; break;
    default: result = ~rhs; break;
    }
    stack[(*depth)++] = result;
    return JSM_OK;
}

static bool push(JsmMachine *machine, int64_t value)
{
    if (machine->depth == JSM_STACK_LIMIT) {
        return false;
    }
    machine->stack[machine->depth++] = value;
    return true;
}

static bool pop_args(JsmMachine *machine, unsigned count, unsigned limit, unsigned *out)
{
    if (machine->depth < count) {
        return false;
    }
    for (unsigned i = 0; i < count; ++i) {
        const int64_t value = machine->stack[machine->depth - count + i];
        if (value < 0 || (uint64_t)value > limit) {
            return false;
        }
        out[i] = (unsigned)value;
    }
    machine->depth -= count;
    return true;
}

static JsmResult global_op(JsmField *field, unsigned opcode, int parameter)
{
    const bool sign_extend = opcode >= PSHSM_B;
    const unsigned width = 1u << (sign_extend ? opcode - PSHSM_B : (opcode - PSHM_B) / 2);
    const bool store = !sign_extend && (opcode & 1u);
    JsmMachine *machine = &field->machine;
    if (parameter < 0 || (unsigned)parameter > sizeof(field->variables) - width) {
        return JSM_INVALID;
    }
    uint8_t *bytes = field->variables + parameter;
    if (store) {
        if (!machine->depth) {
            return JSM_INVALID;
        }
        const uint32_t value = (uint32_t)machine->stack[--machine->depth];
        for (unsigned i = 0; i < width; ++i) {
            bytes[i] = (uint8_t)(value >> (i * 8));
        }
    } else {
        uint32_t value = 0;
        for (unsigned i = 0; i < width; ++i) {
            value |= (uint32_t)bytes[i] << (i * 8);
        }
        const uint32_t sign_bit = UINT32_C(1) << (width * 8 - 1);
        const int64_t extended = sign_extend && (value & sign_bit)
            ? (int64_t)value - (INT64_C(1) << (width * 8)) : (int64_t)value;
        if (!push(machine, extended)) {
            return JSM_INVALID;
        }
    }
    return JSM_OK;
}

static void add_party_member(JsmField *field, uint8_t character)
{
    for (unsigned i = 0; i < sizeof(field->party); ++i) {
        if (field->party[i] == character) {
            return;
        }
        if (field->party[i] == UINT8_MAX) {
            field->party[i] = character;
            return;
        }
    }
}

static JsmResult field_op(JsmField *field, unsigned opcode, int parameter, JsmFieldEvent *event)
{
    JsmMachine *machine = &field->machine;
    unsigned args[3];
    switch (opcode) {
    case PSHM_B: case POPM_B: case PSHM_W: case POPM_W: case PSHM_L: case POPM_L:
    case PSHSM_B: case PSHSM_W: case PSHSM_L:
        return global_op(field, opcode, parameter);
    case SETMODEL:
        field->model_id = parameter;
        break;
    case BASEANIME:
        if (!pop_args(machine, 2, UINT16_MAX, args)) return JSM_INVALID;
        field->base_animation = parameter;
        field->first_frame = (uint16_t)args[0];
        field->last_frame = (uint16_t)args[1];
        break;
    case SETPC:
        if (!pop_args(machine, 1, 15, args)) return JSM_INVALID;
        field->character = (uint8_t)args[0];
        break;
    case SHOW: case HIDE:
        field->visible = opcode == SHOW;
        break;
    case UCON: case UCOFF:
        field->player_control = opcode == UCON;
        break;
    case CLEAR:
        memset(field->variables, 0, sizeof(field->variables));
        memset(field->party, UINT8_MAX, sizeof(field->party));
        field->party_members = 0;
        field->switchable_members = 0;
        field->selectable_members = 0;
        break;
    case SARALYOFF: case SARALYON:
        field->salary_enabled = opcode == SARALYON;
        break;
    case BATTLEOFF: case BATTLEON:
        field->battles_enabled = opcode == BATTLEON;
        break;
    case MAPFADEOFF: case MAPFADEON:
        field->map_fade = opcode == MAPFADEON;
        break;
    case ADDMEMBER:
        if (!pop_args(machine, 1, 15, args)) return JSM_INVALID;
        field->party_members |= (uint16_t)(1u << args[0]);
        break;
    case ADDPARTY:
        if (!pop_args(machine, 1, 15, args)) return JSM_INVALID;
        add_party_member(field, (uint8_t)args[0]);
        break;
    case HOLD: {
        if (!pop_args(machine, 3, 15, args) || args[1] > 1 || args[2] > 1) return JSM_INVALID;
        const uint16_t bit = (uint16_t)(1u << args[0]);
        field->switchable_members = (field->switchable_members & ~bit) | (args[1] ? bit : 0);
        field->selectable_members = (field->selectable_members & ~bit) | (args[2] ? bit : 0);
        break;
    }
    case PHSPOWER:
        if (!pop_args(machine, 1, 1, args)) return JSM_INVALID;
        field->party_switch = args[0] != 0;
        break;
    case SETBATTLEMUSIC:
        if (!pop_args(machine, 1, UINT16_MAX, args)) return JSM_INVALID;
        field->battle_music = (uint16_t)args[0];
        break;
    case MOVIEREADY:
        if (!pop_args(machine, 2, UINT16_MAX, args) || args[1] > 1) return JSM_INVALID;
        field->movie_id = (uint16_t)args[0];
        field->movie_flag = args[1] != 0;
        field->movie_ready = true;
        break;
    case MOVIE:
        if (!field->movie_ready || field->movie_started) return JSM_INVALID;
        field->movie_ready = false;
        field->movie_started = true;
        *event = (JsmFieldEvent){.type = JSM_FIELD_MOVIE, .id = field->movie_id,
            .movie_flag = field->movie_flag};
        break;
    case MOVIESYNC:
        // Movie playback blocks this runner until the caller resumes it.
        if (!field->movie_started) return JSM_INVALID;
        field->movie_started = false;
        break;
    case MAPJUMPO:
        if (!pop_args(machine, 2, UINT16_MAX, args)) return JSM_INVALID;
        *event = (JsmFieldEvent){.type = JSM_FIELD_MAP_JUMP, .id = (uint16_t)args[0],
            .triangle = (uint16_t)args[1]};
        field->finished = true;
        break;
    default:
        field->unsupported_opcode = opcode;
        return JSM_UNSUPPORTED;
    }
    return JSM_OK;
}

static JsmResult run(const uint8_t *code, int count, JsmMachine *machine,
                     JsmField *field, JsmFieldEvent *event, JsmSectionOp op, void *context)
{
    for (unsigned step = 0; step < STEP_LIMIT; ++step) {
        if (machine->pc < 0 || machine->pc >= count) {
            return JSM_INVALID;
        }
        const uint8_t *bytes = code + 4 * machine->pc;
        const unsigned raw = (unsigned)bytes[0] | ((unsigned)bytes[1] << 8) |
            ((unsigned)bytes[2] << 16);
        const int parameter = (int)raw - (raw & 0x800000u ? 0x1000000 : 0);
        const unsigned opcode = bytes[3] ? bytes[3] : raw;
        switch (opcode) {
        case NOP:
        case LBL:
            break;
        case CAL: {
            const JsmResult status = calculate(parameter, machine->stack, &machine->depth);
            if (status != JSM_OK) {
                if (field && status == JSM_UNSUPPORTED) field->unsupported_opcode = opcode;
                return status;
            }
            break;
        }
        case JMP:
            machine->pc += parameter;
            continue;
        case JPF:
            if (!machine->depth) {
                return JSM_INVALID;
            }
            if (!machine->stack[--machine->depth]) {
                machine->pc += parameter;
                continue;
            }
            break;
        case RET:
            return JSM_OK;
        case HALT:
            if (!field) return JSM_UNSUPPORTED;
            return JSM_OK;
        case PSHN_L:
        case PSHI_L:
            if ((opcode == PSHI_L && (parameter < 0 || parameter >= JSM_TEMP_COUNT)) ||
                !push(machine, opcode == PSHN_L ? parameter : machine->temp[parameter])) {
                return JSM_INVALID;
            }
            break;
        case POPI_L: {
            if (!machine->depth || parameter < 0 || parameter >= JSM_TEMP_COUNT) {
                return JSM_INVALID;
            }
            const uint32_t bits = (uint32_t)machine->stack[--machine->depth];
            machine->temp[parameter] = bits <= INT32_MAX ? (int32_t)bits :
                -(int32_t)(UINT32_MAX - bits) - 1;
            break;
        }
        default: {
            if (!field) return JSM_UNSUPPORTED;
            JsmResult result = field_op(field, opcode, parameter, event);
            bool stop = false;
            if (op && result == JSM_UNSUPPORTED) {
                result = op(machine, opcode, parameter, context, &stop);
                if (result == JSM_OK) field->unsupported_opcode = 0;
            }
            if (result != JSM_OK) return result;
            if (stop || event->type != JSM_FIELD_NONE) {
                ++machine->pc;
                return JSM_OK;
            }
            break;
        }
        }
        ++machine->pc;
    }
    return JSM_BUDGET_EXHAUSTED;
}

JsmResult jsm_run(const uint8_t *code, size_t size, int32_t temp[JSM_TEMP_COUNT])
{
    if (!code || !temp || size == 0 || size > JSM_MAX_BYTES || size % 4 != 0) {
        return JSM_INVALID;
    }
    JsmMachine machine = {0};
    memcpy(machine.temp, temp, sizeof(machine.temp));
    const JsmResult result = run(code, (int)(size / 4), &machine, NULL, NULL, NULL, NULL);
    if (result == JSM_OK) {
        memcpy(temp, machine.temp, sizeof(machine.temp));
    }
    return result;
}

JsmResult jsm_field_start(JsmField *field, const uint8_t *data, size_t size)
{
    if (!field) {
        return JSM_INVALID;
    }
    *field = (JsmField){0};
    if (!data || size < 18) {
        return JSM_INVALID;
    }
    // The opening field has one object and uses its constructor and first
    // regular script. Other scheduling modes need the field event engine.
    if (data[0] || data[1] || data[2] || data[3] != 1) {
        return JSM_UNSUPPORTED;
    }
    const unsigned script_offset = read16(data + 4);
    const unsigned operation_offset = read16(data + 6);
    const unsigned group = read16(data + 8);
    const unsigned entries = (group & 127u) + 1;
    if (script_offset < 10 || operation_offset < script_offset || operation_offset > size ||
        operation_offset - script_offset < 2 * (entries + 1) ||
        (size - operation_offset) % 4 != 0) {
        return JSM_INVALID;
    }
    if (group >> 7 || entries < 2) {
        return JSM_UNSUPPORTED;
    }
    unsigned previous = 0;
    const size_t operations = (size - operation_offset) / 4;
    for (unsigned i = 0; i <= entries; ++i) {
        const unsigned offset = read16(data + script_offset + 2 * i) & 0x7fffu;
        if ((i && offset <= previous) || offset > operations) {
            return JSM_INVALID;
        }
        if (i < 3) field->entry_offsets[i] = (uint16_t)offset;
        previous = offset;
    }
    for (unsigned i = 0; i < 2; ++i) {
        const uint8_t *first = data + operation_offset + 4 * field->entry_offsets[i];
        if (first[3] != LBL || read16(first) != i || first[2] != 0) {
            return JSM_INVALID;
        }
    }
    field->operations = data + operation_offset;
    memset(field->party, UINT8_MAX, sizeof(field->party));
    field->character = UINT8_MAX;
    field->model_id = -1;
    field->base_animation = -1;
    field->visible = true;
    field->player_control = true;
    field->battles_enabled = true;
    field->salary_enabled = true;
    field->map_fade = true;
    return JSM_OK;
}

JsmResult jsm_field_run(JsmField *field, JsmFieldEvent *event)
{
    if (!field || !field->operations || !event) return JSM_INVALID;
    *event = (JsmFieldEvent){0};
    if (field->failure != JSM_OK) return field->failure;
    if (field->finished) return JSM_OK;

    while (field->entry < 2) {
        const unsigned start = field->entry_offsets[field->entry];
        const int count = field->entry_offsets[field->entry + 1] - start;
        const JsmResult result = run(field->operations + 4 * start, count,
            &field->machine, field, event, NULL, NULL);
        if (result != JSM_OK) {
            field->failure = result;
            return result;
        }
        if (event->type != JSM_FIELD_NONE) return JSM_OK;
        if (field->machine.depth != 0) {
            field->failure = JSM_INVALID;
            return JSM_INVALID;
        }
        field->machine = (JsmMachine){0};
        ++field->entry;
    }
    field->finished = true;
    return JSM_OK;
}

JsmResult jsm_field_run_section(JsmField *field, const uint8_t *code, size_t size,
                                JsmSectionOp op, void *context)
{
    if (!field || !code || !size || size > JSM_MAX_BYTES || size % 4) return JSM_INVALID;
    field->machine = (JsmMachine){0};
    field->unsupported_opcode = 0;
    JsmFieldEvent event = {0};
    const JsmResult result = run(code, (int)(size / 4), &field->machine, field, &event,
        op, context);
    if (result != JSM_OK) return result;
    if (event.type != JSM_FIELD_NONE) return JSM_UNSUPPORTED;
    return field->machine.depth ? JSM_INVALID : JSM_OK;
}
