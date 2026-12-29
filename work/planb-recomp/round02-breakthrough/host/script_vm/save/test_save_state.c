/*
 * test_save_state.c - offline self-test for the standalone save module.
 *
 * Covers ticket 32 (ordinary slot 1 / quick slot 9998 mutual read, restart
 * recovery of sentence/background/variables/branch/history/next sentence) and
 * ticket 33 (missing package, version mismatch, source hash mismatch, bad
 * mapping, truncation and corruption with zero pollution and fallback to the
 * original position/wait state).
 *
 * All fixtures are synthetic ASCII data held in memory.  No real save file,
 * game data, emulator, clock, random source or host pointer is used.
 */
#include "save_state.h"

#include <stdio.h>
#include <string.h>

static unsigned g_cases = 0u;
static unsigned g_assertions = 0u;
static unsigned g_failures = 0u;

static void check_impl(int ok, const char *expr, const char *file, int line)
{
    g_assertions += 1u;
    if (!ok) {
        g_failures += 1u;
        printf("FAIL %s:%d: %s\n", file, line, expr);
    }
}

#define CHECK(cond) check_impl((cond) != 0, #cond, __FILE__, __LINE__)

static void begin_case(const char *name)
{
    g_cases += 1u;
    printf("CASE %s\n", name);
}

