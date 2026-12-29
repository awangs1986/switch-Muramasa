#include "reentry_frame.h"

#include <string.h>

static uint32_t rf_next_id(uint32_t *value)
{
    ++(*value);
    if (*value == 0u) {
        *value = 1u;
    }
    return *value;
}

const char *rf_status_name(RfStatus status)
{
    switch (status) {
    case RF_OK: return "ok";
    case RF_ERR_ARG: return "arg";
    case RF_ERR_THREAD: return "thread";
    case RF_ERR_STATE: return "state";
    case RF_ERR_REENTRY: return "reentry";
    case RF_ERR_DOUBLE_DISPATCH: return "double-dispatch";
    case RF_ERR_DOUBLE_RETURN: return "double-return";
    case RF_ERR_STACK: return "stack";
    case RF_ERR_FRAME: return "frame";
    case RF_ERR_TOKEN: return "token";
    case RF_ERR_RETURN: return "return";
    case RF_ERR_REGISTERS: return "registers";
    case RF_ERR_SETTLE: return "settle";
    default: return "unknown";
    }
}

const char *rf_phase_name(RfPhase phase)
{
    switch (phase) {
    case RF_PHASE_NATIVE: return "native";
    case RF_PHASE_GUEST: return "guest";
    case RF_PHASE_CALLBACK_NATIVE: return "callback-native";
    case RF_PHASE_RETURN_PENDING: return "return-pending";
    case RF_PHASE_CLOSED: return "closed";
    default: return "unknown";
    }
}

const char *rf_return_kind_name(RfReturnKind kind)
{
    switch (kind) {
    case RF_RETURN_NORMAL: return "normal";
    case RF_RETURN_DIVERT: return "divert";
    case RF_RETURN_ERROR: return "error";
    default: return "unknown";
    }
}

