#include "s38_shadow.h"
#include <string.h>

int s38_shadow_start(S38Shadow *s, const uint8_t *blob, size_t bytes,
                     uint32_t abi, uint32_t length, const uint8_t digest[32],
                     uint64_t generation)
{
    if (!s) return 0;
    memset(s, 0, sizeof *s);
    if (!generation || !s38_open(&s->plan, blob, bytes, abi, length, digest))
        return 0;
    s->generation = generation;
    s->active = 1;
    return 1;
}

void s38_shadow_invalidate(S38Shadow *s)
{
    if (!s || !s->active) return;
    s->plan = (S38Plan){0};
    s->generation = 0;
    s->active = 0;
    ++s->invalidated;
}

void s38_shadow_note(S38Shadow *s, uint64_t before, uint64_t after,
                     const S38Row *actual)
{
    S38Row predicted;
    if (!s || !s->active) return;
    if (!actual || !before || before != after || before != s->generation ||
        actual->kind < 1 || actual->kind > 4 || actual->context > 65535u ||
        actual->start >= actual->stop || actual->stop > actual->limit ||
        actual->limit > s->plan.source_size) {
        s38_shadow_invalidate(s);
        return;
    }
    if (!s38_find(&s->plan, actual->kind, actual->start, actual->limit,
                  actual->context, &predicted)) {
        ++s->missed;
        return;
    }
    ++s->checked;
    if (predicted.stop != actual->stop || predicted.result != actual->result) {
        ++s->mismatched;
        s38_shadow_invalidate(s);
    }
}
