#include "ar44.h"
#include <limits.h>
#include <stdint.h>
#include <string.h>

static ArValue mk_null(void) {
    ArValue v;
    v.type = AR_NULL;
    v.i = 0;
    v.s.p = NULL;
    v.s.n = 0;
    return v;
}

static ArValue mk_int(int64_t x) {
    ArValue v = mk_null();
    v.type = AR_INT;
    v.i = x;
    return v;
}

static int value_ok(const ArValue *v) {
    switch (v->type) {
        case AR_NULL:
        case AR_INT:
            return 1;
        case AR_STR:
            return v->s.n == 0 || v->s.p != NULL;
        case AR_OBJ:
            return 1;
        default:
            return 0;
    }
}

static int truthy(const ArValue *v) {
    switch (v->type) {
        case AR_NULL: return 0;
        case AR_INT: return v->i != 0;
        case AR_STR:
            if (!value_ok(v)) return -1;
            return v->s.n != 0 && !(v->s.n == 1 && v->s.p[0] == 48) &&
                !(v->s.n == 5 && (!memcmp(v->s.p,"false",5) || !memcmp(v->s.p,"FALSE",5)));
        case AR_OBJ: return v->i != 0;
        default: return -1;
    }
}

/* ar_open verified the exact pool entry starts before this image was mounted. */
static int pool_span(const ArVm *vm, uint32_t off, ArSpan *out) {
    *out = ar_span(&vm->prog, off);
    return out->p != NULL;
}

static int vm_fault(ArVm *vm, uint32_t src) {
    vm->status = AR_FAULT;
    vm->fault_src = src;
    return AR_FAULT;
}

static int add_i64(int64_t a, int64_t b, int64_t *out) {
    if ((b > 0 && a > INT64_MAX - b) ||
        (b < 0 && a < INT64_MIN - b)) return 0;
    *out = a + b;
    return 1;
}

static int sub_i64(int64_t a, int64_t b, int64_t *out) {
    if ((b < 0 && a > INT64_MAX + b) ||
        (b > 0 && a < INT64_MIN + b)) return 0;
    *out = a - b;
    return 1;
}

static uint64_t abs_u64(int64_t x) {
    if (x >= 0) return (uint64_t)x;
    return (uint64_t)(-(x + 1)) + 1u;
}

static int mul_i64(int64_t a, int64_t b, int64_t *out) {
    int neg = (a < 0) != (b < 0);
    uint64_t ua = abs_u64(a);
    uint64_t ub = abs_u64(b);
    uint64_t limit = neg ? ((uint64_t)INT64_MAX + 1u) : (uint64_t)INT64_MAX;
    uint64_t prod;

    if (ua != 0 && ub > limit / ua) return 0;
    prod = ua * ub;
    if (!neg) {
        *out = (int64_t)prod;
    } else if (prod == (uint64_t)INT64_MAX + 1u) {
        *out = INT64_MIN;
    } else {
        *out = -(int64_t)prod;
    }
    return 1;
}

static int apply_host_done(ArVm *vm, uint32_t kind, uint32_t argc,
                           const ArValue *val, uint32_t cur, uint32_t src) {
    uint32_t base;

    if (vm->depth > (uint32_t)AR_FRAMES || vm->sp > (uint32_t)AR_STACK ||
        vm->frames[vm->depth].base > vm->sp) {
        return vm_fault(vm, src);
    }
    if (cur >= vm->prog.count) return vm_fault(vm, src);
    base = vm->frames[vm->depth].base;

    switch (kind) {
        case AR_GET:
            if (argc != 0 || !value_ok(val) || vm->sp >= (uint32_t)AR_STACK)
                return vm_fault(vm, src);
            vm->stack[vm->sp++] = *val;
            break;
        case AR_SET:
            if (argc != 1 || vm->sp - base < 1u) return vm_fault(vm, src);
            vm->sp--;
            break;
        case AR_INVOKE:
            if (argc > (uint32_t)AR_LOCALS || !value_ok(val) ||
                vm->sp - base < argc) return vm_fault(vm, src);
            if (argc == 0 && vm->sp >= (uint32_t)AR_STACK)
                return vm_fault(vm, src);
            base = vm->sp - argc;
            vm->stack[base] = *val;
            vm->sp = base + 1u;
            break;
        case AR_MARKER:
            if (argc != 0) return vm_fault(vm, src);
            break;
        default:
            return vm_fault(vm, src);
    }
    vm->pc = cur + 1u;
    vm->status = AR_SLICE;
    return AR_SLICE;
}

