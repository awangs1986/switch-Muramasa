#include "ar_bridge.h"

#include <string.h>

enum {
    RESOLVE_UNKNOWN = 0,
    RESOLVE_UNIQUE = 1,
    RESOLVE_AMBIGUOUS = 2,
    RESOLVE_BAD_ARGC = 3
};

static int span_valid(ArSpan s) {
    return s.n == 0u || s.p != NULL;
}

static int kind_valid(uint32_t kind) {
    return kind == AR_GET || kind == AR_SET ||
           kind == AR_INVOKE || kind == AR_MARKER;
}

static int value_valid(const ArValue *v) {
    if (v == NULL) {
        return 0;
    }
    if (v->type == AR_STR) {
        return span_valid(v->s);
    }
    return v->type == AR_NULL || v->type == AR_INT || v->type == AR_OBJ;
}

static int spans_equal(ArSpan a, ArSpan b) {
    if (a.n != b.n) {
        return 0;
    }
    if (a.n == 0u) {
        return 1;
    }
    if (a.p == NULL || b.p == NULL) {
        return 0;
    }
    return memcmp(a.p, b.p, (size_t)a.n) == 0;
}

static int binding_valid(const ArBinding *binding) {
    if (binding == NULL || binding->handler == NULL) {
        return 0;
    }
    if (!kind_valid(binding->kind) || !span_valid(binding->name)) {
        return 0;
    }
    return binding->argc_min <= binding->argc_max && binding->argc_max <= 32u;
}

static int table_valid(const ArBinding *bindings, size_t count) {
    size_t i;

    if (count != 0u && bindings == NULL) {
        return 0;
    }
    for (i = 0; i < count; ++i) {
        if (!binding_valid(&bindings[i])) {
            return 0;
        }
    }
    return 1;
}

