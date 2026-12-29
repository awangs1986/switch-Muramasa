#include "obj_bind.h"
#include "reentry_frame.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OBJ_CB_LOG_CAP 128u

static unsigned g_checks;
static unsigned g_obj_cases;
static unsigned g_valid_parses;
static unsigned g_obj_bindings;
static unsigned g_diag_parses;
static unsigned g_rf_cases;
static uint64_t g_hash_162;
static uint64_t g_hash_371;

static void check(int cond, const char *msg)
{
    ++g_checks;
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        exit(1);
    }
}

static void check_obj_status(ObjStatus actual, ObjStatus expected,
                             const char *msg)
{
    ++g_checks;
    if (actual != expected) {
        fprintf(stderr, "FAIL: %s expected=%s actual=%s\n", msg,
                obj_status_name(expected), obj_status_name(actual));
        exit(1);
    }
}

static void check_rf_status(RfStatus actual, RfStatus expected,
                            const char *msg)
{
    ++g_checks;
    if (actual != expected) {
        fprintf(stderr, "FAIL: %s expected=%s actual=%s\n", msg,
                rf_status_name(expected), rf_status_name(actual));
        exit(1);
    }
}

/* ------------------------------------------------------------------------- */
/* Ticket 19: shared read-only descriptions and mutable target bindings.     */
/* ------------------------------------------------------------------------- */

typedef struct CbHook {
    struct CbCapture *capture;
    uint32_t id;
} CbHook;

typedef struct CbCapture {
    uint32_t count;
    uint32_t id[OBJ_CB_LOG_CAP];
    uint32_t binding_id[OBJ_CB_LOG_CAP];
    uint32_t target_object_id[OBJ_CB_LOG_CAP];
    uint32_t node_index[OBJ_CB_LOG_CAP];
    uint32_t apply_sequence[OBJ_CB_LOG_CAP];
    uint32_t target_revision[OBJ_CB_LOG_CAP];
    char key[OBJ_CB_LOG_CAP][OBJ_MAX_KEY];
    uint64_t value[OBJ_CB_LOG_CAP];
    uint64_t target_value_at_cb[OBJ_CB_LOG_CAP];
} CbCapture;

static void record_callback(void *ctx, const ObjBindEvent *event,
                            const ObjTarget *target)
{
    CbHook *hook = (CbHook *)ctx;
    CbCapture *capture = hook->capture;
    uint64_t observed = 0u;
    uint32_t index;
    size_t key_len;

    check(capture->count < OBJ_CB_LOG_CAP, "callback capture capacity");
    check(obj_target_get(target, event->key, &observed) == OBJ_OK,
          "callback observes committed key");
    check(observed == event->value, "callback observes committed value");
    check(target->object_id == event->target_object_id,
          "callback target object identity");
    check(target->revision == event->target_revision,
          "callback target revision");
    key_len = strlen(event->key);
    check(key_len > 0u && key_len < OBJ_MAX_KEY, "callback key length");

    index = capture->count;
    capture->id[index] = hook->id;
    capture->binding_id[index] = event->binding_id;
    capture->target_object_id[index] = event->target_object_id;
    capture->node_index[index] = event->node_index;
    capture->apply_sequence[index] = event->apply_sequence;
    capture->target_revision[index] = event->target_revision;
    memset(capture->key[index], 0, OBJ_MAX_KEY);
    memcpy(capture->key[index], event->key, key_len + 1u);
    capture->value[index] = event->value;
    capture->target_value_at_cb[index] = observed;
    ++capture->count;
}

static void init_callbacks(ObjCallbacks *callbacks, CbCapture *capture,
                           CbHook *hooks, uint32_t count, uint32_t id_base)
{
    uint32_t i;
    memset(capture, 0, sizeof(*capture));
    memset(callbacks, 0, sizeof(*callbacks));
    for (i = 0u; i < count; ++i) {
        memset(&hooks[i], 0, sizeof(hooks[i]));
        hooks[i].capture = capture;
        hooks[i].id = id_base + i;
        callbacks->entries[i].fn = record_callback;
        callbacks->entries[i].ctx = &hooks[i];
    }
    callbacks->count = count;
}

static void check_callback(const CbCapture *capture, uint32_t index,
                           uint32_t id, const char *key, uint64_t value,
                           uint32_t binding_id, uint32_t object_id,
                           uint32_t node_index, uint32_t apply_sequence)
{
    check(index < capture->count, "callback entry exists");
    check(capture->id[index] == id, "callback id/table order");
    check(strcmp(capture->key[index], key) == 0, "callback key order");
    check(capture->value[index] == value, "callback value");
    check(capture->target_value_at_cb[index] == value,
          "callback target value");
    check(capture->binding_id[index] == binding_id, "callback binding id");
    check(capture->target_object_id[index] == object_id,
          "callback object id");
    check(capture->node_index[index] == node_index, "callback node index");
    check(capture->apply_sequence[index] == apply_sequence,
          "callback apply sequence");
}

static void obj_set_var(ObjInit *init, uint32_t index, uint64_t value)
{
    check(index < OBJ_MAX_VARS, "var index");
    init->vars[index] = value;
    if (init->var_count <= index) {
        init->var_count = index + 1u;
    }
}

static void obj_set_dyn(ObjInit *init, uint32_t index, const char *key)
{
    size_t len;
    check(index < OBJ_MAX_DYN_KEYS, "dyn index");
    len = strlen(key);
    check(len > 0u && len < OBJ_MAX_KEY, "dyn key length");
    memset(init->dyn_keys[index], 0, OBJ_MAX_KEY);
    memcpy(init->dyn_keys[index], key, len + 1u);
    if (init->dyn_key_count <= index) {
        init->dyn_key_count = index + 1u;
    }
}

