#include <stdio.h>
#include <string.h>

#include "t18_display_adapter.h"

static unsigned g_checks = 0u;
static unsigned g_cases = 0u;
static const char *g_case = "";

#define CHECK(condition)                                                     \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(condition)) {                                                  \
            fprintf(stderr, "FAIL case=%s line=%d check=%s\n", g_case,       \
                    __LINE__, #condition);                                   \
            return 1;                                                        \
        }                                                                    \
    } while (0)

#define CHECK_U32(actual, expected)                                          \
    do {                                                                     \
        unsigned long long a_ = (unsigned long long)(actual);                \
        unsigned long long e_ = (unsigned long long)(expected);              \
        ++g_checks;                                                          \
        if (a_ != e_) {                                                      \
            fprintf(stderr,                                                  \
                    "FAIL case=%s line=%d %s=%llu expected=%llu\n", g_case,  \
                    __LINE__, #actual, a_, e_);                              \
            return 1;                                                        \
        }                                                                    \
    } while (0)

#define CHECK_U64(actual, expected) CHECK_U32(actual, expected)

typedef struct FakeEngine {
    unsigned apply_calls;
    unsigned submit_calls;
    unsigned observe_calls;
    int submit_rc;
    int observe_rc;
    uint64_t next_engine_seq;
    uint32_t obs_glyphs;
    uint32_t obs_dbcs;
    uint64_t obs_hash;
    uint32_t obs_frame;
    uint32_t last_text_id;
    T18DisplayStyle last_style;
    uint64_t last_engine_seq_out;
    uint8_t last_apply_type;
    double last_apply_num;
    char last_apply_name[1];
    char last_apply_str[1];
} FakeEngine;

static void fake_init(FakeEngine *f)
{
    memset(f, 0, sizeof(*f));
    f->next_engine_seq = 1000u;
    f->obs_glyphs = 5u;
    f->obs_dbcs = 2u;
    f->obs_hash = 0x1122334455667788ull;
    f->obs_frame = 42u;
}

static int fake_apply_var(void *ctx, const char *name, uint8_t type,
                          double num_val, const char *str_val)
{
    FakeEngine *f = (FakeEngine *)ctx;

    if (f == NULL)
        return -1;
    f->apply_calls += 1u;
    f->last_apply_type = type;
    f->last_apply_num = num_val;
    f->last_apply_name[0] = name != NULL ? name[0] : '\0';
    f->last_apply_str[0] = str_val != NULL ? str_val[0] : '\0';
    return 0;
}

static int fake_submit_text(void *ctx, uint32_t text_id,
                            const T18DisplayStyle *style,
                            uint64_t *out_engine_seq)
{
    FakeEngine *f = (FakeEngine *)ctx;

    if (f == NULL)
        return -1;
    f->submit_calls += 1u;
    f->last_text_id = text_id;
    if (style != NULL)
        f->last_style = *style;
    if (f->submit_rc != 0)
        return f->submit_rc;
    if (out_engine_seq != NULL) {
        *out_engine_seq = f->next_engine_seq;
        f->last_engine_seq_out = f->next_engine_seq;
        f->next_engine_seq += 1u;
    }
    return 0;
}

static int fake_observe_glyphs(void *ctx, uint32_t *out_glyphs,
                               uint32_t *out_dbcs, uint64_t *out_glyph_h,
                               uint32_t *out_frame_seq)
{
    FakeEngine *f = (FakeEngine *)ctx;

    if (f == NULL)
        return -1;
    f->observe_calls += 1u;
    if (f->observe_rc != 0)
        return f->observe_rc;
    if (out_glyphs != NULL)
        *out_glyphs = f->obs_glyphs;
    if (out_dbcs != NULL)
        *out_dbcs = f->obs_dbcs;
    if (out_glyph_h != NULL)
        *out_glyph_h = f->obs_hash;
    if (out_frame_seq != NULL)
        *out_frame_seq = f->obs_frame;
    return 0;
}

static T18EngineDisplayOps make_ops(void)
{
    T18EngineDisplayOps ops;

    memset(&ops, 0, sizeof(ops));
    ops.apply_var = fake_apply_var;
    ops.submit_text = fake_submit_text;
    ops.observe_glyphs = fake_observe_glyphs;
    return ops;
}

static BcrCommand make_show_cmd(uint64_t seq, uint64_t instance,
                                uint64_t gen, uint64_t thread,
                                uint32_t text_id, uint32_t style_id,
                                const char *text)
{
    BcrCommand cmd;
    BcrShowTextArgs *args;
    size_t i = 0u;

    memset(&cmd, 0, sizeof(cmd));
    cmd.instance_id = instance;
    cmd.generation = gen;
    cmd.sequence = seq;
    cmd.origin.script_id = 1u;
    cmd.origin.script_version = 1u;
    cmd.origin.source_offset = (uint32_t)(seq * 10u);
    cmd.origin.converted_offset = (uint32_t)(seq * 10u + 2u);
    cmd.origin.statement_no = (uint32_t)seq;
    cmd.caller_thread = thread;
    cmd.kind = BCR_KIND_SHOW_TEXT;
    cmd.params.kind = BCR_PARAM_SHOW_TEXT;
    args = &cmd.params.value.show_text;
    args->text_id = text_id;
    args->style_id = style_id;
    args->box_x = 10u;
    args->box_y = 20u;
    args->box_w = 640u;
    args->box_h = 48u;
    if (text != NULL) {
        while (i + 1u < (size_t)BCR_TEXT_CAP && text[i] != '\0') {
            args->text[i] = text[i];
            ++i;
        }
        args->text[i] = '\0';
    }
    return cmd;
}

static int contains_bytes(const void *buf, size_t len, const char *needle)
{
    const unsigned char *bytes = (const unsigned char *)buf;
    const unsigned char *find = (const unsigned char *)needle;
    size_t needle_len = strlen(needle);
    size_t i;

    if (needle_len == 0u)
        return 1;
    if (len < needle_len)
        return 0;
    for (i = 0u; i + needle_len <= len; ++i) {
        if (memcmp(bytes + i, find, needle_len) == 0)
            return 1;
    }
    return 0;
}

static T18DisplayCommit make_parity_commit(void)
{
    T18DisplayCommit c;

    memset(&c, 0, sizeof(c));
    c.sequence = 9u;
    c.instance_id = 3u;
    c.generation = 2u;
    c.owner_thread = 7u;
    c.text_id = 101u;
    c.box_id = 5u;
    c.glyph_count = 7u;
    c.dbcs_count = 3u;
    c.glyph_stream_hash64 = 0xAABBCCDDEEFF0011ull;
    c.frame_seq = 17u;
    c.committed_to_engine = 1u;
    c.style.box_id = 5u;
    c.style.font_size = 16u;
    c.style.text_speed_ms = 30u;
    c.style.name_box_present = 1u;
    c.style.name_hash64 = 0x123456789ABCDEF0ull;
    c.style.style_flags = 0x280u;
    c.engine_seq = 88u;
    return c;
}

static int case_off_mode_zero_callbacks(void)
{
    FakeEngine fake;
    T18EngineDisplayOps ops = make_ops();
    T18DisplayAdapter adapter;
    BcrCommand cmd;
    BcrEngineReply reply;

    g_case = "off_mode_zero_callbacks";
    fake_init(&fake);
    t18_disp_init(&adapter, T18_DISP_OFF, 7u, &ops, &fake);
    cmd = make_show_cmd(1u, 10u, 1u, 7u, 101u, 3u, "OFF_PROSE");
    memset(&reply, 0, sizeof(reply));
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_REJECT_PRECOMMIT);
    CHECK_U32(reply.result_code, (uint32_t)BCR_ERR_UNSUPPORTED);
    CHECK_U64(reply.result_value, 0u);
    CHECK_U32(adapter.off_rejects, 1u);
    CHECK_U32(fake.apply_calls, 0u);
    CHECK_U32(fake.submit_calls, 0u);
    CHECK_U32(fake.observe_calls, 0u);
    CHECK_U32(adapter.shadow_commits, 0u);
    CHECK_U32(adapter.native_commits, 0u);
    CHECK_U32(adapter.engine_submit_count, 0u);
    CHECK_U32(adapter.commit_count, 0u);
    CHECK_U32(adapter.active, 0u);
    CHECK_U32(adapter.dispatch_count, 0u);
    return 0;
}

