#pragma once
#include "machine.h"
#include "matrix.h"
/* Exact inner loops for the verified USA cartridge. Limit each run to
 * whole iterations before the next interrupt. Each kernel writes back all
 * live and scratch registers, including the last branch's delay slot. */
static inline W physical(U p){return (W)p&0x1fffffff;}
static inline W capacity(W cycles,W remaining){
    if(due(m.event))return 0;
    W room=(m.event-m.count-1)/cycles;
    if((I)remaining<=0)return 0;
    return room<remaining?room:remaining;
}
/* CACHE is a no-op in this coherent memory model. SLTU compares the
 * pointer before the delay-slot increment. Only fold KSEG ranges where
 * all increments preserve the sign-extended representation. */
static inline int cache_lines(W pc){
    W p=m.r[8],last=m.r[9];
    if((p>>30)!=2||(last>>30)!=2||sx(p)!=m.r[8]||sx(last)!=m.r[9])return 0;
    W taken=p<last?(last-p+15)/16:0;
    W n=capacity(4,taken+1);
    if(!n)return 0;
    m.r[1]=n<=taken;
    m.r[8]=sx(p+16*n);
    m.count+=4*n;
    m.pc=n<=taken?pc:pc+16;
    return 1;
}
static inline int texture_row(void){
    W pos=m.r[9],src=physical(m.r[18]),dst=physical(m.r[13]);
    if(pos>=320||src>RAM-4096||dst>RAM-320||dirty[0x313]||dirty[0x314])return 0;
    W n=capacity(15,320-pos);
    if(!n)return 0;
    W u=m.r[8],v=m.r[7],index=0;
    for(W i=0;i<n;i++){
        index=((v>>16)&4032)|(((u>>22)&63)^63);
        m.ram[dst+pos+i]=m.ram[src+index];
        u+=(W)m.r[6];v+=(W)m.r[4];
    }
    changed(dst+pos,n);
    pos+=n;
    m.r[2]=pos<320;m.r[3]=sx((W)m.r[13]+pos-1);m.r[5]=index;
    m.r[7]=sx(v);m.r[8]=sx(u);m.r[9]=pos;
    m.count+=15*n;m.pc=pos<320?0x800313d0:0x8003140c;
    return 1;
}
static inline int stereo_ramp(void){
    W dst=physical(m.r[4]),n=capacity(11,m.r[5]);
    /* 824dc is a PCM buffer on the same page. The dispatch guard checks
     * the complete 44-byte loop before entry, even on a dirty page. */
    if(!n||n>(RAM/8)||dst>RAM-8*n||dst<0x824b4)return 0;
    W l=m.r[13],r=m.r[15],last=0;
    for(W i=0;i<n;i++){
        B *p=m.ram+dst+8*i;
        put(p,word(p)+l);last=word(p+4)+r;put(p+4,last);
        l-=(W)m.r[10];r-=(W)m.r[11];
    }
    changed(dst,n*8);
    m.r[4]=sx((W)m.r[4]+n*8);m.r[5]=(W)m.r[5]-n;m.r[8]=sx(last);
    m.r[13]=sx(l);m.r[15]=sx(r);m.count+=11*n;
    m.pc=m.r[5]?0x80082488:0x800824b4;
    return 1;
}
static inline int pcm_convert(void){
    W src=physical(m.r[4]),dst=physical(m.r[5]),n=capacity(13,m.r[6]);
    if(!n||n>RAM/4||src>RAM-4*n||dst>RAM-2*n||dirty[0x81a])return 0;
    W cycles=n*11;
    I v=0,t=0;
    for(W i=0;i<n;i++){
        v=(I)word(m.ram+src+4*i)>>3;
        t=v+32767;
        if(v>32768){v=32767;cycles++;}
        if(t<=0){v=-32768;m.r[1]=sx((W)v);cycles+=2;}
        B *p=m.ram+dst+2*i;
        p[0]=(W)v>>8;p[1]=v;
    }
    changed(dst,2*n);
    m.r[4]=sx((W)m.r[4]+4*n);m.r[5]=sx((W)m.r[5]+2*n);
    m.r[6]=(W)m.r[6]-n;m.r[8]=sx((W)v);m.r[9]=sx((W)t);
    m.count+=cycles;m.pc=m.r[6]?0x80081a30:0x80081a68;
    return 1;
}
static inline int mix_voice(int stereo){
    W dst=physical(m.r[5]),wave=physical(m.r[2]);
    W cycles=stereo?23:21,n=capacity(cycles,m.r[8]);
    if(!n||n>RAM/8||dst>RAM-8*n||wave>RAM-64||dirty[stereo?0x822:0x823])return 0;
    W phase=m.r[6],left=0,right=0,i=0;
    U bucket=0;
    S a=0,b=0;
    W sample=m.r[10];
    do{
        B *p=m.ram+dst+8*i;
        a=(S)(I)sample*(I)m.r[12];
        b=stereo?(S)(I)sample*(I)m.r[13]:a;
        phase+=(W)m.r[7];
        bucket=sx((I)phase>>12)&m.r[24];
        left=word(p)+(W)(a>>32);right=word(p+4)+(W)(b>>32);
        if(stereo)put(p,left);
        B *q=m.ram+wave+((phase>>10)&62);
        sample=((W)q[0]<<24)|((W)q[1]<<16);
        if(!stereo)put(p,left);
        put(p+4,right);
        i++;
        if(i==(W)m.r[8])break;
    }while(bucket==m.r[25]&&i<n);
    changed(dst,i*8);
    m.r[1]=sx((W)m.r[2]+((phase>>10)&62));m.r[5]=sx((W)m.r[5]+8*i);
    m.r[6]=sx(phase);m.r[8]=(W)m.r[8]-i;m.r[9]=sx((I)phase>>12);
    m.r[10]=sx(sample);m.r[11]=bucket;m.r[14]=sx(left);m.r[15]=sx(right);
    m.r[17]=a>>32;if(stereo)m.r[23]=b>>32;
    m.lo=sx(b);m.hi=b>>32;
    m.count+=cycles*i;
    if(!m.r[8]){
        m.pc=stereo?0x80082288:0x800823fc;m.count-=2;
    }else{
        m.pc=bucket==m.r[25]?(stereo?0x80082224:0x800823a0):(stereo?0x80082280:0x800823f4);
        m.r[25]=bucket;
    }
    return 1;
}

