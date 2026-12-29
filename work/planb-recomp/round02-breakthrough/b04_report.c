/*
 * B04-crt-locks report.
 *
 * This report is deliberately scoped to the bounded continuation: it prints
 * the raw original-run observations and separates synthetic self-checks from
 * actual original startup instructions.  It does not claim to reach the
 * asset archive.
 */
#include "b04_report.h"
#include "b04_layout.h"
#include "host/t14_capture.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    unsigned checks;
    unsigned failed;
    char first_failure[160];
    char failed_names[24][64];
} Checks;

static const char *status_name(B04StopStatus status)
{
    switch (status) {
    case B04_STOP_NONE: return "NONE";
    case B04_STOP_EXTERNAL_IAT: return "EXTERNAL_IAT";
    case B04_STOP_UNSUPPORTED_API: return "UNSUPPORTED_API";
    case B04_STOP_UNSUPPORTED_HOST_API: return "UNSUPPORTED_HOST_API";
    case B04_STOP_PLATFORM_ERROR: return "PLATFORM_ERROR";
    case B04_STOP_INVALID_MEMORY: return "INVALID_MEMORY";
    case B04_STOP_UNTRANSLATED_BRANCH: return "UNTRANSLATED_BRANCH";
    case B04_STOP_UNSUPPORTED_CRT: return "UNSUPPORTED_CRT";
    case B04_STOP_RETURNED_WITHOUT_CONTINUATION: return "RETURNED_WITHOUT_CONTINUATION";
    case B04_STOP_COMPLETED: return "COMPLETED";
    case B04_STOP_MILESTONE: return "MILESTONE";
    default: return "UNKNOWN";
    }
}

const char *b04_status_name(B04StopStatus status)
{
    return status_name(status);
}

const char *b04_stop_reason(B04StopStatus status)
{
    switch (status) {
    case B04_STOP_UNSUPPORTED_CRT:
        return "next substantive original CRT-internal call is outside the platform boundary and is not translated in this pass";
    case B04_STOP_UNSUPPORTED_API:
        return "no host implementation for the requested guest-visible API";
    default:
        return status_name(status);
    }
}

static void check(Checks *c, int cond, const char *name)
{
    ++c->checks;
    if (!cond) {
        ++c->failed;
        fprintf(stderr, "CHECKFAIL %s\n", name);
        if (c->first_failure[0] == '\0') {
            snprintf(c->first_failure, sizeof(c->first_failure), "%s", name);
        }
    }
}

static int str_eq(const char *a, const char *b)
{
    return a != NULL && b != NULL && strcmp(a, b) == 0;
}

static const B04PlatformCall *find_site(const B04RunResult *got, uint32_t site)
{
    for (unsigned i = 0; i < got->platform_call_count; ++i) {
        if (got->platform_calls[i].site == site) {
            return &got->platform_calls[i];
        }
    }
    return NULL;
}

static const B04PlatformCall *find_file(const B04RunResult *got,
                                        const char *op, const char *name)
{
    for (unsigned i = 0; i < got->platform_call_count; ++i) {
        const B04PlatformCall *pc = &got->platform_calls[i];
        if (pc->file_op != NULL && strcmp(pc->file_op, op) == 0 &&
            strstr(pc->file_requested, name) != NULL) {
            return pc;
        }
    }
    return NULL;
}

static const B04PlatformCall *find_symbol(const B04RunResult *got,
                                          const char *symbol)
{
    for (unsigned i = 0; i < got->platform_call_count; ++i) {
        if (str_eq(got->platform_calls[i].symbol, symbol)) {
            return &got->platform_calls[i];
        }
    }
    return NULL;
}

static int in_guest_thunk_range(uint32_t va)
{
    return va >= B04_THUNK_BASE &&
           va < B04_THUNK_BASE + B04_THUNK_STRIDE * 64u;
}

static int note_seen(const B04RunResult *got, uint32_t pc)
{
    for (unsigned i = 0; i < got->pc_note_count; ++i) {
        if (got->pc_notes[i].pc == pc) {
            return 1;
        }
    }
    unsigned bit=b04_init_bit(pc);
    return bit && got->pc_note_count==B04_MAX_PC_NOTES &&
           (b04_late_init_mask()&bit)!=0;
}

static int trace_seen(const B04RunResult *got, uint32_t tag_pc)
{
    for (unsigned i = 0; i < got->stack_trace_count; ++i) {
        if (got->stack_traces[i].tag_pc == tag_pc) {
            return 1;
        }
    }
    return 0;
}

