#include "ar44.h"
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "fail %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

#define MAX_INS 512
#define MAX_POOL 4096
#define MAX_CODE (MAX_INS * 16)

typedef struct {
    uint8_t code[MAX_CODE];
    uint8_t pool[MAX_POOL];
    uint32_t count;
    uint32_t pool_bytes;
    ArProgram prog;
} TestProg;

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void tp_init(TestProg *t, uint32_t len) {
    memset(t, 0, sizeof(*t));
    t->prog.code = t->code;
    t->prog.pool = t->pool;
    t->prog.len = len;
    t->prog.encoding = 936;
}

static void tp_sync(TestProg *t) {
    t->prog.code = t->code;
    t->prog.pool = t->pool;
    t->prog.count = t->count;
    t->prog.bytes = t->pool_bytes;
}

static uint32_t emit(TestProg *t, uint32_t op, uint32_t a, uint32_t b,
                     uint32_t src) {
    uint32_t pc = t->count++;
    uint8_t *p = t->code + (size_t)pc * 16u;
    put32(p, op);
    put32(p + 4, a);
    put32(p + 8, b);
    put32(p + 12, src);
    return pc;
}

static uint32_t emit_const(TestProg *t, int64_t v, uint32_t src) {
    uint64_t u = (uint64_t)v;
    return emit(t, AR_CONST, (uint32_t)u, (uint32_t)(u >> 32), src);
}

static uint32_t pool_addn(TestProg *t, const void *data, uint32_t n) {
    uint32_t off = t->pool_bytes;
    put32(t->pool + off, n);
    if (n != 0) memcpy(t->pool + off + 4u, data, n);
    t->pool_bytes = off + 4u + n;
    return off;
}

static uint32_t pool_add(TestProg *t, const char *s) {
    return pool_addn(t, s, (uint32_t)strlen(s));
}

static ArValue val_null(void) {
    ArValue v;
    v.type = AR_NULL;
    v.i = 0;
    v.s.p = NULL;
    v.s.n = 0;
    return v;
}

static ArValue val_int(int64_t x) {
    ArValue v = val_null();
    v.type = AR_INT;
    v.i = x;
    return v;
}

static ArValue val_obj(int64_t handle) {
    ArValue v = val_null();
    v.type = AR_OBJ;
    v.i = handle;
    return v;
}

#define REC_MAX 32
#define REQ_ARGS 32
#define REQ_NAME 64

typedef struct {
    ArVm *vm;
    int calls;
    int rc;
    int auto_sum;
    int leave_out;
    int reenter;
    int re_run_rc;
    int re_ack_rc;
    ArValue ret;
    uint64_t seq[REC_MAX];
    uint64_t instance[REC_MAX];
    uint64_t generation[REC_MAX];
    uint32_t owner[REC_MAX];
    uint32_t kind[REC_MAX];
    uint32_t src[REC_MAX];
    uint32_t argc[REC_MAX];
    int args_null[REC_MAX];
    char name[REC_MAX][REQ_NAME];
    uint32_t name_len[REC_MAX];
    ArValue args[REC_MAX][REQ_ARGS];
} HostEnv;

