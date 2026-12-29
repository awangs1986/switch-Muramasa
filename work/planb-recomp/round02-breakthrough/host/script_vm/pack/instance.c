#include "instance.h"
#include <string.h>

struct ScriptPackage {
    ScriptView view;
    ScriptFree release;
    size_t refs;
};

enum MountResult script_mount(ScriptPackage **owner, const uint8_t *bytes,
    size_t len, const ScriptRequirements *expected, size_t budget,
    ScriptAlloc allocate, ScriptFree release, enum ScriptError *why)
{
    if (why) *why = SP_ARGUMENT;
    if (!owner || *owner || !bytes || !len || !expected || !allocate || !release)
        return MOUNT_ARGUMENT;
    if (len > SP_MAX_BYTES || len > budget || sizeof(ScriptPackage) > budget - len)
        return MOUNT_BUDGET;
    ScriptPackage *candidate = allocate(sizeof *candidate + len);
    if (!candidate) return MOUNT_NOMEM;
    uint8_t *image = (uint8_t *)(candidate + 1);
    memcpy(image, bytes, len);
    enum ScriptError status = script_pack_open(&candidate->view, image,
                                               len, expected);
    if (why) *why = status;
    if (status != SP_OK) {
        release(candidate);
        return MOUNT_INVALID;
    }
    candidate->refs = 1;
    candidate->release = release;
    *owner = candidate;
    return MOUNT_OK;
}

void script_unmount(ScriptPackage **owner)
{
    if (!owner || !*owner) return;
    ScriptPackage *package = *owner;
    *owner = NULL;
    if (--package->refs == 0) package->release(package);
}

int script_bind(ScriptInstance *instance, ScriptPackage *owner,
                uint64_t id, uint64_t generation, uint64_t target)
{
    if (!instance || instance->package || !owner || owner->refs == SIZE_MAX ||
        !id || !generation || !target) return 0;
    memset(instance, 0, sizeof *instance);
    ++owner->refs;
    instance->package = owner;
    instance->id = id;
    instance->generation = generation;
    instance->target = target;
    return 1;
}

void script_unbind(ScriptInstance *instance)
{
    if (!instance) return;
    script_unmount(&instance->package);
    memset(instance, 0, sizeof *instance);
}

const ScriptView *script_view(const ScriptInstance *instance)
{
    return instance && instance->package ? &instance->package->view : NULL;
}