static int case_shadow_zero_engine_writes(void)
{
    FakeEngine fake;
    T18EngineDisplayOps ops = make_ops();
    T18DisplayAdapter adapter;
    BcrCommand cmd;
    BcrEngineReply reply;
    const T18DisplayCommit *commit;

    g_case = "shadow_zero_engine_writes";
    fake_init(&fake);
    t18_disp_init(&adapter, T18_DISP_SHADOW, 7u, &ops, &fake);
    cmd = make_show_cmd(1u, 10u, 1u, 7u, 101u, 3u, "SECRET_PROSE_9f2c");
    memset(&reply, 0, sizeof(reply));
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_IMMEDIATE);
    CHECK_U32(reply.result_code, 0u);
    CHECK_U64(reply.result_value, 0u);
    CHECK_U32(fake.apply_calls, 0u);
    CHECK_U32(fake.submit_calls, 0u);
    CHECK_U32(fake.observe_calls, 1u);
    CHECK_U32(adapter.shadow_commits, 1u);
    CHECK_U32(adapter.native_commits, 0u);
    CHECK_U32(adapter.engine_submit_count, 0u);
    CHECK_U32(adapter.commit_count, 1u);
    CHECK_U32(adapter.active, 1u);
    CHECK_U32(adapter.active_text_id, 101u);
    commit = &adapter.commits[0];
    CHECK_U64(commit->sequence, 1u);
    CHECK_U64(commit->instance_id, 10u);
    CHECK_U64(commit->generation, 1u);
    CHECK_U64(commit->owner_thread, 7u);
    CHECK_U32(commit->text_id, 101u);
    CHECK_U32(commit->box_id, 3u);
    CHECK_U32(commit->glyph_count, 5u);
    CHECK_U32(commit->dbcs_count, 2u);
    CHECK_U64(commit->glyph_stream_hash64, 0x1122334455667788ull);
    CHECK_U32(commit->frame_seq, 42u);
    CHECK_U32(commit->committed_to_engine, 0u);
    CHECK_U64(commit->engine_seq, 0u);
    CHECK_U32(commit->style.box_id, 3u);
    CHECK_U32(commit->style.font_size, 48u);
    CHECK_U32(commit->style.text_speed_ms, 0u);
    CHECK_U32(commit->style.name_box_present, 0u);
    CHECK_U64(commit->style.name_hash64, 0u);
    CHECK_U32(commit->style.style_flags,
              ((640u & 0xFFFFu) << 16u) | (48u & 0xFFFFu));
    CHECK(!contains_bytes(&adapter, sizeof(adapter), "SECRET_PROSE_9f2c"));
    CHECK(!contains_bytes(commit, sizeof(*commit), "SECRET_PROSE_9f2c"));
    return 0;
}

