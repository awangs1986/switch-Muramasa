/*
 * t18_preflight.c - Ticket 18 generic preflight gate, live SHA-256 identity,
 * shared read-only package binding, and atomic segment batches.
 */
#include "t18_preflight.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* FIPS 180-4 SHA-256 (self-contained, no platform crypto dependency)        */
/* ------------------------------------------------------------------------- */

static uint32_t t18_rotr32(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32u - n));
}

static void t18_sha256_block(uint32_t state[8], const uint8_t block[64])
{
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;
    unsigned i;

    for (i = 0u; i < 16u; ++i) {
        size_t j = (size_t)i * 4u;
        w[i] = ((uint32_t)block[j] << 24) |
               ((uint32_t)block[j + 1u] << 16) |
               ((uint32_t)block[j + 2u] << 8) |
               (uint32_t)block[j + 3u];
    }
    for (i = 16u; i < 64u; ++i) {
        uint32_t s0 = t18_rotr32(w[i - 15u], 7u) ^
                      t18_rotr32(w[i - 15u], 18u) ^
                      (w[i - 15u] >> 3);
        uint32_t s1 = t18_rotr32(w[i - 2u], 17u) ^
                      t18_rotr32(w[i - 2u], 19u) ^
                      (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }

    a = state[0];
    b = state[1];
    c = state[2];
    d = state[3];
    e = state[4];
    f = state[5];
    g = state[6];
    h = state[7];

    for (i = 0u; i < 64u; ++i) {
        uint32_t s1 = t18_rotr32(e, 6u) ^ t18_rotr32(e, 11u) ^
                      t18_rotr32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + k[i] + w[i];
        uint32_t s0 = t18_rotr32(a, 2u) ^ t18_rotr32(a, 13u) ^
                      t18_rotr32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

void t18_preflight_sha256(const uint8_t *data, size_t len,
                          uint8_t out[T18_PREFLIGHT_SHA256_BYTES])
{
    static const uint32_t initial[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    uint32_t state[8];
    uint64_t bits;
    uint8_t tail[64];
    size_t i, rem;

    if (out == NULL) return;
    if (data == NULL) len = 0u;

    memcpy(state, initial, sizeof(state));
    bits = (uint64_t)len * 8u;

    while (len >= 64u) {
        t18_sha256_block(state, data);
        data += 64u;
        len -= 64u;
    }

    rem = len;
    memset(tail, 0, sizeof(tail));
    if (rem != 0u) memcpy(tail, data, rem);
    tail[rem++] = 0x80u;
    if (rem > 56u) {
        t18_sha256_block(state, tail);
        memset(tail, 0, sizeof(tail));
        rem = 0u;
    }
    for (i = 0u; i < 8u; ++i) {
        tail[56u + i] = (uint8_t)(bits >> (56u - 8u * (unsigned)i));
    }
    t18_sha256_block(state, tail);

    for (i = 0u; i < 8u; ++i) {
        out[i * 4u] = (uint8_t)(state[i] >> 24);
        out[i * 4u + 1u] = (uint8_t)(state[i] >> 16);
        out[i * 4u + 2u] = (uint8_t)(state[i] >> 8);
        out[i * 4u + 3u] = (uint8_t)state[i];
    }
}

/* ------------------------------------------------------------------------- */
/* Status helpers and package allocator                                      */
/* ------------------------------------------------------------------------- */

static void *t18_gate_alloc(size_t n) { return malloc(n); }
static void t18_gate_free(void *p) { free(p); }

static T18PreflightStatus t18_status_from_script(enum ScriptError err)
{
    switch (err) {
    case SP_OK: return T18_PF_OK;
    case SP_ARGUMENT: return T18_PF_ERR_ARGUMENT;
    case SP_HEADER: return T18_PF_ERR_HEADER;
    case SP_VERSION: return T18_PF_ERR_VERSION;
    case SP_SOURCE: return T18_PF_ERR_SOURCE;
    case SP_RULES: return T18_PF_ERR_RULES;
    case SP_CAPABILITY: return T18_PF_ERR_CAPABILITY;
    case SP_LENGTH: return T18_PF_ERR_LENGTH;
    case SP_OPCODE: return T18_PF_ERR_OPCODE;
    case SP_OPERAND: return T18_PF_ERR_OPERAND;
    case SP_POSITION: return T18_PF_ERR_POSITION;
    case SP_END: return T18_PF_ERR_END;
    default: return T18_PF_ERR_ARGUMENT;
    }
}

enum ScriptError t18_status_pack_error(T18PreflightStatus status)
{
    switch (status) {
    case T18_PF_OK: return SP_OK;
    case T18_PF_ERR_HEADER: return SP_HEADER;
    case T18_PF_ERR_VERSION: return SP_VERSION;
    case T18_PF_ERR_SOURCE: return SP_SOURCE;
    case T18_PF_ERR_RULES: return SP_RULES;
    case T18_PF_ERR_CAPABILITY:
    case T18_PF_ERR_UNSUPPORTED_SEGMENT: return SP_CAPABILITY;
    case T18_PF_ERR_LENGTH: return SP_LENGTH;
    case T18_PF_ERR_OPCODE: return SP_OPCODE;
    case T18_PF_ERR_OPERAND: return SP_OPERAND;
    case T18_PF_ERR_POSITION:
    case T18_PF_ERR_SEGMENT_TABLE: return SP_POSITION;
    case T18_PF_ERR_END: return SP_END;
    default: return SP_ARGUMENT;
    }
}

const char *t18_status_name(T18PreflightStatus status)
{
    switch (status) {
    case T18_PF_OK: return "T18_PF_OK";
    case T18_PF_ERR_MISSING_PACK: return "T18_PF_ERR_MISSING_PACK";
    case T18_PF_ERR_ARGUMENT: return "T18_PF_ERR_ARGUMENT";
    case T18_PF_ERR_HEADER: return "T18_PF_ERR_HEADER";
    case T18_PF_ERR_VERSION: return "T18_PF_ERR_VERSION";
    case T18_PF_ERR_SOURCE: return "T18_PF_ERR_SOURCE";
    case T18_PF_ERR_RULES: return "T18_PF_ERR_RULES";
    case T18_PF_ERR_CAPABILITY: return "T18_PF_ERR_CAPABILITY";
    case T18_PF_ERR_LENGTH: return "T18_PF_ERR_LENGTH";
    case T18_PF_ERR_OPCODE: return "T18_PF_ERR_OPCODE";
    case T18_PF_ERR_OPERAND: return "T18_PF_ERR_OPERAND";
    case T18_PF_ERR_POSITION: return "T18_PF_ERR_POSITION";
    case T18_PF_ERR_END: return "T18_PF_ERR_END";
    case T18_PF_ERR_SEGMENT_TABLE: return "T18_PF_ERR_SEGMENT_TABLE";
    case T18_PF_ERR_UNSUPPORTED_SEGMENT: return "T18_PF_ERR_UNSUPPORTED_SEGMENT";
    case T18_PF_ERR_REPLAY: return "T18_PF_ERR_REPLAY";
    case T18_PF_ERR_THREAD: return "T18_PF_ERR_THREAD";
    case T18_PF_ERR_STATE: return "T18_PF_ERR_STATE";
    case T18_PF_ERR_COMMIT_FULL: return "T18_PF_ERR_COMMIT_FULL";
    case T18_PF_ERR_NOMEM: return "T18_PF_ERR_NOMEM";
    default: return "T18_ERR_UNKNOWN";
    }
}

const char *t18_seam_name(T18Seam seam)
{
    switch (seam) {
    case T18_SEAM_CFG_473280: return "cfg_473280";
    case T18_SEAM_EVAL_438820: return "eval_438820";
    default: return "unknown_seam";
    }
}

/* ------------------------------------------------------------------------- */
/* Gate lifecycle and preflight check                                        */
/* ------------------------------------------------------------------------- */

void t18_preflight_init(T18Preflight *gate)
{
    if (gate == NULL) return;
    memset(gate, 0, sizeof(*gate));
}

void t18_preflight_close(T18Preflight *gate)
{
    if (gate == NULL) return;
    if (gate->package != NULL) script_unmount(&gate->package);
    memset(gate, 0, sizeof(*gate));
}

static T18PreflightStatus t18_gate_finish(T18Preflight *gate, T18PreflightReport *report,
                                 T18PreflightReport *local, T18PreflightStatus status,
                                 enum ScriptError pack_error)
{
    local->status = status;
    local->pack_error = pack_error;

    if (status == T18_PF_OK) {
        ++gate->check_ok;
    } else {
        ++gate->check_reject;
        switch (status) {
        case T18_PF_ERR_MISSING_PACK: ++gate->missing_pack; break;
        case T18_PF_ERR_SOURCE: ++gate->source_reject; break;
        case T18_PF_ERR_RULES: ++gate->rules_reject; break;
        case T18_PF_ERR_HEADER: ++gate->header_reject; break;
        case T18_PF_ERR_LENGTH: ++gate->length_reject; break;
        case T18_PF_ERR_SEGMENT_TABLE: ++gate->segment_reject; break;
        case T18_PF_ERR_UNSUPPORTED_SEGMENT: ++gate->unsupported_reject; break;
        case T18_PF_ERR_REPLAY: ++gate->replay_reject; break;
        case T18_PF_ERR_THREAD: ++gate->thread_reject; break;
        default: break;
        }
    }
    if (report != NULL) *report = *local;
    return status;
}

T18PreflightStatus t18_preflight_check(T18Preflight *gate,
                              const T18PreflightCheck *check,
                              T18PreflightReport *report)
{
    T18PreflightReport local;
    ScriptRequirements req;
    ScriptView view;
    ScriptStep step;
    enum ScriptError pack_err;
    uint8_t live_sha[T18_PREFLIGHT_SHA256_BYTES];
    uint8_t pack_sha[T18_PREFLIGHT_SHA256_BYTES];
    uint32_t i;

    memset(&local, 0, sizeof(local));
    if (gate == NULL || check == NULL) {
        if (report != NULL) {
            memset(report, 0, sizeof(*report));
            report->status = T18_PF_ERR_ARGUMENT;
            report->pack_error = SP_ARGUMENT;
        }
        return T18_PF_ERR_ARGUMENT;
    }

    local.seam = (uint32_t)check->seam;
    local.owner_thread = check->owner_thread;
    local.rewrite_version = check->rewrite_version;

    if ((check->seam != T18_SEAM_CFG_473280 &&
         check->seam != T18_SEAM_EVAL_438820) ||
        check->owner_thread == 0u ||
        (check->live_bytes == NULL && check->live_len != 0u) ||
        check->live_sha256 == NULL ||
        (check->segment_count != 0u && check->segments == NULL) ||
        check->encoding == 0u || check->rewrite_version == 0u) {
        return t18_gate_finish(gate, report, &local, T18_PF_ERR_ARGUMENT,
                               SP_ARGUMENT);
    }

    if (check->pack_bytes == NULL || check->pack_len == 0u) {
        return t18_gate_finish(gate, report, &local, T18_PF_ERR_MISSING_PACK,
                               SP_ARGUMENT);
    }

    /* The live buffer is hashed here; the caller-supplied expectation must
     * match it.  This rejects stale or pack-header-copied source identities. */
    t18_preflight_sha256(check->live_bytes, check->live_len, live_sha);
    memcpy(local.live_sha256, live_sha, sizeof(local.live_sha256));
    if (memcmp(live_sha, check->live_sha256,
               T18_PREFLIGHT_SHA256_BYTES) != 0) {
        return t18_gate_finish(gate, report, &local, T18_PF_ERR_SOURCE,
                               SP_SOURCE);
    }

    memset(&req, 0, sizeof(req));
    req.encoding = check->encoding;
    req.rewrite_version = check->rewrite_version;
    req.capabilities = check->capabilities;
    memcpy(req.source_id, live_sha, sizeof(req.source_id));

    /* Independent pack validation against the live hash and caller rules.
     * script_pack_open reports SP_HEADER / SP_RULES / SP_SOURCE / SP_LENGTH
     * etc. without consulting any pre-seeded expected id from the pack. */
    pack_err = script_pack_open(&view, check->pack_bytes, check->pack_len, &req);
    if (pack_err != SP_OK) {
        return t18_gate_finish(gate, report, &local,
                               t18_status_from_script(pack_err), pack_err);
    }

    local.source_bytes = view.original_bytes;
    local.converted_bytes = view.converted_bytes;
    local.row_count = view.count;

    if (view.original_bytes != check->expected_original_bytes ||
        view.converted_bytes != check->expected_converted_bytes) {
        return t18_gate_finish(gate, report, &local, T18_PF_ERR_LENGTH,
                               SP_LENGTH);
    }
    if (view.count != check->segment_count) {
        return t18_gate_finish(gate, report, &local, T18_PF_ERR_SEGMENT_TABLE,
                               SP_POSITION);
    }
    for (i = 0u; i < view.count; ++i) {
        if (!script_pack_step(&view, i, &step)) {
            return t18_gate_finish(gate, report, &local, T18_PF_ERR_LENGTH,
                                   SP_LENGTH);
        }
        if (step.source_offset != check->segments[i].source_offset ||
            step.converted_offset != check->segments[i].converted_offset) {
            return t18_gate_finish(gate, report, &local,
                                   T18_PF_ERR_SEGMENT_TABLE, SP_POSITION);
        }
        ++local.segment_rows_matched;
    }

    t18_preflight_sha256(check->pack_bytes, check->pack_len, pack_sha);

    if (gate->package == NULL || gate->mounted == 0u) {
        enum MountResult mr;
        enum ScriptError mount_why = SP_OK;

        if (gate->package != NULL) script_unmount(&gate->package);
        mr = script_mount(&gate->package, check->pack_bytes, check->pack_len,
                          &req, (size_t)SP_MAX_BYTES, t18_gate_alloc,
                          t18_gate_free, &mount_why);
        if (mr != MOUNT_OK) {
            if (mr == MOUNT_NOMEM)
                return t18_gate_finish(gate, report, &local, T18_PF_ERR_NOMEM,
                                       SP_ARGUMENT);
            if (mr == MOUNT_BUDGET)
                return t18_gate_finish(gate, report, &local, T18_PF_ERR_LENGTH,
                                       SP_LENGTH);
            if (mr == MOUNT_ARGUMENT)
                return t18_gate_finish(gate, report, &local, T18_PF_ERR_ARGUMENT,
                                       SP_ARGUMENT);
            return t18_gate_finish(gate, report, &local,
                                   t18_status_from_script(mount_why),
                                   mount_why);
        }
        gate->mounted = 1u;
        memcpy(gate->accepted_sha256, live_sha, sizeof(gate->accepted_sha256));
        memcpy(gate->accepted_pack_sha256, pack_sha,
               sizeof(gate->accepted_pack_sha256));
        gate->accepted_encoding = check->encoding;
        gate->accepted_rewrite_version = check->rewrite_version;
        gate->accepted_capabilities = check->capabilities;
        gate->accepted_original_bytes = view.original_bytes;
        gate->accepted_converted_bytes = view.converted_bytes;
        gate->accepted_segment_count = view.count;
        gate->accepted_pack_len = (uint32_t)check->pack_len;
        ++gate->mount_count;
        local.mounted_now = 1u;
    } else {
        if (memcmp(live_sha, gate->accepted_sha256,
                   T18_PREFLIGHT_SHA256_BYTES) != 0) {
            return t18_gate_finish(gate, report, &local, T18_PF_ERR_SOURCE,
                                   SP_SOURCE);
        }
        if ((size_t)gate->accepted_pack_len != check->pack_len ||
            memcmp(pack_sha, gate->accepted_pack_sha256,
                   T18_PREFLIGHT_SHA256_BYTES) != 0) {
            return t18_gate_finish(gate, report, &local, T18_PF_ERR_STATE,
                                   SP_SOURCE);
        }
        if (gate->accepted_encoding != check->encoding ||
            gate->accepted_rewrite_version != check->rewrite_version ||
            gate->accepted_capabilities != check->capabilities ||
            gate->accepted_original_bytes != view.original_bytes ||
            gate->accepted_converted_bytes != view.converted_bytes ||
            gate->accepted_segment_count != view.count) {
            return t18_gate_finish(gate, report, &local, T18_PF_ERR_STATE,
                                   SP_RULES);
        }
    }

    return t18_gate_finish(gate, report, &local, T18_PF_OK, SP_OK);
}

/* ------------------------------------------------------------------------- */
/* Independent objects sharing one read-only package                         */
/* ------------------------------------------------------------------------- */

void t18_object_init(T18Object *object)
{
    if (object == NULL) return;
    memset(object, 0, sizeof(*object));
}

T18PreflightStatus t18_preflight_bind(T18Preflight *gate, T18Object *object,
                             const T18ObjectConfig *config)
{
    if (gate == NULL || object == NULL || config == NULL)
        return T18_PF_ERR_ARGUMENT;
    if (gate->package == NULL || gate->mounted == 0u)
        return T18_PF_ERR_STATE;
    if (config->instance_id == 0u || config->generation == 0u ||
        config->target == 0u || config->owner_thread == 0u)
        return T18_PF_ERR_ARGUMENT;
    if (object->bound != 0u || object->instance.package != NULL)
        return T18_PF_ERR_STATE;

    if (!script_bind(&object->instance, gate->package, config->instance_id,
                     config->generation, config->target))
        return T18_PF_ERR_ARGUMENT;

    object->gate = gate;
    object->owner_thread = config->owner_thread;
    object->bound = 1u;
    object->busy = 0u;
    object->revision = 0u;
    object->commit_count = 0u;
    memset(object->committed_ids, 0, sizeof(object->committed_ids));
    /* visible_flag is caller-controlled: zero stays zero, never preset to 1. */
    object->instance.slots[0] = config->visible_flag;
    return T18_PF_OK;
}

void t18_object_close(T18Object *object)
{
    if (object == NULL) return;
    if (object->bound != 0u) {
        script_unbind(&object->instance);
        object->bound = 0u;
    }
    memset(object, 0, sizeof(*object));
}

/* ------------------------------------------------------------------------- */
/* Atomic segment batches and replay ledger                                  */
/* ------------------------------------------------------------------------- */

static T18PreflightStatus t18_commit_finish(T18CommitReport *report,
                                   T18CommitReport *local, T18PreflightStatus status)
{
    local->status = status;
    if (report != NULL) *report = *local;
    return status;
}

T18PreflightStatus t18_object_commit(T18Object *object, uint64_t acting_thread,
                            const T18SegmentBatch *batch,
                            T18CommitReport *report)
{
    T18CommitReport local;
    T18Preflight *gate;
    uint32_t i;

    memset(&local, 0, sizeof(local));
    local.failed_index = 0xFFFFFFFFu;

    if (object == NULL || batch == NULL) {
        return t18_commit_finish(report, &local, T18_PF_ERR_ARGUMENT);
    }
    if (object->bound == 0u || object->gate == NULL ||
        object->gate->package == NULL) {
        return t18_commit_finish(report, &local, T18_PF_ERR_STATE);
    }
    if (batch->transaction_id == 0u || batch->writes == NULL ||
        batch->write_count == 0u) {
        return t18_commit_finish(report, &local, T18_PF_ERR_ARGUMENT);
    }

    gate = object->gate;
    local.revision = object->revision;
    if (object->busy != 0u) {
        return t18_commit_finish(report, &local, T18_PF_ERR_STATE);
    }
    if (acting_thread == 0u || acting_thread != object->owner_thread) {
        ++gate->thread_reject;
        return t18_commit_finish(report, &local, T18_PF_ERR_THREAD);
    }

    for (i = 0u; i < object->commit_count; ++i) {
        if (object->committed_ids[i] == batch->transaction_id) {
            ++gate->replay_reject;
            local.replay = 1u;
            return t18_commit_finish(report, &local, T18_PF_ERR_REPLAY);
        }
    }
    if (object->commit_count >= T18_PREFLIGHT_COMMIT_CAP) {
        return t18_commit_finish(report, &local, T18_PF_ERR_COMMIT_FULL);
    }

    /* Preflight the whole batch before the first write.  Any unsupported
     * segment leaves slots, revision, ledger and callbacks untouched. */
    for (i = 0u; i < batch->write_count; ++i) {
        const T18SegmentWrite *w = &batch->writes[i];
        if (w->slot >= 256u) {
            local.failed_index = i;
            return t18_commit_finish(report, &local, T18_PF_ERR_ARGUMENT);
        }
        if (w->segment_index >= gate->accepted_segment_count ||
            (w->capability & ~gate->accepted_capabilities) != 0u) {
            local.failed_index = i;
            ++gate->unsupported_reject;
            return t18_commit_finish(report, &local,
                                     T18_PF_ERR_UNSUPPORTED_SEGMENT);
        }
    }

    object->busy = 1u;
    for (i = 0u; i < batch->write_count; ++i) {
        const T18SegmentWrite *w = &batch->writes[i];
        object->instance.slots[w->slot] = w->value;
    }
    object->committed_ids[object->commit_count++] = batch->transaction_id;
    ++object->revision;
    ++gate->commit_count;

    if (batch->effect != NULL) {
        for (i = 0u; i < batch->write_count; ++i) {
            const T18SegmentWrite *w = &batch->writes[i];
            batch->effect(batch->effect_ctx, batch->transaction_id, i,
                          w->slot, w->value);
        }
    }
    object->busy = 0u;

    local.committed_writes = batch->write_count;
    local.revision = object->revision;
    return t18_commit_finish(report, &local, T18_PF_OK);
}
