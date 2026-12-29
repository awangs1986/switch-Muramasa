#pragma once
#include <string.h>

/* PLANB T29-A: opt-in stronger reuse inside the existing T15 12-slot pool.
 * The marker is absent/off by default; malformed or extra-token content also
 * falls back to the original T15 path. No extra GPU memory is allocated. */
#define T29A_MARKER_PATH "sdmc:/muramasa/b04-t29a.txt"

static inline int t29a_marker_is_on(const char *token)
{
    if (!token) return 0;
    return !strcmp(token, "on") || !strcmp(token, "1");
}
