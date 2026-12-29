using namespace std;
#ifndef _Static_assert
#define _Static_assert static_assert
#endif
#include "fx_draw.h"
#include "reference.inc"
#define B04_FX_IMPORT_T11
#include "fx_import.h"
using U=uint32_t;
constexpr U W=1024,H=576,N=W*H;
static void check(bool ok,const char *where){
    if(!ok){fprintf(stderr,"failed: %s\n",where);exit(1);}
}

#include "reference_rows.inc"

static void guards() {
    U p[64]={};
    unsigned rejected=0;
    auto deny=[&](GpuRow r){
        check(!fx_row_ok(r,p,64),"expected a preflight rejection"); ++rejected;
    };
    deny({19,0,1});
    deny({FX_FILL_PAIR,1023,2});
    deny({LERP,0,0});
    deny({ADD,0,1,256});
    deny({FX_FILTER,0,1,0,63,0,0,10});
    deny({FX_FILTER_PAIR,0,1,0,10,0,0,63});
    deny({COPY32,0,2,0,0,0,U(-1)});
    deny({COPY32,0,2,0,0,0xffffffffu,1});
    deny({FX_MASK_LERP,0,2,0,0,0,0,63});
    deny({PAIR421|USE_ALPHA,0,1});
    deny({FX_FILTER|FX_REMAP,0,1});
    deny({COPY32|FX_AFFINE,0,1,0,0,0,0,60});
    deny({COPY32|FX_REMAP,0,1,0,0,0,0,63});
    deny({COPY32|FX_REMAP|FX_AFFINE,0,1});
    deny({COPY32|2048u,0,1});
    p[0]=UINT32_MAX;p[3]=p[4]=65535;
    deny({COPY32|FX_AFFINE,0,1});
    p[0]=4;p[1]=4;
    deny({COPY32|FX_REMAP,0,1});
    static Batch b;
    FxBuilder f={&b,p,64,64,false};
    check(!fx_seal(&f),"empty");
    check(fx_solid(&f,0,0,0,1,FX_FILL_PAIR,0,0,0),"setup");
    check(!fx_solid(&f,0,0,0,1,FX_FILL_PAIR,0,0,0) && !fx_seal(&f),"poison duplicate");
    f.failed=false;
    check(!fx_solid(&f,12,1,0,1,FX_FILL_PAIR,0,0,0),"13th layer");
    f.failed=false;
    check(!fx_transform(&f,1,2,{COPY32,0,1},{0,1,1,1},0,0),"full atlas");
    f.failed=false;
    U ofs=3;
    check(!fx_displace(&f,1,2,{COPY32,0,1},{0,3,1,4},&ofs),"padding");
    check(!fx_row_ok({COPY32,0,1},nullptr,1),"null pool");
    check(!fx_row_ok({COPY32,0,1},p,FX_WORDS+1),"too large pool");
    printf("rejected_rows=%u other_guards=7\n",rejected);
}
static U rng=0x41A52109;
static U rnd(){rng^=rng<<13; rng^=rng>>17; rng^=rng<<5; return rng;}
static U four(U x){ return (x&255u)*0x01010101u; }


