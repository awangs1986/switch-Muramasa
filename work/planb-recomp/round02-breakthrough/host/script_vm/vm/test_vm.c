#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { TEST_THREAD = 1001u, TEST_BLOB_CAP = 256u };

static unsigned live_allocs;
static unsigned assertions;
static unsigned failures;
static unsigned cases_run;
static const char *current_case = "";

#define CHECK(expr) do { \
    ++assertions; \
    if (!(expr)) { \
        ++failures; \
        printf("FAIL case=%s line=%d expr=%s\n", \
               current_case, __LINE__, #expr); \
    } \
} while (0)

#define CHECK_U64(expr, expected) do { \
    uint64_t actual_ = (uint64_t)(expr); \
    uint64_t expected_ = (uint64_t)(expected); \
    ++assertions; \
    if (actual_ != expected_) { \
        ++failures; \
        printf("FAIL case=%s line=%d expr=%s actual=%llu expected=%llu\n", \
               current_case, __LINE__, #expr, \
               (unsigned long long)actual_, \
               (unsigned long long)expected_); \
    } \
} while (0)

static void *test_alloc(size_t size)
{
    void *memory = malloc(size);
    if (memory != NULL)
        ++live_allocs;
    return memory;
}

static void test_free(void *memory)
{
    if (memory != NULL) {
        if (live_allocs != 0u)
            --live_allocs;
        free(memory);
    }
}

typedef struct EngineFixture {
    uint32_t dispatch_calls;
    uint32_t calls_by_kind[6];
    BcrDisposition show_disposition;
    int32_t show_code;
    BcrDisposition wait_disposition;
    int32_t wait_code;
} EngineFixture;

static void fixture_init(EngineFixture *fixture,
                         BcrDisposition show_disposition, int32_t show_code,
                         BcrDisposition wait_disposition, int32_t wait_code)
{
    memset(fixture, 0, sizeof(*fixture));
    fixture->show_disposition = show_disposition;
    fixture->show_code = show_code;
    fixture->wait_disposition = wait_disposition;
    fixture->wait_code = wait_code;
}

static BcrError fixture_dispatch(void *context, const BcrCommand *command,
                                 BcrEngineReply *reply)
{
    EngineFixture *fixture = (EngineFixture *)context;
    ++fixture->dispatch_calls;
    if ((unsigned)command->kind < 6u)
        ++fixture->calls_by_kind[(unsigned)command->kind];
    reply->result_value = 0u;

    switch (command->kind) {
    case BCR_KIND_SHOW_TEXT:
        reply->disposition = fixture->show_disposition;
        reply->result_code = fixture->show_code;
        return BCR_OK;
    case BCR_KIND_WAIT_INPUT:
        reply->disposition = fixture->wait_disposition;
        reply->result_code = fixture->wait_code;
        return BCR_OK;
    default:
        reply->disposition = BCR_DISPOSE_REJECT_PRECOMMIT;
        reply->result_code = 1;
        return BCR_OK;
    }
}

static void setup_backend(BcrBackend *backend, BcrBackendOps *ops,
                          EngineFixture *fixture)
{
    memset(ops, 0, sizeof(*ops));
    ops->context = fixture;
    ops->dispatch = fixture_dispatch;
    CHECK_U64(bcr_backend_init(backend, TEST_THREAD, ops), BCR_OK);
    CHECK_U64(bcr_backend_bind_instance(backend, 1u, 1u, TEST_THREAD),
              BCR_OK);
    CHECK_U64(bcr_backend_bind_instance(backend, 2u, 1u, TEST_THREAD),
              BCR_OK);
}

static const uint8_t TEST_SOURCE_ID[32] = {
    0x35u, 0x12u, 0x77u, 0xa0u, 0x01u, 0x02u, 0x03u, 0x04u,
    0x10u, 0x20u, 0x30u, 0x40u, 0x50u, 0x60u, 0x70u, 0x80u,
    0x90u, 0xa1u, 0xb2u, 0xc3u, 0xd4u, 0xe5u, 0xf6u, 0x07u,
    0x18u, 0x29u, 0x3au, 0x4bu, 0x5cu, 0x6du, 0x7eu, 0x8fu
};

typedef struct RowSpec {
    uint32_t opcode;
    uint32_t operand;
    uint32_t source_offset;
    uint32_t converted_offset;
} RowSpec;

static void put_le32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value & 0xffu);
    out[1] = (uint8_t)((value >> 8) & 0xffu);
    out[2] = (uint8_t)((value >> 16) & 0xffu);
    out[3] = (uint8_t)((value >> 24) & 0xffu);
}

static size_t build_pack_blob(uint8_t *blob, const RowSpec *rows,
                              uint32_t count, const char *strings,
                              uint32_t string_bytes)
{
    uint32_t needed = 0u;
    uint32_t index;
    uint8_t *cursor;

    for (index = 0u; index < count; ++index) {
        switch (rows[index].opcode) {
        case SP_READ:
        case SP_JUMP_FALSE:
            needed |= SP_STATE;
            break;
        case SP_SHOW:
            needed |= SP_TEXT;
            break;
        case SP_WAIT_INPUT:
            needed |= SP_INPUT;
            break;
        default:
            break;
        }
    }

    memset(blob, 0,
           (size_t)SP_HEADER_SIZE + (size_t)count * (size_t)SP_ROW_SIZE +
               (size_t)string_bytes);
    memcpy(blob, "SP35", 4u);
    put_le32(blob + 4u, 1u);
    put_le32(blob + 8u, 1u);
    put_le32(blob + 12u, 936u);
    put_le32(blob + 16u, 1u);
    put_le32(blob + 20u, needed);
    put_le32(blob + 24u, 64u);
    put_le32(blob + 28u, 64u);
    put_le32(blob + 32u, count);
    put_le32(blob + 36u, string_bytes);
    memcpy(blob + 40u, TEST_SOURCE_ID, 32u);

    cursor = blob + SP_HEADER_SIZE;
    for (index = 0u; index < count; ++index) {
        put_le32(cursor, rows[index].opcode);
        put_le32(cursor + 4u, rows[index].operand);
        put_le32(cursor + 8u, rows[index].source_offset);
        put_le32(cursor + 12u, rows[index].converted_offset);
        cursor += SP_ROW_SIZE;
    }
    if (string_bytes != 0u && strings != NULL)
        memcpy(cursor, strings, string_bytes);
    return (size_t)SP_HEADER_SIZE + (size_t)count * (size_t)SP_ROW_SIZE +
           (size_t)string_bytes;
}

static const char FULL_TEXT[] = "first line";

static size_t build_full_pack(uint8_t *blob)
{
    RowSpec rows[5];
    memset(rows, 0, sizeof(rows));
    rows[0].opcode = SP_READ;
    rows[0].operand = 0u;
    rows[0].source_offset = 0u;
    rows[0].converted_offset = 0u;
    rows[1].opcode = SP_JUMP_FALSE;
    rows[1].operand = 4u * (uint32_t)SP_ROW_SIZE;
    rows[1].source_offset = 1u;
    rows[1].converted_offset = 1u;
    rows[2].opcode = SP_SHOW;
    rows[2].operand = 0u;
    rows[2].source_offset = 2u;
    rows[2].converted_offset = 2u;
    rows[3].opcode = SP_WAIT_INPUT;
    rows[3].operand = 0u;
    rows[3].source_offset = 3u;
    rows[3].converted_offset = 3u;
    rows[4].opcode = SP_RETURN;
    rows[4].operand = 0u;
    rows[4].source_offset = 4u;
    rows[4].converted_offset = 4u;
    return build_pack_blob(blob, rows, 5u, FULL_TEXT,
                           (uint32_t)sizeof(FULL_TEXT));
}

