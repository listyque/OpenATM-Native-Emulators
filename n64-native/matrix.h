#pragma once
#include "machine.h"
/* Exact equality only. Sizes are multiples of one MIPS word. */
static __attribute__((noinline)) int same_code(const void *x,const void *y,W bytes){
    typedef W Quad __attribute__((vector_size(16)));
    const B *a=x,*b=y;
    if(word(a)!=word(b))return 0;
    Quad diff={0};
    W i=0;
    for(;i+16<=bytes;i+=16){
        Quad l,r;
        memcpy(&l,a+i,16);memcpy(&r,b+i,16);
        diff|=l^r;
    }
    if(diff[0]|diff[1]|diff[2]|diff[3])return 0;
    for(;i<bytes;i+=4)if(word(a+i)!=word(b+i))return 0;
    return 1;
}
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define BE(x) __builtin_bswap32(x##u)
#else
#define BE(x) x##u
#endif
#include "matrix-patterns.h"
#undef BE
enum { UNIT=1, PAIRS, SCALAR, COPY16, AFFINE, SCALE_ROWS, ARENA, SEGMENT, DCACHE,
       OOT_MEMSET0, DOT_VECTOR, DOT_MATRIX };
int dot_kind(W pc);
/* Relocations vary with the linker. Match all opcodes and registers, then
 * validate related immediates and RAM operands before committing writes. */
static inline int relocated(const B *p,const W *ops,W n,W mask){
    for(W i=0;i<n;i++){
        W diff=word(p+4*i)^word((const B*)(ops+i));
        if(diff>((mask>>i)&1?65535u:0u))return 0;
    }
    return 1;
}
int fast_sequence(W pc,int k);
static inline int matrix_head(W w){
    switch(w){
    case 0x3c013f80:case 0x3c014780:case 0x27bdffe8:
    case 0x27bdfff0:case 0x27bdff78:case 0xbd010000:
    case 0x8c8f0008:case 0x27bdfff8:return 1;
    }
    return (w&0xffe0ffff)==0xc4800000;
}
static inline int matrix_kind(W pc){
    W a=pc-BASE;
    if(a>RAM-4)return 0;
    const B *p=m.ram+a;
#define MATCH(name,k) if(a<=RAM-sizeof name&&same_code(p,name,sizeof name))return k
    switch(word(p)){
    case 0x3c013f80:MATCH(identity,UNIT);break;
    case 0x3c014780:MATCH(packed_pairs,PAIRS);break;
    case 0x27bdffe8:MATCH(packed_scalar,SCALAR);return dot_kind(pc);
    case 0x27bdfff0:MATCH(copy_words,COPY16);break;
    case 0x27bdff78:MATCH(affine,AFFINE);break;
    case 0xbd010000:MATCH(dcache,DCACHE);break;
    case 0x8c8f0008:MATCH(oot_memset0,OOT_MEMSET0);break;
    case 0x27bdfff8:
        MATCH(scale_rows,SCALE_ROWS);
        if(a<=RAM-sizeof arena&&relocated(p,arena,29,0x1dc3c0))return ARENA;
        if(a<=RAM-sizeof segment&&relocated(p,segment,22,0x1100))return SEGMENT;
        break;
    }
#undef MATCH
    if((word(p)&0xffe0ffff)==0xc4800000)return dot_kind(pc);
    return 0;
}
static inline W fixed16(W x){
    float f;memcpy(&f,&x,4);f*=65536.f;
    return f>=-0x1p31f&&f<0x1p31f?(I)f:INT32_MAX;
}
static inline W scaled_bits(W x){
    float f;memcpy(&f,&x,4);f*=65536.f;memcpy(&x,&f,4);return x;
}
static inline int touches(W a,W n,W b,W length){return a<b+length&&b<a+n;}
/* Accept only exact straight-through executions before the next deadline.
 * Conservatively decline aliasing, writes to the function, and MMIO. */
static inline int matrix_run(W pc,int k){
    if(k>=AFFINE)return fast_sequence(pc,k);
    const W cost[]={0,59,223,348,139};
    W cycles=cost[k],fn=pc-BASE;
    if(!k||(I)(m.event-m.count)<=(I)cycles||!(W)m.r[31]||
       (k!=COPY16&&!(m.cp[12]&(1u<<29))))return 0;
    W a=m.r[4],b=m.r[5],sp=m.r[29];
    W src=((k==PAIRS?a:b)&~0x20000000u)-BASE;
    W dst=((k==PAIRS?b:a)&~0x20000000u)-BASE;
    if(dst>RAM-64||(dst&3)||touches(dst,64,fn,256))return 0;
    if(k!=UNIT&&(src>RAM-64||(src&3)||touches(dst,64,src,64)))return 0;
    W tmp=((sp-4)&~0x20000000u)-BASE;
    if(k==SCALAR&&(tmp>RAM-4||(tmp&3)||touches(tmp,4,fn,256)||
        touches(tmp,4,dst,64)||touches(tmp,4,src,64)))return 0;
    B *d=m.ram+dst;
    if(k==UNIT){
        memset(d,0,64);
        for(int i=0;i<4;i++)put(d+20*i,0x3f800000);
        m.f[0]=m.r[1]=0x3f800000;m.f[2]=0;
        m.r[2]=4;m.r[3]=sx(a+64);
        for(W i=4;i<=7;i++)m.r[i]=i-3;
    }else if(k==COPY16){
        memcpy(d,m.ram+src,64);
        m.r[1]=0;m.r[6]=16;m.r[7]=sx(a+64);m.r[8]=sx(b+64);
        m.r[14]=sx(word(d+60));m.r[29]=sx(sp);
    }else{
        W even=0,odd=0;
        for(W i=0;i<32;i+=4){
            even=fixed16(word(m.ram+src+i*2));odd=fixed16(word(m.ram+src+i*2+4));
            put(d+i,(even&0xffff0000u)|(odd>>16));
            put(d+32+i,(even<<16)|(odd&65535));
        }
        if(k==SCALAR){
            put(m.ram+tmp,odd);changed(tmp,4);
            m.r[1]=0;m.r[6]=16;m.r[7]=sx(a+32);m.r[8]=sx(a+64);m.r[9]=sx(b+64);
            m.r[10]=m.r[24]=sx(sp-4);m.r[11]=sx((int16_t)odd);
            m.r[15]=sx(odd);m.r[25]=sx((I)odd>>16);m.r[29]=sx(sp);
            m.f[4]=word(m.ram+src+60);m.f[6]=0x47800000;
            m.f[8]=scaled_bits(m.f[4]);m.f[10]=odd;
        }else{
            m.r[1]=m.f[0]=0x47800000;m.r[2]=sx(b+32);m.r[3]=sx(b+64);
            m.r[4]=2;m.r[5]=sx(even);m.r[6]=4;m.r[7]=m.r[8]=sx(a+64);
            m.r[9]=sx(odd);m.r[10]=sx(0xffff0000);m.r[11]=2;m.r[12]=4;
            m.r[13]=sx(word(d+60));m.r[14]=sx(word(d+28));
            m.r[15]=m.r[25]=sx(even<<16);m.r[24]=odd&65535;
            m.f[12]=odd;m.f[14]=even;m.f[16]=scaled_bits(word(m.ram+src+60));
            m.f[18]=word(m.ram+src+56);
        }
    }
    changed(dst,64);m.pc=(W)m.r[31];m.count+=cycles;return 1;
}
static inline int matrix_fold(W pc){return matrix_run(pc,matrix_kind(pc));}
