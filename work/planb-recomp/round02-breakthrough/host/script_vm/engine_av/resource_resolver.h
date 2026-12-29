#ifndef ENGINE_AV_RESOURCE_RESOLVER_H
#define ENGINE_AV_RESOURCE_RESOLVER_H

#include <stdbool.h>
#include <stdint.h>

#define RR_NAME_CAP 48u
#define RR_MAX_ASSETS 32u
#define RR_MAX_ALIASES 32u
#define RR_MAX_PENDING 32u
#define RR_MAX_ALIAS_DEPTH 8u

typedef enum RrError {
    RR_OK = 0,
    RR_ERR_INVALID,
    RR_ERR_NOT_FOUND,
    RR_ERR_DUPLICATE,
    RR_ERR_ALIAS_LOOP,
    RR_ERR_CAPACITY,
    RR_ERR_STALE,
    RR_ERR_NOT_READY,
    RR_ERR_BUSY,
    RR_ERR_UNKNOWN_REQUEST,
    RR_ERR_LATE_OWNER,
    RR_ERR_STALE_GENERATION,
    RR_ERR_DUPLICATE_RESULT
} RrError;

typedef struct RrOrigin {
    uint32_t script_id;
    uint32_t statement_no;
    uint32_t caller_thread;
} RrOrigin;

typedef struct RrHandle {
    uint32_t instance_id;
    uint32_t scene_generation;
    uint32_t asset_id;
    uint32_t asset_generation;
    uint32_t address_id;
    uint32_t content_id;
    RrOrigin origin;
} RrHandle;

typedef struct RrAsset {
    bool used;
    bool loaded;
    uint32_t asset_id;
    char canonical[RR_NAME_CAP];
    uint32_t address_id;
    uint32_t content_id;
    uint32_t generation;
    uint32_t loaded_generation;
    uint32_t loaded_content_id;
    uint32_t resolve_count;
    uint32_t consume_count;
} RrAsset;

typedef struct RrAlias {
    bool used;
    char alias[RR_NAME_CAP];
    char target[RR_NAME_CAP];
} RrAlias;

typedef struct RrPending {
    bool used;
    bool completed;
    bool stale;
    uint32_t request_id;
    uint32_t instance_id;
    uint32_t scene_generation;
    uint32_t asset_id;
    uint32_t asset_generation;
    uint32_t content_id;
    uint32_t address_id;
} RrPending;

typedef struct RrStats {
    uint32_t resolve_calls;
    uint32_t resolve_ok;
    uint32_t resolve_missing;
    uint32_t duplicate_errors;
    uint32_t resolve_alias_loop;
    uint32_t begin_load_ok;
    uint32_t stale_begin_rejected;
    uint32_t busy_begin_rejected;
    uint32_t complete_ok;
    uint32_t late_owner_rejected;
    uint32_t stale_generation_rejected;
    uint32_t duplicate_result_rejected;
    uint32_t stale_consume_rejected;
    uint32_t not_ready_consume_rejected;
    uint32_t replace_count;
    uint32_t generation_advances;
    char last_resolve_name[RR_NAME_CAP];
    RrOrigin last_origin;
} RrStats;

typedef struct RrResolver {
    uint32_t instance_id;
    uint32_t scene_generation;
    RrAsset assets[RR_MAX_ASSETS];
    RrAlias aliases[RR_MAX_ALIASES];
    RrPending pending[RR_MAX_PENDING];
    uint32_t next_request_id;
    RrStats stats;
} RrResolver;

void rr_init(RrResolver *resolver, uint32_t instance_id, uint32_t scene_generation);
RrError rr_register_asset(RrResolver *resolver, uint32_t asset_id,
                          const char *canonical_name, uint32_t address_id,
                          uint32_t content_id);
RrError rr_register_alias(RrResolver *resolver, const char *alias,
                          const char *target);
RrError rr_resolve(RrResolver *resolver, const char *name,
                   const RrOrigin *origin, RrHandle *out_handle);
RrError rr_begin_load(RrResolver *resolver, const RrHandle *handle,
                      uint32_t *out_request_id);
RrError rr_complete_load(RrResolver *resolver, uint32_t request_id,
                         uint32_t instance_id, uint32_t scene_generation,
                         uint32_t content_id);
RrError rr_consume(RrResolver *resolver, const RrHandle *handle,
                   uint32_t *out_content_id, uint32_t *out_address_id);
RrError rr_replace_content(RrResolver *resolver, uint32_t asset_id,
                           uint32_t new_content_id);
RrError rr_advance_generation(RrResolver *resolver,
                              uint32_t new_scene_generation);
RrError rr_find_asset_by_id(const RrResolver *resolver, uint32_t asset_id,
                            const RrAsset **out_asset);
uint32_t rr_pending_count(const RrResolver *resolver);
const char *rr_error_name(RrError error);

#endif
