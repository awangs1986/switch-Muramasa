#include "obj_bind.h"

#include <string.h>

#define OBJ_FNV_OFFSET 1469598103934665603ULL
#define OBJ_FNV_PRIME  1099511628211ULL

typedef struct ObjSlice {
    const uint8_t *ptr;
    size_t len;
} ObjSlice;

typedef struct ObjPlanEntry {
    char key[OBJ_MAX_KEY];
    uint64_t value;
    int32_t callback_index;
    uint32_t node_index;
    uint8_t active;
} ObjPlanEntry;

static uint64_t fnv_bytes(uint64_t h, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    size_t i;
    for (i = 0u; i < len; ++i) {
        h ^= (uint64_t)p[i];
        h *= OBJ_FNV_PRIME;
    }
    return h;
}

static uint64_t fnv_u32(uint64_t h, uint32_t value)
{
    uint8_t bytes[4];
    bytes[0] = (uint8_t)(value & 0xFFu);
    bytes[1] = (uint8_t)((value >> 8) & 0xFFu);
    bytes[2] = (uint8_t)((value >> 16) & 0xFFu);
    bytes[3] = (uint8_t)((value >> 24) & 0xFFu);
    return fnv_bytes(h, bytes, 4u);
}

static uint64_t fnv_u64(uint64_t h, uint64_t value)
{
    uint8_t bytes[8];
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        bytes[i] = (uint8_t)((value >> (i * 8u)) & 0xFFu);
    }
    return fnv_bytes(h, bytes, 8u);
}

static int key_chars_valid(const char *key)
{
    uint32_t i;
    for (i = 0u; i < OBJ_MAX_KEY; ++i) {
        uint8_t c = (uint8_t)key[i];
        if (c == 0u) {
            return i > 0u;
        }
        if (!((c >= (uint8_t)'A' && c <= (uint8_t)'Z') ||
              (c >= (uint8_t)'a' && c <= (uint8_t)'z') ||
              (c >= (uint8_t)'0' && c <= (uint8_t)'9') ||
              c == (uint8_t)'_' || c == (uint8_t)'-' ||
              c == (uint8_t)'.')) {
            return 0;
        }
    }
    return 0;
}

static uint64_t desc_fingerprint(const ObjDesc *desc)
{
    uint64_t h = OBJ_FNV_OFFSET;
    uint32_t i;
    h = fnv_u32(h, desc->version);
    h = fnv_u32(h, desc->node_count);
    h = fnv_u32(h, desc->source_bytes);
    h = fnv_u64(h, desc->source_hash);
    for (i = 0u; i < desc->node_count; ++i) {
        const ObjNode *n = &desc->nodes[i];
        h = fnv_u32(h, (uint32_t)n->key_kind);
        h = fnv_u32(h, (uint32_t)n->value_kind);
        h = fnv_u32(h, n->key_ref);
        h = fnv_u32(h, n->value_ref);
        h = fnv_u32(h, (uint32_t)n->callback_index);
        h = fnv_u64(h, n->literal_value);
        h = fnv_bytes(h, n->literal_key, OBJ_MAX_KEY);
    }
    return h;
}

const char *obj_status_name(ObjStatus status)
{
    switch (status) {
    case OBJ_OK: return "ok";
    case OBJ_ERR_ARG: return "arg";
    case OBJ_ERR_CAPACITY: return "capacity";
    case OBJ_ERR_SYNTAX: return "syntax";
    case OBJ_ERR_RANGE: return "range";
    case OBJ_ERR_DESC: return "desc";
    case OBJ_ERR_INIT: return "init";
    case OBJ_ERR_CALLBACK: return "callback";
    case OBJ_ERR_TARGET_LEASED: return "target-leased";
    case OBJ_ERR_STALE_TARGET: return "stale-target";
    case OBJ_ERR_STALE_VIEW: return "stale-view";
    case OBJ_ERR_MISSING_KEY: return "missing-key";
    case OBJ_ERR_BUSY: return "busy";
    default: return "unknown";
    }
}

