#include "t39_fast_eval.c"
#include <assert.h>
#include <stdio.h>
int main(int argc,char **argv){
    if(argc!=3)return 2;
    uint8_t sha[32];
    FILE *f=fopen(argv[2],"rb");assert(f && fread(sha,1,32,f)==32);fclose(f);
    sha[0]^=1;assert(!ar44_shadow_load(argv[1],sha));sha[0]^=1;
    assert(ar44_shadow_load(argv[1],sha));
    T39FeHost host={0};
    unsigned equal=0;
    for(uint32_t i=0;i<ar44_active.count;i++){
        const uint8_t *row=ar44_active.index+8*i;
        const uint8_t *p=ar44_active.body+ar44_le32(row);
        const char *key=(const char *)ar44_key(p);
        size_t len=ar44_le32(p+24);
        T39FeResult ref;
        Ar44ExprRunResult native;
        assert(ar44_lookup(&ar44_active,key,len)==p);
        int ok=t39_fe_eval(&host,key,len,&ref);
        int status=ar44_expr_execute_checked(p,ar44_le32(row+4),key,len,&host,&native);
        if ((status==AR44_EXPR_OUTCOME_OK)==ok && native.fe.status==ref.status &&
            native.fe.value.type==ref.value.type && native.fe.value.boolean==ref.value.boolean &&
            native.fe.value.number==ref.value.number && native.fe.value.str_len==ref.value.str_len &&
            !memcmp(native.fe.value.string,ref.value.string,ref.value.str_len) &&
            native.fe.write_calls==ref.write_calls)++equal;
    }
    char text[160];
    ar44_shadow_report(text,sizeof text);puts(text);
    printf("no-host outcome matches=%u/%u\n",equal,ar44_active.count);
    return ar44_bad || ar44_matches!=ar44_active.count || equal!=ar44_active.count;
}