static uint32_t test_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void test_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void set_string(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* ------------------------------------------------------------------ */
/* Synthetic script fixture: 5 mapped statements, varying conv sizes. */
/* ------------------------------------------------------------------ */

#define FIXTURE_SPAN_COUNT 5u

static uint8_t g_source[512];
static uint8_t g_converted[512];
static uint32_t g_source_size = 0u;
static uint32_t g_converted_size = 0u;
static SaveSourceSpan g_spans[FIXTURE_SPAN_COUNT];
static SavePackageInfo g_package;
static SaveSourceMap g_map;

static const char *const g_sentences[FIXTURE_SPAN_COUNT] = {
    "sentence one: rain at the gate",
    "sentence two: the lantern flickers",
    "sentence three: footsteps in the hall",
    "sentence four: quick save branch",
    "sentence five: final dawn"
};

static const char *const g_orig_lines[FIXTURE_SPAN_COUNT] = {
    "show(1,\"rain\");\n",
    "show(2,\"lantern\");\n",
    "show(3,\"hall\");\n",
    "show(4,\"branch\");\n",
    "show(5,\"dawn\");\n"
};

static const char *const g_conv_lines[FIXTURE_SPAN_COUNT] = {
    "showH(1,\"rain at gate\");\n",
    "showH(2,\"lantern flickers\");\n",
    "showH(3,\"hall footsteps\");\n",
    "showH(4,\"quick branch\");\n",
    "showH(5,\"final dawn\");\n"
};

static void fixture_init(void)
{
    uint32_t i;
    size_t orig_pos = 0u;
    size_t conv_pos = 0u;

    memset(g_source, 0, sizeof(g_source));
    memset(g_converted, 0, sizeof(g_converted));
    memset(g_spans, 0, sizeof(g_spans));

    for (i = 0u; i < FIXTURE_SPAN_COUNT; ++i) {
        size_t olen = strlen(g_orig_lines[i]);
        size_t clen = strlen(g_conv_lines[i]);
        memcpy(g_source + orig_pos, g_orig_lines[i], olen);
        memcpy(g_converted + conv_pos, g_conv_lines[i], clen);
        g_spans[i].statement_no = i + 1u;
        g_spans[i].orig_offset = (uint32_t)orig_pos;
        g_spans[i].orig_len = (uint32_t)olen;
        g_spans[i].converted_offset = (uint32_t)conv_pos;
        g_spans[i].converted_len = (uint32_t)clen;
        orig_pos += olen;
        conv_pos += clen;
    }
    g_source_size = (uint32_t)orig_pos;
    g_converted_size = (uint32_t)conv_pos;

    memset(&g_package, 0, sizeof(g_package));
    g_package.package_id = 0x164u;
    g_package.package_version = 3u;
    g_package.script_id = 7u;
    g_package.script_version = 5u;
    g_package.rewrite_rule_version = 1u;
    g_package.source_size = g_source_size;
    g_package.converted_size = g_converted_size;
    save_state_sha256(g_source, orig_pos, g_package.source_sha256);

    memset(&g_map, 0, sizeof(g_map));
    g_map.spans = g_spans;
    g_map.span_count = FIXTURE_SPAN_COUNT;
    g_map.source_size = g_source_size;
    g_map.converted_size = g_converted_size;
}

static void make_long_name(char *dst, size_t cap, const char *prefix,
                           uint32_t idx)
{
    size_t plen = strlen(prefix);
    if (plen > cap - 4u) plen = cap - 4u;
    memset(dst, 'x', cap - 1u);
    dst[cap - 1u] = '\0';
    memcpy(dst, prefix, plen);
    dst[cap - 4u] = (char)('0' + (char)((idx / 10u) % 10u));
    dst[cap - 3u] = (char)('0' + (char)(idx % 10u));
    dst[cap - 2u] = 'z';
}

static void fixture_make_state(SaveState *s, uint32_t stmt_no, uint32_t variant)
{
    uint32_t idx;
    uint32_t i;
    static const char *const layer_names[3] = {
        "layer_sky", "layer_mid", "layer_fg"
    };
    static const char *const var_names[4] = {
        "flag_route", "affection", "chapter", "quick_slot"
    };

    save_state_init(s);
    s->identity = g_package;

    idx = stmt_no - 1u;
    s->origin.statement_no = g_spans[idx].statement_no;
    s->origin.orig_offset = g_spans[idx].orig_offset;
    s->origin.converted_offset = g_spans[idx].converted_offset;
    if (idx + 1u < FIXTURE_SPAN_COUNT) {
        s->origin.next_statement_no = g_spans[idx + 1u].statement_no;
        s->origin.next_orig_offset = g_spans[idx + 1u].orig_offset;
        s->origin.next_converted_offset = g_spans[idx + 1u].converted_offset;
    } else {
        s->origin.next_statement_no = 0u;
        s->origin.next_orig_offset = 0u;
        s->origin.next_converted_offset = 0u;
    }

    s->text_id = 100u + stmt_no;
    set_string(s->sentence, SAVE_TEXT_CAP, g_sentences[idx]);

    s->background.background_id = 0x2001u + variant;
    s->background.effect_id = 0x30u + variant;
    s->background.canvas_width = variant == 1u ? 1920u : 1280u;
    s->background.canvas_height = variant == 1u ? 1080u : 720u;
    s->background.gate_mask = variant == 1u ? 0x30u : 0x0Fu;
    set_string(s->background.name, SAVE_NAME_CAP,
               variant == 1u ? "bg_quick_dojo" : "bg_ordinary_gate");
    s->background.layer_count = variant == 1u ? 3u : 2u;
    for (i = 0u; i < s->background.layer_count; ++i) {
        SaveLayer *layer = &s->background.layers[i];
        layer->layer_id = 0x4000u + i;
        layer->resource_id = 0x5000u + variant * 0x100u + i;
        layer->z_order = i + 1u;
        layer->visible = (i % 2u) == 0u ? 1u : 0u;
        layer->opacity = 800u + i * 50u;
        layer->effect_id = 0x60u + i;
        set_string(layer->name, SAVE_NAME_CAP, layer_names[i]);
    }

    s->variable_count = variant == 1u ? 4u : 3u;
    for (i = 0u; i < s->variable_count; ++i) {
        SaveVariable *var = &s->variables[i];
        var->id = i + 1u;
        var->type = i % 2u;
        var->value = (variant == 1u ? -1000 : 1000) +
                     (int64_t)i * 7 + (int64_t)stmt_no;
        set_string(var->name, SAVE_NAME_CAP, var_names[i]);
    }

    s->stack_depth = variant == 0u ? 2u : 1u;
    for (i = 0u; i < s->stack_depth; ++i) {
        SaveCallFrame *f = &s->stack[i];
        uint32_t frame_stmt = (i == 0u && s->stack_depth > 1u) ? 1u : stmt_no;
        const SaveSourceSpan *sp = &g_spans[frame_stmt - 1u];
        f->script_id = g_package.script_id;
        f->script_version = g_package.script_version;
        f->function_id = 0x10u + i;
        f->statement_no = sp->statement_no;
        f->orig_offset = sp->orig_offset;
        f->converted_offset = sp->converted_offset;
        if (i == 0u && s->stack_depth > 1u) {
            const SaveSourceSpan *ret = &g_spans[stmt_no - 1u];
            f->return_statement_no = ret->statement_no;
            f->return_orig_offset = ret->orig_offset;
            f->return_converted_offset = ret->converted_offset;
        } else {
            f->return_statement_no = 0u;
            f->return_orig_offset = 0u;
            f->return_converted_offset = 0u;
        }
    }

    if (variant == 1u) {
        s->history_count = 3u;
    } else if (variant == 2u) {
        s->history_count = 0u;
    } else {
        s->history_count = 1u;
    }
    for (i = 0u; i < s->history_count; ++i) {
        uint32_t hstmt = i + 1u;
        SaveHistoryEntry *h = &s->history[i];
        h->statement_no = g_spans[hstmt - 1u].statement_no;
        h->orig_offset = g_spans[hstmt - 1u].orig_offset;
        h->converted_offset = g_spans[hstmt - 1u].converted_offset;
        h->branch_taken = (i % 2u) == 0u ? 1u : 0u;
    }

    if (variant == 1u) {
        s->branch.boolean_reg = 0u;
        s->branch.last_branch_statement = stmt_no;
        s->branch.branch_taken = 0u;
        s->branch.target_statement = 5u;
        s->branch.target_orig_offset = g_spans[4].orig_offset;
    } else if (variant == 0u) {
        s->branch.boolean_reg = 1u;
        s->branch.last_branch_statement = stmt_no;
        s->branch.branch_taken = 1u;
        s->branch.target_statement = 4u;
        s->branch.target_orig_offset = g_spans[3].orig_offset;
    } else {
        s->branch.boolean_reg = 0u;
        s->branch.last_branch_statement = 0u;
        s->branch.branch_taken = 0u;
        s->branch.target_statement = 0u;
        s->branch.target_orig_offset = 0u;
    }

    s->logic_time = 1000u + (uint64_t)variant * 100u + (uint64_t)stmt_no;
    s->native_steps = 500u + (uint64_t)variant * 10u + (uint64_t)stmt_no;
    s->pending_cmd_seq = variant == 1u ? 0x1234u : 0u;
    s->next_sequence = 0x2000u + variant;
    s->commit_order = 0x3000u + (uint64_t)variant * 10u + (uint64_t)stmt_no;
    s->instance_id = 0x1000u + variant;
    s->generation = 3u + variant;

    memset(&s->wait, 0, sizeof(s->wait));
    if (variant == 1u) {
        s->wait.kind = (uint32_t)SAVE_WAIT_ACK;
        s->wait.ack_pending = 1u;
        s->wait.pending_seq = 0x1234u;
        s->wait.instance_id = s->instance_id;
        s->wait.generation = s->generation;
    } else {
        s->wait.kind = (uint32_t)SAVE_WAIT_INPUT;
        s->wait.input_mask = variant == 2u ? 0x5u : 0x3u;
        s->wait.instance_id = s->instance_id;
        s->wait.generation = s->generation;
    }
}

static int states_equal(const SaveState *a, const SaveState *b)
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

static void fix_checksums(uint8_t *buf)
{
    uint32_t payload_size = test_get_u32(buf + SAVE_HDR_OFF_PAYLOAD_SIZE);
    test_put_u32(buf + SAVE_HDR_OFF_PAYLOAD_CRC,
                 save_state_crc32(buf + SAVE_HEADER_SIZE,
                                  (size_t)payload_size));
    test_put_u32(buf + SAVE_HDR_OFF_HEADER_CRC,
                 save_state_crc32(buf, SAVE_HDR_OFF_HEADER_CRC));
}

static void check_slot_unchanged(const SaveSlotStore *store, uint32_t slot,
                                 const uint8_t *snap, uint32_t size,
                                 const uint8_t fp[SAVE_SHA256_SIZE])
{
    const uint8_t *p = save_state_slot_bytes(store, slot);
    uint8_t now[SAVE_SHA256_SIZE];
    CHECK(save_state_slot_size(store, slot) == size);
    CHECK(p != NULL);
    if (p != NULL && size <= SAVE_MAX_ENCODED_SIZE) {
        CHECK(memcmp(p, snap, size) == 0);
        save_state_sha256(p, size, now);
        CHECK(memcmp(now, fp, SAVE_SHA256_SIZE) == 0);
    }
}

static void verify_original_path(SaveState *live, uint32_t expected_next)
{
    SaveState before = *live;
    CHECK(live->wait.kind == (uint32_t)SAVE_WAIT_INPUT);
    CHECK(live->wait.input_mask == 0x5u);
    CHECK(save_state_resume(live, 0x3u, 0u) == SAVE_ERR_WAIT_MISMATCH);
    CHECK(states_equal(live, &before));
    CHECK(live->wait.kind == (uint32_t)SAVE_WAIT_INPUT);
    CHECK(save_state_resume(live, 0x5u, 0u) == SAVE_OK);
    CHECK(live->wait.kind == (uint32_t)SAVE_WAIT_NONE);
    CHECK(live->logic_time == before.logic_time);
    CHECK(save_state_advance(live, &g_map) == SAVE_OK);
    CHECK(live->origin.statement_no == expected_next);
    CHECK(live->origin.orig_offset ==
          g_spans[expected_next - 1u].orig_offset);
    CHECK(live->origin.converted_offset ==
          g_spans[expected_next - 1u].converted_offset);
    CHECK(live->history_count == before.history_count + 1u);
    CHECK(live->history[live->history_count - 1u].statement_no ==
          before.origin.statement_no);
    set_string(live->sentence, SAVE_TEXT_CAP,
               g_sentences[expected_next - 1u]);
    CHECK(strcmp(live->sentence, g_sentences[expected_next - 1u]) == 0);
}

static void check_failure_report(const SaveRestoreReport *rep,
                                 SaveStatus expected, const SaveState *live,
                                 uint32_t expected_slot)
{
    CHECK(rep->status == expected);
    CHECK(rep->kept_original == 1u);
    CHECK(rep->slot_id == expected_slot);
    CHECK(rep->statement_no == live->origin.statement_no);
    CHECK(rep->orig_offset == live->origin.orig_offset);
    CHECK(rep->converted_offset == live->origin.converted_offset);
    CHECK(rep->wait_kind == live->wait.kind);
    CHECK(rep->wait_input_mask == live->wait.input_mask);
    CHECK(rep->pending_cmd_seq == live->pending_cmd_seq);
    CHECK(rep->logic_time == live->logic_time);
}

static void expect_slot_failure(const SaveSlotStore *store, uint32_t slot,
                                const SaveRestoreContext *ctx,
                                SaveStatus expected,
                                const SaveState *original_live,
                                uint32_t expected_report_slot)
{
    SaveState live = *original_live;
    SaveState baseline = live;
    SaveRestoreReport rep;
    memset(&rep, 0, sizeof(rep));
    CHECK(save_state_slot_read(store, slot, ctx, &live, &rep) == expected);
    CHECK(states_equal(&live, &baseline));
    check_failure_report(&rep, expected, &baseline, expected_report_slot);
    verify_original_path(&live, 2u);
}

static void expect_restore_failure(const uint8_t *bytes, size_t len,
                                   const SaveRestoreContext *ctx,
                                   SaveStatus expected,
                                   const SaveState *original_live,
                                   uint32_t expected_report_slot)
{
    SaveState live = *original_live;
    SaveState baseline = live;
    SaveRestoreReport rep;
    uint8_t snapshot[SAVE_MAX_ENCODED_SIZE + 16u];
    size_t snap_len = len;
    if (snap_len > sizeof(snapshot)) snap_len = sizeof(snapshot);
    if (bytes != NULL && snap_len != 0u) memcpy(snapshot, bytes, snap_len);
    memset(&rep, 0, sizeof(rep));
    CHECK(save_state_restore(bytes, len, ctx, &live, &rep) == expected);
    if (bytes != NULL && snap_len != 0u) {
        CHECK(memcmp(snapshot, bytes, snap_len) == 0);
    }
    CHECK(states_equal(&live, &baseline));
    check_failure_report(&rep, expected, &baseline, expected_report_slot);
    verify_original_path(&live, 2u);
}

/* ------------------------------------------------------------------ */
/* Cases.                                                             */
/* ------------------------------------------------------------------ */

static void test_primitives(void)
{
    static const uint8_t abc[3] = { 'a', 'b', 'c' };
    static const uint8_t expected_sha[SAVE_SHA256_SIZE] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad
    };
    uint8_t digest[SAVE_SHA256_SIZE];

    begin_case("primitives_sha256_crc32_names");
    save_state_sha256(abc, sizeof(abc), digest);
    CHECK(memcmp(digest, expected_sha, SAVE_SHA256_SIZE) == 0);
    CHECK(save_state_crc32((const uint8_t *)"123456789", 9u) == 0xCBF43926u);
    CHECK(save_state_crc32((const uint8_t *)"", 0u) == 0u);
    CHECK(strcmp(save_state_status_name(SAVE_OK), "OK") == 0);
    CHECK(strcmp(save_state_status_name(SAVE_ERR_MISSING_PACKAGE),
                 "MISSING_PACKAGE") == 0);
    CHECK(strcmp(save_state_status_name(SAVE_ERR_MAPPING_INVALID),
                 "MAPPING_INVALID") == 0);
    CHECK(strcmp(save_state_status_name(SAVE_ERR_CRC_MISMATCH),
                 "CRC_MISMATCH") == 0);
    CHECK(strcmp(save_state_status_name((SaveStatus)999), "UNKNOWN") == 0);
}

