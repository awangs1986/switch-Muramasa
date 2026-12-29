/* Win64 only. Exercise the real imports and real guest-address argument
 * layout in an isolated process. No game files or running worker required. */
static int t24_selftest(void)
{
    B04PlatformCall call={0};
    static B04GuestThread fixture;
    const uint32_t out=B04_AUX_BASE+0x2000u, list=out+32u;
    unsigned checks=0, bad=0;
#define T24_CHECK(expr) do { ++checks; if (!(expr)) { ++bad; \
    fprintf(stderr,"T24 failed line=%d %s\n",__LINE__,#expr); } } while (0)
#define T24_QUERY(tok) do { b04_write32(g_esp+4u,(tok)); b04_write32(g_esp+8u,out); \
    do_get_exit_code_thread(&call); } while (0)
#define T24_WAIT(n,all) do { b04_write32(g_esp+4u,(n)); b04_write32(g_esp+8u,list); \
    b04_write32(g_esp+12u,(all)); b04_write32(g_esp+16u,0u); \
    do_wait_for_multiple_objects_impl(&call,NULL); } while (0)
    g_esp=B04_AUX_BASE+0x100u;
    B04GuestHandle *h=make_guest_handle(B04_HANDLE_THREAD);
    B04GuestHandle *ev=make_guest_handle(B04_HANDLE_EVENT);
    if (!h || !ev) return 0;
    fixture.used=1; fixture.token=h->token; fixture.id=1;
    h->thread=&fixture;
    T24_QUERY(h->token);
    T24_CHECK(g_eax==1u && b04_read32(out)==259u);
    b04_write32(list,ev->token);
    b04_write32(list+4u,h->token);
    ev->event_signaled=1;
    T24_WAIT(2,1);
    T24_CHECK(g_eax==258u && ev->event_signaled);
    T24_WAIT(2,0);
    T24_CHECK(g_eax==0 && !ev->event_signaled);
    T24_WAIT(2,0);
    T24_CHECK(g_eax==258u);
    fixture.exit_code=73;
    b04_thread_mark_finished(&fixture);
    T24_QUERY(h->token);
    T24_CHECK(g_eax==1u && b04_read32(out)==73u);
    T24_WAIT(2,0);
    T24_CHECK(g_eax==1u);
    T24_WAIT(2,0);
    T24_CHECK(g_eax==1u);
    ev->event_signaled=1;
    T24_WAIT(2,1);
    T24_CHECK(g_eax==0 && !ev->event_signaled);
    b04_thread_detach_handle(&fixture);
    T24_QUERY(h->token);
    T24_CHECK(g_eax==1u && b04_read32(out)==73u);
    T24_WAIT(2,0);
    T24_CHECK(g_eax==1u);
    uint32_t tok=h->token;
    close_guest_handle(h);
    T24_QUERY(tok);
    T24_CHECK(!g_eax && guest_last_error==6u);
    T24_QUERY(ev->token);
    T24_CHECK(!g_eax && guest_last_error==6u);
    close_guest_handle(ev);
    fprintf(stderr,"T24_SELFTEST checks=%u bad=%u\n",checks,bad);
#undef T24_WAIT
#undef T24_QUERY
#undef T24_CHECK
    return !bad;
}
