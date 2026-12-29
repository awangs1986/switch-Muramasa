#include "ar44.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint8_t image[64+16*8+16],sha[32];
static ArProgram p;
static void row(unsigned i,unsigned op,unsigned a,unsigned b){
    uint8_t *q=image+64+i*16;
    memset(q,0,16);
    q[0]=(uint8_t)op;q[4]=(uint8_t)a;q[8]=(uint8_t)b;
}
static int open_image(void){return ar_open(&p,image,sizeof image,sha,936);}
int main(void){
    memcpy(image,"AR44",4);image[4]=1;image[8]=168;image[9]=3;
    image[12]=20;image[16]=8;image[20]=16;
    uint8_t *pool=image+64+8*16;
    pool[0]=8;memcpy(pool+4,"WaitKey!",8);
    row(0,AR_CONST,1,0);row(1,AR_JZ,4,0);row(2,AR_CALL,0,0);
    row(3,AR_DROP,0,0);row(4,AR_FUNC,6,0);row(5,AR_DROP,0,0);
    row(6,AR_CONST,0,0);row(7,AR_RET,0,0);
    assert(open_image()==AR_REFUSED); /* falls through to a function */
    row(5,AR_HALT,0,0);assert(open_image()==AR_REFUSED); /* dirty halt */
    row(4,AR_JMP,5,0);assert(open_image()==AR_DONE);
    row(1,AR_JZ,3,0);assert(open_image()==AR_REFUSED);
    row(1,AR_JZ,4,0);row(2,AR_CALL,12,0);assert(open_image()==AR_REFUSED);
    row(2,AR_STRING,12,0);assert(open_image()==AR_DONE);
    row(2,AR_STRING,13,0);assert(open_image()==AR_REFUSED);
    row(2,AR_CALL,0,0);pool[0]=16;assert(open_image()==AR_REFUSED);
    pool[0]=8;row(2,AR_CALL,0,33);assert(open_image()==AR_REFUSED);
    row(2,AR_FUNC,6,0);assert(open_image()==AR_DONE);
    row(6,AR_RET,0,0);assert(open_image()==AR_REFUSED);
    row(6,AR_CONST,0,0);row(4,AR_JMP,8,0);assert(open_image()==AR_REFUSED);
    row(4,AR_JMP,5,0);image[16]=255;assert(open_image()==AR_REFUSED && p.code==NULL);
    puts("ar_pack checks passed");
}