static void test_ordinary_slot_roundtrip_restart(void)
{
    SaveState a;
    SaveState live;
    SaveState restart;
    SaveState before_resume;
    SaveSlotStore store;
    SaveRestoreContext ctx;
    SaveRestoreReport rep;
    uint8_t e1[SAVE_MAX_ENCODED_SIZE];
    uint8_t e2[SAVE_MAX_ENCODED_SIZE];
    uint8_t e3[SAVE_MAX_ENCODED_SIZE];
    size_t l1 = 0u;
    size_t l2 = 0u;
    size_t l3 = 0u;
    uint32_t payload_size;
    const uint8_t *slot_bytes;

    begin_case("ordinary_slot1_roundtrip_restart");
    fixture_make_state(&a, 2u, 0u);
    save_state_slot_store_init(&store);
    CHECK(save_state_slot_write(&store, SAVE_SLOT_ORDINARY, &a) == SAVE_OK);
    CHECK(store.ordinary_size >= SAVE_HEADER_SIZE);
    CHECK(save_state_slot_size(&store, SAVE_SLOT_ORDINARY) ==
          store.ordinary_size);

    slot_bytes = save_state_slot_bytes(&store, SAVE_SLOT_ORDINARY);
    CHECK(slot_bytes != NULL);
    if (slot_bytes != NULL) {
        CHECK(memcmp(slot_bytes + SAVE_HDR_OFF_MAGIC, "MVSVSAVE", 8u) == 0);
        CHECK(slot_bytes[SAVE_HDR_OFF_FORMAT_VERSION] == 1u);
        CHECK(slot_bytes[SAVE_HDR_OFF_FORMAT_VERSION + 1u] == 0u);
        CHECK(slot_bytes[SAVE_HDR_OFF_FORMAT_VERSION + 2u] == 0u);
        CHECK(slot_bytes[SAVE_HDR_OFF_FORMAT_VERSION + 3u] == 0u);
        CHECK(test_get_u32(slot_bytes + SAVE_HDR_OFF_HEADER_SIZE) ==
              SAVE_HEADER_SIZE);
        CHECK(test_get_u32(slot_bytes + SAVE_HDR_OFF_SLOT_ID) ==
              SAVE_SLOT_ORDINARY);
        CHECK(test_get_u32(slot_bytes + SAVE_HDR_OFF_TOTAL_SIZE) ==
              store.ordinary_size);
        payload_size = test_get_u32(slot_bytes + SAVE_HDR_OFF_PAYLOAD_SIZE);
        CHECK(payload_size + SAVE_HEADER_SIZE == store.ordinary_size);
        CHECK(test_get_u32(slot_bytes + SAVE_HDR_OFF_PAYLOAD_CRC) ==
              save_state_crc32(slot_bytes + SAVE_HEADER_SIZE,
                               (size_t)payload_size));
        CHECK(test_get_u32(slot_bytes + SAVE_HDR_OFF_HEADER_CRC) ==
              save_state_crc32(slot_bytes, SAVE_HDR_OFF_HEADER_CRC));
    }

    memset(e1, 0xAA, sizeof(e1));
    memset(e2, 0x55, sizeof(e2));
    CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &a, e1, sizeof(e1), &l1) ==
          SAVE_OK);
    CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &a, e2, sizeof(e2), &l2) ==
          SAVE_OK);
    CHECK(l1 == l2);
    CHECK(memcmp(e1, e2, l1) == 0);
    CHECK(slot_bytes != NULL && l1 == (size_t)store.ordinary_size &&
          memcmp(e1, slot_bytes, l1) == 0);

    CHECK(save_state_encode(SAVE_SLOT_QUICK, &a, e3, sizeof(e3), &l3) ==
          SAVE_OK);
    CHECK(l3 == l1);
    CHECK(e3[SAVE_HDR_OFF_SLOT_ID] == 0x0Eu);
    CHECK(e3[SAVE_HDR_OFF_SLOT_ID + 1u] == 0x27u);
    CHECK(e3[SAVE_HDR_OFF_SLOT_ID + 2u] == 0u);
    CHECK(e3[SAVE_HDR_OFF_SLOT_ID + 3u] == 0u);
    CHECK(memcmp(e1 + SAVE_HEADER_SIZE, e3 + SAVE_HEADER_SIZE,
                 l1 - SAVE_HEADER_SIZE) == 0);

    /* Save, advance the live state, then read the old save back. */
    live = a;
    CHECK(save_state_resume(&live, 0x3u, 0u) == SAVE_OK);
    CHECK(save_state_advance(&live, &g_map) == SAVE_OK);
    CHECK(live.origin.statement_no == 3u);
    set_string(live.sentence, SAVE_TEXT_CAP, g_sentences[2]);
    live.background.background_id = 0x9999u;
    live.variables[0].value = 424242;
    CHECK(!states_equal(&live, &a));

    ctx.package = &g_package;
    ctx.map = &g_map;
    memset(&rep, 0, sizeof(rep));
    CHECK(save_state_slot_read(&store, SAVE_SLOT_ORDINARY, &ctx,
                               &live, &rep) == SAVE_OK);
    CHECK(rep.status == SAVE_OK);
    CHECK(rep.kept_original == 0u);
    CHECK(rep.slot_id == SAVE_SLOT_ORDINARY);
    CHECK(states_equal(&live, &a));
    CHECK(strcmp(live.sentence, g_sentences[1]) == 0);
    CHECK(live.background.background_id == a.background.background_id);
    CHECK(live.background.layer_count == 2u);
    CHECK(strcmp(live.background.layers[1].name, "layer_mid") == 0);
    CHECK(live.variable_count == 3u);
    CHECK(live.variables[1].value == a.variables[1].value);
    CHECK(live.branch.branch_taken == 1u);
    CHECK(live.branch.target_statement == 4u);
    CHECK(live.history_count == 1u);
    CHECK(live.history[0].statement_no == 1u);
    CHECK(live.stack_depth == 2u);
    CHECK(live.stack[0].return_statement_no == 2u);
    CHECK(live.wait.kind == (uint32_t)SAVE_WAIT_INPUT);
    CHECK(live.wait.input_mask == 0x3u);
    CHECK(live.origin.statement_no == 2u);
    CHECK(live.origin.next_statement_no == 3u);
    CHECK(strcmp(g_sentences[live.origin.next_statement_no - 1u],
                 g_sentences[2]) == 0);

    /* Restart with a zeroed runtime and read the slot again. */
    save_state_init(&restart);
    memset(&rep, 0, sizeof(rep));
    CHECK(save_state_slot_read(&store, SAVE_SLOT_ORDINARY, &ctx,
                               &restart, &rep) == SAVE_OK);
    CHECK(states_equal(&restart, &a));
    CHECK(strcmp(restart.sentence, g_sentences[1]) == 0);
    CHECK(restart.background.background_id == a.background.background_id);
    CHECK(restart.variable_count == 3u);
    CHECK(restart.variables[2].value == a.variables[2].value);
    CHECK(restart.branch.branch_taken == 1u);
    CHECK(restart.history_count == 1u);
    CHECK(restart.origin.next_statement_no == 3u);
    CHECK(strcmp(g_sentences[restart.origin.next_statement_no - 1u],
                 g_sentences[2]) == 0);

    before_resume = restart;
    CHECK(save_state_resume(&restart, 0x7u, 0u) ==
          SAVE_ERR_WAIT_MISMATCH);
    CHECK(states_equal(&restart, &before_resume));
    CHECK(restart.wait.kind == (uint32_t)SAVE_WAIT_INPUT);
    CHECK(save_state_resume(&restart, 0x3u, 0u) == SAVE_OK);
    CHECK(restart.wait.kind == (uint32_t)SAVE_WAIT_NONE);
    CHECK(save_state_advance(&restart, &g_map) == SAVE_OK);
    CHECK(restart.origin.statement_no == 3u);
    set_string(restart.sentence, SAVE_TEXT_CAP, g_sentences[2]);
    CHECK(strcmp(restart.sentence, g_sentences[2]) == 0);
    CHECK(restart.origin.next_statement_no == 4u);
    CHECK(restart.history_count == 2u);
    CHECK(restart.history[1].statement_no == 2u);
}

