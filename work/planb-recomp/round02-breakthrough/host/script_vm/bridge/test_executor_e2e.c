/*
 * test_executor_e2e.c - end-to-end integration assertions for the unified
 * script_vm bridge facade.
 *
 * Every test input is synthetic.  No real engine, game data, file system,
 * clock, random source, emulator or network is used.  The executable links all
 * ten module groups together with executor_facade.c and prints one final
 * PASS/FAIL line with the exact assertion count.
 */
#include "executor_facade.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_OWNER ((uint64_t)0x44u)
#define TEST_INSTANCE ((uint64_t)0x1001u)
#define TEST_GENERATION ((uint64_t)3u)
#define TEST_SCRIPT_ID 7u
#define TEST_SCRIPT_VERSION 5u
#define TEST_SCENE_GENERATION 1u

static unsigned g_assertions;
static unsigned g_failures;
static unsigned g_stages;
static const char *g_stage_name = "setup";
static unsigned g_live_allocs;
static uint32_t g_canvas[LC_CANVAS_WIDTH * LC_CANVAS_HEIGHT];

static void test_free(void *memory)
{
    if (memory != NULL) {
        --g_live_allocs;
        free(memory);
    }
}

static void *test_alloc(size_t size)
{
    void *p = malloc(size);
    if (p != NULL) {
        ++g_live_allocs;
    }
    return p;
}

static int check_u64_impl(uint64_t actual, uint64_t expected,
                          const char *expr, int line)
{
    ++g_assertions;
    if (actual != expected) {
        ++g_failures;
        printf("FAIL stage=%s line=%d: %s actual=%llu expected=%llu\n",
               g_stage_name, line, expr, (unsigned long long)actual,
               (unsigned long long)expected);
        return 0;
    }
    return 1;
}

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_assertions;                                                      \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            printf("FAIL stage=%s line=%d: %s\n", g_stage_name, __LINE__,    \
                   #cond);                                                   \
        }                                                                    \
    } while (0)

#define CHECK_EQ(actual, expected)                                           \
    do {                                                                     \
        check_u64_impl((uint64_t)(actual), (uint64_t)(expected), #actual,    \
                       __LINE__);                                            \
    } while (0)

static void begin_stage(const char *name)
{
    ++g_stages;
    g_stage_name = name;
    printf("STAGE %u %s\n", g_stages, name);
}

/* ------------------------------------------------------------------ */
/* Deterministic engine fixtures                                      */
/* ------------------------------------------------------------------ */

typedef struct VmEngine {
    uint32_t call_count;
    BcrCommand calls[8];
} VmEngine;

static BcrError vm_engine_dispatch(void *context, const BcrCommand *command,
                                   BcrEngineReply *reply)
{
    VmEngine *engine = (VmEngine *)context;

    if (engine->call_count < 8u) {
        engine->calls[engine->call_count] = *command;
    }
    ++engine->call_count;
    reply->disposition = BCR_DISPOSE_IMMEDIATE;
    reply->result_code = 0;
    reply->result_value = 0x5000u + command->sequence;
    if (command->kind == BCR_KIND_SHOW_TEXT) {
        reply->disposition = BCR_DISPOSE_PENDING;
        reply->result_value = 0x7777u;
    }
    return BCR_OK;
}

typedef struct RecoveryEngine {
    uint32_t call_count;
    BcrCommand calls[8];
} RecoveryEngine;

static BcrError recovery_engine_dispatch(void *context,
                                         const BcrCommand *command,
                                         BcrEngineReply *reply)
{
    RecoveryEngine *engine = (RecoveryEngine *)context;
    uint32_t index = engine->call_count;

    if (index < 8u) {
        engine->calls[index] = *command;
    }
    ++engine->call_count;
    if (index == 0u) {
        reply->disposition = BCR_DISPOSE_PENDING;
        reply->result_code = 0;
        reply->result_value = 333u;
    } else {
        reply->disposition = BCR_DISPOSE_IMMEDIATE;
        reply->result_code = 0;
        reply->result_value = 1000u + command->sequence;
    }
    return BCR_OK;
}

/* ------------------------------------------------------------------ */
/* Expression and control-flow effect replay fixture                  */
/* ------------------------------------------------------------------ */

typedef struct EffectFixture {
    int64_t writes[8];
    uint32_t write_count;
    uint32_t random_calls;
    uint32_t clock_calls;
    int64_t clock_value;
    uint64_t random_state;
} EffectFixture;

static void effect_reset(EffectFixture *fixture)
{
    memset(fixture, 0, sizeof(*fixture));
    fixture->random_state = 0x12345678ULL;
}