int b04_report(const B04RunResult *got, const B04ReportContext *ctx,
               B04EmitFn emit, void *emit_ctx)
{
    Checks checks = {0};
    char line[4096];

    snprintf(line, sizeof(line),
             "{\"platform\":\"%s\",\"event\":\"run_observation\","
             "\"stack_top\":\"0x%08" PRIx32 "\","
             "\"cookie_before\":\"0x%08" PRIx32 "%08" PRIx32 "\","
             "\"cookie_after\":\"0x%08" PRIx32 "%08" PRIx32 "\","
             "\"guest_entry\":\"0x%08" PRIx32 "\","
             "\"counts_as_original_startup\":true}\n",
             ctx->platform, ctx->stack_top,
             ctx->cookie_before_hi, ctx->cookie_before_lo,
             ctx->cookie_after_hi, ctx->cookie_after_lo,
             (uint32_t)B04_ENTRY_VA);
    emit(emit_ctx, line);

    for (unsigned i = 0; i < got->pc_note_count; ++i) {
        const B04PcNote *n = &got->pc_notes[i];
        snprintf(line, sizeof(line),
                 "{\"platform\":\"%s\",\"event\":\"pc_note\",\"seq\":%u,"
                 "\"pc\":\"0x%08" PRIx32 "\",\"what\":\"%s\"}\n",
                 ctx->platform, n->seq, n->pc, n->what ? n->what : "");
        emit(emit_ctx, line);
    }

    for (unsigned i = 0; i < got->stack_trace_count; ++i) {
        const B04StackTrace *t = &got->stack_traces[i];
        char slots[512];
        size_t used = 0;
        slots[0] = '\0';
        for (unsigned k = 0; k < B04_STACK_TRACE_SLOTS; ++k) {
            if ((t->valid_mask & (1u << k)) == 0u) {
                continue;
            }
            int n = snprintf(slots + used, sizeof(slots) - used,
                             "%s\"0x%08" PRIx32 "\"", used ? "," : "",
                             t->dwords[k]);
            if (n < 0 || (size_t)n >= sizeof(slots) - used) {
                break;
            }
            used += (size_t)n;
        }
        snprintf(line, sizeof(line),
                 "{\"platform\":\"%s\",\"event\":\"stack_trace\",\"seq\":%u,"
                 "\"tag_pc\":\"0x%08" PRIx32 "\","
                 "\"eax\":\"0x%08" PRIx32 "\",\"ebx\":\"0x%08" PRIx32 "\","
                 "\"ecx\":\"0x%08" PRIx32 "\",\"edx\":\"0x%08" PRIx32 "\","
                 "\"esi\":\"0x%08" PRIx32 "\",\"edi\":\"0x%08" PRIx32 "\","
                 "\"ebp\":\"0x%08" PRIx32 "\",\"esp\":\"0x%08" PRIx32 "\","
                 "\"seh_ebp\":\"0x%08" PRIx32 "\",\"valid_mask\":\"0x%08" PRIx32 "\","
                 "\"esp_dwords\":[%s]}\n",
                 ctx->platform, t->seq, t->tag_pc,
                 t->reg_eax, t->reg_ebx, t->reg_ecx, t->reg_edx, t->reg_esi, t->reg_edi,
                 t->reg_ebp, t->reg_esp, t->reg_seh_ebp, t->valid_mask, slots);
        emit(emit_ctx, line);
    }

    for (unsigned i = 0; i < got->fp_state_count; ++i) {
        const B04FpState *f = &got->fp_states[i];
        snprintf(line, sizeof(line),
                 "{\"platform\":\"%s\",\"event\":\"fp_state\",\"seq\":%u,"
                 "\"tag_pc\":\"0x%08" PRIx32 "\","
                 "\"control_word\":\"0x%04" PRIx16 "\","
                 "\"status_word\":\"0x%04" PRIx16 "\","
                 "\"mxcsr\":\"0x%08" PRIx32 "\","
                 "\"fp_top\":%d,\"fp_cmp\":%d,\"fp_cc\":\"0x%04" PRIx16 "\"}\n",
                 ctx->platform, f->seq, f->tag_pc, f->control_word,
                 f->status_word, f->mxcsr, f->fp_top, f->fp_cmp, f->fp_cc);
        emit(emit_ctx, line);
    }

    {
    unsigned guest_ret_limit = got->guest_ret_count;
    if (guest_ret_limit > B04_MAX_GUEST_RETS) {
        guest_ret_limit = B04_MAX_GUEST_RETS;
    }
    for (unsigned i = 0; i < guest_ret_limit; ++i) {
        const B04GuestRet *r = &got->guest_rets[i];
        snprintf(line, sizeof(line),
                 "{\"platform\":\"%s\",\"event\":\"guest_ret\",\"seq\":%u,"
                 "\"ret_va\":\"0x%08" PRIx32 "\",\"target\":\"0x%08" PRIx32 "\","
                 "\"expected\":\"0x%08" PRIx32 "\",\"matched\":%s,"
                 "\"esp_before\":\"0x%08" PRIx32 "\",\"esp_after\":\"0x%08" PRIx32 "\","
                 "\"ebp_after\":\"0x%08" PRIx32 "\"}\n",
                 ctx->platform, r->seq, r->ret_va, r->target, r->expected,
                 r->matched ? "true" : "false", r->esp_before, r->esp_after,
                 r->ebp_after);
        emit(emit_ctx, line);
    }
    }

    for (unsigned i = 0; i < got->platform_call_count; ++i) {
        const B04PlatformCall *pc = &got->platform_calls[i];
        snprintf(line, sizeof(line),
                 "{\"platform\":\"%s\",\"event\":\"platform_call\",\"seq\":%u,"
                 "\"site\":\"0x%08" PRIx32 "\",\"iat_slot\":\"0x%08" PRIx32 "\","
                 "\"symbol\":\"%s\",\"dll\":\"%s\",\"abi_kind\":%u,"
                 "\"supported\":%s,\"target_ok\":%s,\"return_ok\":%s,"
                 "\"stack_delta_ok\":%s,\"semantic_ok\":%s,"
                 "\"via_guest_thunk\":%s,\"proc_thunk_va\":\"0x%08" PRIx32 "\","
                 "\"return_address\":\"0x%08" PRIx32 "\","
                 "\"guest_sp_at_call\":\"0x%08" PRIx32 "\","
                 "\"guest_sp_after\":\"0x%08" PRIx32 "\","
                 "\"eax_before\":\"0x%08" PRIx32 "\",\"eax_after\":\"0x%08" PRIx32 "\","
                 "\"on_disk_value\":\"0x%08" PRIx32 "\","
                 "\"tls_index\":\"0x%08" PRIx32 "\",\"tls_value\":\"0x%08" PRIx32 "\","
                 "\"fls_index\":\"0x%08" PRIx32 "\",\"fls_value\":\"0x%08" PRIx32 "\","
                 "\"fls_callback\":\"0x%08" PRIx32 "\","
                 "\"arg0_va\":\"0x%08" PRIx32 "\",\"arg0_range\":\"%s\","
                 "\"file_op\":\"%s\",\"file_requested\":\"%s\","
                 "\"file_resolved\":\"%s\",\"file_handle\":\"0x%08" PRIx32 "\","
                 "\"file_bytes\":%u,\"file_offset\":%u,\"file_approved\":%s,"
                 "\"guest_ptr\":\"0x%08" PRIx32 "\",\"heap_token_out\":\"0x%08" PRIx32 "\","
                 "\"module_name\":\"%s\",\"guest_module_token\":\"0x%08" PRIx32 "\","
                 "\"proc_symbol\":\"%s\",\"source\":\"%s\"}\n",
                 ctx->platform, i + 1u, pc->site, pc->iat_slot,
                 pc->symbol ? pc->symbol : "", pc->dll ? pc->dll : "",
                 (unsigned)pc->abi_kind,
                 pc->supported ? "true" : "false",
                 pc->target_ok ? "true" : "false",
                 pc->return_address_ok ? "true" : "false",
                 pc->stack_delta_ok ? "true" : "false",
                 pc->semantic_ok ? "true" : "false",
                 pc->via_guest_thunk ? "true" : "false", pc->proc_thunk_va,
                 pc->return_address, pc->esp_at_call, pc->esp_after,
                 pc->eax_before, pc->eax_after, pc->on_disk_value,
                 pc->tls_index, pc->tls_value, pc->fls_index, pc->fls_value,
                 pc->fls_callback, pc->arg0_va, pc->arg0_range ? pc->arg0_range : "",
                 pc->file_op ? pc->file_op : "",
                 pc->file_op ? pc->file_requested : "",
                 pc->file_op ? pc->file_resolved : "",
                 pc->file_op ? pc->file_handle : 0u,
                 pc->file_op ? pc->file_bytes : 0u,
                 pc->file_op ? pc->file_offset : 0u,
                 pc->file_op ? (pc->file_approved ? "true" : "false") : "false",
                 pc->guest_ptr, pc->heap_token_out, pc->module_name,
                 pc->guest_module_token, pc->proc_symbol,
                 pc->source ? pc->source : "");
        emit(emit_ctx, line);
    }

    for (unsigned i = 0; i < got->resolved_iat_count; ++i) {
        const B04ResolvedIat *r = &got->resolved_iat[i];
        snprintf(line, sizeof(line),
                 "{\"platform\":\"%s\",\"event\":\"resolved_loaded_iat\","
                 "\"index\":%u,\"slot\":\"0x%08" PRIx32 "\","
                 "\"on_disk_value\":\"0x%08" PRIx32 "\","
                 "\"resolved_thunk_va\":\"0x%08" PRIx32 "\","
                 "\"symbol\":\"%s\",\"dll\":\"%s\","
                 "\"native_lo\":\"0x%08" PRIx32 "\",\"native_hi\":\"0x%08" PRIx32 "\","
                 "\"guest_callable\":%s,\"on_disk_retained\":%s,"
                 "\"source\":\"%s\"}\n",
                 ctx->platform, r->index, r->iat_slot, r->on_disk_value,
                 r->resolved_thunk_va, r->symbol, r->dll,
                 (uint32_t)r->native, (uint32_t)(r->native >> 32),
                 in_guest_thunk_range(r->resolved_thunk_va) ? "true" : "false",
                 (r->on_disk_value != r->resolved_thunk_va) ? "true" : "false",
                 r->source ? r->source : "");
        emit(emit_ctx, line);
    }

    for (unsigned i = 0; i < got->critical_section_count; ++i) {
        const B04CriticalSectionRecord *r = &got->critical_sections[i];
        snprintf(line, sizeof(line),
                 "{\"platform\":\"%s\",\"event\":\"critical_section\","
                 "\"index\":%u,\"guest_va\":\"0x%08" PRIx32 "\","
                 "\"spin_count\":\"0x%08" PRIx32 "\",\"initialized\":%s,"
                 "\"deleted\":%s,\"owner_thread\":\"0x%08" PRIx32 "\","
                 "\"recursion\":%u,\"enter_count\":%u,\"leave_count\":%u,"
                 "\"error\":%s,\"native_kind\":\"%s\",\"source\":\"%s\"}\n",
                 ctx->platform, r->index, r->guest_va, r->spin_count,
                 r->initialized ? "true" : "false",
                 r->deleted ? "true" : "false", r->owner_thread,
                 r->recursion, r->enter_count, r->leave_count,
                 r->error ? "true" : "false",
                 r->native ? "native_or_backend_state" : "none",
                 r->source ? r->source : "");
        emit(emit_ctx, line);
    }

    for (unsigned i = 0; i < got->crt_alloc_count; ++i) {
        const B04CrtAllocRecord *r = &got->crt_allocs[i];
        snprintf(line, sizeof(line),
                 "{\"platform\":\"%s\",\"event\":\"crt_alloc\",\"index\":%u,"
                 "\"nmemb\":%u,\"element_size\":%u,\"requested_size\":%u,"
                 "\"guest_va\":\"0x%08" PRIx32 "\",\"guest_size\":%u,"
                 "\"zeroed\":%s,\"overflow\":%s,\"native_lo\":\"0x%08" PRIx32 "\","
                 "\"native_hi\":\"0x%08" PRIx32 "\",\"source\":\"%s\"}\n",
                 ctx->platform, r->index, r->nmemb, r->element_size,
                 r->requested_size, r->guest_va, r->guest_size,
                 r->zeroed ? "true" : "false", r->overflow ? "true" : "false",
                 (uint32_t)r->native_ptr, (uint32_t)(r->native_ptr >> 32),
                 r->source ? r->source : "");
        emit(emit_ctx, line);
    }

    snprintf(line, sizeof(line),
             "{\"platform\":\"%s\",\"event\":\"crt_locks_state\","
             "\"fls_init_entered\":%s,"
             "\"crt_lock_init_callee_entered\":%s,"
             "\"crt_lock_init_callee_returned\":%s,"
             "\"mtinit_entered\":%s,\"mtinit_done\":%s,"
             "\"critical_sections\":%u,"
             "\"fls_alloc_call_returned\":%s,\"fls_set_call_returned\":%s,"
             "\"fls_index\":\"0x%08" PRIx32 "\",\"ptd_guest_ptr\":\"0x%08" PRIx32 "\","
             "\"initptd_stop_hit\":%s,"
             "\"fls_lookup_fallback_taken\":%s,\"fls_selected\":%s,"
             "\"tls_fallback_selected\":%s,"
             "\"fls_exports_resolved_count\":%d}\n",
             ctx->platform,
             got->fls_init_entered ? "true" : "false",
             got->crt_lock_init_callee_entered ? "true" : "false",
             got->crt_lock_init_callee_returned ? "true" : "false",
             got->mtinit_entered ? "true" : "false",
             got->mtinit_done ? "true" : "false",
             got->critical_section_count,
             got->fls_alloc_call_returned ? "true" : "false",
             got->fls_set_call_returned ? "true" : "false",
             got->fls_index_after_alloc, got->ptd_guest_ptr,
             got->initptd_stop_hit ? "true" : "false",
             got->fls_lookup_fallback_taken ? "true" : "false",
             got->fls_selected ? "true" : "false",
             got->tls_fallback_selected ? "true" : "false",
             got->fls_exports_resolved_count);
    emit(emit_ctx, line);

    {
        char before_hex[2 * 0x60 + 1];
        char after_hex[2 * 0x60 + 1];
        unsigned n = got->worker_ctx_size < 0x60u ? got->worker_ctx_size : 0x60u;
        for (unsigned i = 0; i < n; ++i) {
            static const char hx[] = "0123456789abcdef";
            before_hex[i * 2] = hx[got->worker_ctx_before[i] >> 4];
            before_hex[i * 2 + 1] = hx[got->worker_ctx_before[i] & 0x0f];
            after_hex[i * 2] = hx[got->worker_ctx_after_init[i] >> 4];
            after_hex[i * 2 + 1] = hx[got->worker_ctx_after_init[i] & 0x0f];
        }
        before_hex[n * 2] = '\0';
        after_hex[n * 2] = '\0';
        snprintf(line, sizeof(line),
                 "{\"platform\":\"%s\",\"event\":\"worker_context\","
                 "\"call_site\":\"0x%08" PRIx32 "\",\"callee\":\"0x%08" PRIx32 "\","
                 "\"guest_va\":\"0x%08" PRIx32 "\",\"size\":%u,"
                 "\"before_valid\":%s,\"after_init_valid\":%s,"
                 "\"after_tid_valid\":%s,"
                 "\"before_nonzero\":%u,\"after_init_nonzero\":%u,"
                 "\"after_tid_nonzero\":%u,"
                 "\"changed_init_bytes\":%u,\"changed_tid_bytes\":%u,"
                 "\"first_dword_before\":\"0x%08" PRIx32 "\","
                 "\"first_dword_after_init\":\"0x%08" PRIx32 "\","
                 "\"first_dword_after_tid\":\"0x%08" PRIx32 "\","
                 "\"field_14_before\":\"0x%08" PRIx32 "\","
                 "\"field_14_after\":\"0x%08" PRIx32 "\","
                 "\"field_5c_before\":\"0x%08" PRIx32 "\","
                 "\"field_5c_after\":\"0x%08" PRIx32 "\","
                 "\"field_68_before\":\"0x%08" PRIx32 "\","
                 "\"field_68_after\":\"0x%08" PRIx32 "\","
                 "\"field_6c_before\":\"0x%08" PRIx32 "\","
                 "\"field_6c_after\":\"0x%08" PRIx32 "\","
                 "\"field_70_before\":\"0x%08" PRIx32 "\","
                 "\"field_70_after\":\"0x%08" PRIx32 "\","
                 "\"byte_c8_after\":\"0x%02" PRIx32 "\","
                 "\"byte_14b_after\":\"0x%02" PRIx32 "\","
                 "\"bytes_before_first_0x60\":\"%s\","
                 "\"bytes_after_init_first_0x60\":\"%s\"}\n",
                 ctx->platform, B04_INITPTD_CALL_SITE, B04_INITPTD_VA,
                 got->worker_ctx_va, got->worker_ctx_size,
                 got->worker_ctx_before_valid ? "true" : "false",
                 got->worker_ctx_after_init_valid ? "true" : "false",
                 got->worker_ctx_after_tid_valid ? "true" : "false",
                 got->worker_ctx_before_nonzero,
                 got->worker_ctx_after_init_nonzero,
                 got->worker_ctx_after_tid_nonzero,
                 got->worker_ctx_changed_init_bytes,
                 got->worker_ctx_changed_tid_bytes,
                 got->worker_ctx_first_dword_before,
                 got->worker_ctx_first_dword_after_init,
                 got->worker_ctx_first_dword_after_tid,
                 got->ptd_field_14_before, got->ptd_field_14_after,
                 got->ptd_field_5c_before, got->ptd_field_5c_after,
                 got->ptd_field_68_before, got->ptd_field_68_after,
                 got->ptd_field_6c_before, got->ptd_field_6c_after,
                 got->ptd_field_70_before, got->ptd_field_70_after,
                 got->ptd_byte_c8_after, got->ptd_byte_14b_after,
                 before_hex, after_hex);
        emit(emit_ctx, line);
    }

    snprintf(line, sizeof(line),
             "{\"platform\":\"%s\",\"event\":\"stop\",\"status\":\"%s\","
             "\"stop_site\":\"0x%08" PRIx32 "\",\"stop_pc\":\"0x%08" PRIx32 "\","
             "\"stop_target\":\"0x%08" PRIx32 "\","
             "\"invalid_address\":\"0x%08" PRIx32 "\","
             "\"platform_error_code\":\"0x%08" PRIx32 "\","
             "\"last_success_pc\":\"0x%08" PRIx32 "\","
             "\"last_success_what\":\"%s\","
             "\"return_address\":\"0x%08" PRIx32 "\","
             "\"guest_esp\":\"0x%08" PRIx32 "\",\"guest_ebp\":\"0x%08" PRIx32 "\","
             "\"guest_eax\":\"0x%08" PRIx32 "\",\"guest_esi\":\"0x%08" PRIx32 "\","
             "\"platform_calls\":%u,\"guest_rets\":%u,"
             "\"cookie_final_ret_seen\":%s,\"seh_prolog_ret_seen\":%s,"
             "\"dispatcher_used\":%s,\"dispatcher_steps\":%u,"
             "\"stop_reason\":\"%s\"}\n",
             ctx->platform, status_name(got->status),
             got->stop_site, got->stop_pc, got->stop_target,
             got->invalid_address, got->platform_error_code,
             got->last_success_pc, got->last_success_what ? got->last_success_what : "",
             got->return_address, got->guest_esp, got->guest_ebp,
             got->guest_eax, got->guest_esi,
             got->platform_call_count, got->guest_ret_count,
             got->cookie_final_ret_seen ? "true" : "false",
             got->seh_prolog_ret_seen ? "true" : "false",
             got->dispatcher_used ? "true" : "false", got->dispatcher_steps,
             got->stop_reason ? got->stop_reason : "");
    emit(emit_ctx, line);

    /* ---- checks: actual original per-thread-init milestone ---- */
    check(&checks, got->caller_continuation_entered, "caller_continuation_entered");
    check(&checks, got->startup_entered, "startup_entered");
    check(&checks, got->version_branch_taken, "version_branch_taken");
    check(&checks, got->version_fields_read, "version_fields_read");
    check(&checks, got->heapcreate_returned, "heapcreate_returned");
    check(&checks, got->fls_init_entered, "fls_init_entered");
    check(&checks, got->crt_lock_init_callee_entered,
          "crt_lock_init_callee_entered");
    check(&checks, got->crt_lock_init_callee_returned,
          "crt_lock_init_callee_returned");
    check(&checks, got->mtinit_entered, "mtinit_entered");
    check(&checks, got->mtinit_done, "mtinit_done");
    check(&checks, got->critical_section_count >= 14u,
          "lock_table_initialized_from_pe_flags");
    {
        unsigned spin_ok = 0u;
        for (unsigned i = 0; i < got->critical_section_count; ++i) {
            const B04CriticalSectionRecord *r = &got->critical_sections[i];
            check(&checks, r->ever_initialized && !r->error,
                  "critical_section_initialized");
            if (r->spin_count == 0xfa0u) {
                ++spin_ok;
            }
        }
        check(&checks, spin_ok >= 14u,
              "crt_lock_sections_initialized_with_spin_count");
    }
    check(&checks, got->resolved_iat_count == 4u, "four_loaded_iat_slots_resolved");
    for (unsigned i = 0; i < got->resolved_iat_count; ++i) {
        const B04ResolvedIat *r = &got->resolved_iat[i];
        check(&checks, in_guest_thunk_range(r->resolved_thunk_va),
              "loaded_iat_value_is_guest_thunk");
        check(&checks, r->on_disk_value != r->resolved_thunk_va,
              "on_disk_value_retained_separately");
    }
    check(&checks, got->fls_alloc_call_returned, "fls_alloc_call_returned");
    check(&checks, got->fls_set_call_returned, "fls_set_call_returned");
    check(&checks, got->fls_index_after_alloc != 0xFFFFFFFFu,
          "fls_index_valid");
    check(&checks, got->ptd_guest_ptr >= B04_GUEST_HEAP_BASE &&
                   got->ptd_guest_ptr < B04_GUEST_HEAP_BASE + B04_GUEST_HEAP_SIZE,
          "ptd_pointer_in_bounded_guest_heap");

    /* The original call at 0x4da29c now enters and returns from the
     * translated original callee 0x4d9e62. */
    check(&checks, got->initptd_entered, "initptd_original_callee_entered");
    check(&checks, got->initptd_returned, "initptd_original_callee_returned");
    check(&checks, got->initptd_funclet_entered, "initptd_original_funclet_entered");
    check(&checks, got->worker_ctx_before_valid, "worker_ctx_before_captured");
    check(&checks, got->worker_ctx_after_init_valid, "worker_ctx_after_init_captured");
    check(&checks, got->worker_ctx_after_tid_valid, "worker_ctx_after_tid_captured");
    check(&checks, got->worker_ctx_size == 0x214u, "worker_ctx_size_0x214");
    check(&checks, got->worker_ctx_changed_init_bytes > 0u,
          "worker_ctx_written_by_original_initptd");
    check(&checks, got->worker_ctx_first_dword_before == 0u,
          "worker_ctx_first_dword_zero_before");
    check(&checks, got->worker_ctx_first_dword_after_init == 0u,
          "worker_ctx_first_dword_untouched_by_initptd");
    check(&checks, got->worker_ctx_after_tid_valid && got->worker_ctx_changed_tid_bytes > 0u,
          "worker_ctx_written_by_following_thread_store");
    check(&checks, got->ptd_field_14_after == 1u, "ptd_refcount_written_1");
    check(&checks, got->ptd_field_5c_after == 0x005337C0u,
          "ptd_field_5c_written_from_original_immediate");
    check(&checks, got->ptd_field_68_after == 0x005330F0u,
          "ptd_field_68_written_from_original_immediate");
    check(&checks, got->ptd_field_6c_after == 0x00533620u,
          "ptd_field_6c_written_from_original_global");
    check(&checks, got->ptd_field_70_after == 1u,
          "ptd_field_70_written_from_original_edi");
    check(&checks, got->ptd_byte_c8_after == 0x43u,
          "ptd_byte_c8_written_0x43");
    check(&checks, got->ptd_byte_14b_after == 0x43u,
          "ptd_byte_14b_written_0x43");
    {
        const B04PlatformCall *tid = find_site(got, 0x004DA2A3u);
        check(&checks, tid != NULL &&
                       tid->source_raw == got->worker_ctx_first_dword_after_tid,
              "original_thread_id_carried_into_worker_context");
    }
    check(&checks, got->fls_init_returned, "fls_init_returned_after_initptd");

    /* Continuation into the remaining original CRT startup bodies. */
    check(&checks, got->startup_after_fls_init, "startup_after_fls_init");
    check(&checks, got->initterm_entered, "initterm_entered");
    check(&checks, got->ioinit_entered, "ioinit_entered");
    check(&checks, got->getcommandlinea_returned, "getcommandlinea_returned");
    check(&checks, got->getstdhandle_returned, "getstdhandle_returned");
    check(&checks, got->getfiletype_returned, "getfiletype_returned");
    check(&checks, got->sethandlecount_returned, "sethandlecount_returned");
    check(&checks, got->setenvp_entered, "setenvp_entered");
    check(&checks, got->setargv_entered, "setargv_entered");
    check(&checks, got->interlockedincrement_returned,
          "original_interlocked_increment_executed");
    check(&checks, got->critical_section_entered_by_original,
          "original_critical_section_enter_executed");
    check(&checks, got->critical_section_left_by_original,
          "original_critical_section_leave_executed");
    /* B04-postinit-repair-02 strict bounded-stop acceptance.  INVALID_MEMORY
     * is a diagnostic failure, never a passing stop.  The run must execute the
     * original x87 control-word initializer to its return, continue through
     * WinMain and engine initialization, register the real NPA archives from
     * the approved root, read the nss.npa header/index, and stop only at the
     * next original instruction outside this pass's translated set. */
    check(&checks, got->status != B04_STOP_INVALID_MEMORY,
          "invalid_memory_is_not_an_accepted_stop");
    snprintf(line,sizeof(line),
             "{\"event\":\"late_init\",\"notes\":%u,\"cap\":%u,\"overflow_mask\":%u}\n",
             got->pc_note_count,(unsigned)B04_MAX_PC_NOTES,b04_late_init_mask());
    emit(emit_ctx,line);
#ifndef __SWITCH__
    /* An explicitly requested frame-bounded smoke has a different stop
     * contract. The historical early-boot acceptance stays the default. */
    unsigned limit=0,frame=0;
    if (b04_bounded_host_smoke(&limit,&frame)) {
        snprintf(line,sizeof(line),
                 "{\"event\":\"bounded_host_smoke\",\"limit\":%u,\"frame\":%u,"
                 "\"full_route\":false,\"original_exit\":false}\n",limit,frame);
        emit(emit_ctx,line);
        check(&checks,limit>0 && frame>=limit,"bounded_host_reached_frame_limit");
        check(&checks,got->status==B04_STOP_COMPLETED && got->stop_reason &&
                      str_eq(got->stop_reason,"B04_HOST_EXIT_AFTER_FRAMES clean host stop"),
                      "bounded_host_unwound_at_requested_stop");
        check(&checks,!got->invalid_address && !got->platform_error_code,
                      "bounded_host_no_memory_or_platform_error");
    } else
#endif
    {
        check(&checks, got->status == B04_STOP_UNTRANSLATED_BRANCH,
              "strict_bounded_untranslated_stop");
        check(&checks, got->stop_site == 0x0048DC60u,
              "bounded_stop_at_original_process_exit_after_device_unavailable");
        check(&checks, got->stop_pc == 0x0048DC60u,
              "bounded_stop_pc_matches_process_exit");
        check(&checks, got->stop_target != 0u,
              "bounded_stop_target_matches_process_exit");
    }
    check(&checks, got->last_success_pc != 0u &&
                   got->last_success_what != NULL,
          "last_success_boundary_present");
    check(&checks, note_seen(got, 0x00488130u) &&
                   note_seen(got, 0x00488740u),
          "display_constructor_executed");
#ifndef __SWITCH__
    /* The two following historical names refer to a legacy decoder
     * chain at 464DD8. These PCs are not expected on an M16 hit.
     * Keep that contract by default. The cache smoke has its own proof,
     * and still discloses which legacy entries were actually reached. */
    if (t14_cached.enabled) {
        unsigned errors=b04_t14_cache_errors();
        unsigned canvases,invalid;
#ifdef B04_T14_BGRA
        extern void b04_t14_capture_cut(unsigned *count,unsigned *bad);
        b04_t14_capture_cut(&canvases,&invalid);
#else
        canvases=t14_cached.canvases;
        invalid=t14_cached.invalid_canvases;
#endif
        snprintf(line,sizeof(line),
            "{\"event\":\"cached_surface_smoke\",\"original_first\":%u,\"original_fallback\":%u,"
            "\"images\":%u,\"bytes\":%llu,\"mismatch\":%u,\"cache_errors\":%u,"
            "\"canvases\":%u,\"invalid_canvases\":%u,\"synthetic_input\":%u}\n",
            (unsigned)note_seen(got,0x00466D60u),(unsigned)note_seen(got,0x0046AB50u),
            t14_cached.images,(unsigned long long)t14_cached.bytes,t14_cached.mismatches,errors,
            canvases,invalid,t14_cached.input_ok);
        emit(emit_ctx,line);
        check(&checks,note_seen(got,0x00464B50u) && t14_cached.images &&
              t14_cached.bytes && !t14_cached.mismatches && !errors,
              "cached_surface_fill_and_byte_comparison");
        check(&checks,canvases>=limit && !invalid,
              "bounded_host_canvas_geometry");
        check(&checks,t14_cached.input_ok,"post_run_guest_key_state_and_messages");
    } else
#endif
    {
        check(&checks, note_seen(got, 0x00464B50u) &&
                       note_seen(got, 0x00466D60u) &&
                       note_seen(got, 0x00467040u),
              "display_mode_and_surface_setup_executed");
        check(&checks, note_seen(got, 0x0046AB50u) &&
                       note_seen(got, 0x0046AF90u) &&
                       note_seen(got, 0x004A2C10u) &&
                       note_seen(got, 0x004A75F0u),
              "input_device_and_axis_init_executed");
    }
    check(&checks, note_seen(got, 0x004DC6C1u) &&
                   note_seen(got, 0x004DC6C7u),
          "original_env_after_free_and_terminator_store_executed");
    check(&checks, note_seen(got, 0x004D3BD6u),
          "original_x87_control_init_returned_to_0x4d3bd6");
    check(&checks, note_seen(got, 0x004D3101u),
          "original_cinit_entered");
    check(&checks, note_seen(got, 0x004672F0u),
          "original_winmain_entered");
    check(&checks, note_seen(got, 0x0047B400u),
          "original_engine_init_entered");
    check(&checks, note_seen(got, 0x00481BD0u) &&
                   note_seen(got, 0x00480A70u),
          "original_cpu_and_environment_probes_executed");
    check(&checks, note_seen(got, 0x00401000u),
          "original_archive_registration_entered");
    check(&checks, note_seen(got, 0x0047B4ACu),
          "original_control_flow_passed_archive_registration");
    check(&checks, note_seen(got, 0x00481AD0u) &&
                   note_seen(got, 0x00481B16u) &&
                   note_seen(got, 0x0043F170u) &&
                   note_seen(got, 0x0043FA40u) &&
                   note_seen(got, 0x00481B25u) &&
                   note_seen(got, 0x00481BAFu),
          "original_system_ini_file_object_path_executed");
    check(&checks, note_seen(got, 0x0047B4BDu),
          "original_control_flow_passed_engine_init2");
    check(&checks, note_seen(got, 0x00481080u) &&
                   note_seen(got, 0x00413B80u),
          "original_launch_config_ini_parser_entered");
    check(&checks, trace_seen(got, 0x004D105Eu) &&
                   trace_seen(got, 0x004D1064u) &&
                   trace_seen(got, 0x004D107Eu) &&
                   trace_seen(got, 0x004D7141u),
          "heapfree_stdcall_and_seh_epilog_stack_traces_captured");
    check(&checks, got->fp_state_count >= 4u,
          "original_x87_control_word_state_captured");
    check(&checks, find_symbol(got, "FindFirstFileA") != NULL,
          "authentic_directory_enumeration");
    check(&checks, find_symbol(got, "HeapSize") != NULL,
          "guest_heapsize_service_executed");
    check(&checks, find_symbol(got, "GetCPInfo") != NULL,
          "locale_getcpinfo_executed");
    check(&checks, find_symbol(got, "GetStringTypeW") != NULL,
          "locale_getstringtypew_executed");
    check(&checks, find_symbol(got, "LCMapStringW") != NULL,
          "locale_lcmapstringw_executed");
    check(&checks, find_symbol(got, "MultiByteToWideChar") != NULL,
          "locale_multibytetowidechar_executed");
    if (got->guest_ret_count >= 1u) {
        check(&checks, got->guest_rets[0].ret_va == B04_COOKIE_FINAL_RET_VA &&
                       got->guest_rets[0].matched,
              "cookie_final_ret_matched");
    }
    if (got->guest_ret_count >= 2u) {
        check(&checks, got->guest_rets[1].ret_va == B04_SEH_PROLOG_RET_VA &&
                       got->guest_rets[1].matched,
              "seh_prolog_ret_matched");
    }
    for (unsigned i = 0; i < got->platform_call_count; ++i) {
        const B04PlatformCall *pc = &got->platform_calls[i];
        if (pc->supported) {
            check(&checks, pc->target_ok && pc->return_address_ok,
                  "platform_call_target_and_return");
        }
        if (pc->supported && !str_eq(pc->symbol, "guest:TlsAllocWrapper") &&
            !str_eq(pc->symbol, "guest:indirect_translated")) {
            check(&checks, pc->semantic_ok && pc->stack_delta_ok,
                  "platform_call_semantics_and_stack");
        }
    }
#ifdef __SWITCH__
    check(&checks, got->fls_lookup_fallback_taken, "switch_fls_fallback_taken");
    check(&checks, !got->fls_selected, "switch_fls_not_selected");
    check(&checks, got->tls_fallback_selected, "switch_tls_fallback_selected");
    check(&checks, got->fls_exports_resolved_count == 0,
          "switch_fls_exports_absent");
    {
        const B04PlatformCall *w = find_symbol(got, "guest:TlsAllocWrapper");
        check(&checks, w != NULL && w->site == 0x004DA260u,
              "switch_flsalloc_uses_original_tlsalloc_wrapper");
        const B04PlatformCall *s = find_site(got, B04_FLS_SET_CALL_SITE);
        check(&checks, s != NULL && str_eq(s->symbol, "TlsSetValue"),
              "switch_flssetvalue_uses_tls_primitive");
    }
#else
    check(&checks, !got->fls_lookup_fallback_taken, "windows_fls_fallback_not_taken");
    check(&checks, got->fls_selected, "windows_fls_selected");
    check(&checks, !got->tls_fallback_selected, "windows_tls_fallback_not_selected");
    check(&checks, got->fls_exports_resolved_count == 4,
          "windows_four_fls_exports_resolved");
    {
        const B04PlatformCall *a = find_site(got, 0x004DA260u);
        check(&checks, a != NULL && str_eq(a->symbol, "FlsAlloc"),
              "windows_flsalloc_thunk_called");
        const B04PlatformCall *s = find_site(got, B04_FLS_SET_CALL_SITE);
        check(&checks, s != NULL && str_eq(s->symbol, "FlsSetValue"),
              "windows_flssetvalue_thunk_called");
    }
#endif

    /* ---- synthetic host checks (separate from the original startup) ---- */
    {
        const B04HeapSelfTest *h = &got->synthetic;
        check(&checks, h->checks > 0u && h->failed == 0u,
              "synthetic_heap_no_failures");
        snprintf(line, sizeof(line),
                 "{\"platform\":\"%s\",\"event\":\"synthetic_heap_selftest\","
                 "\"counts_as_original_startup\":false,\"checks\":%u,"
                 "\"failed\":%u,\"first_failure\":\"%s\"}\n",
                 ctx->platform, h->checks, h->failed, h->first_failure);
        emit(emit_ctx, line);
    }
    {
        const B04VersionSelfTest *v = &got->version_synthetic;
        check(&checks, v->checks > 0u && v->failed == 0u,
              "synthetic_version_no_failures");
        snprintf(line, sizeof(line),
                 "{\"platform\":\"%s\",\"event\":\"synthetic_version_selftest\","
                 "\"counts_as_original_startup\":false,\"checks\":%u,"
                 "\"failed\":%u,\"first_failure\":\"%s\"}\n",
                 ctx->platform, v->checks, v->failed, v->first_failure);
        emit(emit_ctx, line);
    }
    {
        const B04StorageSelfTest *s = &got->storage_synthetic;
        check(&checks, s->checks > 0u && s->failed == 0u,
              "synthetic_storage_no_failures");
        snprintf(line, sizeof(line),
                 "{\"platform\":\"%s\",\"event\":\"synthetic_storage_selftest\","
                 "\"counts_as_original_startup\":false,\"checks\":%u,"
                 "\"failed\":%u,\"first_failure\":\"%s\","
                 "\"fls_available\":%s,\"tls_alloc_ok\":%s}\n",
                 ctx->platform, s->checks, s->failed, s->first_failure,
                 s->fls_available ? "true" : "false",
                 s->tls_alloc_ok ? "true" : "false");
        emit(emit_ctx, line);
    }
    {
        const B04LockSelfTest *l = &got->lock_synthetic;
        check(&checks, l->checks >= 12u && l->failed == 0u,
              "synthetic_lock_no_failures");
        snprintf(line, sizeof(line),
                 "{\"platform\":\"%s\",\"event\":\"synthetic_lock_selftest\","
                 "\"counts_as_original_startup\":false,\"checks\":%u,"
                 "\"failed\":%u,\"first_failure\":\"%s\","
                 "\"guest_va\":\"0x%08" PRIx32 "\","
                 "\"init_ok\":%s,\"recursion_ok\":%s,\"max_recursion\":%u,"
                 "\"ownership_ok\":%s,\"delete_ok\":%s,"
                 "\"enter_after_delete_rejected\":%s,"
                 "\"unknown_enter_rejected\":%s}\n",
                 ctx->platform, l->checks, l->failed, l->first_failure,
                 l->guest_va, l->init_ok ? "true" : "false",
                 l->recursion_ok ? "true" : "false", l->max_recursion,
                 l->ownership_ok ? "true" : "false",
                 l->delete_ok ? "true" : "false",
                 l->enter_after_delete_rejected ? "true" : "false",
                 l->unknown_enter_rejected ? "true" : "false");
        emit(emit_ctx, line);
    }

    snprintf(line, sizeof(line),
             "{\"platform\":\"%s\",\"event\":\"thread_fixture\",\"done1\":%d,\"done2\":%d,\"pass1\":%d,\"pass2\":%d,\"r1\":%d,\"r2\":%d}\n",
             ctx->platform, got->thread_fixture_done[1], got->thread_fixture_done[2],
             got->thread_fixture_pass[1], got->thread_fixture_pass[2], got->thread_fixture_r[1], got->thread_fixture_r[2]);
    emit(emit_ctx, line);
    snprintf(line, sizeof(line),
             "{\"platform\":\"%s\",\"event\":\"thread_lifecycle\",\"done1\":%d,\"done2\":%d,\"pass1\":%d,\"pass2\":%d,\"r1\":%d,\"r2\":%d}\n",
             ctx->platform, got->thread_lifecycle_done[1], got->thread_lifecycle_done[2],
             got->thread_lifecycle_pass[1], got->thread_lifecycle_pass[2],
             got->thread_lifecycle_r[1], got->thread_lifecycle_r[2]);
    emit(emit_ctx, line);
    int pass = (checks.failed == 0u);
    snprintf(line, sizeof(line),
             "{\"summary\":{\"platform\":\"%s\",\"checks\":%u,\"failed\":%u,"
             "\"first_failure\":%s%s%s,\"synthetic_separate\":true,"
             "\"pass\":%s}}\n",
             ctx->platform, checks.checks, checks.failed,
             checks.first_failure[0] ? "\"" : "null",
             checks.first_failure[0] ? checks.first_failure : "",
             checks.first_failure[0] ? "\"" : "",
             pass ? "true" : "false");
    emit(emit_ctx, line);
    return pass;
}