static void test_quick_slot_roundtrip_restart(void)
{
    SaveState b;
    SaveState live;
    SaveState restart;
    SaveSlotStore store;
    SaveRestoreContext ctx;
    SaveRestoreReport rep;

    begin_case("quick_slot9998_roundtrip_restart");
    fixture_make_state(&b, 4u, 1u);
    save_state_slot_store_init(&store);
    CHECK(save_state_slot_write(&store, SAVE_SLOT_QUICK, &b) == SAVE_OK);
    CHECK(store.quick_size >= SAVE_HEADER_SIZE);
    CHECK(test_get_u32(store.quick + SAVE_HDR_OFF_SLOT_ID) ==
          SAVE_SLOT_QUICK);

    live = b;
    CHECK(save_state_resume(&live, 0u, 0x9999u) ==
          SAVE_ERR_WAIT_MISMATCH);
    CHECK(states_equal(&live, &b));
    CHECK(save_state_resume(&live, 0u, 0x1234u) == SAVE_OK);
    CHECK(save_state_advance(&live, &g_map) == SAVE_OK);
    CHECK(live.origin.statement_no == 5u);
    set_string(live.sentence, SAVE_TEXT_CAP, g_sentences[4]);
    live.background.background_id = 0x7777u;
    live.variables[0].value = -999999;
    live.sentence[0] = 'X';
    CHECK(!states_equal(&live, &b));

    ctx.package = &g_package;
    ctx.map = &g_map;
    memset(&rep, 0, sizeof(rep));
    CHECK(save_state_slot_read(&store, SAVE_SLOT_QUICK, &ctx,
                               &live, &rep) == SAVE_OK);
    CHECK(rep.status == SAVE_OK);
    CHECK(rep.kept_original == 0u);
    CHECK(rep.slot_id == SAVE_SLOT_QUICK);
    CHECK(states_equal(&live, &b));
    CHECK(strcmp(live.sentence, g_sentences[3]) == 0);
    CHECK(live.background.background_id == b.background.background_id);
    CHECK(live.background.layer_count == 3u);
    CHECK(strcmp(live.background.layers[2].name, "layer_fg") == 0);
    CHECK(live.variable_count == 4u);
    CHECK(live.variables[0].value == b.variables[0].value);
    CHECK(live.branch.branch_taken == 0u);
    CHECK(live.branch.target_statement == 5u);
    CHECK(live.history_count == 3u);
    CHECK(live.history[2].statement_no == 3u);
    CHECK(live.wait.kind == (uint32_t)SAVE_WAIT_ACK);
    CHECK(live.wait.pending_seq == 0x1234u);
    CHECK(live.origin.statement_no == 4u);
    CHECK(live.origin.next_statement_no == 5u);
    CHECK(strcmp(g_sentences[live.origin.next_statement_no - 1u],
                 g_sentences[4]) == 0);

    save_state_init(&restart);
    memset(&rep, 0, sizeof(rep));
    CHECK(save_state_slot_read(&store, SAVE_SLOT_QUICK, &ctx,
                               &restart, &rep) == SAVE_OK);
    CHECK(states_equal(&restart, &b));
    CHECK(strcmp(restart.sentence, g_sentences[3]) == 0);
    CHECK(restart.background.background_id == b.background.background_id);
    CHECK(restart.variables[3].value == b.variables[3].value);
    CHECK(restart.wait.kind == (uint32_t)SAVE_WAIT_ACK);
    CHECK(save_state_resume(&restart, 0u, 0x1234u) == SAVE_OK);
    CHECK(save_state_advance(&restart, &g_map) == SAVE_OK);
    CHECK(restart.origin.statement_no == 5u);
    set_string(restart.sentence, SAVE_TEXT_CAP, g_sentences[4]);
    CHECK(strcmp(restart.sentence, g_sentences[4]) == 0);
    CHECK(restart.origin.next_statement_no == 0u);
    CHECK(restart.history_count == 4u);
    CHECK(restart.history[3].statement_no == 4u);
    CHECK(save_state_advance(&restart, &g_map) == SAVE_ERR_END_OF_SCRIPT);
}

