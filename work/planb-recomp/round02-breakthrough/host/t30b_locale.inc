/* PLANB T30-B: opt-in equivalent implementation of the CRT locale ownership
 * update that sits at 0x004D5E1B inside the lifted range of
 * b04_crt_free_cleanup (0x004D5D8F..0x004D5E59).
 *
 * Default OFF: marker sdmc:/muramasa/b04-t30b-locale.txt (Switch) or
 * B04_T30B_LOCALE (Win64).  When absent, b04_untranslated_call() keeps its
 * original dispatch path and the missing entry still stops with UNTRANS.
 *
 * Why this is exact: the full original body is already present, unreachable,
 * at the tail of generated b04_crt_free_cleanup (after loc_004D5E17's ret).
 * Its ABI and control flow are:
 *
 *   EAX = &slot (ptd + 0x6C), EDI = new locale pointer, ESI = caller's PTD.
 *   if (slot == NULL) return EAX=0;
 *   old = *slot;
 *   if (old == new) return EAX=new;             // no refcount change
 *   *slot = new;
 *   b04_freeptd(new);                           // increments new references
 *   if (old != NULL) {
 *       b04_crt_free_cleanup(old);              // decrements old references
 *       if (*old == 0 && old != 0x00533620)     // static default sentinel
 *           b04_crt_free_block(old);
 *   }
 *   return EAX=new;                             // callee restores ESI
 *
 * The 0x004D5EB2 return address is the caller's continuation; this shim pops
 * it exactly like the generated `esp += 4; return`, preserves ESI/EDI and
 * leaves the nested calls with the original stack arguments/continuations.
 */
#ifndef B04_T30B_LOCALE_INC
#define B04_T30B_LOCALE_INC

#define T30B_LOCALE_TARGET         0x004D5E1Bu
#define T30B_LOCALE_DEFAULT_STATIC 0x00533620u
#define T30B_LOCALE_SITE_FREEPTD   0x004D5D09u
#define T30B_LOCALE_SITE_CLEANUP   0x004D5D8Fu
#define T30B_LOCALE_SITE_FREEBLOCK 0x004D5BC9u
#define T30B_LOCALE_RET_FREEPTD    0x004D5E32u
#define T30B_LOCALE_RET_CLEANUP    0x004D5E3Du
#define T30B_LOCALE_RET_FREEBLOCK  0x004D5E51u

static int t30b_locale_mode = -1;
static int t30b_locale_banner;
static int t30b_locale_reported;
static volatile uint64_t t30b_locale_calls;
static volatile uint64_t t30b_locale_swaps;
static volatile uint64_t t30b_locale_equal;
static volatile uint64_t t30b_locale_null_slot;
static volatile uint64_t t30b_locale_inc_calls;
static volatile uint64_t t30b_locale_cleanup_calls;
static volatile uint64_t t30b_locale_freeblock_calls;
static volatile uint64_t t30b_locale_errors;

static uint64_t t30b_locale_add64(volatile uint64_t *p, uint64_t v)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedExchangeAdd64((volatile LONG64 *)p, (LONG64)v);
#else
    return __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}

