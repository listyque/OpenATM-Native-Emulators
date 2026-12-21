#pragma once
#include "machine.h"

static inline U pair(unsigned x){return ((U)m.f[x|1]<<32)|m.f[x&30];}
static inline void setpair(unsigned x,U v){m.f[x|1]=v>>32;m.f[x&30]=v;}
static inline float fs(unsigned x){float v;memcpy(&v,&m.f[x],4);return v;}
static inline double fd(unsigned x){double v;U b=pair(x);memcpy(&v,&b,8);return v;}
static inline void sf(unsigned x,float v){memcpy(&m.f[x],&v,4);}
static inline void sd(unsigned x,double v){U b;memcpy(&b,&v,8);setpair(x,b);}
static inline __attribute__((always_inline)) void fp_op(W pc,W op){
    unsigned fmt=(op>>21)&31,t=op>>16&31,s=op>>11&31,d=op>>6&31,f=op&63;
    if(fmt==16){
        float x=fs(s),y=fs(t);
        switch(f){
        case 0:sf(d,x+y);return;
        case 1:sf(d,x-y);return;
        case 2:sf(d,x*y);return;
        case 3:sf(d,x/y);return;
        case 4:sf(d,sqrtf(x));return;
        case 5:sf(d,fabsf(x));return;
        case 7:sf(d,-x);return;
        case 13:{
            // A single integer magnitude test covers both NaNs and
            // overflows. -2^31 itself is a valid result.
            W bits=m.f[s];
            m.f[d]=(bits<<1)<0x9e000000u||bits==0xcf000000u?(I)x:INT32_MAX;
            return;
        }
        }
    }
    if(fmt==20&&f==32){sf(d,(float)(I)m.f[s]);return;}
    double a=fmt==16?fs(s):fmt==17?fd(s):fmt==20?(double)(I)m.f[s]:(double)(S)pair(s);
    double b=fmt==16?fs(t):fd(t),v;
    switch(f){
    case 0:v=a+b;break;
    case 1:v=a-b;break;
    case 2:v=a*b;break;
    case 3:v=a/b;break;
    case 4:v=sqrt(a);break;
    case 5:v=fabs(a);break;
    case 6:if(fmt==16)m.f[d]=m.f[s];else setpair(d,pair(s));return;
    case 7:v=-a;break;
    case 8:case 9:case 10:case 11:case 12:case 13:case 14:case 15:case 36:case 37:{
        unsigned mode=(f<16?f:m.fcsr)&3;
        v=mode==0?nearbyint(a):mode==1?trunc(a):mode==2?ceil(a):floor(a);
        if(f<12||f==37)setpair(d,v>=-0x1p63&&v<0x1p63?(S)v:INT64_MAX);
        else m.f[d]=v>=-0x1p31&&v<0x1p31?(I)v:INT32_MAX;
        return;
    }
    case 32:sf(d,a);return;
    case 33:sd(d,a);return;
    default:
        if(f<48)die(pc,op,"FPU");
        v=((f&4)&&a<b)||((f&2)&&a==b)||((f&1)&&(isnan(a)||isnan(b)));
        m.fcsr=(m.fcsr&~(1u<<23))|((W)v<<23);return;
    }
    if(fmt==16)sf(d,v);else sd(d,v);
}
static inline void branch(int pass,int likely,W dest){
    if(pass)m.delay=dest;
    else if(likely)m.pc+=4;
    else m.delay=m.pc+4;
}
/* One instruction, also specialized by the offline compiler for constant
 * opcodes. The caller advances pc and resolves the preceding delay slot. */