static int case_native_submits_exactly_once(void)
{
    FakeEngine fake;
    T18EngineDisplayOps ops = make_ops();
    T18DisplayAdapter adapter;
    BcrCommand cmd;
    BcrEngineReply reply;
    const T18DisplayCommit *commit;

    g_case = "native_submits_exactly_once";
    fake_init(&fake);
    fake.next_engine_seq = 555u;
    t18_disp_init(&adapter, T18_DISP_NATIVE, 7u, &ops, &fake);
    cmd = make_show_cmd(4u, 20u, 2u, 7u, 202u, 9u, "NATIVE_PROSE");
    memset(&reply, 0, sizeof(reply));
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_IMMEDIATE);
    CHECK_U32(reply.result_code, 0u);
    CHECK_U64(reply.result_value, 555u);
    CHECK_U32(fake.apply_calls, 0u);
    CHECK_U32(fake.submit_calls, 1u);
    CHECK_U32(fake.observe_calls, 1u);
    CHECK_U32(adapter.engine_submit_count, 1u);
    CHECK_U32(adapter.native_commits, 1u);
    CHECK_U32(adapter.shadow_commits, 0u);
    CHECK_U32(adapter.commit_count, 1u);
    CHECK_U32(fake.last_text_id, 202u);
    CHECK_U32(fake.last_style.box_id, 9u);
    CHECK_U32(fake.last_style.font_size, 48u);
    CHECK_U64(fake.last_engine_seq_out, 555u);
    commit = &adapter.commits[0];
    CHECK_U32(commit->committed_to_engine, 1u);
    CHECK_U64(commit->engine_seq, 555u);
    CHECK_U32(commit->text_id, 202u);
    CHECK_U32(commit->box_id, 9u);
    CHECK_U32(commit->glyph_count, 5u);
    CHECK_U32(commit->dbcs_count, 2u);
    CHECK_U64(commit->glyph_stream_hash64, 0x1122334455667788ull);
    CHECK_U32(commit->frame_seq, 42u);
    return 0;
}

static int case_foreign_thread_rejected_precommit(void)
{
    FakeEngine fake;
    T18EngineDisplayOps ops = make_ops();
    T18DisplayAdapter adapter;
    BcrCommand cmd;
    BcrEngineReply reply;

    g_case = "foreign_thread_rejected_precommit";
    fake_init(&fake);
    t18_disp_init(&adapter, T18_DISP_NATIVE, 7u, &ops, &fake);
    cmd = make_show_cmd(1u, 10u, 1u, 99u, 101u, 3u, "FOREIGN");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_REJECT_PRECOMMIT);
    CHECK_U32(reply.result_code, (uint32_t)BCR_ERR_WRONG_THREAD);
    CHECK_U32(adapter.foreign_thread_rejects, 1u);
    CHECK_U32(fake.apply_calls, 0u);
    CHECK_U32(fake.submit_calls, 0u);
    CHECK_U32(fake.observe_calls, 0u);
    CHECK_U32(adapter.native_commits, 0u);
    CHECK_U32(adapter.commit_count, 0u);
    CHECK_U32(adapter.seen_count, 0u);
    CHECK_U32(adapter.active, 0u);

    cmd = make_show_cmd(1u, 10u, 1u, 0u, 101u, 3u, "ZERO_THREAD");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_REJECT_PRECOMMIT);
    CHECK_U32(adapter.foreign_thread_rejects, 2u);
    CHECK_U32(fake.submit_calls, 0u);

    cmd = make_show_cmd(1u, 10u, 1u, 7u, 101u, 3u, "OWNER_OK");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_IMMEDIATE);
    CHECK_U32(fake.submit_calls, 1u);
    CHECK_U32(adapter.native_commits, 1u);
    return 0;
}

static int case_stale_generation_rejected(void)
{
    FakeEngine fake;
    T18EngineDisplayOps ops = make_ops();
    T18DisplayAdapter adapter;
    BcrCommand cmd;
    BcrEngineReply reply;

    g_case = "stale_generation_rejected";
    fake_init(&fake);
    t18_disp_init(&adapter, T18_DISP_NATIVE, 7u, &ops, &fake);
    cmd = make_show_cmd(1u, 50u, 2u, 7u, 101u, 3u, "GEN2");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_IMMEDIATE);
    CHECK_U32(fake.submit_calls, 1u);
    t18_disp_reset_active_line(&adapter);

    cmd = make_show_cmd(2u, 50u, 1u, 7u, 102u, 3u, "STALE_GEN1");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_REJECT_PRECOMMIT);
    CHECK_U32(reply.result_code, (uint32_t)BCR_ERR_STALE_GENERATION);
    CHECK_U32(adapter.stale_generation_rejects, 1u);
    CHECK_U32(fake.submit_calls, 1u);
    CHECK_U32(adapter.commit_count, 1u);
    CHECK_U32(adapter.active, 0u);

    cmd = make_show_cmd(2u, 50u, 2u, 7u, 102u, 3u, "GEN2_NEXT");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_IMMEDIATE);
    CHECK_U32(fake.submit_calls, 2u);
    CHECK_U32(adapter.commit_count, 2u);
    return 0;
}