static uint64_t test_fnv(const uint8_t *data, size_t len)
{
    uint64_t hash = 1469598103934665603ULL;
    size_t i;
    for (i = 0u; i < len; ++i) {
        hash ^= (uint64_t)data[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static uint8_t *build_padded_input(const char *base, size_t target_len,
                                   size_t *out_len)
{
    size_t base_len = strlen(base);
    size_t pos;
    uint8_t *buffer;

    check(target_len > base_len, "padding target larger than base");
    check(base_len > 0u && base[base_len - 1u] == '\n',
          "base input ends with newline");
    buffer = (uint8_t *)malloc(target_len);
    check(buffer != NULL, "fixture allocation");
    memcpy(buffer, base, base_len);
    pos = base_len;
    while (pos < target_len) {
        size_t remaining = target_len - pos;
        if (remaining >= 64u) {
            buffer[pos] = (uint8_t)'#';
            memset(buffer + pos + 1u, 'x', 62u);
            buffer[pos + 63u] = (uint8_t)'\n';
            pos += 64u;
        } else if (remaining == 1u) {
            buffer[pos] = (uint8_t)'\n';
            ++pos;
        } else {
            buffer[pos] = (uint8_t)'#';
            if (remaining > 2u) {
                memset(buffer + pos + 1u, 'x', remaining - 2u);
            }
            buffer[pos + remaining - 1u] = (uint8_t)'\n';
            pos += remaining;
        }
    }
    check(pos == target_len, "padded input exact length");
    *out_len = target_len;
    return buffer;
}

static void parse_valid(const uint8_t *input, size_t len, ObjDesc *desc,
                        ObjParseReport *report)
{
    ObjStatus status = obj_desc_parse(input, len, desc, report);
    check_obj_status(status, OBJ_OK, "valid object description parse");
    ++g_valid_parses;
    if (g_obj_cases < 11u) {
        ++g_diag_parses;
    }
    check(report->bytes_scanned == (uint32_t)len,
          "parse scans exact input bytes");
    check(report->nodes_registered == desc->node_count,
          "parse registered node count");
    check(desc->source_bytes == (uint32_t)len, "desc source length");
    check(desc->source_hash == test_fnv(input, len), "desc source hash");
    check(obj_desc_verify(desc) == 1, "sealed desc verifies");
}

static void binding_setup(ObjBinding *binding, uint32_t binding_id,
                          const ObjDesc *desc, ObjTarget *target)
{
    check_obj_status(obj_binding_init(binding, binding_id, desc), OBJ_OK,
                     "binding init");
    check_obj_status(obj_binding_attach(binding, target), OBJ_OK,
                     "binding attach");
    ++g_obj_bindings;
}

static void print_obj_report(const char *label, const ObjBindReport *report)
{
    printf("OBJ_REPORT label=%s instance=%u object=%u desc_scanned=%u "
           "raw_scanned=%u applied=%u writes=%u callbacks=%u superseded=%u "
           "dyn_keys=%u dyn_values=%u seq=%u epoch=%u\n",
           label, report->binding_id, report->target_object_id,
           report->descriptor_nodes_scanned, report->source_bytes_scanned,
           report->nodes_applied, report->target_writes,
           report->callbacks_invoked, report->nodes_superseded,
           report->dynamic_keys_resolved, report->dynamic_values_resolved,
           report->apply_sequence, report->target_epoch);
}

static void apply_ok(ObjBinding *binding, const ObjInit *init,
                     const ObjCallbacks *callbacks, const char *label,
                     ObjBindReport *out)
{
    ObjBindReport report;
    ObjStatus status = obj_binding_apply(binding, init, callbacks, &report);
    check_obj_status(status, OBJ_OK, label);
    print_obj_report(label, &report);
    check(report.binding_id == binding->binding_id,
          "report binding identity");
    check(report.target_object_id == binding->target->object_id,
          "report target identity");
    check(report.descriptor_nodes_scanned == binding->desc->node_count,
          "report descriptor scan count");
    check(report.source_bytes_scanned == 0u,
          "binding does not rescan source bytes");
    check(report.nodes_applied > 0u, "report applied nodes");
    check(report.callbacks_invoked == report.callbacks_planned,
          "planned callbacks all invoked");
    if (out != NULL) {
        *out = report;
    }
}

static void replace_ok(ObjBinding *binding, ObjTarget *new_target,
                       const ObjInit *init, const ObjCallbacks *callbacks,
                       const char *label, ObjBindReport *out)
{
    ObjBindReport report;
    ObjStatus status = obj_binding_replace_target(binding, new_target, init,
                                                  callbacks, &report);
    check_obj_status(status, OBJ_OK, label);
    print_obj_report(label, &report);
    check(report.binding_id == binding->binding_id,
          "replace report binding identity");
    check(report.target_object_id == new_target->object_id,
          "replace report target identity");
    check(report.descriptor_nodes_scanned == binding->desc->node_count,
          "replace descriptor scan count");
    check(report.source_bytes_scanned == 0u,
          "replace does not rescan source");
    check(report.nodes_applied > 0u, "replace applied nodes");
    check(report.callbacks_invoked == report.callbacks_planned,
          "replace callbacks all invoked");
    if (out != NULL) {
        *out = report;
    }
}

static void target_expect(const ObjTarget *target, const char *key,
                          uint64_t expected, const char *msg)
{
    uint64_t actual = 0u;
    ObjStatus status = obj_target_get(target, key, &actual);
    check_obj_status(status, OBJ_OK, msg);
    check(actual == expected, msg);
}

static void target_expect_missing(const ObjTarget *target, const char *key,
                                  const char *msg)
{
    uint64_t actual = 0u;
    check_obj_status(obj_target_get(target, key, &actual),
                     OBJ_ERR_MISSING_KEY, msg);
}

static void view_expect(const ObjView *view, const char *key,
                        uint64_t expected, const char *msg)
{
    uint64_t actual = 0u;
    check_obj_status(obj_view_get(view, key, &actual), OBJ_OK, msg);
    check(actual == expected, msg);
}

static void obj_case_end(const char *label, uint32_t bytes)
{
    ++g_obj_cases;
    printf("OBJ_CASE %u label=%s bytes=%u result=PASS\n",
           g_obj_cases, label, bytes);
}

static const char *CFG_MAIN =
    "OBJ1\n"
    "N alpha @0 c0\n"
    "N beta @1 c1\n"
    "N shared 42 -\n"
    "D 0 @2 c2\n"
    "N triple 1 -\n"
    "N triple 2 c3\n"
    "D 1 500 c4\n"
    "N final @3 -\n";

static void init_main_a(ObjInit *init)
{
    obj_init_zero(init);
    obj_set_dyn(init, 0u, "delta");
    obj_set_dyn(init, 1u, "gamma");
    obj_set_var(init, 0u, 10u);
    obj_set_var(init, 1u, 20u);
    obj_set_var(init, 2u, 30u);
    obj_set_var(init, 3u, 40u);
}

static void init_main_b(ObjInit *init)
{
    obj_init_zero(init);
    obj_set_dyn(init, 0u, "omega");
    obj_set_dyn(init, 1u, "sigma");
    obj_set_var(init, 0u, 11u);
    obj_set_var(init, 1u, 22u);
    obj_set_var(init, 2u, 33u);
    obj_set_var(init, 3u, 44u);
}

static void check_main_target(const ObjTarget *target, int variant_b)
{
    if (variant_b == 0) {
        check(target->slot_count == 7u, "main A slot count");
        target_expect(target, "alpha", 10u, "main A alpha");
        target_expect(target, "beta", 20u, "main A beta");
        target_expect(target, "shared", 42u, "main A shared");
        target_expect(target, "delta", 30u, "main A dynamic key");
        target_expect(target, "gamma", 500u, "main A dynamic key 2");
        target_expect(target, "triple", 2u, "main A duplicate winner");
        target_expect(target, "final", 40u, "main A final");
        target_expect_missing(target, "omega", "main A no B key");
    } else {
        check(target->slot_count == 7u, "main B slot count");
        target_expect(target, "alpha", 11u, "main B alpha");
        target_expect(target, "beta", 22u, "main B beta");
        target_expect(target, "shared", 42u, "main B shared");
        target_expect(target, "omega", 33u, "main B dynamic key");
        target_expect(target, "sigma", 500u, "main B dynamic key 2");
        target_expect(target, "triple", 2u, "main B duplicate winner");
        target_expect(target, "final", 44u, "main B final");
        target_expect_missing(target, "delta", "main B no A key");
    }
}

static void check_main_callbacks(const CbCapture *capture, int variant_b,
                                 uint32_t binding_id, uint32_t object_id)
{
    uint32_t i;
    static const char *keys_a[5] = {"alpha", "beta", "delta", "triple",
                                    "gamma"};
    static const char *keys_b[5] = {"alpha", "beta", "omega", "triple",
                                    "sigma"};
    uint64_t values_a[5] = {10u, 20u, 30u, 2u, 500u};
    uint64_t values_b[5] = {11u, 22u, 33u, 2u, 500u};
    uint32_t nodes[5] = {0u, 1u, 3u, 5u, 6u};

    check(capture->count == 5u, "main callback count");
    for (i = 0u; i < 5u; ++i) {
        check_callback(capture, i, i,
                       variant_b == 0 ? keys_a[i] : keys_b[i],
                       variant_b == 0 ? values_a[i] : values_b[i],
                       binding_id, object_id, nodes[i], 1u);
    }
}

static void obj_case_01_large_162(void)
{
    const size_t target_len = 162096u;
    size_t len = 0u;
    uint8_t *input = build_padded_input(CFG_MAIN, target_len, &len);
    ObjDesc desc;
    ObjParseReport parse_report;
    ObjInit init_a;
    ObjInit init_b;
    ObjCallbacks cbs_a;
    ObjCallbacks cbs_b;
    CbCapture cap_a;
    CbCapture cap_b;
    CbHook hooks_a[6];
    CbHook hooks_b[6];
    ObjTarget target_a;
    ObjTarget target_b;
    ObjBinding bind_a;
    ObjBinding bind_b;
    ObjBindReport report_a;
    ObjBindReport report_b;
    ObjView view_a;
    ObjView view_b;

    parse_valid(input, len, &desc, &parse_report);
    g_hash_162 = parse_report.source_hash;
    check(parse_report.nodes_registered == 8u, "main node count");
    check(parse_report.literal_duplicate_keys == 1u,
          "main literal duplicate count");
    init_main_a(&init_a);
    init_main_b(&init_b);
    init_callbacks(&cbs_a, &cap_a, hooks_a, 5u, 0u);
    init_callbacks(&cbs_b, &cap_b, hooks_b, 5u, 0u);
    obj_target_init(&target_a, 1101u);
    obj_target_init(&target_b, 1102u);
    binding_setup(&bind_a, 101u, &desc, &target_a);
    binding_setup(&bind_b, 102u, &desc, &target_b);
    apply_ok(&bind_a, &init_a, &cbs_a, "case01_A", &report_a);
    apply_ok(&bind_b, &init_b, &cbs_b, "case01_B", &report_b);

    check(report_a.nodes_applied == 7u && report_a.nodes_superseded == 1u &&
          report_a.dynamic_keys_resolved == 2u &&
          report_a.dynamic_values_resolved == 4u &&
          report_a.callbacks_invoked == 5u && report_a.target_writes == 7u &&
          report_a.apply_sequence == 1u && report_a.target_epoch == 1u,
          "case01 A report counts");
    check(report_b.nodes_applied == 7u && report_b.nodes_superseded == 1u &&
          report_b.dynamic_keys_resolved == 2u &&
          report_b.dynamic_values_resolved == 4u &&
          report_b.callbacks_invoked == 5u && report_b.target_writes == 7u,
          "case01 B report counts");
    check_main_target(&target_a, 0);
    check_main_target(&target_b, 1);
    check_main_callbacks(&cap_a, 0, 101u, 1101u);
    check_main_callbacks(&cap_b, 1, 102u, 1102u);
    check_obj_status(obj_binding_view(&bind_a, &view_a), OBJ_OK,
                     "case01 view A");
    check_obj_status(obj_binding_view(&bind_b, &view_b), OBJ_OK,
                     "case01 view B");
    view_expect(&view_a, "alpha", 10u, "case01 A view");
    view_expect(&view_b, "alpha", 11u, "case01 B view");
    check(target_a.revision == 1u && target_b.revision == 1u,
          "case01 target revisions");
    obj_binding_close(&bind_a);
    obj_binding_close(&bind_b);
    free(input);
    obj_case_end("large_162096_shared_desc_two_targets", 162096u);
}

static void obj_case_02_large_162_reparse(void)
{
    const size_t target_len = 162096u;
    size_t len = 0u;
    uint8_t *input = build_padded_input(CFG_MAIN, target_len, &len);
    ObjDesc desc;
    ObjParseReport parse_report;
    ObjInit init_a;
    ObjCallbacks cbs;
    CbCapture cap;
    CbHook hooks[6];
    ObjTarget target;
    ObjBinding binding;
    ObjBindReport report;

    parse_valid(input, len, &desc, &parse_report);
    check(parse_report.source_hash == g_hash_162,
          "second 162096 parse same content hash");
    init_main_a(&init_a);
    init_callbacks(&cbs, &cap, hooks, 5u, 0u);
    obj_target_init(&target, 1103u);
    binding_setup(&binding, 103u, &desc, &target);
    apply_ok(&binding, &init_a, &cbs, "case02_A", &report);
    check(report.target_object_id == 1103u && report.target_writes == 7u,
          "case02 report identity and writes");
    check_main_target(&target, 0);
    check_main_callbacks(&cap, 0, 103u, 1103u);
    obj_binding_close(&binding);
    free(input);
    obj_case_end("large_162096_reparse_independent_instance", 162096u);
}

static void obj_case_03_large_371(void)
{
    const size_t target_len = 371896u;
    size_t len = 0u;
    uint8_t *input = build_padded_input(CFG_MAIN, target_len, &len);
    ObjDesc desc;
    ObjParseReport parse_report;
    ObjInit init_a;
    ObjInit init_b;
    ObjCallbacks cbs_a;
    ObjCallbacks cbs_b;
    CbCapture cap_a;
    CbCapture cap_b;
    CbHook hooks_a[6];
    CbHook hooks_b[6];
    ObjTarget target_a;
    ObjTarget target_b;
    ObjBinding bind_a;
    ObjBinding bind_b;
    ObjBindReport report_a;
    ObjBindReport report_b;

    parse_valid(input, len, &desc, &parse_report);
    g_hash_371 = parse_report.source_hash;
    check(parse_report.nodes_registered == 8u, "371896 node count");
    check(parse_report.bytes_scanned == 371896u, "371896 exact scan");
    init_main_b(&init_a);
    init_main_a(&init_b);
    init_callbacks(&cbs_a, &cap_a, hooks_a, 5u, 0u);
    init_callbacks(&cbs_b, &cap_b, hooks_b, 5u, 0u);
    obj_target_init(&target_a, 1104u);
    obj_target_init(&target_b, 1105u);
    binding_setup(&bind_a, 104u, &desc, &target_a);
    binding_setup(&bind_b, 105u, &desc, &target_b);
    apply_ok(&bind_a, &init_a, &cbs_a, "case03_A", &report_a);
    apply_ok(&bind_b, &init_b, &cbs_b, "case03_B", &report_b);
    check(report_a.nodes_applied == 7u && report_b.nodes_applied == 7u,
          "case03 applied counts");
    check_main_target(&target_a, 1);
    check_main_target(&target_b, 0);
    check_main_callbacks(&cap_a, 1, 104u, 1104u);
    check_main_callbacks(&cap_b, 0, 105u, 1105u);
    obj_binding_close(&bind_a);
    obj_binding_close(&bind_b);
    free(input);
    obj_case_end("large_371896_shared_desc_two_targets", 371896u);
}

static void obj_case_04_large_371_reparse(void)
{
    const size_t target_len = 371896u;
    size_t len = 0u;
    uint8_t *input = build_padded_input(CFG_MAIN, target_len, &len);
    ObjDesc desc;
    ObjParseReport parse_report;
    ObjInit init_b;
    ObjCallbacks cbs;
    CbCapture cap;
    CbHook hooks[6];
    ObjTarget target;
    ObjBinding binding;
    ObjBindReport report;

    parse_valid(input, len, &desc, &parse_report);
    check(parse_report.source_hash == g_hash_371,
          "second 371896 parse same content hash");
    init_main_b(&init_b);
    init_callbacks(&cbs, &cap, hooks, 5u, 0u);
    obj_target_init(&target, 1106u);
    binding_setup(&binding, 106u, &desc, &target);
    apply_ok(&binding, &init_b, &cbs, "case04_B", &report);
    check(report.target_object_id == 1106u, "case04 object id");
    check_main_target(&target, 1);
    check_main_callbacks(&cap, 1, 106u, 1106u);
    obj_binding_close(&binding);
    free(input);
    obj_case_end("large_371896_reparse_independent_instance", 371896u);
}

static const char *CFG_DUP =
    "OBJ1\n"
    "N dup 10 c0\n"
    "N keep 11 c1\n"
    "N dup 20 c2\n"
    "N dup 30 -\n"
    "N keep @0 c3\n";

static void obj_case_05_duplicate_literal(void)
{
    const char *input = CFG_DUP;
    size_t len = strlen(input);
    ObjDesc desc;
    ObjParseReport parse_report;
    ObjInit init;
    ObjCallbacks cbs;
    CbCapture cap;
    CbHook hooks[4];
    ObjTarget target;
    ObjBinding binding;
    ObjBindReport report;

    parse_valid((const uint8_t *)input, len, &desc, &parse_report);
    check(parse_report.nodes_registered == 5u, "dup node count");
    check(parse_report.literal_duplicate_keys == 3u,
          "dup literal duplicate diagnostics");
    obj_init_zero(&init);
    obj_set_var(&init, 0u, 44u);
    init_callbacks(&cbs, &cap, hooks, 4u, 0u);
    obj_target_init(&target, 1107u);
    binding_setup(&binding, 107u, &desc, &target);
    apply_ok(&binding, &init, &cbs, "case05_dup", &report);
    check(report.nodes_applied == 2u && report.nodes_superseded == 3u &&
          report.callbacks_planned == 1u && report.callbacks_invoked == 1u &&
          report.target_writes == 2u, "dup overwrite counts");
    check(target.slot_count == 2u, "dup effective slots");
    target_expect(&target, "dup", 30u, "dup later value wins");
    target_expect(&target, "keep", 44u, "keep later value wins");
    check(cap.count == 1u, "dup superseded callbacks suppressed");
    check_callback(&cap, 0u, 3u, "keep", 44u, 107u, 1107u, 4u, 1u);
    obj_binding_close(&binding);
    obj_case_end("duplicate_literal_overwrite_callback", (uint32_t)len);
}

static const char *CFG_DYN_COLLISION =
    "OBJ1\n"
    "N lit 100 c0\n"
    "D 0 200 c1\n"
    "N dynvar @0 c2\n"
    "D 0 @1 -\n"
    "N tail @2 c3\n";

static void obj_case_06_dynamic_collision(void)
{
    const char *input = CFG_DYN_COLLISION;
    size_t len = strlen(input);
    ObjDesc desc;
    ObjParseReport parse_report;
    ObjInit init;
    ObjCallbacks cbs;
    CbCapture cap;
    CbHook hooks[5];
    ObjTarget target;
    ObjBinding binding;
    ObjBindReport report;

    parse_valid((const uint8_t *)input, len, &desc, &parse_report);
    obj_init_zero(&init);
    obj_set_dyn(&init, 0u, "lit");
    obj_set_var(&init, 0u, 111u);
    obj_set_var(&init, 1u, 222u);
    obj_set_var(&init, 2u, 333u);
    init_callbacks(&cbs, &cap, hooks, 5u, 0u);
    obj_target_init(&target, 1108u);
    binding_setup(&binding, 108u, &desc, &target);
    apply_ok(&binding, &init, &cbs, "case06_dyncollision", &report);
    check(report.nodes_applied == 3u && report.nodes_superseded == 2u &&
          report.dynamic_keys_resolved == 2u &&
          report.dynamic_values_resolved == 3u &&
          report.callbacks_invoked == 2u, "dyn collision counts");
    check(target.slot_count == 3u, "dyn collision slots");
    target_expect(&target, "lit", 222u, "dyn collision last wins");
    target_expect(&target, "dynvar", 111u, "dynvar value");
    target_expect(&target, "tail", 333u, "tail value");
    check(cap.count == 2u, "dyn collision callbacks");
    check_callback(&cap, 0u, 2u, "dynvar", 111u, 108u, 1108u, 2u, 1u);
    check_callback(&cap, 1u, 3u, "tail", 333u, 108u, 1108u, 4u, 1u);
    obj_binding_close(&binding);
    obj_case_end("dynamic_key_collision_overwrite", (uint32_t)len);
}

static const char *CFG_VARS =
    "OBJ1\n"
    "N a @0 c0\n"
    "N b @1 c1\n"
    "N c @2 c2\n"
    "N d @3 c3\n";

static void obj_case_07_shared_desc_init_isolation(void)
{
    const char *input = CFG_VARS;
    size_t len = strlen(input);
    ObjDesc desc;
    ObjParseReport parse_report;
    ObjInit init_a;
    ObjInit init_b;
    ObjCallbacks cbs_a;
    ObjCallbacks cbs_b;
    CbCapture cap_a;
    CbCapture cap_b;
    CbHook hooks_a[4];
    CbHook hooks_b[4];
    ObjTarget target_a;
    ObjTarget target_b;
    ObjBinding bind_a;
    ObjBinding bind_b;
    ObjBindReport report_a;
    ObjBindReport report_b;
    uint32_t i;

    parse_valid((const uint8_t *)input, len, &desc, &parse_report);
    obj_init_zero(&init_a);
    obj_set_var(&init_a, 0u, 10u);
    obj_set_var(&init_a, 1u, 20u);
    obj_set_var(&init_a, 2u, 30u);
    obj_set_var(&init_a, 3u, 40u);
    obj_init_zero(&init_b);
    obj_set_var(&init_b, 0u, 5u);
    obj_set_var(&init_b, 1u, 6u);
    obj_set_var(&init_b, 2u, 7u);
    obj_set_var(&init_b, 3u, 8u);
    init_callbacks(&cbs_a, &cap_a, hooks_a, 4u, 0u);
    init_callbacks(&cbs_b, &cap_b, hooks_b, 4u, 100u);
    obj_target_init(&target_a, 1109u);
    obj_target_init(&target_b, 1110u);
    binding_setup(&bind_a, 109u, &desc, &target_a);
    binding_setup(&bind_b, 110u, &desc, &target_b);
    apply_ok(&bind_a, &init_a, &cbs_a, "case07_A", &report_a);
    apply_ok(&bind_b, &init_b, &cbs_b, "case07_B", &report_b);
    target_expect(&target_a, "a", 10u, "case07 A a");
    target_expect(&target_a, "b", 20u, "case07 A b");
    target_expect(&target_a, "c", 30u, "case07 A c");
    target_expect(&target_a, "d", 40u, "case07 A d");
    target_expect(&target_b, "a", 5u, "case07 B a");
    target_expect(&target_b, "b", 6u, "case07 B b");
    target_expect(&target_b, "c", 7u, "case07 B c");
    target_expect(&target_b, "d", 8u, "case07 B d");
    check(cap_a.count == 4u && cap_b.count == 4u,
          "case07 callback counts");
    for (i = 0u; i < 4u; ++i) {
        static const char *keys[4] = {"a", "b", "c", "d"};
        check_callback(&cap_a, i, i, keys[i], 10u * (uint64_t)(i + 1u),
                       109u, 1109u, i, 1u);
        check_callback(&cap_b, i, 100u + i, keys[i],
                       5u + (uint64_t)i, 110u, 1110u, i, 1u);
    }
    check(report_a.dynamic_values_resolved == 4u &&
          report_b.dynamic_values_resolved == 4u,
          "case07 dynamic value counts");
    obj_binding_close(&bind_a);
    obj_binding_close(&bind_b);
    obj_case_end("shared_desc_different_vars_callback_tables",
                 (uint32_t)len);
}

static const char *CFG_DYN_KEYS =
    "OBJ1\n"
    "D 0 @0 c0\n"
    "N static 5 -\n"
    "D 1 @1 c1\n";

static void obj_case_08_dynamic_key_instances(void)
{
    const char *input = CFG_DYN_KEYS;
    size_t len = strlen(input);
    ObjDesc desc;
    ObjParseReport parse_report;
    ObjInit init_a;
    ObjInit init_b;
    ObjCallbacks cbs_a;
    ObjCallbacks cbs_b;
    CbCapture cap_a;
    CbCapture cap_b;
    CbHook hooks_a[2];
    CbHook hooks_b[2];
    ObjTarget target_a;
    ObjTarget target_b;
    ObjBinding bind_a;
    ObjBinding bind_b;
    ObjBindReport report_a;
    ObjBindReport report_b;

    parse_valid((const uint8_t *)input, len, &desc, &parse_report);
    obj_init_zero(&init_a);
    obj_set_dyn(&init_a, 0u, "keyA");
    obj_set_dyn(&init_a, 1u, "keyB");
    obj_set_var(&init_a, 0u, 1u);
    obj_set_var(&init_a, 1u, 2u);
    obj_init_zero(&init_b);
    obj_set_dyn(&init_b, 0u, "other");
    obj_set_dyn(&init_b, 1u, "last");
    obj_set_var(&init_b, 0u, 3u);
    obj_set_var(&init_b, 1u, 4u);
    init_callbacks(&cbs_a, &cap_a, hooks_a, 2u, 0u);
    init_callbacks(&cbs_b, &cap_b, hooks_b, 2u, 0u);
    obj_target_init(&target_a, 1111u);
    obj_target_init(&target_b, 1112u);
    binding_setup(&bind_a, 111u, &desc, &target_a);
    binding_setup(&bind_b, 112u, &desc, &target_b);
    apply_ok(&bind_a, &init_a, &cbs_a, "case08_A", &report_a);
    apply_ok(&bind_b, &init_b, &cbs_b, "case08_B", &report_b);
    target_expect(&target_a, "keyA", 1u, "case08 A keyA");
    target_expect(&target_a, "keyB", 2u, "case08 A keyB");
    target_expect_missing(&target_a, "other", "case08 A no B key");
    target_expect(&target_b, "other", 3u, "case08 B other");
    target_expect(&target_b, "last", 4u, "case08 B last");
    target_expect_missing(&target_b, "keyA", "case08 B no A key");
    target_expect(&target_a, "static", 5u, "case08 A static");
    target_expect(&target_b, "static", 5u, "case08 B static");
    check_callback(&cap_a, 0u, 0u, "keyA", 1u, 111u, 1111u, 0u, 1u);
    check_callback(&cap_a, 1u, 1u, "keyB", 2u, 111u, 1111u, 2u, 1u);
    check_callback(&cap_b, 0u, 0u, "other", 3u, 112u, 1112u, 0u, 1u);
    check_callback(&cap_b, 1u, 1u, "last", 4u, 112u, 1112u, 2u, 1u);
    check(report_a.dynamic_keys_resolved == 2u &&
          report_b.dynamic_keys_resolved == 2u,
          "case08 dynamic key count");
    obj_binding_close(&bind_a);
    obj_binding_close(&bind_b);
    obj_case_end("same_input_different_dynamic_keys", (uint32_t)len);
}

static const char *CFG_CALLBACK_ORDER =
    "OBJ1\n"
    "N z 1 c0\n"
    "N no_cb 2 -\n"
    "N a @0 c1\n"
    "N dup 3 c2\n"
    "N dup 4 c3\n"
    "N y @1 c4\n";

static void obj_case_09_callback_order(void)
{
    const char *input = CFG_CALLBACK_ORDER;
    size_t len = strlen(input);
    ObjDesc desc;
    ObjParseReport parse_report;
    ObjInit init;
    ObjCallbacks cbs;
    CbCapture cap;
    CbHook hooks[5];
    ObjTarget target;
    ObjBinding binding;
    ObjBindReport report;

    parse_valid((const uint8_t *)input, len, &desc, &parse_report);
    obj_init_zero(&init);
    obj_set_var(&init, 0u, 77u);
    obj_set_var(&init, 1u, 88u);
    init_callbacks(&cbs, &cap, hooks, 5u, 0u);
    obj_target_init(&target, 1113u);
    binding_setup(&binding, 113u, &desc, &target);
    apply_ok(&binding, &init, &cbs, "case09_callbacks", &report);
    check(report.nodes_applied == 5u && report.nodes_superseded == 1u &&
          report.callbacks_planned == 4u && report.callbacks_invoked == 4u &&
          report.dynamic_values_resolved == 2u,
          "case09 report counts");
    check(cap.count == 4u, "case09 callback count");
    check_callback(&cap, 0u, 0u, "z", 1u, 113u, 1113u, 0u, 1u);
    check_callback(&cap, 1u, 1u, "a", 77u, 113u, 1113u, 2u, 1u);
    check_callback(&cap, 2u, 3u, "dup", 4u, 113u, 1113u, 4u, 1u);
    check_callback(&cap, 3u, 4u, "y", 88u, 113u, 1113u, 5u, 1u);
    target_expect(&target, "z", 1u, "case09 z");
    target_expect(&target, "no_cb", 2u, "case09 no_cb");
    target_expect(&target, "a", 77u, "case09 a");
    target_expect(&target, "dup", 4u, "case09 dup");
    target_expect(&target, "y", 88u, "case09 y");
    obj_binding_close(&binding);
    obj_case_end("callback_table_order_and_supersede", (uint32_t)len);
}

static const char *CFG_REPLACE =
    "OBJ1\n"
    "N player @0 c0\n"
    "N mode @1 c1\n"
    "D 0 @2 c2\n"
    "N stale 9 -\n";

static void obj_case_10_replace_target(void)
{
    const char *input = CFG_REPLACE;
    size_t len = strlen(input);
    ObjDesc desc;
    ObjParseReport parse_report;
    ObjInit init_a;
    ObjInit init_b;
    ObjCallbacks cbs_a;
    ObjCallbacks cbs_b;
    CbCapture cap_a;
    CbCapture cap_b;
    CbHook hooks_a[3];
    CbHook hooks_b[3];
    ObjTarget old_target;
    ObjTarget new_target;
    ObjBinding binding;
    ObjBindReport report_a;
    ObjBindReport report_b;
    ObjView old_view;
    ObjView new_view;
    uint64_t ignored = 0u;

    parse_valid((const uint8_t *)input, len, &desc, &parse_report);
    obj_init_zero(&init_a);
    obj_set_dyn(&init_a, 0u, "stage");
    obj_set_var(&init_a, 0u, 100u);
    obj_set_var(&init_a, 1u, 1u);
    obj_set_var(&init_a, 2u, 200u);
    obj_init_zero(&init_b);
    obj_set_dyn(&init_b, 0u, "scene");
    obj_set_var(&init_b, 0u, 300u);
    obj_set_var(&init_b, 1u, 2u);
    obj_set_var(&init_b, 2u, 400u);
    init_callbacks(&cbs_a, &cap_a, hooks_a, 3u, 0u);
    init_callbacks(&cbs_b, &cap_b, hooks_b, 3u, 0u);
    obj_target_init(&old_target, 1114u);
    obj_target_init(&new_target, 1115u);
    binding_setup(&binding, 114u, &desc, &old_target);
    apply_ok(&binding, &init_a, &cbs_a, "case10_initial", &report_a);
    check(report_a.apply_sequence == 1u && report_a.target_epoch == 1u,
          "case10 initial sequence/epoch");
    target_expect(&old_target, "player", 100u, "replace old player");
    target_expect(&old_target, "mode", 1u, "replace old mode");
    target_expect(&old_target, "stage", 200u, "replace old stage");
    target_expect(&old_target, "stale", 9u, "replace old stale");
    check_obj_status(obj_binding_view(&binding, &old_view), OBJ_OK,
                     "case10 old view");
    view_expect(&old_view, "player", 100u, "case10 old view value");
    check_callback(&cap_a, 0u, 0u, "player", 100u, 114u, 1114u, 0u, 1u);
    check_callback(&cap_a, 1u, 1u, "mode", 1u, 114u, 1114u, 1u, 1u);
    check_callback(&cap_a, 2u, 2u, "stage", 200u, 114u, 1114u, 2u, 1u);

    replace_ok(&binding, &new_target, &init_b, &cbs_b, "case10_replace",
               &report_b);
    check(report_b.target_object_id == 1115u &&
          report_b.nodes_applied == 4u && report_b.target_writes == 4u &&
          report_b.callbacks_invoked == 3u &&
          report_b.apply_sequence == 2u && report_b.target_epoch == 2u,
          "case10 replace report counts");
    target_expect(&new_target, "player", 300u, "replace new player");
    target_expect(&new_target, "mode", 2u, "replace new mode");
    target_expect(&new_target, "scene", 400u, "replace new scene");
    target_expect(&new_target, "stale", 9u, "replace new stale");
    target_expect_missing(&new_target, "stage", "replace new no old dynamic");
    target_expect(&old_target, "player", 100u, "replace old stays isolated");
    target_expect(&old_target, "stage", 200u, "replace old dynamic stays");
    target_expect_missing(&old_target, "scene", "replace old lacks new key");
    check(old_target.slot_count == 4u && new_target.slot_count == 4u,
          "replace slot isolation");
    check(old_target.revision == 1u && new_target.revision == 1u,
          "replace independent revisions");
    check(old_target.lease_id == 0u && new_target.lease_id == 114u,
          "replace lease moved");
    check(binding.target == &new_target, "replace binding points new target");
    check(binding.target_epoch == 2u, "replace binding epoch");
    check_obj_status(obj_view_get(&old_view, "player", &ignored),
                     OBJ_ERR_STALE_VIEW, "old view rejected after replace");
    check_obj_status(obj_binding_view(&binding, &new_view), OBJ_OK,
                     "case10 new view");
    view_expect(&new_view, "player", 300u, "case10 new view value");
    view_expect(&new_view, "scene", 400u, "case10 new view dynamic");
    check_callback(&cap_b, 0u, 0u, "player", 300u, 114u, 1115u, 0u, 2u);
    check_callback(&cap_b, 1u, 1u, "mode", 2u, 114u, 1115u, 1u, 2u);
    check_callback(&cap_b, 2u, 2u, "scene", 400u, 114u, 1115u, 2u, 2u);
    obj_binding_close(&binding);
    obj_case_end("replace_target_reads_new_values_isolated",
                 (uint32_t)len);
}

static const char *CFG_REPEAT =
    "OBJ1\n"
    "N counter @0 c0\n"
    "N flag 7 -\n";

static void obj_case_11_repeat_apply_view_stale(void)
{
    const char *input = CFG_REPEAT;
    size_t len = strlen(input);
    ObjDesc desc;
    ObjParseReport parse_report;
    ObjInit init;
    ObjCallbacks cbs;
    CbCapture cap;
    CbHook hooks[1];
    ObjTarget target;
    ObjBinding binding;
    ObjBindReport report1;
    ObjBindReport report2;
    ObjView view1;
    ObjView view2;
    uint64_t ignored = 0u;

    parse_valid((const uint8_t *)input, len, &desc, &parse_report);
    obj_init_zero(&init);
    obj_set_var(&init, 0u, 9u);
    init_callbacks(&cbs, &cap, hooks, 1u, 0u);
    obj_target_init(&target, 1116u);
    binding_setup(&binding, 115u, &desc, &target);
    apply_ok(&binding, &init, &cbs, "case11_apply1", &report1);
    target_expect(&target, "counter", 9u, "repeat first counter");
    target_expect(&target, "flag", 7u, "repeat first flag");
    check(target.slot_count == 2u && target.revision == 1u,
          "repeat first target state");
    check_obj_status(obj_binding_view(&binding, &view1), OBJ_OK,
                     "repeat view1");
    view_expect(&view1, "counter", 9u, "repeat view1 value");

    obj_set_var(&init, 0u, 12u);
    apply_ok(&binding, &init, &cbs, "case11_apply2", &report2);
    check(report2.nodes_applied == 2u && report2.target_writes == 2u &&
          report2.callbacks_invoked == 1u && report2.apply_sequence == 2u &&
          report2.target_epoch == 2u, "repeat second report counts");
    target_expect(&target, "counter", 12u, "repeat new counter value");
    target_expect(&target, "flag", 7u, "repeat flag");
    check(target.slot_count == 2u, "repeat no duplicate slots");
    check(target.revision == 2u, "repeat target revision");
    check_obj_status(obj_view_get(&view1, "counter", &ignored),
                     OBJ_ERR_STALE_VIEW, "repeat old view stale");
    check_obj_status(obj_binding_view(&binding, &view2), OBJ_OK,
                     "repeat view2");
    view_expect(&view2, "counter", 12u, "repeat view2 new value");
    check(cap.count == 2u, "repeat callback count");
    check_callback(&cap, 0u, 0u, "counter", 9u, 115u, 1116u, 0u, 1u);
    check_callback(&cap, 1u, 0u, "counter", 12u, 115u, 1116u, 0u, 2u);
    obj_binding_close(&binding);
    obj_case_end("repeat_apply_new_values_stale_old_view", (uint32_t)len);
}

static void obj_negative_tests(void)
{
    ObjDesc bad_desc;
    ObjParseReport bad_report;
    ObjStatus status;
    char many_nodes[4096];
    size_t used;
    uint32_t i;

    /* Parser rejection keeps no sealed description. */
    status = obj_desc_parse((const uint8_t *)"OBJ1\nN bad key\n", 15u,
                            &bad_desc, &bad_report);
    check_obj_status(status, OBJ_ERR_SYNTAX, "negative malformed syntax");
    check(bad_desc.magic == 0u && bad_desc.sealed == 0u,
          "malformed leaves unsealed desc");
    check(bad_report.bytes_scanned == 15u, "malformed scan report");
    status = obj_desc_parse((const uint8_t *)"OBJ1\nD 9 1 -\n", 13u,
                            &bad_desc, &bad_report);
    check_obj_status(status, OBJ_ERR_SYNTAX, "negative bad dyn index");

    used = (size_t)snprintf(many_nodes, sizeof(many_nodes), "OBJ1\n");
    check(used > 0u && used < sizeof(many_nodes), "capacity fixture start");
    for (i = 0u; i < OBJ_MAX_NODES + 1u; ++i) {
        int written = snprintf(many_nodes + used, sizeof(many_nodes) - used,
                               "N k%u 1 -\n", i);
        check(written > 0, "capacity fixture append");
        used += (size_t)written;
        check(used < sizeof(many_nodes), "capacity fixture bounds");
    }
    status = obj_desc_parse((const uint8_t *)many_nodes, used, &bad_desc,
                            &bad_report);
    check_obj_status(status, OBJ_ERR_CAPACITY, "negative node capacity");

    /* Same mutable target cannot be leased by two bindings. */
    {
        const char *input = CFG_REPEAT;
        size_t len = strlen(input);
        ObjDesc desc;
        ObjParseReport parse_report;
        ObjTarget target;
        ObjBinding first;
        ObjBinding second;

        parse_valid((const uint8_t *)input, len, &desc, &parse_report);
        obj_target_init(&target, 1117u);
        check_obj_status(obj_binding_init(&first, 116u, &desc), OBJ_OK,
                         "neg lease first init");
        check_obj_status(obj_binding_attach(&first, &target), OBJ_OK,
                         "neg lease first attach");
        check_obj_status(obj_binding_init(&second, 117u, &desc), OBJ_OK,
                         "neg lease second init");
        check_obj_status(obj_binding_attach(&second, &target),
                         OBJ_ERR_TARGET_LEASED, "neg shared target lease");
        check(target.slot_count == 0u, "neg lease target untouched");
        obj_binding_close(&first);
        obj_binding_close(&second);
        printf("OBJ_NEG case=shared_mutable_target status=target-leased "
               "writes=0 PASS\n");
    }

    /* Shared descriptor mutation is detected before any write. */
    {
        const char *input = CFG_REPEAT;
        size_t len = strlen(input);
        ObjDesc desc;
        ObjParseReport parse_report;
        ObjInit init;
        ObjCallbacks cbs;
        CbCapture cap;
        CbHook hooks[1];
        ObjTarget target;
        ObjBinding binding;
        ObjBindReport report;
        ObjDesc mutated;

        parse_valid((const uint8_t *)input, len, &desc, &parse_report);
        mutated = desc;
        mutated.nodes[0].literal_key[0] = 'X';
        check_obj_status(obj_binding_init(&binding, 118u, &mutated),
                         OBJ_ERR_DESC, "negative tampered desc at init");
        check_obj_status(obj_binding_init(&binding, 118u, &desc), OBJ_OK,
                         "neg desc binding init");
        obj_target_init(&target, 1118u);
        check_obj_status(obj_binding_attach(&binding, &target), OBJ_OK,
                         "neg desc binding attach");
        desc.nodes[0].literal_key[0] = 'X';
        obj_init_zero(&init);
        obj_set_var(&init, 0u, 5u);
        init_callbacks(&cbs, &cap, hooks, 1u, 0u);
        check_obj_status(obj_binding_apply(&binding, &init, &cbs, &report),
                         OBJ_ERR_DESC, "negative tampered shared desc apply");
        check(report.descriptor_nodes_scanned == 2u &&
              report.nodes_applied == 0u && report.target_writes == 0u &&
              report.callbacks_invoked == 0u,
              "negative desc rejection report before write");
        check(target.slot_count == 0u && cap.count == 0u,
              "negative desc target untouched");
        desc.nodes[0].literal_key[0] = 'c';
        obj_binding_close(&binding);
        printf("OBJ_NEG case=tampered_shared_desc status=desc "
               "writes=0 PASS\n");
    }

    /* Missing/null callbacks reject before writes, even with later nodes. */
    {
        const char *input = CFG_REPEAT;
        size_t len = strlen(input);
        ObjDesc desc;
        ObjParseReport parse_report;
        ObjInit init;
        ObjCallbacks cbs;
        ObjCallbacks null_cbs;
        CbCapture cap;
        CbHook hooks[1];
        ObjTarget target;
        ObjBinding binding;
        ObjBindReport report;

        parse_valid((const uint8_t *)input, len, &desc, &parse_report);
        obj_init_zero(&init);
        obj_set_var(&init, 0u, 5u);
        memset(&cbs, 0, sizeof(cbs));
        memset(&null_cbs, 0, sizeof(null_cbs));
        null_cbs.count = 1u;
        null_cbs.entries[0].fn = NULL;
        init_callbacks(&cbs, &cap, hooks, 1u, 0u);
        obj_target_init(&target, 1119u);
        binding_setup(&binding, 119u, &desc, &target);
        check_obj_status(obj_binding_apply(&binding, &init, &null_cbs,
                                           &report),
                         OBJ_ERR_CALLBACK, "negative null callback");
        check(report.target_writes == 0u && report.nodes_applied == 0u &&
              report.callbacks_invoked == 0u,
              "negative null callback report");
        check(target.slot_count == 0u && cap.count == 0u,
              "negative callback target untouched");
        obj_binding_close(&binding);
        printf("OBJ_NEG case=missing_callback status=callback writes=0 PASS\n");
    }

    /* Missing dynamic key/variable/illegal key all reject before write. */
    {
        const char *input =
            "OBJ1\n"
            "N player @0 c0\n"
            "D 0 @1 c1\n";
        size_t len = strlen(input);
        ObjDesc desc;
        ObjParseReport parse_report;
        ObjInit init;
        ObjCallbacks cbs;
        CbCapture cap;
        CbHook hooks[2];
        ObjTarget target;
        ObjBinding binding;
        ObjBindReport report;

        parse_valid((const uint8_t *)input, len, &desc, &parse_report);
        init_callbacks(&cbs, &cap, hooks, 2u, 0u);
        obj_target_init(&target, 1120u);
        binding_setup(&binding, 120u, &desc, &target);

        obj_init_zero(&init);
        obj_set_var(&init, 0u, 5u);
        obj_set_var(&init, 1u, 6u);
        check_obj_status(obj_binding_apply(&binding, &init, &cbs, &report),
                         OBJ_ERR_INIT, "negative missing dyn key");
        check(report.target_writes == 0u && report.nodes_applied == 0u &&
              target.slot_count == 0u,
              "negative missing dyn key untouched");

        obj_init_zero(&init);
        obj_set_dyn(&init, 0u, "dyn");
        obj_set_var(&init, 0u, 5u);
        check_obj_status(obj_binding_apply(&binding, &init, &cbs, &report),
                         OBJ_ERR_INIT, "negative missing value var");
        check(report.target_writes == 0u && report.nodes_applied == 0u &&
              target.slot_count == 0u,
              "negative missing var untouched");

        obj_init_zero(&init);
        obj_set_dyn(&init, 0u, "bad key!");
        obj_set_var(&init, 0u, 5u);
        obj_set_var(&init, 1u, 6u);
        check_obj_status(obj_binding_apply(&binding, &init, &cbs, &report),
                         OBJ_ERR_INIT, "negative invalid dynamic key");
        check(report.target_writes == 0u && report.nodes_applied == 0u &&
              target.slot_count == 0u,
              "negative invalid dynamic key untouched");
        obj_binding_close(&binding);
        printf("OBJ_NEG case=unknown_dynamic_or_var status=init writes=0 "
               "PASS\n");
    }

    /* Capacity preflight rejects before changing any existing target slot. */
    {
        const char *input = CFG_REPEAT;
        size_t len = strlen(input);
        ObjDesc desc;
        ObjParseReport parse_report;
        ObjInit init;
        ObjCallbacks cbs;
        CbCapture cap;
        CbHook hooks[1];
        ObjTarget target;
        ObjBinding binding;
        ObjBindReport report;

        parse_valid((const uint8_t *)input, len, &desc, &parse_report);
        obj_init_zero(&init);
        obj_set_var(&init, 0u, 5u);
        init_callbacks(&cbs, &cap, hooks, 1u, 0u);
        obj_target_init(&target, 1121u);
        for (i = 0u; i < OBJ_MAX_SLOTS; ++i) {
            (void)snprintf(target.slots[i].key, OBJ_MAX_KEY, "k%u", i);
            target.slots[i].value = (uint64_t)i + 1u;
            target.slots[i].write_sequence = 1u;
        }
        target.slot_count = OBJ_MAX_SLOTS;
        binding_setup(&binding, 121u, &desc, &target);
        check_obj_status(obj_binding_apply(&binding, &init, &cbs, &report),
                         OBJ_ERR_CAPACITY, "negative target capacity");
        check(report.nodes_applied == 0u && report.target_writes == 0u &&
              report.callbacks_invoked == 0u && target.slot_count == 64u,
              "negative capacity report untouched");
        check(target.slots[0].value == 1u && cap.count == 0u,
              "negative capacity no partial write");
        obj_binding_close(&binding);
        printf("OBJ_NEG case=target_capacity status=capacity writes=0 PASS\n");
    }

    /* Unexpected target revision rejects a stale binding before write. */
    {
        const char *input = CFG_REPEAT;
        size_t len = strlen(input);
        ObjDesc desc;
        ObjParseReport parse_report;
        ObjInit init;
        ObjCallbacks cbs;
        CbCapture cap;
        CbHook hooks[1];
        ObjTarget target;
        ObjBinding binding;
        ObjBindReport report;

        parse_valid((const uint8_t *)input, len, &desc, &parse_report);
        obj_init_zero(&init);
        obj_set_var(&init, 0u, 5u);
        init_callbacks(&cbs, &cap, hooks, 1u, 0u);
        obj_target_init(&target, 1122u);
        binding_setup(&binding, 122u, &desc, &target);
        check_obj_status(obj_binding_apply(&binding, &init, &cbs, &report),
                         OBJ_OK, "neg stale target warmup");
        ++target.revision;
        obj_set_var(&init, 0u, 99u);
        check_obj_status(obj_binding_apply(&binding, &init, &cbs, &report),
                         OBJ_ERR_STALE_TARGET,
                         "negative stale target revision");
        check(report.nodes_applied == 0u && report.target_writes == 0u &&
              cap.count == 1u, "negative stale target no write");
        target_expect(&target, "counter", 5u,
                      "negative stale target keeps old value");
        obj_binding_close(&binding);
        printf("OBJ_NEG case=stale_target_revision status=stale-target "
               "writes=0 PASS\n");
    }
}

/* ------------------------------------------------------------------------- */
/* Ticket 20: guest return and reentry contract against explicit references.  */
/* ------------------------------------------------------------------------- */

static RfRegisters make_regs(uint32_t mask, uint32_t base)
{
    RfRegisters regs;
    uint32_t i;
    memset(&regs, 0, sizeof(regs));
    regs.mask = mask;
    for (i = 0u; i < RF_REG_COUNT; ++i) {
        if ((mask & (1u << i)) != 0u) {
            regs.x[i] = (uint64_t)base + (uint64_t)i * 0x10u;
        }
    }
    return regs;
}

static void check_registers(const RfRegisters *actual,
                            const RfRegisters *expected, const char *msg)
{
    uint32_t i;
    check(actual->mask == expected->mask, msg);
    for (i = 0u; i < RF_REG_COUNT; ++i) {
        check(actual->x[i] == expected->x[i], msg);
    }
}

static RfRegisters expected_settled_regs(const RfRegisters *caller,
                                         uint32_t x0, uint32_t x1)
{
    RfRegisters regs = *caller;
    regs.mask |= RF_RESULT_MASK;
    regs.x[0] = (uint64_t)x0;
    regs.x[1] = (uint64_t)x1;
    return regs;
}

static void check_return_reference(const RfReturnInfo *info,
                                   const RfContext *ctx, uint32_t kind,
                                   uint32_t frame_id,
                                   uint32_t frame_target_object,
                                   uint32_t depth, uint32_t next_pc,
                                   uint32_t object_id, uint32_t value,
                                   uint32_t error_code, uint32_t token,
                                   const RfRegisters *expected_regs)
{
    check(info->kind == kind, "return reference kind");
    check(info->frame_id == frame_id, "return reference frame id");
    check(info->frame_target_object_id == frame_target_object,
          "return reference frame target object");
    check(info->depth == depth, "return reference depth");
    check(info->next_pc == next_pc, "return reference next pc");
    check(info->object_id == object_id, "return reference object");
    check(info->return_value == value, "return reference value");
    check(info->error_code == error_code, "return reference error code");
    check(info->return_token == token, "return reference token");
    check_registers(&info->regs, expected_regs,
                    "return reference register snapshot");
    check(ctx->depth == depth, "context depth matches reference");
    check(ctx->pc == next_pc, "context pc matches reference");
    check(ctx->object_id == object_id, "context object matches reference");
    check(ctx->pending_return_token == 0u,
          "context pending token cleared");
    check(ctx->phase != (uint32_t)RF_PHASE_RETURN_PENDING,
          "context left pending phase");
    check_registers(&ctx->regs, expected_regs,
                    "context register snapshot matches reference");
    check(rf_validate(ctx) == 1, "context invariants after settle");
}

static void rf_case_end(uint32_t id, const char *name)
{
    ++g_rf_cases;
    printf("REENTRY_CASE %u id=0x%x name=%s result=PASS\n", g_rf_cases, id,
           name);
}

static void reentry_case_normal(void)
{
    RfContext ctx;
    RfRegisters root = make_regs(0x003Cu, 0x100u);
    RfRegisters call_regs = make_regs(0x003Fu, 0x200u);
    RfRegisters guest_regs = make_regs(0x003Fu, 0x300u);
    RfRegisters expected;
    RfRegisters expected_repeat;
    RfRegisters call_repeat = make_regs(0x003Fu, 0x600u);
    RfDispatchInfo dispatch;
    RfReturnInfo returned;
    RfReturnInfo repeat_return;
    uint32_t token1;
    uint32_t token2;
    uint32_t frame1;
    uint32_t saved_depth;
    uint32_t saved_object;
    uint32_t saved_pc;
    uint32_t saved_gate;
    uint32_t saved_dispatch;
    uint32_t saved_settle;
    RfRegisters saved_regs;

    check_rf_status(rf_init(&ctx, 0x2001u, 3u, 0x44u, 0x1000u, 0x10u,
                            &root),
                    RF_OK, "normal init");
    check(rf_validate(&ctx) == 1, "normal initial validate");
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x44u, 0x1010u, 0x1020u,
                                             0x1024u, 0x200u, &call_regs,
                                             &dispatch),
                    RF_OK, "normal dispatch");
    frame1 = dispatch.frame_id;
    check(dispatch.depth == 1u && dispatch.caller_object_id == 0x10u &&
          dispatch.target_object_id == 0x200u &&
          dispatch.call_site_pc == 0x1010u,
          "normal dispatch info");
    check(ctx.phase == (uint32_t)RF_PHASE_GUEST && ctx.depth == 1u &&
          ctx.pc == 0x1010u && ctx.object_id == 0x200u,
          "normal guest phase state");
    check(ctx.dispatch_count == 1u && ctx.gate_count == 1u,
          "normal first gate/dispatch");
    check_registers(&ctx.regs, &call_regs, "normal guest call regs");
    check(rf_validate(&ctx) == 1, "normal validate guest");

    check_rf_status(rf_guest_return(&ctx, 0x44u, frame1, RF_RETURN_NORMAL,
                                    0x12345678u, 0u, 0u, &guest_regs),
                    RF_OK, "normal guest return");
    token1 = ctx.pending_return_token;
    check(token1 != 0u, "normal pending token nonzero");
    check(ctx.phase == (uint32_t)RF_PHASE_RETURN_PENDING &&
          ctx.depth == 1u && ctx.pc == 0x1010u &&
          ctx.object_id == 0x200u,
          "normal pending preserves position and depth");
    check_registers(&ctx.regs, &call_regs,
                    "normal pending preserves guest entry regs");
    check(rf_validate(&ctx) == 1, "normal validate pending");

    saved_depth = ctx.depth;
    saved_object = ctx.object_id;
    saved_pc = ctx.pc;
    saved_gate = ctx.gate_count;
    saved_dispatch = ctx.dispatch_count;
    saved_settle = ctx.settle_count;
    saved_regs = ctx.regs;
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x44u, 0x1010u, 0x1020u,
                                             0x1024u, 0x200u, &call_regs,
                                             &dispatch),
                    RF_ERR_REENTRY, "normal blocked reentry pending");
    check(ctx.depth == saved_depth && ctx.object_id == saved_object &&
          ctx.pc == saved_pc && ctx.gate_count == saved_gate &&
          ctx.dispatch_count == saved_dispatch &&
          ctx.settle_count == saved_settle,
          "normal reentry no state/gate change");
    check_registers(&ctx.regs, &saved_regs, "normal reentry regs unchanged");
    check_rf_status(rf_guest_enter_callback(&ctx, 0x44u, frame1),
                    RF_ERR_REENTRY, "normal blocked callback pending");
    check_rf_status(rf_guest_return(&ctx, 0x44u, frame1, RF_RETURN_NORMAL,
                                    1u, 0u, 0u, &guest_regs),
                    RF_ERR_DOUBLE_RETURN, "normal double guest return");
    check_rf_status(rf_native_settle_return(&ctx, 0x45u, token1, &returned),
                    RF_ERR_THREAD, "normal settle wrong thread");
    check_rf_status(rf_native_settle_return(&ctx, 0x44u,
                                            token1 ^ 0x55u, &returned),
                    RF_ERR_TOKEN, "normal settle wrong token");
    check(ctx.phase == (uint32_t)RF_PHASE_RETURN_PENDING &&
          ctx.depth == 1u && ctx.gate_count == 1u && ctx.settle_count == 0u,
          "normal failed settles preserve pending");
    check(rf_validate(&ctx) == 1, "normal validate still pending");

    check_rf_status(rf_native_settle_return(&ctx, 0x44u, token1, &returned),
                    RF_OK, "normal settle");
    expected = expected_settled_regs(&root, 0x12345678u, 0u);
    check_return_reference(&returned, &ctx, (uint32_t)RF_RETURN_NORMAL,
                           frame1, 0x200u, 0u, 0x1020u, 0x10u,
                           0x12345678u, 0u, token1, &expected);
    check(ctx.phase == (uint32_t)RF_PHASE_NATIVE && ctx.settle_count == 1u &&
          ctx.gate_count == 1u && ctx.dispatch_count == 1u,
          "normal settled phase/counters");
    check_rf_status(rf_native_settle_return(&ctx, 0x44u, token1, &returned),
                    RF_ERR_SETTLE, "normal double settle rejected");
    check(ctx.depth == 0u && ctx.settle_count == 1u,
          "normal double settle no pop");

    /* Same entry repeated after fallback, with fresh frame/token. */
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x44u, 0x1010u, 0x1020u,
                                             0x1024u, 0x201u, &call_repeat,
                                             &dispatch),
                    RF_OK, "normal repeated entry dispatch");
    check(dispatch.frame_id != frame1 && dispatch.depth == 1u &&
          dispatch.target_object_id == 0x201u,
          "normal repeated entry new owner");
    check(ctx.dispatch_count == 2u && ctx.gate_count == 2u,
          "normal repeated entry gate once");
    check_rf_status(rf_guest_return(&ctx, 0x44u, dispatch.frame_id,
                                    RF_RETURN_NORMAL, 0x55AAu, 0u, 0u,
                                    &guest_regs),
                    RF_OK, "normal repeated guest return");
    token2 = ctx.pending_return_token;
    check(token2 != 0u && token2 != token1, "normal repeated fresh token");
    check_rf_status(rf_native_settle_return(&ctx, 0x44u, token1,
                                            &repeat_return),
                    RF_ERR_TOKEN, "normal old token rejected on new pending");
    check(ctx.phase == (uint32_t)RF_PHASE_RETURN_PENDING &&
          ctx.depth == 1u, "normal old token no pop");
    check_rf_status(rf_native_settle_return(&ctx, 0x44u, token2,
                                            &repeat_return),
                    RF_OK, "normal repeated settle");
    expected_repeat = expected_settled_regs(&root, 0x55AAu, 0u);
    check_return_reference(&repeat_return, &ctx, (uint32_t)RF_RETURN_NORMAL,
                           dispatch.frame_id, 0x201u, 0u, 0x1020u, 0x10u,
                           0x55AAu, 0u, token2, &expected_repeat);
    rf_case_end(0x1001u, "normal_return_and_repeat_entry");
    rf_close(&ctx);
}