template<class Submit>
static void vectors(Submit submit) {
    static Batch b;
    vector<U> pool(FX_WORDS),before(N),ref(N),prior(N);
    FxBuilder f{};
    auto reset=[&](){
        memset(&b,0,sizeof(b));
        f={&b,pool.data(),FX_WORDS,3*N,false};
    };
    U passes=0;
    uint64_t bytes=0;
    auto run=[&](const char *tag){
        check(fx_seal(&f),tag);
        ref=before;
        cpu(b,pool.data(),ref.data());

        submit(f,before,ref,tag);
        bytes+=N*4;
        ++passes;
    };
    for(U i=0;i<N;i++){before[i]=four(i);pool[i]=four(i>>8);}
    FxImage full={0,W,H,W};
    reset(); check(fx_sprite(&f,0,0,0,full,FX_ADD_FULL,0,0),"add");
    run("419210-all-65536-pairs");
    for(U i=0;i<N;++i){before[i]=rnd();pool[i]=rnd();pool[N+i]=rnd();pool[2*N+i]=rnd();}
    reset(); check(fx_sprite(&f,0,0,0,full,FX_MASK_RGB,0,0x337f00ff),"mask");
    run("417AA6-mask-BGR");
    reset(); check(fx_sprite(&f,0,0,0,full,FX_MASK_LERP,0,N),"wipe");
    run("mask-transition");
    U factors[]={0,1,127,128,254,255};
    for(U op=1;op<=16;++op) {
        reset();
        for(U y=0;y<H;++y){
            U n=y%W+1;
            if (y>=32) n=W-(y%17)-3;
            U x=y%(W-n+1);
            U weight=factors[y%6];
            if(op==ADD_SOLID || op==ZERO32 || op>=FX_ADD_PAIR) {
                check(fx_solid(&f,0,y,x,n,op,0x80eecc01,0xff0088ae,weight),"solid");
            } else {
                U mode=op;
                if(op<=TINT && y%2)mode|=USE_ALPHA;
                U a=y*W;
                if(op==PAIR421) {
                    pool[a]=pool[a+1]=0xffffffff;
                    pool[a+2]=0x0000ff00;pool[a+3]=0x00123456;
                }
                if(op==FX_FILTER_PAIR && y%3==0) {
                    // force both alpha 247 and the special 251 after bias
                    for(U j=0;j<4;j++)pool[a+j]=pool[N+a+j]=0xf9abcdef;
                    weight=0;
                }
                U phase=y%3==1?(n-1u)<<16:0;
                U step=y%3==1?U(-65536):y%3==2?0x923au:65536u;
                check(fx_row(&f,0,y,{mode,x,n,weight,a,phase,step,N+a}),"row");
            }
        }
        char label[32];snprintf(label,sizeof(label),"op-%02u-edges",op);
        run(label);
    }
    for(U mode:{U(COPY32),U(PAIR421),U(TINT|USE_ALPHA),U(ADD|USE_ALPHA),
                U(CURVE),U(LERP),U(FX_FILTER),U(FX_FILTER_PAIR),U(FX_ADD_FULL)}){
        reset();
        for(U y=0;y<401;++y) {
            // Reverse x, nonzero S in either direction, fractional phases.
            GpuRow r={mode,21,701,177,0,(825u<<16)+17389u,U(-60325)};
            U q=((y+75u)<<16)+0xa345;
            check(fx_transform(&f,0,y+32,r,full,q,y%2?3607u:U(-3607)),"axis");
        }
        char tag[40];snprintf(tag,sizeof(tag),"affine-%03u",mode);run(tag);
    }
    reset();
    for(U y=0;y<512;++y) {
        GpuRow r={COPY32,256,512,0,0,(y+100u)<<16,0};
        check(fx_transform(&f,0,y+32,r,full,511u<<16,U(-65536)),"rotate");
    }
    run("rotate90");
    reset();
    for(U y=0;y<500;++y){
        int delta=int(y%61)-30;
        check(fx_row(&f,0,y+24,{COPY32,36,942,0,y*W+U(32+delta),0,65536u,0}),"shift");
    }
    run("shear-wave");
    reset(); vector<U> offsets(W);
    for(U y=0;y<H;y++) {
        for(U x=0;x<W;x++)offsets[x]=((y+((x^y)&7u))%H)*W+(x+(y%27u))%W;
        check(fx_displace(&f,0,y,{COPY32,0,W},full,offsets.data()),"remap");
    }
    run("ripple");
    reset(); check(fx_sprite(&f,0,22,31,{W*2,980,503,W},COPY32,0,0),"shake");
    run("shake-and-pan");
    for(U col:{0u,0xffffffffu}){
        reset();
        for(U y=0;y<H;y++)check(fx_solid(&f,0,y,0,W,FX_FADE_PAIR,col,col,y%256),"fade");
        run(col?"white-flash":"black-fade");
    }
    reset();
    check(fx_sprite(&f,0,0,0,full,LERP,192,0),"scene");
    check(fx_sprite(&f,1,200,11,{N,701,541,W},PAIR421,0,0),"sprite");
    run("background-character");
    prior=ref;
    copy(prior.begin(),prior.end(),pool.begin()+2*N);
    reset();
    check(fx_sprite(&f,0,5,6,{2*N,1000,568,W},LERP,103,0),"trail");
    check(fx_sprite(&f,1,11,10,{2*N,1000,555,W},LERP,43,0),"trail");
    run("two-frozen-trails");
    // All layers and intermediate prefixes, so a later layer cannot hide errors.
    reset();
    for(U k=0;k<12;k++){
        U modes[]={LERP|USE_ALPHA,ADD|USE_ALPHA,PAIR421,TINT,CURVE,FX_ADD_FULL};
        U w=k<3?701:135,h=k<3?420:89;
        check(fx_sprite(&f,k,11+21*k,25+24*k,{N+k*73,w,h,W},
                        modes[k%6],factors[(k+2)%6],0),"particles");
        char tag[40];snprintf(tag,sizeof(tag),"fog-rain-sparks-prefix-%02u",k+1);run(tag);
    }
    // Real 419210 with different phase on each row and no weight.
    reset();
    for(U y=0;y<H;y++) check(fx_row(&f,0,y,{FX_ADD_FULL,0,W,0,y*W,4096u,63210u,0}),"light");
    check(fx_sprite(&f,1,123,42,{N,630,498,W},ADD|USE_ALPHA,231,0),"glow");
    check(fx_sprite(&f,2,200,100,{0,720,337,W},FX_MASK_RGB,0,0x00e8ffff),"flash");
    run("slash-spark-explosion");

    reset();
    for(U y=0;y<H;++y){
        GpuRow r={FX_FILTER_PAIR,0,W,0,0,(100u<<16)+391u,42577u,0};
        check(fx_transform(&f,0,y,r,full,(60u<<16)+y*44911u,0),"zoom");
    }
    run("zoom-filtered-pairs");

    reset();
    static T11Draw draw;
    vector<U> borrowed(2*W);
    for(U &val:borrowed) val=rnd();
    draw.rows[37]={{FX_FILTER_PAIR,31,713,93,0,713u<<16,U(-65536),0},
        (uint8_t*)borrowed.data(),(uint8_t*)(borrowed.data()+W),W};
    draw.rows[38]={{ADD|USE_ALPHA,0,1024,128,0,0,65536u,0},
        (uint8_t*)borrowed.data(),nullptr,W};
    draw.pixels=713+W;draw.touched=2;
    U old=borrowed[0];
    check(fx_import_draw(&f,&draw),"T11 import");
    borrowed[0]^=0xffu;
    check(pool[b.row[0][37].base]==old && pool[b.row[0][38].base]==old,"snapshot");
    run("T11-row-snapshot");
    reset();++draw.pixels;
    check(!fx_import_draw(&f,&draw) && !fx_seal(&f),"partial import");
    reset();draw.pixels--;draw.rows[37].n=714;
    check(!fx_import_draw(&f,&draw) && !fx_seal(&f),"filter neighbor");
    reset();
    uint8_t mask[256];
    for(U i=0;i<256;++i)mask[i]=uint8_t(i);
    for(U i=0;i<256;++i)
        check(fx_import_mask(&f,0,i,22,0x00ff8001u,mask,256),"mask bytes");
    run("417AA6-coverage-0-255");
    reset();
    check(fx_import_add(&f,0,0,0,W*4,true,false,0x11223344f1e2d3c4ull,
                        nullptr,0,0,0),"solid add");
    check(fx_import_add(&f,0,1,0,W*4,false,false,0,(uint8_t*)borrowed.data(),W,0,0),"linear add");
    check(fx_import_add(&f,0,2,0,W*4,false,true,0,(uint8_t*)borrowed.data(),W,
                        (W-1u)<<16,U(-65536)),"page add");
    run("419210-import-three");
    reset();
    check(!fx_import_add(&f,0,0,0,68,true,false,0,nullptr,0,0,0) && !fx_seal(&f),"group tail");
    reset();
    for(U i=0;i<4;i++)pool[i]=0xf9ffffff;
    check(fx_row(&f,0,0,{FX_FILTER_PAIR,0,3,0,0,0,0,2}),"alpha 247");
    run("422EC0-pair-tail");
    check((ref[0]>>24)==251 && (ref[1]>>24)==251,"pair special");
    check(passes==54,"case count");
    printf("PASS cases=%u bytes=%llu bad_bytes=0\n",passes,bytes);
}