static int case_duplicate_sequence_blocked_after_reset(void)
{
    FakeEngine fake;
    T18EngineDisplayOps ops = make_ops();
    T18DisplayAdapter adapter;
    BcrCommand cmd;
    BcrEngineReply reply;

    g_case = "duplicate_sequence_blocked_after_reset";
    fake_init(&fake);
    t18_disp_init(&adapter, T18_DISP_NATIVE, 7u, &ops, &fake);
    cmd = make_show_cmd(1u, 10u, 1u, 7u, 101u, 3u, "FIRST");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_IMMEDIATE);
    CHECK_U32(fake.submit_calls, 1u);
    t18_disp_reset_active_line(&adapter);

    cmd = make_show_cmd(1u, 10u, 1u, 7u, 102u, 3u, "REPLAY_SEQ");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_REJECT_PRECOMMIT);
    CHECK_U32(reply.result_code, (uint32_t)BCR_ERR_DUPLICATE_SEQUENCE);
    CHECK_U32(adapter.double_draw_blocked, 1u);
    CHECK_U32(fake.submit_calls, 1u);
    CHECK_U32(adapter.commit_count, 1u);
    CHECK_U32(adapter.active, 0u);
    return 0;
}

static int case_active_text_blocks_double_draw(void)
{
    FakeEngine fake;
    T18EngineDisplayOps ops = make_ops();
    T18DisplayAdapter adapter;
    BcrCommand cmd;
    BcrEngineReply reply;

    g_case = "active_text_blocks_double_draw";
    fake_init(&fake);
    t18_disp_init(&adapter, T18_DISP_NATIVE, 7u, &ops, &fake);
    cmd = make_show_cmd(1u, 10u, 1u, 7u, 101u, 3u, "TEXT0010");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_IMMEDIATE);
    CHECK_U32(fake.submit_calls, 1u);

    cmd = make_show_cmd(2u, 10u, 1u, 7u, 202u, 3u, "TEXT0020");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_REJECT_PRECOMMIT);
    CHECK_U32(adapter.double_draw_blocked, 1u);
    CHECK_U32(fake.submit_calls, 1u);
    CHECK_U32(adapter.commit_count, 1u);
    CHECK_U32(adapter.active_text_id, 101u);
    CHECK_U64(adapter.active_sequence, 1u);

    cmd = make_show_cmd(3u, 10u, 1u, 7u, 101u, 3u, "TEXT0010_AGAIN");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_REJECT_PRECOMMIT);
    CHECK_U32(adapter.double_draw_blocked, 2u);
    CHECK_U32(fake.submit_calls, 1u);

    t18_disp_reset_active_line(&adapter);
    cmd = make_show_cmd(2u, 10u, 1u, 7u, 202u, 3u, "TEXT0020");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_IMMEDIATE);
    CHECK_U32(fake.submit_calls, 2u);
    CHECK_U32(adapter.commit_count, 2u);
    CHECK_U32(adapter.active_text_id, 202u);
    CHECK_U32(adapter.commits[1].text_id, 202u);
    return 0;
}

static int case_reset_allows_sequential_lines(void)
{
    static const uint32_t text_ids[3] = {101u, 102u, 103u};
    static const char *texts[3] = {"ONE", "TWO", "THREE"};
    FakeEngine fake;
    T18EngineDisplayOps ops = make_ops();
    T18DisplayAdapter adapter;
    BcrEngineReply reply;
    uint32_t i;

    g_case = "reset_allows_sequential_lines";
    fake_init(&fake);
    t18_disp_init(&adapter, T18_DISP_NATIVE, 7u, &ops, &fake);
    for (i = 0u; i < 3u; ++i) {
        BcrCommand cmd = make_show_cmd((uint64_t)i + 1u, 10u, 1u, 7u,
                                       text_ids[i], i + 1u, texts[i]);
        CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
        CHECK(reply.disposition == BCR_DISPOSE_IMMEDIATE);
        CHECK_U32(adapter.active_text_id, text_ids[i]);
        CHECK_U64(adapter.commits[i].sequence, (uint64_t)i + 1u);
        CHECK_U32(adapter.commits[i].text_id, text_ids[i]);
        CHECK_U32(adapter.commits[i].box_id, i + 1u);
        if (i + 1u < 3u)
            t18_disp_reset_active_line(&adapter);
    }
    CHECK_U32(adapter.commit_count, 3u);
    CHECK_U32(adapter.native_commits, 3u);
    CHECK_U32(adapter.engine_submit_count, 3u);
    CHECK_U32(fake.submit_calls, 3u);
    CHECK_U32(adapter.reset_count, 2u);
    return 0;
}