static ScriptRequirements make_requirements(uint32_t capabilities)
{
    ScriptRequirements req;
    memset(&req, 0, sizeof(req));
    req.encoding = 936u;
    req.rewrite_version = 1u;
    req.capabilities = capabilities;
    memcpy(req.source_id, TEST_SOURCE_ID, 32u);
    return req;
}

static int mount_blob(ScriptPackage **package, const uint8_t *blob,
                      size_t length, uint32_t capabilities,
                      enum ScriptError *why)
{
    ScriptRequirements req = make_requirements(capabilities);
    return script_mount(package, blob, length, &req, 4096u,
                        test_alloc, test_free, why);
}

static void corrupt_row(const ScriptInstance *instance, uint32_t row,
                        uint32_t opcode, uint32_t operand)
{
    const ScriptView *view = script_view(instance);
    uint8_t *rows = (uint8_t *)view->rows;
    uint8_t *target = rows + (size_t)row * (size_t)SP_ROW_SIZE;
    put_le32(target, opcode);
    put_le32(target + 4u, operand);
}

static void cleanup_package(ScriptPackage **package, ScriptInstance *a,
                            ScriptInstance *b)
{
    if (a != NULL)
        script_unbind(a);
    if (b != NULL)
        script_unbind(b);
    script_unmount(package);
    CHECK_U64(live_allocs, 0u);
}

typedef struct RunSnapshot {
    enum VmState state;
    enum VmFault fault;
    uint32_t pc;
    uint64_t native_steps;
    uint64_t guest_eval_count;
    uint64_t logic_time;
    uint64_t pending_cmd_seq;
    uint64_t next_sequence;
    BcrOrigin last_origin;
    uint32_t boolean_reg;
    uint32_t record_count;
    uint32_t effect_count;
    uint32_t dispatch_calls;
    uint32_t show_calls;
    uint32_t wait_calls;
    uint64_t final_slot;
    BcrStats stats;
    BcrRecord records[2];
    BcrEffect effects[2];
} RunSnapshot;

static void capture_snapshot(RunSnapshot *snapshot, const ScriptVm *vm,
                             const ScriptInstance *instance,
                             const BcrBackend *backend,
                             const EngineFixture *fixture)
{
    uint32_t index;
    const BcrStats *stats = bcr_backend_stats(backend);

    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->state = vm->state;
    snapshot->fault = vm->fault;
    snapshot->pc = instance->pc;
    snapshot->native_steps = vm->native_steps;
    snapshot->guest_eval_count = vm->guest_eval_count;
    snapshot->logic_time = vm->logic_time;
    snapshot->pending_cmd_seq = vm->pending_cmd_seq;
    snapshot->next_sequence = vm->next_sequence;
    snapshot->last_origin = vm->last_origin;
    snapshot->boolean_reg = vm->boolean_reg;
    snapshot->record_count = bcr_backend_record_count(backend);
    snapshot->effect_count = bcr_backend_effect_count(backend);
    snapshot->dispatch_calls = fixture->dispatch_calls;
    snapshot->show_calls = fixture->calls_by_kind[BCR_KIND_SHOW_TEXT];
    snapshot->wait_calls = fixture->calls_by_kind[BCR_KIND_WAIT_INPUT];
    snapshot->final_slot = instance->slots[0];
    if (stats != NULL)
        snapshot->stats = *stats;
    for (index = 0u; index < snapshot->record_count && index < 2u; ++index) {
        const BcrRecord *record;
        if (bcr_backend_query(backend, 1u, 1u, index + 1u, &record) ==
            BCR_QUERY_FOUND)
            snapshot->records[index] = *record;
    }
    for (index = 0u; index < snapshot->effect_count && index < 2u; ++index) {
        const BcrEffect *effect = bcr_backend_effect_at(backend, index);
        if (effect != NULL)
            snapshot->effects[index] = *effect;
    }
}

static void run_budget_mode(int single_step, RunSnapshot *snapshot)
{
    uint8_t blob[TEST_BLOB_CAP];
    size_t length = build_full_pack(blob);
    ScriptPackage *package = NULL;
    ScriptInstance instance;
    ScriptVm vm;
    BcrBackend backend;
    BcrBackendOps ops;
    EngineFixture fixture;
    enum ScriptError why = SP_OK;
    VmStepOutput out;
    enum VmState state;

    memset(&instance, 0, sizeof(instance));
    CHECK_U64(mount_blob(&package, blob, length, 7u, &why), MOUNT_OK);
    CHECK_U64(why, SP_OK);
    CHECK(script_bind(&instance, package, 1u, 1u, 101u));
    instance.slots[0] = 1u;
    fixture_init(&fixture, BCR_DISPOSE_IMMEDIATE, 0,
                 BCR_DISPOSE_IMMEDIATE, 0);
    setup_backend(&backend, &ops, &fixture);
    script_vm_init(&vm, 1u);

    if (single_step) {
        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 0u,
                               &out);
        CHECK_U64(state, VM_READY);
        CHECK_U64(out.steps_taken, 0u);
        CHECK_U64(out.submissions, 0u);
        CHECK_U64(out.budget_exhausted, 1u);
        CHECK_U64(instance.pc, 0u);
        CHECK_U64(vm.native_steps, 0u);
        CHECK_U64(vm.logic_time, 0u);

        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 1u,
                               &out);
        CHECK_U64(state, VM_RUNNING);
        CHECK_U64(out.steps_taken, 1u);
        CHECK_U64(out.budget_exhausted, 1u);
        CHECK_U64(instance.pc, 1u);
        CHECK_U64(vm.native_steps, 1u);
        CHECK_U64(vm.logic_time, 1u);

        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 1u,
                               &out);
        CHECK_U64(state, VM_RUNNING);
        CHECK_U64(out.steps_taken, 1u);
        CHECK_U64(out.budget_exhausted, 1u);
        CHECK_U64(instance.pc, 2u);
        CHECK_U64(vm.native_steps, 2u);
        CHECK_U64(vm.logic_time, 2u);

        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 1u,
                               &out);
        CHECK_U64(state, VM_RUNNING);
        CHECK_U64(out.steps_taken, 1u);
        CHECK_U64(out.submissions, 1u);
        CHECK_U64(out.budget_exhausted, 1u);
        CHECK_U64(instance.pc, 3u);
        CHECK_U64(vm.native_steps, 3u);
        CHECK_U64(vm.logic_time, 3u);

        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 1u,
                               &out);
        CHECK_U64(state, VM_WAIT_INPUT);
        CHECK_U64(out.steps_taken, 1u);
        CHECK_U64(out.submissions, 1u);
        CHECK_U64(out.budget_exhausted, 0u);
        CHECK_U64(instance.pc, 3u);
        CHECK_U64(vm.native_steps, 4u);
        CHECK_U64(vm.logic_time, 4u);
    } else {
        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 64u,
                               &out);
        CHECK_U64(state, VM_WAIT_INPUT);
        CHECK_U64(out.steps_taken, 4u);
        CHECK_U64(out.submissions, 2u);
        CHECK_U64(out.budget_exhausted, 0u);
        CHECK_U64(instance.pc, 3u);
        CHECK_U64(vm.native_steps, 4u);
        CHECK_U64(vm.logic_time, 4u);
    }

    CHECK_U64(vm.guest_eval_count, 0u);
    CHECK_U64(vm.next_sequence, 3u);
    CHECK_U64(script_vm_on_input(&vm, 1u, 1u, 1u), 1u);
    CHECK_U64(instance.pc, 4u);
    state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 1u, &out);
    CHECK_U64(state, VM_DONE);
    CHECK_U64(out.steps_taken, 1u);
    CHECK_U64(out.submissions, 0u);
    CHECK_U64(instance.pc, 4u);
    CHECK_U64(vm.native_steps, 5u);
    CHECK_U64(vm.logic_time, 5u);
    CHECK_U64(vm.guest_eval_count, 0u);

    capture_snapshot(snapshot, &vm, &instance, &backend, &fixture);
    cleanup_package(&package, &instance, NULL);
}

