typedef struct {volatile uint32_t calls;volatile uint64_t us;} S19Hook;
static S19Hook s19_h[8];
static int s19_find_var(void *ctx,const char *name,T39FeValue *out)
{
    uint64_t t=s19_now();
    int ok=t39_fe_cb_find_var(ctx,name,out);
    s19_end(t,&s19_h[0].us);
    b04_p2_atomic_add(&s19_h[0].calls,1);
    return ok;
}
static int s19_set_num(void *ctx,const char *name,double n)
{
    uint64_t t=s19_now();
    int ok=t39_fe_cb_set_num(ctx,name,n);
    s19_end(t,&s19_h[1].us);
    b04_p2_atomic_add(&s19_h[1].calls,1);
    return ok;
}
static int s19_set_str(void *ctx,const char *name,const char *v,size_t len)
{
    uint64_t t=s19_now();
    int ok=t39_fe_cb_set_str(ctx,name,v,len);
    s19_end(t,&s19_h[2].us);
    b04_p2_atomic_add(&s19_h[2].calls,1);
    return ok;
}
static int s19_copy_var(void *ctx,const char *dst,const char *src)
{
    uint64_t t=s19_now();
    int ok=t39_fe_cb_copy_var(ctx,dst,src);
    s19_end(t,&s19_h[3].us);
    b04_p2_atomic_add(&s19_h[3].calls,1);
    return ok;
}
static int s19_read_bool(void *ctx,const char *name,int *out)
{
    uint64_t t=s19_now();
    int ok=t39_fe_cb_read_bool(ctx,name,out);
    s19_end(t,&s19_h[4].us);
    b04_p2_atomic_add(&s19_h[4].calls,1);
    return ok;
}
static int s19_array_count(void *ctx,const char *path,uint32_t *out)
{
    uint64_t t=s19_now();
    int ok=t39_fe_cb_array_count(ctx,path,out);
    s19_end(t,&s19_h[5].us);
    b04_p2_atomic_add(&s19_h[5].calls,1);
    return ok;
}
static int s19_array_get(void *ctx,const char *path,T39FeValue *out)
{
    uint64_t t=s19_now();
    int ok=t39_fe_cb_array_get(ctx,path,out);
    s19_end(t,&s19_h[6].us);
    b04_p2_atomic_add(&s19_h[6].calls,1);
    return ok;
}
static int s19_array_set(void *ctx,const char *path,const T39FeValue *v)
{
    uint64_t t=s19_now();
    int ok=t39_fe_cb_array_set(ctx,path,v);
    s19_end(t,&s19_h[7].us);
    b04_p2_atomic_add(&s19_h[7].calls,1);
    return ok;
}
static void s19_finish(void)
{
    if(!s19_trace && !s19_mode && !s19_count_mode)return;
    char line[224];
    for(unsigned i=0;i<2;i++){
        S19Find *p=i?&s19_arr:&s19_nl;
        snprintf(line,sizeof line,"S19_%s mode=%u calls=%u visited=%llu checked=%u bad=%u original=%llu fast=%llu",
            i?"ARRAY":"LOOK",i?s19_count_mode:s19_mode,b04_t26_ld32(&p->calls),
            (unsigned long long)t08_add(&p->visited,0),b04_t26_ld32(&p->checked),
            b04_t26_ld32(&p->bad),(unsigned long long)t08_add(&p->orig,0),
            (unsigned long long)t08_add(&p->fast,0));
        b04_sw_evidence(line);
    }
    if(s19_trace){
        const char *label[]={"FIND","NUMBER","STRING","COPY","BOOL","COUNT","GET","SET"};
        for(unsigned i=0;i<8;i++){
            snprintf(line,sizeof line,"S19_%s calls=%u us=%llu",label[i],
                b04_t26_ld32(&s19_h[i].calls),(unsigned long long)t08_add(&s19_h[i].us,0));
            b04_sw_evidence(line);
        }
    }
}