RfStatus rf_init(RfContext *ctx, uint32_t instance_id, uint32_t generation,
                 uint32_t owner_thread, uint32_t initial_pc,
                 uint32_t initial_object_id, const RfRegisters *initial_regs)
{
    if (ctx == NULL || initial_regs == NULL) {
        return RF_ERR_ARG;
    }
    if ((initial_regs->mask & ~RF_REG_MASK_ALL) != 0u) {
        return RF_ERR_REGISTERS;
    }
    if (initial_pc == 0u) {
        return RF_ERR_ARG;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->magic = RF_CONTEXT_MAGIC;
    ctx->instance_id = instance_id;
    ctx->generation = generation;
    ctx->owner_thread = owner_thread;
    ctx->phase = (uint32_t)RF_PHASE_NATIVE;
    ctx->pc = initial_pc;
    ctx->object_id = initial_object_id;
    ctx->regs = *initial_regs;
    return RF_OK;
}

void rf_close(RfContext *ctx)
{
    if (ctx != NULL && ctx->magic == RF_CONTEXT_MAGIC) {
        memset(ctx, 0, sizeof(*ctx));
    }
}

RfStatus rf_native_dispatch_guest(RfContext *ctx, uint32_t thread,
                                  uint32_t call_site_pc,
                                  uint32_t normal_next_pc,
                                  uint32_t error_next_pc,
                                  uint32_t target_object_id,
                                  const RfRegisters *call_regs,
                                  RfDispatchInfo *info)
{
    RfFrame *frame;

    if (info != NULL) {
        memset(info, 0, sizeof(*info));
    }
    if (ctx == NULL || ctx->magic != RF_CONTEXT_MAGIC) {
        return RF_ERR_ARG;
    }
    if (thread != ctx->owner_thread) {
        ++ctx->wrong_thread_blocks;
        return RF_ERR_THREAD;
    }
    if (call_regs == NULL || call_site_pc == 0u ||
        normal_next_pc == 0u || error_next_pc == 0u) {
        return RF_ERR_ARG;
    }
    if ((call_regs->mask & ~RF_REG_MASK_ALL) != 0u) {
        return RF_ERR_REGISTERS;
    }
    if (ctx->phase == (uint32_t)RF_PHASE_RETURN_PENDING) {
        ++ctx->reentry_blocks;
        return RF_ERR_REENTRY;
    }
    if (ctx->phase == (uint32_t)RF_PHASE_GUEST) {
        if (ctx->depth > 0u &&
            ctx->frames[ctx->depth - 1u].call_site_pc == call_site_pc) {
            ++ctx->double_dispatch_blocks;
            return RF_ERR_DOUBLE_DISPATCH;
        }
        ++ctx->reentry_blocks;
        return RF_ERR_REENTRY;
    }
    if (ctx->phase != (uint32_t)RF_PHASE_NATIVE &&
        ctx->phase != (uint32_t)RF_PHASE_CALLBACK_NATIVE) {
        return RF_ERR_STATE;
    }
    if (ctx->phase == (uint32_t)RF_PHASE_CALLBACK_NATIVE &&
        (ctx->depth == 0u ||
         ctx->frames[ctx->depth - 1u].state !=
             (uint32_t)RF_FRAME_CALLBACK)) {
        return RF_ERR_STATE;
    }
    if (ctx->depth >= RF_MAX_DEPTH) {
        return RF_ERR_STACK;
    }

    frame = &ctx->frames[ctx->depth];
    memset(frame, 0, sizeof(*frame));
    frame->frame_id = rf_next_id(&ctx->next_frame_id);
    frame->state = (uint32_t)RF_FRAME_GUEST;
    frame->owner_thread = thread;
    frame->caller_object_id = ctx->object_id;
    frame->target_object_id = target_object_id;
    frame->call_site_pc = call_site_pc;
    frame->normal_next_pc = normal_next_pc;
    frame->error_next_pc = error_next_pc;
    frame->allowed_mask = call_regs->mask | RF_RESULT_MASK;
    frame->caller_regs = ctx->regs;
    frame->guest_regs = *call_regs;

    ctx->regs = *call_regs;
    ctx->pc = call_site_pc;
    ctx->object_id = target_object_id;
    ++ctx->depth;
    if (ctx->depth > ctx->max_depth_seen) {
        ctx->max_depth_seen = ctx->depth;
    }
    ctx->phase = (uint32_t)RF_PHASE_GUEST;
    ++ctx->dispatch_count;
    ++ctx->gate_count;

    if (info != NULL) {
        info->frame_id = frame->frame_id;
        info->depth = ctx->depth;
        info->caller_object_id = frame->caller_object_id;
        info->target_object_id = frame->target_object_id;
        info->call_site_pc = frame->call_site_pc;
    }
    return RF_OK;
}

RfStatus rf_guest_enter_callback(RfContext *ctx, uint32_t thread,
                                 uint32_t frame_id)
{
    RfFrame *top;

    if (ctx == NULL || ctx->magic != RF_CONTEXT_MAGIC) {
        return RF_ERR_ARG;
    }
    if (thread != ctx->owner_thread) {
        ++ctx->wrong_thread_blocks;
        return RF_ERR_THREAD;
    }
    if (ctx->phase == (uint32_t)RF_PHASE_RETURN_PENDING) {
        ++ctx->reentry_blocks;
        return RF_ERR_REENTRY;
    }
    if (ctx->phase != (uint32_t)RF_PHASE_GUEST || ctx->depth == 0u) {
        return RF_ERR_STATE;
    }
    top = &ctx->frames[ctx->depth - 1u];
    if (top->frame_id != frame_id) {
        return RF_ERR_FRAME;
    }
    if (top->state != (uint32_t)RF_FRAME_GUEST) {
        return RF_ERR_STATE;
    }

    top->guest_regs = ctx->regs;
    top->state = (uint32_t)RF_FRAME_CALLBACK;
    ctx->phase = (uint32_t)RF_PHASE_CALLBACK_NATIVE;
    ++ctx->callback_enter_count;
    return RF_OK;
}

RfStatus rf_native_callback_return(RfContext *ctx, uint32_t thread,
                                   uint32_t frame_id, uint32_t return_value)
{
    RfFrame *top;

    if (ctx == NULL || ctx->magic != RF_CONTEXT_MAGIC) {
        return RF_ERR_ARG;
    }
    if (thread != ctx->owner_thread) {
        ++ctx->wrong_thread_blocks;
        return RF_ERR_THREAD;
    }
    if (ctx->phase != (uint32_t)RF_PHASE_CALLBACK_NATIVE ||
        ctx->depth == 0u) {
        return RF_ERR_STATE;
    }
    top = &ctx->frames[ctx->depth - 1u];
    if (top->frame_id != frame_id) {
        return RF_ERR_FRAME;
    }
    if (top->state != (uint32_t)RF_FRAME_CALLBACK) {
        return RF_ERR_STATE;
    }

    ctx->regs = top->guest_regs;
    ctx->regs.mask |= RF_RESULT_MASK;
    ctx->regs.x[0] = (uint64_t)return_value;
    ctx->regs.x[1] = 0u;
    ctx->object_id = top->target_object_id;
    ctx->pc = top->call_site_pc;
    top->state = (uint32_t)RF_FRAME_GUEST;
    ctx->phase = (uint32_t)RF_PHASE_GUEST;
    ++ctx->callback_return_count;
    return RF_OK;
}

RfStatus rf_guest_return(RfContext *ctx, uint32_t thread, uint32_t frame_id,
                         RfReturnKind kind, uint32_t return_value,
                         uint32_t error_code, uint32_t divert_pc,
                         const RfRegisters *guest_regs)
{
    RfFrame *top;
    uint32_t token;

    if (ctx == NULL || ctx->magic != RF_CONTEXT_MAGIC) {
        return RF_ERR_ARG;
    }
    if (thread != ctx->owner_thread) {
        ++ctx->wrong_thread_blocks;
        return RF_ERR_THREAD;
    }
    if (ctx->phase == (uint32_t)RF_PHASE_RETURN_PENDING) {
        ++ctx->double_return_blocks;
        return RF_ERR_DOUBLE_RETURN;
    }
    if (ctx->phase != (uint32_t)RF_PHASE_GUEST || ctx->depth == 0u) {
        return RF_ERR_STATE;
    }
    top = &ctx->frames[ctx->depth - 1u];
    if (top->frame_id != frame_id) {
        return RF_ERR_FRAME;
    }
    if (top->state != (uint32_t)RF_FRAME_GUEST) {
        return RF_ERR_STATE;
    }
    if (guest_regs == NULL) {
        return RF_ERR_ARG;
    }

    switch (kind) {
    case RF_RETURN_NORMAL:
        if (error_code != 0u || divert_pc != 0u) {
            ++ctx->invalid_return_blocks;
            return RF_ERR_RETURN;
        }
        break;
    case RF_RETURN_DIVERT:
        if (divert_pc == 0u || error_code != 0u) {
            ++ctx->invalid_return_blocks;
            return RF_ERR_RETURN;
        }
        break;
    case RF_RETURN_ERROR:
        if (error_code == 0u || divert_pc != 0u) {
            ++ctx->invalid_return_blocks;
            return RF_ERR_RETURN;
        }
        break;
    default:
        ++ctx->invalid_return_blocks;
        return RF_ERR_RETURN;
    }
    if ((guest_regs->mask & ~RF_REG_MASK_ALL) != 0u ||
        (guest_regs->mask & ~top->allowed_mask) != 0u) {
        ++ctx->invalid_return_blocks;
        return RF_ERR_REGISTERS;
    }

    token = rf_next_id(&ctx->next_return_token);
    top->return_token = token;
    top->return_kind = (uint32_t)kind;
    top->return_value = return_value;
    top->error_code = error_code;
    top->divert_pc = divert_pc;
    top->return_regs = *guest_regs;
    ctx->pending_return_token = token;
    ctx->phase = (uint32_t)RF_PHASE_RETURN_PENDING;
    ++ctx->guest_return_count;
    return RF_OK;
}

RfStatus rf_native_settle_return(RfContext *ctx, uint32_t thread,
                                 uint32_t return_token, RfReturnInfo *info)
{
    RfFrame frame;
    RfRegisters next_regs;
    uint32_t next_pc;
    uint32_t result_x0;
    uint32_t result_x1;
    uint32_t info_value;
    uint32_t error_value = 0u;
    uint32_t next_phase;
    RfFrame *top;

    if (info != NULL) {
        memset(info, 0, sizeof(*info));
    }
    if (ctx == NULL || ctx->magic != RF_CONTEXT_MAGIC) {
        return RF_ERR_ARG;
    }
    if (thread != ctx->owner_thread) {
        ++ctx->wrong_thread_blocks;
        return RF_ERR_THREAD;
    }
    if (ctx->phase != (uint32_t)RF_PHASE_RETURN_PENDING ||
        ctx->depth == 0u) {
        return RF_ERR_SETTLE;
    }
    top = &ctx->frames[ctx->depth - 1u];
    if (return_token == 0u ||
        return_token != ctx->pending_return_token ||
        top->return_token != return_token) {
        return RF_ERR_TOKEN;
    }
    if (top->state != (uint32_t)RF_FRAME_GUEST) {
        return RF_ERR_STATE;
    }
    frame = *top;

    switch ((RfReturnKind)frame.return_kind) {
    case RF_RETURN_NORMAL:
        next_pc = frame.normal_next_pc;
        result_x0 = frame.return_value;
        result_x1 = 0u;
        info_value = frame.return_value;
        break;
    case RF_RETURN_DIVERT:
        if (frame.divert_pc == 0u) {
            return RF_ERR_RETURN;
        }
        next_pc = frame.divert_pc;
        result_x0 = frame.return_value;
        result_x1 = 1u;
        info_value = frame.return_value;
        break;
    case RF_RETURN_ERROR:
        if (frame.error_code == 0u) {
            return RF_ERR_RETURN;
        }
        next_pc = frame.error_next_pc;
        result_x0 = frame.error_code;
        result_x1 = 2u;
        info_value = frame.error_code;
        error_value = frame.error_code;
        break;
    default:
        return RF_ERR_RETURN;
    }
    if (next_pc == 0u) {
        return RF_ERR_RETURN;
    }

    if (ctx->depth == 1u) {
        next_phase = (uint32_t)RF_PHASE_NATIVE;
    } else {
        top = &ctx->frames[ctx->depth - 2u];
        if (top->state == (uint32_t)RF_FRAME_CALLBACK) {
            next_phase = (uint32_t)RF_PHASE_CALLBACK_NATIVE;
        } else if (top->state == (uint32_t)RF_FRAME_GUEST) {
            next_phase = (uint32_t)RF_PHASE_GUEST;
        } else {
            return RF_ERR_STATE;
        }
    }

    next_regs = frame.caller_regs;
    next_regs.mask |= RF_RESULT_MASK;
    next_regs.x[0] = (uint64_t)result_x0;
    next_regs.x[1] = (uint64_t)result_x1;

    --ctx->depth;
    memset(&ctx->frames[ctx->depth], 0, sizeof(ctx->frames[ctx->depth]));
    ctx->regs = next_regs;
    ctx->pc = next_pc;
    ctx->object_id = frame.caller_object_id;
    ctx->phase = next_phase;
    ctx->pending_return_token = 0u;
    ctx->last_return_kind = frame.return_kind;
    ctx->last_return_value = info_value;
    ctx->last_error_code = error_value;
    ++ctx->settle_count;

    if (info != NULL) {
        info->kind = frame.return_kind;
        info->frame_id = frame.frame_id;
        info->frame_target_object_id = frame.target_object_id;
        info->depth = ctx->depth;
        info->next_pc = next_pc;
        info->object_id = frame.caller_object_id;
        info->return_value = info_value;
        info->error_code = error_value;
        info->return_token = return_token;
        info->regs = next_regs;
    }
    return RF_OK;
}

int rf_validate(const RfContext *ctx)
{
    uint32_t i;
    if (ctx == NULL || ctx->magic != RF_CONTEXT_MAGIC) {
        return 0;
    }
    if (ctx->phase > (uint32_t)RF_PHASE_CLOSED ||
        ctx->depth > RF_MAX_DEPTH ||
        ctx->max_depth_seen > RF_MAX_DEPTH ||
        ctx->max_depth_seen < ctx->depth ||
        (ctx->regs.mask & ~RF_REG_MASK_ALL) != 0u) {
        return 0;
    }
    if (ctx->gate_count != ctx->dispatch_count) {
        return 0;
    }
    if (ctx->phase == (uint32_t)RF_PHASE_NATIVE) {
        if (ctx->depth != 0u || ctx->pending_return_token != 0u) {
            return 0;
        }
    } else if (ctx->phase == (uint32_t)RF_PHASE_CLOSED) {
        if (ctx->depth != 0u || ctx->pending_return_token != 0u) {
            return 0;
        }
    } else {
        if (ctx->depth == 0u) {
            return 0;
        }
    }
    for (i = 0u; i < ctx->depth; ++i) {
        const RfFrame *frame = &ctx->frames[i];
        if (frame->frame_id == 0u ||
            frame->owner_thread != ctx->owner_thread ||
            (frame->allowed_mask & ~RF_REG_MASK_ALL) != 0u ||
            (frame->state != (uint32_t)RF_FRAME_GUEST &&
             frame->state != (uint32_t)RF_FRAME_CALLBACK)) {
            return 0;
        }
    }
    if (ctx->depth > 0u) {
        const RfFrame *top = &ctx->frames[ctx->depth - 1u];
        if (ctx->phase == (uint32_t)RF_PHASE_GUEST &&
            top->state != (uint32_t)RF_FRAME_GUEST) {
            return 0;
        }
        if (ctx->phase == (uint32_t)RF_PHASE_CALLBACK_NATIVE &&
            top->state != (uint32_t)RF_FRAME_CALLBACK) {
            return 0;
        }
        if (ctx->phase == (uint32_t)RF_PHASE_RETURN_PENDING) {
            if (ctx->pending_return_token == 0u ||
                top->return_token != ctx->pending_return_token ||
                top->state != (uint32_t)RF_FRAME_GUEST ||
                top->return_kind > (uint32_t)RF_RETURN_ERROR) {
                return 0;
            }
        } else if (ctx->pending_return_token != 0u) {
            return 0;
        }
    }
    return 1;
}