int obj_desc_verify(const ObjDesc *desc)
{
    if (desc == NULL || desc->magic != OBJ_DESC_MAGIC ||
        desc->version != OBJ_DESC_VERSION || desc->sealed != 1u ||
        desc->node_count > OBJ_MAX_NODES) {
        return 0;
    }
    return desc_fingerprint(desc) == desc->content_hash;
}

static int slice_eq(ObjSlice s, const char *text)
{
    size_t n = strlen(text);
    return s.len == n && memcmp(s.ptr, text, n) == 0;
}

static int parse_u64_slice(ObjSlice s, uint64_t *out)
{
    uint64_t value = 0u;
    size_t i;
    if (s.len == 0u) {
        return 0;
    }
    for (i = 0u; i < s.len; ++i) {
        uint8_t c = s.ptr[i];
        uint64_t digit;
        if (c < (uint8_t)'0' || c > (uint8_t)'9') {
            return 0;
        }
        digit = (uint64_t)(c - (uint8_t)'0');
        if (value > (UINT64_MAX - digit) / 10u) {
            return 0;
        }
        value = value * 10u + digit;
    }
    *out = value;
    return 1;
}

static int next_token(const uint8_t *line, size_t len, size_t *cursor,
                      ObjSlice *out)
{
    size_t p = *cursor;
    size_t start;
    while (p < len && (line[p] == (uint8_t)' ' || line[p] == (uint8_t)'\t')) {
        ++p;
    }
    if (p >= len) {
        *cursor = p;
        return 0;
    }
    start = p;
    while (p < len && line[p] != (uint8_t)' ' && line[p] != (uint8_t)'\t') {
        ++p;
    }
    out->ptr = line + start;
    out->len = p - start;
    *cursor = p;
    return 1;
}

static int copy_valid_key(char dst[OBJ_MAX_KEY], ObjSlice src)
{
    size_t i;
    if (src.len == 0u || src.len >= (size_t)OBJ_MAX_KEY) {
        return 0;
    }
    memset(dst, 0, OBJ_MAX_KEY);
    for (i = 0u; i < src.len; ++i) {
        uint8_t c = src.ptr[i];
        if (!((c >= (uint8_t)'A' && c <= (uint8_t)'Z') ||
              (c >= (uint8_t)'a' && c <= (uint8_t)'z') ||
              (c >= (uint8_t)'0' && c <= (uint8_t)'9') ||
              c == (uint8_t)'_' || c == (uint8_t)'-' ||
              c == (uint8_t)'.')) {
            return 0;
        }
        dst[i] = (char)c;
    }
    return 1;
}

