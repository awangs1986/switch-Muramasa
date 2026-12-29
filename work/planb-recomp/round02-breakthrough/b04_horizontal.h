/*
 * b04_horizontal.h - runtime horizontal-text mode for the B04 harness.
 *
 * Upstream reference: https://github.com/HIllya51/MuramasaHorizontal
 *
 * That project ships *no* engine patch.  Its whole mechanism is:
 *   1. rewrite the story scripts (.nss, filenames starting with 'm') so the
 *      ADV calls resolve to the horizontal wrappers that already exist in the
 *      shipped `function.nss` (TypeBeginCI -> TypeBeginHI, SetTextEXC ->
 *      SetTextEXH, SetFwC -> SetFwH, ...; all names in the table are the same
 *      length, so the rewrite is a pure token substitution), and
 *   2. redirect `nss.npa` reads to a repacked archive that contains those
 *      rewritten scripts.
 *
 * This module does (1) at the archive-member boundary inside our runtime, so
 * the game directory stays read-only and both the Win64 harness and the
 * Switch NRO get the same layout.  (2) is unnecessary here because the same
 * bytes are served straight into guest memory.
 *
 * The horizontal wrappers in `function.nss` carry the actual layout: font
 * "黑体" instead of "@黑体" (no GDI '@' rotated face), LoadText widths
 * 500/520 x 150 with 28 px leading instead of a 550 px vertical column, text
 * origin (286, 449) instead of (170, 75), and the bottom bar textures
 * boxH/boxTH instead of the vertical boxCC/boxCT columns.
 */
#ifndef B04_HORIZONTAL_H
#define B04_HORIZONTAL_H

#include <stdint.h>

/* Increment on any change to CP936 token boundaries or replacement rules.
 * Both the Windows pack builder and the two runtime hosts use this value. */
#define B04_HORIZONTAL_CACHE_ABI 1u
int b04_h_story_script(const char *path);

/* 1 = horizontal mode.  Win64: B04_HORIZONTAL (default 1).  Switch:
 * sdmc:/muramasa/b04-vertical.txt present disables it.  Latched once. */
void b04_horizontal_prefix_filter(int enabled);
int b04_horizontal_enabled(void);

/* 1 = the glyph backends force upright horizontal glyphs for an '@'
 * (vertical) face request.  Off by default: the horizontal ADV scripts never
 * ask for '@', and the remaining '@' users are the vertical choice strips
 * that pre-rotate glyphs on purpose.  B04_FONT_UPRIGHT=1 enables it. */
int b04_horizontal_font_upright(void);

/* Human-readable mode description, for the one startup line. */
const char *b04_horizontal_source(void);

/* Print exactly one HORIZONTAL=... banner (idempotent). */
void b04_horizontal_banner(void);

/* Rewrite one archive member when it is a story script.  Returns the block
 * to serve: the same pointer when nothing changed, otherwise a new allocation
 * the caller owns (the old block is freed by this function).  `size` is
 * updated to the new member length.  The rewrite can grow by one byte per
 * SetTextA() call (SetTextA -> SetTextAH), so it never relies on in-place
 * expansion. */
uint8_t *b04_horizontal_rewrite_script(const char *guest_path, uint8_t *bytes,
                                       uint32_t *size, unsigned *changes_out);

#endif /* B04_HORIZONTAL_H */