static int resolve_binding(const ArBinding *bindings, size_t count,
                           uint32_t kind, ArSpan name, uint32_t argc,
                           const ArBinding **found) {
    size_t matches = 0;
    int same_command = 0;
    size_t i;

    if (found != NULL) {
        *found = NULL;
    }
    for (i = 0; i < count; ++i) {
        const ArBinding *binding = &bindings[i];

        if (binding->kind != kind || !spans_equal(binding->name, name)) {
            continue;
        }
        same_command = 1;
        if (argc < binding->argc_min || argc > binding->argc_max) {
            continue;
        }
        if (++matches > 1u) {
            if (found != NULL) {
                *found = NULL;
            }
            return RESOLVE_AMBIGUOUS;
        }
        if (found != NULL) {
            *found = binding;
        }
    }
    if (matches == 1u) {
        return RESOLVE_UNIQUE;
    }
    return same_command ? RESOLVE_BAD_ARGC : RESOLVE_UNKNOWN;
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int pool_span(const ArProgram *program, uint32_t offset, ArSpan *out) {
    uint32_t length;
    ArSpan span;

    if (program->pool == NULL || offset > program->bytes ||
        program->bytes - offset < 4u) {
        return 0;
    }
    length = read_le32(program->pool + offset);
    if (length > program->bytes - offset - 4u) {
        return 0;
    }
    span = ar_span(program, offset);
    if (span.n != length || (span.n != 0u && span.p == NULL)) {
        return 0;
    }
    *out = span;
    return 1;
}

int ar_bridge_init(ArBridge *bridge, const ArBinding *bindings, size_t count,
                   uint64_t instance, uint64_t generation, uint32_t owner) {
    if (bridge == NULL || !table_valid(bindings, count)) {
        return AR_REFUSED;
    }
    bridge->bindings = bindings;
    bridge->binding_count = count;
    bridge->instance = instance;
    bridge->generation = generation;
    bridge->owner = owner;
    bridge->busy = 0u;
    bridge->has_seq = 0u;
    bridge->reserved = 0u;
    bridge->last_seq = 0u;
    return AR_DONE;
}

int ar_preflight(const ArProgram *program, const ArBinding *bindings, size_t count) {
    uint32_t pc;

    if (program == NULL || !table_valid(bindings, count)) {
        return AR_REFUSED;
    }
    if (program->count != 0u && program->code == NULL) {
        return AR_REFUSED;
    }
    if (program->bytes != 0u && program->pool == NULL) {
        return AR_REFUSED;
    }

    for (pc = 0; pc < program->count; ++pc) {
        ArInst inst = ar_fetch(program, pc);
        ArSpan name;
        uint32_t kind;
        uint32_t argc;

        if (inst.op > AR_MARK || inst.src > program->len) {
            return AR_REFUSED;
        }

        switch (inst.op) {
        case AR_LOAD:
            if (inst.b != 0u || !pool_span(program, inst.a, &name)) {
                return AR_REFUSED;
            }
            kind = AR_GET;
            argc = 0u;
            break;
        case AR_STORE:
            if (inst.b != 0u || !pool_span(program, inst.a, &name)) {
                return AR_REFUSED;
            }
            kind = AR_SET;
            argc = 1u;
            break;
        case AR_CALL:
            if (inst.b > 32u || !pool_span(program, inst.a, &name)) {
                return AR_REFUSED;
            }
            kind = AR_INVOKE;
            argc = inst.b;
            break;
        case AR_MARK:
            if (inst.b != 0u || !pool_span(program, inst.a, &name)) {
                return AR_REFUSED;
            }
            kind = AR_MARKER;
            argc = 0u;
            break;
        default:
            continue;
        }

        if (resolve_binding(bindings, count, kind, name, argc, NULL) !=
            RESOLVE_UNIQUE) {
            return AR_REFUSED;
        }
    }
    return AR_DONE;
}

int ar_dispatch(void *ctx, const ArRequest *request, ArValue *out) {
    ArBridge *bridge = (ArBridge *)ctx;
    const ArBinding *binding = NULL;
    ArRequest clean;
    ArValue result;
    int status;
    int resolved;
    uint32_t argc;
    uint32_t i;

    if (bridge == NULL || request == NULL) {
        return AR_REFUSED;
    }
    if (bridge->busy != 0u) {
        return AR_REFUSED;
    }
    if (bridge->instance != request->instance ||
        bridge->generation != request->generation ||
        bridge->owner != request->owner) {
        return AR_REFUSED;
    }
    if (!table_valid(bridge->bindings, bridge->binding_count)) {
        return AR_REFUSED;
    }
    if (!kind_valid(request->kind) || !span_valid(request->name)) {
        return AR_REFUSED;
    }

    argc = request->argc;
    if (argc > 32u) {
        return AR_REFUSED;
    }
    switch (request->kind) {
    case AR_GET:
    case AR_MARKER:
        if (argc != 0u) {
            return AR_REFUSED;
        }
        break;
    case AR_SET:
        if (argc != 1u) {
            return AR_REFUSED;
        }
        break;
    case AR_INVOKE:
        break;
    default:
        return AR_REFUSED;
    }
    if (argc != 0u && request->args == NULL) {
        return AR_REFUSED;
    }
    for (i = 0; i < argc; ++i) {
        if (!value_valid(&request->args[i])) {
            return AR_REFUSED;
        }
    }
    if ((request->kind == AR_GET || request->kind == AR_INVOKE) && out == NULL) {
        return AR_REFUSED;
    }

    resolved = resolve_binding(bridge->bindings, bridge->binding_count,
                               request->kind, request->name, argc, &binding);
    if (resolved == RESOLVE_UNKNOWN) {
        return AR_UNKNOWN;
    }
    if (resolved != RESOLVE_UNIQUE) {
        return AR_REFUSED;
    }
    if (bridge->has_seq != 0u && request->seq <= bridge->last_seq) {
        return AR_REFUSED;
    }

    clean = *request;
    if (argc == 0u) {
        clean.args = NULL;
    }
    result.type = AR_NULL;
    result.i = 0;
    result.s.p = NULL;
    result.s.n = 0u;

    bridge->last_seq = request->seq;
    bridge->has_seq = 1u;
    bridge->busy = 1u;
    status = binding->handler(binding->user, &clean, &result);
    bridge->busy = 0u;

    if (status == AR_DONE) {
        if (request->kind == AR_GET || request->kind == AR_INVOKE) {
            if (!value_valid(&result)) {
                return AR_FAULT;
            }
            *out = result;
        }
        return AR_DONE;
    }
    if (status == AR_PENDING || status == AR_REFUSED || status == AR_UNKNOWN) {
        return status;
    }
    return AR_FAULT;
}