static void case_shared_pack(void)
{
    uint8_t blob[TEST_BLOB_CAP];
    size_t length = build_full_pack(blob);
    ScriptPackage *package = NULL;
    ScriptInstance a;
    ScriptInstance b;
    ScriptVm vm_a;
    ScriptVm vm_b;
    BcrBackend backend;
    BcrBackendOps ops;
    EngineFixture fixture;
    const BcrStats *stats;
    enum ScriptError why = SP_OK;
    VmStepOutput out;
    enum VmState state;
    BcrCompletion completion;
    BcrCompletion altered;
    const BcrRecord *record = NULL;
    const BcrEffect *effect = NULL;
    uint32_t index;
    uint32_t pc_before;
    uint64_t native_before;
    uint64_t logic_before;
    uint64_t pending_before;
    uint64_t next_before;
    uint32_t records_before;
    uint32_t effects_before;
    uint32_t submissions_before;
    uint32_t engine_before;
    uint32_t dispatch_before;

    current_case = "shared_pack_s0_s4";
    ++cases_run;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    CHECK_U64(mount_blob(&package, blob, length, 7u, &why), MOUNT_OK);
    CHECK_U64(why, SP_OK);
    CHECK(script_bind(&a, package, 1u, 1u, 101u));
    CHECK(script_bind(&b, package, 2u, 1u, 202u));
    CHECK(script_view(&a) == script_view(&b));
    a.slots[0] = 1u;
    b.slots[0] = 0u;
    fixture_init(&fixture, BCR_DISPOSE_PENDING, 0,
                 BCR_DISPOSE_IMMEDIATE, 0);
    setup_backend(&backend, &ops, &fixture);
    stats = bcr_backend_stats(&backend);

    /* B has visible=false and jumps straight from S1 to S4. */
    script_vm_init(&vm_b, 1u);
    state = script_vm_step(&vm_b, &b, &backend, TEST_THREAD, 16u, &out);
    CHECK_U64(state, VM_DONE);
    CHECK_U64(out.state, VM_DONE);
    CHECK_U64(out.steps_taken, 3u);
    CHECK_U64(out.submissions, 0u);
    CHECK_U64(out.pc, 4u);
    CHECK_U64(b.pc, 4u);
    CHECK_U64(b.slots[0], 0u);
    CHECK_U64(vm_b.native_steps, 3u);
    CHECK_U64(vm_b.logic_time, 3u);
    CHECK_U64(vm_b.guest_eval_count, 0u);
    CHECK_U64(vm_b.next_sequence, 1u);
    CHECK_U64(vm_b.boolean_reg, 0u);
    CHECK_U64(fixture.dispatch_calls, 0u);
    CHECK_U64(stats->submissions, 0u);
    CHECK_U64(stats->engine_calls, 0u);
    CHECK_U64(bcr_backend_record_count(&backend), 0u);
    CHECK_U64(script_vm_step(&vm_b, &b, &backend, TEST_THREAD, 16u, &out),
              VM_DONE);
    CHECK_U64(b.pc, 4u);

    /* A runs S0..S2 and waits for the unique SHOW ack. */
    script_vm_init(&vm_a, 1u);
    state = script_vm_step(&vm_a, &a, &backend, TEST_THREAD, 16u, &out);
    CHECK_U64(state, VM_WAIT_ACK);
    CHECK_U64(out.state, VM_WAIT_ACK);
    CHECK_U64(out.pc, 2u);
    CHECK_U64(out.steps_taken, 3u);
    CHECK_U64(out.submissions, 1u);
    CHECK_U64(out.last_submit_status, BCR_SUBMIT_PENDING);
    CHECK_U64(a.pc, 2u);
    CHECK_U64(a.slots[0], 1u);
    CHECK_U64(vm_a.boolean_reg, 1u);
    CHECK_U64(vm_a.native_steps, 3u);
    CHECK_U64(vm_a.logic_time, 3u);
    CHECK_U64(vm_a.guest_eval_count, 0u);
    CHECK_U64(vm_a.pending_cmd_seq, 1u);
    CHECK_U64(vm_a.next_sequence, 2u);
    CHECK_U64(vm_a.last_origin.statement_no, 3u);
    CHECK_U64(vm_a.last_origin.source_offset, 2u);
    CHECK_U64(vm_a.last_origin.converted_offset, 2u);
    CHECK_U64(fixture.dispatch_calls, 1u);
    CHECK_U64(fixture.calls_by_kind[BCR_KIND_SHOW_TEXT], 1u);
    CHECK_U64(fixture.calls_by_kind[BCR_KIND_WAIT_INPUT], 0u);
    CHECK_U64(stats->submissions, 1u);
    CHECK_U64(stats->accepted_total, 1u);
    CHECK_U64(stats->accepted_pending, 1u);
    CHECK_U64(stats->pending_count, 1u);
    CHECK_U64(stats->engine_calls, 1u);
    CHECK_U64(stats->effect_count, 0u);
    CHECK_U64(bcr_backend_record_count(&backend), 1u);

    /* Five further schedules during WAIT_ACK do nothing and resend nothing. */
    pc_before = a.pc;
    native_before = vm_a.native_steps;
    logic_before = vm_a.logic_time;
    pending_before = vm_a.pending_cmd_seq;
    next_before = vm_a.next_sequence;
    records_before = bcr_backend_record_count(&backend);
    effects_before = bcr_backend_effect_count(&backend);
    submissions_before = stats->submissions;
    engine_before = stats->engine_calls;
    dispatch_before = fixture.dispatch_calls;
    for (index = 0u; index < 5u; ++index) {
        state = script_vm_step(&vm_a, &a, &backend, TEST_THREAD, 16u, &out);
        CHECK_U64(state, VM_WAIT_ACK);
        CHECK_U64(out.state, VM_WAIT_ACK);
        CHECK_U64(out.steps_taken, 0u);
        CHECK_U64(out.submissions, 0u);
        CHECK_U64(out.pc, pc_before);
        CHECK_U64(a.pc, pc_before);
        CHECK_U64(vm_a.native_steps, native_before);
        CHECK_U64(vm_a.logic_time, logic_before);
        CHECK_U64(vm_a.pending_cmd_seq, pending_before);
        CHECK_U64(vm_a.next_sequence, next_before);
        CHECK_U64(bcr_backend_record_count(&backend), records_before);
        CHECK_U64(bcr_backend_effect_count(&backend), effects_before);
        CHECK_U64(stats->submissions, submissions_before);
        CHECK_U64(stats->engine_calls, engine_before);
        CHECK_U64(fixture.dispatch_calls, dispatch_before);
    }

    /* Input before the ack is not consumed by WAIT_ACK. */
    CHECK_U64(script_vm_on_input(&vm_a, 1u, 1u, 1u), 0u);
    CHECK_U64(vm_a.state, VM_WAIT_ACK);
    CHECK_U64(a.pc, pc_before);

    memset(&completion, 0, sizeof(completion));
    completion.instance_id = 1u;
    completion.generation = 1u;
    completion.sequence = 1u;
    completion.thread_id = TEST_THREAD;
    completion.result_code = 0;
    completion.result_value = 0u;

    /* Wrong thread/sequence/generation/instance acks are ignored. */
    altered = completion;
    altered.thread_id = TEST_THREAD + 1u;
    CHECK_U64(script_vm_on_ack(&vm_a, &altered), 0u);
    altered = completion;
    altered.sequence = 2u;
    CHECK_U64(script_vm_on_ack(&vm_a, &altered), 0u);
    altered = completion;
    altered.generation = 2u;
    CHECK_U64(script_vm_on_ack(&vm_a, &altered), 0u);
    altered = completion;
    altered.instance_id = 2u;
    CHECK_U64(script_vm_on_ack(&vm_a, &altered), 0u);
    CHECK_U64(vm_a.state, VM_WAIT_ACK);
    CHECK_U64(a.pc, 2u);

    /* One matching ack advances pc; duplicates never advance or re-effect. */
    CHECK_U64(bcr_backend_ack(&backend, &completion), BCR_ACK_COMMITTED);
    CHECK_U64(script_vm_on_ack(&vm_a, &completion), 1u);
    CHECK_U64(vm_a.state, VM_RUNNING);
    CHECK_U64(a.pc, 3u);
    CHECK_U64(vm_a.pending_cmd_seq, 0u);
    CHECK_U64(vm_a.native_steps, 3u);
    CHECK_U64(vm_a.logic_time, 3u);
    CHECK_U64(stats->pending_count, 0u);
    CHECK_U64(stats->completed_total, 1u);
    CHECK_U64(stats->effect_count, 1u);
    CHECK_U64(script_vm_on_ack(&vm_a, &completion), 0u);
    CHECK_U64(bcr_backend_ack(&backend, &completion), BCR_ACK_DUPLICATE);
    altered = completion;
    altered.result_code = 9;
    altered.result_value = 123u;
    CHECK_U64(bcr_backend_ack(&backend, &altered), BCR_ACK_DUPLICATE);
    CHECK_U64(script_vm_on_ack(&vm_a, &altered), 0u);
    CHECK_U64(vm_a.state, VM_RUNNING);
    CHECK_U64(a.pc, 3u);
    CHECK_U64(vm_a.native_steps, 3u);
    CHECK_U64(vm_a.logic_time, 3u);
    CHECK_U64(stats->completed_total, 1u);
    CHECK_U64(stats->failed_total, 0u);
    CHECK_U64(stats->effect_count, 1u);
    CHECK_U64(stats->duplicate_acks, 2u);
    CHECK_U64(bcr_backend_record_count(&backend), 1u);

    CHECK_U64(bcr_backend_query(&backend, 1u, 1u, 1u, &record),
              BCR_QUERY_FOUND);
    CHECK(record != NULL);
    if (record != NULL) {
        CHECK_U64(record->command.kind, BCR_KIND_SHOW_TEXT);
        CHECK_U64(record->command.params.kind, BCR_PARAM_SHOW_TEXT);
        CHECK_U64(record->command.sequence, 1u);
        CHECK_U64(record->command.origin.script_id, 1u);
        CHECK_U64(record->command.origin.script_version, 1u);
        CHECK_U64(record->command.origin.statement_no, 3u);
        CHECK_U64(record->command.origin.source_offset, 2u);
        CHECK_U64(record->command.origin.converted_offset, 2u);
        CHECK_U64(record->state, BCR_RECORD_COMPLETED);
        CHECK(strcmp(record->command.params.value.show_text.text,
                     "first line") == 0);
        CHECK(record->command.params.value.show_text.text_id != 0u);
        CHECK(record->command.params.value.show_text.box_w != 0u);
        CHECK(record->command.params.value.show_text.box_h != 0u);
    }
    effect = bcr_backend_effect_at(&backend, 0u);
    CHECK(effect != NULL);
    if (effect != NULL) {
        CHECK_U64(effect->kind, BCR_KIND_SHOW_TEXT);
        CHECK_U64(effect->instance_id, 1u);
        CHECK_U64(effect->sequence, 1u);
        CHECK(strcmp(effect->visible_text, "first line") == 0);
        CHECK_U64(effect->state_before, 0u);
        CHECK(effect->state_after != 0u);
    }

    /* A reaches S3 WAIT_INPUT and submits exactly one WAIT_INPUT command. */
    state = script_vm_step(&vm_a, &a, &backend, TEST_THREAD, 16u, &out);
    CHECK_U64(state, VM_WAIT_INPUT);
    CHECK_U64(out.state, VM_WAIT_INPUT);
    CHECK_U64(out.pc, 3u);
    CHECK_U64(out.steps_taken, 1u);
    CHECK_U64(out.submissions, 1u);
    CHECK_U64(out.last_submit_status, BCR_SUBMIT_IMMEDIATE);
    CHECK_U64(a.pc, 3u);
    CHECK_U64(vm_a.native_steps, 4u);
    CHECK_U64(vm_a.logic_time, 4u);
    CHECK_U64(vm_a.pending_cmd_seq, 0u);
    CHECK_U64(vm_a.next_sequence, 3u);
    CHECK_U64(vm_a.wait_mask, 1u);
    CHECK_U64(vm_a.wait_instance_id, 1u);
    CHECK_U64(vm_a.wait_generation, 1u);
    CHECK_U64(vm_a.last_origin.statement_no, 4u);
    CHECK_U64(fixture.calls_by_kind[BCR_KIND_SHOW_TEXT], 1u);
    CHECK_U64(fixture.calls_by_kind[BCR_KIND_WAIT_INPUT], 1u);
    CHECK_U64(stats->submissions, 2u);
    CHECK_U64(stats->accepted_immediate, 1u);
    CHECK_U64(stats->accepted_pending, 1u);
    CHECK_U64(stats->completed_total, 2u);
    CHECK_U64(stats->effect_count, 2u);
    CHECK_U64(bcr_backend_record_count(&backend), 2u);
    CHECK_U64(bcr_backend_query(&backend, 1u, 1u, 2u, &record),
              BCR_QUERY_FOUND);
    CHECK(record != NULL);
    if (record != NULL) {
        CHECK_U64(record->command.kind, BCR_KIND_WAIT_INPUT);
        CHECK_U64(record->command.params.kind, BCR_PARAM_WAIT_INPUT);
        CHECK_U64(record->command.origin.statement_no, 4u);
        CHECK_U64(record->command.origin.source_offset, 3u);
        CHECK_U64(record->state, BCR_RECORD_IMMEDIATE);
        CHECK_U64(record->command.params.value.wait_input.input_mask, 1u);
        CHECK_U64(record->command.params.value.wait_input.replay_tick, 3u);
        CHECK_U64(record->command.params.value.wait_input.resume_statement_no,
                  5u);
    }

    /* Five schedules during WAIT_INPUT preserve pc/time and resend nothing. */
    pc_before = a.pc;
    native_before = vm_a.native_steps;
    logic_before = vm_a.logic_time;
    pending_before = vm_a.pending_cmd_seq;
    next_before = vm_a.next_sequence;
    records_before = bcr_backend_record_count(&backend);
    effects_before = bcr_backend_effect_count(&backend);
    submissions_before = stats->submissions;
    engine_before = stats->engine_calls;
    dispatch_before = fixture.dispatch_calls;
    for (index = 0u; index < 5u; ++index) {
        state = script_vm_step(&vm_a, &a, &backend, TEST_THREAD, 16u, &out);
        CHECK_U64(state, VM_WAIT_INPUT);
        CHECK_U64(out.state, VM_WAIT_INPUT);
        CHECK_U64(out.steps_taken, 0u);
        CHECK_U64(out.submissions, 0u);
        CHECK_U64(out.pc, pc_before);
        CHECK_U64(a.pc, pc_before);
        CHECK_U64(vm_a.native_steps, native_before);
        CHECK_U64(vm_a.logic_time, logic_before);
        CHECK_U64(vm_a.pending_cmd_seq, pending_before);
        CHECK_U64(vm_a.next_sequence, next_before);
        CHECK_U64(bcr_backend_record_count(&backend), records_before);
        CHECK_U64(bcr_backend_effect_count(&backend), effects_before);
        CHECK_U64(stats->submissions, submissions_before);
        CHECK_U64(stats->engine_calls, engine_before);
        CHECK_U64(fixture.dispatch_calls, dispatch_before);
    }

    /* Old generation, wrong mask, and wrong instance inputs are ignored. */
    CHECK_U64(script_vm_on_input(&vm_a, 1u, 2u, 1u), 0u);
    CHECK_U64(script_vm_on_input(&vm_a, 1u, 1u, 2u), 0u);
    CHECK_U64(script_vm_on_input(&vm_a, 2u, 1u, 1u), 0u);
    CHECK_U64(script_vm_on_input(&vm_a, 1u, 1u, 0u), 0u);
    CHECK_U64(vm_a.state, VM_WAIT_INPUT);
    CHECK_U64(a.pc, 3u);
    CHECK_U64(vm_a.wait_mask, 1u);

    CHECK_U64(script_vm_on_input(&vm_a, 1u, 1u, 1u), 1u);
    CHECK_U64(vm_a.state, VM_RUNNING);
    CHECK_U64(a.pc, 4u);
    CHECK_U64(vm_a.wait_mask, 0u);
    CHECK_U64(vm_a.native_steps, 4u);
    CHECK_U64(vm_a.logic_time, 4u);
    CHECK_U64(vm_a.last_input_mask, 1u);
    CHECK_U64(script_vm_on_input(&vm_a, 1u, 1u, 1u), 0u);
    CHECK_U64(a.pc, 4u);
    CHECK_U64(vm_a.state, VM_RUNNING);

    /* S4 RETURN marks done without submitting anything else. */
    state = script_vm_step(&vm_a, &a, &backend, TEST_THREAD, 16u, &out);
    CHECK_U64(state, VM_DONE);
    CHECK_U64(out.state, VM_DONE);
    CHECK_U64(out.steps_taken, 1u);
    CHECK_U64(out.submissions, 0u);
    CHECK_U64(a.pc, 4u);
    CHECK_U64(vm_a.native_steps, 5u);
    CHECK_U64(vm_a.logic_time, 5u);
    CHECK_U64(vm_a.guest_eval_count, 0u);
    CHECK_U64(vm_a.last_origin.statement_no, 5u);
    CHECK_U64(vm_a.last_origin.source_offset, 4u);
    CHECK_U64(vm_a.last_origin.converted_offset, 4u);
    CHECK_U64(stats->submissions, 2u);
    CHECK_U64(stats->engine_calls, 2u);
    CHECK_U64(stats->effect_count, 2u);
    CHECK_U64(bcr_backend_record_count(&backend), 2u);
    CHECK_U64(a.slots[0], 1u);
    CHECK_U64(b.slots[0], 0u);
    CHECK(script_vm_step(&vm_a, &a, &backend, TEST_THREAD, 16u, &out) ==
          VM_DONE);
    CHECK_U64(stats->submissions, 2u);

    cleanup_package(&package, &a, &b);
}