static int case_record_glyph_phase_aligns(void)
{
    FakeEngine fake;
    T18EngineDisplayOps ops = make_ops();
    T18DisplayAdapter adapter;
    BcrCommand cmd;
    BcrEngineReply reply;
    const T18DisplayCommit *commit;

    g_case = "record_glyph_phase_aligns";
    fake_init(&fake);
    t18_disp_init(&adapter, T18_DISP_NATIVE, 7u, &ops, &fake);
    cmd = make_show_cmd(1u, 10u, 1u, 7u, 101u, 3u, "TEXT0010");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    commit = &adapter.commits[0];
    CHECK_U32(commit->glyph_count, 5u);
    CHECK_U32(commit->dbcs_count, 2u);

    CHECK(t18_disp_record_glyph_phase(&adapter, 101u, 6u, 4u,
                                      0xDEADBEEFCAFEBABEull, 77u) == 1);
    CHECK_U32(adapter.glyph_phase_records, 1u);
    CHECK_U32(adapter.glyph_phase_mismatches, 0u);
    CHECK_U32(adapter.observed_text_id, 101u);
    CHECK_U32(adapter.observed_glyph_count, 6u);
    CHECK_U32(adapter.observed_dbcs_count, 4u);
    CHECK_U64(adapter.observed_glyph_stream_hash64, 0xDEADBEEFCAFEBABEull);
    CHECK_U32(adapter.observed_frame_seq, 77u);
    CHECK_U32(commit->glyph_count, 6u);
    CHECK_U32(commit->dbcs_count, 4u);
    CHECK_U64(commit->glyph_stream_hash64, 0xDEADBEEFCAFEBABEull);
    CHECK_U32(commit->frame_seq, 77u);

    /* Non-three counts are ordinary observations, not inferred phrases. */
    CHECK(t18_disp_record_glyph_phase(&adapter, 101u, 2u, 0u,
                                      0x0102030405060708ull, 78u) == 1);
    CHECK_U32(adapter.glyph_phase_records, 2u);
    CHECK_U32(commit->glyph_count, 2u);
    CHECK_U32(commit->dbcs_count, 0u);
    CHECK_U64(commit->glyph_stream_hash64, 0x0102030405060708ull);
    CHECK_U32(commit->frame_seq, 78u);
    return 0;
}

static int case_record_glyph_phase_rejects_mismatch(void)
{
    FakeEngine fake;
    T18EngineDisplayOps ops = make_ops();
    T18DisplayAdapter adapter;
    BcrCommand cmd;
    BcrEngineReply reply;
    T18DisplayCommit snapshot;

    g_case = "record_glyph_phase_rejects_mismatch";
    fake_init(&fake);
    t18_disp_init(&adapter, T18_DISP_NATIVE, 7u, &ops, &fake);
    cmd = make_show_cmd(1u, 10u, 1u, 7u, 101u, 3u, "TEXT0010");
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    snapshot = adapter.commits[0];

    CHECK(t18_disp_record_glyph_phase(&adapter, 999u, 5u, 2u,
                                      0x11u, 1u) == 0);
    CHECK_U32(adapter.glyph_phase_mismatches, 1u);
    CHECK(t18_disp_record_glyph_phase(&adapter, 101u, 0u, 0u,
                                      0x22u, 2u) == 0);
    CHECK_U32(adapter.glyph_phase_mismatches, 2u);
    CHECK(t18_disp_record_glyph_phase(&adapter, 101u, 2u, 5u,
                                      0x33u, 3u) == 0);
    CHECK_U32(adapter.glyph_phase_mismatches, 3u);
    CHECK_U32(adapter.glyph_phase_records, 0u);
    CHECK(memcmp(&snapshot, &adapter.commits[0], sizeof(snapshot)) == 0);

    t18_disp_reset_active_line(&adapter);
    CHECK(t18_disp_record_glyph_phase(&adapter, 101u, 5u, 2u,
                                      0x44u, 4u) == 0);
    CHECK_U32(adapter.glyph_phase_mismatches, 4u);
    return 0;
}

static int case_parity_exact_match(void)
{
    T18DisplayCommit ref_c = make_parity_commit();
    T18DisplayCommit nat_c = make_parity_commit();
    uint32_t mask = 0xFFFFFFFFu;
    int rc;

    g_case = "parity_exact_match";
    rc = t18_disp_verify_parity(&ref_c, &nat_c, &mask);
    CHECK(rc == T18_PARITY_OK);
    CHECK_U32(mask, T18_PARITY_MISMATCH_NONE);
    CHECK_U32(T18_PARITY_MISMATCH_ALL, 0x7Fu);

    /* Fields outside the parity contract do not perturb the bitmask. */
    nat_c.sequence = 999u;
    nat_c.frame_seq = 1234u;
    nat_c.committed_to_engine = 0u;
    nat_c.engine_seq = 0u;
    nat_c.style.font_size = 999u;
    rc = t18_disp_verify_parity(&ref_c, &nat_c, &mask);
    CHECK(rc == T18_PARITY_OK);
    CHECK_U32(mask, 0u);

    mask = 0xFFFFFFFFu;
    CHECK(t18_disp_verify_parity(NULL, &nat_c, &mask) ==
          T18_PARITY_INVALID);
    CHECK_U32(mask, 0u);
    CHECK(t18_disp_verify_parity(&ref_c, NULL, &mask) ==
          T18_PARITY_INVALID);
    CHECK_U32(mask, 0u);
    return 0;
}

