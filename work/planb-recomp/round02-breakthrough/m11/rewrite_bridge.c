/* PC builder only. Use the runtime's CP936-aware rewrite verbatim. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../b04_horizontal.h"

void b04_sw_evidence(const char *unused) { (void)unused; }

#ifdef _WIN32
#define M11_EXPORT __declspec(dllexport)
#else
#define M11_EXPORT
#endif
M11_EXPORT uint32_t m11_rewrite_abi(void) { return B04_HORIZONTAL_CACHE_ABI; }

M11_EXPORT uint32_t m11_rewrite(const uint8_t *src, uint32_t n, void *out, uint32_t cap)
{
    if (!src || !n || !out || !b04_horizontal_enabled()) return 0;
    uint8_t *copy = (uint8_t *)malloc(n);
    if (!copy) return 0;
    memcpy(copy, src, n);
    /* The caller has already checked the basename. Only this predicate in
     * the runtime depends on the path, never the actual replacement rules. */
    copy = b04_horizontal_rewrite_script("m11.nss", copy, &n, NULL);
    if (!copy || n > cap) { free(copy); return 0; }
    memcpy(out, copy, n);
    free(copy);
    return n;
}