static void case_budget_equivalence(void)
{
    RunSnapshot full;
    RunSnapshot single;

    current_case = "budget_one_equivalence";
    ++cases_run;
    memset(&full, 0, sizeof(full));
    memset(&single, 0, sizeof(single));
    run_budget_mode(0, &full);
    run_budget_mode(1, &single);

    CHECK_U64(single.state, full.state);
    CHECK_U64(single.state, VM_DONE);
    CHECK_U64(single.fault, full.fault);
    CHECK_U64(single.pc, full.pc);
    CHECK_U64(single.pc, 4u);
    CHECK_U64(single.native_steps, full.native_steps);
    CHECK_U64(single.logic_time, full.logic_time);
    CHECK_U64(single.guest_eval_count, 0u);
    CHECK_U64(single.pending_cmd_seq, full.pending_cmd_seq);
    CHECK_U64(single.next_sequence, full.next_sequence);
    CHECK_U64(single.boolean_reg, full.boolean_reg);
    CHECK_U64(single.record_count, full.record_count);
    CHECK_U64(single.effect_count, full.effect_count);
    CHECK_U64(single.dispatch_calls, full.dispatch_calls);
    CHECK_U64(single.show_calls, full.show_calls);
    CHECK_U64(single.wait_calls, full.wait_calls);
    CHECK_U64(single.final_slot, full.final_slot);
    CHECK_U64(single.final_slot, 1u);
    CHECK_U64(single.record_count, 2u);
    CHECK_U64(single.effect_count, 2u);
    CHECK_U64(single.show_calls, 1u);
    CHECK_U64(single.wait_calls, 1u);
    CHECK_U64(single.last_origin.script_id, full.last_origin.script_id);
    CHECK_U64(single.last_origin.script_version,
              full.last_origin.script_version);
    CHECK_U64(single.last_origin.source_offset,
              full.last_origin.source_offset);
    CHECK_U64(single.last_origin.converted_offset,
              full.last_origin.converted_offset);
    CHECK_U64(single.last_origin.statement_no,
              full.last_origin.statement_no);
    CHECK(memcmp(&single.stats, &full.stats, sizeof(full.stats)) == 0);
    CHECK(memcmp(single.records, full.records, sizeof(full.records)) == 0);
    CHECK(memcmp(single.effects, full.effects, sizeof(full.effects)) == 0);
}

