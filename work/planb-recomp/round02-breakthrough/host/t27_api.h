/* PLANB T27 combined diagnostic API (default OFF; marker/env gated). */
#ifndef B04_T27_API_H
#define B04_T27_API_H

#include <stddef.h>
#include <stdint.h>

enum {
    T27_PH_TEXT_465B10 = 0,
    T27_PH_SCRIPT_PATH_462600,
    T27_PH_SCRIPT_CALLBACK_462594,
    T27_PH_SCRIPT_EVAL_438820,
    T27_PH_OBJECT_PATH_44C6F0,
    T27_PH_OBJECT_FLAG_415DA0,
    T27_PH_WORKER_CMD,
    T27_PH_WORKER_LOOKUP,
    T27_PH_WORKER_TOKEN,
    T27_PH_WORKER_EXPR,
    T27_PH_WORKER_EXEC,
    T27_PH_WORKER_VALUE,
    T27_PH_WORKER_WAIT,
    T27_PH_SCRIPT_WAIT_40F7F0,
    T27_PH_CFG_FIND_4743A0,
    T27_PH_CFG_LINE_474420,
    T27_PH_CFG_PARSE_473280,
    T27_PH_CFG_BLOCK_474620,
    T27_PH_CFG_TOKENS_4746F0,
    T27_PH_CFG_APPLY_474920,
    T27_PH_FRAME_INIT_4497F0,
    T27_PH_FRAME_UPDATE_44B850,
    T27_PH_FRAME_PRESENT_44B510,
    T27_PH_FRAME_PRESENT2_44B700,
    T27_PH_FRAME_RENDER_489570,
    T27_PH_SCENE_RENDER_LIST_458A50,
    T27_PH_FRAME_UPDATE_A,
    T27_PH_FRAME_UPDATE_B,
    T27_PH_FRAME_UPDATE_C,
    T27_PH_FRAME_TIMER,
    T27_PH_PRESENT_RECTS,
    T27_PH_TRANSITION_45A160,
    T27_PH_TRANSITION2_45A290,
    T27_PH_WAIT_WMO,
    T27_PH_WAIT_WSO,
    T27_PH_WAIT_SLEEP,
    T27_PH_NPA_LOOKUP_401360,
    T27_PH_NPA_LOCK,
    T27_PH_NPA_ARCHIVE_GET,
    T27_PH_NPA_DIR_OPEN,
    T27_PH_NPA_DIR_READ,
    T27_PH_NPA_DIR_INDEX,
    T27_PH_NPA_MEMBER_LOOKUP,
    T27_PH_NPA_PAYLOAD_ALLOC,
    T27_PH_NPA_PAYLOAD_PATH,
    T27_PH_NPA_PAYLOAD_OPEN,
    T27_PH_NPA_PAYLOAD_SEEK,
    T27_PH_NPA_PAYLOAD_READ,
    T27_PH_NPA_PAYLOAD_CLOSE,
    T27_PH_NPA_DECRYPT,
    T27_PH_NPA_UNCOMPRESS,
    T27_PH_NPA_REWRITE,
    T27_PH_NPA_GUEST_ALLOC,
    T27_PH_NPA_GUEST_COPY,
    T27_PH_NPA_FREE,
    T27_PH_NPA_READ_MEMBER,
    T27_PH_IMG_464DD8,
    T27_PH_IMG_SOURCE,
    T27_PH_IMG_M16_LOAD,
    T27_PH_IMG_STBI_DECODE,
    T27_PH_IMG_DECODE_TOTAL,
    T27_PH_IMG_CONVERT,
    T27_PH_IMG_SURFACE_FILL,
    T27_PH_IMG_SURFACE_ALLOC,
    T27_PH_IMG_SURFACE_COPY,
    T27_PH_IMG_M16_FILL,
    T27_PH_COUNT
};

extern int b04_t27_on;

void b04_t27_init(void);
void b04_t27_flush(void);
void b04_t27_finish(void);
void b04_t27_enter(uint32_t phase, uint64_t arg0, uint64_t arg1, uint64_t arg2);
void b04_t27_leave(uint32_t phase);
void b04_t27_annotate(uint32_t phase, uint64_t arg0, uint64_t arg1, uint64_t arg2);
void b04_t27_unwind(void);
int b04_t27_t08_phase(unsigned id);
void b04_t27_img_begin(void);
void b04_t27_img_end(void);
int b04_t27_selftest(void);
int b04_t27_npa_orig_read(const char *path, uint64_t offset, void *buf, size_t len);
void b04_t27_npa_cache_init(void);
void b04_t27_npa_cache_report(void);
void b04_t27_npa_cache_close_all(void);
int b04_t27_npa_cache_enabled(void);
int b04_t27_npa_cached_read(const char *path, uint64_t offset, void *buf,
                            size_t len, uint32_t generation);
int b04_t27_npa_cache_selftest(const char *scratch_dir);
int b04_t27_img_decode(const uint8_t *src, unsigned n, uint8_t **out,
                       unsigned *w, unsigned *h, unsigned *fmt);
void b04_t27_img_cache_report(void);
void b04_t27_img_cache_clear(void);
int b04_t27_img_cache_selftest(void);

#define T27_ENTER(ph,a,b,c) do { if (b04_t27_on) b04_t27_enter((uint32_t)(ph),(uint64_t)(a),(uint64_t)(b),(uint64_t)(c)); } while (0)
#define T27_LEAVE(ph) do { if (b04_t27_on) b04_t27_leave((uint32_t)(ph)); } while (0)
#define T27_ANNOTATE(ph,a,b,c) do { if (b04_t27_on) b04_t27_annotate((uint32_t)(ph),(uint64_t)(a),(uint64_t)(b),(uint64_t)(c)); } while (0)
#endif /* B04_T27_API_H */
