#pragma once
#include <stdint.h>
#include <string.h>

/* Only single-level, explicitly preloaded game archives can be pinned.
 * The accepted name must still compare exactly to the demand path. */
static int s15_path_ok(const char *path)
{
    static const char prefix[]="sdmc:/muramasa/";
    if(strncmp(path,prefix,sizeof(prefix)-1u))return 0;
    const char *base=path+sizeof(prefix)-1u;
    size_t n=strlen(base);
    if(n<=4 || strcmp(base+n-4,".npa"))return 0;
    for(size_t i=0;i<n-4;i++){
        unsigned c=(unsigned char)base[i];
        if(!((c>='a' && c<='z')||(c>='A' && c<='Z')||
             (c>='0' && c<='9')||c=='_'||c=='-'))return 0;
    }
    return 1;
}

/* A sealed staging queue, a changed source generation or a missing index invalidates
 * an unused reservation. A changed size, timestamp, device or inode is
 * checked separately against the actual descriptor in the foreground. */
static int s15_eligible(int sealed,int stopping,uint32_t gen,int indexed,
                        uint32_t count,uint32_t bytes,uint64_t file_bytes,
                        uint32_t header,int positive_mtime)
{
    return !sealed && !stopping && !gen && indexed && count>=8192u &&
           count<=100000u && bytes && file_bytes>=(uint64_t)header+bytes &&
           positive_mtime;
}
