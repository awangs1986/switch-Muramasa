/* Resolve only a complete live node, and keep its address for exactly this
 * visit. No cross-command cache: the VM can replace names and recycle nodes.
 * A short or split mapping takes the existing byte-accurate implementation. */
static volatile uint32_t t08_vm_checked, t08_vm_bad;
static uint32_t t08_word(const uint8_t *p)
{
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static int t08_match(const uint8_t *name, const uint8_t *key, uint32_t avail)
{
    /* Stay inside the name prefix before the first control fields. Long
     * names, ambiguous delimiters and split keys return -1 to the old path. */
    if (!key || !avail) return -1;
    const uint8_t *end = (const uint8_t *)memchr(name, 0, 128u);
    if (!end) return -1;
    if (*name && *name != *key) return 0;
    uint32_t n = (uint32_t)(end - name);
    if (avail <= n) return -1;
    if (memcmp(name, key, n)) return 0;
    uint8_t c = key[n];
    if (c == 0x81u) return avail > n + 1u ? key[n+1] == 0x40u : -1;
    return c == '(' || c == ' ' || c == 9u || c == 13u || c == 10u;
}

/* Answers for the read-only prefix of the existing native lookup. A match
 * that requires the interpreter always declines before touching state. */
static int t08_scan_node(uint32_t node, uint32_t key, const uint8_t *token,
                         uint32_t avail, uint32_t *next, int *action)
{
    if (b04_mem_bookkeeping || node > UINT32_MAX - 0x1eb7u ||
        b04_guest_read_avail(node) < 0x1eb8u) return 0;
    const uint8_t *p = b04_mem8_ptr(node);
    uint32_t type = t08_word(p+0x1c);
    *action = 0;
    if (type == 8u) {
        int match = t08_match(p+0x2c, token, avail);
        if (match < 0) return 0;
        if (match) {
            uint32_t kind = t08_word(p+4);
            *action = (kind == 0 || kind == 0x16 || kind == 0x11 ||
                       t08_word(p+0xdfc) >= t08_word(p+0xdf8)) ? 2 : 1;
        }
    }
    *next = t08_word(p+0x1eb4);
    if (b04_t08_flags & T08_VERIFY) {
        int reference = 0;
        if (b04_read32(node+0x1c) == 8u && b04_nat_lookup_node_matches(node,key)) {
            uint32_t kind = b04_read32(node+4);
            reference = (kind == 0 || kind == 0x16 || kind == 0x11 ||
                         b04_read32(node+0xdfc) >= b04_read32(node+0xdf8)) ? 2 : 1;
        }
        b04_p2_atomic_add(&t08_vm_checked,1);
        if (reference != *action || b04_read32(node+0x1eb4) != *next)
            b04_p2_atomic_add(&t08_vm_bad,1);
        return 0; /* original implementation determines all visible results */
    }
    return type == 8u ? 2 : 1;
}