static void test_cross_slot_interop(void)
{
    SaveState a;
    SaveState b;
    SaveState out;
    SaveSlotStore store;
    SaveRestoreContext ctx;
    SaveRestoreReport rep;
    uint8_t img1[SAVE_MAX_ENCODED_SIZE];
    uint8_t img9998[SAVE_MAX_ENCODED_SIZE];
    size_t l1 = 0u;
    size_t l9998 = 0u;
    const uint8_t *p1;
    const uint8_t *p9998;

    begin_case("slot1_slot9998_bidirectional_interop");
    fixture_make_state(&a, 2u, 0u);
    fixture_make_state(&b, 4u, 1u);
    ctx.package = &g_package;
    ctx.map = &g_map;
    save_state_slot_store_init(&store);
    CHECK(save_state_slot_write(&store, SAVE_SLOT_ORDINARY, &a) == SAVE_OK);
    CHECK(save_state_slot_write(&store, SAVE_SLOT_QUICK, &b) == SAVE_OK);

    /* Ordinary save copied to quick slot is accepted by the quick loader. */
    CHECK(save_state_slot_copy(&store, SAVE_SLOT_ORDINARY,
                               SAVE_SLOT_QUICK) == SAVE_OK);
    CHECK(save_state_slot_size(&store, SAVE_SLOT_QUICK) ==
          save_state_slot_size(&store, SAVE_SLOT_ORDINARY));
    p1 = save_state_slot_bytes(&store, SAVE_SLOT_ORDINARY);
    p9998 = save_state_slot_bytes(&store, SAVE_SLOT_QUICK);
    CHECK(p1 != NULL && p9998 != NULL);
    if (p1 != NULL && p9998 != NULL) {
        CHECK(memcmp(p1, p9998,
                     (size_t)save_state_slot_size(&store,
                                                  SAVE_SLOT_ORDINARY)) == 0);
        CHECK(test_get_u32(p9998 + SAVE_HDR_OFF_SLOT_ID) ==
              SAVE_SLOT_ORDINARY);
    }
    save_state_init(&out);
    memset(&rep, 0, sizeof(rep));
    CHECK(save_state_slot_read(&store, SAVE_SLOT_QUICK, &ctx,
                               &out, &rep) == SAVE_OK);
    CHECK(states_equal(&out, &a));
    CHECK(strcmp(out.sentence, g_sentences[1]) == 0);

    /* Quick save copied to ordinary slot is accepted by the ordinary loader. */
    CHECK(save_state_slot_write(&store, SAVE_SLOT_QUICK, &b) == SAVE_OK);
    CHECK(save_state_slot_copy(&store, SAVE_SLOT_QUICK,
                               SAVE_SLOT_ORDINARY) == SAVE_OK);
    p1 = save_state_slot_bytes(&store, SAVE_SLOT_ORDINARY);
    p9998 = save_state_slot_bytes(&store, SAVE_SLOT_QUICK);
    CHECK(p1 != NULL && p9998 != NULL);
    if (p1 != NULL && p9998 != NULL) {
        CHECK(memcmp(p1, p9998,
                     (size_t)save_state_slot_size(&store,
                                                  SAVE_SLOT_ORDINARY)) == 0);
        CHECK(test_get_u32(p1 + SAVE_HDR_OFF_SLOT_ID) == SAVE_SLOT_QUICK);
    }
    save_state_init(&out);
    memset(&rep, 0, sizeof(rep));
    CHECK(save_state_slot_read(&store, SAVE_SLOT_ORDINARY, &ctx,
                               &out, &rep) == SAVE_OK);
    CHECK(states_equal(&out, &b));
    CHECK(strcmp(out.sentence, g_sentences[3]) == 0);

    /* Raw images for both slots carry the same payload, only slot id differs. */
    CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &a, img1, sizeof(img1),
                            &l1) == SAVE_OK);
    CHECK(save_state_encode(SAVE_SLOT_QUICK, &a, img9998, sizeof(img9998),
                            &l9998) == SAVE_OK);
    CHECK(l1 == l9998);
    CHECK(l1 > SAVE_HEADER_SIZE);
    CHECK(memcmp(img1 + SAVE_HEADER_SIZE, img9998 + SAVE_HEADER_SIZE,
                 l1 - SAVE_HEADER_SIZE) == 0);
    save_state_init(&out);
    CHECK(save_state_restore(img1, l1, &ctx, &out, &rep) == SAVE_OK);
    CHECK(states_equal(&out, &a));
    save_state_init(&out);
    CHECK(save_state_restore(img9998, l9998, &ctx, &out, &rep) == SAVE_OK);
    CHECK(states_equal(&out, &a));
}

static void test_wait_states(void)
{
    SaveState base;
    SaveState state;
    SaveState out;
    SaveRestoreContext ctx;
    SaveRestoreReport rep;
    uint8_t buf[SAVE_MAX_ENCODED_SIZE];
    size_t len = 0u;

    begin_case("wait_states_and_exact_resume");
    fixture_make_state(&base, 2u, 0u);
    ctx.package = &g_package;
    ctx.map = &g_map;

    state = base;
    memset(&state.wait, 0, sizeof(state.wait));
    state.pending_cmd_seq = 0u;
    CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &state, buf, sizeof(buf),
                            &len) == SAVE_OK);
    save_state_init(&out);
    CHECK(save_state_restore(buf, len, &ctx, &out, &rep) == SAVE_OK);
    CHECK(states_equal(&out, &state));
    CHECK(save_state_resume(&state, 0u, 0u) == SAVE_OK);
    CHECK(states_equal(&state, &out));

    state = base;
    memset(&state.wait, 0, sizeof(state.wait));
    state.wait.kind = (uint32_t)SAVE_WAIT_TIMER;
    state.wait.timer_ticks = 7u;
    state.logic_time = 12345u;
    len = 0u;
    CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &state, buf, sizeof(buf),
                            &len) == SAVE_OK);
    save_state_init(&out);
    CHECK(save_state_restore(buf, len, &ctx, &out, &rep) == SAVE_OK);
    CHECK(states_equal(&out, &state));
    CHECK(out.wait.timer_ticks == 7u);
    CHECK(out.logic_time == 12345u);
    CHECK(save_state_resume(&state, 0x3u, 0u) ==
          SAVE_ERR_WAIT_MISMATCH);
    CHECK(states_equal(&state, &out));

    state = base;
    memset(&state.wait, 0, sizeof(state.wait));
    state.wait.kind = (uint32_t)SAVE_WAIT_RESOURCE;
    state.wait.resource_id = 0x88u;
    len = 0u;
    CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &state, buf, sizeof(buf),
                            &len) == SAVE_OK);
    save_state_init(&out);
    CHECK(save_state_restore(buf, len, &ctx, &out, &rep) == SAVE_OK);
    CHECK(states_equal(&out, &state));
    CHECK(out.wait.resource_id == 0x88u);
    CHECK(save_state_resume(&state, 0x3u, 0x1234u) ==
          SAVE_ERR_WAIT_MISMATCH);
    CHECK(states_equal(&state, &out));

    fixture_make_state(&state, 4u, 1u);
    len = 0u;
    CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &state, buf, sizeof(buf),
                            &len) == SAVE_OK);
    save_state_init(&out);
    CHECK(save_state_restore(buf, len, &ctx, &out, &rep) == SAVE_OK);
    CHECK(save_state_resume(&out, 0u, 0x9999u) ==
          SAVE_ERR_WAIT_MISMATCH);
    CHECK(out.wait.kind == (uint32_t)SAVE_WAIT_ACK);
    CHECK(save_state_resume(&out, 0u, 0x1234u) == SAVE_OK);
    CHECK(out.wait.kind == (uint32_t)SAVE_WAIT_NONE);

    fixture_make_state(&state, 2u, 0u);
    len = 0u;
    CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &state, buf, sizeof(buf),
                            &len) == SAVE_OK);
    save_state_init(&out);
    CHECK(save_state_restore(buf, len, &ctx, &out, &rep) == SAVE_OK);
    CHECK(save_state_resume(&out, 0x7u, 0u) ==
          SAVE_ERR_WAIT_MISMATCH);
    CHECK(out.wait.kind == (uint32_t)SAVE_WAIT_INPUT);
    CHECK(out.wait.input_mask == 0x3u);
    CHECK(save_state_resume(&out, 0x3u, 0u) == SAVE_OK);
    CHECK(out.wait.kind == (uint32_t)SAVE_WAIT_NONE);
}

