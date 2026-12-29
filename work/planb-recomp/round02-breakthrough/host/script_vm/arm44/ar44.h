#ifndef B04_AR44_H
#define B04_AR44_H
#include <stddef.h>
#include <stdint.h>
/* All spans borrow immutable backing storage for the lifetime of this instance. */
typedef struct {const uint8_t *p; uint32_t n;} ArSpan;
enum { AR_NULL, AR_INT, AR_STR, AR_OBJ };
typedef struct { uint32_t type; int64_t i; ArSpan s; } ArValue;
enum { AR_HALT, AR_CONST, AR_STRING, AR_LOAD, AR_STORE, AR_DROP, AR_NEG, AR_NOT, AR_BOOL,
 AR_ADD, AR_SUB, AR_MUL, AR_DIV, AR_MOD, AR_EQ, AR_NE, AR_LT, AR_LE, AR_GT, AR_GE,
 AR_JMP, AR_JZ, AR_CALL, AR_FUNC, AR_RET, AR_LOCAL, AR_SETLOCAL, AR_MARK };
typedef struct {uint32_t op,a,b,src;} ArInst;
typedef struct {const uint8_t *code,*pool;uint32_t count,bytes,len,encoding;} ArProgram;
enum { AR_DONE, AR_SLICE, AR_PENDING, AR_FAULT, AR_REFUSED, AR_UNKNOWN, AR_STALE };
enum { AR_GET=1, AR_SET, AR_INVOKE, AR_MARKER };
typedef struct {uint64_t instance,generation,seq; uint32_t owner,kind,src,argc; ArSpan name; const ArValue *args;} ArRequest;
/* callback returns AR_DONE (immediate), AR_PENDING, AR_REFUSED (no effect) or AR_UNKNOWN */
typedef int (*ArHost)(void *,const ArRequest *,ArValue *);
#define AR_STACK 256
#define AR_FRAMES 32
#define AR_LOCALS 32
typedef struct {uint32_t ret,base; ArValue locals[AR_LOCALS];} ArFrame;
typedef struct {ArProgram prog; ArHost host; void *ctx; uint64_t instance,generation,seq,steps;
 uint32_t owner,pc,sp,depth,status,busy,pending_kind,pending_argc,fault_src;
 ArValue stack[AR_STACK];ArFrame frames[AR_FRAMES+1];} ArVm;
int ar_open(ArProgram *,const void *,size_t,const uint8_t source_sha[32],uint32_t encoding);
ArInst ar_fetch(const ArProgram *,uint32_t pc);
ArSpan ar_span(const ArProgram *,uint32_t offset);
int ar_init(ArVm *,const ArProgram *,ArHost,void *,uint64_t instance,uint64_t generation,uint32_t owner);
int ar_run(ArVm *,uint32_t owner,uint32_t budget);
int ar_ack(ArVm *,uint32_t owner,uint64_t instance,uint64_t generation,uint64_t seq,int outcome,ArValue value);
#endif
