#include "resource_resolver.h"

#include <string.h>

static bool copy_name(char *dst, uint32_t cap, const char *src)
{
    uint32_t i = 0u;
    if (dst == 0 || cap == 0u || src == 0)
        return false;
    while (src[i] != '\0') {
        if (i + 1u >= cap)
            return false;
        dst[i] = src[i];
        ++i;
    }
    if (i == 0u)
        return false;
    dst[i] = '\0';
    return true;
}

static void copy_trunc(char *dst, uint32_t cap, const char *src)
{
    uint32_t i = 0u;
    if (dst == 0 || cap == 0u)
        return;
    if (src != 0) {
        while (src[i] != '\0' && i + 1u < cap) {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

static RrAsset *find_canonical(RrResolver *resolver, const char *name)
{
    uint32_t i;
    for (i = 0u; i < RR_MAX_ASSETS; ++i) {
        if (resolver->assets[i].used &&
            strcmp(resolver->assets[i].canonical, name) == 0)
            return &resolver->assets[i];
    }
    return 0;
}

static const RrAlias *find_alias(const RrResolver *resolver, const char *name)
{
    uint32_t i;
    for (i = 0u; i < RR_MAX_ALIASES; ++i) {
        if (resolver->aliases[i].used &&
            strcmp(resolver->aliases[i].alias, name) == 0)
            return &resolver->aliases[i];
    }
    return 0;
}

static RrAsset *find_asset_id(RrResolver *resolver, uint32_t asset_id)
{
    uint32_t i;
    for (i = 0u; i < RR_MAX_ASSETS; ++i) {
        if (resolver->assets[i].used &&
            resolver->assets[i].asset_id == asset_id)
            return &resolver->assets[i];
    }
    return 0;
}

void rr_init(RrResolver *resolver, uint32_t instance_id,
             uint32_t scene_generation)
{
    if (resolver == 0)
        return;
    memset(resolver, 0, sizeof(*resolver));
    resolver->instance_id = instance_id;
    resolver->scene_generation = scene_generation;
    resolver->next_request_id = 1u;
}

RrError rr_register_asset(RrResolver *resolver, uint32_t asset_id,
                          const char *canonical_name, uint32_t address_id,
                          uint32_t content_id)
{
    uint32_t i;
    uint32_t free_slot = RR_MAX_ASSETS;
    RrAsset *asset;

    if (resolver == 0 || canonical_name == 0 || asset_id == 0u ||
        address_id == 0u || content_id == 0u)
        return RR_ERR_INVALID;

    for (i = 0u; i < RR_MAX_ASSETS; ++i) {
        if (resolver->assets[i].used) {
            if (resolver->assets[i].asset_id == asset_id ||
                strcmp(resolver->assets[i].canonical, canonical_name) == 0) {
                resolver->stats.duplicate_errors++;
                return RR_ERR_DUPLICATE;
            }
        } else if (free_slot == RR_MAX_ASSETS) {
            free_slot = i;
        }
    }

    if (free_slot == RR_MAX_ASSETS)
        return RR_ERR_CAPACITY;
    if (!copy_name(resolver->assets[free_slot].canonical, RR_NAME_CAP,
                   canonical_name))
        return RR_ERR_INVALID;

    asset = &resolver->assets[free_slot];
    asset->used = true;
    asset->loaded = false;
    asset->asset_id = asset_id;
    asset->address_id = address_id;
    asset->content_id = content_id;
    asset->generation = 1u;
    asset->loaded_generation = 0u;
    asset->loaded_content_id = 0u;
    asset->resolve_count = 0u;
    asset->consume_count = 0u;
    return RR_OK;
}

RrError rr_register_alias(RrResolver *resolver, const char *alias,
                          const char *target)
{
    uint32_t i;
    uint32_t free_slot = RR_MAX_ALIASES;

    if (resolver == 0 || alias == 0 || target == 0)
        return RR_ERR_INVALID;

    for (i = 0u; i < RR_MAX_ALIASES; ++i) {
        if (resolver->aliases[i].used) {
            if (strcmp(resolver->aliases[i].alias, alias) == 0) {
                resolver->stats.duplicate_errors++;
                return RR_ERR_DUPLICATE;
            }
        } else if (free_slot == RR_MAX_ALIASES) {
            free_slot = i;
        }
    }

    if (free_slot == RR_MAX_ALIASES)
        return RR_ERR_CAPACITY;
    if (!copy_name(resolver->aliases[free_slot].alias, RR_NAME_CAP, alias) ||
        !copy_name(resolver->aliases[free_slot].target, RR_NAME_CAP, target))
        return RR_ERR_INVALID;

    resolver->aliases[free_slot].used = true;
    return RR_OK;
}

RrError rr_resolve(RrResolver *resolver, const char *name,
                   const RrOrigin *origin, RrHandle *out_handle)
{
    char visited[RR_MAX_ALIAS_DEPTH + 1u][RR_NAME_CAP];
    uint32_t visited_count = 0u;
    const char *current;
    RrAsset *found_asset = 0;
    bool loop_detected = false;
    uint32_t depth;

    if (resolver == 0 || name == 0 || origin == 0 || out_handle == 0)
        return RR_ERR_INVALID;
    if (name[0] == '\0' || origin->script_id == 0u ||
        origin->statement_no == 0u || origin->caller_thread == 0u)
        return RR_ERR_INVALID;
    if (!copy_name(visited[0], RR_NAME_CAP, name))
        return RR_ERR_INVALID;

    memset(out_handle, 0, sizeof(*out_handle));
    resolver->stats.resolve_calls++;
    copy_trunc(resolver->stats.last_resolve_name, RR_NAME_CAP, name);
    resolver->stats.last_origin = *origin;

    visited_count = 1u;
    current = name;

    for (depth = 0u; depth <= RR_MAX_ALIAS_DEPTH; ++depth) {
        RrAsset *asset = find_canonical(resolver, current);
        const RrAlias *alias;
        bool seen = false;
        uint32_t v;

        if (asset != 0) {
            found_asset = asset;
            break;
        }
        alias = find_alias(resolver, current);
        if (alias == 0)
            break;
        for (v = 0u; v < visited_count; ++v) {
            if (strcmp(visited[v], alias->target) == 0) {
                seen = true;
                break;
            }
        }
        if (seen || visited_count >= RR_MAX_ALIAS_DEPTH + 1u) {
            loop_detected = true;
            break;
        }
        copy_name(visited[visited_count], RR_NAME_CAP, alias->target);
        visited_count++;
        current = alias->target;
    }

    if (loop_detected) {
        resolver->stats.resolve_alias_loop++;
        return RR_ERR_ALIAS_LOOP;
    }
    if (found_asset == 0) {
        resolver->stats.resolve_missing++;
        return RR_ERR_NOT_FOUND;
    }

    found_asset->resolve_count++;
    resolver->stats.resolve_ok++;
    out_handle->instance_id = resolver->instance_id;
    out_handle->scene_generation = resolver->scene_generation;
    out_handle->asset_id = found_asset->asset_id;
    out_handle->asset_generation = found_asset->generation;
    out_handle->address_id = found_asset->address_id;
    out_handle->content_id = found_asset->content_id;
    out_handle->origin = *origin;
    return RR_OK;
}

RrError rr_begin_load(RrResolver *resolver, const RrHandle *handle,
                      uint32_t *out_request_id)
{
    RrAsset *asset;
    uint32_t i;
    uint32_t free_slot = RR_MAX_PENDING;
    uint32_t request_id;

    if (resolver == 0 || handle == 0 || out_request_id == 0)
        return RR_ERR_INVALID;
    if (handle->instance_id != resolver->instance_id ||
        handle->scene_generation != resolver->scene_generation) {
        resolver->stats.stale_begin_rejected++;
        return RR_ERR_STALE;
    }
    asset = find_asset_id(resolver, handle->asset_id);
    if (asset == 0 || handle->asset_generation != asset->generation ||
        handle->content_id != asset->content_id ||
        handle->address_id != asset->address_id) {
        resolver->stats.stale_begin_rejected++;
        return RR_ERR_STALE;
    }
    if (asset->loaded && asset->loaded_generation == asset->generation &&
        asset->loaded_content_id == asset->content_id) {
        resolver->stats.busy_begin_rejected++;
        return RR_ERR_BUSY;
    }
    for (i = 0u; i < RR_MAX_PENDING; ++i) {
        const RrPending *p = &resolver->pending[i];
        if (p->used && !p->completed && !p->stale &&
            p->asset_id == asset->asset_id &&
            p->scene_generation == resolver->scene_generation &&
            p->asset_generation == asset->generation) {
            resolver->stats.busy_begin_rejected++;
            return RR_ERR_BUSY;
        }
        if (!p->used && free_slot == RR_MAX_PENDING)
            free_slot = i;
    }
    if (free_slot == RR_MAX_PENDING)
        return RR_ERR_CAPACITY;

    request_id = resolver->next_request_id++;
    if (request_id == 0u) {
        request_id = 1u;
        resolver->next_request_id = 2u;
    }
    resolver->pending[free_slot].used = true;
    resolver->pending[free_slot].completed = false;
    resolver->pending[free_slot].stale = false;
    resolver->pending[free_slot].request_id = request_id;
    resolver->pending[free_slot].instance_id = resolver->instance_id;
    resolver->pending[free_slot].scene_generation =
        resolver->scene_generation;
    resolver->pending[free_slot].asset_id = asset->asset_id;
    resolver->pending[free_slot].asset_generation = asset->generation;
    resolver->pending[free_slot].content_id = asset->content_id;
    resolver->pending[free_slot].address_id = asset->address_id;
    resolver->stats.begin_load_ok++;
    *out_request_id = request_id;
    return RR_OK;
}

RrError rr_complete_load(RrResolver *resolver, uint32_t request_id,
                         uint32_t instance_id, uint32_t scene_generation,
                         uint32_t content_id)
{
    RrPending *pending = 0;
    RrAsset *asset;
    uint32_t i;

    if (resolver == 0 || request_id == 0u)
        return RR_ERR_INVALID;
    for (i = 0u; i < RR_MAX_PENDING; ++i) {
        if (resolver->pending[i].used &&
            resolver->pending[i].request_id == request_id) {
            pending = &resolver->pending[i];
            break;
        }
    }
    if (pending == 0)
        return RR_ERR_UNKNOWN_REQUEST;

    if (instance_id != resolver->instance_id ||
        instance_id != pending->instance_id) {
        resolver->stats.late_owner_rejected++;
        return RR_ERR_LATE_OWNER;
    }
    if (pending->stale ||
        scene_generation != pending->scene_generation ||
        scene_generation != resolver->scene_generation ||
        content_id != pending->content_id) {
        resolver->stats.stale_generation_rejected++;
        return RR_ERR_STALE_GENERATION;
    }
    if (pending->completed) {
        resolver->stats.duplicate_result_rejected++;
        return RR_ERR_DUPLICATE_RESULT;
    }
    asset = find_asset_id(resolver, pending->asset_id);
    if (asset == 0 || asset->generation != pending->asset_generation ||
        asset->content_id != pending->content_id ||
        asset->address_id != pending->address_id) {
        pending->stale = true;
        resolver->stats.stale_generation_rejected++;
        return RR_ERR_STALE_GENERATION;
    }

    pending->completed = true;
    asset->loaded = true;
    asset->loaded_generation = asset->generation;
    asset->loaded_content_id = asset->content_id;
    resolver->stats.complete_ok++;
    return RR_OK;
}

RrError rr_consume(RrResolver *resolver, const RrHandle *handle,
                   uint32_t *out_content_id, uint32_t *out_address_id)
{
    RrAsset *asset;

    if (resolver == 0 || handle == 0 || out_content_id == 0 ||
        out_address_id == 0)
        return RR_ERR_INVALID;
    if (handle->instance_id != resolver->instance_id ||
        handle->scene_generation != resolver->scene_generation) {
        resolver->stats.stale_consume_rejected++;
        return RR_ERR_STALE;
    }
    asset = find_asset_id(resolver, handle->asset_id);
    if (asset == 0 || handle->asset_generation != asset->generation ||
        handle->content_id != asset->content_id ||
        handle->address_id != asset->address_id) {
        resolver->stats.stale_consume_rejected++;
        return RR_ERR_STALE;
    }
    if (!asset->loaded || asset->loaded_generation != asset->generation ||
        asset->loaded_content_id != asset->content_id) {
        resolver->stats.not_ready_consume_rejected++;
        return RR_ERR_NOT_READY;
    }

    asset->consume_count++;
    *out_content_id = asset->content_id;
    *out_address_id = asset->address_id;
    return RR_OK;
}

RrError rr_replace_content(RrResolver *resolver, uint32_t asset_id,
                           uint32_t new_content_id)
{
    RrAsset *asset;
    uint32_t i;

    if (resolver == 0 || new_content_id == 0u)
        return RR_ERR_INVALID;
    asset = find_asset_id(resolver, asset_id);
    if (asset == 0)
        return RR_ERR_NOT_FOUND;

    asset->generation++;
    if (asset->generation == 0u)
        asset->generation = 1u;
    asset->content_id = new_content_id;
    asset->loaded = false;
    asset->loaded_generation = 0u;
    asset->loaded_content_id = 0u;
    for (i = 0u; i < RR_MAX_PENDING; ++i) {
        if (resolver->pending[i].used &&
            resolver->pending[i].asset_id == asset->asset_id &&
            !resolver->pending[i].stale)
            resolver->pending[i].stale = true;
    }
    resolver->stats.replace_count++;
    return RR_OK;
}

RrError rr_advance_generation(RrResolver *resolver,
                              uint32_t new_scene_generation)
{
    uint32_t i;

    if (resolver == 0 || new_scene_generation == 0u ||
        new_scene_generation <= resolver->scene_generation)
        return RR_ERR_INVALID;
    resolver->scene_generation = new_scene_generation;
    for (i = 0u; i < RR_MAX_PENDING; ++i) {
        if (resolver->pending[i].used)
            resolver->pending[i].stale = true;
    }
    for (i = 0u; i < RR_MAX_ASSETS; ++i) {
        if (resolver->assets[i].used) {
            resolver->assets[i].loaded = false;
            resolver->assets[i].loaded_generation = 0u;
            resolver->assets[i].loaded_content_id = 0u;
        }
    }
    resolver->stats.generation_advances++;
    return RR_OK;
}

RrError rr_find_asset_by_id(const RrResolver *resolver, uint32_t asset_id,
                            const RrAsset **out_asset)
{
    uint32_t i;
    if (resolver == 0 || out_asset == 0 || asset_id == 0u)
        return RR_ERR_INVALID;
    for (i = 0u; i < RR_MAX_ASSETS; ++i) {
        if (resolver->assets[i].used &&
            resolver->assets[i].asset_id == asset_id) {
            *out_asset = &resolver->assets[i];
            return RR_OK;
        }
    }
    return RR_ERR_NOT_FOUND;
}

uint32_t rr_pending_count(const RrResolver *resolver)
{
    uint32_t i;
    uint32_t count = 0u;
    if (resolver == 0)
        return 0u;
    for (i = 0u; i < RR_MAX_PENDING; ++i) {
        if (resolver->pending[i].used && !resolver->pending[i].completed &&
            !resolver->pending[i].stale)
            count++;
    }
    return count;
}

const char *rr_error_name(RrError error)
{
    switch (error) {
    case RR_OK:
        return "RR_OK";
    case RR_ERR_INVALID:
        return "RR_ERR_INVALID";
    case RR_ERR_NOT_FOUND:
        return "RR_ERR_NOT_FOUND";
    case RR_ERR_DUPLICATE:
        return "RR_ERR_DUPLICATE";
    case RR_ERR_ALIAS_LOOP:
        return "RR_ERR_ALIAS_LOOP";
    case RR_ERR_CAPACITY:
        return "RR_ERR_CAPACITY";
    case RR_ERR_STALE:
        return "RR_ERR_STALE";
    case RR_ERR_NOT_READY:
        return "RR_ERR_NOT_READY";
    case RR_ERR_BUSY:
        return "RR_ERR_BUSY";
    case RR_ERR_UNKNOWN_REQUEST:
        return "RR_ERR_UNKNOWN_REQUEST";
    case RR_ERR_LATE_OWNER:
        return "RR_ERR_LATE_OWNER";
    case RR_ERR_STALE_GENERATION:
        return "RR_ERR_STALE_GENERATION";
    case RR_ERR_DUPLICATE_RESULT:
        return "RR_ERR_DUPLICATE_RESULT";
    default:
        return "RR_ERR_UNKNOWN";
    }
}