static int host_call(ArVm *vm, ArInst ins, uint32_t kind, ArSpan name,
                     uint32_t argc, const ArValue *args) {
    ArValue out = mk_null();
    ArRequest req;
    uint64_t next_seq;
    int rc;

    if (vm->host == NULL) return vm_fault(vm, ins.src);
    if (vm->seq == UINT64_MAX) return vm_fault(vm, ins.src);
    next_seq = vm->seq + 1u;
    vm->seq = next_seq;

    req.instance = vm->instance;
    req.generation = vm->generation;
    req.seq = next_seq;
    req.owner = vm->owner;
    req.kind = kind;
    req.src = ins.src;
    req.argc = argc;
    req.name = name;
    req.args = args;

    vm->fault_src = ins.src;
    rc = vm->host(vm->ctx, &req, &out);
    if (rc == AR_PENDING) {
        vm->status = AR_PENDING;
        vm->pending_kind = kind;
        vm->pending_argc = argc;
        return AR_PENDING;
    }
    if (rc == AR_REFUSED) {
        vm->status = AR_REFUSED;
        return AR_REFUSED;
    }
    if (rc != AR_DONE) {
        vm->status = AR_UNKNOWN;
        return AR_UNKNOWN;
    }
    return apply_host_done(vm, kind, argc, &out, vm->pc, ins.src);
}