ObjStatus obj_desc_parse(const uint8_t *input, size_t len, ObjDesc *out,
                         ObjParseReport *report)
{
    ObjDesc tmp;
    ObjParseReport rep;
    size_t pos = 0u;
    uint32_t lines = 0u;
    int seen_header = 0;
    ObjStatus error = OBJ_OK;

    if (out == NULL) {
        return OBJ_ERR_ARG;
    }
    memset(out, 0, sizeof(*out));
    memset(&tmp, 0, sizeof(tmp));
    memset(&rep, 0, sizeof(rep));
    if (input == NULL || len == 0u) {
        if (report != NULL) {
            memset(report, 0, sizeof(*report));
        }
        return OBJ_ERR_ARG;
    }
    if (len > (size_t)UINT32_MAX) {
        if (report != NULL) {
            memset(report, 0, sizeof(*report));
        }
        return OBJ_ERR_RANGE;
    }

    while (pos < len) {
        size_t line_start = pos;
        size_t line_end;
        size_t begin;
        size_t end;
        size_t cursor;
        ObjSlice tokens[5];
        uint32_t token_count = 0u;

        while (pos < len && input[pos] != (uint8_t)'\n') {
            ++pos;
        }
        line_end = pos;
        if (pos < len && input[pos] == (uint8_t)'\n') {
            ++pos;
        }
        if (line_end > line_start && input[line_end - 1u] == (uint8_t)'\r') {
            --line_end;
        }
        ++lines;

        begin = line_start;
        end = line_end;
        while (begin < end && (input[begin] == (uint8_t)' ' ||
                               input[begin] == (uint8_t)'\t')) {
            ++begin;
        }
        while (end > begin && (input[end - 1u] == (uint8_t)' ' ||
                               input[end - 1u] == (uint8_t)'\t')) {
            --end;
        }
        if (begin == end || input[begin] == (uint8_t)'#') {
            continue;
        }
        if (!seen_header) {
            ObjSlice line_slice;
            line_slice.ptr = input + begin;
            line_slice.len = end - begin;
            if (!slice_eq(line_slice, "OBJ1")) {
                error = OBJ_ERR_SYNTAX;
                break;
            }
            seen_header = 1;
            continue;
        }

        cursor = begin;
        while (token_count < 5u &&
               next_token(input, end, &cursor, &tokens[token_count])) {
            ++token_count;
        }
        if (token_count != 4u) {
            error = OBJ_ERR_SYNTAX;
            break;
        }
        if (tmp.node_count >= OBJ_MAX_NODES) {
            error = OBJ_ERR_CAPACITY;
            break;
        }

        {
            ObjNode node;
            ObjSlice kind = tokens[0];
            ObjSlice key = tokens[1];
            ObjSlice value = tokens[2];
            ObjSlice cb = tokens[3];
            uint64_t number = 0u;
            uint32_t j;

            memset(&node, 0, sizeof(node));
            node.callback_index = -1;
            if (slice_eq(kind, "N")) {
                node.key_kind = (uint8_t)OBJ_KEY_LITERAL;
                if (!copy_valid_key(node.literal_key, key)) {
                    error = OBJ_ERR_SYNTAX;
                    break;
                }
                for (j = 0u; j < tmp.node_count; ++j) {
                    if (tmp.nodes[j].key_kind == (uint8_t)OBJ_KEY_LITERAL &&
                        strcmp(tmp.nodes[j].literal_key,
                               node.literal_key) == 0) {
                        ++rep.literal_duplicate_keys;
                        break;
                    }
                }
            } else if (slice_eq(kind, "D")) {
                node.key_kind = (uint8_t)OBJ_KEY_DYNAMIC;
                if (!parse_u64_slice(key, &number) ||
                    number >= (uint64_t)OBJ_MAX_DYN_KEYS) {
                    error = OBJ_ERR_SYNTAX;
                    break;
                }
                node.key_ref = (uint32_t)number;
            } else {
                error = OBJ_ERR_SYNTAX;
                break;
            }

            if (value.len >= 2u && value.ptr[0] == (uint8_t)'@') {
                ObjSlice var_slice;
                var_slice.ptr = value.ptr + 1u;
                var_slice.len = value.len - 1u;
                if (!parse_u64_slice(var_slice, &number) ||
                    number >= (uint64_t)OBJ_MAX_VARS) {
                    error = OBJ_ERR_SYNTAX;
                    break;
                }
                node.value_kind = (uint8_t)OBJ_VALUE_VAR;
                node.value_ref = (uint32_t)number;
            } else {
                if (!parse_u64_slice(value, &number)) {
                    error = OBJ_ERR_SYNTAX;
                    break;
                }
                node.value_kind = (uint8_t)OBJ_VALUE_LITERAL;
                node.literal_value = number;
            }

            if (slice_eq(cb, "-")) {
                node.callback_index = -1;
            } else if (cb.len >= 2u && cb.ptr[0] == (uint8_t)'c') {
                ObjSlice cb_slice;
                cb_slice.ptr = cb.ptr + 1u;
                cb_slice.len = cb.len - 1u;
                if (!parse_u64_slice(cb_slice, &number) ||
                    number >= (uint64_t)OBJ_MAX_CALLBACKS) {
                    error = OBJ_ERR_SYNTAX;
                    break;
                }
                node.callback_index = (int32_t)number;
            } else {
                error = OBJ_ERR_SYNTAX;
                break;
            }

            tmp.nodes[tmp.node_count] = node;
            ++tmp.node_count;
        }
    }

    rep.bytes_scanned = (uint32_t)len;
    rep.lines_scanned = lines;
    rep.nodes_registered = tmp.node_count;
    rep.source_hash = fnv_bytes(OBJ_FNV_OFFSET, input, len);
    if (error == OBJ_OK && !seen_header) {
        error = OBJ_ERR_SYNTAX;
    }
    if (error != OBJ_OK) {
        if (report != NULL) {
            *report = rep;
        }
        return error;
    }

    tmp.magic = OBJ_DESC_MAGIC;
    tmp.version = OBJ_DESC_VERSION;
    tmp.sealed = 1u;
    tmp.source_bytes = (uint32_t)len;
    tmp.source_hash = rep.source_hash;
    tmp.content_hash = desc_fingerprint(&tmp);
    *out = tmp;
    if (report != NULL) {
        *report = rep;
    }
    return OBJ_OK;
}