static void reentry_case_nested(void)
{
    RfContext ctx;
    RfRegisters root = make_regs(0x000Fu, 0x400u);
    RfRegisters outer_regs = make_regs(0x003Fu, 0x500u);
    RfRegisters nested_regs = make_regs(0x003Fu, 0x700u);
    RfRegisters outer_guest_ret = make_regs(0x003Fu, 0x900u);
    RfRegisters nested_guest_ret = make_regs(0x003Fu, 0x800u);
    RfRegisters expected;
    RfDispatchInfo outer;
    RfDispatchInfo nested;
    RfReturnInfo settled;
    RfReturnInfo outer_settled;
    uint32_t outer_frame;
    uint32_t nested_frame;
    uint32_t nested_token;
    uint32_t outer_token;

    check_rf_status(rf_init(&ctx, 0x2002u, 4u, 0x55u, 0x2000u, 0xA0u,
                            &root),
                    RF_OK, "nested init");
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x55u, 0x2010u, 0x2020u,
                                             0x2024u, 0x300u, &outer_regs,
                                             &outer),
                    RF_OK, "nested outer dispatch");
    outer_frame = outer.frame_id;
    check(ctx.depth == 1u && ctx.gate_count == 1u &&
          ctx.dispatch_count == 1u, "nested outer gate");
    check_rf_status(rf_guest_enter_callback(&ctx, 0x55u, outer_frame),
                    RF_OK, "nested enter callback");
    check(ctx.phase == (uint32_t)RF_PHASE_CALLBACK_NATIVE &&
          ctx.depth == 1u && ctx.callback_enter_count == 1u &&
          ctx.gate_count == 1u && ctx.dispatch_count == 1u,
          "nested callback phase one gate");
    check_registers(&ctx.regs, &outer_regs,
                    "nested callback starts outer guest regs");
    check_rf_status(rf_guest_return(&ctx, 0x55u, outer_frame,
                                    RF_RETURN_NORMAL, 1u, 0u, 0u,
                                    &outer_guest_ret),
                    RF_ERR_STATE, "nested guest return suspended");
    check_rf_status(rf_guest_enter_callback(&ctx, 0x55u, outer_frame),
                    RF_ERR_STATE, "nested duplicate callback enter");

    check_rf_status(rf_native_dispatch_guest(&ctx, 0x55u, 0x3010u, 0x3020u,
                                             0x3024u, 0x400u, &nested_regs,
                                             &nested),
                    RF_OK, "nested dispatch frame2");
    nested_frame = nested.frame_id;
    check(nested_frame != outer_frame && nested.depth == 2u &&
          nested.caller_object_id == 0x300u &&
          nested.target_object_id == 0x400u,
          "nested frame2 info");
    check(ctx.depth == 2u && ctx.max_depth_seen == 2u &&
          ctx.gate_count == 2u && ctx.dispatch_count == 2u &&
          ctx.object_id == 0x400u && ctx.pc == 0x3010u,
          "nested depth/state/gates");
    check_rf_status(rf_guest_return(&ctx, 0x55u, nested_frame,
                                    RF_RETURN_NORMAL, 0xFACEu, 0u, 0u,
                                    &nested_guest_ret),
                    RF_OK, "nested guest2 return");
    nested_token = ctx.pending_return_token;
    check(ctx.phase == (uint32_t)RF_PHASE_RETURN_PENDING &&
          ctx.depth == 2u && ctx.pc == 0x3010u &&
          ctx.object_id == 0x400u,
          "nested nested pending preserves depth2");
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x55u, 0x3010u, 0x3020u,
                                             0x3024u, 0x400u, &nested_regs,
                                             &nested),
                    RF_ERR_REENTRY, "nested blocked nested reentry");
    check(ctx.gate_count == 2u && ctx.depth == 2u,
          "nested blocked reentry no gate");
    check_rf_status(rf_native_settle_return(&ctx, 0x55u, nested_token,
                                            &settled),
                    RF_OK, "nested settle frame2");
    expected = expected_settled_regs(&outer_regs, 0xFACEu, 0u);
    check_return_reference(&settled, &ctx, (uint32_t)RF_RETURN_NORMAL,
                           nested_frame, 0x400u, 1u, 0x3020u, 0x300u,
                           0xFACEu, 0u, nested_token, &expected);
    check(ctx.phase == (uint32_t)RF_PHASE_CALLBACK_NATIVE &&
          ctx.depth == 1u && ctx.pc == 0x3020u &&
          ctx.object_id == 0x300u, "nested returned to callback phase");
    check(ctx.callback_return_count == 0u, "nested callback not yet returned");

    check_rf_status(rf_native_callback_return(&ctx, 0x55u, outer_frame,
                                              0xBEEFu),
                    RF_OK, "nested callback returns to outer guest");
    expected = expected_settled_regs(&outer_regs, 0xBEEFu, 0u);
    check(ctx.phase == (uint32_t)RF_PHASE_GUEST && ctx.depth == 1u &&
          ctx.pc == 0x2010u && ctx.object_id == 0x300u &&
          ctx.callback_return_count == 1u && ctx.gate_count == 2u,
          "nested callback return phase/gates");
    check_registers(&ctx.regs, &expected,
                    "nested callback return to saved guest regs");
    check(rf_validate(&ctx) == 1, "nested validate outer guest resumed");

    check_rf_status(rf_guest_return(&ctx, 0x55u, outer_frame,
                                    RF_RETURN_NORMAL, 0xCAFEu, 0u, 0u,
                                    &outer_guest_ret),
                    RF_OK, "nested outer guest return");
    outer_token = ctx.pending_return_token;
    check(outer_token != nested_token, "nested outer fresh token");
    check(ctx.phase == (uint32_t)RF_PHASE_RETURN_PENDING &&
          ctx.depth == 1u && ctx.pc == 0x2010u &&
          ctx.object_id == 0x300u,
          "nested outer pending depth1");
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x55u, 0x2010u, 0x2020u,
                                             0x2024u, 0x300u, &outer_regs,
                                             &outer),
                    RF_ERR_REENTRY, "nested outer pending blocks reentry");
    check(ctx.gate_count == 2u && ctx.depth == 1u,
          "nested outer reentry no gate");
    check_rf_status(rf_native_settle_return(&ctx, 0x55u, outer_token,
                                            &outer_settled),
                    RF_OK, "nested outer settle");
    expected = expected_settled_regs(&root, 0xCAFEu, 0u);
    check_return_reference(&outer_settled, &ctx,
                           (uint32_t)RF_RETURN_NORMAL, outer_frame,
                           0x300u, 0u, 0x2020u, 0xA0u, 0xCAFEu, 0u,
                           outer_token, &expected);
    check(ctx.phase == (uint32_t)RF_PHASE_NATIVE &&
          ctx.depth == 0u && ctx.gate_count == 2u &&
          ctx.dispatch_count == 2u && ctx.settle_count == 2u &&
          ctx.callback_enter_count == 1u &&
          ctx.callback_return_count == 1u,
          "nested final counters");
    rf_case_end(0x1002u, "nested_callback_return");
    rf_close(&ctx);
}

