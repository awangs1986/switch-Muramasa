/* Native PNG/JPEG decoder for the B04 display-surface image loader
 * (PLANB NS1 playability, item 1).  One portable C implementation
 * (vendored stb_image.h, SIMD disabled) is linked into both the Win64
 * host and the Switch ARM64 NRO so M16 misses never fall back to the
 * slow lifted x86 libpng/libjpeg chain.
 *
 * Output is tightly packed BGRA8888 matching the engine's display
 * surfaces (little-endian 0xAARRGGBB):
 *   fmt 1      JPEG  -> B,G,R,0xFF
 *   fmt 7      PNG (color types 2/3/8-bit) -> B,G,R,0xFF
 *   fmt 0x101  PNG (color type 6/8-bit RGBA) -> B,G,R,A straight alpha
 *
 * Returns 1 on success: *out is malloc()'d (caller frees), *w/*h/*fmt
 * set.  Returns 0 for anything unsupported (non-PNG/JPEG, unusual bit
 * depth/color type, tRNS on non-alpha PNG, decode failure) so the caller
 * can fall back to the original lifted decoder before touching any guest
 * memory. */
#ifndef B04_IMAGE_STB_H
#define B04_IMAGE_STB_H

#include <stdint.h>

int b04_natimg_decode_stb(const uint8_t *src, unsigned n,
                          uint8_t **out, unsigned *w, unsigned *h,
                          unsigned *fmt);

#endif
