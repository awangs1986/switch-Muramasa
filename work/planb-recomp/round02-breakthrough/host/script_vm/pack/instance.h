#ifndef B04_SCRIPT_INSTANCE_H
#define B04_SCRIPT_INSTANCE_H
#include "pack.h"

/* An immutable copy is shared. One owner retains a reference until unmount.
 * All operations are serialized on the owning script thread. */
typedef struct ScriptPackage ScriptPackage;
typedef struct ScriptInstance {
    ScriptPackage *package;
    uint64_t id, generation, target;
    uint32_t pc;
    uint8_t slots[256];
} ScriptInstance;

enum MountResult {
    MOUNT_OK, MOUNT_ARGUMENT, MOUNT_BUDGET, MOUNT_NOMEM, MOUNT_INVALID
};
typedef void *(*ScriptAlloc)(size_t);
typedef void (*ScriptFree)(void *);
enum MountResult script_mount(ScriptPackage **owner, const uint8_t *bytes,
    size_t len, const ScriptRequirements *expected, size_t budget,
    ScriptAlloc allocate, ScriptFree release, enum ScriptError *why);
void script_unmount(ScriptPackage **owner);
int script_bind(ScriptInstance *instance, ScriptPackage *owner,
                uint64_t id, uint64_t generation, uint64_t target);
void script_unbind(ScriptInstance *instance);
const ScriptView *script_view(const ScriptInstance *instance);
#endif
