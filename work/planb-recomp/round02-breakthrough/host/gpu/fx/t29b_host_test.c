/* Host-only switch/fallback test for t29b_host.inc (no deko3d required). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define B04_T29B_TEST_STDIO 1
#include "t29b_host.inc"

int main(void) {
    const char *want = getenv("B04_T29B");
    int shadow = want && !strcmp(want, "shadow");
    uint8_t dst[16] = {0}, src[16] = {0};
    for (unsigned i = 0; i < 16u; ++i) { dst[i] = (uint8_t)i; src[i] = (uint8_t)(255u - i); }
    t29b_host_init();
    int ok = 1;
    if (shadow) {
        if (t29b_host.mode != 1u) ok = 0;
        if (!t29b_host_begin(2u, dst, src, 4u, 16u, 0u, 0u, 0u)) ok = 0;
        t29b_host_finish(dst);
        if (t29b_host.mode != 2u || t29b_host.fallbacks != 1u ||
            t29b_host.errors != 0u || t29b_host.checked != 0u) ok = 0;
        if (t29b_host_begin(2u, dst, src, 4u, 16u, 0u, 0u, 0u)) ok = 0;
    } else {
        if (t29b_host.mode != 0u) ok = 0;
        if (t29b_host_begin(2u, dst, src, 4u, 16u, 0u, 0u, 0u)) ok = 0;
    }
    printf("T29B_HOST_%s want=%s mode=%u fallbacks=%u errors=%u\n",
           ok ? "PASS" : "FAIL", shadow ? "shadow" : "off",
           t29b_host.mode, t29b_host.fallbacks, t29b_host.errors);
    return ok ? 0 : 1;
}