static int exec_one(ArVm *vm, ArInst ins) {
    uint32_t cur;
    uint32_t base;

    if (ins.src > vm->prog.len) return vm_fault(vm, vm->prog.len);
    if (ins.op > (uint32_t)AR_MARK) return vm_fault(vm, ins.src);
    if (vm->depth > (uint32_t)AR_FRAMES || vm->sp > (uint32_t)AR_STACK ||
        vm->frames[vm->depth].base > vm->sp) {
        return vm_fault(vm, ins.src);
    }
    cur = vm->pc;
    base = vm->frames[vm->depth].base;

    switch (ins.op) {
        case AR_HALT:
            if (ins.a != 0 || ins.b != 0) return vm_fault(vm, ins.src);
            if (vm->depth != 0 || vm->sp != 0) return vm_fault(vm, ins.src);
            vm->status = AR_DONE;
            return AR_DONE;

        case AR_CONST: {
            uint64_t u = ((uint64_t)ins.b << 32) | (uint64_t)ins.a;
            int64_t x = (u <= (uint64_t)INT64_MAX)
                            ? (int64_t)u
                            : -(int64_t)(~u) - 1;
            if (vm->sp >= (uint32_t)AR_STACK) return vm_fault(vm, ins.src);
            vm->stack[vm->sp++] = mk_int(x);
            vm->pc = cur + 1u;
            return AR_SLICE;
        }

        case AR_STRING: {
            ArSpan s;
            ArValue v;
            if (ins.b != 0 || !pool_span(vm, ins.a, &s))
                return vm_fault(vm, ins.src);
            if (vm->sp >= (uint32_t)AR_STACK) return vm_fault(vm, ins.src);
            v = mk_null();
            v.type = AR_STR;
            v.s = s;
            vm->stack[vm->sp++] = v;
            vm->pc = cur + 1u;
            return AR_SLICE;
        }

        case AR_LOAD: {
            ArSpan name;
            if (ins.b != 0 || !pool_span(vm, ins.a, &name))
                return vm_fault(vm, ins.src);
            if (vm->sp >= (uint32_t)AR_STACK) return vm_fault(vm, ins.src);
            return host_call(vm, ins, AR_GET, name, 0, NULL);
        }

        case AR_STORE: {
            ArSpan name;
            if (ins.b != 0 || !pool_span(vm, ins.a, &name))
                return vm_fault(vm, ins.src);
            if (vm->sp - base < 1u) return vm_fault(vm, ins.src);
            return host_call(vm, ins, AR_SET, name, 1,
                             &vm->stack[vm->sp - 1u]);
        }

        case AR_DROP:
            if (ins.a != 0 || ins.b != 0 || vm->sp - base < 1u)
                return vm_fault(vm, ins.src);
            vm->sp--;
            vm->pc = cur + 1u;
            return AR_SLICE;

        case AR_NEG: {
            ArValue *v;
            if (ins.a != 0 || ins.b != 0 || vm->sp - base < 1u)
                return vm_fault(vm, ins.src);
            v = &vm->stack[vm->sp - 1u];
            if (v->type != AR_INT || v->i == INT64_MIN)
                return vm_fault(vm, ins.src);
            *v = mk_int(-v->i);
            vm->pc = cur + 1u;
            return AR_SLICE;
        }

        case AR_NOT:
        case AR_BOOL: {
            ArValue *v;
            int t;
            if (ins.a != 0 || ins.b != 0 || vm->sp - base < 1u)
                return vm_fault(vm, ins.src);
            v = &vm->stack[vm->sp - 1u];
            t = truthy(v);
            if (t < 0) return vm_fault(vm, ins.src);
            if (ins.op == (uint32_t)AR_NOT) t = !t;
            *v = mk_int(t ? 1 : 0);
            vm->pc = cur + 1u;
            return AR_SLICE;
        }

        case AR_ADD:
        case AR_SUB:
        case AR_MUL:
        case AR_DIV:
        case AR_MOD: {
            ArValue lhs;
            ArValue rhs;
            int64_t r = 0;
            int ok = 0;

            if (ins.a != 0 || ins.b != 0 || vm->sp - base < 2u)
                return vm_fault(vm, ins.src);
            lhs = vm->stack[vm->sp - 2u];
            rhs = vm->stack[vm->sp - 1u];
            if (lhs.type != AR_INT || rhs.type != AR_INT)
                return vm_fault(vm, ins.src);

            switch (ins.op) {
                case AR_ADD: ok = add_i64(lhs.i, rhs.i, &r); break;
                case AR_SUB: ok = sub_i64(lhs.i, rhs.i, &r); break;
                case AR_MUL: ok = mul_i64(lhs.i, rhs.i, &r); break;
                case AR_DIV:
                    if (rhs.i == 0 ||
                        (lhs.i == INT64_MIN && rhs.i == -1))
                        return vm_fault(vm, ins.src);
                    r = lhs.i / rhs.i;
                    ok = 1;
                    break;
                case AR_MOD:
                    if (rhs.i == 0 ||
                        (lhs.i == INT64_MIN && rhs.i == -1))
                        return vm_fault(vm, ins.src);
                    r = lhs.i % rhs.i;
                    ok = 1;
                    break;
                default:
                    break;
            }
            if (!ok) return vm_fault(vm, ins.src);
            vm->stack[vm->sp - 2u] = mk_int(r);
            vm->sp--;
            vm->pc = cur + 1u;
            return AR_SLICE;
        }

        case AR_EQ:
        case AR_NE: {
            ArValue lhs;
            ArValue rhs;
            int eq;
            if (ins.a != 0 || ins.b != 0 || vm->sp - base < 2u)
                return vm_fault(vm, ins.src);
            lhs = vm->stack[vm->sp - 2u];
            rhs = vm->stack[vm->sp - 1u];
            if (lhs.type != rhs.type) return vm_fault(vm, ins.src);
            switch (lhs.type) {
                case AR_NULL:
                    eq = 1;
                    break;
                case AR_INT:
                    eq = (lhs.i == rhs.i);
                    break;
                case AR_STR:
                    if (!value_ok(&lhs) || !value_ok(&rhs))
                        return vm_fault(vm, ins.src);
                    eq = lhs.s.n == rhs.s.n &&
                         (lhs.s.n == 0 ||
                          memcmp(lhs.s.p, rhs.s.p, lhs.s.n) == 0);
                    break;
                case AR_OBJ:
                    eq = (lhs.i == rhs.i);
                    break;
                default:
                    return vm_fault(vm, ins.src);
            }
            if (ins.op == (uint32_t)AR_NE) eq = !eq;
            vm->stack[vm->sp - 2u] = mk_int(eq ? 1 : 0);
            vm->sp--;
            vm->pc = cur + 1u;
            return AR_SLICE;
        }

        case AR_LT:
        case AR_LE:
        case AR_GT:
        case AR_GE: {
            ArValue lhs;
            ArValue rhs;
            int r;
            if (ins.a != 0 || ins.b != 0 || vm->sp - base < 2u)
                return vm_fault(vm, ins.src);
            lhs = vm->stack[vm->sp - 2u];
            rhs = vm->stack[vm->sp - 1u];
            if (lhs.type != AR_INT || rhs.type != AR_INT)
                return vm_fault(vm, ins.src);
            switch (ins.op) {
                case AR_LT: r = lhs.i < rhs.i; break;
                case AR_LE: r = lhs.i <= rhs.i; break;
                case AR_GT: r = lhs.i > rhs.i; break;
                default:    r = lhs.i >= rhs.i; break;
            }
            vm->stack[vm->sp - 2u] = mk_int(r ? 1 : 0);
            vm->sp--;
            vm->pc = cur + 1u;
            return AR_SLICE;
        }

        case AR_JMP:
            if (ins.b != 0 || ins.a >= vm->prog.count)
                return vm_fault(vm, ins.src);
            vm->pc = ins.a;
            return AR_SLICE;

        case AR_JZ: {
            int t;
            if (ins.b != 0 || ins.a >= vm->prog.count)
                return vm_fault(vm, ins.src);
            if (vm->sp - base < 1u) return vm_fault(vm, ins.src);
            t = truthy(&vm->stack[vm->sp - 1u]);
            if (t < 0) return vm_fault(vm, ins.src);
            vm->sp--;
            vm->pc = t ? cur + 1u : ins.a;
            return AR_SLICE;
        }

        case AR_CALL: {
            ArSpan name;
            const ArValue *args;
            if (ins.b > (uint32_t)AR_LOCALS ||
                !pool_span(vm, ins.a, &name))
                return vm_fault(vm, ins.src);
            if (vm->sp - base < ins.b) return vm_fault(vm, ins.src);
            if (ins.b == 0 && vm->sp >= (uint32_t)AR_STACK)
                return vm_fault(vm, ins.src);
            args = ins.b != 0 ? &vm->stack[vm->sp - ins.b] : NULL;
            return host_call(vm, ins, AR_INVOKE, name, ins.b, args);
        }

        case AR_FUNC: {
            uint32_t newbase;
            uint32_t nd;
            ArFrame *f;
            uint32_t i;

            if (ins.b > (uint32_t)AR_LOCALS ||
                ins.a >= vm->prog.count ||
                vm->depth >= (uint32_t)AR_FRAMES ||
                vm->sp - base < ins.b)
                return vm_fault(vm, ins.src);

            newbase = vm->sp - ins.b;
            nd = vm->depth + 1u;
            f = &vm->frames[nd];
            f->ret = cur + 1u;
            f->base = newbase;
            for (i = 0; i < (uint32_t)AR_LOCALS; ++i)
                f->locals[i] = mk_null();
            for (i = 0; i < ins.b; ++i)
                f->locals[i] = vm->stack[newbase + i];
            vm->sp = newbase;
            vm->depth = nd;
            vm->pc = ins.a;
            return AR_SLICE;
        }

        case AR_RET: {
            ArFrame *f;
            if (ins.a != 0 || ins.b != 0 || vm->depth == 0)
                return vm_fault(vm, ins.src);
            f = &vm->frames[vm->depth];
            if (f->base > vm->sp || vm->sp != f->base + 1u ||
                f->ret >= vm->prog.count)
                return vm_fault(vm, ins.src);
            vm->pc = f->ret;
            vm->depth--;
            return AR_SLICE;
        }

        case AR_LOCAL:
            if (ins.b != 0 || ins.a >= (uint32_t)AR_LOCALS ||
                vm->sp >= (uint32_t)AR_STACK)
                return vm_fault(vm, ins.src);
            vm->stack[vm->sp++] = vm->frames[vm->depth].locals[ins.a];
            vm->pc = cur + 1u;
            return AR_SLICE;

        case AR_SETLOCAL:
            if (ins.b != 0 || ins.a >= (uint32_t)AR_LOCALS ||
                vm->sp - base < 1u)
                return vm_fault(vm, ins.src);
            vm->sp--;
            vm->frames[vm->depth].locals[ins.a] = vm->stack[vm->sp];
            vm->pc = cur + 1u;
            return AR_SLICE;

        case AR_MARK: {
            ArSpan name;
            if (ins.b != 0 || !pool_span(vm, ins.a, &name))
                return vm_fault(vm, ins.src);
            return host_call(vm, ins, AR_MARKER, name, 0, NULL);
        }

        default:
            return vm_fault(vm, ins.src);
    }
}