static int case_parity_mismatch_each_bit(void)
{
    static const uint32_t expected_bits[7] = {
        T18_PARITY_MISMATCH_TEXT_ID,
        T18_PARITY_MISMATCH_BOX_ID,
        T18_PARITY_MISMATCH_NAME_HASH64,
        T18_PARITY_MISMATCH_GLYPH_COUNT,
        T18_PARITY_MISMATCH_DBCS_COUNT,
        T18_PARITY_MISMATCH_GLYPH_STREAM_HASH64,
        T18_PARITY_MISMATCH_STYLE_FLAGS
    };
    uint32_t i;

    g_case = "parity_mismatch_each_bit";
    for (i = 0u; i < 7u; ++i) {
        T18DisplayCommit ref_c = make_parity_commit();
        T18DisplayCommit nat_c = make_parity_commit();
        uint32_t mask = 0u;
        int rc;

        switch (i) {
        case 0u:
            nat_c.text_id += 1u;
            break;
        case 1u:
            nat_c.box_id += 1u;
            break;
        case 2u:
            nat_c.style.name_hash64 ^= 0x1u;
            break;
        case 3u:
            nat_c.glyph_count += 1u;
            break;
        case 4u:
            nat_c.dbcs_count += 1u;
            break;
        case 5u:
            nat_c.glyph_stream_hash64 ^= 0x1u;
            break;
        default:
            nat_c.style.style_flags ^= 0x1u;
            break;
        }
        rc = t18_disp_verify_parity(&ref_c, &nat_c, &mask);
        CHECK(rc == T18_PARITY_MISMATCH);
        CHECK_U32(mask, expected_bits[i]);
        CHECK_U32(mask & ~expected_bits[i], 0u);
    }

    {
        T18DisplayCommit ref_c = make_parity_commit();
        T18DisplayCommit nat_c = make_parity_commit();
        uint32_t mask = 0u;

        nat_c.text_id += 1u;
        nat_c.style.name_hash64 ^= 0x2u;
        nat_c.style.style_flags ^= 0x2u;
        CHECK(t18_disp_verify_parity(&ref_c, &nat_c, &mask) ==
              T18_PARITY_MISMATCH);
        CHECK_U32(mask, T18_PARITY_MISMATCH_TEXT_ID |
                            T18_PARITY_MISMATCH_NAME_HASH64 |
                            T18_PARITY_MISMATCH_STYLE_FLAGS);
    }
    return 0;
}

static int case_parity_never_guesses_three_glyphs(void)
{
    T18DisplayCommit ref_c = make_parity_commit();
    T18DisplayCommit nat_c = make_parity_commit();
    uint32_t mask = 0u;

    g_case = "parity_never_guesses_three_glyphs";
    ref_c.glyph_count = 3u;
    nat_c.glyph_count = 4u;
    CHECK(t18_disp_verify_parity(&ref_c, &nat_c, &mask) ==
          T18_PARITY_MISMATCH);
    CHECK_U32(mask, T18_PARITY_MISMATCH_GLYPH_COUNT);

    nat_c.glyph_count = 0u;
    CHECK(t18_disp_verify_parity(&ref_c, &nat_c, &mask) ==
          T18_PARITY_MISMATCH);
    CHECK_U32(mask, T18_PARITY_MISMATCH_GLYPH_COUNT);

    nat_c.glyph_count = 3u;
    nat_c.glyph_stream_hash64 ^= 0x10u;
    CHECK(t18_disp_verify_parity(&ref_c, &nat_c, &mask) ==
          T18_PARITY_MISMATCH);
    CHECK_U32(mask, T18_PARITY_MISMATCH_GLYPH_STREAM_HASH64);

    nat_c = ref_c;
    CHECK(t18_disp_verify_parity(&ref_c, &nat_c, &mask) == T18_PARITY_OK);
    CHECK_U32(mask, 0u);
    return 0;
}

