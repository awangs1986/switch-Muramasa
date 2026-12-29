/* T13 maps only live worker stacks and proven single allocations.
 * Slot pointers never survive a lifted function or cross a thread. */
typedef struct { uint32_t start, bytes; uint8_t *base; } T13Span;
enum { T13_STACK=1, T13_MAT=2, T13_EDGE=4, T13_NSS=8, T13_VERIFY=16 };
extern unsigned b04_t13_mode;
T13Span b04_t13_stack(unsigned tid);
T13Span b04_t13_matrix(uint32_t va);
void b04_t13_observe(uint32_t va, unsigned width, uint8_t *p);
int b04_t13_edge(uint32_t *bp);
void b04_t13_edge_end(uint32_t bp);
void b04_t13_report(void);
uint8_t *b04_t13_generic(uint32_t va, unsigned width);
void b04_t13_init(void);
static B04_ALWAYS_INLINE uint8_t *b04_t13_ptr(T13Span s,uint32_t va,unsigned width)
{
    uint32_t off=va-s.start;
    if (s.base && off<s.bytes && width<=s.bytes-off && !b04_mem_bookkeeping) {
        if (!(b04_t13_mode&T13_VERIFY)) return s.base+off;
        b04_t13_observe(va,width,s.base+off);
    }
    return b04_t13_generic(va,width);
}
uint32_t b04_t13_to_zero(uint32_t va);