void obj_init_zero(ObjInit *init)
{
    if (init != NULL) {
        memset(init, 0, sizeof(*init));
    }
}

void obj_target_init(ObjTarget *target, uint32_t object_id)
{
    if (target != NULL) {
        memset(target, 0, sizeof(*target));
        target->magic = OBJ_TARGET_MAGIC;
        target->object_id = object_id;
    }
}

static int target_find_slot(const ObjTarget *target, const char *key)
{
    uint32_t i;
    for (i = 0u; i < target->slot_count; ++i) {
        if (strcmp(target->slots[i].key, key) == 0) {
            return (int)i;
        }
    }
    return -1;
}

ObjStatus obj_target_get(const ObjTarget *target, const char *key,
                         uint64_t *value)
{
    int index;
    if (target == NULL || key == NULL || value == NULL ||
        target->magic != OBJ_TARGET_MAGIC ||
        target->slot_count > OBJ_MAX_SLOTS) {
        return OBJ_ERR_ARG;
    }
    index = target_find_slot(target, key);
    if (index < 0) {
        return OBJ_ERR_MISSING_KEY;
    }
    *value = target->slots[index].value;
    return OBJ_OK;
}

static ObjStatus validate_target_object(const ObjTarget *target)
{
    if (target == NULL || target->magic != OBJ_TARGET_MAGIC ||
        target->slot_count > OBJ_MAX_SLOTS) {
        return OBJ_ERR_STALE_TARGET;
    }
    return OBJ_OK;
}

ObjStatus obj_binding_init(ObjBinding *binding, uint32_t binding_id,
                           const ObjDesc *desc)
{
    if (binding == NULL) {
        return OBJ_ERR_ARG;
    }
    memset(binding, 0, sizeof(*binding));
    if (binding_id == 0u || desc == NULL) {
        return OBJ_ERR_ARG;
    }
    if (!obj_desc_verify(desc)) {
        return OBJ_ERR_DESC;
    }
    binding->magic = OBJ_BINDING_MAGIC;
    binding->binding_id = binding_id;
    binding->desc = desc;
    return OBJ_OK;
}

ObjStatus obj_binding_attach(ObjBinding *binding, ObjTarget *target)
{
    if (binding == NULL || binding->magic != OBJ_BINDING_MAGIC ||
        binding->binding_id == 0u || !obj_desc_verify(binding->desc)) {
        return OBJ_ERR_ARG;
    }
    if (target == NULL || validate_target_object(target) != OBJ_OK) {
        return OBJ_ERR_ARG;
    }
    if (binding->target != NULL) {
        return OBJ_ERR_ARG;
    }
    if (target->lease_id != 0u) {
        return OBJ_ERR_TARGET_LEASED;
    }
    target->lease_id = binding->binding_id;
    binding->target = target;
    binding->target_revision = target->revision;
    return OBJ_OK;
}

