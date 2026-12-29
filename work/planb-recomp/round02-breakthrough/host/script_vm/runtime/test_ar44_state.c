#define main unit_suite
#include "test_ar44_expr.c"
#undef main
#include "t39_fast_eval.c"
#include <assert.h>
int main(int argc,char **argv){
    if(argc!=3)return 2;
    uint8_t sha[32];
    FILE *fp=fopen(argv[2],"rb"); assert(fp && fread(sha,1,32,fp)==32);fclose(fp);
    assert(ar44_shadow_load(argv[1],sha));
    static TestHost seed;
    build_seed(&seed);
    unsigned ok=0,fail=0,writes=0;
    for(uint32_t i=0;i<ar44_active.count;i++){
        const uint8_t *row=ar44_active.index+8*i;
        const uint8_t *p=ar44_active.body+ar44_le32(row);
        size_t n=ar44_le32(p+24);
        char src[T39_FE_INPUT_CAP+1];
        assert(n<=T39_FE_INPUT_CAP);
        memcpy(src,ar44_key(p),n);src[n]=0;
#ifdef B04_AR44_CONSUME
        for(int pass=0;pass<2;pass++){
            static TestHost a,b;
            a=seed;b=seed;
            T39FeHost ha,hb;
            th_bind(&a,&ha,2);th_bind(&b,&hb,2);
            T39FeResult ra,rb;
            S18Plans reference={0};reference.verify=1;
            int first=s18_eval(&reference,&ha,src,n,&ra);
            int second=t39_fe_eval(&hb,src,n,&rb);
            assert(first==second && ra.status==rb.status && ra.error_pos==rb.error_pos);
            assert(values_equal(&ra.value,&rb.value) && host_state_equal(&a,&b));
            assert(ra.write_calls==rb.write_calls && a.writes==b.writes);
            assert(a.find_calls==b.find_calls && a.read_bool_calls==b.read_bool_calls);
        }
#else
        expect_same(&seed,2,src,"corpus with seeded host");
#endif
        static TestHost h;
        h=seed;
        T39FeHost host;
        th_reset_counts(&h);
        th_bind(&h,&host,2);
        Ar44ExprRunResult out;
        if(ar44_expr_execute_checked(p,ar44_le32(row+4),src,n,&host,&out)==AR44_EXPR_OUTCOME_OK)ok++;
        else fail++;
        writes+=h.writes;
    }
    printf("stateful rows=%u successful=%u errors=%u writes=%u matches=%u bad=%u\n",ar44_active.count,ok,fail,writes,ar44_matches,ar44_bad);
#ifdef B04_AR44_CONSUME
    printf("consumed=%u reference=%u\n",ar44_consumed,ar44_matches);
    return ar44_matches!=2*ar44_active.count || ar44_consumed!=ar44_matches || ar44_bad || !ok || !writes;
#else
    return ar44_matches!=ar44_active.count || ar44_bad || !ok || !writes;
#endif
}