static int case_shadow_native_parity_cross_check(void)
{
    FakeEngine shadow_fake;
    FakeEngine native_fake;
    T18EngineDisplayOps ops = make_ops();
    T18DisplayAdapter shadow;
    T18DisplayAdapter native;
    BcrCommand cmd;
    BcrEngineReply reply;
    uint32_t mask = 0u;

    g_case = "shadow_native_parity_cross_check";
    fake_init(&shadow_fake);
    fake_init(&native_fake);
    native_fake.next_engine_seq = 900u;
    shadow_fake.obs_glyphs = 7u;
    shadow_fake.obs_dbcs = 3u;
    shadow_fake.obs_hash = 0x5555666677778888ull;
    shadow_fake.obs_frame = 55u;
    native_fake.obs_glyphs = 7u;
    native_fake.obs_dbcs = 3u;
    native_fake.obs_hash = 0x5555666677778888ull;
    native_fake.obs_frame = 55u;

    t18_disp_init(&shadow, T18_DISP_SHADOW, 7u, &ops, &shadow_fake);
    t18_disp_init(&native, T18_DISP_NATIVE, 7u, &ops, &native_fake);
    cmd = make_show_cmd(1u, 10u, 1u, 7u, 101u, 4u, "PARITY_LINE");
    CHECK(t18_disp_dispatch(&shadow, &cmd, &reply) == BCR_OK);
    CHECK(t18_disp_dispatch(&native, &cmd, &reply) == BCR_OK);
    CHECK_U32(shadow_fake.submit_calls, 0u);
    CHECK_U32(native_fake.submit_calls, 1u);
    CHECK(t18_disp_verify_parity(&shadow.commits[0], &native.commits[0],
                                 &mask) == T18_PARITY_OK);
    CHECK_U32(mask, 0u);

    CHECK(t18_disp_record_glyph_phase(&native, 101u, 8u, 3u,
                                      0x5555666677778888ull, 55u) == 1);
    CHECK(t18_disp_verify_parity(&shadow.commits[0], &native.commits[0],
                                 &mask) == T18_PARITY_MISMATCH);
    CHECK_U32(mask, T18_PARITY_MISMATCH_GLYPH_COUNT);
    CHECK(t18_disp_record_glyph_phase(&native, 101u, 7u, 3u,
                                      0x5555666677778888ull, 55u) == 1);
    CHECK(t18_disp_verify_parity(&shadow.commits[0], &native.commits[0],
                                 &mask) == T18_PARITY_OK);
    CHECK_U32(mask, 0u);
    return 0;
}

static int case_invalid_args_and_missing_callbacks(void)
{
    FakeEngine fake;
    T18EngineDisplayOps ops = make_ops();
    T18DisplayAdapter adapter;
    BcrCommand cmd;
    BcrEngineReply reply;

    g_case = "invalid_args_and_missing_callbacks";
    fake_init(&fake);
    cmd = make_show_cmd(1u, 10u, 1u, 7u, 101u, 3u, "VALID");
    CHECK(t18_disp_dispatch(NULL, &cmd, &reply) == BCR_ERR_NULL_ARGUMENT);
    t18_disp_init(&adapter, T18_DISP_NATIVE, 7u, &ops, &fake);
    CHECK(t18_disp_dispatch(&adapter, NULL, &reply) ==
          BCR_ERR_NULL_ARGUMENT);
    cmd = make_show_cmd(1u, 10u, 1u, 7u, 101u, 3u, "VALID");
    CHECK(t18_disp_dispatch(&adapter, &cmd, NULL) == BCR_ERR_NULL_ARGUMENT);

    cmd.kind = BCR_KIND_WAIT_INPUT;
    CHECK(t18_disp_dispatch(&adapter, &cmd, &reply) == BCR_OK);
    CHECK(reply.disposition == BCR_DISPOSE_REJECT_PRECOMMIT);
    CHECK_U32(adapter.invalid_rejects, 1u);
    CHECK_U32(fake.submit_calls, 0u);
    CHECK_U32(fake.observe_calls, 0u);

    {
        T18DisplayAdapter off;
        T18EngineDisplayOps no_submit = make_ops();
        no_submit.submit_text = NULL;
        t18_disp_init(&off, T18_DISP_NATIVE, 7u, &no_submit, &fake);
        cmd = make_show_cmd(1u, 10u, 1u, 7u, 101u, 3u, "NO_SUBMIT");
        CHECK(t18_disp_dispatch(&off, &cmd, &reply) == BCR_OK);
        CHECK(reply.disposition == BCR_DISPOSE_REJECT_PRECOMMIT);
        CHECK_U32(reply.result_code, (uint32_t)BCR_ERR_UNSUPPORTED);
        CHECK_U32(off.engine_rejects, 1u);
        CHECK_U32(fake.submit_calls, 0u);
        CHECK_U32(fake.observe_calls, 0u);
        CHECK_U32(off.commit_count, 0u);
        CHECK_U32(off.active, 0u);
    }
    {
        T18DisplayAdapter bad_mode;
        t18_disp_init(&bad_mode, (T18DisplayMode)99, 7u, &ops, &fake);
        cmd = make_show_cmd(1u, 10u, 1u, 7u, 101u, 3u, "BAD_MODE");
        CHECK(t18_disp_dispatch(&bad_mode, &cmd, &reply) == BCR_OK);
        CHECK(reply.disposition == BCR_DISPOSE_REJECT_PRECOMMIT);
        CHECK_U32(bad_mode.invalid_rejects, 1u);
        CHECK_U32(fake.submit_calls, 0u);
    }
    return 0;
}

static BcrError backend_dispatch(void *ctx, const BcrCommand *command,
                                 BcrEngineReply *reply)
{
    return t18_disp_dispatch((T18DisplayAdapter *)ctx, command, reply);
}