static void case_unknown_opcode(void)
{
    uint8_t blob[TEST_BLOB_CAP];
    size_t length = build_full_pack(blob);
    ScriptPackage *package = NULL;
    ScriptInstance instance;
    ScriptVm vm;
    BcrBackend backend;
    BcrBackendOps ops;
    EngineFixture fixture;
    enum ScriptError why = SP_OK;
    VmStepOutput out;
    enum VmState state;
    uint32_t index;
    uint64_t native_before;
    uint64_t logic_before;

    current_case = "unknown_opcode";
    ++cases_run;
    put_le32(blob + SP_HEADER_SIZE, 99u);
    CHECK_U64(mount_blob(&package, blob, length, 7u, &why), MOUNT_INVALID);
    CHECK_U64(why, SP_OPCODE);
    CHECK(package == NULL);
    CHECK_U64(live_allocs, 0u);

    length = build_full_pack(blob);
    memset(&instance, 0, sizeof(instance));
    CHECK_U64(mount_blob(&package, blob, length, 7u, &why), MOUNT_OK);
    CHECK(script_bind(&instance, package, 1u, 1u, 101u));
    instance.slots[0] = 1u;
    corrupt_row(&instance, 0u, 99u, 0u);
    fixture_init(&fixture, BCR_DISPOSE_IMMEDIATE, 0,
                 BCR_DISPOSE_IMMEDIATE, 0);
    setup_backend(&backend, &ops, &fixture);
    script_vm_init(&vm, 1u);

    state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 8u, &out);
    CHECK_U64(state, VM_UNSUPPORTED);
    CHECK_U64(out.state, VM_UNSUPPORTED);
    CHECK_U64(out.fault, VM_FAULT_NONE);
    CHECK_U64(out.steps_taken, 0u);
    CHECK_U64(out.submissions, 0u);
    CHECK_U64(instance.pc, 0u);
    CHECK_U64(vm.native_steps, 0u);
    CHECK_U64(vm.logic_time, 0u);
    CHECK_U64(vm.guest_eval_count, 0u);
    CHECK_U64(vm.next_sequence, 1u);
    CHECK_U64(vm.last_origin.statement_no, 1u);
    CHECK_U64(fixture.dispatch_calls, 0u);
    CHECK_U64(bcr_backend_stats(&backend)->submissions, 0u);
    CHECK_U64(bcr_backend_record_count(&backend), 0u);
    CHECK(strcmp(script_vm_state_name(vm.state), "VM_UNSUPPORTED") == 0);
    CHECK(strcmp(script_vm_fault_name(vm.fault), "VM_FAULT_NONE") == 0);

    native_before = vm.native_steps;
    logic_before = vm.logic_time;
    for (index = 0u; index < 3u; ++index) {
        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 8u,
                               &out);
        CHECK_U64(state, VM_UNSUPPORTED);
        CHECK_U64(out.steps_taken, 0u);
        CHECK_U64(instance.pc, 0u);
        CHECK_U64(vm.native_steps, native_before);
        CHECK_U64(vm.logic_time, logic_before);
        CHECK_U64(fixture.dispatch_calls, 0u);
    }
    cleanup_package(&package, &instance, NULL);
}

