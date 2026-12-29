#include "t39_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned g_checks;
static unsigned g_real_show_calls;

static void check(int cond, const char *msg)
{
    ++g_checks;
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        exit(1);
    }
}

static int fake_real_show(void *ctx, uint32_t text_id, const char *text)
{
    (void)ctx; (void)text_id; (void)text;
    ++g_real_show_calls;
    return 0;
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static size_t build_s0_s4_pack(uint8_t *out, size_t cap, ScriptRequirements *req)
{
    static const char text[] = "FIRST_LINE";
    uint32_t str_len = (uint32_t)sizeof(text);
    uint32_t count = 5u;
    size_t total = SP_HEADER_SIZE + count * SP_ROW_SIZE + str_len;
    check(total <= cap, "pack buffer large enough");
    memset(out, 0, total);
    memcpy(out, "SP35", 4u);
    put_u32(out + 4u, 1u);   /* version */
    put_u32(out + 8u, 1u);   /* semantics */
    put_u32(out + 12u, 936u);/* encoding */
    put_u32(out + 16u, 1u);  /* rewrite rule */
    put_u32(out + 20u, SP_STATE | SP_TEXT | SP_INPUT);
    put_u32(out + 24u, 64u); /* original bytes */
    put_u32(out + 28u, 64u); /* converted bytes */
    put_u32(out + 32u, count);
    put_u32(out + 36u, str_len);
    for (uint32_t i = 0u; i < 32u; ++i) out[40u + i] = (uint8_t)(0xA0u + i);

    uint8_t *r = out + SP_HEADER_SIZE;
    /* S0: SP_READ slot 0 */
    put_u32(r + 0u, SP_READ); put_u32(r + 4u, 0u); put_u32(r + 8u, 0u); put_u32(r + 12u, 0u);
    /* S1: SP_JUMP_FALSE -> S4 (byte offset 4*16=64) */
    r += 16u;
    put_u32(r + 0u, SP_JUMP_FALSE); put_u32(r + 4u, 64u); put_u32(r + 8u, 8u); put_u32(r + 12u, 8u);
    /* S2: SP_SHOW str offset 0 */
    r += 16u;
    put_u32(r + 0u, SP_SHOW); put_u32(r + 4u, 0u); put_u32(r + 8u, 16u); put_u32(r + 12u, 16u);
    /* S3: SP_WAIT_INPUT */
    r += 16u;
    put_u32(r + 0u, SP_WAIT_INPUT); put_u32(r + 4u, 0u); put_u32(r + 8u, 24u); put_u32(r + 12u, 24u);
    /* S4: SP_RETURN */
    r += 16u;
    put_u32(r + 0u, SP_RETURN); put_u32(r + 4u, 0u); put_u32(r + 8u, 32u); put_u32(r + 12u, 32u);

    memcpy(out + SP_HEADER_SIZE + count * SP_ROW_SIZE, text, str_len);
    memset(req, 0, sizeof(*req));
    req->encoding = 936u;
    req->rewrite_version = 1u;
    req->capabilities = SP_STATE | SP_TEXT | SP_INPUT;
    memcpy(req->source_id, out + 40u, 32u);
    return total;
}

int main(void)
{
    uint8_t pack[512];
    ScriptRequirements req;
    size_t plen = build_s0_s4_pack(pack, sizeof(pack), &req);
    char line[320];

    /* 1. Mode OFF: never mounts, never dispatches */
    {
        T39Session s;
        g_real_show_calls = 0u;
        t39_session_init(&s, T39_MODE_OFF, fake_real_show, NULL);
        check(t39_session_mount(&s, pack, plen, &req, 1u, 1u, 100u, 1u) == 0, "off skips mount");
        check(s.stats.preflight_fallback == 1u && g_real_show_calls == 0u, "off zero side effects");
        t39_format_report(&s, "off", line, sizeof(line));
        printf("%s\n", line);
        t39_session_close(&s);
    }

    /* 2. Mode SHADOW: executes natively against recorder, ZERO real engine calls */
    {
        T39Session s;
        g_real_show_calls = 0u;
        t39_session_init(&s, T39_MODE_SHADOW, fake_real_show, NULL);
        check(t39_session_mount(&s, pack, plen, &req, 2u, 1u, 200u, 1u) == 1, "shadow mounts");
        check(t39_session_run(&s, 1u, 16u) == VM_WAIT_INPUT, "shadow stops at wait");
        check(s.stats.show_cmds == 1u && s.stats.shadow_cmds == 2u &&
              s.stats.native_cmds == 0u && g_real_show_calls == 0u,
              "shadow never hits real engine");
        check(t39_session_advance(&s, VM_DEFAULT_INPUT_MASK) == 1, "shadow single advance");
        check(t39_session_run(&s, 1u, 16u) == VM_DONE, "shadow finishes");
        check(s.stats.native_steps > 0u && s.stats.ref_scan_count == 0u && s.stats.ref_eval_count == 0u,
              "shadow native>0 ref_scan=0 ref_eval=0");
        t39_format_report(&s, "shadow", line, sizeof(line));
        printf("%s\n", line);
        t39_session_close(&s);
    }

    /* 3. Mode NATIVE: full 4-layer slice (first line -> wait -> single advance -> done) */
    {
        T39Session s;
        g_real_show_calls = 0u;
        t39_session_init(&s, T39_MODE_NATIVE, fake_real_show, NULL);
        check(t39_session_mount(&s, pack, plen, &req, 3u, 1u, 300u, 1u) == 1, "native mounts");
        check(t39_session_run(&s, 1u, 16u) == VM_WAIT_INPUT, "native stops at wait");
        /* Repeated step while waiting must NOT double-dispatch */
        check(t39_session_run(&s, 1u, 16u) == VM_WAIT_INPUT, "native stays waiting");
        check(g_real_show_calls == 1u && s.stats.show_cmds == 1u &&
              s.stats.native_cmds == 2u && s.stats.visible_lines == 1u,
              "native exactly one visible show command");
        check(t39_session_advance(&s, VM_DEFAULT_INPUT_MASK) == 1, "native single advance");
        check(t39_session_advance(&s, VM_DEFAULT_INPUT_MASK) == 0, "native duplicate advance ignored");
        check(t39_session_run(&s, 1u, 16u) == VM_DONE, "native reaches done");
        check(s.stats.native_steps > 0u && s.stats.ref_scan_count == 0u && s.stats.ref_eval_count == 0u,
              "native native>0 ref_scan=0 ref_eval=0");
        t39_format_report(&s, "native", line, sizeof(line));
        printf("%s\n", line);
        t39_session_close(&s);
    }

    /* 4. Missing pack fallback in NATIVE mode */
    {
        T39Session s;
        g_real_show_calls = 0u;
        t39_session_init(&s, T39_MODE_NATIVE, fake_real_show, NULL);
        check(t39_session_mount(&s, NULL, 0u, &req, 4u, 1u, 400u, 1u) == 0, "missing pack falls back");
        check(s.stats.fallback_missing_pack == 1u && g_real_show_calls == 0u, "missing pack zero side effects");
        t39_format_report(&s, "missing", line, sizeof(line));
        printf("%s\n", line);
        t39_session_close(&s);
    }

    printf("T39_RUNTIME_TEST PASS checks=%u\n", g_checks);
    return 0;
}