int ar_init(ArVm *vm, const ArProgram *prog, ArHost host, void *ctx,
            uint64_t instance, uint64_t generation, uint32_t owner) {
    if (vm == NULL || prog == NULL) return AR_FAULT;
    if (prog->count != 0 && prog->code == NULL) return AR_FAULT;
    if (prog->bytes != 0 && prog->pool == NULL) return AR_FAULT;

    memset(vm, 0, sizeof(*vm));
    vm->prog = *prog;
    vm->host = host;
    vm->ctx = ctx;
    vm->instance = instance;
    vm->generation = generation;
    vm->owner = owner;
    vm->status = AR_SLICE;
    return AR_DONE;
}

int ar_run(ArVm *vm, uint32_t owner, uint32_t budget) {
    int ret = AR_SLICE;

    if (vm == NULL) return AR_FAULT;
    if (vm->busy != 0 || owner != vm->owner) return AR_REFUSED;

    switch (vm->status) {
        case AR_SLICE:
            if (budget == 0) return AR_SLICE;
            break;
        case AR_REFUSED:
            /* Only a proven pre-submit rejection is retryable. */
            if (!budget) return AR_REFUSED;
            vm->status = AR_SLICE;
            break;
        case AR_PENDING: return AR_PENDING;
        case AR_DONE: return AR_DONE;
        case AR_FAULT: return AR_FAULT;
        case AR_UNKNOWN: return AR_UNKNOWN;
        case AR_STALE: return AR_STALE;
        default: return AR_FAULT;
    }

    vm->busy = 1;
    while (budget > 0) {
        ArInst ins;
        int r;

        if (vm->pc >= vm->prog.count || vm->prog.code == NULL) {
            vm->status = AR_FAULT;
            vm->fault_src = vm->prog.len;
            ret = AR_FAULT;
            break;
        }
        ins = ar_fetch(&vm->prog, vm->pc);
        budget--;
        vm->steps++;
        r = exec_one(vm, ins);
        ret = r;
        if (r != AR_SLICE) break;
    }
    vm->busy = 0;
    return ret;
}