static ObjStatus resolve_plan(const ObjDesc *desc, const ObjInit *init,
                              const ObjCallbacks *callbacks,
                              const ObjTarget *target, ObjPlanEntry *plan,
                              ObjBindReport *report, uint32_t *active_count,
                              uint32_t *callback_count)
{
    uint32_t i;
    uint32_t active = 0u;
    uint32_t cb_active = 0u;

    *active_count = 0u;
    *callback_count = 0u;
    if (desc == NULL || desc->magic != OBJ_DESC_MAGIC ||
        desc->version != OBJ_DESC_VERSION || desc->sealed != 1u ||
        desc->node_count > OBJ_MAX_NODES) {
        return OBJ_ERR_DESC;
    }
    report->descriptor_nodes_scanned = desc->node_count;
    if (desc_fingerprint(desc) != desc->content_hash) {
        return OBJ_ERR_DESC;
    }
    if (init == NULL || init->var_count > OBJ_MAX_VARS ||
        init->dyn_key_count > OBJ_MAX_DYN_KEYS) {
        return OBJ_ERR_INIT;
    }
    report->nodes_considered = desc->node_count;

    for (i = 0u; i < desc->node_count; ++i) {
        const ObjNode *node = &desc->nodes[i];
        ObjPlanEntry *entry = &plan[i];
        uint32_t j;
        int duplicate = 0;

        memset(entry, 0, sizeof(*entry));
        entry->callback_index = node->callback_index;
        entry->node_index = i;
        entry->active = 1u;

        if (node->key_kind == (uint8_t)OBJ_KEY_LITERAL) {
            if (!key_chars_valid(node->literal_key)) {
                return OBJ_ERR_DESC;
            }
            memcpy(entry->key, node->literal_key,
                   strlen(node->literal_key) + 1u);
        } else if (node->key_kind == (uint8_t)OBJ_KEY_DYNAMIC) {
            const char *dynamic_key;
            if (node->key_ref >= init->dyn_key_count ||
                node->key_ref >= OBJ_MAX_DYN_KEYS) {
                return OBJ_ERR_INIT;
            }
            dynamic_key = init->dyn_keys[node->key_ref];
            if (!key_chars_valid(dynamic_key)) {
                return OBJ_ERR_INIT;
            }
            memcpy(entry->key, dynamic_key, strlen(dynamic_key) + 1u);
            ++report->dynamic_keys_resolved;
        } else {
            return OBJ_ERR_DESC;
        }

        if (node->value_kind == (uint8_t)OBJ_VALUE_LITERAL) {
            entry->value = node->literal_value;
        } else if (node->value_kind == (uint8_t)OBJ_VALUE_VAR) {
            if (node->value_ref >= init->var_count ||
                node->value_ref >= OBJ_MAX_VARS) {
                return OBJ_ERR_INIT;
            }
            entry->value = init->vars[node->value_ref];
            ++report->dynamic_values_resolved;
        } else {
            return OBJ_ERR_DESC;
        }

        if (entry->callback_index >= 0) {
            int32_t cb_index = entry->callback_index;
            if ((uint32_t)cb_index >= OBJ_MAX_CALLBACKS) {
                return OBJ_ERR_CALLBACK;
            }
            if (callbacks == NULL ||
                (uint32_t)cb_index >= callbacks->count ||
                callbacks->count > OBJ_MAX_CALLBACKS ||
                callbacks->entries[cb_index].fn == NULL) {
                return OBJ_ERR_CALLBACK;
            }
        }

        for (j = 0u; j < i; ++j) {
            if (plan[j].active != 0u && strcmp(plan[j].key, entry->key) == 0) {
                plan[j].active = 0u;
                duplicate = 1;
            }
        }
        if (duplicate != 0) {
            report->nodes_superseded += 1u;
        }
    }

    for (i = 0u; i < desc->node_count; ++i) {
        if (plan[i].active != 0u) {
            ++active;
            if (plan[i].callback_index >= 0) {
                ++cb_active;
            }
        }
    }

    {
        uint32_t new_slots = 0u;
        for (i = 0u; i < desc->node_count; ++i) {
            if (plan[i].active != 0u &&
                target_find_slot(target, plan[i].key) < 0) {
                ++new_slots;
                if (target->slot_count + new_slots > OBJ_MAX_SLOTS) {
                    return OBJ_ERR_CAPACITY;
                }
            }
        }
    }

    *active_count = active;
    *callback_count = cb_active;
    report->callbacks_planned = cb_active;
    return OBJ_OK;
}

