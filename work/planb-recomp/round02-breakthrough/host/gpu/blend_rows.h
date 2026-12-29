#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

enum { GW = 1024, GH = 576, MAX_LAYERS = 12 };
enum { SKIP=0, ADD=1, CURVE=2, LERP=3, TINT=4,
       ADD_SOLID=5, PAIR421=6, COPY32=7, ZERO32=8, USE_ALPHA=256 };

typedef struct {
    uint32_t mode, x, count, factor;
    uint32_t base, phase, step, aux;
} GpuRow;
typedef struct {
    uint32_t layers, reserved[3];
    GpuRow row[MAX_LAYERS][GH];
} Batch;
_Static_assert(sizeof(GpuRow)==32 && offsetof(Batch,row)==16, "std430 layout");

// base 是源池中的 32 位字索引。phase、step 是修正后的 16.16 值。
// ADD_SOLID 时 base 和 aux 直接存两个 0xAARRGGBB 颜色。
// 只接受无 32 位相位回绕的确定区间，负步长通过二进制补码写入。
static inline bool row_ok(GpuRow r, uint32_t pool_words) {
    if (!r.mode) return true;
    uint32_t op = r.mode & 255u;
    if ((r.mode & ~511u) || op < ADD || op > ZERO32 ||
        r.x >= GW || r.count == 0 || r.count > GW - r.x ||
        r.factor > 255u || ((r.mode & USE_ALPHA) && op > TINT)) return false;
    if (op == ZERO32 || op == ADD_SOLID) return true;
    int64_t step = r.step < 0x80000000u ? (int64_t)r.step :
                   (int64_t)r.step - 4294967296LL;
    int64_t last = (int64_t)r.phase + (r.count - 1u) * step;
    if (last < 0 || last > UINT32_MAX) return false;
    uint32_t high = (r.phase > (uint32_t)last ? r.phase : (uint32_t)last) >> 16;
    return r.base < pool_words && high < pool_words - r.base;
}

// 原运行时负责检查 VA、实际可读跨度、别名和生命周期。
// 把一行 PAGE 的最小连续源区间复制到独立池，禁止 CPU 逐像素重新采样。
// page 指向原页首，bytes 是从页首起已验证的可读字节数。
// 生产版对同一不可变区间去重，首版故意保留复制成本以便测量。
static inline bool pack_page(GpuRow *r, const uint8_t *page, size_t bytes,
                      uint32_t *pool, uint32_t cap, uint32_t *used) {
    if (!page || !pool || !r || !used || *used > cap ||
        r->count == 0 || r->count > GW) return false;
    int64_t step = r->step < 0x80000000u ? (int64_t)r->step :
                   (int64_t)r->step - 4294967296LL;
    int64_t end = (int64_t)r->phase + (r->count - 1u) * step;
    if (end < 0 || end > UINT32_MAX) return false;
    uint32_t a = r->phase >> 16, b = (uint32_t)end >> 16;
    uint32_t lo = a < b ? a : b, hi = a > b ? a : b;
    uint32_t n = hi - lo + 1u;
    if (hi >= bytes / 4u || n > cap - *used) return false;
    memcpy(pool + *used, page + 4u * lo, (size_t)n * 4u);
    r->base = *used;
    r->phase -= lo << 16;
    *used += n;
    return true;
}
