/* Included next to the native block matcher. Default off. */
typedef struct {
    uint32_t taken, checked, bad;
} T34GbalStats;

static unsigned t34_gbal_mode; /* 1: verify against normal call, 2: native */
static volatile uint32_t t34_gbal_taken, t34_gbal_checked, t34_gbal_bad;

static void t34_gbal_init(void)
{
#ifdef __SWITCH__
    FILE *f = fopen("sdmc:/muramasa/b04-t34-gbal.txt", "rb");
    char option[16] = {0};
    if (!f) return;
    if (fgets(option, sizeof option, f)) option[strcspn(option, "\r\n")] = 0;
    fclose(f);
    if (!strcmp(option, "verify")) t34_gbal_mode = 1u;
    if (!strcmp(option, "native")) t34_gbal_mode = 2u;
    if (t34_gbal_mode) b04_sw_evidence(t34_gbal_mode == 1u ?
        "T34_GBAL mode=verify" : "T34_GBAL mode=native");
#endif
}

void b04_t34_gbal_report(void)
{
    if (!t34_gbal_mode) return;
    char line[128];
    snprintf(line, sizeof line, "T34_GBAL_END mode=%u taken=%u checked=%u bad=%u",
             t34_gbal_mode, b04_p2_atomic_add(&t34_gbal_taken, 0u),
             b04_p2_atomic_add(&t34_gbal_checked, 0u),
             b04_p2_atomic_add(&t34_gbal_bad, 0u));
    b04_sw_evidence(line);
}

static int t34_gbal_ordinary(const uint8_t *base, uint32_t off, uint32_t span)
{
    if (off >= span - 1u) return 0;
    uint8_t c = base[off];
    if (c == 0 || c == '\r' || c == '\n') return 0;
    return c != '/' || (base[off + 1u] != '/' && base[off + 1u] != '*');
}

/* The reference executes after the same guest return-slot push. */
static int t34_gbal_verify_line(T34GbalStats *stats, uint32_t slot, uint32_t cursor)
{
    B04CpuState expected;
    memcpy(&expected, &g_b04_cpu, sizeof expected);
    expected.r_eax = 0u;
    expected.r_esp += 4u;
    const uint32_t ret_slot = g_esp;
    const int returned = b04_native_abi_call(0x00414730u, b04_config_line_scan);
    ++stats->checked;
    if (!returned || memcmp(&expected, &g_b04_cpu, sizeof expected) ||
        b04_read32(slot) != cursor || b04_read32(ret_slot) != 0x004146BDu)
        ++stats->bad;
    return returned;
}
