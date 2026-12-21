#pragma once
#define NEAD_BUS_H 1
#include "machine.h"
// The N64 CPU, DMA and renderer all share big-endian RDRAM. No whole-RAM
// conversion or persistent mirror. Keep code invalidation on all writes.
static inline uint16_t bus_get16(W a){
    uint16_t x;memcpy(&x,m.ram+(a&(RAM-2)),2);return __builtin_bswap16(x);
}
static inline void bus_put16(W a,uint16_t x){
    a&=RAM-2;x=__builtin_bswap16(x);memcpy(m.ram+a,&x,2);nead_changed(a,2);
}
static inline W bus_get32(const void *p){return word(p);}
static inline void bus_load16(uint16_t *d,W a,size_t n){
    for(size_t i=0;i<n;i++)d[i]=bus_get16(a+i*2);
}
static inline void bus_store16(const uint16_t *s,W a,size_t n){
    for(size_t i=0;i<n;i++)bus_put16(a+i*2,s[i]);
}
static inline void bus_store32(const W *s,W a,size_t n){
    for(size_t i=0;i<n;i++){W p=(a+i*4)&(RAM-4);put(m.ram+p,s[i]);nead_changed(p,4);}
}
static inline void bus_load(B *d,const B *s){
    W x=word(s),y=word(s+4);memcpy(d,&x,4);memcpy(d+4,&y,4);
}
static inline void bus_save(B *d,const B *s){bus_load(d,s);nead_changed(d-m.ram,8);}
