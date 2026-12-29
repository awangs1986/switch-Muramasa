#include "ar_bridge.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/*
 * Build with the real ar44 implementation normally.  For a self-contained
 * synthetic build, define AR_BRIDGE_TEST_STUBS to supply the two codec calls.
 */
#if defined(AR_BRIDGE_TEST_STUBS)
static uint32_t read_u32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

ArInst ar_fetch(const ArProgram *program, uint32_t pc) {
    const uint8_t *p = program->code + (size_t)pc * 16u;
    ArInst inst;

    inst.op = read_u32(p);
    inst.a = read_u32(p + 4u);
    inst.b = read_u32(p + 8u);
    inst.src = read_u32(p + 12u);
    return inst;
}

ArSpan ar_span(const ArProgram *program, uint32_t offset) {
    ArSpan span;

    span.n = read_u32(program->pool + offset);
    span.p = program->pool + offset + 4u;
    return span;
}
#endif

static void check_impl(int ok, const char *expr, int line, int *failures) {
    if (!ok) {
        ++*failures;
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) check_impl((expr) ? 1 : 0, #expr, __LINE__, &failures)

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

typedef struct SyntheticProgram {
    uint8_t code[16u * 32u];
    uint8_t pool[1024];
    uint32_t count;
    uint32_t pool_used;
    ArProgram program;
} SyntheticProgram;

typedef struct ProgramOffsets {
    uint32_t g;
    uint32_t wait;
    uint32_t waitkey;
    uint32_t echo;
    uint32_t mark;
} ProgramOffsets;

static uint32_t synth_string(SyntheticProgram *sp, const char *text) {
    uint32_t offset = sp->pool_used;
    size_t length = strlen(text);

    put_u32(sp->pool + offset, (uint32_t)length);
    memcpy(sp->pool + offset + 4u, text, length);
    sp->pool_used = offset + 4u + (uint32_t)length;
    return offset;
}

static void synth_emit(SyntheticProgram *sp, uint32_t op, uint32_t a,
                       uint32_t b, uint32_t src) {
    uint8_t *p = sp->code + (size_t)sp->count * 16u;

    put_u32(p, op);
    put_u32(p + 4u, a);
    put_u32(p + 8u, b);
    put_u32(p + 12u, src);
    ++sp->count;
}

static ArProgram synth_finish(SyntheticProgram *sp, uint32_t source_len) {
    sp->program.code = sp->code;
    sp->program.pool = sp->pool;
    sp->program.count = sp->count;
    sp->program.bytes = sp->pool_used;
    sp->program.len = source_len;
    sp->program.encoding = 936u;
    return sp->program;
}

static ArProgram build_main_program(SyntheticProgram *sp, ProgramOffsets *off) {
    memset(sp, 0, sizeof(*sp));
    off->g = synth_string(sp, "g");
    off->wait = synth_string(sp, "Wait");
    off->waitkey = synth_string(sp, "WaitKey");
    off->echo = synth_string(sp, "Echo");
    off->mark = synth_string(sp, "mark");

    synth_emit(sp, AR_LOAD, off->g, 0u, 0u);
    synth_emit(sp, AR_STORE, off->g, 0u, 2u);
    synth_emit(sp, AR_CALL, off->wait, 0u, 4u);
    synth_emit(sp, AR_CALL, off->echo, 2u, 8u);
    synth_emit(sp, AR_MARK, off->mark, 0u, 12u);
    synth_emit(sp, AR_HALT, 0u, 0u, 16u);
    return synth_finish(sp, 64u);
}

static ArSpan span_of(const char *text) {
    ArSpan span;

    span.p = (const uint8_t *)text;
    span.n = (uint32_t)strlen(text);
    return span;
}

static int span_is(ArSpan span, const char *text) {
    size_t length = strlen(text);

    return span.n == (uint32_t)length &&
           (length == 0u || (span.p != NULL &&
                             memcmp(span.p, text, length) == 0));
}

static ArValue val_null(void) {
    ArValue value;

    value.type = AR_NULL;
    value.i = 0;
    value.s.p = NULL;
    value.s.n = 0u;
    return value;
}

static ArValue val_int(int64_t number) {
    ArValue value = val_null();

    value.type = AR_INT;
    value.i = number;
    return value;
}

static ArValue val_str(const char *text) {
    ArValue value = val_null();

    value.type = AR_STR;
    value.s = span_of(text);
    return value;
}

typedef struct FakeEngine {
    int calls;
    int status;
    int write_output;
    ArValue result;
    ArBridge *bridge;
    int reenter;
    int reentry_status;
    uint32_t reentry_out_type;
    int64_t reentry_out_i;
    uint32_t last_kind;
    uint32_t last_argc;
    uint32_t last_src;
    uint32_t last_owner;
    uint64_t last_instance;
    uint64_t last_generation;
    uint64_t last_seq;
    int last_args_null;
    ArSpan last_name;
    ArValue saved_args[4];
} FakeEngine;

static void fake_reset(FakeEngine *fake) {
    memset(fake, 0, sizeof(*fake));
    fake->status = AR_DONE;
    fake->result = val_int(42);
}

static int fake_call(void *user, const ArRequest *request, ArValue *out) {
    FakeEngine *fake = (FakeEngine *)user;
    uint32_t i;

    ++fake->calls;
    fake->last_kind = request->kind;
    fake->last_argc = request->argc;
    fake->last_src = request->src;
    fake->last_owner = request->owner;
    fake->last_instance = request->instance;
    fake->last_generation = request->generation;
    fake->last_seq = request->seq;
    fake->last_args_null = request->args == NULL;
    fake->last_name = request->name;
    for (i = 0; i < 4u; ++i) {
        fake->saved_args[i] = val_null();
    }
    for (i = 0; i < request->argc && i < 4u; ++i) {
        fake->saved_args[i] = request->args[i];
    }

    if (fake->reenter && fake->bridge != NULL) {
        ArRequest nested = *request;
        ArValue nested_out = val_int(9001);
        int nested_status;

        nested.seq = request->seq + 1u;
        nested_status = ar_dispatch(fake->bridge, &nested, &nested_out);
        fake->reentry_status = nested_status;
        fake->reentry_out_type = nested_out.type;
        fake->reentry_out_i = nested_out.i;
    }

    if (fake->write_output) {
        *out = fake->result;
    }
    return fake->status;
}

static ArBinding binding_of(const char *name, uint32_t kind,
                            uint32_t argc_min, uint32_t argc_max,
                            ArHost handler, void *user) {
    ArBinding binding;

    binding.name = span_of(name);
    binding.kind = kind;
    binding.argc_min = argc_min;
    binding.argc_max = argc_max;
    binding.handler = handler;
    binding.user = user;
    return binding;
}

static void setup_bindings(ArBinding bindings[6], FakeEngine *fake) {
    bindings[0] = binding_of("g", AR_GET, 0u, 0u, fake_call, fake);
    bindings[1] = binding_of("g", AR_SET, 1u, 1u, fake_call, fake);
    bindings[2] = binding_of("Wait", AR_INVOKE, 0u, 0u, fake_call, fake);
    bindings[3] = binding_of("WaitKey", AR_INVOKE, 1u, 1u, fake_call, fake);
    bindings[4] = binding_of("Echo", AR_INVOKE, 2u, 2u, fake_call, fake);
    bindings[5] = binding_of("mark", AR_MARKER, 0u, 0u, fake_call, fake);
}

static ArRequest make_request(const ArBridge *bridge, uint64_t seq,
                              uint32_t kind, const char *name, uint32_t argc,
                              const ArValue *args, uint32_t src) {
    ArRequest request;

    request.instance = bridge->instance;
    request.generation = bridge->generation;
    request.seq = seq;
    request.owner = bridge->owner;
    request.kind = kind;
    request.src = src;
    request.argc = argc;
    request.name = span_of(name);
    request.args = args;
    return request;
}

static int test_preflight(void) {
    int failures = 0;
    SyntheticProgram sp;
    ProgramOffsets off;
    ArProgram program = build_main_program(&sp, &off);
    FakeEngine fake;
    ArBinding bindings[6];
    ArBinding changed[6];
    ArBinding ambiguous[7];
    SyntheticProgram edge;
    ArProgram tiny;
    ArBinding one;
    ArBridge bridge;
    uint32_t name_off;

    fake_reset(&fake);
    setup_bindings(bindings, &fake);

    CHECK(ar_preflight(&program, bindings, 6u) == AR_DONE);
    CHECK(ar_preflight(&program, bindings, 5u) == AR_REFUSED);
    CHECK(ar_preflight(NULL, bindings, 6u) == AR_REFUSED);
    CHECK(ar_preflight(&program, NULL, 1u) == AR_REFUSED);

    memcpy(ambiguous, bindings, sizeof(bindings));
    ambiguous[6] = binding_of("Wait", AR_INVOKE, 0u, 0u, fake_call, &fake);
    CHECK(ar_preflight(&program, ambiguous, 7u) == AR_REFUSED);
    CHECK(ar_bridge_init(&bridge, ambiguous, 7u, 4u, 5u, 6u) == AR_DONE);

    memcpy(changed, bindings, sizeof(bindings));
    changed[4] = binding_of("Echo", AR_INVOKE, 0u, 1u, fake_call, &fake);
    CHECK(ar_preflight(&program, changed, 6u) == AR_REFUSED);

    memcpy(changed, bindings, sizeof(bindings));
    changed[0].handler = NULL;
    CHECK(ar_preflight(&program, changed, 6u) == AR_REFUSED);
    CHECK(ar_bridge_init(&bridge, changed, 6u, 4u, 5u, 6u) == AR_REFUSED);

    memcpy(changed, bindings, sizeof(bindings));
    changed[1].argc_min = 2u;
    CHECK(ar_preflight(&program, changed, 6u) == AR_REFUSED);

    memcpy(changed, bindings, sizeof(bindings));
    changed[1].argc_max = 33u;
    CHECK(ar_preflight(&program, changed, 6u) == AR_REFUSED);

    memcpy(changed, bindings, sizeof(bindings));
    changed[1].kind = 0u;
    CHECK(ar_preflight(&program, changed, 6u) == AR_REFUSED);

    memcpy(changed, bindings, sizeof(bindings));
    changed[1].name.p = NULL;
    changed[1].name.n = 1u;
    CHECK(ar_preflight(&program, changed, 6u) == AR_REFUSED);

    memset(&edge, 0, sizeof(edge));
    name_off = synth_string(&edge, "Wait");
    synth_emit(&edge, AR_CALL, name_off, 0u, 0u);
    tiny = synth_finish(&edge, 16u);
    one = binding_of("WaitKey", AR_INVOKE, 0u, 0u, fake_call, &fake);
    CHECK(ar_preflight(&tiny, &one, 1u) == AR_REFUSED);
    one.name = span_of("Wait");
    CHECK(ar_preflight(&tiny, &one, 1u) == AR_DONE);

    memset(&edge, 0, sizeof(edge));
    synth_emit(&edge, (uint32_t)AR_MARK + 1u, 0u, 0u, 0u);
    tiny = synth_finish(&edge, 16u);
    CHECK(ar_preflight(&tiny, NULL, 0u) == AR_REFUSED);

    memset(&edge, 0, sizeof(edge));
    name_off = synth_string(&edge, "g");
    synth_emit(&edge, AR_LOAD, name_off + 100u, 0u, 0u);
    tiny = synth_finish(&edge, 16u);
    CHECK(ar_preflight(&tiny, &bindings[0], 1u) == AR_REFUSED);

    memset(&edge, 0, sizeof(edge));
    name_off = synth_string(&edge, "g");
    synth_emit(&edge, AR_LOAD, name_off, 0u, 17u);
    tiny = synth_finish(&edge, 16u);
    CHECK(ar_preflight(&tiny, &bindings[0], 1u) == AR_REFUSED);

    memset(&edge, 0, sizeof(edge));
    name_off = synth_string(&edge, "g");
    synth_emit(&edge, AR_LOAD, name_off, 1u, 0u);
    tiny = synth_finish(&edge, 16u);
    CHECK(ar_preflight(&tiny, &bindings[0], 1u) == AR_REFUSED);

    memset(&edge, 0, sizeof(edge));
    name_off = synth_string(&edge, "Wait");
    synth_emit(&edge, AR_CALL, name_off, 33u, 0u);
    tiny = synth_finish(&edge, 16u);
    one = binding_of("Wait", AR_INVOKE, 0u, 32u, fake_call, &fake);
    CHECK(ar_preflight(&tiny, &one, 1u) == AR_REFUSED);

    memset(&edge, 0, sizeof(edge));
    name_off = synth_string(&edge, "g");
    synth_emit(&edge, AR_STORE, name_off, 1u, 0u);
    tiny = synth_finish(&edge, 16u);
    CHECK(ar_preflight(&tiny, &bindings[1], 1u) == AR_REFUSED);

    memset(&edge, 0, sizeof(edge));
    name_off = synth_string(&edge, "mark");
    synth_emit(&edge, AR_MARK, name_off, 1u, 0u);
    tiny = synth_finish(&edge, 16u);
    CHECK(ar_preflight(&tiny, &bindings[5], 1u) == AR_REFUSED);

    memset(&edge, 0, sizeof(edge));
    tiny = synth_finish(&edge, 0u);
    CHECK(ar_preflight(&tiny, NULL, 0u) == AR_DONE);

    return failures;
}

static int test_dispatch_basic(void) {
    int failures = 0;
    FakeEngine fake;
    ArBinding bindings[6];
    ArBridge bridge;
    ArValue out;
    ArValue args[2];
    ArRequest request;

    fake_reset(&fake);
    setup_bindings(bindings, &fake);
    CHECK(ar_bridge_init(NULL, bindings, 6u, 100u, 200u, 300u) == AR_REFUSED);
    CHECK(ar_bridge_init(&bridge, bindings, 6u, 100u, 200u, 300u) == AR_DONE);

    fake_reset(&fake);
    fake.write_output = 1;
    fake.result = val_int(77);
    out = val_int(-1);
    request = make_request(&bridge, 1u, AR_GET, "g", 0u, NULL, 0u);
    CHECK(ar_dispatch(&bridge, &request, NULL) == AR_REFUSED);
    CHECK(fake.calls == 0);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_DONE);
    CHECK(out.type == AR_INT && out.i == 77);
    CHECK(fake.calls == 1);
    CHECK(fake.last_kind == AR_GET && fake.last_argc == 0u);
    CHECK(fake.last_src == 0u && fake.last_owner == 300u);
    CHECK(fake.last_instance == 100u && fake.last_generation == 200u);
    CHECK(fake.last_seq == 1u);
    CHECK(fake.last_args_null == 1);
    CHECK(span_is(fake.last_name, "g"));

    fake_reset(&fake);
    fake.write_output = 1;
    fake.result.type = 99u;
    args[0] = val_int(5);
    out = val_int(-2);
    request = make_request(&bridge, 2u, AR_SET, "g", 1u, &args[0], 2u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_DONE);
    CHECK(fake.calls == 1 && fake.last_argc == 1u);
    CHECK(fake.last_args_null == 0);
    CHECK(fake.saved_args[0].type == AR_INT && fake.saved_args[0].i == 5);
    CHECK(out.type == AR_INT && out.i == -2);

    fake_reset(&fake);
    request = make_request(&bridge, 3u, AR_SET, "g", 1u, &args[0], 2u);
    CHECK(ar_dispatch(&bridge, &request, NULL) == AR_DONE);
    CHECK(fake.calls == 1);

    fake_reset(&fake);
    fake.write_output = 1;
    fake.result = val_str("ok");
    args[0] = val_int(7);
    args[1] = val_str("x");
    out = val_int(-9);
    request = make_request(&bridge, 4u, AR_INVOKE, "Echo", 2u, args, 8u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_DONE);
    CHECK(out.type == AR_STR && span_is(out.s, "ok"));
    CHECK(fake.calls == 1 && fake.last_argc == 2u);
    CHECK(fake.last_args_null == 0);
    CHECK(fake.saved_args[0].type == AR_INT && fake.saved_args[0].i == 7);
    CHECK(fake.saved_args[1].type == AR_STR);
    CHECK(span_is(fake.saved_args[1].s, "x"));

    fake_reset(&fake);
    fake.write_output = 1;
    fake.result = val_int(123);
    out = val_int(-4);
    request = make_request(&bridge, 12u, AR_MARKER, "mark", 0u, NULL, 12u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_DONE);
    CHECK(fake.calls == 1 && fake.last_kind == AR_MARKER);
    CHECK(fake.last_argc == 0u && fake.last_args_null == 1);
    CHECK(fake.last_src == 12u);
    CHECK(span_is(fake.last_name, "mark"));
    CHECK(out.type == AR_INT && out.i == -4);

    fake_reset(&fake);
    request = make_request(&bridge, 13u, AR_MARKER, "mark", 0u, NULL, 12u);
    CHECK(ar_dispatch(&bridge, &request, NULL) == AR_DONE);
    CHECK(fake.calls == 1);

    return failures;
}

static int test_dispatch_guards(void) {
    int failures = 0;
    FakeEngine fake;
    ArBinding bindings[6];
    ArBinding ambiguous[7];
    ArBridge bridge;
    ArBridge b2;
    ArBridge b3;
    ArRequest request;
    ArRequest bad;
    ArValue out;
    ArValue args[2];
    ArValue invalid[2];

    fake_reset(&fake);
    setup_bindings(bindings, &fake);
    CHECK(ar_bridge_init(&bridge, bindings, 6u, 100u, 200u, 300u) == AR_DONE);

    fake_reset(&fake);
    out = val_int(-1);
    request = make_request(&bridge, 5u, AR_GET, "g", 0u, NULL, 0u);
    CHECK(ar_dispatch(NULL, &request, &out) == AR_REFUSED);
    CHECK(ar_dispatch(&bridge, NULL, &out) == AR_REFUSED);
    CHECK(fake.calls == 0 && out.i == -1);

    args[0] = val_int(9);
    fake_reset(&fake);
    request = make_request(&bridge, 6u, AR_INVOKE, "Echo", 1u, &args[0], 8u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_REFUSED);
    CHECK(fake.calls == 0);

    request = make_request(&bridge, 7u, AR_INVOKE, "Echo", 2u, NULL, 8u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_REFUSED);
    CHECK(fake.calls == 0);

    request = make_request(&bridge, 8u, AR_INVOKE, "Echo", 33u, args, 8u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_REFUSED);
    CHECK(fake.calls == 0);

    invalid[0] = val_int(1);
    invalid[1] = val_int(2);
    invalid[1].type = 99u;
    request = make_request(&bridge, 9u, AR_INVOKE, "Echo", 2u, invalid, 8u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_REFUSED);
    CHECK(fake.calls == 0);

    invalid[1] = val_null();
    invalid[1].type = AR_STR;
    invalid[1].s.p = NULL;
    invalid[1].s.n = 5u;
    request = make_request(&bridge, 10u, AR_INVOKE, "Echo", 2u, invalid, 8u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_REFUSED);
    CHECK(fake.calls == 0);

    request = make_request(&bridge, 11u, AR_INVOKE, "WaitKey", 0u, NULL, 4u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_REFUSED);
    request = make_request(&bridge, 11u, AR_INVOKE, "Nope", 0u, NULL, 4u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_UNKNOWN);
    request = make_request(&bridge, 11u, AR_GET, "g", 1u, args, 0u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_REFUSED);
    request = make_request(&bridge, 11u, AR_SET, "g", 0u, NULL, 2u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_REFUSED);
    request = make_request(&bridge, 11u, AR_MARKER, "mark", 1u, args, 12u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_REFUSED);
    CHECK(fake.calls == 0 && out.i == -1);

    fake_reset(&fake);
    fake.write_output = 1;
    fake.result = val_int(55);
    CHECK(ar_bridge_init(&b2, bindings, 6u, 7u, 8u, 9u) == AR_DONE);
    out = val_int(-6);
    request = make_request(&b2, 1u, AR_GET, "g", 0u, NULL, 0u);

    bad = request;
    bad.instance = 99u;
    CHECK(ar_dispatch(&b2, &bad, &out) == AR_REFUSED);
    bad = request;
    bad.generation = 99u;
    CHECK(ar_dispatch(&b2, &bad, &out) == AR_REFUSED);
    bad = request;
    bad.owner = 99u;
    CHECK(ar_dispatch(&b2, &bad, &out) == AR_REFUSED);
    CHECK(fake.calls == 0 && out.i == -6);

    CHECK(ar_dispatch(&b2, &request, &out) == AR_DONE);
    CHECK(fake.calls == 1 && out.i == 55);

    fake_reset(&fake);
    fake.write_output = 1;
    fake.result = val_int(66);
    out = val_int(-7);
    CHECK(ar_dispatch(&b2, &request, &out) == AR_REFUSED);
    bad = request;
    bad.seq = 0u;
    CHECK(ar_dispatch(&b2, &bad, &out) == AR_REFUSED);
    CHECK(fake.calls == 0 && out.i == -7);
    request.seq = 2u;
    CHECK(ar_dispatch(&b2, &request, &out) == AR_DONE);
    CHECK(fake.calls == 1 && out.i == 66);

    fake_reset(&fake);
    CHECK(ar_bridge_init(&b3, bindings, 6u, 1u, 2u, 3u) == AR_DONE);
    fake.bridge = &b3;
    fake.reenter = 1;
    fake.write_output = 1;
    fake.result = val_int(88);
    out = val_int(-3);
    request = make_request(&b3, 1u, AR_GET, "g", 0u, NULL, 0u);
    CHECK(ar_dispatch(&b3, &request, &out) == AR_DONE);
    CHECK(out.i == 88 && fake.calls == 1);
    CHECK(fake.reentry_status == AR_REFUSED);
    CHECK(fake.reentry_out_type == AR_INT && fake.reentry_out_i == 9001);

    fake_reset(&fake);
    fake.write_output = 1;
    fake.result = val_int(89);
    request = make_request(&b3, 2u, AR_GET, "g", 0u, NULL, 0u);
    out = val_int(-3);
    CHECK(ar_dispatch(&b3, &request, &out) == AR_DONE);
    CHECK(out.i == 89 && fake.calls == 1);

    memcpy(ambiguous, bindings, sizeof(bindings));
    ambiguous[6] = binding_of("Wait", AR_INVOKE, 0u, 0u, fake_call, &fake);
    CHECK(ar_bridge_init(&b2, ambiguous, 7u, 1u, 2u, 3u) == AR_DONE);
    fake_reset(&fake);
    out = val_int(-8);
    request = make_request(&b2, 1u, AR_INVOKE, "Wait", 0u, NULL, 4u);
    CHECK(ar_dispatch(&b2, &request, &out) == AR_REFUSED);
    CHECK(fake.calls == 0 && out.i == -8);

    return failures;
}

static int test_dispatch_status(void) {
    int failures = 0;
    FakeEngine fake;
    ArBinding bindings[6];
    ArBridge bridge;
    ArRequest request;
    ArValue out;

    fake_reset(&fake);
    setup_bindings(bindings, &fake);
    CHECK(ar_bridge_init(&bridge, bindings, 6u, 11u, 22u, 33u) == AR_DONE);

    fake_reset(&fake);
    fake.status = AR_PENDING;
    fake.write_output = 1;
    fake.result = val_int(123);
    out = val_int(-5);
    request = make_request(&bridge, 1u, AR_GET, "g", 0u, NULL, 0u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_PENDING);
    CHECK(fake.calls == 1 && out.type == AR_INT && out.i == -5);

    fake_reset(&fake);
    fake.status = AR_REFUSED;
    fake.write_output = 1;
    fake.result = val_int(123);
    request.seq = 2u;
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_REFUSED);
    CHECK(fake.calls == 1 && out.i == -5);

    fake_reset(&fake);
    fake.status = AR_UNKNOWN;
    fake.write_output = 1;
    fake.result = val_int(123);
    request.seq = 3u;
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_UNKNOWN);
    CHECK(fake.calls == 1 && out.i == -5);

    fake_reset(&fake);
    fake.status = AR_SLICE;
    fake.write_output = 1;
    fake.result = val_int(123);
    request.seq = 4u;
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_FAULT);
    CHECK(fake.calls == 1 && out.i == -5);

    fake_reset(&fake);
    fake.write_output = 1;
    fake.result = val_int(1);
    fake.result.type = 123u;
    request.seq = 5u;
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_FAULT);
    CHECK(fake.calls == 1 && out.i == -5);

    fake_reset(&fake);
    fake.write_output = 1;
    fake.result = val_null();
    fake.result.type = AR_STR;
    fake.result.s.p = NULL;
    fake.result.s.n = 4u;
    request.seq = 6u;
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_FAULT);
    CHECK(fake.calls == 1 && out.i == -5);

    fake_reset(&fake);
    fake.write_output = 1;
    fake.result = val_null();
    request.seq = 7u;
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_DONE);
    CHECK(fake.calls == 1 && out.type == AR_NULL);

    fake_reset(&fake);
    CHECK(ar_bridge_init(&bridge, NULL, 0u, 11u, 22u, 33u) == AR_DONE);
    out = val_int(-8);
    request = make_request(&bridge, 1u, AR_GET, "g", 0u, NULL, 0u);
    CHECK(ar_dispatch(&bridge, &request, &out) == AR_UNKNOWN);
    CHECK(fake.calls == 0 && out.i == -8);

    return failures;
}

int main(void) {
    int failures = 0;

    failures += test_preflight();
    failures += test_dispatch_basic();
    failures += test_dispatch_guards();
    failures += test_dispatch_status();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("ar_bridge synthetic checks passed\n");
    return 0;
}