static inline W half_at(const B *p){return ((W)p[0]<<8)|p[1];}
static inline void store_half(B *p,W v){p[0]=v>>8;p[1]=v;}
/* The game truncates EACH fixed point product before adding. A fused
 * dot product would move vertices by up to two units. */
static inline int model_xyz(void){
    W n=capacity(90,m.r[23]),src=physical(m.r[16]),dst=physical(m.r[17]);
    if(!n||n>RAM/8||src>RAM-n*8||dst>RAM-n*6||dst<0x75470||
       (dst&1)||dirty[0x753]||dirty[0x754])return 0;
    I x=0,y=0,z=0;
    W sum=0;
    for(W i=0;i<n;i++){
        const B *p=m.ram+src+8*i;
        B *q=m.ram+dst+6*i;
        x=(int16_t)half_at(p);y=(int16_t)half_at(p+2);z=(int16_t)half_at(p+4);
        for(W row=0;row<3;row++){
            W r=8+row*3;
            W a=((S)(I)m.r[r]*x)>>16;
            W b=((S)(I)m.r[r+1]*y)>>16;
            W c=((S)(I)m.r[row==2?24:r+2]*z)>>16;
            sum=a+b+c+(W)m.r[row?row+1:25];
            store_half(q+row*2,sum);
        }
    }
    changed(dst,n*6);
    S last=(S)(I)m.r[24]*z;
    m.lo=sx(last);m.hi=last>>32;
    m.r[1]=sx((W)m.hi<<16);m.r[28]=(W)last>>16;
    m.r[4]=sx(sum);m.r[5]=sx(((S)(I)m.r[15]*y)>>16);m.r[6]=sx(last>>16);
    m.r[19]=x;m.r[20]=y;m.r[21]=z;
    m.r[16]=sx((W)m.r[16]+8*n);m.r[17]=sx((W)m.r[17]+6*n);
    m.r[23]=(W)m.r[23]-n;m.count+=90*n;
    m.pc=m.r[23]?0x80075308:0x80075470;
    return 1;
}

/* Gather four packed xyz records and emit N64 vertices in source order.
 * The top bit of the first index mirrors the U coordinate. */
static inline int model_quads(void){
    W n=capacity(73,m.r[6]),src=physical(m.r[5]),dst=physical(m.r[17]);
    W base=physical(m.r[4]);
    if(!n||n>RAM/64||src>RAM-8*n||dst>RAM-64*n||dst<0x7570c||(dst&3)||
       base<32768||base>RAM-32768-6||dirty[0x755]||dirty[0x756]||dirty[0x757])return 0;
    W u=0,v=0,i1=0,i2=0,i3=0,xy=0,zh=0,cycles=0;
    for(W i=0;i<n;i++){
        const B *p=m.ram+src+8*i;
        W first=half_at(p);
        i1=(int16_t)half_at(p+2);i2=(int16_t)half_at(p+4);i3=(int16_t)half_at(p+6);
        W indices[]={first&32767,i1,i2,i3};
        u=first&32768?960:0;v=960-u;
        cycles+=u?73:71;
        for(W j=0;j<4;j++){
            const B *point=m.ram+(base+indices[j]);
            B *out=m.ram+dst+i*64+j*16;
            xy=word(point);zh=half_at(point+4)<<16;
            put(out,xy);put(out+4,zh);
            put(out+8,((j==1||j==2?v:u)<<16)|(j>=2?960u:0));
            put(out+12,m.r[7]);
        }
    }
    changed(dst,64*n);
    m.r[1]=u?32768:0;m.r[2]=(u<<16)|960;m.r[3]=u<<16;
    m.r[8]=u;m.r[9]=0;m.r[10]=v;m.r[11]=960;
    m.r[12]=sx(xy);m.r[13]=xy&65535;m.r[14]=sx(zh);
    m.r[15]=sx((W)m.r[4]+i1);m.r[24]=sx((W)m.r[4]+i2);m.r[25]=sx((W)m.r[4]+i3);
    m.r[5]=sx((W)m.r[5]+8*n);m.r[17]=sx((W)m.r[17]+64*n);
    m.r[6]=(W)m.r[6]-n;m.count+=cycles;
    m.pc=m.r[6]?0x800755d8:0x8007570c;
    return 1;
}
