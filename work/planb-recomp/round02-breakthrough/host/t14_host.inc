/* T14: skip generic import resolution and oversized evidence construction
 * only after the existing evidence array is full. A timer still reads the
 * host clock and each wait or release still invokes the same shim once.
 * Live target, ABI, stack shape and continuation are checked on every hit.
 */
static unsigned t14_host_mode;
static volatile uint64_t t14_host_used[3];
static uint8_t t14_host_ids[B04_BINDING_SLOTS];
static volatile uint32_t t14_host_hits[3],t14_host_checks,t14_host_bad;

static void t14_host_init(void)
{
    char selection[16]={0};
#ifdef __SWITCH__
    FILE *f=fopen("sdmc:/muramasa/b04-t14-host.txt","rb");
    if (f) {
        if (!fgets(selection,sizeof(selection),f)) selection[0]=0;
        selection[strcspn(selection,"\r\n")]=0;
        fclose(f);
    }
#else
    const char *v=getenv("B04_T14_HOST");
    if (v && strlen(v)<sizeof(selection)) memcpy(selection,v,strlen(v)+1);
#endif
    if (!strcmp(selection,"verify")) t14_host_mode=2;
    else if (!strcmp(selection,"native")) t14_host_mode=1;
}

static void t14_host_link(void)
{
    if (!t14_host_mode) return;
    for (unsigned i=0;i<b04_import_binding_count && i<B04_BINDING_SLOTS;++i) {
        const B04ImportBinding *b=b04_import_bindings+i;
        unsigned id=0;
        if (!b->symbol || !b->on_disk_value || b->on_disk_value>=0x00401000u) continue;
        if (!strcmp(b->symbol,"timeGetTime") && b->arg_bytes==0) id=25;
        if (!strcmp(b->symbol,"WaitForSingleObject") && b->arg_bytes==8) id=35;
        if (!strcmp(b->symbol,"ReleaseMutex") && b->arg_bytes==4) id=36;
        if (id && (unsigned)b04_symbol_lookup(b->symbol)==id) t14_host_ids[i]=(uint8_t)id;
    }
}

static int t14_host_call(uint32_t target,uint32_t saved_esp,uint32_t site)
{
    if (target>=0x00401000u || !site || g_pc || b04_mem_bookkeeping ||
        b04_pc_diag_active || b04_t04_on || watch_active || obj_watch_on ||
        startupinfo_watch_active || (site>=0x004d9ddau && site<=0x004d9f97u) ||
        result.platform_call_count<B04_MAX_PLATFORM_CALLS) return 0;
    const B04ImportBinding *b=find_binding_by_site(site);
    if (!b || target!=b->on_disk_value || g_esp>UINT32_MAX-12u ||
        g_esp+4u+b->arg_bytes!=saved_esp) return 0;
    unsigned slot=(unsigned)(b-b04_import_bindings);
    if (slot>=B04_BINDING_SLOTS) return 0;
    unsigned id=t14_host_ids[slot];
    if (!id || b04_read32(g_esp)!=b->return_va) return 0;
    if (t14_host_mode==2) {
        /* Never perform an effectful call twice. The full route is the
         * authority for GPR and wait results during verification. */
        unsigned old_id=(unsigned)b04_symbol_lookup(b->symbol);
        uint32_t exp=g_expected_ret;
        b04_platform_icall_impl(target,saved_esp,site);
        if (old_id!=id || g_pc || g_esp!=saved_esp || exp!=g_expected_ret)
            b04_p2_atomic_add(&t14_host_bad,1);
        b04_p2_atomic_add(&t14_host_hits[id==25?0:id==35?1:2],1);
        b04_p2_atomic_add(&t14_host_checks,1);
        return 1;
    }
    unsigned type=id==25?0:id==35?1:2;
    if (!t08_add(&t14_host_used[type],0)) t08_add(&t14_host_used[type],1);
    b04_liveness_bump();
    ++result.platform_call_total;
    result.boundary_site=result.stop_site=result.stop_pc=site;
    result.target_raw=target;
    result.saved_esp=saved_esp;
    result.esp_at_stop=g_esp;
    result.iat_slot=b->iat_slot;
    result.dll=b->dll;
    result.symbol=b->symbol;
    result.on_disk_value=target;
    result.binding_found=1;
    b04_last_symbol=b->symbol;
    b04_last_site=site;
    b04_call_ring_push(b->symbol);
    B04PlatformCall scratch;
    /* These three shims only write local evidence fields. They receive
     * exactly the original arguments. Do not widen this set without an
     * audit of all accesses to scratch, including error branches. */
    scratch.site=site;
    scratch.return_address=b->return_va;
    scratch.esp_at_call=g_esp;
    scratch.symbol=b->symbol;
    if (id==25) do_get_tick_count(&scratch);
    else b04_symbol_run((int)id,&scratch,b->symbol);
    g_esp+=4u+b->arg_bytes;
    result.last_success_pc=b->return_va;
    result.last_success_what="platform_call_return";
    result.last_success_aux=site;
    return 1;
}

static void t14_host_report(void)
{
    if (!t14_host_mode) return;
    char line[196];
    snprintf(line,sizeof(line),"T14_HOST mode=%u verify=%u bad=%u clock_check=%u wait_check=%u release_check=%u native_mask=%u cookie_ret=%d watch_closed=%d",
        t14_host_mode,b04_p2_atomic_add(&t14_host_checks,0),b04_p2_atomic_add(&t14_host_bad,0),
        b04_p2_atomic_add(&t14_host_hits[0],0),b04_p2_atomic_add(&t14_host_hits[1],0),
        b04_p2_atomic_add(&t14_host_hits[2],0),
        (t08_add(&t14_host_used[0],0)?1u:0u)|(t08_add(&t14_host_used[1],0)?2u:0u)|
        (t08_add(&t14_host_used[2],0)?4u:0u),result.cookie_final_ret_seen,
        result.watch_closed_at_cookie_ret);
    t08_emit(line);
}
