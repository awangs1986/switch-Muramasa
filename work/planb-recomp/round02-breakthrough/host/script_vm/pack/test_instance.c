#include "instance.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned live;
static void *take(size_t n)
{
    void *allocation = malloc(n);
    if (allocation) ++live;
    return allocation;
}
static void *decline(size_t n) { (void)n; return NULL; }
static void drop(void *p) { assert(live); --live; free(p); }

static void put(uint8_t *out, uint32_t n)
{
    for (unsigned i = 0; i < 4; ++i) out[i] = (uint8_t)(n >> (8*i));
}

int main(void)
{
    uint8_t blob[104] = {0};
    memcpy(blob, "SP35", 4);
    put(blob+4,1); put(blob+8,1); put(blob+12,936); put(blob+16,1);
    put(blob+20,SP_STATE); put(blob+24,12); put(blob+28,12);
    put(blob+32,2); put(blob+72,SP_READ); put(blob+88,SP_RETURN);
    ScriptRequirements req = {936,1,SP_STATE,{0}};
    ScriptPackage *owner = NULL;
    enum ScriptError why;
    for (unsigned round = 0; round < 100; ++round) {
        assert(script_mount(&owner,NULL,0,&req,4096,take,drop,&why)==MOUNT_ARGUMENT);
        assert(script_mount(&owner,blob,sizeof blob,&req,32,take,drop,&why)==MOUNT_BUDGET);
        assert(script_mount(&owner,blob,sizeof blob,&req,4096,decline,drop,&why)==MOUNT_NOMEM);
        assert(script_mount(&owner,blob,sizeof blob-1,&req,4096,take,drop,&why)==MOUNT_INVALID);
        assert(why==SP_LENGTH && !owner && !live);
        req.rewrite_version=2;
        assert(script_mount(&owner,blob,sizeof blob,&req,4096,take,drop,&why)==MOUNT_INVALID);
        assert(why==SP_RULES && !owner && !live);
        req.rewrite_version=1;
        blob[4]=0;
        assert(script_mount(&owner,blob,sizeof blob,&req,4096,take,drop,&why)==MOUNT_INVALID);
        assert(why==SP_VERSION && !owner && !live);
        blob[4]=1;
        assert(script_mount(&owner,blob,sizeof blob,&req,4096,take,drop,&why)==MOUNT_OK);
        ScriptInstance a={0}, b={0};
        assert(script_bind(&a,owner,1,1,11));
        assert(script_bind(&b,owner,2,1,22));
        assert(!script_bind(&a,owner,3,1,33));
        assert(script_view(&a)==script_view(&b) && live==1);
        blob[72]=0;
        a.slots[0]=1; a.pc=1;
        script_unmount(&owner);
        script_unbind(&a);
        assert(live==1 && !owner && !b.pc && !b.slots[0] && b.target==22);
        ScriptStep step;
        assert(script_pack_step(script_view(&b),b.pc,&step) && step.opcode==SP_READ);
        script_unbind(&b); script_unbind(&b);
        assert(!live);
        blob[72]=SP_READ;
    }
    puts("PASS 100 rounds, two independent instances, six mount failures, live=0");
    return 0;
}