static void commit_plan(ObjTarget *target, ObjPlanEntry *plan,
                        uint32_t node_count, const ObjCallbacks *callbacks,
                        uint32_t binding_id, uint32_t apply_sequence,
                        uint32_t *written, uint32_t *invoked)
{
    uint32_t i;
    uint32_t writes = 0u;
    uint32_t callback_calls = 0u;
    uint32_t revision = target->revision + 1u;
    target->revision = revision;

    for (i = 0u; i < node_count; ++i) {
        ObjPlanEntry *entry = &plan[i];
        int index;
        ObjTargetSlot *slot;
        if (entry->active == 0u) {
            continue;
        }
        index = target_find_slot(target, entry->key);
        if (index < 0) {
            index = (int)target->slot_count;
            ++target->slot_count;
            memset(&target->slots[index], 0, sizeof(target->slots[index]));
            memcpy(target->slots[index].key, entry->key,
                   strlen(entry->key) + 1u);
        }
        slot = &target->slots[index];
        slot->value = entry->value;
        slot->write_sequence = revision;
        ++writes;

        if (entry->callback_index >= 0) {
            ObjBindEvent event;
            const ObjCallbackEntry *callback =
                &callbacks->entries[entry->callback_index];
            event.binding_id = binding_id;
            event.target_object_id = target->object_id;
            event.target_revision = revision;
            event.apply_sequence = apply_sequence;
            event.node_index = entry->node_index;
            event.key = entry->key;
            event.value = entry->value;
            callback->fn(callback->ctx, &event, target);
            ++callback_calls;
        }
    }
    *written = writes;
    *invoked = callback_calls;
}

static ObjStatus check_attached_target(const ObjBinding *binding,
                                       ObjTarget **target_out)
{
    ObjTarget *target = binding->target;
    if (target == NULL) {
        return OBJ_ERR_ARG;
    }
    if (target->magic != OBJ_TARGET_MAGIC ||
        target->slot_count > OBJ_MAX_SLOTS) {
        return OBJ_ERR_STALE_TARGET;
    }
    if (target->lease_id != binding->binding_id) {
        return OBJ_ERR_STALE_TARGET;
    }
    if (target->revision != binding->target_revision) {
        return OBJ_ERR_STALE_TARGET;
    }
    *target_out = target;
    return OBJ_OK;
}

ObjStatus obj_binding_apply(ObjBinding *binding, const ObjInit *init,
                            const ObjCallbacks *callbacks,
                            ObjBindReport *report)
{
    ObjBindReport local_report;
    ObjBindReport *rp = report != NULL ? report : &local_report;
    ObjPlanEntry plan[OBJ_MAX_NODES];
    ObjTarget *target;
    ObjStatus status;
    uint32_t active_count = 0u;
    uint32_t callback_count = 0u;
    uint32_t writes = 0u;
    uint32_t invoked = 0u;
    uint32_t next_sequence;

    memset(rp, 0, sizeof(*rp));
    if (binding == NULL || binding->magic != OBJ_BINDING_MAGIC ||
        binding->binding_id == 0u) {
        return OBJ_ERR_ARG;
    }
    rp->binding_id = binding->binding_id;
    if (binding->target != NULL) {
        rp->target_object_id = binding->target->object_id;
    }
    if (binding->busy != 0u) {
        return OBJ_ERR_BUSY;
    }
    status = check_attached_target(binding, &target);
    if (status != OBJ_OK) {
        return status;
    }

    binding->busy = 1u;
    status = resolve_plan(binding->desc, init, callbacks, target, plan, rp,
                          &active_count, &callback_count);
    if (status != OBJ_OK) {
        binding->busy = 0u;
        return status;
    }

    next_sequence = binding->apply_sequence + 1u;
    commit_plan(target, plan, binding->desc->node_count, callbacks,
                binding->binding_id, next_sequence, &writes, &invoked);
    binding->target_revision = target->revision;
    binding->target_epoch += 1u;
    binding->apply_sequence = next_sequence;
    rp->nodes_applied = active_count;
    rp->target_writes = writes;
    rp->callbacks_invoked = invoked;
    rp->target_epoch = binding->target_epoch;
    rp->apply_sequence = next_sequence;
    rp->source_bytes_scanned = 0u;
    binding->busy = 0u;
    return OBJ_OK;
}

