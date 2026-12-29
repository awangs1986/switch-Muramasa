#ifndef B04_AR_BRIDGE_H
#define B04_AR_BRIDGE_H

#include "ar44.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * A capability exposed to the VM.  name is borrowed and matched by length and
 * bytes.  argc_min..argc_max is inclusive and is in the range 0..32.
 * Fixed-arity kinds still require their exact request arity at dispatch.
 */
typedef struct ArBinding {
    ArSpan name;
    uint32_t kind;
    uint32_t argc_min;
    uint32_t argc_max;
    ArHost handler;
    void *user;
} ArBinding;

/*
 * Per-instance dispatch state.  All fields are caller-owned; bindings must
 * outlive the bridge.  last_seq is the high-water mark of accepted requests.
 */
typedef struct ArBridge {
    const ArBinding *bindings;
    size_t binding_count;
    uint64_t instance;
    uint64_t generation;
    uint32_t owner;
    uint32_t busy;
    uint32_t has_seq;
    uint32_t reserved;
    uint64_t last_seq;
} ArBridge;

/* Validate the table and initialize an idle bridge.  AR_DONE or AR_REFUSED. */
int ar_bridge_init(ArBridge *bridge, const ArBinding *bindings, size_t count,
                   uint64_t instance, uint64_t generation, uint32_t owner);

/*
 * Check every instruction, every bindable command, and the binding table.
 * Every LOAD/STORE/CALL/MARK must resolve to exactly one binding for its kind,
 * byte-exact name, and arity.  Returns AR_DONE or AR_REFUSED.
 */
int ar_preflight(const ArProgram *program, const ArBinding *bindings, size_t count);

/*
 * ArHost-compatible dispatcher.  ctx must point to an initialized ArBridge.
 * Returns AR_DONE, AR_PENDING, AR_REFUSED, AR_UNKNOWN, or AR_FAULT.
 * Host AR_DONE/AR_PENDING/AR_REFUSED/AR_UNKNOWN are propagated.  No output is
 * written unless the operation returns a value and completes with AR_DONE.
 */
int ar_dispatch(void *ctx, const ArRequest *request, ArValue *out);

#ifdef __cplusplus
}
#endif

#endif /* B04_AR_BRIDGE_H */