static void case_pc_and_operand_faults(void)
{
    static const struct {
        uint32_t opcode;
        uint32_t operand;
        enum VmFault fault;
    } bad_rows[] = {
        { SP_READ, 256u, VM_FAULT_OPERAND },
        { SP_JUMP_FALSE, 17u, VM_FAULT_OPERAND },
        { SP_JUMP_FALSE, 80u, VM_FAULT_OPERAND },
        { SP_SHOW, 200u, VM_FAULT_OPERAND },
        { SP_WAIT_INPUT, 1u, VM_FAULT_OPERAND },
        { SP_RETURN, 1u, VM_FAULT_OPERAND }
    };
    uint8_t blob[TEST_BLOB_CAP];
    size_t length;
    ScriptPackage *package = NULL;
    ScriptInstance instance;
    ScriptVm vm;
    BcrBackend backend;
    BcrBackendOps ops;
    EngineFixture fixture;
    enum ScriptError why = SP_OK;
    VmStepOutput out;
    enum VmState state;
    uint32_t index;

    current_case = "pc_and_operand_faults";
    ++cases_run;

    /* Out-of-bounds pc faults before dispatch and preserves the value. */
    length = build_full_pack(blob);
    memset(&instance, 0, sizeof(instance));
    CHECK_U64(mount_blob(&package, blob, length, 7u, &why), MOUNT_OK);
    CHECK(script_bind(&instance, package, 1u, 1u, 101u));
    instance.pc = script_view(&instance)->count;
    fixture_init(&fixture, BCR_DISPOSE_IMMEDIATE, 0,
                 BCR_DISPOSE_IMMEDIATE, 0);
    setup_backend(&backend, &ops, &fixture);
    script_vm_init(&vm, 1u);
    state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 8u, &out);
    CHECK_U64(state, VM_FAULT);
    CHECK_U64(out.fault, VM_FAULT_PC);
    CHECK_U64(out.steps_taken, 0u);
    CHECK_U64(out.submissions, 0u);
    CHECK_U64(instance.pc, 5u);
    CHECK_U64(vm.native_steps, 0u);
    CHECK_U64(vm.logic_time, 0u);
    CHECK_U64(fixture.dispatch_calls, 0u);
    CHECK_U64(bcr_backend_stats(&backend)->submissions, 0u);
    for (index = 0u; index < 3u; ++index) {
        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 8u,
                               &out);
        CHECK_U64(state, VM_FAULT);
        CHECK_U64(instance.pc, 5u);
        CHECK_U64(vm.native_steps, 0u);
        CHECK_U64(bcr_backend_stats(&backend)->submissions, 0u);
    }
    cleanup_package(&package, &instance, NULL);

    /* A bound id/generation without a package fails strict view validation. */
    memset(&instance, 0, sizeof(instance));
    instance.id = 1u;
    instance.generation = 1u;
    instance.package = NULL;
    fixture_init(&fixture, BCR_DISPOSE_IMMEDIATE, 0,
                 BCR_DISPOSE_IMMEDIATE, 0);
    setup_backend(&backend, &ops, &fixture);
    script_vm_init(&vm, 1u);
    state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 8u, &out);
    CHECK_U64(state, VM_FAULT);
    CHECK_U64(out.fault, VM_FAULT_VIEW);
    CHECK_U64(out.pc, 0u);
    CHECK_U64(vm.native_steps, 0u);
    CHECK_U64(vm.logic_time, 0u);
    CHECK_U64(fixture.dispatch_calls, 0u);

    /* Each malformed operand faults before any command dispatch. */
    for (index = 0u; index < (uint32_t)(sizeof(bad_rows) /
                                        sizeof(bad_rows[0])); ++index) {
        length = build_full_pack(blob);
        package = NULL;
        memset(&instance, 0, sizeof(instance));
        CHECK_U64(mount_blob(&package, blob, length, 7u, &why), MOUNT_OK);
        CHECK(script_bind(&instance, package, 1u, 1u, 101u));
        instance.slots[0] = 1u;
        corrupt_row(&instance, 0u, bad_rows[index].opcode,
                    bad_rows[index].operand);
        fixture_init(&fixture, BCR_DISPOSE_IMMEDIATE, 0,
                     BCR_DISPOSE_IMMEDIATE, 0);
        setup_backend(&backend, &ops, &fixture);
        script_vm_init(&vm, 1u);
        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 8u,
                               &out);
        CHECK_U64(state, VM_FAULT);
        CHECK_U64(out.state, VM_FAULT);
        CHECK_U64(out.fault, bad_rows[index].fault);
        CHECK_U64(out.steps_taken, 0u);
        CHECK_U64(out.submissions, 0u);
        CHECK_U64(instance.pc, 0u);
        CHECK_U64(vm.native_steps, 0u);
        CHECK_U64(vm.logic_time, 0u);
        CHECK_U64(fixture.dispatch_calls, 0u);
        CHECK_U64(bcr_backend_stats(&backend)->submissions, 0u);
        CHECK_U64(bcr_backend_record_count(&backend), 0u);
        cleanup_package(&package, &instance, NULL);
    }

    /* A SHOW string at the public text cap cannot be truncated or overrun. */
    {
        RowSpec rows[2];
        char long_text[65];
        memset(rows, 0, sizeof(rows));
        rows[0].opcode = SP_SHOW;
        rows[0].operand = 0u;
        rows[1].opcode = SP_RETURN;
        rows[1].operand = 0u;
        rows[1].source_offset = 1u;
        rows[1].converted_offset = 1u;
        memset(long_text, 'a', 64u);
        long_text[64] = '\0';
        length = build_pack_blob(blob, rows, 2u, long_text, 65u);
        package = NULL;
        memset(&instance, 0, sizeof(instance));
        CHECK_U64(mount_blob(&package, blob, length, 7u, &why), MOUNT_OK);
        CHECK(script_bind(&instance, package, 1u, 1u, 101u));
        fixture_init(&fixture, BCR_DISPOSE_IMMEDIATE, 0,
                     BCR_DISPOSE_IMMEDIATE, 0);
        setup_backend(&backend, &ops, &fixture);
        script_vm_init(&vm, 1u);
        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 8u,
                               &out);
        CHECK_U64(state, VM_FAULT);
        CHECK_U64(out.fault, VM_FAULT_STRING);
        CHECK_U64(instance.pc, 0u);
        CHECK_U64(vm.native_steps, 0u);
        CHECK_U64(vm.logic_time, 0u);
        CHECK_U64(fixture.dispatch_calls, 0u);
        cleanup_package(&package, &instance, NULL);
    }
}

