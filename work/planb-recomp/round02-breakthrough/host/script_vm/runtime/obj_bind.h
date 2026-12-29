#ifndef B04_OBJ_BIND_H
#define B04_OBJ_BIND_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Ticket 19 / T43.1-T43.2: read-only configuration descriptions shared by
 * independent mutable target objects.
 *
 * The parser owns no global state and copies every referenced token into the
 * sealed ObjDesc.  Bindings never rescan the source buffer.  Every apply first
 * verifies the descriptor fingerprint, resolves dynamic keys/values, validates
 * callbacks and target capacity, then commits writes in declaration order.
 * Any preflight failure leaves the target untouched.
 */

#define OBJ_MAX_NODES      64u
#define OBJ_MAX_SLOTS      OBJ_MAX_NODES
#define OBJ_MAX_KEY        24u
#define OBJ_MAX_DYN_KEYS   8u
#define OBJ_MAX_VARS       16u
#define OBJ_MAX_CALLBACKS  16u

#define OBJ_DESC_MAGIC     0x314A424Fu /* "OBJ1" */
#define OBJ_TARGET_MAGIC   0x3154474Fu /* "OGT1" */
#define OBJ_BINDING_MAGIC  0x314E424Fu /* "OBN1" */
#define OBJ_DESC_VERSION   1u

typedef enum ObjStatus {
    OBJ_OK = 0,
    OBJ_ERR_ARG,
    OBJ_ERR_CAPACITY,
    OBJ_ERR_SYNTAX,
    OBJ_ERR_RANGE,
    OBJ_ERR_DESC,
    OBJ_ERR_INIT,
    OBJ_ERR_CALLBACK,
    OBJ_ERR_TARGET_LEASED,
    OBJ_ERR_STALE_TARGET,
    OBJ_ERR_STALE_VIEW,
    OBJ_ERR_MISSING_KEY,
    OBJ_ERR_BUSY
} ObjStatus;

typedef enum ObjKeyKind {
    OBJ_KEY_LITERAL = 0,
    OBJ_KEY_DYNAMIC = 1
} ObjKeyKind;

typedef enum ObjValueKind {
    OBJ_VALUE_LITERAL = 0,
    OBJ_VALUE_VAR = 1
} ObjValueKind;

typedef struct ObjNode {
    uint8_t key_kind;
    uint8_t value_kind;
    uint8_t reserved[2];
    uint32_t key_ref;
    uint32_t value_ref;
    int32_t callback_index;
    char literal_key[OBJ_MAX_KEY];
    uint64_t literal_value;
} ObjNode;

typedef struct ObjDesc {
    uint32_t magic;
    uint32_t version;
    uint32_t node_count;
    uint32_t sealed;
    uint32_t source_bytes;
    uint32_t reserved;
    uint64_t source_hash;
    uint64_t content_hash;
    ObjNode nodes[OBJ_MAX_NODES];
} ObjDesc;

typedef struct ObjParseReport {
    uint32_t bytes_scanned;
    uint32_t lines_scanned;
    uint32_t nodes_registered;
    uint32_t literal_duplicate_keys;
    uint64_t source_hash;
} ObjParseReport;

typedef struct ObjInit {
    uint32_t var_count;
    uint32_t dyn_key_count;
    uint64_t vars[OBJ_MAX_VARS];
    char dyn_keys[OBJ_MAX_DYN_KEYS][OBJ_MAX_KEY];
} ObjInit;

typedef struct ObjTargetSlot {
    char key[OBJ_MAX_KEY];
    uint64_t value;
    uint32_t write_sequence;
} ObjTargetSlot;

typedef struct ObjTarget {
    uint32_t magic;
    uint32_t object_id;
    uint32_t revision;
    uint32_t lease_id;
    uint32_t slot_count;
    uint32_t reserved;
    ObjTargetSlot slots[OBJ_MAX_SLOTS];
} ObjTarget;

typedef struct ObjBindEvent {
    uint32_t binding_id;
    uint32_t target_object_id;
    uint32_t target_revision;
    uint32_t apply_sequence;
    uint32_t node_index;
    const char *key;
    uint64_t value;
} ObjBindEvent;

typedef void (*ObjCallbackFn)(void *ctx, const ObjBindEvent *event,
                              const ObjTarget *target);

typedef struct ObjCallbackEntry {
    ObjCallbackFn fn;
    void *ctx;
} ObjCallbackEntry;

typedef struct ObjCallbacks {
    uint32_t count;
    uint32_t reserved;
    ObjCallbackEntry entries[OBJ_MAX_CALLBACKS];
} ObjCallbacks;

typedef struct ObjBinding {
    uint32_t magic;
    uint32_t binding_id;
    const ObjDesc *desc;
    ObjTarget *target;
    uint32_t target_revision;
    uint32_t target_epoch;
    uint32_t apply_sequence;
    uint32_t busy;
} ObjBinding;

typedef struct ObjView {
    const ObjBinding *binding;
    uint32_t binding_id;
    uint32_t target_epoch;
} ObjView;

typedef struct ObjBindReport {
    uint32_t binding_id;
    uint32_t target_object_id;
    uint32_t descriptor_nodes_scanned;
    uint32_t nodes_considered;
    uint32_t nodes_applied;
    uint32_t nodes_superseded;
    uint32_t dynamic_keys_resolved;
    uint32_t dynamic_values_resolved;
    uint32_t callbacks_planned;
    uint32_t callbacks_invoked;
    uint32_t target_writes;
    uint32_t source_bytes_scanned;
    uint32_t target_epoch;
    uint32_t apply_sequence;
} ObjBindReport;

const char *obj_status_name(ObjStatus status);

/* Parse and seal a read-only description from the line-oriented OBJ1 input. */
ObjStatus obj_desc_parse(const uint8_t *input, size_t len, ObjDesc *out,
                         ObjParseReport *report);

/* Recompute the canonical descriptor fingerprint and compare it with seal. */
int obj_desc_verify(const ObjDesc *desc);

void obj_init_zero(ObjInit *init);
void obj_target_init(ObjTarget *target, uint32_t object_id);
ObjStatus obj_target_get(const ObjTarget *target, const char *key,
                         uint64_t *value);

ObjStatus obj_binding_init(ObjBinding *binding, uint32_t binding_id,
                           const ObjDesc *desc);
ObjStatus obj_binding_attach(ObjBinding *binding, ObjTarget *target);
ObjStatus obj_binding_apply(ObjBinding *binding, const ObjInit *init,
                            const ObjCallbacks *callbacks,
                            ObjBindReport *report);
ObjStatus obj_binding_replace_target(ObjBinding *binding,
                                     ObjTarget *new_target,
                                     const ObjInit *init,
                                     const ObjCallbacks *callbacks,
                                     ObjBindReport *report);
void obj_binding_close(ObjBinding *binding);

ObjStatus obj_binding_view(const ObjBinding *binding, ObjView *view);
ObjStatus obj_view_get(const ObjView *view, const char *key, uint64_t *value);

#ifdef __cplusplus
}
#endif

#endif
