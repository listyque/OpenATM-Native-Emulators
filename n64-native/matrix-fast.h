/* Shared straight-line and leaf substitutions for both translators. */
#pragma once
#include "cpu.h"
#include "matrix.h"
static float load_float(const B *src){
    W w=word(src);float v;memcpy(&v,&w,4);return v;
}
static void store_float(B *dst,float v){
    W w;memcpy(&w,&v,4);put(dst,w);
}
static W direct(W v){return (v&~0x20000000u)-BASE;}
#include "matrix-dot.h"
static W reloc(const B *p,W hi,W lo){
    return (word(p+hi*4)<<16)+(int16_t)word(p+lo*4);
}
int fast_sequence(W pc,int k){
    if(k==DOT_MATRIX||k==DOT_VECTOR)return run_dot(pc,k==DOT_MATRIX);
    W fn=pc-BASE,sp=m.r[29],a=m.r[4],b=m.r[5],c=m.r[6];
    const B *p=m.ram+fn;
    I room=(I)(m.event-m.count);
    if(k==DCACHE){
        W x=m.r[8],last=m.r[9];
        if(room<=4||(x>>30)!=2||(last>>30)!=2||sx(x)!=m.r[8]||sx(last)!=m.r[9])return 0;
        W taken=x<last?(last-x+15)/16:0,limit=(room-1)/4,n=taken+1;
        if(n>limit)n=limit;
        m.r[1]=n<=taken;m.r[8]=sx(x+16*n);m.count+=4*n;
        m.pc=n<=taken?pc:pc+16;
        return 1;
    }
    if(k==OOT_MEMSET0){
        W pa0=direct(a),v0=(W)m.r[2];
        if(room<=5||pa0>RAM-12||(pa0&3))return 0;
        W t7=word(m.ram+pa0+8),t8=t7+b,v1=v0+1;
        if(v1<v0)return 0;
        W taken=v1<t8?t8-v1:0;
        W limit=(W)(room-1)/6;
        if(!limit&&taken)return 0;
        W writes=taken;
        int done=1;
        if(writes>=limit){writes=limit;done=0;}
        W pv=direct(v1);
        if(writes){
            if(pv>RAM-writes||touches(pv,writes,pa0+8,4)||touches(pv,writes,fn,24))return 0;
            memset(m.ram+pv,0,writes);changed(pv,writes);
        }
        m.r[1]=done?0:1;m.r[2]=sx(v0+(done?taken+1:writes));
        m.r[15]=sx(t7);m.r[24]=sx(t8);
        m.count+=done?6*taken+5:6*writes;
        m.pc=done?pc+24:pc;
        return 1;
    }
    if(!(W)m.r[31])return 0;
    if(k==SEGMENT||k==ARENA){
        W t=direct(sp-8);
        if(t>RAM-8||(t&3)||touches(t,8,fn,sizeof arena))return 0;
        if(k==SEGMENT){
            W index=a>>24,low=a&0xffffff,base=direct(reloc(p,8,12)+4*index);
            if(room<=20||base>RAM-4||(base&3)||touches(t,8,base,4))return 0;
            W addr=word(m.ram+base);
            put(m.ram+t,low);put(m.ram+t+4,index);changed(t,8);
            m.r[1]=sx(BASE);m.r[8]=sx(addr);
            m.r[2]=m.r[10]=sx((addr+low)|BASE);m.r[9]=m.r[15]=low;
            m.r[14]=m.r[24]=index;m.r[25]=index*4;m.count+=20;
        }else{
            W top=reloc(p,6,7),pos=direct(top),bound=direct(reloc(p,8,9));
            if(room<=27||pos>RAM-4||bound>RAM-4||((pos|bound)&3)||
               touches(t,8,pos,4)||touches(t,8,bound,4)||touches(pos,4,fn,sizeof arena)||
               top!=reloc(p,14,15)||top!=reloc(p,16,18)||top!=reloc(p,19,20))return 0;
            W old=word(m.ram+pos),floor=word(m.ram+bound),size=(a+7)&~7u,v=old-size;
            if(sx(v)<sx(floor))return 0;
            put(m.ram+pos,v);changed(pos,4);put(m.ram+t+4,v);changed(t+4,4);
            m.r[1]=sx(word(p+64)<<16);m.r[4]=m.r[14]=sx(size);
            m.r[15]=m.r[8]=sx(old);m.r[25]=sx(floor);
            m.r[2]=m.r[24]=m.r[9]=m.r[10]=sx(v);m.count+=27;
        }
        m.r[29]=sx(sp);m.pc=(W)m.r[31];return 1;
    }
    W x=direct(b),y=direct(c);
    if(!(m.cp[12]&(1u<<29))||x>RAM-64||((x|y)&3))return 0;
    const B *l=m.ram+x;
    if(k==SCALE_ROWS){
        W z=direct(a);
        if(room<=145||z>RAM-64||(z&3)||y>RAM-12||touches(z,64,fn,sizeof scale_rows)||
           touches(z,64,y,12)||(x!=z&&touches(z,64,x,64)))return 0;
        B *d=m.ram+z;
        m.f[16]=word(l+28);m.f[6]=word(l+44);m.f[10]=word(l+60);m.f[4]=word(m.ram+y+8);
        for(W row=0;row<48;row+=16){
            float scale=load_float(m.ram+y+row/4);
            for(W j=0;j<16;j+=4)store_float(d+row+j,scale*load_float(l+row+j));
        }
        if(x!=z)memcpy(d+48,l+48,16);
        changed(z,64);
        m.f[8]=word(d+44);m.f[18]=word(d+28);
        m.r[1]=0;m.r[7]=4;m.r[8]=m.r[10]=m.r[12]=m.r[14]=m.r[24]=12;
        m.r[9]=m.r[11]=m.r[15]=sx(a+12);m.r[13]=m.r[25]=sx(b+12);
        m.r[29]=sx(sp);m.count+=145;m.pc=(W)m.r[31];return 1;
    }
    /* Stop before JAL. Its target is deliberately outside the pattern.
     * Preserve the caller's stack holes and all FP scratch results. */
    W t=direct(sp-136);
    if(k!=AFFINE||room<=196||y>RAM-64||t>RAM-148||(t&7)||
       touches(t,148,fn,sizeof affine)||touches(t,148,x,64)||touches(t,148,y,64))return 0;
    const B *r=m.ram+y;
    B *d=m.ram+t+72;
    for(W i=0;i<4;i++)wd(sp-120+i*8,pair(20+i*2));
    ww(sp-84,m.r[31]);ww(sp,a);ww(sp+4,b);ww(sp+8,c);
    for(W i=0;i<64;i+=16){
        float u=load_float(l+i),v=load_float(l+i+4),w=load_float(l+i+8);
        for(W j=0;j<12;j+=4){
            float sum=u*load_float(r+j)+v*load_float(r+16+j);
            float last=w*load_float(r+32+j);
            float value=sum+last;
            if(i==48){
                if(j==8){sf(8,value);sf(10,last);}
                value=load_float(r+48+j)+value;
            }
            store_float(d+i+j,value);
        }
        put(d+i+12,i==48?0x3f800000:0);
    }
    changed(t+72,64);
    m.f[4]=m.r[1]=0x3f800000;m.f[6]=m.f[26]=0;
    m.f[16]=word(d+56);m.f[18]=word(r+56);
    m.f[20]=word(l+48);m.f[22]=word(l+52);m.f[24]=word(l+56);
    m.r[4]=sx(a);m.r[8]=m.r[14]=m.r[24]=sx(c);
    m.r[9]=m.r[10]=m.r[11]=m.r[12]=m.r[13]=m.r[15]=m.r[25]=sx(sp-64);
    m.r[29]=sx(sp-136);m.count+=196;m.pc=pc+sizeof affine;
    return 1;
}