static void test_fault_injection(void)
{
    SaveState saved;
    SaveState original;
    SaveSlotStore store;
    SaveRestoreContext ctx;
    SaveRestoreContext bad_ctx;
    SavePackageInfo pkg;
    SaveSourceSpan bad_spans[FIXTURE_SPAN_COUNT];
    SaveSourceMap bad_map;
    uint8_t work[SAVE_MAX_ENCODED_SIZE + 16u];
    uint8_t slot_snapshot[SAVE_MAX_ENCODED_SIZE];
    uint8_t slot_fp[SAVE_SHA256_SIZE];
    uint8_t small[SAVE_MAX_ENCODED_SIZE];
    uint8_t sentinel[16];
    uint32_t saved_size;
    size_t out_len;

    begin_case("fault_injection_zero_pollution");
    fixture_make_state(&saved, 2u, 0u);
    fixture_make_state(&original, 1u, 2u);
    save_state_slot_store_init(&store);
    CHECK(save_state_slot_write(&store, SAVE_SLOT_ORDINARY, &saved) ==
          SAVE_OK);
    saved_size = save_state_slot_size(&store, SAVE_SLOT_ORDINARY);
    CHECK(saved_size > SAVE_HEADER_SIZE &&
          saved_size <= SAVE_MAX_ENCODED_SIZE);
    memcpy(slot_snapshot,
           save_state_slot_bytes(&store, SAVE_SLOT_ORDINARY),
           (size_t)saved_size);
    save_state_sha256(slot_snapshot, (size_t)saved_size, slot_fp);
    ctx.package = &g_package;
    ctx.map = &g_map;

    /* 1. Missing package. */
    bad_ctx = ctx;
    bad_ctx.package = NULL;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_MISSING_PACKAGE, &original,
                        SAVE_SLOT_ORDINARY);
    check_slot_unchanged(&store, SAVE_SLOT_ORDINARY, slot_snapshot,
                         saved_size, slot_fp);

    /* 2. Package/script/rule version conflicts. */
    pkg = g_package;
    pkg.package_version += 1u;
    bad_ctx.package = &pkg;
    bad_ctx.map = &g_map;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_VERSION_MISMATCH, &original,
                        SAVE_SLOT_ORDINARY);
    pkg = g_package;
    pkg.script_version += 1u;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_VERSION_MISMATCH, &original,
                        SAVE_SLOT_ORDINARY);
    pkg = g_package;
    pkg.package_id += 1u;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_VERSION_MISMATCH, &original,
                        SAVE_SLOT_ORDINARY);
    pkg = g_package;
    pkg.rewrite_rule_version = 2u;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_VERSION_MISMATCH, &original,
                        SAVE_SLOT_ORDINARY);
    check_slot_unchanged(&store, SAVE_SLOT_ORDINARY, slot_snapshot,
                         saved_size, slot_fp);

    /* 3. Source SHA-256 / size mismatch. */
    pkg = g_package;
    pkg.source_sha256[0] ^= 0x80u;
    bad_ctx.package = &pkg;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_SOURCE_MISMATCH, &original,
                        SAVE_SLOT_ORDINARY);
    pkg = g_package;
    pkg.source_size += 1u;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_SOURCE_MISMATCH, &original,
                        SAVE_SLOT_ORDINARY);
    pkg = g_package;
    pkg.converted_size += 1u;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_SOURCE_MISMATCH, &original,
                        SAVE_SLOT_ORDINARY);
    check_slot_unchanged(&store, SAVE_SLOT_ORDINARY, slot_snapshot,
                         saved_size, slot_fp);

    /* 4. Invalid mapping: missing current row, wrong offset, missing next. */
    memcpy(bad_spans, g_spans, sizeof(bad_spans));
    bad_spans[1] = bad_spans[2];
    bad_spans[2] = bad_spans[3];
    bad_spans[3] = bad_spans[4];
    bad_map = g_map;
    bad_map.spans = bad_spans;
    bad_map.span_count = FIXTURE_SPAN_COUNT - 1u;
    bad_ctx.package = &g_package;
    bad_ctx.map = &bad_map;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_MAPPING_INVALID, &original,
                        SAVE_SLOT_ORDINARY);

    memcpy(bad_spans, g_spans, sizeof(bad_spans));
    bad_spans[1].orig_offset += 1u;
    bad_map = g_map;
    bad_map.spans = bad_spans;
    bad_ctx.map = &bad_map;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_MAPPING_INVALID, &original,
                        SAVE_SLOT_ORDINARY);

    memcpy(bad_spans, g_spans, sizeof(bad_spans));
    bad_spans[2] = bad_spans[3];
    bad_spans[3] = bad_spans[4];
    bad_map = g_map;
    bad_map.spans = bad_spans;
    bad_map.span_count = FIXTURE_SPAN_COUNT - 1u;
    bad_ctx.map = &bad_map;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_MAPPING_INVALID, &original,
                        SAVE_SLOT_ORDINARY);

    memcpy(bad_spans, g_spans, sizeof(bad_spans));
    bad_spans[2].orig_offset += 1u;
    bad_map = g_map;
    bad_map.spans = bad_spans;
    bad_map.span_count = FIXTURE_SPAN_COUNT;
    bad_ctx.map = &bad_map;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_MAPPING_INVALID, &original,
                        SAVE_SLOT_ORDINARY);

    bad_ctx.map = NULL;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_MAPPING_INVALID, &original,
                        SAVE_SLOT_ORDINARY);

    bad_map = g_map;
    bad_map.source_size += 1u;
    bad_ctx.map = &bad_map;
    expect_slot_failure(&store, SAVE_SLOT_ORDINARY, &bad_ctx,
                        SAVE_ERR_MAPPING_INVALID, &original,
                        SAVE_SLOT_ORDINARY);
    check_slot_unchanged(&store, SAVE_SLOT_ORDINARY, slot_snapshot,
                         saved_size, slot_fp);

    /* 5. Truncation, corruption, bad magic and version at byte level. */
    memcpy(work, slot_snapshot, (size_t)saved_size);
    expect_restore_failure(work, 0u, &ctx, SAVE_ERR_TRUNCATED,
                           &original, 0u);
    expect_restore_failure(work, 1u, &ctx, SAVE_ERR_TRUNCATED,
                           &original, 0u);
    expect_restore_failure(work, SAVE_HEADER_SIZE - 1u, &ctx,
                           SAVE_ERR_TRUNCATED, &original, 0u);
    expect_restore_failure(work, SAVE_HEADER_SIZE, &ctx,
                           SAVE_ERR_TRUNCATED, &original,
                           SAVE_SLOT_ORDINARY);
    expect_restore_failure(work, (size_t)saved_size - 1u, &ctx,
                           SAVE_ERR_TRUNCATED, &original,
                           SAVE_SLOT_ORDINARY);

    work[saved_size] = 0xEEu;
    expect_restore_failure(work, (size_t)saved_size + 1u, &ctx,
                           SAVE_ERR_CORRUPT, &original,
                           SAVE_SLOT_ORDINARY);

    memcpy(work, slot_snapshot, (size_t)saved_size);
    work[0] ^= 0xFFu;
    expect_restore_failure(work, (size_t)saved_size, &ctx,
                           SAVE_ERR_BAD_MAGIC, &original, 0u);

    memcpy(work, slot_snapshot, (size_t)saved_size);
    test_put_u32(work + SAVE_HDR_OFF_FORMAT_VERSION, 2u);
    expect_restore_failure(work, (size_t)saved_size, &ctx,
                           SAVE_ERR_FORMAT_VERSION, &original,
                           SAVE_SLOT_ORDINARY);

    memcpy(work, slot_snapshot, (size_t)saved_size);
    work[SAVE_HDR_OFF_FLAGS] ^= 0x01u;
    expect_restore_failure(work, (size_t)saved_size, &ctx,
                           SAVE_ERR_CRC_MISMATCH, &original,
                           SAVE_SLOT_ORDINARY);

    memcpy(work, slot_snapshot, (size_t)saved_size);
    work[saved_size - 1u] ^= 0x01u;
    expect_restore_failure(work, (size_t)saved_size, &ctx,
                           SAVE_ERR_CRC_MISMATCH, &original,
                           SAVE_SLOT_ORDINARY);

    memcpy(work, slot_snapshot, (size_t)saved_size);
    work[SAVE_HDR_OFF_HEADER_SIZE] ^= 0x01u;
    expect_restore_failure(work, (size_t)saved_size, &ctx,
                           SAVE_ERR_CORRUPT, &original,
                           SAVE_SLOT_ORDINARY);

    memcpy(work, slot_snapshot, (size_t)saved_size);
    test_put_u32(work + SAVE_HDR_OFF_SLOT_ID, 2u);
    fix_checksums(work);
    expect_restore_failure(work, (size_t)saved_size, &ctx,
                           SAVE_ERR_SLOT_INVALID, &original, 2u);

    memcpy(work, slot_snapshot, (size_t)saved_size);
    test_put_u32(work + SAVE_HDR_OFF_FLAGS, 1u);
    fix_checksums(work);
    expect_restore_failure(work, (size_t)saved_size, &ctx,
                           SAVE_ERR_CORRUPT, &original,
                           SAVE_SLOT_ORDINARY);

    memcpy(work, slot_snapshot, (size_t)saved_size);
    test_put_u32(work + SAVE_HEADER_SIZE, 0u); /* package_id = 0 */
    fix_checksums(work);
    expect_restore_failure(work, (size_t)saved_size, &ctx,
                           SAVE_ERR_CORRUPT, &original,
                           SAVE_SLOT_ORDINARY);
    check_slot_unchanged(&store, SAVE_SLOT_ORDINARY, slot_snapshot,
                         saved_size, slot_fp);

    /* 6. Slot errors and failed writes must not disturb existing data. */
    {
        SaveSlotStore empty;
        SaveState live = original;
        SaveState baseline = live;
        SaveRestoreReport rep;

        save_state_slot_store_init(&empty);
        memset(&rep, 0, sizeof(rep));
        CHECK(save_state_slot_read(&empty, SAVE_SLOT_ORDINARY, &ctx,
                                   &live, &rep) == SAVE_ERR_NOT_FOUND);
        CHECK(states_equal(&live, &baseline));
        check_failure_report(&rep, SAVE_ERR_NOT_FOUND, &baseline,
                             SAVE_SLOT_ORDINARY);
        verify_original_path(&live, 2u);

        live = original;
        memset(&rep, 0, sizeof(rep));
        CHECK(save_state_slot_read(&store, 2u, &ctx, &live, &rep) ==
              SAVE_ERR_SLOT_INVALID);
        CHECK(states_equal(&live, &baseline));
        check_failure_report(&rep, SAVE_ERR_SLOT_INVALID, &baseline, 2u);

        CHECK(save_state_slot_copy(&empty, SAVE_SLOT_ORDINARY,
                                   SAVE_SLOT_QUICK) == SAVE_ERR_NOT_FOUND);
        CHECK(save_state_slot_size(&empty, SAVE_SLOT_QUICK) == 0u);

        CHECK(save_state_slot_write(&store, SAVE_SLOT_ORDINARY,
                                    NULL) == SAVE_ERR_ARGUMENT);
        check_slot_unchanged(&store, SAVE_SLOT_ORDINARY, slot_snapshot,
                             saved_size, slot_fp);

        {
            SaveState invalid;
            save_state_init(&invalid);
            CHECK(save_state_slot_write(&store, SAVE_SLOT_ORDINARY,
                                        &invalid) ==
                  SAVE_ERR_INVALID_STATE);
            check_slot_unchanged(&store, SAVE_SLOT_ORDINARY, slot_snapshot,
                                 saved_size, slot_fp);
        }

        CHECK(save_state_slot_write(&store, 2u, &saved) ==
              SAVE_ERR_SLOT_INVALID);
        check_slot_unchanged(&store, SAVE_SLOT_ORDINARY, slot_snapshot,
                             saved_size, slot_fp);

        CHECK(save_state_slot_copy(&store, SAVE_SLOT_QUICK,
                                   SAVE_SLOT_ORDINARY) == SAVE_ERR_NOT_FOUND);
        check_slot_unchanged(&store, SAVE_SLOT_ORDINARY, slot_snapshot,
                             saved_size, slot_fp);
    }

    /* 7. Small output buffer leaves caller buffer untouched. */
    memset(small, 0xCC, sizeof(small));
    memset(sentinel, 0xCC, sizeof(sentinel));
    out_len = 12345u;
    CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &saved, small,
                            (size_t)saved_size - 1u, &out_len) ==
          SAVE_ERR_BUFFER_TOO_SMALL);
    CHECK(out_len == 12345u);
    CHECK(memcmp(small, sentinel, sizeof(sentinel)) == 0);
    CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &saved, small, 0u,
                            &out_len) == SAVE_ERR_BUFFER_TOO_SMALL);
    CHECK(memcmp(small, sentinel, sizeof(sentinel)) == 0);

    /* 8. Argument checks. */
    {
        SaveState live = original;
        SaveRestoreReport rep;
        memset(&rep, 0, sizeof(rep));
        CHECK(save_state_encode(SAVE_SLOT_ORDINARY, NULL, small,
                                sizeof(small), &out_len) ==
              SAVE_ERR_ARGUMENT);
        CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &saved, NULL,
                                sizeof(small), &out_len) ==
              SAVE_ERR_ARGUMENT);
        CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &saved, small,
                                sizeof(small), NULL) ==
              SAVE_ERR_ARGUMENT);
        CHECK(save_state_encode(2u, &saved, small, sizeof(small),
                                &out_len) == SAVE_ERR_SLOT_INVALID);
        CHECK(save_state_restore(NULL, 0u, &ctx, &live, &rep) ==
              SAVE_ERR_ARGUMENT);
        CHECK(save_state_restore(slot_snapshot, (size_t)saved_size, NULL,
                                 &live, &rep) == SAVE_ERR_ARGUMENT);
        CHECK(save_state_restore(slot_snapshot, (size_t)saved_size, &ctx,
                                 NULL, &rep) == SAVE_ERR_ARGUMENT);
        CHECK(save_state_slot_read(NULL, SAVE_SLOT_ORDINARY, &ctx,
                                   &live, &rep) == SAVE_ERR_ARGUMENT);
        CHECK(save_state_slot_write(NULL, SAVE_SLOT_ORDINARY, &saved) ==
              SAVE_ERR_ARGUMENT);
        CHECK(save_state_slot_copy(NULL, SAVE_SLOT_ORDINARY,
                                   SAVE_SLOT_QUICK) == SAVE_ERR_ARGUMENT);
        CHECK(save_state_slot_size(NULL, SAVE_SLOT_ORDINARY) == 0u);
        CHECK(save_state_slot_bytes(NULL, SAVE_SLOT_ORDINARY) == NULL);
        CHECK(save_state_resume(NULL, 0u, 0u) == SAVE_ERR_ARGUMENT);
        CHECK(save_state_advance(NULL, &g_map) == SAVE_ERR_ARGUMENT);
        CHECK(save_state_advance(&live, NULL) == SAVE_ERR_ARGUMENT);
    }
}