static void case_safe_faults(void)
{
    uint8_t blob[TEST_BLOB_CAP];
    size_t length;
    ScriptPackage *package = NULL;
    ScriptInstance instance;
    ScriptVm vm;
    BcrBackend backend;
    BcrBackendOps ops;
    EngineFixture fixture;
    const BcrStats *stats;
    enum ScriptError why = SP_OK;
    VmStepOutput out;
    enum VmState state;
    const BcrRecord *record = NULL;
    BcrCompletion completion;
    BcrCompletion bad_completion;
    uint32_t index;
    uint32_t submissions_before;
    uint32_t engine_before;
    uint32_t record_before;
    uint32_t dispatch_before;
    uint64_t native_before;
    uint64_t logic_before;
    uint64_t next_before;

    current_case = "safe_fault_rejected";
    ++cases_run;
    length = build_full_pack(blob);
    memset(&instance, 0, sizeof(instance));
    CHECK_U64(mount_blob(&package, blob, length, 7u, &why), MOUNT_OK);
    CHECK(script_bind(&instance, package, 1u, 1u, 101u));
    instance.slots[0] = 1u;
    fixture_init(&fixture, BCR_DISPOSE_REJECT_PRECOMMIT, 77,
                 BCR_DISPOSE_IMMEDIATE, 0);
    setup_backend(&backend, &ops, &fixture);
    stats = bcr_backend_stats(&backend);
    script_vm_init(&vm, 1u);

    state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 16u, &out);
    CHECK_U64(state, VM_FAULT);
    CHECK_U64(out.state, VM_FAULT);
    CHECK_U64(out.fault, VM_FAULT_REJECTED);
    CHECK_U64(out.pc, 2u);
    CHECK_U64(out.steps_taken, 3u);
    CHECK_U64(out.submissions, 1u);
    CHECK_U64(out.last_submit_status, BCR_SUBMIT_REJECTED);
    CHECK_U64(out.last_submit_error, BCR_ERR_ENGINE_REJECTED);
    CHECK_U64(out.last_engine_code, 77);
    CHECK_U64(instance.pc, 2u);
    CHECK_U64(vm.native_steps, 3u);
    CHECK_U64(vm.logic_time, 2u);
    CHECK_U64(vm.guest_eval_count, 0u);
    CHECK_U64(vm.next_sequence, 2u);
    CHECK_U64(vm.pending_cmd_seq, 0u);
    CHECK_U64(stats->submissions, 1u);
    CHECK_U64(stats->engine_calls, 1u);
    CHECK_U64(stats->accepted_total, 0u);
    CHECK_U64(stats->rejected_precommit, 1u);
    CHECK_U64(stats->rejected_engine, 1u);
    CHECK_U64(stats->effect_count, 0u);
    CHECK_U64(bcr_backend_record_count(&backend), 1u);
    CHECK_U64(bcr_backend_query(&backend, 1u, 1u, 1u, &record),
              BCR_QUERY_FOUND);
    CHECK(record != NULL);
    if (record != NULL) {
        CHECK_U64(record->state, BCR_RECORD_REJECTED);
        CHECK_U64(record->error, BCR_ERR_ENGINE_REJECTED);
        CHECK_U64(record->engine_code, 77);
    }

    submissions_before = stats->submissions;
    engine_before = stats->engine_calls;
    record_before = bcr_backend_record_count(&backend);
    dispatch_before = fixture.dispatch_calls;
    native_before = vm.native_steps;
    logic_before = vm.logic_time;
    next_before = vm.next_sequence;
    for (index = 0u; index < 5u; ++index) {
        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 16u,
                               &out);
        CHECK_U64(state, VM_FAULT);
        CHECK_U64(out.fault, VM_FAULT_REJECTED);
        CHECK_U64(out.steps_taken, 0u);
        CHECK_U64(out.submissions, 0u);
        CHECK_U64(instance.pc, 2u);
        CHECK_U64(vm.native_steps, native_before);
        CHECK_U64(vm.logic_time, logic_before);
        CHECK_U64(vm.next_sequence, next_before);
        CHECK_U64(stats->submissions, submissions_before);
        CHECK_U64(stats->engine_calls, engine_before);
        CHECK_U64(bcr_backend_record_count(&backend), record_before);
        CHECK_U64(fixture.dispatch_calls, dispatch_before);
    }
    cleanup_package(&package, &instance, NULL);

    current_case = "safe_fault_unknown";
    ++cases_run;
    length = build_full_pack(blob);
    package = NULL;
    memset(&instance, 0, sizeof(instance));
    CHECK_U64(mount_blob(&package, blob, length, 7u, &why), MOUNT_OK);
    CHECK(script_bind(&instance, package, 1u, 1u, 101u));
    instance.slots[0] = 1u;
    fixture_init(&fixture, BCR_DISPOSE_UNKNOWN, 0,
                 BCR_DISPOSE_IMMEDIATE, 0);
    setup_backend(&backend, &ops, &fixture);
    stats = bcr_backend_stats(&backend);
    script_vm_init(&vm, 1u);

    state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 16u, &out);
    CHECK_U64(state, VM_FAULT);
    CHECK_U64(out.fault, VM_FAULT_UNKNOWN);
    CHECK_U64(out.last_submit_status, BCR_SUBMIT_UNKNOWN);
    CHECK_U64(instance.pc, 2u);
    CHECK_U64(vm.native_steps, 3u);
    CHECK_U64(vm.logic_time, 2u);
    CHECK_U64(vm.next_sequence, 2u);
    CHECK_U64(stats->submissions, 1u);
    CHECK_U64(stats->engine_calls, 1u);
    CHECK_U64(stats->unknown_count, 1u);
    CHECK_U64(stats->accepted_total, 0u);
    CHECK_U64(stats->effect_count, 0u);
    CHECK_U64(bcr_backend_record_count(&backend), 1u);

    submissions_before = stats->submissions;
    engine_before = stats->engine_calls;
    record_before = bcr_backend_record_count(&backend);
    dispatch_before = fixture.dispatch_calls;
    native_before = vm.native_steps;
    logic_before = vm.logic_time;
    next_before = vm.next_sequence;
    for (index = 0u; index < 5u; ++index) {
        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 16u,
                               &out);
        CHECK_U64(state, VM_FAULT);
        CHECK_U64(out.fault, VM_FAULT_UNKNOWN);
        CHECK_U64(instance.pc, 2u);
        CHECK_U64(vm.native_steps, native_before);
        CHECK_U64(vm.logic_time, logic_before);
        CHECK_U64(vm.next_sequence, next_before);
        CHECK_U64(stats->submissions, submissions_before);
        CHECK_U64(stats->engine_calls, engine_before);
        CHECK_U64(bcr_backend_record_count(&backend), record_before);
        CHECK_U64(fixture.dispatch_calls, dispatch_before);
    }

    /* A late completion settles the backend record, not the faulted VM. */
    memset(&completion, 0, sizeof(completion));
    completion.instance_id = 1u;
    completion.generation = 1u;
    completion.sequence = 1u;
    completion.thread_id = TEST_THREAD;
    completion.result_code = 0;
    CHECK_U64(bcr_backend_ack(&backend, &completion), BCR_ACK_COMMITTED);
    CHECK_U64(stats->late_unknown_commits, 1u);
    CHECK_U64(stats->effect_count, 1u);
    CHECK_U64(script_vm_on_ack(&vm, &completion), 0u);
    CHECK_U64(vm.state, VM_FAULT);
    CHECK_U64(instance.pc, 2u);
    state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 16u, &out);
    CHECK_U64(state, VM_FAULT);
    CHECK_U64(out.submissions, 0u);
    CHECK_U64(instance.pc, 2u);
    cleanup_package(&package, &instance, NULL);

    current_case = "safe_fault_async_failed_ack";
    ++cases_run;
    length = build_full_pack(blob);
    package = NULL;
    memset(&instance, 0, sizeof(instance));
    CHECK_U64(mount_blob(&package, blob, length, 7u, &why), MOUNT_OK);
    CHECK(script_bind(&instance, package, 1u, 1u, 101u));
    instance.slots[0] = 1u;
    fixture_init(&fixture, BCR_DISPOSE_PENDING, 0,
                 BCR_DISPOSE_IMMEDIATE, 0);
    setup_backend(&backend, &ops, &fixture);
    stats = bcr_backend_stats(&backend);
    script_vm_init(&vm, 1u);

    state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 16u, &out);
    CHECK_U64(state, VM_WAIT_ACK);
    CHECK_U64(instance.pc, 2u);
    CHECK_U64(vm.pending_cmd_seq, 1u);
    memset(&completion, 0, sizeof(completion));
    completion.instance_id = 1u;
    completion.generation = 1u;
    completion.sequence = 1u;
    completion.thread_id = TEST_THREAD;
    completion.result_code = 5;
    completion.result_value = 99u;
    bad_completion = completion;
    bad_completion.thread_id = TEST_THREAD + 1u;
    CHECK_U64(script_vm_on_ack(&vm, &bad_completion), 0u);
    CHECK_U64(vm.state, VM_WAIT_ACK);
    CHECK_U64(script_vm_on_ack(&vm, &completion), 1u);
    CHECK_U64(vm.state, VM_FAULT);
    CHECK_U64(vm.fault, VM_FAULT_ACK_FAILED);
    CHECK_U64(instance.pc, 2u);
    CHECK_U64(vm.pending_cmd_seq, 0u);
    CHECK_U64(script_vm_on_ack(&vm, &completion), 0u);
    CHECK_U64(bcr_backend_ack(&backend, &completion), BCR_ACK_FAILED);
    CHECK_U64(stats->failed_total, 1u);
    CHECK_U64(stats->completed_total, 0u);
    CHECK_U64(stats->effect_count, 0u);
    CHECK_U64(bcr_backend_query(&backend, 1u, 1u, 1u, &record),
              BCR_QUERY_FOUND);
    CHECK(record != NULL);
    if (record != NULL)
        CHECK_U64(record->state, BCR_RECORD_FAILED);
    submissions_before = stats->submissions;
    for (index = 0u; index < 3u; ++index) {
        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 16u,
                               &out);
        CHECK_U64(state, VM_FAULT);
        CHECK_U64(instance.pc, 2u);
        CHECK_U64(stats->submissions, submissions_before);
    }
    cleanup_package(&package, &instance, NULL);
}

