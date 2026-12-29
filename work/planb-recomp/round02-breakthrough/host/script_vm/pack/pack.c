#include "pack.h"
#include <string.h>

static uint32_t word(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int script_pack_step(const ScriptView *view, uint32_t index, ScriptStep *out)
{
    if (!view || !view->rows || index >= view->count || !out) return 0;
    const uint8_t *p = view->rows + (size_t)index * SP_ROW_SIZE;
    out->opcode = word(p);
    out->operand = word(p + 4);
    out->source_offset = word(p + 8);
    out->converted_offset = word(p + 12);
    return 1;
}

enum ScriptError script_pack_open(ScriptView *out, const uint8_t *input,
                                  size_t size, const ScriptRequirements *expected)
{
    if (!out) return SP_ARGUMENT;
    memset(out, 0, sizeof *out);
    if (!input || !expected) return SP_ARGUMENT;
    if (size < SP_HEADER_SIZE || size > SP_MAX_BYTES ||
        memcmp(input, "SP35", 4)) return SP_HEADER;
    if (word(input+4) != 1 || word(input+8) != 1) return SP_VERSION;
    if (word(input+12) != expected->encoding ||
        word(input+16) != expected->rewrite_version) return SP_RULES;
    if (memcmp(input+40, expected->source_id, 32)) return SP_SOURCE;

    ScriptView draft = {0};
    draft.capabilities = word(input+20);
    draft.original_bytes = word(input+24);
    draft.converted_bytes = word(input+28);
    draft.count = word(input+32);
    draft.string_bytes = word(input+36);
    const size_t body = size - SP_HEADER_SIZE;
    if (!draft.count || draft.count > body / SP_ROW_SIZE ||
        draft.string_bytes != body - (size_t)draft.count * SP_ROW_SIZE)
        return SP_LENGTH;
    if (draft.capabilities & ~expected->capabilities) return SP_CAPABILITY;
    draft.rows = input + SP_HEADER_SIZE;
    draft.strings = draft.rows + (size_t)draft.count * SP_ROW_SIZE;
    if (draft.string_bytes && draft.strings[draft.string_bytes - 1]) return SP_OPERAND;

    uint32_t required = 0;
    ScriptStep step = {0};
    for (uint32_t i = 0; i < draft.count; ++i) {
        if (!script_pack_step(&draft, i, &step)) return SP_LENGTH;
        if (step.source_offset >= draft.original_bytes ||
            step.converted_offset >= draft.converted_bytes) return SP_POSITION;
        switch (step.opcode) {
        case SP_READ:
            required |= SP_STATE;
            if (step.operand >= 256u) return SP_OPERAND;
            break;
        case SP_JUMP_FALSE:
            required |= SP_STATE;
            if (step.operand % SP_ROW_SIZE ||
                step.operand / SP_ROW_SIZE >= draft.count) return SP_OPERAND;
            break;
        case SP_SHOW:
            required |= SP_TEXT;
            if (step.operand >= draft.string_bytes ||
                (step.operand && draft.strings[step.operand-1])) return SP_OPERAND;
            break;
        case SP_WAIT_INPUT:
            required |= SP_INPUT;
            if (step.operand) return SP_OPERAND;
            break;
        case SP_RETURN:
            if (step.operand) return SP_OPERAND;
            break;
        default:
            return SP_OPCODE;
        }
    }
    if (step.opcode != SP_RETURN) return SP_END;
    if (required != draft.capabilities) return SP_CAPABILITY;
    *out = draft;
    return SP_OK;
}