static int host_cb(void *ctx, const ArRequest *req, ArValue *out) {
    HostEnv *h = (HostEnv *)ctx;
    int i = h->calls;

    if (i < REC_MAX) {
        uint32_t n = req->name.n;
        uint32_t c = n < (REQ_NAME - 1u) ? n : (REQ_NAME - 1u);
        uint32_t j;

        h->seq[i] = req->seq;
        h->instance[i] = req->instance;
        h->generation[i] = req->generation;
        h->owner[i] = req->owner;
        h->kind[i] = req->kind;
        h->src[i] = req->src;
        h->argc[i] = req->argc;
        h->args_null[i] = (req->args == NULL);
        h->name_len[i] = n;
        if (c != 0 && req->name.p != NULL)
            memcpy(h->name[i], req->name.p, c);
        h->name[i][c] = '\0';
        if (req->args != NULL) {
            for (j = 0; j < req->argc && j < (uint32_t)REQ_ARGS; ++j)
                h->args[i][j] = req->args[j];
        }
    }
    h->calls++;

    if (h->reenter && h->vm != NULL) {
        ArValue nv = val_null();
        h->re_run_rc = ar_run(h->vm, req->owner, 10);
        h->re_ack_rc = ar_ack(h->vm, req->owner, req->instance,
                              req->generation, req->seq, AR_DONE, nv);
        h->reenter = 0;
    }

    if (h->rc != AR_DONE) return h->rc;
    if (h->leave_out) return AR_DONE;
    if (h->auto_sum && req->kind == AR_INVOKE) {
        int64_t sum = 0;
        uint32_t j;
        for (j = 0; j < req->argc; ++j) {
            if (req->args != NULL && req->args[j].type == AR_INT)
                sum += req->args[j].i;
        }
        *out = val_int(sum);
        return AR_DONE;
    }
    *out = h->ret;
    return AR_DONE;
}

static int setup_host(TestProg *t, HostEnv *h, ArVm *vm, uint32_t owner) {
    tp_sync(t);
    memset(h, 0, sizeof(*h));
    h->rc = AR_DONE;
    h->ret = val_null();
    if (ar_init(vm, &t->prog, host_cb, h, 100, 200, owner) != AR_DONE)
        return 0;
    h->vm = vm;
    return 1;
}

static int pure_fault(TestProg *t) {
    ArVm vm;
    tp_sync(t);
    if (ar_init(&vm, &t->prog, NULL, NULL, 1, 1, 7) != AR_DONE) return 1;
    if (ar_run(&vm, 7, 10000) != AR_FAULT) return 1;
    if (vm.status != AR_FAULT) return 1;
    return 0;
}