static void case_pending_wait_input_ack(void)
{
    uint8_t blob[TEST_BLOB_CAP];
    size_t length = build_full_pack(blob);
    ScriptPackage *package = NULL;
    ScriptInstance instance;
    ScriptVm vm;
    BcrBackend backend;
    BcrBackendOps ops;
    EngineFixture fixture;
    const BcrStats *stats;
    enum ScriptError why = SP_OK;
    VmStepOutput out;
    enum VmState state;
    BcrCompletion completion;
    uint32_t index;

    current_case = "pending_wait_input_ack";
    ++cases_run;
    memset(&instance, 0, sizeof(instance));
    CHECK_U64(mount_blob(&package, blob, length, 7u, &why), MOUNT_OK);
    CHECK(script_bind(&instance, package, 1u, 1u, 101u));
    instance.slots[0] = 1u;
    fixture_init(&fixture, BCR_DISPOSE_IMMEDIATE, 0,
                 BCR_DISPOSE_PENDING, 0);
    setup_backend(&backend, &ops, &fixture);
    stats = bcr_backend_stats(&backend);
    script_vm_init(&vm, 1u);

    state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 16u, &out);
    CHECK_U64(state, VM_WAIT_ACK);
    CHECK_U64(out.pc, 3u);
    CHECK_U64(out.steps_taken, 4u);
    CHECK_U64(out.submissions, 2u);
    CHECK_U64(instance.pc, 3u);
    CHECK_U64(vm.pending_cmd_seq, 2u);
    CHECK_U64(vm.pending_kind, VM_PENDING_WAIT_INPUT);
    CHECK_U64(vm.wait_mask, 1u);
    CHECK_U64(vm.native_steps, 4u);
    CHECK_U64(vm.logic_time, 4u);
    CHECK_U64(vm.next_sequence, 3u);
    CHECK_U64(stats->pending_count, 1u);
    CHECK_U64(stats->accepted_pending, 1u);
    CHECK_U64(stats->completed_total, 1u);
    CHECK_U64(stats->effect_count, 1u);

    CHECK_U64(script_vm_on_input(&vm, 1u, 1u, 1u), 0u);
    for (index = 0u; index < 3u; ++index) {
        state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 16u,
                               &out);
        CHECK_U64(state, VM_WAIT_ACK);
        CHECK_U64(instance.pc, 3u);
        CHECK_U64(stats->submissions, 2u);
    }

    memset(&completion, 0, sizeof(completion));
    completion.instance_id = 1u;
    completion.generation = 1u;
    completion.sequence = 2u;
    completion.thread_id = TEST_THREAD;
    completion.result_code = 0;
    CHECK_U64(bcr_backend_ack(&backend, &completion), BCR_ACK_COMMITTED);
    CHECK_U64(script_vm_on_ack(&vm, &completion), 1u);
    CHECK_U64(vm.state, VM_WAIT_INPUT);
    CHECK_U64(instance.pc, 3u);
    CHECK_U64(vm.pending_cmd_seq, 0u);
    CHECK_U64(vm.wait_mask, 1u);
    CHECK_U64(vm.native_steps, 4u);
    CHECK_U64(vm.logic_time, 4u);
    CHECK_U64(stats->completed_total, 2u);
    CHECK_U64(stats->effect_count, 2u);
    CHECK_U64(script_vm_on_ack(&vm, &completion), 0u);
    CHECK_U64(script_vm_on_input(&vm, 1u, 1u, 1u), 1u);
    CHECK_U64(instance.pc, 4u);
    state = script_vm_step(&vm, &instance, &backend, TEST_THREAD, 16u, &out);
    CHECK_U64(state, VM_DONE);
    CHECK_U64(vm.native_steps, 5u);
    CHECK_U64(vm.logic_time, 5u);
    CHECK_U64(vm.guest_eval_count, 0u);

    cleanup_package(&package, &instance, NULL);
}

int main(void)
{
    script_vm_init(NULL, 0u);
    CHECK_U64(script_vm_on_ack(NULL, NULL), 0u);
    CHECK_U64(script_vm_on_input(NULL, 1u, 1u, 1u), 0u);
    CHECK(script_vm_state_name((enum VmState)0) != NULL);
    CHECK(script_vm_fault_name((enum VmFault)99) != NULL);

    case_shared_pack();
    case_budget_equivalence();
    case_unknown_opcode();
    case_pc_and_operand_faults();
    case_safe_faults();
    case_pending_wait_input_ack();

    if (failures != 0u) {
        printf("RESULT FAIL cases=%u assertions=%u failures=%u\n",
               cases_run, assertions, failures);
        return 1;
    }
    printf("SCRIPT_VM_FIXTURE PASS cases=%u assertions=%u failures=0\n",
           cases_run, assertions);
    return 0;
}