ObjStatus obj_binding_replace_target(ObjBinding *binding,
                                     ObjTarget *new_target,
                                     const ObjInit *init,
                                     const ObjCallbacks *callbacks,
                                     ObjBindReport *report)
{
    ObjBindReport local_report;
    ObjBindReport *rp = report != NULL ? report : &local_report;
    ObjPlanEntry plan[OBJ_MAX_NODES];
    ObjTarget *old_target;
    ObjStatus status;
    uint32_t active_count = 0u;
    uint32_t callback_count = 0u;
    uint32_t writes = 0u;
    uint32_t invoked = 0u;
    uint32_t next_sequence;

    memset(rp, 0, sizeof(*rp));
    if (binding == NULL || binding->magic != OBJ_BINDING_MAGIC ||
        binding->binding_id == 0u || new_target == NULL) {
        return OBJ_ERR_ARG;
    }
    rp->binding_id = binding->binding_id;
    rp->target_object_id = new_target->object_id;
    if (binding->busy != 0u) {
        return OBJ_ERR_BUSY;
    }
    status = check_attached_target(binding, &old_target);
    if (status != OBJ_OK) {
        return status;
    }
    if (new_target == old_target) {
        return OBJ_ERR_ARG;
    }
    if (validate_target_object(new_target) != OBJ_OK) {
        return OBJ_ERR_ARG;
    }
    if (new_target->lease_id != 0u) {
        return OBJ_ERR_TARGET_LEASED;
    }

    binding->busy = 1u;
    status = resolve_plan(binding->desc, init, callbacks, new_target, plan, rp,
                          &active_count, &callback_count);
    if (status != OBJ_OK) {
        binding->busy = 0u;
        return status;
    }

    next_sequence = binding->apply_sequence + 1u;
    commit_plan(new_target, plan, binding->desc->node_count, callbacks,
                binding->binding_id, next_sequence, &writes, &invoked);
    old_target->lease_id = 0u;
    new_target->lease_id = binding->binding_id;
    binding->target = new_target;
    binding->target_revision = new_target->revision;
    binding->target_epoch += 1u;
    binding->apply_sequence = next_sequence;
    rp->nodes_applied = active_count;
    rp->target_writes = writes;
    rp->callbacks_invoked = invoked;
    rp->target_epoch = binding->target_epoch;
    rp->apply_sequence = next_sequence;
    rp->source_bytes_scanned = 0u;
    binding->busy = 0u;
    return OBJ_OK;
}

void obj_binding_close(ObjBinding *binding)
{
    if (binding == NULL || binding->magic != OBJ_BINDING_MAGIC ||
        binding->busy != 0u) {
        return;
    }
    if (binding->target != NULL &&
        binding->target->magic == OBJ_TARGET_MAGIC &&
        binding->target->lease_id == binding->binding_id) {
        binding->target->lease_id = 0u;
    }
    memset(binding, 0, sizeof(*binding));
}

ObjStatus obj_binding_view(const ObjBinding *binding, ObjView *view)
{
    ObjTarget *target;
    ObjStatus status;
    if (binding == NULL || view == NULL ||
        binding->magic != OBJ_BINDING_MAGIC) {
        return OBJ_ERR_ARG;
    }
    if (binding->busy != 0u) {
        return OBJ_ERR_BUSY;
    }
    status = check_attached_target(binding, &target);
    if (status != OBJ_OK) {
        return status;
    }
    view->binding = binding;
    view->binding_id = binding->binding_id;
    view->target_epoch = binding->target_epoch;
    return OBJ_OK;
}

ObjStatus obj_view_get(const ObjView *view, const char *key, uint64_t *value)
{
    const ObjBinding *binding;
    const ObjTarget *target;
    if (view == NULL || key == NULL || value == NULL ||
        view->binding == NULL) {
        return OBJ_ERR_ARG;
    }
    binding = view->binding;
    if (binding->magic != OBJ_BINDING_MAGIC ||
        binding->binding_id != view->binding_id ||
        binding->target_epoch != view->target_epoch) {
        return OBJ_ERR_STALE_VIEW;
    }
    target = binding->target;
    if (target == NULL || target->magic != OBJ_TARGET_MAGIC ||
        target->lease_id != binding->binding_id ||
        target->revision != binding->target_revision) {
        return OBJ_ERR_STALE_VIEW;
    }
    return obj_target_get(target, key, value);
}
