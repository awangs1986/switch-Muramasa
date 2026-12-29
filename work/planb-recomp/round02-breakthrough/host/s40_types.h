#ifndef B04_S40_TYPES_H
#define B04_S40_TYPES_H
#include <stdint.h>
typedef struct { uint32_t advance, quote, toggles, calls, last, index; } S40Span;
typedef struct {
    uint32_t a,b,c,si,slot10,slot14,slot18,ret;
} S40State;
#endif