static int effect_callback(void *context, uint32_t effect_id,
                           int64_t argument, int64_t *out_value)
{
    EffectFixture *fixture = (EffectFixture *)context;

    if (fixture == NULL || out_value == NULL) {
        return 1;
    }
    if (effect_id == (uint32_t)VM_EXPR_EFFECT_WRITE) {
        if (fixture->write_count < 8u) {
            fixture->writes[fixture->write_count] = argument;
        }
        ++fixture->write_count;
        *out_value = 0;
        return 0;
    }
    if (effect_id == (uint32_t)VM_EXPR_EFFECT_RANDOM) {
        ++fixture->random_calls;
        fixture->random_state =
            fixture->random_state * 6364136223846793005ULL +
            1442695040888963407ULL;
        *out_value = (int64_t)((fixture->random_state >> 33) & 0x7FFFFFFFULL);
        return 0;
    }
    if (effect_id == (uint32_t)VM_EXPR_EFFECT_CLOCK) {
        ++fixture->clock_calls;
        ++fixture->clock_value;
        *out_value = fixture->clock_value;
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Object binding fixtures (shared 162,096B description)              */
/* ------------------------------------------------------------------ */

static const char OBJ_CFG_MAIN[] =
    "OBJ1\n"
    "N alpha @0 c0\n"
    "N beta @1 c1\n"
    "N shared 42 -\n"
    "D 0 @2 c2\n"
    "N triple 1 -\n"
    "N triple 2 c3\n"
    "D 1 500 c4\n"
    "N final @3 -\n";

typedef struct ObjCbCapture {
    uint32_t count;
    uint32_t id[8];
    uint32_t binding_id[8];
    uint32_t object_id[8];
    uint32_t node_index[8];
    char key[8][OBJ_MAX_KEY];
    uint64_t value[8];
    uint64_t target_value[8];
} ObjCbCapture;

typedef struct ObjCbHook {
    ObjCbCapture *capture;
    uint32_t id;
} ObjCbHook;

static void obj_record_callback(void *context, const ObjBindEvent *event,
                                const ObjTarget *target)
{
    ObjCbHook *hook = (ObjCbHook *)context;
    ObjCbCapture *capture = hook->capture;
    uint32_t index = capture->count;
    uint64_t observed = 0u;

    if (index < 8u) {
        size_t len = strlen(event->key);
        if (len >= (size_t)OBJ_MAX_KEY) {
            len = (size_t)OBJ_MAX_KEY - 1u;
        }
        capture->id[index] = hook->id;
        capture->binding_id[index] = event->binding_id;
        capture->object_id[index] = event->target_object_id;
        capture->node_index[index] = event->node_index;
        memset(capture->key[index], 0, sizeof(capture->key[index]));
        memcpy(capture->key[index], event->key, len);
        capture->value[index] = event->value;
        if (obj_target_get(target, event->key, &observed) == OBJ_OK) {
            capture->target_value[index] = observed;
        }
    }
    ++capture->count;
}

static uint64_t obj_fnv(const uint8_t *data, size_t len)
{
    uint64_t hash = 1469598103934665603ULL;
    size_t i;

    for (i = 0u; i < len; ++i) {
        hash ^= (uint64_t)data[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static uint8_t *build_padded_obj_input(const char *base, size_t target_len,
                                       size_t *out_len)
{
    size_t base_len = strlen(base);
    size_t pos;
    uint8_t *buffer;

    CHECK(target_len > base_len);
    CHECK(base_len > 0u && base[base_len - 1u] == '\n');
    buffer = (uint8_t *)malloc(target_len);
    CHECK(buffer != NULL);
    if (buffer == NULL || target_len <= base_len) {
        return NULL;
    }
    memcpy(buffer, base, base_len);
    pos = base_len;
    while (pos < target_len) {
        size_t remaining = target_len - pos;
        if (remaining >= 64u) {
            buffer[pos] = (uint8_t)'#';
            memset(buffer + pos + 1u, 'x', 62u);
            buffer[pos + 63u] = (uint8_t)'\n';
            pos += 64u;
        } else if (remaining == 1u) {
            buffer[pos] = (uint8_t)'\n';
            ++pos;
        } else {
            buffer[pos] = (uint8_t)'#';
            if (remaining > 2u) {
                memset(buffer + pos + 1u, 'x', remaining - 2u);
            }
            buffer[pos + remaining - 1u] = (uint8_t)'\n';
            pos += remaining;
        }
    }
    *out_len = target_len;
    return buffer;
}

static void init_obj_callbacks(ObjCallbacks *callbacks, ObjCbCapture *capture,
                               ObjCbHook *hooks, uint32_t count,
                               uint32_t id_base)
{
    uint32_t i;

    memset(capture, 0, sizeof(*capture));
    memset(callbacks, 0, sizeof(*callbacks));
    for (i = 0u; i < count; ++i) {
        memset(&hooks[i], 0, sizeof(hooks[i]));
        hooks[i].capture = capture;
        hooks[i].id = id_base + i;
        callbacks->entries[i].fn = obj_record_callback;
        callbacks->entries[i].ctx = &hooks[i];
    }
    callbacks->count = count;
}

static void obj_init_variant(ObjInit *init, int variant_b)
{
    obj_init_zero(init);
    if (variant_b == 0) {
        memcpy(init->dyn_keys[0], "delta", 6u);
        memcpy(init->dyn_keys[1], "gamma", 6u);
        init->dyn_key_count = 2u;
        init->vars[0] = 10u;
        init->vars[1] = 20u;
        init->vars[2] = 30u;
        init->vars[3] = 40u;
    } else {
        memcpy(init->dyn_keys[0], "omega", 6u);
        memcpy(init->dyn_keys[1], "sigma", 6u);
        init->dyn_key_count = 2u;
        init->vars[0] = 11u;
        init->vars[1] = 22u;
        init->vars[2] = 33u;
        init->vars[3] = 44u;
    }
    init->var_count = 4u;
}

/* ------------------------------------------------------------------ */
/* Pack, save and switch fixture helpers                              */
/* ------------------------------------------------------------------ */

static const char REWRITE_SOURCE[] =
    "SetTextA(\"one\");\n"
    "SetTextA(\"two\");\n"
    "SetTextA(\"three\");\n"
    "SetTextA(\"four\");\n"
    "SetTextA(\"five\");\n";

typedef struct PackRowSpec {
    uint32_t opcode;
    uint32_t operand;
    uint32_t source_offset;
    uint32_t converted_offset;
} PackRowSpec;

static void put_le32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value & 0xFFu);
    out[1] = (uint8_t)((value >> 8) & 0xFFu);
    out[2] = (uint8_t)((value >> 16) & 0xFFu);
    out[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static size_t build_sp35_pack(uint8_t *blob, const PackRowSpec *rows,
                              uint32_t count, const char *strings,
                              uint32_t string_bytes,
                              const ScriptRequirements *requirements,
                              uint32_t source_bytes, uint32_t converted_bytes)
{
    size_t total = (size_t)SP_HEADER_SIZE +
                   (size_t)count * (size_t)SP_ROW_SIZE +
                   (size_t)string_bytes;
    uint32_t i;
    uint8_t *cursor;

    memset(blob, 0, total);
    memcpy(blob, "SP35", 4u);
    put_le32(blob + 4u, 1u);
    put_le32(blob + 8u, 1u);
    put_le32(blob + 12u, requirements->encoding);
    put_le32(blob + 16u, requirements->rewrite_version);
    put_le32(blob + 20u, requirements->capabilities);
    put_le32(blob + 24u, source_bytes);
    put_le32(blob + 28u, converted_bytes);
    put_le32(blob + 32u, count);
    put_le32(blob + 36u, string_bytes);
    memcpy(blob + 40u, requirements->source_id, 32u);
    cursor = blob + SP_HEADER_SIZE;
    for (i = 0u; i < count; ++i) {
        put_le32(cursor, rows[i].opcode);
        put_le32(cursor + 4u, rows[i].operand);
        put_le32(cursor + 8u, rows[i].source_offset);
        put_le32(cursor + 12u, rows[i].converted_offset);
        cursor += SP_ROW_SIZE;
    }
    if (string_bytes != 0u) {
        memcpy(cursor, strings, string_bytes);
    }
    return total;
}

static void set_expr_insn(VmExprInsn *insn, uint32_t opcode, uint32_t operand,
                          int64_t immediate, const char *text)
{
    memset(insn, 0, sizeof(*insn));
    insn->opcode = opcode;
    insn->operand = operand;
    insn->immediate = immediate;
    insn->text = text;
}

static void set_ctrl_insn(VmCtrlInsn *insn, uint32_t opcode, uint32_t operand,
                          int64_t immediate)
{
    memset(insn, 0, sizeof(*insn));
    insn->opcode = opcode;
    insn->operand = operand;
    insn->immediate = immediate;
}

static int64_t ctrl_binding_value(const VmCtrlVm *vm, uint32_t symbol)
{
    uint32_t i;

    for (i = 0u; i < vm->binding_count; ++i) {
        if (vm->bindings[i].symbol == symbol) {
            return vm->bindings[i].value;
        }
    }
    return -1;
}

static int build_save_map_from_rewrite(const RewriteResult *rewrite,
                                       const uint8_t *source,
                                       uint32_t source_len,
                                       SaveSourceSpan spans[5],
                                       SaveSourceMap *map)
{
    uint32_t i;
    uint32_t orig_pos = 0u;
    uint32_t conv_pos = 0u;

    for (i = 0u; i < 5u; ++i) {
        uint32_t orig_start = orig_pos;
        uint32_t conv_start = conv_pos;

        while (orig_pos < source_len && source[orig_pos] != (uint8_t)'\n') {
            ++orig_pos;
        }
        if (orig_pos >= source_len) {
            return 0;
        }
        ++orig_pos;
        while (conv_pos < rewrite->byte_count &&
               rewrite->bytes[conv_pos] != (uint8_t)'\n') {
            ++conv_pos;
        }
        if (conv_pos >= rewrite->byte_count) {
            return 0;
        }
        ++conv_pos;
        spans[i].statement_no = i + 1u;
        spans[i].orig_offset = orig_start;
        spans[i].orig_len = orig_pos - orig_start;
        spans[i].converted_offset = conv_start;
        spans[i].converted_len = conv_pos - conv_start;
    }
    if (orig_pos != source_len || conv_pos != rewrite->byte_count) {
        return 0;
    }
    map->spans = spans;
    map->span_count = 5u;
    map->source_size = source_len;
    map->converted_size = rewrite->byte_count;
    return 1;
}

static void set_cstr(char *dst, size_t cap, const char *src)
{
    size_t len = strlen(src);
    if (len >= cap) {
        len = cap - 1u;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void make_save_state(SaveState *state, const SavePackageInfo *package,
                            const SaveSourceSpan spans[5], uint32_t stmt_no,
                            uint32_t variant)
{
    uint32_t idx = stmt_no - 1u;
    uint32_t i;

    save_state_init(state);
    state->identity = *package;
    state->origin.statement_no = spans[idx].statement_no;
    state->origin.orig_offset = spans[idx].orig_offset;
    state->origin.converted_offset = spans[idx].converted_offset;
    if (idx + 1u < 5u) {
        state->origin.next_statement_no = spans[idx + 1u].statement_no;
        state->origin.next_orig_offset = spans[idx + 1u].orig_offset;
        state->origin.next_converted_offset =
            spans[idx + 1u].converted_offset;
    }
    state->text_id = 100u + stmt_no;
    set_cstr(state->sentence, SAVE_TEXT_CAP,
             variant == 0u ? "ordinary slot one" :
             variant == 1u ? "quick slot 9998" : "live original path");
    state->background.background_id = 0x2001u + variant;
    state->background.effect_id = 0x30u + variant;
    state->background.canvas_width = 1280u;
    state->background.canvas_height = 720u;
    state->background.gate_mask = 0x0Fu;
    set_cstr(state->background.name, SAVE_NAME_CAP, "bg_gate");
    state->background.layer_count = 1u;
    state->background.layers[0].layer_id = 1u;
    state->background.layers[0].resource_id = 2u;
    state->background.layers[0].z_order = 3u;
    state->background.layers[0].visible = 1u;
    state->background.layers[0].opacity = 1000u;
    state->background.layers[0].effect_id = 4u;
    set_cstr(state->background.layers[0].name, SAVE_NAME_CAP, "layer_main");
    state->variable_count = 2u;
    state->variables[0].id = 1u;
    state->variables[0].type = 0u;
    state->variables[0].value = (int64_t)variant * 10 + (int64_t)stmt_no;
    set_cstr(state->variables[0].name, SAVE_NAME_CAP, "route");
    state->variables[1].id = 2u;
    state->variables[1].type = 1u;
    state->variables[1].value = 1000 + (int64_t)stmt_no;
    set_cstr(state->variables[1].name, SAVE_NAME_CAP, "affection");
    state->history_count = idx > 0u ? 1u : 0u;
    for (i = 0u; i < state->history_count; ++i) {
        state->history[i].statement_no = spans[0].statement_no;
        state->history[i].orig_offset = spans[0].orig_offset;
        state->history[i].converted_offset = spans[0].converted_offset;
        state->history[i].branch_taken = 0u;
    }
    state->logic_time = 1000u + (uint64_t)variant * 100u + stmt_no;
    state->native_steps = 500u + stmt_no;
    state->pending_cmd_seq = variant == 1u ? 0x1234u : 0u;
    state->next_sequence = 0x2000u + variant;
    state->commit_order = 0x3000u + (uint64_t)variant * 10u + stmt_no;
    state->instance_id = TEST_INSTANCE;
    state->generation = TEST_GENERATION;
    memset(&state->wait, 0, sizeof(state->wait));
    if (variant == 1u) {
        state->wait.kind = (uint32_t)SAVE_WAIT_ACK;
        state->wait.ack_pending = 1u;
        state->wait.pending_seq = 0x1234u;
        state->wait.instance_id = state->instance_id;
        state->wait.generation = state->generation;
    } else {
        state->wait.kind = (uint32_t)SAVE_WAIT_INPUT;
        state->wait.input_mask = variant == 0u ? 0x3u : 0x5u;
        state->wait.instance_id = state->instance_id;
        state->wait.generation = state->generation;
    }
}

static int save_states_equal(const SaveState *a, const SaveState *b)
{
    uint8_t ba[SAVE_MAX_ENCODED_SIZE];
    uint8_t bb[SAVE_MAX_ENCODED_SIZE];
    size_t la = 0u;
    size_t lb = 0u;

    if (save_state_encode(SAVE_SLOT_ORDINARY, a, ba, sizeof(ba), &la) !=
        SAVE_OK) {
        return 0;
    }
    if (save_state_encode(SAVE_SLOT_ORDINARY, b, bb, sizeof(bb), &lb) !=
        SAVE_OK) {
        return 0;
    }
    return la == lb && memcmp(ba, bb, la) == 0;
}

static RswOrigin make_rsw_origin(uint32_t offset, uint32_t statement_no)
{
    RswOrigin origin;

    memset(&origin, 0, sizeof(origin));
    origin.script_id = TEST_SCRIPT_ID;
    origin.script_version = TEST_SCRIPT_VERSION;
    origin.source_offset = offset;
    origin.converted_offset = offset + 0x20u;
    origin.statement_no = statement_no;
    return origin;
}

static BcrOrigin make_bcr_origin(uint32_t statement_no)
{
    BcrOrigin origin;

    memset(&origin, 0, sizeof(origin));
    origin.script_id = TEST_SCRIPT_ID;
    origin.script_version = TEST_SCRIPT_VERSION;
    origin.source_offset = statement_no * 10u;
    origin.converted_offset = statement_no * 8u;
    origin.statement_no = statement_no;
    return origin;
}

static void make_rcv_base(RcvCommandSpec *spec, RcvDomain domain,
                          uint64_t sequence, uint32_t resume_statement_no)
{
    memset(spec, 0, sizeof(*spec));
    spec->domain = domain;
    spec->instance_id = TEST_INSTANCE;
    spec->generation = TEST_GENERATION;
    spec->sequence = sequence;
    spec->caller_thread = TEST_OWNER;
    spec->origin = make_bcr_origin(100u + (uint32_t)sequence);
    spec->resume_statement_no = resume_statement_no;
}

/* ------------------------------------------------------------------ */
/* Lifecycle helpers                                                  */
/* ------------------------------------------------------------------ */

static EdiOrigin make_edi_origin(uint64_t script_id, uint64_t script_version,
                                 uint64_t statement_no)
{
    EdiOrigin origin;

    origin.script_id = script_id;
    origin.script_version = script_version;
    origin.statement_no = statement_no;
    return origin;
}

static EdiInstanceSpec make_edi_spec(uint64_t instance_id, uint64_t generation,
                                     uint64_t caller_thread, EdiPhase phase,
                                     EdiOrigin origin)
{
    EdiInstanceSpec spec;

    memset(&spec, 0, sizeof(spec));
    spec.instance_id = instance_id;
    spec.generation = generation;
    spec.caller_thread = caller_thread;
    spec.phase = phase;
    spec.origin = origin;
    return spec;
}

static EdiInput make_edi_input(uint64_t input_id, uint64_t instance_id,
                               uint64_t generation, uint64_t caller_thread,
                               uint64_t logical_tick, EdiOrigin origin)
{
    EdiInput input;

    memset(&input, 0, sizeof(input));
    input.input_id = input_id;
    input.instance_id = instance_id;
    input.generation = generation;
    input.caller_thread = caller_thread;
    input.logical_tick = logical_tick;
    input.key_mask = 1u;
    input.origin = origin;
    return input;
}

static DrOrigin make_dr_origin(uint64_t script_id, uint64_t script_version,
                               uint64_t statement_no)
{
    DrOrigin origin;

    origin.script_id = script_id;
    origin.script_version = script_version;
    origin.statement_no = statement_no;
    return origin;
}

static DrAcquireSpec make_dr_acquire(uint64_t request_id, uint64_t instance_id,
                                     uint64_t generation, uint64_t branch_id,
                                     uint64_t caller_thread,
                                     DrHandleKind kind, DrOrigin origin,
                                     uint64_t logical_tick)
{
    DrAcquireSpec spec;

    memset(&spec, 0, sizeof(spec));
    spec.request_id = request_id;
    spec.instance_id = instance_id;
    spec.generation = generation;
    spec.branch_id = branch_id;
    spec.caller_thread = caller_thread;
    spec.kind = kind;
    spec.origin = origin;
    spec.logical_tick = logical_tick;
    return spec;
}

static DrPresentSpec make_dr_present(uint64_t event_id, uint64_t instance_id,
                                     uint64_t generation,
                                     uint64_t caller_thread,
                                     uint64_t logical_tick,
                                     uint64_t content_id, DrOrigin origin)
{
    DrPresentSpec spec;

    memset(&spec, 0, sizeof(spec));
    spec.event_id = event_id;
    spec.instance_id = instance_id;
    spec.generation = generation;
    spec.caller_thread = caller_thread;
    spec.logical_tick = logical_tick;
    spec.content_id = content_id;
    spec.origin = origin;
    return spec;
}

static DrDrainRequest make_dr_drain(uint64_t drain_id,
                                    DrDrainReason reason,
                                    uint64_t caller_thread,
                                    uint64_t instance_id,
                                    uint64_t generation, DrOrigin origin,
                                    uint64_t logical_tick,
                                    uint64_t deadline_tick)
{
    DrDrainRequest request;

    memset(&request, 0, sizeof(request));
    request.drain_id = drain_id;
    request.reason = reason;
    request.caller_thread = caller_thread;
    request.scope_instance_id = instance_id;
    request.scope_generation = generation;
    request.origin = origin;
    request.logical_tick = logical_tick;
    request.deadline_tick = deadline_tick;
    return request;
}

static DrExitRequest make_dr_exit(uint64_t exit_id, uint64_t caller_thread,
                                  DrOrigin origin, uint64_t logical_tick)
{
    DrExitRequest request;

    memset(&request, 0, sizeof(request));
    request.exit_id = exit_id;
    request.caller_thread = caller_thread;
    request.origin = origin;
    request.logical_tick = logical_tick;
    return request;
}

/* ------------------------------------------------------------------ */
/* Stage 1: shared object descriptor and two 162,096B targets         */
/* ------------------------------------------------------------------ */

static void stage_shared_object_binding(ExecutorFacade *facade)
{
    const size_t target_len = 162096u;
    size_t len = 0u;
    uint8_t *input;
    ObjDesc desc;
    ObjParseReport parse_report;
    ObjInit init_a;
    ObjInit init_b;
    ObjCallbacks cbs_a;
    ObjCallbacks cbs_b;
    ObjCbCapture cap_a;
    ObjCbCapture cap_b;
    ObjCbHook hooks_a[6];
    ObjCbHook hooks_b[6];
    ObjTarget target_a;
    ObjTarget target_b;
    ObjBinding bind_a;
    ObjBinding bind_b;
    ObjBindReport report_a;
    ObjBindReport report_b;
    ObjView view_a;
    ObjView view_b;
    uint64_t value = 0u;
    uint32_t i;

    begin_stage("shared_object_binding_dual_162096");
    input = build_padded_obj_input(OBJ_CFG_MAIN, target_len, &len);
    if (input == NULL) {
        return;
    }
    memset(&desc, 0, sizeof(desc));
    memset(&parse_report, 0, sizeof(parse_report));
    CHECK(obj_desc_parse(input, len, &desc, &parse_report) == OBJ_OK);
    CHECK_EQ(parse_report.bytes_scanned, 162096u);
    CHECK_EQ(parse_report.nodes_registered, 8u);
    CHECK_EQ(parse_report.literal_duplicate_keys, 1u);
    CHECK(desc.source_hash == obj_fnv(input, len));
    CHECK_EQ(desc.source_bytes, 162096u);
    CHECK(obj_desc_verify(&desc) == 1);

    obj_init_variant(&init_a, 0);
    obj_init_variant(&init_b, 1);
    init_obj_callbacks(&cbs_a, &cap_a, hooks_a, 5u, 0u);
    init_obj_callbacks(&cbs_b, &cap_b, hooks_b, 5u, 0u);
    obj_target_init(&target_a, 1101u);
    obj_target_init(&target_b, 1102u);

    memset(&bind_a, 0, sizeof(bind_a));
    memset(&bind_b, 0, sizeof(bind_b));
    memset(&report_a, 0, sizeof(report_a));
    memset(&report_b, 0, sizeof(report_b));
    CHECK(executor_facade_bind_target(facade, &bind_a, 101u, &desc,
                                      &target_a, &init_a, &cbs_a,
                                      &report_a) == OBJ_OK);
    CHECK(executor_facade_bind_target(facade, &bind_b, 102u, &desc,
                                      &target_b, &init_b, &cbs_b,
                                      &report_b) == OBJ_OK);

    CHECK_EQ(report_a.nodes_applied, 7u);
    CHECK_EQ(report_a.nodes_superseded, 1u);
    CHECK_EQ(report_a.dynamic_keys_resolved, 2u);
    CHECK_EQ(report_a.dynamic_values_resolved, 4u);
    CHECK_EQ(report_a.callbacks_planned, 5u);
    CHECK_EQ(report_a.callbacks_invoked, 5u);
    CHECK_EQ(report_a.target_writes, 7u);
    CHECK_EQ(report_a.source_bytes_scanned, 0u);
    CHECK_EQ(report_a.apply_sequence, 1u);
    CHECK_EQ(report_a.target_epoch, 1u);
    CHECK_EQ(report_b.nodes_applied, 7u);
    CHECK_EQ(report_b.callbacks_invoked, 5u);
    CHECK_EQ(report_b.source_bytes_scanned, 0u);
    CHECK_EQ(target_a.slot_count, 7u);
    CHECK_EQ(target_b.slot_count, 7u);
    CHECK_EQ(target_a.revision, 1u);
    CHECK_EQ(target_b.revision, 1u);

    CHECK(obj_target_get(&target_a, "alpha", &value) == OBJ_OK);
    CHECK_EQ(value, 10u);
    CHECK(obj_target_get(&target_a, "beta", &value) == OBJ_OK);
    CHECK_EQ(value, 20u);
    CHECK(obj_target_get(&target_a, "delta", &value) == OBJ_OK);
    CHECK_EQ(value, 30u);
    CHECK(obj_target_get(&target_a, "gamma", &value) == OBJ_OK);
    CHECK_EQ(value, 500u);
    CHECK(obj_target_get(&target_a, "triple", &value) == OBJ_OK);
    CHECK_EQ(value, 2u);
    CHECK(obj_target_get(&target_a, "final", &value) == OBJ_OK);
    CHECK_EQ(value, 40u);
    CHECK(obj_target_get(&target_a, "omega", &value) == OBJ_ERR_MISSING_KEY);

    CHECK(obj_target_get(&target_b, "alpha", &value) == OBJ_OK);
    CHECK_EQ(value, 11u);
    CHECK(obj_target_get(&target_b, "beta", &value) == OBJ_OK);
    CHECK_EQ(value, 22u);
    CHECK(obj_target_get(&target_b, "omega", &value) == OBJ_OK);
    CHECK_EQ(value, 33u);
    CHECK(obj_target_get(&target_b, "sigma", &value) == OBJ_OK);
    CHECK_EQ(value, 500u);
    CHECK(obj_target_get(&target_b, "triple", &value) == OBJ_OK);
    CHECK_EQ(value, 2u);
    CHECK(obj_target_get(&target_b, "final", &value) == OBJ_OK);
    CHECK_EQ(value, 44u);
    CHECK(obj_target_get(&target_b, "delta", &value) == OBJ_ERR_MISSING_KEY);

    CHECK_EQ(cap_a.count, 5u);
    CHECK_EQ(cap_b.count, 5u);
    if (cap_a.count >= 5u && cap_b.count >= 5u) {
        CHECK(strcmp(cap_a.key[0], "alpha") == 0);
        CHECK(strcmp(cap_a.key[1], "beta") == 0);
        CHECK(strcmp(cap_a.key[2], "delta") == 0);
        CHECK(strcmp(cap_a.key[3], "triple") == 0);
        CHECK(strcmp(cap_a.key[4], "gamma") == 0);
        CHECK_EQ(cap_a.value[4], 500u);
        CHECK_EQ(cap_a.target_value[4], 500u);
        CHECK(strcmp(cap_b.key[2], "omega") == 0);
        CHECK(strcmp(cap_b.key[4], "sigma") == 0);
        CHECK_EQ(cap_b.target_value[4], 500u);
        for (i = 0u; i < 5u; ++i) {
            CHECK_EQ(cap_a.binding_id[i], 101u);
            CHECK_EQ(cap_b.binding_id[i], 102u);
            CHECK_EQ(cap_a.object_id[i], 1101u);
            CHECK_EQ(cap_b.object_id[i], 1102u);
        }
    }
    CHECK_EQ(target_a.object_id, 1101u);
    CHECK_EQ(target_b.object_id, 1102u);
    memset(&view_a, 0, sizeof(view_a));
    memset(&view_b, 0, sizeof(view_b));
    CHECK(obj_binding_view(&bind_a, &view_a) == OBJ_OK);
    CHECK(obj_binding_view(&bind_b, &view_b) == OBJ_OK);
    CHECK(obj_view_get(&view_a, "alpha", &value) == OBJ_OK);
    CHECK_EQ(value, 10u);
    CHECK(obj_view_get(&view_b, "alpha", &value) == OBJ_OK);
    CHECK_EQ(value, 11u);

    obj_binding_close(&bind_a);
    obj_binding_close(&bind_b);
    free(input);
}

/* ------------------------------------------------------------------ */
/* Stage 2: guest return / callback re-entry                          */
/* ------------------------------------------------------------------ */

static RfRegisters make_rf_regs(uint32_t mask, uint32_t base)
{
    RfRegisters regs;
    uint32_t i;

    memset(&regs, 0, sizeof(regs));
    regs.mask = mask;
    for (i = 0u; i < RF_REG_COUNT; ++i) {
        regs.x[i] = (uint64_t)base + i;
    }
    return regs;
}

static void stage_reentry_frame(ExecutorFacade *facade)
{
    RfRegisters initial = make_rf_regs(RF_REG_MASK_ALL, 0x100u);
    RfRegisters call_regs = make_rf_regs(RF_REG_MASK_ALL, 0x200u);
    RfRegisters guest_regs = make_rf_regs(RF_REG_MASK_ALL, 0x300u);
    RfDispatchInfo dispatch;
    RfReturnInfo returned;
    uint32_t token;

    begin_stage("reentry_frame_roundtrip");
    memset(&dispatch, 0, sizeof(dispatch));
    memset(&returned, 0, sizeof(returned));
    CHECK(executor_facade_reentry_init(facade, 0x1000u, 0x10u,
                                       &initial) == RF_OK);
    CHECK(rf_validate(&facade->reentry) == 1);
    CHECK(executor_facade_reentry_dispatch(facade, 0x1010u, 0x1020u,
                                           0x1030u, 0x20u, &call_regs,
                                           &dispatch) == RF_OK);
    CHECK_EQ(dispatch.frame_id, 1u);
    CHECK_EQ(dispatch.depth, 1u);
    CHECK_EQ(dispatch.caller_object_id, 0x10u);
    CHECK_EQ(dispatch.target_object_id, 0x20u);
    CHECK(facade->reentry.phase == RF_PHASE_GUEST);
    CHECK_EQ(facade->reentry.gate_count, 1u);
    CHECK(rf_validate(&facade->reentry) == 1);

    CHECK(executor_facade_reentry_enter_callback(facade,
                                                 dispatch.frame_id) == RF_OK);
    CHECK(facade->reentry.phase == RF_PHASE_CALLBACK_NATIVE);
    CHECK_EQ(facade->reentry.callback_enter_count, 1u);
    CHECK(executor_facade_reentry_callback_return(facade, dispatch.frame_id,
                                                  0x1234u) == RF_OK);
    CHECK(facade->reentry.phase == RF_PHASE_GUEST);
    CHECK_EQ(facade->reentry.callback_return_count, 1u);

    CHECK(executor_facade_reentry_return(facade, dispatch.frame_id,
                                         RF_RETURN_NORMAL, 0x5678u, 0u, 0u,
                                         &guest_regs) == RF_OK);
    CHECK(facade->reentry.phase == RF_PHASE_RETURN_PENDING);
    CHECK(facade->reentry.pending_return_token != 0u);
    token = facade->reentry.pending_return_token;
    CHECK(rf_validate(&facade->reentry) == 1);
    CHECK(executor_facade_reentry_dispatch(facade, 0x1010u, 0x1020u,
                                           0x1030u, 0x21u, &call_regs,
                                           &dispatch) == RF_ERR_REENTRY);
    CHECK_EQ(facade->reentry.reentry_blocks, 1u);
    CHECK(rf_native_settle_return(&facade->reentry, (uint32_t)TEST_OWNER + 1u,
                                  token, &returned) == RF_ERR_THREAD);
    CHECK_EQ(facade->reentry.wrong_thread_blocks, 1u);

    CHECK(executor_facade_reentry_settle(facade, token, &returned) == RF_OK);
    CHECK_EQ(returned.kind, RF_RETURN_NORMAL);
    CHECK_EQ(returned.next_pc, 0x1020u);
    CHECK_EQ(returned.object_id, 0x10u);
    CHECK_EQ(returned.return_value, 0x5678u);
    CHECK_EQ(returned.regs.x[0], 0x5678u);
    CHECK_EQ(returned.regs.x[1], 0u);
    CHECK_EQ(facade->reentry.phase, RF_PHASE_NATIVE);
    CHECK_EQ(facade->reentry.pc, 0x1020u);
    CHECK_EQ(facade->reentry.depth, 0u);
    CHECK_EQ(facade->reentry.settle_count, 1u);
    CHECK(rf_validate(&facade->reentry) == 1);
    CHECK(rf_native_settle_return(&facade->reentry, (uint32_t)TEST_OWNER,
                                  token, &returned) == RF_ERR_SETTLE);
    rf_close(&facade->reentry);
}

/* ------------------------------------------------------------------ */
/* Stage 3: rewrite, pack, VM pending ack, expressions and control    */
/* ------------------------------------------------------------------ */

static void run_control_case(ExecutorFacade *facade, int64_t option,
                             int64_t expected_branch)
{
    VmCtrlInsn code[25];
    VmCtrlLabel labels[4];
    VmCtrlProgram program;
    VmCtrlStepOutput out;
    EffectFixture fixture;
    enum VmCtrlState state;
    uint32_t i;

    memset(code, 0, sizeof(code));
    memset(labels, 0, sizeof(labels));
    labels[0].id = 1u;
    labels[0].target = 11u;
    labels[1].id = 2u;
    labels[1].target = 9u;
    labels[2].id = 3u;
    labels[2].target = 11u;
    labels[3].id = 4u;
    labels[3].target = 24u;

    set_ctrl_insn(&code[0], VC_OP_DECLARE, 1u, option);
    set_ctrl_insn(&code[1], VC_OP_DECLARE, 2u, 0);
    set_ctrl_insn(&code[2], VC_OP_DECLARE, 3u, 3);
    set_ctrl_insn(&code[3], VC_OP_LOAD, 1u, 0);
    set_ctrl_insn(&code[4], VC_OP_JUMP_IF_FALSE, 2u, 0);
    set_ctrl_insn(&code[5], VC_OP_PUSH_INT, 0u, 111);
    set_ctrl_insn(&code[6], VC_OP_STORE, 2u, 0);
    set_ctrl_insn(&code[7], VC_OP_JUMP, 3u, 0);
    set_ctrl_insn(&code[8], VC_OP_NOP, 0u, 0);
    set_ctrl_insn(&code[9], VC_OP_PUSH_INT, 0u, 222);
    set_ctrl_insn(&code[10], VC_OP_STORE, 2u, 0);
    set_ctrl_insn(&code[11], VC_OP_LOAD, 3u, 0);
    set_ctrl_insn(&code[12], VC_OP_PUSH_INT, 0u, 0);
    set_ctrl_insn(&code[13], VC_OP_COMPARE, (uint32_t)VC_CMP_GT, 0);
    set_ctrl_insn(&code[14], VC_OP_JUMP_IF_FALSE, 4u, 0);
    set_ctrl_insn(&code[15], VC_OP_WAIT_INPUT, 0u, 0);
    set_ctrl_insn(&code[16], VC_OP_LOAD, 3u, 0);
    set_ctrl_insn(&code[17], VC_OP_EFFECT, (uint32_t)VC_EFFECT_WRITE, 0);
    set_ctrl_insn(&code[18], VC_OP_POP, 0u, 0);
    set_ctrl_insn(&code[19], VC_OP_LOAD, 3u, 0);
    set_ctrl_insn(&code[20], VC_OP_PUSH_INT, 0u, 1);
    set_ctrl_insn(&code[21], VC_OP_SUB, 0u, 0);
    set_ctrl_insn(&code[22], VC_OP_STORE, 3u, 0);
    set_ctrl_insn(&code[23], VC_OP_JUMP, 1u, 0);
    set_ctrl_insn(&code[24], VC_OP_END, 0u, 0);
    program.code = code;
    program.count = 25u;
    program.labels = labels;
    program.label_count = 4u;

    effect_reset(&fixture);
    executor_facade_ctrl_init(facade, 1u, 8u);
    memset(&out, 0, sizeof(out));
    state = executor_facade_ctrl_step(facade, &program, effect_callback,
                                       &fixture, 64u, &out);
    CHECK(state == VC_WAIT_INPUT);
    CHECK_EQ(out.pc, 15u);
    CHECK_EQ(out.effects, 0u);
    CHECK_EQ(facade->ctrl_vm.wait_mask, 1u);
    CHECK(executor_facade_ctrl_input(facade, 2u) == 0);
    CHECK(facade->ctrl_vm.state == VC_WAIT_INPUT);
    CHECK_EQ(facade->ctrl_vm.pc, 15u);

    for (i = 0u; i < 3u; ++i) {
        CHECK(executor_facade_ctrl_input(facade, 1u) == 1);
        CHECK(facade->ctrl_vm.state == VC_RUNNING);
        CHECK_EQ(facade->ctrl_vm.pc, 16u);
        memset(&out, 0, sizeof(out));
        state = executor_facade_ctrl_step(facade, &program, effect_callback,
                                           &fixture, 64u, &out);
        CHECK_EQ(out.effects, 1u);
        if (i < 2u) {
            CHECK(state == VC_WAIT_INPUT);
            CHECK_EQ(out.pc, 15u);
            CHECK_EQ(facade->ctrl_vm.state, VC_WAIT_INPUT);
        } else {
            CHECK(state == VC_DONE);
            CHECK_EQ(out.pc, 24u);
        }
    }
    CHECK(facade->ctrl_vm.state == VC_DONE);
    CHECK_EQ(facade->ctrl_vm.effect_calls, 3u);
    CHECK_EQ(fixture.write_count, 3u);
    CHECK_EQ(fixture.writes[0], 3);
    CHECK_EQ(fixture.writes[1], 2);
    CHECK_EQ(fixture.writes[2], 1);
    CHECK_EQ(ctrl_binding_value(&facade->ctrl_vm, 2u), expected_branch);
    CHECK(executor_facade_ctrl_input(facade, 1u) == 0);
    CHECK_EQ(facade->ctrl_vm.effect_calls, 3u);
}

static void stage_program_vm_expr_control(ExecutorFacade *facade,
                                          const VmEngine *vm_engine)
{
    static const char FIRST_LINE[] = "first line";
    RewriteRequest duplicate_request;
    RewriteResult duplicate_result;
    uint8_t digest[REWRITE_SHA256_BYTES];
    uint32_t mapped = 0u;
    ScriptRequirements requirements;
    PackRowSpec rows[5];
    char strings[sizeof(FIRST_LINE)];
    uint8_t pack_blob[SP_HEADER_SIZE + 5u * SP_ROW_SIZE + sizeof(FIRST_LINE)];
    size_t pack_len;
    size_t source_len = strlen(REWRITE_SOURCE);
    enum ScriptError why = SP_ARGUMENT;
    VmStepOutput out;
    BcrCompletion completion;
    VmExprInsn expr_code[7];
    VmExprProgram expr_program;
    VmExprValue value;
    EffectFixture fixture;
    int expr_false;
    int expr_true;

    begin_stage("rewrite_pack_vm_pending_ack_expr_control");
    CHECK(executor_facade_prepare_script(facade, "m_bridge.nss",
                                         (const uint8_t *)REWRITE_SOURCE,
                                         (uint32_t)source_len,
                                         REWRITE_DIRECTION_HORIZONTAL) ==
          REWRITE_OK);
    CHECK_EQ(facade->rewrite.original_size, source_len);
    CHECK_EQ(facade->rewrite.byte_count, source_len + 5u);
    CHECK_EQ(facade->rewrite.changes, 5u);
    CHECK_EQ(facade->rewrite.identity.rewritten_flag, 1u);
    CHECK_EQ(facade->rewrite.identity.direction_flag,
             REWRITE_DIRECTION_HORIZONTAL);
    CHECK_EQ(facade->rewrite.identity.rewrite_rule_version,
             REWRITE_RULE_VERSION);
    rewrite_map_sha256((const uint8_t *)REWRITE_SOURCE, source_len, digest);
    CHECK(memcmp(digest, facade->rewrite.identity.source_sha256,
                 REWRITE_SHA256_BYTES) == 0);
    CHECK(rewrite_map_orig_to_conv(&facade->rewrite,
                                   facade->rewrite.original_size,
                                   &mapped) == REWRITE_OK);
    CHECK_EQ(mapped, facade->rewrite.byte_count);
    CHECK(rewrite_map_conv_to_orig(&facade->rewrite,
                                   facade->rewrite.byte_count,
                                   &mapped) == REWRITE_OK);
    CHECK_EQ(mapped, facade->rewrite.original_size);
    CHECK(rewrite_map_orig_to_conv(&facade->rewrite,
                                   facade->rewrite.original_size + 1u,
                                   &mapped) == REWRITE_ERR_OFFSET);
    CHECK(rewrite_map_validate(&facade->rewrite.identity,
                               (const uint8_t *)REWRITE_SOURCE,
                               (uint32_t)source_len,
                               REWRITE_DIRECTION_VERTICAL,
                               REWRITE_RULE_VERSION) ==
          REWRITE_ERR_DIRECTION_MISMATCH);
    CHECK(rewrite_map_validate(&facade->rewrite.identity,
                               (const uint8_t *)"different", 9u,
                               REWRITE_DIRECTION_HORIZONTAL,
                               REWRITE_RULE_VERSION) ==
          REWRITE_ERR_SOURCE_MISMATCH);

    memset(&duplicate_request, 0, sizeof(duplicate_request));
    duplicate_request.guest_path = "m_bridge.nss";
    duplicate_request.source = (const uint8_t *)REWRITE_SOURCE;
    duplicate_request.source_size = (uint32_t)source_len;
    duplicate_request.direction_flag = REWRITE_DIRECTION_HORIZONTAL;
    duplicate_request.rewrite_rule_version = REWRITE_RULE_VERSION;
    duplicate_request.input_rewritten_flag = 1u;
    memset(&duplicate_result, 0, sizeof(duplicate_result));
    CHECK(rewrite_map_rewrite(&duplicate_request, &duplicate_result) ==
          REWRITE_ERR_ALREADY_REWRITTEN);
    rewrite_map_free(&duplicate_result);

    CHECK(facade->has_package_info == 1);
    CHECK_EQ(facade->package_info.script_id, TEST_SCRIPT_ID);
    CHECK_EQ(facade->package_info.script_version, TEST_SCRIPT_VERSION);
    CHECK_EQ(facade->package_info.source_size, source_len);
    CHECK_EQ(facade->package_info.converted_size, source_len + 5u);
    CHECK(memcmp(facade->package_info.source_sha256, digest,
                 SAVE_SHA256_SIZE) == 0);

    memset(&requirements, 0, sizeof(requirements));
    requirements.encoding = 936u;
    requirements.rewrite_version = 1u;
    requirements.capabilities = SP_STATE | SP_TEXT | SP_INPUT;
    memcpy(requirements.source_id, digest, 32u);

    memset(rows, 0, sizeof(rows));
    rows[0].opcode = SP_READ;
    rows[0].operand = 0u;
    rows[0].source_offset = 0u;
    rows[0].converted_offset = 0u;
    rows[1].opcode = SP_JUMP_FALSE;
    rows[1].operand = 4u * (uint32_t)SP_ROW_SIZE;
    rows[1].source_offset = 1u;
    rows[1].converted_offset = 1u;
    rows[2].opcode = SP_SHOW;
    rows[2].operand = 0u;
    rows[2].source_offset = 2u;
    rows[2].converted_offset = 2u;
    rows[3].opcode = SP_WAIT_INPUT;
    rows[3].operand = 0u;
    rows[3].source_offset = 3u;
    rows[3].converted_offset = 3u;
    rows[4].opcode = SP_RETURN;
    rows[4].operand = 0u;
    rows[4].source_offset = 4u;
    rows[4].converted_offset = 4u;
    memcpy(strings, FIRST_LINE, sizeof(FIRST_LINE));
    pack_len = build_sp35_pack(pack_blob, rows, 5u, strings,
                               (uint32_t)sizeof(FIRST_LINE), &requirements,
                               (uint32_t)source_len,
                               facade->rewrite.byte_count);
    CHECK(executor_facade_mount_program(facade, pack_blob, pack_len,
                                        &requirements, &why) == MOUNT_OK);
    CHECK_EQ(why, SP_OK);
    CHECK(facade->package != NULL);
    CHECK(facade->instance.package != NULL);
    CHECK(script_view(&facade->instance) != NULL);
    CHECK_EQ(script_view(&facade->instance)->count, 5u);
    CHECK_EQ(script_view(&facade->instance)->capabilities,
             SP_STATE | SP_TEXT | SP_INPUT);
    facade->instance.slots[0] = 1u;

    memset(&out, 0, sizeof(out));
    CHECK(executor_facade_run_vm(facade, 16u, &out) == VM_WAIT_ACK);
    CHECK_EQ(out.pc, 2u);
    CHECK_EQ(out.submissions, 1u);
    CHECK_EQ(out.pending_cmd_seq, 1u);
    CHECK_EQ(facade->vm.state, VM_WAIT_ACK);
    CHECK_EQ(facade->vm.guest_eval_count, 0u);
    CHECK_EQ(bcr_backend_record_count(&facade->vm_backend), 1u);
    CHECK_EQ(bcr_backend_effect_count(&facade->vm_backend), 0u);
    CHECK_EQ(bcr_backend_stats(&facade->vm_backend)->accepted_pending, 1u);
    CHECK_EQ(vm_engine->call_count, 1u);
    CHECK(vm_engine->calls[0].kind == BCR_KIND_SHOW_TEXT);
    CHECK(strcmp(vm_engine->calls[0].params.value.show_text.text,
                 FIRST_LINE) == 0);

    memset(&out, 0, sizeof(out));
    CHECK(executor_facade_run_vm(facade, 16u, &out) == VM_WAIT_ACK);
    CHECK_EQ(out.steps_taken, 0u);
    CHECK_EQ(out.submissions, 0u);
    CHECK_EQ(facade->instance.pc, 2u);
    CHECK_EQ(vm_engine->call_count, 1u);

    memset(&completion, 0, sizeof(completion));
    completion.instance_id = TEST_INSTANCE;
    completion.generation = TEST_GENERATION;
    completion.sequence = 99u;
    completion.thread_id = TEST_OWNER;
    CHECK(executor_facade_ack_vm(facade, &completion) == 0);
    CHECK(facade->vm.state == VM_WAIT_ACK);
    completion.sequence = facade->vm.pending_cmd_seq;
    CHECK(bcr_backend_ack(&facade->vm_backend, &completion) ==
          BCR_ACK_COMMITTED);
    CHECK(executor_facade_ack_vm(facade, &completion) == 1);
    CHECK(facade->vm.state == VM_RUNNING);
    CHECK_EQ(facade->instance.pc, 3u);
    CHECK_EQ(bcr_backend_effect_count(&facade->vm_backend), 1u);
    CHECK(executor_facade_ack_vm(facade, &completion) == 0);
    CHECK_EQ(bcr_backend_effect_count(&facade->vm_backend), 1u);

    memset(&out, 0, sizeof(out));
    CHECK(executor_facade_run_vm(facade, 16u, &out) == VM_WAIT_INPUT);
    CHECK_EQ(out.pc, 3u);
    CHECK_EQ(out.submissions, 1u);
    CHECK_EQ(facade->vm.wait_mask, 1u);
    CHECK_EQ(bcr_backend_record_count(&facade->vm_backend), 2u);
    CHECK_EQ(bcr_backend_effect_count(&facade->vm_backend), 2u);
    CHECK_EQ(vm_engine->call_count, 2u);
    CHECK(vm_engine->calls[1].kind == BCR_KIND_WAIT_INPUT);
    CHECK_EQ(vm_engine->calls[1].params.value.wait_input.input_mask, 1u);
    CHECK(executor_facade_input_vm(facade, 2u) == 0);
    CHECK(script_vm_on_input(&facade->vm, TEST_INSTANCE,
                             TEST_GENERATION + 1u, 1u) == 0);
    CHECK(facade->vm.state == VM_WAIT_INPUT);
    CHECK(executor_facade_input_vm(facade, 1u) == 1);
    CHECK(facade->vm.state == VM_RUNNING);
    CHECK_EQ(facade->instance.pc, 4u);
    CHECK(executor_facade_input_vm(facade, 1u) == 0);

    memset(&out, 0, sizeof(out));
    CHECK(executor_facade_run_vm(facade, 16u, &out) == VM_DONE);
    CHECK_EQ(out.pc, 4u);
    CHECK_EQ(out.steps_taken, 1u);
    CHECK_EQ(facade->vm.native_steps, 5u);
    CHECK_EQ(facade->vm.logic_time, 5u);
    CHECK_EQ(facade->vm.guest_eval_count, 0u);
    CHECK_EQ(facade->vm.next_sequence, 3u);
    CHECK_EQ(bcr_backend_record_count(&facade->vm_backend), 2u);
    CHECK_EQ(bcr_backend_effect_count(&facade->vm_backend), 2u);
    CHECK_EQ(bcr_backend_stats(&facade->vm_backend)->completed_total, 2u);
    CHECK_EQ(bcr_backend_stats(&facade->vm_backend)->pending_count, 0u);
    CHECK_EQ(bcr_backend_stats(&facade->vm_backend)->duplicate_acks, 0u);
    {
        const BcrEffect *show = bcr_backend_effect_at(&facade->vm_backend, 0u);
        CHECK(show != NULL);
        if (show != NULL) {
            CHECK(show->kind == BCR_KIND_SHOW_TEXT);
            CHECK(strcmp(show->visible_text, FIRST_LINE) == 0);
        }
    }
    memset(&out, 0, sizeof(out));
    CHECK(executor_facade_run_vm(facade, 16u, &out) == VM_DONE);
    CHECK_EQ(out.steps_taken, 0u);

    /* Expression short-circuit: false AND skips RHS writes/random. */
    memset(expr_code, 0, sizeof(expr_code));
    set_expr_insn(&expr_code[0], VM_EXPR_OP_BOOL, 0u, 0, NULL);
    set_expr_insn(&expr_code[1], VM_EXPR_OP_AND, 6u, 0, NULL);
    set_expr_insn(&expr_code[2], VM_EXPR_OP_INT, 0u, 5, NULL);
    set_expr_insn(&expr_code[3], VM_EXPR_OP_WRITE,
                  (uint32_t)VM_EXPR_EFFECT_WRITE, 0, NULL);
    set_expr_insn(&expr_code[4], VM_EXPR_OP_EFFECT,
                  (uint32_t)VM_EXPR_EFFECT_RANDOM, 0, NULL);
    set_expr_insn(&expr_code[5], VM_EXPR_OP_TO_BOOL, 0u, 0, NULL);
    set_expr_insn(&expr_code[6], VM_EXPR_OP_END, 0u, 0, NULL);
    expr_program.code = expr_code;
    expr_program.count = 7u;
    expr_program.local_count = 0u;
    effect_reset(&fixture);
    CHECK(executor_facade_eval_expr(facade, &expr_program, effect_callback,
                                    &fixture, 64u, &value) == VM_EXPR_OK);
    CHECK(value.type == VM_EXPR_BOOL);
    CHECK_EQ(value.as.boolean, 0);
    CHECK_EQ(facade->expr_vm.steps, 3u);
    CHECK_EQ(facade->expr_vm.effect_calls, 0u);
    CHECK_EQ(fixture.write_count, 0u);
    CHECK_EQ(fixture.random_calls, 0u);
    expr_false = value.as.boolean;

    /* Expression short-circuit: true OR skips RHS writes/random. */
    set_expr_insn(&expr_code[0], VM_EXPR_OP_BOOL, 0u, 1, NULL);
    set_expr_insn(&expr_code[1], VM_EXPR_OP_OR, 6u, 0, NULL);
    effect_reset(&fixture);
    CHECK(executor_facade_eval_expr(facade, &expr_program, effect_callback,
                                    &fixture, 64u, &value) == VM_EXPR_OK);
    CHECK(value.type == VM_EXPR_BOOL);
    CHECK_EQ(value.as.boolean, 1);
    CHECK_EQ(facade->expr_vm.steps, 3u);
    CHECK_EQ(facade->expr_vm.effect_calls, 0u);
    CHECK_EQ(fixture.write_count, 0u);
    CHECK_EQ(fixture.random_calls, 0u);
    expr_true = value.as.boolean;

    /* Selected true AND branch executes both visible effects exactly once. */
    set_expr_insn(&expr_code[0], VM_EXPR_OP_BOOL, 0u, 1, NULL);
    set_expr_insn(&expr_code[1], VM_EXPR_OP_AND, 6u, 0, NULL);
    effect_reset(&fixture);
    CHECK(executor_facade_eval_expr(facade, &expr_program, effect_callback,
                                    &fixture, 64u, &value) == VM_EXPR_OK);
    CHECK_EQ(value.as.boolean, 1);
    CHECK_EQ(facade->expr_vm.steps, 7u);
    CHECK_EQ(facade->expr_vm.effect_calls, 2u);
    CHECK_EQ(fixture.write_count, 1u);
    CHECK_EQ(fixture.random_calls, 1u);
    CHECK_EQ(fixture.writes[0], 5);

    CHECK_EQ(expr_false, 0);
    CHECK_EQ(expr_true, 1);
    run_control_case(facade, (int64_t)expr_true, 111);
    run_control_case(facade, (int64_t)expr_false, 222);
}

/* ------------------------------------------------------------------ */
/* Stage 4: dialogue, audio, layers, motion and input consumers       */
/* ------------------------------------------------------------------ */

static void make_dialogue_config(DlgConfig *config, uint32_t chars_per_page)
{
    memset(config, 0, sizeof(*config));
    config->canvas_w = 320u;
    config->canvas_h = 180u;
    config->text_box.x = 10u;
    config->text_box.y = 50u;
    config->text_box.w = 64u;
    config->text_box.h = 48u;
    config->name_x = 10u;
    config->name_y = 10u;
    config->cell_w = 8u;
    config->cell_h = 16u;
    config->line_height = 16u;
    config->name_pad = 4u;
    config->chars_per_page = chars_per_page;
}

static void stage_narrow_consumers(ExecutorFacade *facade)
{
    static const uint8_t cp936_name[4] = {0xD0u, 0xD5u, 0xC3u, 0xFBu};
    static const uint8_t cp936_text[12] = {
        0xD6u, 0xD0u, 'A', 0xCEu, 0xC4u, '\n',
        0xB0u, 0xA2u, 'B', 0xC3u, 0xFBu, 'C'
    };
    static const char FIRST_LINE[] = "first line";
    DlgConfig dialogue_config;
    const BcrEffect *show_effect;
    int advanced = 0;
    uint32_t fast_pages = 0u;
    RrOrigin resource_origin;
    RrHandle handle;
    RrHandle handle2;
    uint32_t request_id = 0u;
    uint32_t content_id = 0u;
    uint32_t address_id = 0u;
    LcLayerSpec layer_spec;
    LcDraw draws[4];
    uint32_t draw_count = 0u;
    uint32_t audio_generation = 0u;
    const AcCompletion *audio_completion;
    MotionSpec motion_spec;
    MotionSnapshot snapshot;
    uint32_t move_id = 0u;
    uint32_t fade_id = 0u;
    InputWaitSpec wait_spec;
    InputEvent input_event;
    InputOutcome input_outcome;
    const InputInstanceState *input_state;

    begin_stage("dialogue_audio_layer_motion_input_consumers");
    make_dialogue_config(&dialogue_config, 5u);
    CHECK(executor_facade_dialogue_init(facade, &dialogue_config) == DLG_OK);
    show_effect = bcr_backend_effect_at(&facade->vm_backend, 0u);
    CHECK(show_effect != NULL);
    if (show_effect != NULL) {
        CHECK(executor_facade_consume_show_text(facade, show_effect) ==
              DLG_OK);
        CHECK(dlg_is_completed(&facade->dialogue) == 1);
        CHECK_EQ(facade->dialogue.page_count, 2u);
        CHECK_EQ(facade->dialogue.page_steps, 2u);
        CHECK_EQ(facade->dialogue.text_size, strlen(FIRST_LINE));
        CHECK(memcmp(facade->dialogue.text, FIRST_LINE,
                     strlen(FIRST_LINE)) == 0);
    }

    make_dialogue_config(&dialogue_config, 3u);
    CHECK(executor_facade_dialogue_init(facade, &dialogue_config) == DLG_OK);
    CHECK(dlg_set_name(&facade->dialogue, cp936_name,
                       sizeof(cp936_name)) == DLG_OK);
    CHECK_EQ(facade->dialogue.name.glyph_count, 2u);
    CHECK(executor_facade_dialogue_begin(facade, cp936_name,
                                         sizeof(cp936_name), cp936_text,
                                         sizeof(cp936_text)) == DLG_OK);
    CHECK_EQ(facade->dialogue.name.glyph_count, 2u);
    CHECK_EQ(facade->dialogue.page_count, 3u);
    CHECK(facade->dialogue.placed_count > 0u);
    CHECK(executor_facade_dialogue_advance(facade, &advanced) == DLG_OK);
    CHECK_EQ(advanced, 1);
    CHECK_EQ(facade->dialogue.page_index, 1u);
    CHECK_EQ(facade->dialogue.page_steps, 1u);
    CHECK_EQ(facade->dialogue.normal_advances, 1u);
    CHECK(executor_facade_dialogue_fast_forward(facade,
                                                &fast_pages) == DLG_OK);
    CHECK_EQ(fast_pages, 1u);
    CHECK(dlg_is_completed(&facade->dialogue) == 1);
    CHECK_EQ(facade->dialogue.page_steps, 3u);
    CHECK_EQ(facade->dialogue.fast_pages_advanced, 1u);
    CHECK(executor_facade_dialogue_advance(facade, &advanced) ==
          DLG_ERR_STATE);

    memset(&resource_origin, 0, sizeof(resource_origin));
    resource_origin.script_id = TEST_SCRIPT_ID;
    resource_origin.statement_no = 30u;
    resource_origin.caller_thread = (uint32_t)TEST_OWNER;
    CHECK(rr_register_asset(&facade->resources, 1u, "voice/a", 500u,
                            10u) == RR_OK);
    CHECK(rr_register_alias(&facade->resources, "voice/current",
                            "voice/a") == RR_OK);
    memset(&handle, 0, sizeof(handle));
    CHECK(rr_resolve(&facade->resources, "voice/current", &resource_origin,
                     &handle) == RR_OK);
    CHECK_EQ(handle.asset_id, 1u);
    CHECK_EQ(handle.address_id, 500u);
    CHECK_EQ(handle.content_id, 10u);
    CHECK_EQ(handle.scene_generation, TEST_SCENE_GENERATION);
    CHECK(rr_begin_load(&facade->resources, &handle,
                        &request_id) == RR_OK);
    CHECK_EQ(request_id, 1u);
    CHECK_EQ(rr_pending_count(&facade->resources), 1u);
    CHECK(rr_complete_load(&facade->resources, request_id, 99u,
                           TEST_SCENE_GENERATION, 10u) == RR_ERR_LATE_OWNER);
    CHECK_EQ(rr_pending_count(&facade->resources), 1u);
    CHECK(rr_complete_load(&facade->resources, request_id,
                           (uint32_t)TEST_INSTANCE, TEST_SCENE_GENERATION,
                           10u) == RR_OK);
    CHECK(rr_complete_load(&facade->resources, request_id,
                           (uint32_t)TEST_INSTANCE, TEST_SCENE_GENERATION,
                           10u) == RR_ERR_DUPLICATE_RESULT);
    CHECK(rr_consume(&facade->resources, &handle, &content_id,
                     &address_id) == RR_OK);
    CHECK_EQ(content_id, 10u);
    CHECK_EQ(address_id, 500u);
    CHECK_EQ(rr_pending_count(&facade->resources), 0u);
    CHECK(rr_replace_content(&facade->resources, 1u, 11u) == RR_OK);
    CHECK(rr_consume(&facade->resources, &handle, &content_id,
                     &address_id) == RR_ERR_STALE);
    memset(&handle2, 0, sizeof(handle2));
    CHECK(rr_resolve(&facade->resources, "voice/a", &resource_origin,
                     &handle2) == RR_OK);
    CHECK_EQ(handle2.content_id, 11u);
    CHECK_EQ(handle2.asset_generation, 2u);
    CHECK_EQ(handle2.address_id, 500u);

    memset(&layer_spec, 0, sizeof(layer_spec));
    layer_spec.layer_id = 10u;
    layer_spec.kind = LC_KIND_BG;
    layer_spec.asset_id = 1u;
    layer_spec.content_id = 10u;
    layer_spec.generation = TEST_SCENE_GENERATION;
    layer_spec.image_width = 16u;
    layer_spec.image_height = 16u;
    layer_spec.crop_w = 16u;
    layer_spec.crop_h = 16u;
    layer_spec.dest_w = 16u;
    layer_spec.dest_h = 16u;
    layer_spec.alpha = 255u;
    layer_spec.visible = true;
    layer_spec.origin.script_id = TEST_SCRIPT_ID;
    layer_spec.origin.statement_no = 30u;
    layer_spec.origin.caller_thread = (uint32_t)TEST_OWNER;
    CHECK(lc_set_layer(&facade->layers, &layer_spec) == LC_OK);
    memset(draws, 0, sizeof(draws));
    CHECK(lc_build_display_list(&facade->layers, draws, 4u,
                                &draw_count) == LC_OK);
    CHECK_EQ(draw_count, 1u);
    CHECK_EQ(draws[0].layer_id, 10u);
    CHECK_EQ(draws[0].content_id, 10u);
    CHECK_EQ(draws[0].clip_w, 16u);
    memset(g_canvas, 0, sizeof(g_canvas));
    CHECK(lc_render(&facade->layers, g_canvas, LC_CANVAS_WIDTH,
                    LC_CANVAS_HEIGHT) == LC_OK);
    CHECK_EQ(facade->layers.stats.render_calls, 1u);
    CHECK_EQ(facade->layers.stats.last_draw_count, 1u);
    CHECK_EQ(g_canvas[0], lc_source_pixel(10u, 0u, 0u));
    CHECK_EQ(g_canvas[15u + 15u * LC_CANVAS_WIDTH],
             lc_source_pixel(10u, 15u, 15u));
    CHECK_EQ(g_canvas[16u], LC_CLEAR_BGRA);

    CHECK(ac_register_clip(&facade->audio, 1u, 8u) == AC_OK);
    CHECK(ac_register_clip(&facade->audio, 1u, 4u) ==
          AC_ERR_DUPLICATE_CLIP);
    CHECK(executor_facade_audio_play(facade, 0u, 10u, 1u, 80u, false, 0u,
                                     30u, &audio_generation) == AC_OK);
    CHECK_EQ(audio_generation, 1u);
    CHECK_EQ(ac_active_channels(&facade->audio), 1u);
    CHECK(executor_facade_audio_play(facade, 0u, 11u, 1u, 50u, false, 0u,
                                     31u, &audio_generation) ==
          AC_ERR_CHANNEL_BUSY);
    CHECK(ac_advance(&facade->audio, 2u) == AC_OK);
    CHECK_EQ(facade->audio.channels[0].sample_cursor, 2u);
    CHECK(ac_stop(&facade->audio, 0u, 2u) == AC_OK);
    CHECK(facade->audio.channels[0].state == AC_STATE_FADING_OUT);
    CHECK(ac_advance(&facade->audio, 1u) == AC_OK);
    CHECK(facade->audio.channels[0].state == AC_STATE_FADING_OUT);
    CHECK(ac_advance(&facade->audio, 1u) == AC_OK);
    CHECK(facade->audio.channels[0].state == AC_STATE_IDLE);
    CHECK_EQ(ac_active_channels(&facade->audio), 0u);
    CHECK_EQ(ac_completion_count(&facade->audio), 1u);
    CHECK_EQ(facade->audio.stats.fade_frames, 2u);
    audio_completion = ac_completion_at(&facade->audio, 0u);
    CHECK(audio_completion != NULL);
    if (audio_completion != NULL) {
        CHECK(audio_completion->reason == AC_DONE_FADE_OUT);
        CHECK_EQ(audio_completion->cue_id, 10u);
        CHECK_EQ(audio_completion->sample_cursor, 4u);
    }

    motion_spec = motion_move_spec(5u, 0u, 100u, -20, 10, 80, 110);
    CHECK(motion_add(&facade->motion, &motion_spec, &move_id) == MOTION_OK);
    motion_spec = motion_fade_spec(2u, 0u, 100u, 0u, MOTION_Q16_ONE);
    CHECK(motion_add(&facade->motion, &motion_spec, &fade_id) == MOTION_OK);
    CHECK(motion_voice_start(&facade->motion, 77u, 10u, 140u) == MOTION_OK);
    CHECK_EQ(facade->motion.wait_pending, 1u);
    CHECK(motion_tick(&facade->motion, 50u) == MOTION_OK);
    memset(&snapshot, 0, sizeof(snapshot));
    CHECK(motion_snapshot(&facade->motion, &snapshot) == MOTION_OK);
    CHECK_EQ(snapshot.count, 2u);
    CHECK(snapshot.items[0].kind == MOTION_KIND_FADE);
    CHECK_EQ(snapshot.items[0].progress_q16, 32768u);
    CHECK_EQ(snapshot.items[0].values.alpha_q16, 32768u);
    CHECK(snapshot.items[1].kind == MOTION_KIND_MOVE);
    CHECK_EQ(snapshot.items[1].values.x, 30);
    CHECK_EQ(snapshot.items[1].values.y, 60);
    CHECK_EQ(facade->motion.event_count, 0u);
    CHECK_EQ(facade->motion.wait_pending, 1u);
    CHECK_EQ(snapshot.voice_active, 1u);
    CHECK(motion_tick(&facade->motion, 100u) == MOTION_OK);
    CHECK(motion_snapshot(&facade->motion, &snapshot) == MOTION_OK);
    CHECK(snapshot.items[0].terminal == MOTION_TERM_COMPLETED);
    CHECK(snapshot.items[1].terminal == MOTION_TERM_COMPLETED);
    CHECK_EQ(snapshot.items[1].values.x, 80);
    CHECK_EQ(snapshot.items[1].values.y, 110);
    CHECK_EQ(facade->motion.event_count, 2u);
    CHECK_EQ(facade->motion.wait_pending, 1u);
    CHECK_EQ(facade->motion.wait_released, 0u);
    CHECK(motion_tick(&facade->motion, 140u) == MOTION_OK);
    CHECK_EQ(facade->motion.event_count, 4u);
    CHECK(facade->motion.events[2].type == MOTION_EVENT_VOICE);
    CHECK_EQ(facade->motion.events[2].id, 77u);
    CHECK_EQ(facade->motion.events[2].tick, 140u);
    CHECK(facade->motion.events[3].type == MOTION_EVENT_WAIT_RELEASE);
    CHECK_EQ(facade->motion.events[3].tick, 140u);
    CHECK_EQ(facade->motion.wait_pending, 0u);
    CHECK_EQ(facade->motion.wait_released, 1u);
    CHECK_EQ(facade->motion.release_tick, 140u);
    CHECK_EQ(move_id, 1u);
    CHECK_EQ(fade_id, 2u);

    memset(&wait_spec, 0, sizeof(wait_spec));
    wait_spec.kind = INPUT_WAIT_ADVANCE;
    wait_spec.tag = 10u;
    wait_spec.auto_allowed = 0u;
    CHECK(input_push_wait(&facade->input, TEST_INSTANCE, TEST_GENERATION,
                          &wait_spec) == INPUT_OK);
    memset(&input_event, 0, sizeof(input_event));
    input_event.event_id = 1u;
    input_event.instance_id = TEST_INSTANCE;
    input_event.generation = TEST_GENERATION;
    input_event.kind = INPUT_EVENT_PRESS;
    input_event.button = INPUT_BUTTON_CONFIRM;
    input_event.tick = 1u;
    memset(&input_outcome, 0, sizeof(input_outcome));
    CHECK(input_dispatch(&facade->input, &input_event,
                         &input_outcome) == INPUT_OK);
    CHECK_EQ(input_outcome.consumed, 1u);
    CHECK(input_outcome.action == INPUT_ACTION_HOLD_START);
    CHECK(input_dispatch(&facade->input, &input_event,
                         &input_outcome) == INPUT_DUPLICATE);
    CHECK_EQ(input_outcome.consumed, 0u);
    input_event.event_id = 2u;
    input_event.kind = INPUT_EVENT_RELEASE;
    input_event.tick = 2u;
    memset(&input_outcome, 0, sizeof(input_outcome));
    CHECK(input_dispatch(&facade->input, &input_event,
                         &input_outcome) == INPUT_OK);
    CHECK_EQ(input_outcome.consumed, 1u);
    CHECK(input_outcome.action == INPUT_ACTION_ADVANCE);
    CHECK_EQ(input_outcome.next_wait_kind, INPUT_WAIT_NONE);
    input_state = input_instance(&facade->input, TEST_INSTANCE);
    CHECK(input_state != NULL);
    if (input_state != NULL) {
        CHECK_EQ(input_state->advance_count, 1u);
        CHECK_EQ(input_state->wait_depth, 0u);
        CHECK_EQ(input_state->hold_active, 0u);
    }
}

/* ------------------------------------------------------------------ */
/* Stage 5: five async wait kinds and lost-receipt recovery dedup     */
/* ------------------------------------------------------------------ */

static void stage_waits_and_recovery(ExecutorFacade *facade,
                                     const RecoveryEngine *recovery_engine)
{
    uint64_t wait_ids[5];
    uint64_t timer_wait = 0u;
    WsgDeliverResult delivered;
    WsgWake wake;
    WsgStats *wait_stats;
    uint32_t expired = 0u;
    RcvSegment segment;
    RcvCommandSpec specs[3];
    RcvRunResult run;
    RcvQueryResult query;
    BcrCompletion completion;
    BcrCompletion wrong_thread;
    const BcrEffect *effect;
    uint32_t bad_index = 0u;
    uint32_t i;

    begin_stage("five_async_waits_and_recovery_dedup");
    memset(&delivered, 0, sizeof(delivered));
    CHECK(executor_facade_arm_wait(facade, WSG_WAIT_TIMER, 1u, 0u, 0u,
                                   10u, 100u, &wait_ids[0]) == WSG_OK);
    CHECK(executor_facade_arm_wait(facade, WSG_WAIT_VOICE, 21u, 3u, 0u,
                                   20u, 0u, &wait_ids[1]) == WSG_OK);
    CHECK(executor_facade_arm_wait(facade, WSG_WAIT_ANIMATION, 31u, 2u, 0u,
                                   30u, 0u, &wait_ids[2]) == WSG_OK);
    CHECK(executor_facade_arm_wait(facade, WSG_WAIT_INPUT, 0u, 0u, 0x5u,
                                   40u, 0u, &wait_ids[3]) == WSG_OK);
    CHECK(executor_facade_arm_wait(facade, WSG_WAIT_RESOURCE, 51u, 7u, 0u,
                                   50u, 0u, &wait_ids[4]) == WSG_OK);
    for (i = 0u; i < 5u; ++i) {
        CHECK_EQ(wait_ids[i], (uint64_t)i + 1u);
    }
    CHECK_EQ(wsg_active_wait_count(&facade->waits, TEST_INSTANCE), 5u);
    CHECK_EQ(wsg_stats(&facade->waits)->arms_armed, 5u);

    CHECK(executor_facade_deliver_wait(facade, 1001u, WSG_WAIT_TIMER, 10u,
                                       1u, 0u, 0u, &delivered) == WSG_OK);
    CHECK(delivered.disposition == WSG_DELIVER_MATCHED);
    CHECK_EQ(delivered.wait_id, wait_ids[0]);
    CHECK_EQ(delivered.wake_appended, 1u);
    CHECK(executor_facade_deliver_wait(facade, 1002u, WSG_WAIT_VOICE, 10u,
                                       21u, 3u, 0u, &delivered) == WSG_OK);
    CHECK(delivered.disposition == WSG_DELIVER_MATCHED);
    CHECK_EQ(delivered.wait_id, wait_ids[1]);
    CHECK(executor_facade_deliver_wait(facade, 1003u, WSG_WAIT_ANIMATION,
                                       10u, 31u, 2u, 0u,
                                       &delivered) == WSG_OK);
    CHECK(delivered.disposition == WSG_DELIVER_MATCHED);
    CHECK_EQ(delivered.wait_id, wait_ids[2]);
    CHECK(executor_facade_deliver_wait(facade, 1004u, WSG_WAIT_INPUT, 10u,
                                       0u, 0u, 0x4u, &delivered) == WSG_OK);
    CHECK(delivered.disposition == WSG_DELIVER_MATCHED);
    CHECK_EQ(delivered.wait_id, wait_ids[3]);
    CHECK(executor_facade_deliver_wait(facade, 1005u, WSG_WAIT_RESOURCE,
                                       10u, 51u, 7u, 0u,
                                       &delivered) == WSG_OK);
    CHECK(delivered.disposition == WSG_DELIVER_MATCHED);
    CHECK_EQ(delivered.wait_id, wait_ids[4]);
    CHECK_EQ(wsg_active_wait_count(&facade->waits, TEST_INSTANCE), 0u);
    wait_stats = (WsgStats *)wsg_stats(&facade->waits);
    CHECK(wait_stats != NULL);
    if (wait_stats != NULL) {
        CHECK_EQ(wait_stats->events_matched, 5u);
        CHECK_EQ(wait_stats->wakes, 5u);
    }
    CHECK_EQ(facade->waits.release_count, 1u);
    CHECK(wsg_release_at(&facade->waits, 0u) != NULL);
    if (wsg_release_at(&facade->waits, 0u) != NULL) {
        CHECK_EQ(wsg_release_at(&facade->waits, 0u)->resource_id, 51u);
        CHECK(wsg_release_at(&facade->waits, 0u)->trigger ==
              WSG_OUTCOME_EVENT);
    }
    for (i = 0u; i < 5u; ++i) {
        const WsgWake *logged = wsg_wake_at(&facade->waits, i);
        CHECK(logged != NULL);
        if (logged != NULL) {
            CHECK_EQ(logged->wait_id, wait_ids[i]);
            CHECK(logged->outcome == WSG_OUTCOME_EVENT);
            CHECK_EQ(logged->resume_statement_no, 10u + i * 10u);
        }
    }
    CHECK(wsg_wake_at(&facade->waits, 0u)->kind == WSG_WAIT_TIMER);
    CHECK(wsg_wake_at(&facade->waits, 1u)->kind == WSG_WAIT_VOICE);
    CHECK(wsg_wake_at(&facade->waits, 2u)->kind == WSG_WAIT_ANIMATION);
    CHECK(wsg_wake_at(&facade->waits, 3u)->kind == WSG_WAIT_INPUT);
    CHECK(wsg_wake_at(&facade->waits, 4u)->kind == WSG_WAIT_RESOURCE);
    for (i = 0u; i < 5u; ++i) {
        memset(&wake, 0, sizeof(wake));
        CHECK(wsg_next_wake(&facade->waits, &wake) == WSG_OK);
        CHECK_EQ(wake.wake_seq, (uint64_t)i + 1u);
        CHECK_EQ(wake.wait_id, wait_ids[i]);
    }
    CHECK(wsg_next_wake(&facade->waits, &wake) == WSG_ERR_NOT_FOUND);
    CHECK_EQ(wsg_pending_wake_count(&facade->waits), 0u);
    CHECK_EQ(wsg_stats(&facade->waits)->wake_drains, 5u);
    CHECK_EQ(wsg_stats(&facade->waits)->drain_empty, 1u);

    CHECK(executor_facade_deliver_wait(facade, 1001u, WSG_WAIT_TIMER, 10u,
                                       1u, 0u, 0u, &delivered) == WSG_OK);
    CHECK(delivered.disposition == WSG_DELIVER_DUPLICATE_IGNORED);
    CHECK_EQ(delivered.zero_state_writes, 1u);
    CHECK_EQ(delivered.wake_appended, 0u);
    CHECK_EQ(wsg_stats(&facade->waits)->wakes, 5u);
    CHECK_EQ(wsg_stats(&facade->waits)->duplicate_events, 1u);

    CHECK(executor_facade_arm_wait(facade, WSG_WAIT_TIMER, 2u, 0u, 0u,
                                   60u, 200u, &timer_wait) == WSG_OK);
    CHECK(wsg_advance_time(&facade->waits, 250u, &expired) == WSG_OK);
    CHECK_EQ(expired, 1u);
    CHECK_EQ(wsg_active_wait_count(&facade->waits, TEST_INSTANCE), 0u);
    CHECK_EQ(wsg_stats(&facade->waits)->timeouts, 1u);
    memset(&wake, 0, sizeof(wake));
    CHECK(wsg_next_wake(&facade->waits, &wake) == WSG_OK);
    CHECK(wake.outcome == WSG_OUTCOME_TIMEOUT);
    CHECK_EQ(wake.wait_id, timer_wait);
    CHECK_EQ(wake.completion_tick, 200u);
    CHECK(wsg_next_wake(&facade->waits, &wake) == WSG_ERR_NOT_FOUND);

    make_rcv_base(&specs[0], RCV_DOMAIN_VOICE, 1u, 21u);
    specs[0].args.voice.voice_id = 11u;
    specs[0].args.voice.track_id = 2u;
    specs[0].args.voice.volume = 80u;
    specs[0].args.voice.replay_tick = 5u;
    make_rcv_base(&specs[1], RCV_DOMAIN_LAYER, 2u, 22u);
    specs[1].args.layer.surface_id = 21u;
    specs[1].args.layer.layer = 3u;
    specs[1].args.layer.width = 640u;
    specs[1].args.layer.height = 360u;
    specs[1].args.layer.content_tag = 0x55u;
    make_rcv_base(&specs[2], RCV_DOMAIN_FLAG, 3u, 23u);
    specs[2].args.flag.flag_id = 6u;
    specs[2].args.flag.value = 1;

    memset(&segment, 0, sizeof(segment));
    CHECK(rcv_segment_precheck(&facade->recovery, &segment, 42u, specs, 3u,
                               &bad_index) == BCR_OK);
    CHECK_EQ(segment.prepared, 1u);
    CHECK_EQ(segment.count, 3u);
    CHECK_EQ(recovery_engine->call_count, 0u);
    CHECK_EQ(rcv_effect_count(&facade->recovery), 0u);

    memset(&run, 0, sizeof(run));
    CHECK(rcv_segment_run(&facade->recovery, &segment, &run) ==
          RCV_RUN_STOPPED_PENDING);
    CHECK(run.status == RCV_RUN_STOPPED_PENDING);
    CHECK_EQ(run.submitted_now, 1u);
    CHECK_EQ(segment.cursor, 1u);
    CHECK_EQ(recovery_engine->call_count, 1u);
    CHECK_EQ(rcv_effect_count(&facade->recovery), 0u);
    CHECK_EQ(run.recovery.complete, 0u);
    CHECK_EQ(run.recovery.blocked_index, 0u);
    CHECK(run.recovery.blocked_state == RCV_STATE_PENDING);
    CHECK_EQ(run.recovery.blocked_resume_statement_no, 21u);
    CHECK_EQ(run.recovery.next_index, 1u);
    CHECK_EQ(run.recovery.next_resume_statement_no, 22u);
    memset(&query, 0, sizeof(query));
    CHECK(rcv_query(&facade->recovery, TEST_INSTANCE, TEST_GENERATION, 1u,
                    &query) == BCR_QUERY_FOUND);
    CHECK(query.state == RCV_STATE_PENDING);
    CHECK(query.domain == RCV_DOMAIN_VOICE);
    CHECK_EQ(query.engine_value, 333u);

    CHECK(rcv_segment_run(&facade->recovery, &segment, &run) ==
          RCV_RUN_BLOCKED_UNRESOLVED);
    CHECK_EQ(run.submitted_now, 0u);
    CHECK_EQ(recovery_engine->call_count, 1u);
    CHECK_EQ(facade->recovery.stats.blocked_resumes, 1u);
    CHECK_EQ(rcv_effect_count(&facade->recovery), 0u);

    memset(&completion, 0, sizeof(completion));
    completion.instance_id = TEST_INSTANCE;
    completion.generation = TEST_GENERATION;
    completion.sequence = 1u;
    completion.thread_id = TEST_OWNER;
    completion.result_code = 0;
    completion.result_value = 333u;
    CHECK(rcv_ack(&facade->recovery, &completion) == BCR_ACK_COMMITTED);
    CHECK_EQ(rcv_effect_count(&facade->recovery), 1u);
    CHECK_EQ(facade->recovery.counts.voice, 1u);
    CHECK_EQ(facade->recovery.stats.notifications, 1u);
    effect = rcv_effect_at(&facade->recovery, 0u);
    CHECK(effect != NULL);
    if (effect != NULL) {
        CHECK(effect->kind == BCR_KIND_AUDIO_CUE);
        CHECK_EQ(effect->sequence, 1u);
        CHECK_EQ(effect->engine_value, 333u);
    }
    CHECK(rcv_ack(&facade->recovery, &completion) == BCR_ACK_DUPLICATE);
    CHECK_EQ(facade->recovery.stats.duplicate_notifications, 1u);
    CHECK_EQ(facade->recovery.stats.notifications, 2u);
    CHECK_EQ(rcv_backend_stats(&facade->recovery)->duplicate_acks, 1u);
    CHECK_EQ(facade->recovery.counts.total, 1u);
    CHECK_EQ(rcv_effect_count(&facade->recovery), 1u);
    wrong_thread = completion;
    wrong_thread.thread_id = TEST_OWNER + 1u;
    CHECK(rcv_ack(&facade->recovery, &wrong_thread) ==
          BCR_ACK_WRONG_THREAD);
    CHECK_EQ(facade->recovery.stats.wrong_thread_notifications, 1u);
    CHECK_EQ(facade->recovery.stats.notifications, 3u);
    CHECK_EQ(rcv_effect_count(&facade->recovery), 1u);

    CHECK(rcv_segment_refresh(&facade->recovery, &segment) == BCR_OK);
    rcv_recovery_point(&segment, &run.recovery);
    CHECK_EQ(run.recovery.blocked_index, RCV_NO_INDEX);
    CHECK_EQ(run.recovery.next_index, 1u);
    CHECK_EQ(run.recovery.complete, 0u);
    CHECK(segment.items[0].state == RCV_STATE_COMMITTED);
    CHECK(rcv_segment_run(&facade->recovery, &segment, &run) ==
          RCV_RUN_COMPLETED);
    CHECK_EQ(run.submitted_now, 2u);
    CHECK_EQ(recovery_engine->call_count, 3u);
    CHECK_EQ(rcv_effect_count(&facade->recovery), 3u);
    CHECK_EQ(run.recovery.complete, 1u);
    CHECK_EQ(run.recovery.next_index, 3u);
    CHECK_EQ(run.recovery.next_resume_statement_no, 0u);
    CHECK_EQ(facade->recovery.counts.voice, 1u);
    CHECK_EQ(facade->recovery.counts.layer, 1u);
    CHECK_EQ(facade->recovery.counts.save, 0u);
    CHECK_EQ(facade->recovery.counts.flag, 1u);
    CHECK_EQ(facade->recovery.counts.total, 3u);
    CHECK(rcv_effect_at(&facade->recovery, 1u)->kind ==
          BCR_KIND_PRESENT_FRAME);
    CHECK(rcv_effect_at(&facade->recovery, 2u)->kind == BCR_KIND_SET_FLAG);
    CHECK_EQ(rcv_effect_at(&facade->recovery, 2u)->commit_order, 3u);
    CHECK_EQ(recovery_engine->calls[0].sequence, 1u);
    CHECK_EQ(recovery_engine->calls[1].sequence, 2u);
    CHECK_EQ(recovery_engine->calls[2].sequence, 3u);
    CHECK_EQ(rcv_effect_at(&facade->recovery, 1u)->engine_value, 1002u);
    CHECK_EQ(rcv_effect_at(&facade->recovery, 2u)->engine_value, 1003u);
}

/* ------------------------------------------------------------------ */
/* Stage 6: slot 1 / 9998 interop and fail-closed recovery            */
/* ------------------------------------------------------------------ */

static void stage_save_interop_and_recovery(ExecutorFacade *facade)
{
    SaveSourceSpan spans[5];
    SaveSourceMap map;
    SaveRestoreContext context;
    SaveRestoreContext missing_context;
    SaveState state_ordinary;
    SaveState state_quick;
    SaveState restored;
    SaveState live;
    SaveState baseline;
    SaveState live_copy;
    SaveRestoreReport report;
    uint8_t encoded[SAVE_MAX_ENCODED_SIZE];
    uint8_t mutated[SAVE_MAX_ENCODED_SIZE];
    uint8_t snapshot[SAVE_MAX_ENCODED_SIZE];
    size_t encoded_len = 0u;
    uint32_t history_before;
    uint32_t source_len = (uint32_t)strlen(REWRITE_SOURCE);

    begin_stage("save_slot_interop_and_error_recovery");
    memset(spans, 0, sizeof(spans));
    memset(&map, 0, sizeof(map));
    CHECK(build_save_map_from_rewrite(&facade->rewrite,
                                      (const uint8_t *)REWRITE_SOURCE,
                                      source_len, spans, &map) == 1);
    CHECK_EQ(map.span_count, 5u);
    CHECK_EQ(map.source_size, facade->rewrite.original_size);
    CHECK_EQ(map.converted_size, facade->rewrite.byte_count);
    context.package = &facade->package_info;
    context.map = &map;

    make_save_state(&state_ordinary, &facade->package_info, spans, 2u, 0u);
    CHECK(save_state_validate(&state_ordinary) == SAVE_OK);
    CHECK(executor_facade_save_write(facade, SAVE_SLOT_ORDINARY,
                                     &state_ordinary) == SAVE_OK);
    CHECK(save_state_slot_size(&facade->save_slots,
                               SAVE_SLOT_ORDINARY) > 0u);
    CHECK(save_state_slot_copy(&facade->save_slots, SAVE_SLOT_ORDINARY,
                               SAVE_SLOT_QUICK) == SAVE_OK);
    memset(&restored, 0, sizeof(restored));
    memset(&report, 0, sizeof(report));
    CHECK(executor_facade_save_read(facade, SAVE_SLOT_QUICK, &context,
                                    &restored, &report) == SAVE_OK);
    CHECK_EQ(report.status, SAVE_OK);
    CHECK_EQ(report.kept_original, 0u);
    CHECK_EQ(report.statement_no, state_ordinary.origin.statement_no);
    CHECK(save_states_equal(&restored, &state_ordinary) == 1);
    CHECK(save_state_resume(&restored, 0x1u, 0u) ==
          SAVE_ERR_WAIT_MISMATCH);
    CHECK(save_state_resume(&restored, 0x3u, 0u) == SAVE_OK);
    CHECK_EQ(restored.wait.kind, SAVE_WAIT_NONE);
    history_before = restored.history_count;
    CHECK(save_state_advance(&restored, &map) == SAVE_OK);
    CHECK_EQ(restored.origin.statement_no, 3u);
    CHECK_EQ(restored.origin.orig_offset, spans[2].orig_offset);
    CHECK_EQ(restored.origin.converted_offset, spans[2].converted_offset);
    CHECK_EQ(restored.history_count, history_before + 1u);
    CHECK_EQ(restored.history[history_before].statement_no, 2u);

    make_save_state(&state_quick, &facade->package_info, spans, 4u, 1u);
    CHECK(save_state_validate(&state_quick) == SAVE_OK);
    CHECK(executor_facade_save_write(facade, SAVE_SLOT_QUICK,
                                     &state_quick) == SAVE_OK);
    CHECK(save_state_slot_copy(&facade->save_slots, SAVE_SLOT_QUICK,
                               SAVE_SLOT_ORDINARY) == SAVE_OK);
    memset(&restored, 0, sizeof(restored));
    memset(&report, 0, sizeof(report));
    CHECK(executor_facade_save_read(facade, SAVE_SLOT_ORDINARY, &context,
                                    &restored, &report) == SAVE_OK);
    CHECK_EQ(report.status, SAVE_OK);
    CHECK_EQ(report.kept_original, 0u);
    CHECK(save_states_equal(&restored, &state_quick) == 1);
    CHECK(save_state_resume(&restored, 0u, 0x9999u) ==
          SAVE_ERR_WAIT_MISMATCH);
    CHECK(save_state_resume(&restored, 0u, 0x1234u) == SAVE_OK);
    CHECK_EQ(restored.wait.kind, SAVE_WAIT_NONE);
    CHECK(save_state_advance(&restored, &map) == SAVE_OK);
    CHECK_EQ(restored.origin.statement_no, 5u);

    make_save_state(&live, &facade->package_info, spans, 1u, 2u);
    CHECK(save_state_validate(&live) == SAVE_OK);
    baseline = live;
    memset(encoded, 0, sizeof(encoded));
    CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &live, encoded,
                            sizeof(encoded), &encoded_len) == SAVE_OK);
    CHECK(encoded_len > SAVE_HEADER_SIZE);
    memcpy(mutated, encoded, encoded_len);
    mutated[SAVE_HEADER_SIZE + 5u] ^= 0x5Au;
    memcpy(snapshot, mutated, encoded_len);
    live_copy = baseline;
    memset(&report, 0, sizeof(report));
    CHECK(save_state_restore(mutated, encoded_len, &context, &live_copy,
                             &report) == SAVE_ERR_CRC_MISMATCH);
    CHECK(save_states_equal(&live_copy, &baseline) == 1);
    CHECK(memcmp(snapshot, mutated, encoded_len) == 0);
    CHECK_EQ(report.status, SAVE_ERR_CRC_MISMATCH);
    CHECK_EQ(report.kept_original, 1u);
    CHECK_EQ(report.statement_no, baseline.origin.statement_no);
    CHECK_EQ(report.orig_offset, baseline.origin.orig_offset);
    CHECK_EQ(report.converted_offset, baseline.origin.converted_offset);
    CHECK_EQ(report.wait_kind, baseline.wait.kind);
    CHECK_EQ(report.wait_input_mask, baseline.wait.input_mask);
    CHECK_EQ(report.logic_time, baseline.logic_time);

    missing_context.package = NULL;
    missing_context.map = &map;
    live_copy = baseline;
    memset(&report, 0, sizeof(report));
    CHECK(executor_facade_save_read(facade, SAVE_SLOT_ORDINARY,
                                    &missing_context, &live_copy,
                                    &report) == SAVE_ERR_MISSING_PACKAGE);
    CHECK(save_states_equal(&live_copy, &baseline) == 1);
    CHECK_EQ(report.status, SAVE_ERR_MISSING_PACKAGE);
    CHECK_EQ(report.kept_original, 1u);

    CHECK(save_state_resume(&live, 0x3u, 0u) == SAVE_ERR_WAIT_MISMATCH);
    CHECK(save_states_equal(&live, &baseline) == 1);
    CHECK(save_state_resume(&live, 0x5u, 0u) == SAVE_OK);
    CHECK_EQ(live.wait.kind, SAVE_WAIT_NONE);
    history_before = live.history_count;
    CHECK(save_state_advance(&live, &map) == SAVE_OK);
    CHECK_EQ(live.origin.statement_no, 2u);
    CHECK_EQ(live.origin.orig_offset, spans[1].orig_offset);
    CHECK_EQ(live.origin.converted_offset, spans[1].converted_offset);
    CHECK_EQ(live.history_count, history_before + 1u);
    CHECK_EQ(live.history[history_before].statement_no, 1u);
}

/* ------------------------------------------------------------------ */
/* Stage 7: type-change native <-> reference roundtrip                */
/* ------------------------------------------------------------------ */

static void stage_type_change_roundtrip(ExecutorFacade *facade)
{
    RswOrigin origins[4];
    RswState initial;
    RswState next;
    RswSwitchRequest request;
    RswHandoff handoff;
    RswReturnInfo info;
    RswCommandRecord command;
    const RswTraceEntry *trace;
    uint32_t i;

    begin_stage("type_change_switch_roundtrip");
    for (i = 0u; i < 4u; ++i) {
        origins[i] = make_rsw_origin(0x100u + i * 0x10u, 10u + i);
    }
    memset(&initial, 0, sizeof(initial));
    rsw_state_init(&initial, TEST_INSTANCE, TEST_GENERATION, &origins[0]);
    initial.logic_time = 100u;
    initial.global_count = 1u;
    initial.globals[0].id = 10u;
    initial.globals[0].type_tag = 3u;
    initial.globals[0].value = 99u;
    initial.frame_count = 1u;
    initial.frames[0].frame_id = 1u;
    initial.frames[0].caller_site = 0x472FBDu;
    initial.frames[0].return_origin = origins[0];
    initial.frames[0].local_count = 1u;
    initial.frames[0].locals[0].id = 100u;
    initial.frames[0].locals[0].type_tag = 2u;
    initial.frames[0].locals[0].value = 5u;
    CHECK(rsw_validate_state(&initial) == RSW_OK);
    CHECK(executor_facade_switch_init(facade, &initial) == RSW_OK);
    CHECK(rsw_machine_mode(&facade->switch_machine) == RSW_MODE_NATIVE);
    CHECK(rsw_state_equal(rsw_machine_state(&facade->switch_machine),
                          &initial) == 1);

    memset(&command, 0, sizeof(command));
    CHECK(rsw_command_submit(&facade->switch_machine, RSW_CMD_SAVE, 0x50u,
                             0x472FBDu, RSW_CMD_PHASE_COMMITTED,
                             &command) == RSW_OK);
    CHECK_EQ(command.sequence, 1u);
    CHECK(command.kind == RSW_CMD_SAVE);
    next = *rsw_machine_state(&facade->switch_machine);
    next.cursor = origins[1];
    next.logic_time = 101u;
    CHECK(executor_facade_switch_native_commit(facade, &next) == RSW_OK);
    CHECK_EQ(facade->switch_machine.native_steps_in_segment, 1u);
    CHECK_EQ(rsw_committed_count(&facade->switch_machine, RSW_CMD_SAVE), 1u);
    CHECK(rsw_origin_equal(&rsw_machine_state(&facade->switch_machine)->cursor,
                           &origins[1]) == 1);

    memset(&request, 0, sizeof(request));
    request.input_id = 0x9101u;
    request.caller_site = 0x472FBDu;
    request.reason = RSW_SWITCH_TYPE_CHANGE;
    request.origin = origins[1];
    request.at_segment_entry = 0u;
    request.at_safe_boundary = 1u;
    request.origin_mapped = 1u;
    request.recovery_point_mapped = 1u;
    memset(&handoff, 0, sizeof(handoff));
    CHECK(executor_facade_switch_to_reference(facade, &request,
                                              &handoff) == RSW_OK);
    CHECK_EQ(handoff.token, 1u);
    CHECK(handoff.reason == RSW_SWITCH_TYPE_CHANGE);
    CHECK_EQ(handoff.input_id, 0x9101u);
    CHECK_EQ(handoff.native_steps_at_switch, 1u);
    CHECK_EQ(handoff.entry_state.globals[0].type_tag, 3u);
    CHECK_EQ(handoff.entry_state.globals[0].value, 99u);
    CHECK_EQ(handoff.entry_state.frame_count, 1u);
    CHECK_EQ(handoff.entry_state.frames[0].locals[0].value, 5u);
    CHECK(rsw_machine_mode(&facade->switch_machine) == RSW_MODE_REFERENCE);

    memset(&command, 0, sizeof(command));
    CHECK(rsw_command_submit(&facade->switch_machine, RSW_CMD_TEXT, 0x60u,
                             0x472FBDu, RSW_CMD_PHASE_COMMITTED,
                             &command) == RSW_OK);
    CHECK_EQ(command.sequence, 2u);
    next = *rsw_machine_state(&facade->switch_machine);
    next.globals[0].type_tag = 1u;
    next.globals[0].value = 777u;
    next.cursor = origins[2];
    next.logic_time = 102u;
    CHECK(executor_facade_switch_step_reference(facade, &handoff,
                                                &next) == RSW_OK);
    CHECK_EQ(rsw_machine_state(&facade->switch_machine)->globals[0].type_tag,
             1u);
    CHECK_EQ(rsw_machine_state(&facade->switch_machine)->globals[0].value,
             777u);
    CHECK_EQ(rsw_machine_state(&facade->switch_machine)->logic_time, 102u);
    CHECK_EQ(rsw_committed_count(&facade->switch_machine, RSW_CMD_TEXT), 1u);

    memset(&info, 0, sizeof(info));
    CHECK(executor_facade_switch_to_native(facade, &handoff,
                                           &info) == RSW_OK);
    CHECK_EQ(info.token, 1u);
    CHECK_EQ(info.input_id, 0x9101u);
    CHECK(info.reason == RSW_SWITCH_TYPE_CHANGE);
    CHECK_EQ(info.reference_steps, 1u);
    CHECK_EQ(info.state_changed, 1u);
    CHECK_EQ(info.entry.stack_depth, 1u);
    CHECK_EQ(info.exit.stack_depth, 1u);
    CHECK_EQ(info.entry.global_count, 1u);
    CHECK_EQ(info.entry.local_count, 1u);
    CHECK(rsw_origin_equal(&info.exit.cursor, &origins[2]) == 1);
    CHECK(rsw_machine_mode(&facade->switch_machine) == RSW_MODE_NATIVE);
    CHECK_EQ(facade->switch_machine.active_handoff.token, 0u);
    CHECK_EQ(facade->switch_machine.switch_count, 1u);
    CHECK_EQ(facade->switch_machine.roundtrip_count, 1u);
    CHECK_EQ(facade->switch_machine.trace_count, 2u);
    trace = rsw_trace_at(&facade->switch_machine, 0u);
    CHECK(trace != NULL);
    if (trace != NULL) {
        CHECK(trace->kind == RSW_TRACE_TO_REFERENCE);
        CHECK_EQ(trace->token, 1u);
        CHECK(trace->reason == RSW_SWITCH_TYPE_CHANGE);
        CHECK_EQ(trace->stack_depth_before, 1u);
        CHECK_EQ(trace->stack_depth_after, 1u);
        CHECK_EQ(trace->reference_steps, 0u);
    }
    trace = rsw_trace_at(&facade->switch_machine, 1u);
    CHECK(trace != NULL);
    if (trace != NULL) {
        CHECK(trace->kind == RSW_TRACE_TO_NATIVE);
        CHECK_EQ(trace->token, 1u);
        CHECK_EQ(trace->reference_steps, 1u);
        CHECK_EQ(trace->stack_depth_before, 1u);
        CHECK_EQ(trace->stack_depth_after, 1u);
    }

    memset(&command, 0, sizeof(command));
    CHECK(rsw_command_submit(&facade->switch_machine, RSW_CMD_VOICE, 0x80u,
                             0x472FBDu, RSW_CMD_PHASE_COMMITTED,
                             &command) == RSW_OK);
    CHECK_EQ(command.sequence, 3u);
    next = *rsw_machine_state(&facade->switch_machine);
    next.cursor = origins[3];
    next.logic_time = 103u;
    CHECK(executor_facade_switch_native_commit(facade, &next) == RSW_OK);
    CHECK_EQ(facade->switch_machine.native_steps_in_segment, 1u);
    CHECK_EQ(rsw_committed_count(&facade->switch_machine, RSW_CMD_VOICE), 1u);
    CHECK_EQ(facade->switch_machine.native_steps_total, 2u);
    CHECK_EQ(facade->switch_machine.reference_steps_total, 1u);
    CHECK_EQ(rsw_unresolved_count(&facade->switch_machine), 0u);
    CHECK(rsw_origin_equal(&rsw_machine_state(&facade->switch_machine)->cursor,
                           &origins[3]) == 1);
    CHECK_EQ(rsw_machine_state(&facade->switch_machine)->globals[0].type_tag,
             1u);
    CHECK_EQ(rsw_machine_state(&facade->switch_machine)->globals[0].value,
             777u);
}

/* ------------------------------------------------------------------ */
/* Stage 8: cross-scene edge input and in-flight drain to zero       */
/* ------------------------------------------------------------------ */

static void stage_lifecycle_edge_and_drain(ExecutorFacade *facade)
{
    EdiOrigin old_origin = make_edi_origin(TEST_SCRIPT_ID, 1u, 200u);
    EdiOrigin new_origin = make_edi_origin(TEST_SCRIPT_ID, 2u, 500u);
    EdiInstanceSpec instance_spec;
    EdiInput edge;
    EdiDeliverResult delivered;
    EdiInstanceView view;
    EdiStats *edge_stats;
    DrOrigin drain_origin;
    DrAcquireSpec acquire;
    DrPresentSpec present;
    DrPresentResult present_result;
    DrDrainRequest drain;
    DrExitRequest exit_request;
    DrExitRecord exit_record;
    DrCompletion completion;
    DrCompleteResult complete_result;
    DrSnapshot snapshot;
    const DrDrainRecord *drain_record;
    const DrHandle *handle;
    const DrStats *drain_stats;
    uint64_t handle1 = 0u;
    uint64_t handle2 = 0u;

    begin_stage("scene_edge_input_and_inflight_drain_zero");

    instance_spec = make_edi_spec(10u, 1u, TEST_OWNER,
                                  EDI_PHASE_DIALOGUE_WAIT, old_origin);
    CHECK(edi_activate(&facade->edge_inputs, &instance_spec) == EDI_OK);
    instance_spec = make_edi_spec(20u, 1u, TEST_OWNER, EDI_PHASE_LOAD_WAIT,
                                  new_origin);
    CHECK(edi_activate(&facade->edge_inputs, &instance_spec) == EDI_OK);
    CHECK_EQ(facade->edge_inputs.queue_owner.instance_id, 10u);

    edge = make_edi_input(1000u, 20u, 1u, TEST_OWNER, 100u, new_origin);
    memset(&delivered, 0, sizeof(delivered));
    CHECK(edi_deliver(&facade->edge_inputs, &edge, &delivered) == EDI_OK);
    CHECK(delivered.disposition == EDI_IGNORED_WRONG_FOCUS);
    CHECK_EQ(delivered.state_writes, 0u);
    CHECK_EQ(delivered.visible_output_id, 0u);
    CHECK_EQ(delivered.queue_owner_preserved, 1u);
    CHECK_EQ(facade->edge_inputs.queue_owner.instance_id, 10u);
    memset(&view, 0, sizeof(view));
    CHECK(edi_instance_view(&facade->edge_inputs, 20u, &view) != 0);
    CHECK_EQ(view.sentence_no, 500u);
    CHECK_EQ(view.consume_count, 0u);

    CHECK(edi_set_focus(&facade->edge_inputs, 20u, 1u,
                        TEST_OWNER) == EDI_OK);
    edge = make_edi_input(1001u, 20u, 1u, TEST_OWNER, 101u, new_origin);
    memset(&delivered, 0, sizeof(delivered));
    CHECK(edi_deliver(&facade->edge_inputs, &edge, &delivered) == EDI_OK);
    CHECK(delivered.disposition == EDI_CONSUMED);
    CHECK_EQ(delivered.state_writes, 1u);
    CHECK_EQ(delivered.consume_seq, 1u);
    CHECK_EQ(delivered.next_sentence_no, 501u);
    CHECK_EQ(delivered.visible_output_id, 501u);
    CHECK(edi_instance_view(&facade->edge_inputs, 20u, &view) != 0);
    CHECK_EQ(view.sentence_no, 501u);
    CHECK(view.phase == EDI_PHASE_DIALOGUE_WAIT);
    CHECK_EQ(view.consume_count, 1u);
    CHECK(edi_instance_view(&facade->edge_inputs, 10u, &view) != 0);
    CHECK_EQ(view.sentence_no, 200u);
    CHECK_EQ(view.consume_count, 0u);

    edge.logical_tick = 102u;
    memset(&delivered, 0, sizeof(delivered));
    CHECK(edi_deliver(&facade->edge_inputs, &edge, &delivered) == EDI_OK);
    CHECK(delivered.disposition == EDI_IGNORED_DUPLICATE);
    CHECK_EQ(delivered.state_writes, 0u);
    CHECK_EQ(delivered.visible_output_id, 0u);
    CHECK(edi_instance_view(&facade->edge_inputs, 20u, &view) != 0);
    CHECK_EQ(view.sentence_no, 501u);
    CHECK_EQ(view.consume_count, 1u);

    edge = make_edi_input(1002u, 20u, 1u, TEST_OWNER, 103u, new_origin);
    edge.origin.statement_no = 999u;
    memset(&delivered, 0, sizeof(delivered));
    CHECK(edi_deliver(&facade->edge_inputs, &edge, &delivered) == EDI_OK);
    CHECK(delivered.disposition == EDI_IGNORED_ORIGIN_MISMATCH);
    CHECK_EQ(delivered.state_writes, 0u);
    CHECK(edi_instance_view(&facade->edge_inputs, 20u, &view) != 0);
    CHECK_EQ(view.sentence_no, 501u);
    edge_stats = (EdiStats *)edi_stats(&facade->edge_inputs);
    CHECK(edge_stats != NULL);
    if (edge_stats != NULL) {
        CHECK_EQ(edge_stats->consumed, 1u);
        CHECK_EQ(edge_stats->wrong_focus, 1u);
        CHECK_EQ(edge_stats->duplicate, 1u);
        CHECK_EQ(edge_stats->origin_mismatch, 1u);
    }

    drain_origin = make_dr_origin(TEST_SCRIPT_ID, TEST_SCRIPT_VERSION, 50u);
    CHECK(dr_open_generation(&facade->inflight, 4u, 1u, 12u, TEST_OWNER,
                             &drain_origin) == DR_OK);
    acquire = make_dr_acquire(5301u, 4u, 1u, 12u, TEST_OWNER,
                              DR_HANDLE_RESOURCE,
                              make_dr_origin(TEST_SCRIPT_ID,
                                             TEST_SCRIPT_VERSION, 60u),
                              100u);
    CHECK(dr_acquire(&facade->inflight, &acquire, &handle1) == DR_OK);
    CHECK_EQ(handle1, 1u);
    acquire = make_dr_acquire(5302u, 4u, 1u, 12u, TEST_OWNER,
                              DR_HANDLE_AUDIO,
                              make_dr_origin(TEST_SCRIPT_ID,
                                             TEST_SCRIPT_VERSION, 61u),
                              101u);
    CHECK(dr_acquire(&facade->inflight, &acquire, &handle2) == DR_OK);
    CHECK_EQ(handle2, 2u);
    acquire = make_dr_acquire(5303u, 4u, 1u, 13u, TEST_OWNER,
                              DR_HANDLE_RESOURCE,
                              make_dr_origin(TEST_SCRIPT_ID,
                                             TEST_SCRIPT_VERSION, 62u),
                              102u);
    CHECK(dr_acquire(&facade->inflight, &acquire, NULL) ==
          DR_ERR_UNSELECTED_BRANCH);
    dr_snapshot(&facade->inflight, &snapshot);
    CHECK_EQ(snapshot.active_handles, 2u);
    CHECK_EQ(snapshot.peak_handles, 2u);
    CHECK_EQ(snapshot.total_handles, 2u);

    present = make_dr_present(7101u, 4u, 1u, TEST_OWNER, 103u, 5u,
                              make_dr_origin(TEST_SCRIPT_ID,
                                             TEST_SCRIPT_VERSION, 61u));
    memset(&present_result, 0, sizeof(present_result));
    CHECK(dr_present(&facade->inflight, &present, &present_result) == DR_OK);
    CHECK(present_result.disposition == DR_PRESENT_SHOWN);
    CHECK_EQ(present_result.state_writes, 1u);
    CHECK_EQ(present_result.visible_outputs_total, 1u);

    memset(&exit_request, 0, sizeof(exit_request));
    exit_request = make_dr_exit(6401u, TEST_OWNER,
                                make_dr_origin(TEST_SCRIPT_ID,
                                               TEST_SCRIPT_VERSION, 62u),
                                109u);
    CHECK(dr_finish_exit(&facade->inflight, &exit_request) ==
          DR_ERR_DRAIN_REQUIRED);
    dr_snapshot(&facade->inflight, &snapshot);
    CHECK_EQ(snapshot.exited, 0u);
    CHECK_EQ(snapshot.active_handles, 2u);
    CHECK_EQ(snapshot.residual_handles, 2u);

    drain = make_dr_drain(6301u, DR_REASON_EXIT, TEST_OWNER, 4u, 1u,
                          make_dr_origin(TEST_SCRIPT_ID,
                                         TEST_SCRIPT_VERSION, 63u),
                          110u, 120u);
    CHECK(dr_begin_drain(&facade->inflight, &drain) == DR_OK);
    dr_snapshot(&facade->inflight, &snapshot);
    CHECK_EQ(snapshot.gate_open, 0u);
    CHECK_EQ(snapshot.drain_active, 1u);
    CHECK_EQ(snapshot.active_handles, 2u);
    CHECK_EQ(snapshot.residual_handles, 2u);
    CHECK_EQ(snapshot.peak_handles, 2u);
    drain_record = dr_find_drain(&facade->inflight, 6301u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL) {
        CHECK(drain_record->result == DR_DRAIN_PENDING);
        CHECK_EQ(drain_record->active_at_begin, 2u);
        CHECK_EQ(drain_record->gate_closed_first, 1u);
    }

    acquire = make_dr_acquire(5304u, 4u, 1u, 12u, TEST_OWNER,
                              DR_HANDLE_WAIT,
                              make_dr_origin(TEST_SCRIPT_ID,
                                             TEST_SCRIPT_VERSION, 64u),
                              111u);
    CHECK(dr_acquire(&facade->inflight, &acquire, NULL) ==
          DR_ERR_GATE_CLOSED);
    present = make_dr_present(7102u, 4u, 1u, TEST_OWNER, 112u, 6u,
                              make_dr_origin(TEST_SCRIPT_ID,
                                             TEST_SCRIPT_VERSION, 64u));
    memset(&present_result, 0, sizeof(present_result));
    CHECK(dr_present(&facade->inflight, &present, &present_result) == DR_OK);
    CHECK(present_result.disposition == DR_PRESENT_REJECTED_DRAINING);
    CHECK_EQ(present_result.state_writes, 0u);
    CHECK_EQ(present_result.visible_outputs_total, 1u);
    exit_request.logical_tick = 113u;
    CHECK(dr_finish_exit(&facade->inflight, &exit_request) ==
          DR_ERR_DRAIN_PENDING);
    CHECK(dr_access(&facade->inflight, handle1, 1u, TEST_OWNER, 115u) ==
          DR_OK);

    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8301u;
    completion.handle_id = handle2;
    completion.generation = 1u;
    completion.caller_thread = TEST_OWNER;
    completion.logical_tick = 116u;
    completion.result_code = DR_RESULT_OK;
    memset(&complete_result, 0, sizeof(complete_result));
    CHECK(dr_complete(&facade->inflight, &completion,
                      &complete_result) == DR_OK);
    CHECK(complete_result.disposition == DR_COMPLETE_RELEASED);
    CHECK_EQ(complete_result.released, 1u);
    CHECK_EQ(complete_result.state_writes, 1u);
    CHECK_EQ(complete_result.active_after, 1u);
    CHECK_EQ(complete_result.residual_after, 1u);
    CHECK_EQ(complete_result.drain_id, 6301u);

    CHECK(dr_tick(&facade->inflight, 119u) == DR_OK);
    dr_snapshot(&facade->inflight, &snapshot);
    CHECK_EQ(snapshot.active_handles, 1u);
    CHECK_EQ(snapshot.drain_active, 1u);
    CHECK(dr_tick(&facade->inflight, 120u) == DR_OK);
    dr_snapshot(&facade->inflight, &snapshot);
    CHECK_EQ(snapshot.active_handles, 0u);
    CHECK_EQ(snapshot.drain_active, 0u);
    CHECK_EQ(snapshot.residual_handles, 0u);
    CHECK(snapshot.last_drain_result == DR_DRAIN_TIMED_OUT);
    handle = dr_find_handle(&facade->inflight, handle1);
    CHECK(handle != NULL);
    if (handle != NULL) {
        CHECK(handle->state == DR_HANDLE_TIMED_OUT);
        CHECK(handle->result_code == DR_RESULT_TIMED_OUT);
    }
    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8302u;
    completion.handle_id = handle1;
    completion.generation = 1u;
    completion.caller_thread = TEST_OWNER;
    completion.logical_tick = 120u;
    completion.result_code = DR_RESULT_OK;
    memset(&complete_result, 0, sizeof(complete_result));
    CHECK(dr_complete(&facade->inflight, &completion,
                      &complete_result) == DR_OK);
    CHECK(complete_result.disposition == DR_COMPLETE_DISCARDED_RELEASED);
    CHECK_EQ(complete_result.state_writes, 0u);
    CHECK_EQ(complete_result.residual_after, 0u);
    drain_record = dr_find_drain(&facade->inflight, 6301u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL) {
        CHECK(drain_record->result == DR_DRAIN_TIMED_OUT);
        CHECK_EQ(drain_record->completed_count, 1u);
        CHECK_EQ(drain_record->timed_out_count, 1u);
        CHECK_EQ(drain_record->late_discarded, 1u);
        CHECK_EQ(drain_record->residual_after, 0u);
    }

    exit_request.logical_tick = 121u;
    exit_request.origin = make_dr_origin(TEST_SCRIPT_ID, TEST_SCRIPT_VERSION,
                                         64u);
    CHECK(dr_finish_exit(&facade->inflight, &exit_request) == DR_OK);
    dr_snapshot(&facade->inflight, &snapshot);
    CHECK_EQ(snapshot.exited, 1u);
    CHECK_EQ(snapshot.gate_open, 0u);
    CHECK_EQ(snapshot.active_handles, 0u);
    CHECK_EQ(snapshot.residual_handles, 0u);
    CHECK_EQ(snapshot.peak_handles, 2u);
    CHECK_EQ(snapshot.visible_outputs, 1u);
    memset(&exit_record, 0, sizeof(exit_record));
    CHECK(dr_last_exit(&facade->inflight, &exit_record) == 1);
    CHECK_EQ(exit_record.exit_id, 6401u);
    CHECK_EQ(exit_record.residual_handles, 0u);
    CHECK_EQ(exit_record.peak_handles, 2u);
    CHECK_EQ(exit_record.total_handles_acquired, 2u);
    CHECK_EQ(exit_record.completed_total, 1u);
    CHECK_EQ(exit_record.timed_out_total, 1u);
    CHECK_EQ(exit_record.late_discarded_total, 1u);
    CHECK_EQ(exit_record.visible_outputs, 1u);
    CHECK(exit_record.last_drain_result == DR_DRAIN_TIMED_OUT);

    present = make_dr_present(7103u, 4u, 1u, TEST_OWNER, 122u, 7u,
                              make_dr_origin(TEST_SCRIPT_ID,
                                             TEST_SCRIPT_VERSION, 64u));
    memset(&present_result, 0, sizeof(present_result));
    CHECK(dr_present(&facade->inflight, &present, &present_result) == DR_OK);
    CHECK(present_result.disposition == DR_PRESENT_REJECTED_EXITED);
    CHECK_EQ(present_result.state_writes, 0u);
    CHECK_EQ(present_result.visible_outputs_total, 1u);
    acquire = make_dr_acquire(5305u, 4u, 1u, 12u, TEST_OWNER,
                              DR_HANDLE_RESOURCE,
                              make_dr_origin(TEST_SCRIPT_ID,
                                             TEST_SCRIPT_VERSION, 64u),
                              123u);
    CHECK(dr_acquire(&facade->inflight, &acquire, NULL) == DR_ERR_EXITED);
    drain_stats = dr_stats(&facade->inflight);
    CHECK(drain_stats != NULL);
    if (drain_stats != NULL) {
        CHECK_EQ(drain_stats->acquired, 2u);
        CHECK_EQ(drain_stats->exits, 1u);
        CHECK_EQ(drain_stats->drains_timed_out, 1u);
        CHECK_EQ(drain_stats->timeout_handles, 1u);
        CHECK_EQ(drain_stats->late_discarded, 1u);
        CHECK_EQ(drain_stats->present_rejected_exited, 1u);
    }
}

int main(void)
{
    ExecutorFacade facade;
    ExecutorFacadeConfig config;
    VmEngine vm_engine;
    RecoveryEngine recovery_engine;
    BcrBackendOps vm_ops;
    BcrBackendOps recovery_ops;

    memset(&vm_engine, 0, sizeof(vm_engine));
    memset(&recovery_engine, 0, sizeof(recovery_engine));
    memset(&vm_ops, 0, sizeof(vm_ops));
    memset(&recovery_ops, 0, sizeof(recovery_ops));
    vm_ops.context = &vm_engine;
    vm_ops.dispatch = vm_engine_dispatch;
    recovery_ops.context = &recovery_engine;
    recovery_ops.dispatch = recovery_engine_dispatch;

    memset(&config, 0, sizeof(config));
    config.owner_thread = TEST_OWNER;
    config.instance_id = TEST_INSTANCE;
    config.generation = TEST_GENERATION;
    config.script_id = TEST_SCRIPT_ID;
    config.script_version = TEST_SCRIPT_VERSION;
    config.scene_generation = TEST_SCENE_GENERATION;
    config.input_mask = 1u;
    config.mount_budget = 4096u;
    config.allocate = test_alloc;
    config.release = test_free;
    config.vm_ops = &vm_ops;
    config.recovery_ops = &recovery_ops;

    g_stage_name = "setup";
    CHECK(executor_facade_init(&facade, &config) == 1);
    CHECK(facade.initialized == 1);
    CHECK_EQ(g_live_allocs, 0u);

    stage_shared_object_binding(&facade);
    stage_reentry_frame(&facade);
    stage_program_vm_expr_control(&facade, &vm_engine);
    stage_narrow_consumers(&facade);
    stage_waits_and_recovery(&facade, &recovery_engine);
    stage_save_interop_and_recovery(&facade);
    stage_type_change_roundtrip(&facade);
    stage_lifecycle_edge_and_drain(&facade);

    g_stage_name = "cleanup";
    executor_facade_close(&facade);
    CHECK(facade.initialized == 0);
    CHECK(facade.package == NULL);
    CHECK_EQ(g_live_allocs, 0u);

    if (g_failures == 0u) {
        printf("EXECUTOR_E2E PASS stages=%u assertions=%u failures=0\n",
               g_stages, g_assertions);
        return 0;
    }
    printf("EXECUTOR_E2E FAIL stages=%u assertions=%u failures=%u\n",
           g_stages, g_assertions, g_failures);
    return 1;
}