static void test_state_validation(void)
{
    SaveState s;
    SaveState copy;

    begin_case("state_validation");
    fixture_make_state(&s, 2u, 0u);
    CHECK(save_state_validate(&s) == SAVE_OK);
    CHECK(save_state_validate(NULL) == SAVE_ERR_ARGUMENT);
    save_state_init(NULL);

    copy = s;
    copy.background.layer_count = SAVE_MAX_LAYERS + 1u;
    CHECK(save_state_validate(&copy) == SAVE_ERR_INVALID_STATE);

    copy = s;
    copy.wait.kind = 99u;
    CHECK(save_state_validate(&copy) == SAVE_ERR_INVALID_STATE);

    copy = s;
    copy.origin.statement_no = 0u;
    CHECK(save_state_validate(&copy) == SAVE_ERR_INVALID_STATE);

    copy = s;
    copy.origin.next_statement_no = 0u;
    CHECK(save_state_validate(&copy) == SAVE_ERR_INVALID_STATE);

    copy = s;
    copy.variables[1].id = copy.variables[0].id;
    CHECK(save_state_validate(&copy) == SAVE_ERR_INVALID_STATE);

    copy = s;
    copy.background.layers[0].visible = 2u;
    CHECK(save_state_validate(&copy) == SAVE_ERR_INVALID_STATE);

    copy = s;
    copy.background.layers[0].opacity = 1001u;
    CHECK(save_state_validate(&copy) == SAVE_ERR_INVALID_STATE);

    copy = s;
    memset(copy.sentence, 'A', SAVE_TEXT_CAP);
    CHECK(save_state_validate(&copy) == SAVE_ERR_INVALID_STATE);

    copy = s;
    copy.wait.input_mask = 0u;
    CHECK(save_state_validate(&copy) == SAVE_ERR_INVALID_STATE);

    copy = s;
    copy.branch.target_orig_offset = g_source_size;
    CHECK(save_state_validate(&copy) == SAVE_ERR_INVALID_STATE);

    copy = s;
    copy.identity.package_id = 0u;
    CHECK(save_state_validate(&copy) == SAVE_ERR_INVALID_STATE);

    copy = s;
    copy.stack_depth = SAVE_MAX_STACK + 1u;
    CHECK(save_state_validate(&copy) == SAVE_ERR_INVALID_STATE);

    copy = s;
    copy.history_count = SAVE_MAX_HISTORY + 1u;
    CHECK(save_state_validate(&copy) == SAVE_ERR_INVALID_STATE);
}

