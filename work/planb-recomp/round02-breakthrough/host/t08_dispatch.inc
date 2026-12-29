/* Immutable PE metadata. Dynamic thunks keep the existing thunk resolver. */
static int t08_ids[B04_BINDING_SLOTS];
static volatile uint32_t t08_dispatch_checks, t08_empty_checks, t08_dispatch_bad;
static void t08_link_imports(void)
{
    if (!(b04_t08_flags & T08_DISPATCH)) return;
    for (unsigned i = 0; i < b04_import_binding_count && i < B04_BINDING_SLOTS; ++i) {
        const char *name = b04_import_bindings[i].symbol;
        if (name) t08_ids[i] = b04_symbol_lookup(name);
    }
}

static int t08_named_call(B04PlatformCall *pc, const char *name,
                          const B04ImportBinding *binding)
{
    if ((b04_t08_flags & T08_DISPATCH) && binding && binding->symbol == name) {
        unsigned i = (unsigned)(binding - b04_import_bindings);
        if (i < B04_BINDING_SLOTS && t08_ids[i] > 0) {
            int id = t08_ids[i];
            if (b04_t08_flags & T08_VERIFY) {
                b04_p2_atomic_add(&t08_dispatch_checks,1);
                if (id != b04_symbol_lookup(name)) b04_p2_atomic_add(&t08_dispatch_bad,1);
            } else return dispatch_named_symbol_with_id(pc,name,&id);
        }
    }
    return dispatch_named_symbol(pc,name);
}

/* The frame iterator invokes eight methods per object. An empty method at
 * 454BD0 sets EAX=-1 and pops only the return word. Never assume all object
 * slots are empty. Check the live target on every call. Retain the original
 * dispatcher while collecting initial records, during watches and on any
 * unrecognised call site. The original PUSHes and caller cleanup stay live. */
static int t08_empty_site(uint32_t site)
{
    switch (site) {
    case 0x44b96a: case 0x44b979: case 0x44b98a: case 0x44b9a2:
    case 0x44b9ba: case 0x44b9d2: case 0x44b9ea: case 0x44ba17:
        return 1;
    default: return 0;
    }
}

static int t08_empty_action(uint32_t saved, uint32_t site)
{
    if (!t08_empty_site(site) || g_pc || b04_pc_diag_active || b04_mem_bookkeeping ||
        obj_watch_on || startupinfo_watch_active || g_esp + 8u != saved ||
        result.platform_call_count < sizeof(result.platform_calls)/sizeof(result.platform_calls[0]) ||
        find_binding_by_site(site) != NULL) return 0;
    uint32_t ret = b04_read32(g_esp);
    if (ret != site + 2u) return 0;
    if (b04_t08_flags & T08_VERIFY) {
        uint32_t old_sp = g_esp, expected = g_expected_ret;
        b04_platform_icall_impl(0x454bd0u,saved,site);
        b04_p2_atomic_add(&t08_empty_checks,1);
        if (g_eax != UINT32_MAX || g_esp != old_sp+4u || g_pc ||
            g_insn_pc != 0x454bd0u || g_expected_ret != expected)
            b04_p2_atomic_add(&t08_dispatch_bad,1);
        return 1;
    }
    b04_liveness_bump();
    ++result.platform_call_total;
    ++result.dispatcher_steps;
    result.boundary_site = result.stop_site = result.stop_pc = site;
    result.target_raw = result.stop_target = 0x454bd0u;
    result.saved_esp = saved;
    result.dispatcher_used = 1;
    B04_SET_PC(0x454bd0u);
    g_eax = UINT32_MAX;
    g_esp += 4u;
    result.last_success_pc = ret;
    result.last_success_what = "guest_code_indirect_return";
    result.last_success_aux = 0x454bd0u;
    return 1;
}