int ar_ack(ArVm *vm, uint32_t owner, uint64_t instance, uint64_t generation,
           uint64_t seq, int outcome, ArValue value) {
    uint32_t kind;
    uint32_t argc;
    uint32_t cur;
    uint32_t src;
    int ret;

    if (vm == NULL) return AR_FAULT;
    if (vm->busy != 0 || owner != vm->owner) return AR_REFUSED;
    if (vm->status != AR_PENDING) return AR_STALE;
    if (instance != vm->instance || generation != vm->generation ||
        seq != vm->seq) return AR_STALE;

    kind = vm->pending_kind;
    argc = vm->pending_argc;
    if (kind < (uint32_t)AR_GET || kind > (uint32_t)AR_MARKER ||
        argc > (uint32_t)AR_LOCALS) {
        vm->pending_kind = 0;
        vm->pending_argc = 0;
        return vm_fault(vm, vm->prog.len);
    }

    cur = vm->pc;
    src = vm->prog.len;
    if (cur < vm->prog.count && vm->prog.code != NULL) {
        ArInst ins = ar_fetch(&vm->prog, cur);
        src = ins.src <= vm->prog.len ? ins.src : vm->prog.len;
    }

    vm->busy = 1;
    if (outcome == AR_DONE) {
        int r = apply_host_done(vm, kind, argc, &value, cur, src);
        ret = (r == AR_SLICE) ? AR_DONE : r;
    } else if (outcome == AR_REFUSED) {
        /* Host explicitly certifies that no effect was committed. */
        vm->status = AR_REFUSED;
        ret = AR_REFUSED;
    } else {
        vm->status = AR_UNKNOWN;
        ret = AR_UNKNOWN;
    }
    vm->pending_kind = 0;
    vm->pending_argc = 0;
    vm->busy = 0;
    return ret;
}