static void reentry_case_divert(void)
{
    RfContext ctx;
    RfRegisters root = make_regs(0x0007u, 0xA00u);
    RfRegisters call_regs = make_regs(0x003Fu, 0xB00u);
    RfRegisters guest_regs = make_regs(0x003Fu, 0xC00u);
    RfRegisters expected;
    RfDispatchInfo dispatch;
    RfReturnInfo returned;
    uint32_t frame;
    uint32_t token;

    check_rf_status(rf_init(&ctx, 0x2003u, 5u, 0x66u, 0x3000u, 0xB0u,
                            &root),
                    RF_OK, "divert init");
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x66u, 0x3010u, 0x3020u,
                                             0x3024u, 0x500u, &call_regs,
                                             &dispatch),
                    RF_OK, "divert dispatch");
    frame = dispatch.frame_id;
    check_rf_status(rf_guest_return(&ctx, 0x66u, frame,
                                    RF_RETURN_DIVERT, 0xD17Eu, 0u, 0x9004u,
                                    &guest_regs),
                    RF_OK, "divert guest return");
    token = ctx.pending_return_token;
    check(ctx.phase == (uint32_t)RF_PHASE_RETURN_PENDING &&
          ctx.pc == 0x3010u && ctx.depth == 1u,
          "divert pending preserves call site");
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x66u, 0x3010u, 0x3020u,
                                             0x3024u, 0x500u, &call_regs,
                                             &dispatch),
                    RF_ERR_REENTRY, "divert pending blocks reentry");
    check(ctx.gate_count == 1u && ctx.depth == 1u,
          "divert blocked reentry no gate");
    check_rf_status(rf_native_settle_return(&ctx, 0x66u, token, &returned),
                    RF_OK, "divert settle");
    expected = expected_settled_regs(&root, 0xD17Eu, 1u);
    check_return_reference(&returned, &ctx, (uint32_t)RF_RETURN_DIVERT,
                           frame, 0x500u, 0u, 0x9004u, 0xB0u,
                           0xD17Eu, 0u, token, &expected);
    check(ctx.phase == (uint32_t)RF_PHASE_NATIVE &&
          ctx.gate_count == 1u && ctx.dispatch_count == 1u &&
          ctx.settle_count == 1u, "divert final state");
    rf_case_end(0x1003u, "divert_return_next_position");
    rf_close(&ctx);
}