static uint64_t t30b_locale_ld64(const volatile uint64_t *p)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedCompareExchange64((volatile LONG64 *)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

int b04_t30b_locale_enabled(void)
{
    if (t30b_locale_mode < 0) {
        int on = 0;
#ifdef __SWITCH__
        FILE *f = fopen("sdmc:/muramasa/b04-t30b-locale.txt", "rb");
        if (f != NULL) {
            char buf[16] = {0};
            if (fgets(buf, sizeof(buf), f) != NULL) {
                buf[strcspn(buf, "\r\n \t")] = 0;
                on = buf[0] != 0 && buf[0] != '0' && strcmp(buf, "off") != 0;
            }
            fclose(f);
        }
#else
        const char *v = getenv("B04_T30B_LOCALE");
        on = v != NULL && v[0] != 0 && v[0] != '0' && strcmp(v, "off") != 0;
#endif
        t30b_locale_mode = on ? 1 : 0;
        if (on && !t30b_locale_banner) {
            static const char msg[] = "T30B_LOCALE mode=native target=004d5e1b";
            fprintf(stderr, "%s\n", msg);
            fflush(stderr);
#ifndef B04_T30B_NO_EVIDENCE
            b04_sw_evidence(msg);
#endif
            t30b_locale_banner = 1;
        }
    }
    return t30b_locale_mode;
}

/* Call one original cdecl callee with the same manual continuation and
 * argument slots the lifted body uses.  Generated callees consume the
 * continuation themselves; the cdecl caller then drops the argument slot. */
static int t30b_locale_call1(uint32_t address, void (*fn)(void),
                             uint32_t arg, uint32_t continuation)
{
    b04_push32(&g_esp, arg);
    b04_push32(&g_esp, continuation);
    if (!b04_native_abi_call(address, fn)) {
        t30b_locale_add64(&t30b_locale_errors, 1ull);
        return 0;
    }
    g_esp += 4u; /* pop the cdecl argument slot; callee popped continuation */
    return 1;
}

/* Folded original body at 0x004D5E1B.  EAX/EDI carry the register ABI; ESI is
 * intentionally untouched, matching push esi / pop esi in the original. */
static void t30b_locale_updatetlocinfo_body(void)
{
    uint32_t slot = g_eax;
    uint32_t newv = g_edi;
    uint32_t oldv;
    uint32_t entry_esp = g_esp;

    t30b_locale_add64(&t30b_locale_calls, 1ull);
    if (slot == 0u) {
        /* test eax,eax; je 0x4D5E56 -> xor eax,eax; ret */
        t30b_locale_add64(&t30b_locale_null_slot, 1ull);
        g_eax = 0u;
        g_esp = entry_esp + 4u;
        return;
    }
    oldv = b04_read32(slot);
    if (oldv == newv) {
        /* cmp esi,edi; je 0x4D5E52 -> mov eax,edi; pop esi; ret */
        t30b_locale_add64(&t30b_locale_equal, 1ull);
        g_eax = newv;
        g_esp = entry_esp + 4u;
        return;
    }
    t30b_locale_add64(&t30b_locale_swaps, 1ull);
    b04_write32(slot, newv);
    if (!t30b_locale_call1(T30B_LOCALE_SITE_FREEPTD, b04_freeptd,
                           newv, T30B_LOCALE_RET_FREEPTD)) return;
    t30b_locale_add64(&t30b_locale_inc_calls, 1ull);
    if (oldv != 0u) {
        if (!t30b_locale_call1(T30B_LOCALE_SITE_CLEANUP, b04_crt_free_cleanup,
                               oldv, T30B_LOCALE_RET_CLEANUP)) return;
        t30b_locale_add64(&t30b_locale_cleanup_calls, 1ull);
        if (b04_read32(oldv) == 0u && oldv != T30B_LOCALE_DEFAULT_STATIC) {
            if (!t30b_locale_call1(T30B_LOCALE_SITE_FREEBLOCK, b04_crt_free_block,
                                   oldv, T30B_LOCALE_RET_FREEBLOCK)) return;
            t30b_locale_add64(&t30b_locale_freeblock_calls, 1ull);
        }
    }
    g_eax = newv;
    g_esp = entry_esp + 4u;
}

/* Hook called by b04_untranslated_call before the generated dispatch table.
 * Returns 1 only when the independent switch is ON and this exact target was
 * executed; otherwise the original UNTRANS path is untouched. */
int b04_t30b_try_untranslated(uint32_t target)
{
    if (target != T30B_LOCALE_TARGET) return 0;
    if (!b04_t30b_locale_enabled()) return 0;
    t30b_locale_updatetlocinfo_body();
    return (g_pc == 0u) ? 1 : 0;
}

void b04_t30b_locale_report(void)
{
    char line[320];
    if (t30b_locale_reported) return;
    if (t30b_locale_mode <= 0) return;
    if (t30b_locale_ld64(&t30b_locale_calls) == 0ull) return;
    t30b_locale_reported = 1;
    snprintf(line, sizeof(line),
             "T30B_LOCALE_REPORT calls=%llu swaps=%llu equal=%llu null_slot=%llu "
             "inc_calls=%llu cleanup_calls=%llu freeblock_calls=%llu errors=%llu "
             "target=004d5e1b",
             (unsigned long long)t30b_locale_ld64(&t30b_locale_calls),
             (unsigned long long)t30b_locale_ld64(&t30b_locale_swaps),
             (unsigned long long)t30b_locale_ld64(&t30b_locale_equal),
             (unsigned long long)t30b_locale_ld64(&t30b_locale_null_slot),
             (unsigned long long)t30b_locale_ld64(&t30b_locale_inc_calls),
             (unsigned long long)t30b_locale_ld64(&t30b_locale_cleanup_calls),
             (unsigned long long)t30b_locale_ld64(&t30b_locale_freeblock_calls),
             (unsigned long long)t30b_locale_ld64(&t30b_locale_errors));
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
#ifndef B04_T30B_NO_EVIDENCE
    b04_sw_evidence(line);
#endif
}

#endif /* B04_T30B_LOCALE_INC */