static inline __attribute__((always_inline)) void step(W pc,W op){
    W s=op>>21&31,t=op>>16&31,d=op>>11&31,k=op>>6&31,f=op&63;
    U a=s?m.r[s]:0,b=t?m.r[t]:0,v;
    W x=a,y=b,u=op&65535,addr=x+(int16_t)u,dest=pc+4+4u*(int16_t)u;
    W sh=(addr&3)*8;
    if(((op>>26)==17||(op>>26)==49||(op>>26)==53||(op>>26)==57||(op>>26)==61)
       &&!(m.cp[12]&(1<<29))){
        m.cp[13]=(m.cp[13]&0xff00)|0x1000002c;
        m.cp[14]=pc;m.cp[12]|=2;m.pc=BASE+0x180;return;
    }
    switch(op>>26){
    case 0:
        switch(f){
        case 0:v=sx(y<<k);break;
        case 2:v=sx(y>>k);break;
        case 3:v=sx((I)y>>k);break;
        case 4:v=sx(y<<(x&31));break;
        case 6:v=sx(y>>(x&31));break;
        case 7:v=sx((I)y>>(x&31));break;
        case 8:m.delay=x;return;
        case 9:m.delay=x;v=sx(pc+8);break;
        case 13:die(pc,op,"break");
        case 15:return;
        case 16:v=m.hi;break;
        case 17:m.hi=a;if(m.hi!=sx((W)m.hi)||m.lo!=sx((W)m.lo))m.wide|=1u;else m.wide&=~1u;return;
        case 18:v=m.lo;break;
        case 19:m.lo=a;if(m.hi!=sx((W)m.hi)||m.lo!=sx((W)m.lo))m.wide|=1u;else m.wide&=~1u;return;
        case 20:v=b<<(x&63);break;
        case 22:v=b>>(x&63);break;
        case 23:v=(S)b>>(x&63);break;
        case 24:case 25:
            v=f==24?(U)((S)(I)x*(I)y):(U)x*y;
            m.lo=sx(v);m.hi=sx(v>>32);m.wide&=~1u;return;
        case 26:
            if(!y){m.lo=(I)x<0?1:~0ull;m.hi=sx(x);}
            else if(x==0x80000000u&&y==~0u){m.lo=sx(x);m.hi=0;}
            else {m.lo=(I)x/(I)y;m.hi=(I)x%(I)y;}
            m.wide&=~1u;return;
        case 27:m.lo=y?sx(x/y):~0ull;m.hi=y?sx(x%y):sx(x);m.wide&=~1u;return;
        case 28:case 29:{
            U p=(U)x*y,q=(a>>32)*y,r=(U)x*(b>>32);
            U z=(p>>32)+(W)q+(W)r;
            m.lo=(z<<32)|(W)p;m.hi=(a>>32)*(b>>32)+(q>>32)+(r>>32)+(z>>32);
            if(f==28){if((S)a<0)m.hi-=b;if((S)b<0)m.hi-=a;}
            if(m.hi!=sx((W)m.hi)||m.lo!=sx((W)m.lo))m.wide|=1u;else m.wide&=~1u;
            return;
        }
        case 30:if(!b||(a==1ull<<63&&b==~0ull))die(pc,op,"ddiv");m.lo=(S)a/(S)b;m.hi=(S)a%(S)b;
            if(m.hi!=sx((W)m.hi)||m.lo!=sx((W)m.lo))m.wide|=1u;else m.wide&=~1u;return;
        case 31:if(!b)die(pc,op,"ddivu");m.lo=a/b;m.hi=a%b;
            if(m.hi!=sx((W)m.hi)||m.lo!=sx((W)m.lo))m.wide|=1u;else m.wide&=~1u;return;
        case 32:case 33:v=sx(x+y);break;
        case 34:case 35:v=sx(x-y);break;
        case 36:v=a&b;break;
        case 37:v=a|b;break;
        case 38:v=a^b;break;
        case 39:v=~(a|b);break;
        case 42:v=(S)a<(S)b;break;
        case 43:v=a<b;break;
        case 44:case 45:v=a+b;break;
        case 46:case 47:v=a-b;break;
        case 52:if(a==b)die(pc,op,"teq");return;
        case 56:v=b<<k;break;
        case 58:v=b>>k;break;
        case 59:v=(S)b>>k;break;
        case 60:v=b<<(32+k);break;
        case 62:v=b>>(32+k);break;
        case 63:v=(S)b>>(32+k);break;
        default:die(pc,op,"special");
        }
        if(d){m.r[d]=v;if(v==sx((W)v))m.wide&=~(1u<<d);else m.wide|=(1u<<d);}
        return;
    case 1:if(t&16){m.r[31]=sx(pc+8);m.wide&=~(1u<<31);}branch(((S)a<0)^(t&1),t&2,dest);return;
    case 2:case 3:if(op&(1<<26)){m.r[31]=sx(pc+8);m.wide&=~(1u<<31);}
        m.delay=((pc+4)&0xf0000000)|((op&0x3ffffff)<<2);return;
    case 4:case 20:branch(a==b,op&(1u<<30),dest);return;
    case 5:case 21:branch(a!=b,op&(1u<<30),dest);return;
    case 6:case 22:branch((S)a<=0,op&(1u<<30),dest);return;
    case 7:case 23:branch((S)a>0,op&(1u<<30),dest);return;
    case 8:case 9:v=sx(addr);break;
    case 10:v=(S)a<(int16_t)u;break;
    case 11:v=a<(U)(S)(int16_t)u;break;
    case 12:v=a&u;break;
    case 13:v=a|u;break;
    case 14:v=a^u;break;
    case 15:v=sx(u<<16);break;
    case 16:
        if(s==0){v=sx(m.cp[d]+(d==9?m.count:0));break;}
        if(s==4){
            if(d==13)y=(m.cp[13]&~0x300u)|(y&0x300);
            if(d==9)y-=m.count;
            if(d==11){
                if(m.trace)fprintf(stderr,"compare %x now %x\n",y,m.count+m.cp[9]);
                m.cp[13]&=~0x8000u;
            }
            if(d==9||d==11)m.checked_count=m.count;
            m.cp[d]=y;
            /* EPC cannot change the event deadline. Status needs an
             * immediate interrupt check only if a pending IRQ can fire.
             * Leave any earlier deadline (including a due one) intact. */
            if(d!=14&&(d!=12||((y&7)==1&&(y&m.cp[13]&0xff00))))reschedule();
            return;
        }
        if(s==16){
            if(f==24){m.pc=m.cp[14];m.cp[12]&=~2u;reschedule();return;}
            if(f==8){m.cp[0]=0x80000000;return;}
            if(f==2){tlb_write();return;}
            if(f==6)return;
        }
        die(pc,op,"CP0");
    case 17:
        switch(s){
        case 0:v=sx(m.f[d]);break;
        case 1:v=pair(d);break;
        case 2:v=sx(m.fcsr);break;
        case 4:m.f[d]=y;return;
        case 5:setpair(d,b);return;
        case 6:m.fcsr=y;return;
        case 8:branch(((m.fcsr>>23)&1)==(t&1),t&2,dest);return;
        default:fp_op(pc,op);return;
        }break;
    case 24:case 25:v=a+(int16_t)u;break;
    case 26:case 27:{
        int left=(op>>26)==26;W n=8*(addr&7);U z=rd(addr&~7u);
        v=left?(z<<n)|(b&~(~0ull<<n)):(z>>(56-n))|(b&~(~0ull>>(56-n)));break;
    }
    case 32:v=(int8_t)rb(addr);break;
    case 33:v=(int16_t)rh(addr);break;
    case 34:v=sx((rw(addr&~3u)<<sh)|(y&~(~0u<<sh)));break;
    case 35:v=sx(rw(addr));break;
    case 36:v=rb(addr);break;
    case 37:v=rh(addr);break;
    case 38:v=sx((rw(addr&~3u)>>(24-sh))|(y&~(~0u>>(24-sh))));break;
    case 39:v=rw(addr);break;
    case 40:wb(addr,y);return;
    case 41:wh(addr,y);return;
    case 42:ww(addr&~3u,(y>>sh)|(rw(addr&~3u)&~(~0u>>sh)));return;
    case 43:ww(addr,y);return;
    case 44:case 45:{
        W n=8*(addr&7);U z=rd(addr&~7u);
        wd(addr&~7u,(op>>26)==44?(b>>n)|(z&~(~0ull>>n)):(b<<(56-n))|(z&~(~0ull<<(56-n))));return;
    }
    case 46:ww(addr&~3u,(y<<(24-sh))|(rw(addr&~3u)&~(~0u<<(24-sh))));return;
    case 47:return;
    case 49:m.f[t]=rw(addr);return;
    case 53:setpair(t,rd(addr));return;
    case 55:v=rd(addr);break;
    case 57:ww(addr,m.f[t]);return;
    case 61:wd(addr,pair(t));return;
    case 63:wd(addr,b);return;
    default:die(pc,op,"opcode");
    }
    if(t){m.r[t]=v;if(v==sx((W)v))m.wide&=~(1u<<t);else m.wide|=(1u<<t);}
}