static void reentry_case_error(void)
{
    RfContext ctx;
    RfRegisters root = make_regs(0x000Fu, 0xD00u);
    RfRegisters call_regs = make_regs(0x003Fu, 0xE00u);
    RfRegisters guest_regs = make_regs(0x003Fu, 0xF00u);
    RfRegisters expected;
    RfDispatchInfo dispatch;
    RfReturnInfo returned;
    uint32_t frame;
    uint32_t token;

    check_rf_status(rf_init(&ctx, 0x2004u, 6u, 0x77u, 0x4000u, 0xC0u,
                            &root),
                    RF_OK, "error init");
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x77u, 0x4010u, 0x4020u,
                                             0x4024u, 0x600u, &call_regs,
                                             &dispatch),
                    RF_OK, "error dispatch");
    frame = dispatch.frame_id;
    check_rf_status(rf_guest_return(&ctx, 0x77u, frame,
                                    RF_RETURN_ERROR, 0xDEADu, 0xE03u, 0u,
                                    &guest_regs),
                    RF_OK, "error guest return");
    token = ctx.pending_return_token;
    check(ctx.phase == (uint32_t)RF_PHASE_RETURN_PENDING &&
          ctx.depth == 1u && ctx.pc == 0x4010u &&
          ctx.object_id == 0x600u,
          "error pending preserves state");
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x77u, 0x4010u, 0x4020u,
                                             0x4024u, 0x600u, &call_regs,
                                             &dispatch),
                    RF_ERR_REENTRY, "error pending blocks reentry");
    check(ctx.gate_count == 1u && ctx.depth == 1u,
          "error blocked reentry no gate");
    check_rf_status(rf_native_settle_return(&ctx, 0x77u, token, &returned),
                    RF_OK, "error settle");
    expected = expected_settled_regs(&root, 0xE03u, 2u);
    check_return_reference(&returned, &ctx, (uint32_t)RF_RETURN_ERROR,
                           frame, 0x600u, 0u, 0x4024u, 0xC0u,
                           0xE03u, 0xE03u, token, &expected);
    check(ctx.phase == (uint32_t)RF_PHASE_NATIVE &&
          ctx.last_error_code == 0xE03u && ctx.last_return_kind ==
                                          (uint32_t)RF_RETURN_ERROR,
          "error final status");
    check_rf_status(rf_native_settle_return(&ctx, 0x77u, token, &returned),
                    RF_ERR_SETTLE, "error double settle rejected");
    check(ctx.depth == 0u && ctx.settle_count == 1u,
          "error double settle no pop");

    /* Same entry can enter again after error has fully fallen back. */
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x77u, 0x4010u, 0x4020u,
                                             0x4024u, 0x601u, &call_regs,
                                             &dispatch),
                    RF_OK, "error repeat entry dispatch");
    frame = dispatch.frame_id;
    check(ctx.phase == (uint32_t)RF_PHASE_GUEST && ctx.depth == 1u &&
          ctx.gate_count == 2u && ctx.dispatch_count == 2u,
          "error repeat entry clean owner");
    check_rf_status(rf_guest_return(&ctx, 0x77u, frame,
                                    RF_RETURN_NORMAL, 0x77u, 0u, 0u,
                                    &guest_regs),
                    RF_OK, "error repeat entry guest return");
    token = ctx.pending_return_token;
    check_rf_status(rf_native_settle_return(&ctx, 0x77u, token, &returned),
                    RF_OK, "error repeat entry settle");
    expected = expected_settled_regs(&root, 0x77u, 0u);
    check_return_reference(&returned, &ctx, (uint32_t)RF_RETURN_NORMAL,
                           frame, 0x601u, 0u, 0x4020u, 0xC0u,
                           0x77u, 0u, token, &expected);
    rf_case_end(0x1004u, "error_return_and_repeat_entry");
    rf_close(&ctx);
}