static int test_arithmetic_budget(void) {
    TestProg t;
    ArVm vm;

    tp_init(&t, 100);
    emit_const(&t, 10, 0);
    emit_const(&t, 3, 0);
    emit(&t, AR_ADD, 0, 0, 0);
    emit_const(&t, 2, 0);
    emit(&t, AR_MUL, 0, 0, 0);
    emit_const(&t, 5, 0);
    emit(&t, AR_SUB, 0, 0, 0);
    emit_const(&t, 7, 0);
    emit(&t, AR_DIV, 0, 0, 0);
    emit_const(&t, 5, 0);
    emit(&t, AR_MOD, 0, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    tp_sync(&t);

    CHECK(ar_init(NULL, &t.prog, NULL, NULL, 0, 0, 0) == AR_FAULT);
    CHECK(ar_init(&vm, NULL, NULL, NULL, 0, 0, 0) == AR_FAULT);
    CHECK(ar_init(&vm, &t.prog, NULL, NULL, 1, 2, 7) == AR_DONE);
    CHECK(vm.status == AR_SLICE);
    CHECK(vm.pc == 0 && vm.sp == 0 && vm.depth == 0);
    CHECK(vm.seq == 0 && vm.steps == 0 && vm.busy == 0);
    CHECK(vm.frames[0].base == 0);
    CHECK(vm.frames[0].locals[0].type == AR_NULL);

    CHECK(ar_run(&vm, 7, 0) == AR_SLICE);
    CHECK(vm.steps == 0);
    CHECK(ar_run(&vm, 7, 11) == AR_SLICE);
    CHECK(vm.status == AR_SLICE);
    CHECK(vm.pc == 11 && vm.sp == 1 && vm.steps == 11);
    CHECK(vm.stack[0].type == AR_INT && vm.stack[0].i == 3);

    CHECK(ar_run(&vm, 7, 2) == AR_DONE);
    CHECK(vm.status == AR_DONE && vm.sp == 0 && vm.steps == 13);
    CHECK(ar_run(&vm, 7, 5) == AR_DONE);
    CHECK(vm.steps == 13);
    return 0;
}

static int test_truth_compare_strings(void) {
    TestProg t;
    ArVm vm;
    uint32_t x;
    uint32_t y;
    uint32_t e;

    tp_init(&t, 100);
    x = pool_add(&t, "x");
    y = pool_add(&t, "y");
    e = pool_add(&t, "");

    emit(&t, AR_LOCAL, 0, 0, 0);
    emit(&t, AR_NOT, 0, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_STRING, x, 0, 0);
    emit(&t, AR_NOT, 0, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_STRING, x, 0, 0);
    emit(&t, AR_STRING, x, 0, 0);
    emit(&t, AR_EQ, 0, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_STRING, x, 0, 0);
    emit(&t, AR_STRING, y, 0, 0);
    emit(&t, AR_NE, 0, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit_const(&t, 7, 0);
    emit_const(&t, 7, 0);
    emit(&t, AR_LE, 0, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit_const(&t, 7, 0);
    emit_const(&t, 8, 0);
    emit(&t, AR_GT, 0, 0, 0);
    emit_const(&t, -5, 0);
    emit(&t, AR_BOOL, 0, 0, 0);
    emit(&t, AR_ADD, 0, 0, 0);
    emit(&t, AR_STRING, e, 0, 0);
    emit(&t, AR_BOOL, 0, 0, 0);
    emit(&t, AR_ADD, 0, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    tp_sync(&t);

    CHECK(ar_init(&vm, &t.prog, NULL, NULL, 1, 1, 7) == AR_DONE);
    CHECK(ar_run(&vm, 7, 27) == AR_SLICE);
    CHECK(vm.pc == 27 && vm.sp == 1);
    CHECK(vm.stack[0].type == AR_INT && vm.stack[0].i == 1);
    CHECK(ar_run(&vm, 7, 2) == AR_DONE);
    CHECK(vm.status == AR_DONE && vm.sp == 0);
    return 0;
}

static int test_frames_locals(void) {
    TestProg t;
    ArVm vm;

    tp_init(&t, 100);
    emit_const(&t, 7, 0);
    emit(&t, AR_SETLOCAL, 3, 0, 0);
    emit_const(&t, 10, 0);
    emit_const(&t, 20, 0);
    emit(&t, AR_FUNC, 9, 2, 0);
    emit(&t, AR_LOCAL, 3, 0, 0);
    emit(&t, AR_ADD, 0, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    emit(&t, AR_LOCAL, 0, 0, 0);
    emit(&t, AR_LOCAL, 1, 0, 0);
    emit(&t, AR_ADD, 0, 0, 0);
    emit(&t, AR_RET, 0, 0, 0);
    tp_sync(&t);

    CHECK(ar_init(&vm, &t.prog, NULL, NULL, 1, 1, 7) == AR_DONE);
    CHECK(ar_run(&vm, 7, 11) == AR_SLICE);
    CHECK(vm.pc == 7 && vm.sp == 1 && vm.depth == 0);
    CHECK(vm.stack[0].type == AR_INT && vm.stack[0].i == 37);
    CHECK(vm.frames[0].locals[3].type == AR_INT &&
          vm.frames[0].locals[3].i == 7);
    CHECK(ar_run(&vm, 7, 2) == AR_DONE);
    CHECK(vm.status == AR_DONE && vm.sp == 0);
    return 0;
}

static int test_depth_limit(void) {
    TestProg t;
    ArVm vm;

    tp_init(&t, 100);
    emit_const(&t, 0, 0);
    emit(&t, AR_FUNC, 3, 1, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    emit(&t, AR_LOCAL, 0, 0, 0);
    emit(&t, AR_FUNC, 3, 1, 0);
    emit(&t, AR_RET, 0, 0, 0);
    tp_sync(&t);

    CHECK(ar_init(&vm, &t.prog, NULL, NULL, 1, 1, 7) == AR_DONE);
    CHECK(ar_run(&vm, 7, 1000) == AR_FAULT);
    CHECK(vm.status == AR_FAULT);
    CHECK(vm.depth == (uint32_t)AR_FRAMES);
    return 0;
}

static int test_host_immediate(void) {
    TestProg t;
    HostEnv h;
    ArVm vm;
    uint32_t ox;
    uint32_t om;
    uint32_t osum;
    uint32_t of;
    uint32_t oo;

    tp_init(&t, 4096);
    ox = pool_add(&t, "x");
    om = pool_add(&t, "m");
    osum = pool_add(&t, "sum");
    emit(&t, AR_CONST, 11, 0, 10);
    emit(&t, AR_STORE, ox, 0, 11);
    emit(&t, AR_LOAD, ox, 0, 12);
    emit_const(&t, 7, 13);
    emit_const(&t, 8, 14);
    emit(&t, AR_CALL, osum, 2, 15);
    emit(&t, AR_ADD, 0, 0, 16);
    emit(&t, AR_MARK, om, 0, 17);
    emit(&t, AR_DROP, 0, 0, 18);
    emit(&t, AR_HALT, 0, 0, 19);
    CHECK(setup_host(&t, &h, &vm, 7));
    h.ret = val_int(41);
    h.auto_sum = 1;

    CHECK(ar_run(&vm, 7, 100) == AR_DONE);
    CHECK(vm.status == AR_DONE && vm.sp == 0 && vm.steps == 10);
    CHECK(vm.seq == 4 && h.calls == 4);

    CHECK(h.kind[0] == AR_SET && h.seq[0] == 1 && h.src[0] == 11);
    CHECK(h.argc[0] == 1 && !h.args_null[0] && h.args[0][0].i == 11);
    CHECK(h.name_len[0] == 1 && strcmp(h.name[0], "x") == 0);
    CHECK(h.owner[0] == 7 && h.instance[0] == 100 && h.generation[0] == 200);

    CHECK(h.kind[1] == AR_GET && h.seq[1] == 2 && h.src[1] == 12);
    CHECK(h.argc[1] == 0 && h.args_null[1]);
    CHECK(h.name_len[1] == 1 && strcmp(h.name[1], "x") == 0);

    CHECK(h.kind[2] == AR_INVOKE && h.seq[2] == 3 && h.src[2] == 15);
    CHECK(h.argc[2] == 2 && !h.args_null[2]);
    CHECK(h.args[2][0].i == 7 && h.args[2][1].i == 8);
    CHECK(h.name_len[2] == 3 && strcmp(h.name[2], "sum") == 0);

    CHECK(h.kind[3] == AR_MARKER && h.seq[3] == 4 && h.src[3] == 17);
    CHECK(h.argc[3] == 0 && h.args_null[3]);
    CHECK(h.name_len[3] == 1 && strcmp(h.name[3], "m") == 0);

    tp_init(&t, 100);
    of = pool_add(&t, "f");
    emit(&t, AR_CALL, of, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    CHECK(setup_host(&t, &h, &vm, 7));
    h.leave_out = 1;
    CHECK(ar_run(&vm, 7, 1) == AR_SLICE);
    CHECK(vm.pc == 1 && vm.sp == 1 && vm.stack[0].type == AR_NULL);
    CHECK(h.calls == 1 && h.kind[0] == AR_INVOKE && h.argc[0] == 0);
    CHECK(h.args_null[0]);
    CHECK(ar_run(&vm, 7, 2) == AR_DONE);

    tp_init(&t, 100);
    oo = pool_add(&t, "o");
    emit(&t, AR_LOAD, oo, 0, 0);
    emit(&t, AR_BOOL, 0, 0, 0);
    emit(&t, AR_LOAD, oo, 0, 0);
    emit(&t, AR_LOAD, oo, 0, 0);
    emit(&t, AR_EQ, 0, 0, 0);
    emit(&t, AR_ADD, 0, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    CHECK(setup_host(&t, &h, &vm, 7));
    h.ret = val_obj(5);
    CHECK(ar_run(&vm, 7, 6) == AR_SLICE);
    CHECK(vm.sp == 1 && vm.stack[0].type == AR_INT);
    CHECK(vm.stack[0].i == 2);
    CHECK(h.calls == 3 && h.seq[2] == 3);
    CHECK(ar_run(&vm, 7, 2) == AR_DONE);
    return 0;
}

static int test_pending_ack_flow(void) {
    TestProg t;
    HostEnv h;
    ArVm vm;
    uint32_t ox;

    tp_init(&t, 100);
    ox = pool_add(&t, "x");
    emit(&t, AR_LOAD, ox, 0, 0);
    emit_const(&t, 5, 0);
    emit(&t, AR_ADD, 0, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    CHECK(setup_host(&t, &h, &vm, 7));
    h.rc = AR_PENDING;

    CHECK(ar_run(&vm, 7, 100) == AR_PENDING);
    CHECK(vm.status == AR_PENDING && vm.pc == 0 && vm.sp == 0);
    CHECK(vm.steps == 1 && vm.seq == 1);
    CHECK(vm.pending_kind == AR_GET && vm.pending_argc == 0);
    CHECK(h.calls == 1 && h.seq[0] == 1 && h.kind[0] == AR_GET);
    CHECK(h.argc[0] == 0 && h.args_null[0]);
    CHECK(h.name_len[0] == 1 && strcmp(h.name[0], "x") == 0);

    CHECK(ar_run(&vm, 7, 100) == AR_PENDING);
    CHECK(vm.steps == 1 && h.calls == 1 && vm.pc == 0 && vm.sp == 0);

    CHECK(ar_ack(&vm, 8, 100, 200, 1, AR_DONE, val_int(37)) == AR_REFUSED);
    CHECK(vm.status == AR_PENDING && vm.pc == 0 && vm.sp == 0);
    CHECK(ar_ack(&vm, 7, 101, 200, 1, AR_DONE, val_int(37)) == AR_STALE);
    CHECK(ar_ack(&vm, 7, 100, 201, 1, AR_DONE, val_int(37)) == AR_STALE);
    CHECK(ar_ack(&vm, 7, 100, 200, 2, AR_DONE, val_int(37)) == AR_STALE);
    CHECK(vm.status == AR_PENDING && vm.pc == 0 && vm.sp == 0);

    CHECK(ar_ack(&vm, 7, 100, 200, 1, AR_DONE, val_int(37)) == AR_DONE);
    CHECK(vm.status == AR_SLICE && vm.pc == 1 && vm.sp == 1);
    CHECK(vm.stack[0].type == AR_INT && vm.stack[0].i == 37);
    CHECK(vm.pending_kind == 0 && vm.pending_argc == 0);
    CHECK(vm.steps == 1 && h.calls == 1);

    CHECK(ar_ack(&vm, 7, 100, 200, 1, AR_DONE, val_int(99)) == AR_STALE);
    CHECK(vm.pc == 1 && vm.sp == 1 && vm.stack[0].i == 37);

    CHECK(ar_run(&vm, 7, 100) == AR_DONE);
    CHECK(vm.status == AR_DONE && vm.sp == 0 && vm.steps == 5);
    CHECK(h.calls == 1 && vm.seq == 1);
    return 0;
}

static int test_pending_refused_unknown(void) {
    TestProg t;
    HostEnv h;
    ArVm vm;
    uint32_t ox;

    tp_init(&t, 100);
    ox = pool_add(&t, "x");
    emit(&t, AR_LOAD, ox, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    CHECK(setup_host(&t, &h, &vm, 7));
    h.rc = AR_PENDING;
    CHECK(ar_run(&vm, 7, 100) == AR_PENDING);
    CHECK(ar_ack(&vm, 7, 100, 200, 1, AR_REFUSED, val_int(999)) == AR_REFUSED);
    CHECK(vm.status == AR_REFUSED && vm.pc == 0 && vm.sp == 0);
    CHECK(vm.pending_kind == 0 && vm.pending_argc == 0);
    CHECK(h.calls == 1);
    CHECK(ar_ack(&vm, 7, 100, 200, 1, AR_DONE, val_int(1)) == AR_STALE);

    h.rc = AR_DONE;
    h.ret = val_int(9);
    CHECK(ar_run(&vm, 7, 100) == AR_DONE);
    CHECK(vm.status == AR_DONE && vm.sp == 0 && vm.steps == 4);
    CHECK(vm.seq == 2 && h.calls == 2 && h.seq[1] == 2);

    tp_init(&t, 100);
    ox = pool_add(&t, "x");
    emit(&t, AR_LOAD, ox, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    CHECK(setup_host(&t, &h, &vm, 7));
    h.rc = AR_PENDING;
    CHECK(ar_run(&vm, 7, 100) == AR_PENDING);
    CHECK(ar_ack(&vm, 7, 100, 200, 1, AR_UNKNOWN, val_null()) == AR_UNKNOWN);
    CHECK(vm.status == AR_UNKNOWN && vm.pc == 0 && vm.sp == 0);
    CHECK(vm.pending_kind == 0 && vm.pending_argc == 0 && h.calls == 1);
    CHECK(ar_run(&vm, 7, 100) == AR_UNKNOWN);
    CHECK(vm.steps == 1 && vm.pc == 0 && h.calls == 1);
    CHECK(ar_ack(&vm, 7, 100, 200, 1, AR_DONE, val_null()) == AR_STALE);

    tp_init(&t, 100);
    ox = pool_add(&t, "x");
    emit(&t, AR_LOAD, ox, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    CHECK(setup_host(&t, &h, &vm, 7));
    h.rc = AR_PENDING;
    CHECK(ar_run(&vm, 7, 100) == AR_PENDING);
    CHECK(ar_ack(&vm, 7, 100, 200, 1, 77, val_null()) == AR_UNKNOWN);
    CHECK(vm.status == AR_UNKNOWN && vm.pc == 0 && h.calls == 1);
    CHECK(ar_run(&vm, 7, 100) == AR_UNKNOWN && h.calls == 1);
    return 0;
}

static int test_immediate_refused_unknown_reentry(void) {
    TestProg t;
    HostEnv h;
    ArVm vm;
    uint32_t ox;

    tp_init(&t, 100);
    ox = pool_add(&t, "x");
    emit(&t, AR_LOAD, ox, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    CHECK(setup_host(&t, &h, &vm, 7));
    h.rc = AR_REFUSED;
    CHECK(ar_run(&vm, 7, 100) == AR_REFUSED);
    CHECK(vm.status == AR_REFUSED && vm.pc == 0 && vm.sp == 0);
    CHECK(vm.steps == 1 && vm.seq == 1 && h.calls == 1);

    h.rc = AR_DONE;
    h.ret = val_int(5);
    CHECK(ar_run(&vm, 7, 100) == AR_DONE);
    CHECK(vm.status == AR_DONE && vm.sp == 0 && vm.steps == 4);
    CHECK(vm.seq == 2 && h.calls == 2 && h.seq[1] == 2);

    tp_init(&t, 100);
    ox = pool_add(&t, "x");
    emit(&t, AR_LOAD, ox, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    CHECK(setup_host(&t, &h, &vm, 7));
    h.rc = 123;
    CHECK(ar_run(&vm, 7, 100) == AR_UNKNOWN);
    CHECK(vm.status == AR_UNKNOWN && vm.pc == 0 && vm.sp == 0);
    CHECK(vm.steps == 1 && vm.seq == 1 && h.calls == 1);
    CHECK(ar_run(&vm, 7, 100) == AR_UNKNOWN);
    CHECK(vm.steps == 1 && vm.pc == 0 && vm.sp == 0 && h.calls == 1);
    CHECK(ar_ack(&vm, 7, 100, 200, 1, AR_DONE, val_null()) == AR_STALE);

    tp_init(&t, 100);
    ox = pool_add(&t, "x");
    emit(&t, AR_LOAD, ox, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    CHECK(setup_host(&t, &h, &vm, 7));
    h.rc = AR_DONE;
    h.ret = val_int(4);
    h.reenter = 1;
    CHECK(ar_run(&vm, 8, 100) == AR_REFUSED);
    CHECK(vm.status == AR_SLICE && vm.steps == 0 && h.calls == 0);
    CHECK(ar_run(&vm, 7, 100) == AR_DONE);
    CHECK(h.re_run_rc == AR_REFUSED && h.re_ack_rc == AR_REFUSED);
    CHECK(vm.status == AR_DONE && vm.steps == 3 && vm.sp == 0);
    CHECK(h.calls == 1 && vm.seq == 1);
    return 0;
}

static int test_faults(void) {
    TestProg t;
    uint32_t off;
    uint32_t i;

    tp_init(&t, 100);
    emit(&t, AR_DROP, 0, 0, 7);
    tp_sync(&t);
    {
        ArVm vm;
        CHECK(ar_init(&vm, &t.prog, NULL, NULL, 1, 1, 7) == AR_DONE);
        CHECK(ar_run(&vm, 7, 10) == AR_FAULT);
        CHECK(vm.status == AR_FAULT && vm.fault_src == 7);
    }

    tp_init(&t, 100);
    emit(&t, 99, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit(&t, AR_DROP, 1, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit(&t, AR_JMP, 5, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit(&t, AR_STRING, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    off = pool_add(&t, "x");
    emit_const(&t, 1, 0);
    emit(&t, AR_STRING, off, 0, 0);
    emit(&t, AR_ADD, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    off = pool_add(&t, "x");
    emit_const(&t, 1, 0);
    emit(&t, AR_STRING, off, 0, 0);
    emit(&t, AR_EQ, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit_const(&t, INT64_MAX, 0);
    emit_const(&t, 1, 0);
    emit(&t, AR_ADD, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit_const(&t, INT64_MIN, 0);
    emit_const(&t, 1, 0);
    emit(&t, AR_SUB, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit_const(&t, INT64_MAX, 0);
    emit_const(&t, 2, 0);
    emit(&t, AR_MUL, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit_const(&t, 1, 0);
    emit_const(&t, 0, 0);
    emit(&t, AR_DIV, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit_const(&t, INT64_MIN, 0);
    emit_const(&t, -1, 0);
    emit(&t, AR_DIV, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit_const(&t, INT64_MIN, 0);
    emit_const(&t, -1, 0);
    emit(&t, AR_MOD, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit_const(&t, INT64_MIN, 0);
    emit(&t, AR_NEG, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit_const(&t, 1, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit(&t, AR_RET, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit(&t, AR_FUNC, 3, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    emit(&t, AR_RET, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit_const(&t, 5, 0);
    emit(&t, AR_FUNC, 4, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    emit(&t, AR_DROP, 0, 0, 0);
    emit(&t, AR_RET, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit(&t, AR_FUNC, 4, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    emit(&t, AR_HALT, 0, 0, 0);
    emit_const(&t, 1, 0);
    emit_const(&t, 2, 0);
    emit(&t, AR_RET, 0, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit(&t, AR_LOCAL, 32, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 100);
    emit(&t, AR_FUNC, 5, 0, 0);
    CHECK(pure_fault(&t) == 0);

    tp_init(&t, 4096);
    for (i = 0; i < (uint32_t)AR_STACK + 1u; ++i)
        emit_const(&t, (int64_t)i, 0);
    CHECK(pure_fault(&t) == 0);
    return 0;
}

int main(void) {
    int (*tests[])(void) = {
        test_arithmetic_budget,
        test_truth_compare_strings,
        test_frames_locals,
        test_depth_limit,
        test_host_immediate,
        test_pending_ack_flow,
        test_pending_refused_unknown,
        test_immediate_refused_unknown_reentry,
        test_faults
    };
    size_t i;
    int failed = 0;

    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i) {
        if (tests[i]() != 0) {
            fprintf(stderr, "test %zu failed\n", i);
            failed = 1;
        }
    }
    if (!failed) puts("ok");
    return failed ? 1 : 0;
}
