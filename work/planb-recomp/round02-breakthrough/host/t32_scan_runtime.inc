/* Included after the T28 atomics. Index data is immutable after probe init. */
#include "t32_scan_index.h"

static B04T32Index t32_index;
static unsigned t32_mode; /* 0 off, 1 shadow, 2 on */
static volatile uint64_t t32_lookups, t32_hits, t32_used, t32_diffs;

static void t32_cfg_mount(void)
{
#ifdef __SWITCH__
    FILE *marker = fopen("sdmc:/muramasa/b04-t32-index.txt", "rb");
    char mode[16] = {0};
    if (!marker) return;
    if (fgets(mode, sizeof mode, marker)) mode[strcspn(mode, "\r\n")] = 0;
    fclose(marker);
    unsigned requested = !strcmp(mode, "shadow") ? 1u : !strcmp(mode, "on") ? 2u : 0u;
    if (!requested) return;
    uint64_t start = b04_now_ms();
    FILE *pack = fopen("sdmc:/muramasa/cache/t32/begin.idx", "rb");
    uint8_t *image = NULL;
    long size = 0;
    if (pack) {
        if (fseek(pack, 0, SEEK_END) == 0) size = ftell(pack);
        if (size > 0 && size <= T32_MAX_BYTES && fseek(pack, 0, SEEK_SET) == 0) {
            image = malloc((size_t)size);
            if (image && (fread(image, 1, (size_t)size, pack) != (size_t)size ||
                          fgetc(pack) != EOF || ferror(pack) ||
                          !t32_index_read(&t32_index, image, (size_t)size))) {
                free(image);
                image = NULL;
            }
        }
        fclose(pack);
    }
    if (image) t32_mode = requested; /* Retain the bounded immutable allocation. */
    char line[128];
    snprintf(line, sizeof line, "T32_INDEX_MOUNT mode=%u records=%u bytes=%ld ms=%llu",
             t32_mode, t32_index.count, image ? size : 0L,
             (unsigned long long)(b04_now_ms() - start));
    b04_sw_evidence(line);
#endif
}

static void t32_cfg_report(void)
{
    if (!t32_mode) return;
    char line[176];
    snprintf(line, sizeof line, "T32_INDEX mode=%u lookups=%llu hits=%llu used=%llu diffs=%llu",
             t32_mode, (unsigned long long)t28_cfg_ld64(&t32_lookups),
             (unsigned long long)t28_cfg_ld64(&t32_hits),
             (unsigned long long)t28_cfg_ld64(&t32_used),
             (unsigned long long)t28_cfg_ld64(&t32_diffs));
    b04_sw_evidence(line);
}