static void reentry_negative_tests(void)
{
    RfContext ctx;
    RfRegisters root = make_regs(0x000Fu, 0x100u);
    RfRegisters call_regs = make_regs(0x003Fu, 0x200u);
    RfRegisters bad_regs = make_regs(0x003Fu, 0x300u);
    RfDispatchInfo dispatch;
    RfReturnInfo info;
    uint32_t frame;
    uint32_t token;
    uint32_t saved_depth;
    uint32_t saved_pc;
    uint32_t saved_obj;
    uint32_t saved_gate;
    uint32_t saved_dispatch;
    uint32_t saved_reentry;
    uint32_t saved_double_dispatch;
    uint32_t saved_double_return;
    uint32_t saved_invalid;
    RfRegisters saved_regs;

    check_rf_status(rf_init(&ctx, 0x2005u, 7u, 0x88u, 0x5000u, 0xD0u,
                            &root),
                    RF_OK, "negative init");
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x99u, 0x5010u, 0x5020u,
                                             0x5024u, 0x700u, &call_regs,
                                             &dispatch),
                    RF_ERR_THREAD, "negative dispatch wrong thread");
    check(ctx.depth == 0u && ctx.gate_count == 0u &&
          ctx.dispatch_count == 0u && ctx.wrong_thread_blocks == 1u,
          "negative wrong thread untouched");

    check_rf_status(rf_native_dispatch_guest(&ctx, 0x88u, 0x5010u, 0x5020u,
                                             0x5024u, 0x700u, &call_regs,
                                             &dispatch),
                    RF_OK, "negative base dispatch");
    frame = dispatch.frame_id;
    check_rf_status(rf_guest_return(&ctx, 0x99u, frame, RF_RETURN_NORMAL,
                                    1u, 0u, 0u, &bad_regs),
                    RF_ERR_THREAD, "negative return wrong thread");
    check(ctx.phase == (uint32_t)RF_PHASE_GUEST && ctx.depth == 1u,
          "negative wrong thread return untouched");

    check_rf_status(rf_native_dispatch_guest(&ctx, 0x88u, 0x5010u, 0x5020u,
                                             0x5024u, 0x700u, &call_regs,
                                             &dispatch),
                    RF_ERR_DOUBLE_DISPATCH,
                    "negative double dispatch same call site");
    check(ctx.double_dispatch_blocks == 1u && ctx.gate_count == 1u &&
          ctx.depth == 1u, "negative double dispatch no gate/stack");
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x88u, 0x5014u, 0x5020u,
                                             0x5024u, 0x700u, &call_regs,
                                             &dispatch),
                    RF_ERR_REENTRY,
                    "negative old interpreter reentry during guest");
    check(ctx.reentry_blocks == 1u && ctx.gate_count == 1u,
          "negative guest reentry no gate");
    check_rf_status(rf_guest_return(&ctx, 0x88u, frame + 1u,
                                    RF_RETURN_NORMAL, 1u, 0u, 0u,
                                    &bad_regs),
                    RF_ERR_FRAME, "negative wrong frame id");
    check_rf_status(rf_guest_return(&ctx, 0x88u, frame,
                                    (RfReturnKind)9, 1u, 0u, 0u, &bad_regs),
                    RF_ERR_RETURN, "negative invalid return kind");
    check_rf_status(rf_guest_return(&ctx, 0x88u, frame, RF_RETURN_NORMAL,
                                    1u, 1u, 0u, &bad_regs),
                    RF_ERR_RETURN, "negative normal with error code");
    check_rf_status(rf_guest_return(&ctx, 0x88u, frame, RF_RETURN_DIVERT,
                                    1u, 0u, 0u, &bad_regs),
                    RF_ERR_RETURN, "negative divert zero pc");
    check_rf_status(rf_guest_return(&ctx, 0x88u, frame, RF_RETURN_DIVERT,
                                    1u, 3u, 0x9000u, &bad_regs),
                    RF_ERR_RETURN, "negative divert with error code");
    check_rf_status(rf_guest_return(&ctx, 0x88u, frame, RF_RETURN_ERROR,
                                    1u, 0u, 0u, &bad_regs),
                    RF_ERR_RETURN, "negative error zero code");
    check_rf_status(rf_guest_return(&ctx, 0x88u, frame, RF_RETURN_NORMAL,
                                    1u, 0u, 0u, &bad_regs),
                    RF_OK, "negative valid return after invalid attempts");
    token = ctx.pending_return_token;

    saved_depth = ctx.depth;
    saved_pc = ctx.pc;
    saved_obj = ctx.object_id;
    saved_gate = ctx.gate_count;
    saved_dispatch = ctx.dispatch_count;
    saved_reentry = ctx.reentry_blocks;
    saved_double_dispatch = ctx.double_dispatch_blocks;
    saved_double_return = ctx.double_return_blocks;
    saved_invalid = ctx.invalid_return_blocks;
    saved_regs = ctx.regs;
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x88u, 0x5010u, 0x5020u,
                                             0x5024u, 0x700u, &call_regs,
                                             &dispatch),
                    RF_ERR_REENTRY, "negative pending reentry");
    check_rf_status(rf_guest_enter_callback(&ctx, 0x88u, frame),
                    RF_ERR_REENTRY, "negative pending callback enter");
    check_rf_status(rf_guest_return(&ctx, 0x88u, frame, RF_RETURN_NORMAL,
                                    2u, 0u, 0u, &bad_regs),
                    RF_ERR_DOUBLE_RETURN, "negative pending double return");
    check_rf_status(rf_native_settle_return(&ctx, 0x99u, token, &info),
                    RF_ERR_THREAD, "negative settle wrong thread pending");
    check_rf_status(rf_native_settle_return(&ctx, 0x88u, token + 1u, &info),
                    RF_ERR_TOKEN, "negative settle wrong token pending");
    check(ctx.phase == (uint32_t)RF_PHASE_RETURN_PENDING &&
          ctx.depth == saved_depth && ctx.pc == saved_pc &&
          ctx.object_id == saved_obj && ctx.gate_count == saved_gate &&
          ctx.dispatch_count == saved_dispatch &&
          ctx.reentry_blocks == saved_reentry + 2u &&
          ctx.double_dispatch_blocks == saved_double_dispatch &&
          ctx.double_return_blocks == saved_double_return + 1u &&
          ctx.invalid_return_blocks == saved_invalid,
          "negative pending failed ops counters/state");
    check_registers(&ctx.regs, &saved_regs,
                    "negative pending failed ops regs");
    check(rf_validate(&ctx) == 1, "negative pending invariants");

    check_rf_status(rf_native_settle_return(&ctx, 0x88u, token, &info),
                    RF_OK, "negative correct settle after blocked attempts");
    check(ctx.depth == 0u && ctx.phase == (uint32_t)RF_PHASE_NATIVE &&
          ctx.gate_count == 1u && ctx.dispatch_count == 1u &&
          ctx.settle_count == 1u, "negative final settled state");
    check_rf_status(rf_native_settle_return(&ctx, 0x88u, token, &info),
                    RF_ERR_SETTLE, "negative double settle");
    check(ctx.depth == 0u && ctx.settle_count == 1u,
          "negative double settle stack balanced");
    rf_close(&ctx);

    /* Active-register boundary rejects before entering pending. */
    check_rf_status(rf_init(&ctx, 0x2006u, 8u, 0x90u, 0x6000u, 0xE0u,
                            &root),
                    RF_OK, "negative reg init");
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x90u, 0x6010u, 0x6020u,
                                             0x6024u, 0x710u, &call_regs,
                                             &dispatch),
                    RF_OK, "negative reg dispatch");
    bad_regs.mask = 0x8000u;
    bad_regs.x[15] = 1u;
    check_rf_status(rf_guest_return(&ctx, 0x90u, dispatch.frame_id,
                                    RF_RETURN_NORMAL, 1u, 0u, 0u,
                                    &bad_regs),
                    RF_ERR_REGISTERS,
                    "negative inactive register in guest snapshot");
    check(ctx.phase == (uint32_t)RF_PHASE_GUEST &&
          ctx.pending_return_token == 0u && ctx.guest_return_count == 0u,
          "negative inactive register no state write");

    /* Callback phase order and wrong phase transitions are rejected. */
    check_rf_status(rf_native_callback_return(&ctx, 0x90u,
                                              dispatch.frame_id, 1u),
                    RF_ERR_STATE, "negative callback return before enter");
    check_rf_status(rf_guest_enter_callback(&ctx, 0x90u,
                                            dispatch.frame_id + 1u),
                    RF_ERR_FRAME, "negative callback enter wrong frame");
    check_rf_status(rf_guest_enter_callback(&ctx, 0x90u,
                                            dispatch.frame_id),
                    RF_OK, "negative callback enter");
    check_rf_status(rf_guest_enter_callback(&ctx, 0x90u, dispatch.frame_id),
                    RF_ERR_STATE, "negative duplicate callback enter");
    check_rf_status(rf_guest_return(&ctx, 0x90u, dispatch.frame_id,
                                    RF_RETURN_NORMAL, 1u, 0u, 0u,
                                    &bad_regs),
                    RF_ERR_STATE, "negative guest return during callback");
    check(ctx.phase == (uint32_t)RF_PHASE_CALLBACK_NATIVE &&
          ctx.depth == 1u && ctx.gate_count == 1u,
          "negative callback wrong phase untouched");
    rf_close(&ctx);

    /* Stack overflow fails before pushing or gating. */
    check_rf_status(rf_init(&ctx, 0x2007u, 9u, 0x91u, 0x7000u, 0xF0u,
                            &root),
                    RF_OK, "stack init");
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x91u, 0x7010u, 0x7020u,
                                             0x7024u, 0x720u, &call_regs,
                                             &dispatch),
                    RF_OK, "stack outer dispatch");
    while (ctx.depth < RF_MAX_DEPTH) {
        check_rf_status(rf_guest_enter_callback(&ctx, 0x91u,
                                                dispatch.frame_id),
                        RF_OK, "stack enter callback");
        check_rf_status(rf_native_dispatch_guest(
                            &ctx, 0x91u,
                            0x7010u + ctx.depth * 0x100u,
                            0x7020u + ctx.depth * 0x100u,
                            0x7024u + ctx.depth * 0x100u,
                            0x720u + ctx.depth, &call_regs, &dispatch),
                        RF_OK, "stack nested dispatch");
    }
    check(ctx.depth == RF_MAX_DEPTH && ctx.gate_count == RF_MAX_DEPTH,
          "stack reached max with one gate each");
    check_rf_status(rf_guest_enter_callback(&ctx, 0x91u, dispatch.frame_id),
                    RF_OK, "stack enter callback at max");
    saved_gate = ctx.gate_count;
    saved_dispatch = ctx.dispatch_count;
    check_rf_status(rf_native_dispatch_guest(&ctx, 0x91u, 0x7F10u, 0x7F20u,
                                             0x7F24u, 0x7F0u, &call_regs,
                                             &dispatch),
                    RF_ERR_STACK, "stack overflow rejected");
    check(ctx.depth == RF_MAX_DEPTH && ctx.gate_count == saved_gate &&
          ctx.dispatch_count == saved_dispatch &&
          ctx.phase == (uint32_t)RF_PHASE_CALLBACK_NATIVE,
          "stack overflow no push/gate");
    check(rf_validate(&ctx) == 1, "stack max invariants");
    rf_close(&ctx);

    printf("REENTRY_NEG case=reentry_thread_double_gate_stack "
           "gate_ops=0_extra PASS\n");
}

