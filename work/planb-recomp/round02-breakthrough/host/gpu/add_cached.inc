#include <arm_neon.h>
static void add_cached_a2(uint8_t *dst, const uint8_t *delta, size_t bytes) {
    while (bytes >= 16u) {
        uint8x16_t d = vld1q_u8(dst);
        uint8x16_t a = vld1q_u8(delta);
        vst1q_u8(dst, vqaddq_u8(d, a));
        dst += 16;
        delta += 16;
        bytes -= 16;
    }
    while (bytes != 0u) {
        unsigned sum = (unsigned)*dst + *delta++;
        *dst++ = (uint8_t)(sum > 255u ? 255u : sum);
        --bytes;
    }
}
