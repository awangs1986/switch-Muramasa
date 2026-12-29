#include "ref_trace.h"
#include <string.h>

void ref_trace_init(RefTrace *t, int enabled)
{
    if (!t) return;
    memset(t, 0, sizeof(*t));
    t->enabled = enabled ? 1u : 0u;
    t->next_seq = 1u;
}

void ref_trace_reset(RefTrace *t)
{
    if (!t) return;
    uint32_t en = t->enabled;
    memset(t, 0, sizeof(*t));
    t->enabled = en;
    t->next_seq = 1u;
}

uint32_t ref_trace_map_obj(RefTrace *t, uint64_t raw_addr)
{
    if (!t || raw_addr == 0u) return 0u;
    for (uint32_t i = 0u; i < t->obj_map_count; ++i) {
        if (t->obj_map[i].raw_addr == raw_addr) {
            return t->obj_map[i].logical_id;
        }
    }
    if (t->obj_map_count >= REF_OBJ_MAP_CAP) {
        ++t->obj_map_overflow;
        return 0u;
    }
    uint32_t id = t->obj_map_count + 1u;
    t->obj_map[t->obj_map_count].raw_addr = raw_addr;
    t->obj_map[t->obj_map_count].logical_id = id;
    ++t->obj_map_count;
    return id;
}

int ref_trace_record(RefTrace *t, const RefEvent *ev)
{
    if (!t || !ev) return 0;
    if (!t->enabled) return 0;
    if (t->count >= REF_TRACE_CAP) {
        ++t->dropped_events;
        return 0;
    }
    RefEvent dst = *ev;
    dst.seq = t->next_seq++;
    t->events[t->count++] = dst;
    return 1;
}

uint64_t ref_trace_fnv64(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0u; i < len; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* Returns 1 when two events carry the exact same content fingerprint & byte
 * length but target distinct logical objects or call sites (T31 invariant:
 * never merge mutable side effects across distinct objects). */
int ref_trace_same_key_diff_obj(const RefEvent *a, const RefEvent *b)
{
    if (!a || !b) return 0;
    if (a->input_bytes != b->input_bytes) return 0;
    if (a->input_digest != b->input_digest) return 0;
    return (a->logical_obj_id != b->logical_obj_id) ||
           (a->caller_site != b->caller_site);
}

const RefEvent *ref_trace_at(const RefTrace *t, uint32_t index)
{
    if (!t || index >= t->count) return NULL;
    return &t->events[index];
}