int main(void)
{
    printf("BIND_REENTRY_TEST START fixture=offline deterministic=1\n");
    obj_case_01_large_162();
    obj_case_02_large_162_reparse();
    obj_case_03_large_371();
    obj_case_04_large_371_reparse();
    obj_case_05_duplicate_literal();
    obj_case_06_dynamic_collision();
    obj_case_07_shared_desc_init_isolation();
    obj_case_08_dynamic_key_instances();
    obj_case_09_callback_order();
    obj_case_10_replace_target();
    obj_case_11_repeat_apply_view_stale();

    check(g_obj_cases == 11u, "exact 11 object diagnostic cases");
    check(g_diag_parses == 11u, "exact 11 diagnostic input parses");
    check(g_valid_parses == 11u, "exact 11 initial valid parses");
    check(g_obj_bindings == 15u, "exact 15 object bindings");
    obj_negative_tests();
    printf("OBJ_SUMMARY cases=%u diag_parses=%u total_valid_parses=%u "
           "bindings=%u negatives=7 all_pass=1\n",
           g_obj_cases, g_diag_parses, g_valid_parses, g_obj_bindings);

    reentry_case_normal();
    reentry_case_nested();
    reentry_case_divert();
    reentry_case_error();
    check(g_rf_cases == 4u, "exact 4 return/reentry reference cases");
    reentry_negative_tests();
    printf("REENTRY_SUMMARY cases=%u device_calls=0 gate_ops_exact=1 "
           "all_pass=1\n", g_rf_cases);

    printf("BIND_REENTRY_TEST PASS checks=%u obj_cases=%u obj_diag_parses=%u "
           "obj_total_valid_parses=%u obj_bindings=%u reentry_cases=%u\n",
           g_checks, g_obj_cases, g_diag_parses, g_valid_parses,
           g_obj_bindings, g_rf_cases);
    return 0;
}