static void test_full_capacity(void)
{
    SaveState full;
    SaveState out;
    SaveRestoreContext ctx;
    SaveRestoreReport rep;
    uint8_t buf[SAVE_MAX_ENCODED_SIZE];
    uint8_t small[16];
    uint8_t sentinel[16];
    size_t len = 0u;
    uint32_t i;

    begin_case("max_capacity_and_bounds");
    fixture_make_state(&full, 5u, 0u);

    memset(full.sentence, 'S', SAVE_TEXT_CAP - 1u);
    full.sentence[SAVE_TEXT_CAP - 1u] = '\0';
    memset(full.background.name, 'B', SAVE_NAME_CAP - 1u);
    full.background.name[SAVE_NAME_CAP - 1u] = '\0';

    full.background.layer_count = SAVE_MAX_LAYERS;
    for (i = 0u; i < full.background.layer_count; ++i) {
        SaveLayer *layer = &full.background.layers[i];
        layer->layer_id = 0x7000u + i;
        layer->resource_id = 0x8000u + i;
        layer->z_order = i;
        layer->visible = i % 2u;
        layer->opacity = 1000u - i;
        layer->effect_id = 0x900u + i;
        make_long_name(layer->name, SAVE_NAME_CAP, "lay", i);
    }

    full.variable_count = SAVE_MAX_VARIABLES;
    for (i = 0u; i < full.variable_count; ++i) {
        SaveVariable *var = &full.variables[i];
        var->id = i + 1u;
        var->type = i % 3u;
        var->value = -1000000 + (int64_t)i * 12345;
        make_long_name(var->name, SAVE_NAME_CAP, "var", i);
    }

    full.stack_depth = SAVE_MAX_STACK;
    for (i = 0u; i < full.stack_depth; ++i) {
        SaveCallFrame *f = &full.stack[i];
        const SaveSourceSpan *sp = &g_spans[i % FIXTURE_SPAN_COUNT];
        f->script_id = g_package.script_id;
        f->script_version = g_package.script_version;
        f->function_id = i;
        f->statement_no = sp->statement_no;
        f->orig_offset = sp->orig_offset;
        f->converted_offset = sp->converted_offset;
        f->return_statement_no = sp->statement_no;
        f->return_orig_offset = sp->orig_offset;
        f->return_converted_offset = sp->converted_offset;
    }

    full.history_count = SAVE_MAX_HISTORY;
    for (i = 0u; i < full.history_count; ++i) {
        const SaveSourceSpan *sp = &g_spans[i % FIXTURE_SPAN_COUNT];
        SaveHistoryEntry *h = &full.history[i];
        h->statement_no = sp->statement_no;
        h->orig_offset = sp->orig_offset;
        h->converted_offset = sp->converted_offset;
        h->branch_taken = i % 2u;
    }

    CHECK(save_state_validate(&full) == SAVE_OK);
    CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &full, buf, sizeof(buf),
                            &len) == SAVE_OK);
    CHECK(len > 2000u);
    CHECK(len <= SAVE_MAX_ENCODED_SIZE);

    ctx.package = &g_package;
    ctx.map = &g_map;
    save_state_init(&out);
    memset(&rep, 0, sizeof(rep));
    CHECK(save_state_restore(buf, len, &ctx, &out, &rep) == SAVE_OK);
    CHECK(states_equal(&out, &full));
    CHECK(strlen(out.sentence) == SAVE_TEXT_CAP - 1u);
    CHECK(strlen(out.background.name) == SAVE_NAME_CAP - 1u);
    CHECK(out.background.layer_count == SAVE_MAX_LAYERS);
    CHECK(out.variable_count == SAVE_MAX_VARIABLES);
    CHECK(out.stack_depth == SAVE_MAX_STACK);
    CHECK(out.history_count == SAVE_MAX_HISTORY);
    CHECK(strcmp(out.variables[SAVE_MAX_VARIABLES - 1u].name,
                 full.variables[SAVE_MAX_VARIABLES - 1u].name) == 0);
    CHECK(out.history[SAVE_MAX_HISTORY - 1u].branch_taken ==
          full.history[SAVE_MAX_HISTORY - 1u].branch_taken);

    memset(small, 0xCC, sizeof(small));
    memset(sentinel, 0xCC, sizeof(sentinel));
    {
        size_t bad_len = 999u;
        CHECK(save_state_encode(SAVE_SLOT_ORDINARY, &full, small,
                                sizeof(small), &bad_len) ==
              SAVE_ERR_BUFFER_TOO_SMALL);
        CHECK(bad_len == 999u);
        CHECK(memcmp(small, sentinel, sizeof(small)) == 0);
    }
}

int main(void)
{
    fixture_init();
    test_primitives();
    test_ordinary_slot_roundtrip_restart();
    test_quick_slot_roundtrip_restart();
    test_cross_slot_interop();
    test_wait_states();
    test_fault_injection();
    test_state_validation();
    test_full_capacity();

    if (g_failures == 0u) {
        printf("SAVE_STATE_SELFTEST PASS cases=%u assertions=%u failures=0\n",
               g_cases, g_assertions);
        return 0;
    }
    printf("SAVE_STATE_SELFTEST FAIL cases=%u assertions=%u failures=%u\n",
           g_cases, g_assertions, g_failures);
    return 1;
}