static int case_bcr_backend_integration(void)
{
    FakeEngine fake;
    T18EngineDisplayOps ops = make_ops();
    T18DisplayAdapter adapter;
    BcrBackendOps backend_ops;
    BcrBackend backend;
    BcrBackend *backend_ptr = &backend;
    BcrCommand cmd;
    BcrSubmitResult result;
    const BcrStats *stats;
    const BcrEffect *effect;
    const BcrRecord *record;
    BcrQueryStatus query;

    g_case = "bcr_backend_integration";
    fake_init(&fake);
    fake.next_engine_seq = 7000u;
    t18_disp_init(&adapter, T18_DISP_NATIVE, 77u, &ops, &fake);
    memset(&backend_ops, 0, sizeof(backend_ops));
    backend_ops.context = &adapter;
    backend_ops.dispatch = backend_dispatch;
    CHECK(bcr_backend_init(&backend, 77u, &backend_ops) == BCR_OK);
    CHECK(bcr_backend_bind_instance(&backend, 100u, 1u, 77u) == BCR_OK);

    cmd = make_show_cmd(1u, 100u, 1u, 77u, 101u, 2u, "LINE_ONE");
    memset(&result, 0, sizeof(result));
    CHECK(bcr_backend_submit(&backend, &cmd, &result) ==
          BCR_SUBMIT_IMMEDIATE);
    CHECK(result.error == BCR_OK);
    CHECK_U32(result.recorded, 1u);
    CHECK_U64(result.commit_order, 1u);
    CHECK_U64(result.engine_value, 7000u);
    CHECK_U32(adapter.native_commits, 1u);
    CHECK_U32(adapter.engine_submit_count, 1u);
    CHECK_U32(fake.submit_calls, 1u);
    stats = bcr_backend_stats(&backend);
    CHECK(stats != NULL);
    CHECK_U32(stats->engine_calls, 1u);
    CHECK_U32(stats->effect_count, 1u);
    CHECK_U32(stats->completed_total, 1u);
    effect = bcr_backend_effect_at(&backend, 0u);
    CHECK(effect != NULL);
    CHECK_U32(effect->state_before, 0u);
    CHECK_U32(effect->state_after, 101u);
    CHECK(strcmp(effect->visible_text, "LINE_ONE") == 0);
    query = bcr_backend_query(&backend, 100u, 1u, 1u, &record);
    CHECK(query == BCR_QUERY_FOUND);
    CHECK(record != NULL);
    CHECK(record->state == BCR_RECORD_IMMEDIATE);
    CHECK_U64(record->engine_value, 7000u);

    cmd = make_show_cmd(2u, 100u, 1u, 77u, 102u, 2u, "LINE_TWO");
    CHECK(bcr_backend_submit(&backend, &cmd, &result) ==
          BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_ENGINE_REJECTED);
    CHECK_U32(adapter.double_draw_blocked, 1u);
    CHECK_U32(fake.submit_calls, 1u);
    CHECK_U32(adapter.commit_count, 1u);
    stats = bcr_backend_stats(&backend);
    CHECK_U32(stats->engine_calls, 2u);
    CHECK_U32(stats->effect_count, 1u);
    CHECK(stats->rejected_engine >= 1u);
    CHECK_U32(bcr_backend_instance(&backend, 100u)->last_text_id, 101u);

    t18_disp_reset_active_line(&adapter);
    cmd = make_show_cmd(3u, 100u, 1u, 77u, 102u, 2u, "LINE_TWO");
    memset(&result, 0, sizeof(result));
    CHECK(bcr_backend_submit(backend_ptr, &cmd, &result) ==
          BCR_SUBMIT_IMMEDIATE);
    CHECK(result.error == BCR_OK);
    CHECK_U64(result.engine_value, 7001u);
    CHECK_U32(adapter.native_commits, 2u);
    CHECK_U32(adapter.engine_submit_count, 2u);
    CHECK_U32(fake.submit_calls, 2u);
    CHECK_U32(adapter.commit_count, 2u);
    CHECK_U32(adapter.commits[1].text_id, 102u);
    CHECK_U64(adapter.commits[1].engine_seq, 7001u);
    stats = bcr_backend_stats(&backend);
    CHECK_U32(stats->effect_count, 2u);
    CHECK_U32(stats->completed_total, 2u);
    effect = bcr_backend_effect_at(&backend, 1u);
    CHECK(effect != NULL);
    CHECK_U32(effect->state_before, 101u);
    CHECK_U32(effect->state_after, 102u);
    CHECK(strcmp(effect->visible_text, "LINE_TWO") == 0);
    CHECK_U32(bcr_backend_instance(&backend, 100u)->last_text_id, 102u);
    return 0;
}

int main(void)
{
    int (*cases[])(void) = {
        case_off_mode_zero_callbacks,
        case_shadow_zero_engine_writes,
        case_native_submits_exactly_once,
        case_foreign_thread_rejected_precommit,
        case_stale_generation_rejected,
        case_duplicate_sequence_blocked_after_reset,
        case_active_text_blocks_double_draw,
        case_reset_allows_sequential_lines,
        case_record_glyph_phase_aligns,
        case_record_glyph_phase_rejects_mismatch,
        case_parity_exact_match,
        case_parity_mismatch_each_bit,
        case_parity_never_guesses_three_glyphs,
        case_shadow_native_parity_cross_check,
        case_invalid_args_and_missing_callbacks,
        case_bcr_backend_integration
    };
    size_t i;
    size_t count = sizeof(cases) / sizeof(cases[0]);

    for (i = 0u; i < count; ++i) {
        g_cases += 1u;
        if (cases[i]() != 0)
            return 1;
    }
    printf("test_t18_display_adapter: PASS assertions=%u cases=%u\n",
           g_checks, g_cases);
    return 0;
}
