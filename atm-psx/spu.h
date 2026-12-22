/* Single owner at a time. Render up to the timestamp of every SPU write so that
 * one tick can contain multiple notes, register changes and DMA uploads. */
static inline H port(W a){return (H)word(m.io+a);}
static inline I clamp16(S n){return n>32767?32767:n< -32768?-32768:n;}
static void decode(Voice *v,W reg){
    static const I coef[][2]={{0,0},{60,0},{115,-52},{98,-55},{122,-60}};
    W off=v->addr&0x7fff8;
    B wrap[16];
    const B *p=off<=0x7fff0?m.spu+off:(memcpy(wrap,m.spu+off,8),memcpy(wrap+8,m.spu,8),wrap);
    W shift=p[0]&15,filter=p[0]>>4;
    if(filter>4)filter=0;
    if(shift>12)shift=9;
    if((port(0x1daa)&0x8040)==0x8040&&!m.spu_irq&&
       ((v->addr>>3)==port(0x1da4)||(((v->addr+8)&0x7fff8)>>3)==port(0x1da4))){
        m.spu_irq=64;m.irq|=512;
    }
    v->flags=p[1];
    if(v->flags&4){H repeat=v->addr>>3;memcpy(m.io+reg+14,&repeat,2);}
    I *s=v->block;
    s[0]=s[28];s[1]=s[29];
    S a=s[0],b=s[1],c0=coef[filter][0],c1=coef[filter][1];
    for(W i=0;i<14;i++){
        W pair=p[2+i];
        S lo=(I)(pair<<12)>>shift,hi=(I)((pair&240)<<8)>>shift;
        /* Both nibbles share a predictor. Round and saturate the first
         * before using it as history for the second. */
        a=clamp16(lo+((b*c0+a*c1+32)>>6));
        b=clamp16(hi+((a*c0+b*c1+32)>>6));
        s[2*i+2]=a;s[2*i+3]=b;
    }
    v->addr=(v->addr+16)&0x7fff8;
}
/* Integer ADSR approximation. The rate sets both the step and the interval. */
static inline void envelope(Voice *v,W adsr){
    if(v->wait){v->wait--;return;}
    W stage=v->stage,rate,down,exp;
    if(stage==1){rate=adsr>>8&127;down=0;exp=adsr&0x8000;}
    else if(stage==2){rate=(adsr>>4&15)*4;down=exp=1;}
    else if(stage==3){rate=adsr>>22&127;down=adsr&0x40000000;exp=adsr>>31;}
    else {rate=(adsr>>16&31)*4;down=1;exp=adsr&0x200000;}
    if(rate==127||(stage==4&&rate==124))return;
    W shift=rate>>2;
    S step=(7-(S)(rate&3))<<(shift<11?11-shift:0);
    W period=1u<<(shift>11?shift-11:0);
    if(down){
        step=~(7-(S)(rate&3));
        step*=1<<(shift<11?11-shift:0);
        if(exp)step=(step*v->env)>>15;
    }else if(exp&&v->env>0x6000)period*=4;
    v->wait=period-1;
    v->env+=step;
    if(v->env>=32767){v->env=32767;if(stage==1)v->stage=2;}
    if(v->env<0)v->env=0;
    if(stage==2&&v->env<=((adsr&15)+1)*2048)v->stage=3;
    if(stage==4&&!v->env)v->stage=0;
    if(v->stage!=stage)v->wait=0;
}
static inline S volume(W a){H v=port(a);if(v&0x8000)return (v&0x4000)?0:32766;return (I)(v*2);}
static void mix_to(W end){
    W start=out->samples;
    if(start>=end)return;
    out->samples=end;
    I *dst=out->pcm+2*start;
    W n=end-start;
    if(!m.active){memset(dst,0,n*4);return;}
    S mix[882][2];
    memset(mix,0,n*8);
    for(W mask=m.active;mask;mask&=mask-1){
        W k=__builtin_ctz(mask),bit=1u<<k,reg=0x1c00+16*k;
        Voice *v=&m.voice[k];
        S l=volume(reg),r=volume(reg+2);
        W pitch=port(reg+4);if(pitch>0x4000)pitch=0x4000;
        W adsr=word(m.io+reg+8);
        /* Stable sustain has no level changes or envelope counter work.
         * Keep phase and IRQs running even when both channels are muted. */
        W steady=v->stage==3&&!v->wait&&((adsr>>22&127)==127||
                 (v->env==32767&&!(adsr&0xc0000000)&&(adsr>>22&127)<48));
        W phase=v->phase;
        for(W j=0;j<n;){
            if(phase>=28*4096){
                phase-=28*4096;
                if(v->flags&1){
                    m.endx|=bit;
                    v->addr=((W)port(reg+14)*8)&0x7fff8;
                    if(!(v->flags&2)){v->env=v->stage=0;break;}
                }
                decode(v,reg);
            }
            if(steady&&pitch==4096&&!(phase&4095)){
                W span=28-(phase>>12);
                if(span>n-j)span=n-j;
                const I *src=v->block+(phase>>12)+1;
                if((l||r)&&v->env){
                    for(W i=0;i<span;i++){
                        S sample=src[i]*v->env>>15;
                        mix[j+i][0]+=sample*l>>15;
                        mix[j+i][1]+=sample*r>>15;
                    }
                }
                phase+=span*4096;j+=span;
                continue;
            }else if(steady){
                if(!(l||r)||!v->env){
                    if(!pitch){j=n;break;}
                    W span=(28*4096-phase+pitch-1)/pitch;
                    if(span>n-j)span=n-j;
                    phase+=span*pitch;j+=span;
                    continue;
                }
                S env=v->env;
                const I *blk=v->block+1;
                do{
                    W pos=phase>>12;
                    S a=blk[pos],b=blk[pos+1];
                    S sample=a+(((b-a)*(S)(phase&4095))>>12);
                    sample=sample*env>>15;
                    mix[j][0]+=sample*l>>15;mix[j][1]+=sample*r>>15;
                    phase+=pitch;j++;
                }while(j<n&&phase<28*4096);
                continue;
            }
            do{
                if(l||r){
                    W pos=(phase>>12)+1;
                    S a=v->block[pos],b=v->block[pos+1];
                    S sample=a+(((b-a)*(S)(phase&4095))>>12);
                    sample=sample*v->env>>15;
                    mix[j][0]+=sample*l>>15;mix[j][1]+=sample*r>>15;
                }
                phase+=pitch;j++;
                envelope(v,adsr);
                if(!v->stage)break;
            }while(j<n&&phase<28*4096);
            if(!v->stage)break;
        }
        v->phase=phase;
        if(!v->stage)m.active&=~bit;
        H env=v->env;memcpy(m.io+reg+12,&env,2);
    }
    S l=volume(0x1d80),r=volume(0x1d82);
    if((port(0x1daa)&0xc000)!=0xc000)l=r=0;
    for(W j=0;j<n;j++){
        *dst++=clamp16((L)mix[j][0]*l>>15);
        *dst++=clamp16((L)mix[j][1]*r>>15);
    }
}
#include "async_spu.h"
static void sync_spu(void){
    mix_barrier();
    W end=(m.cycle<m.ticklen?m.cycle:m.ticklen)/768;
    if(!out||end<=out->samples)return;
    uint64_t at=profiling?profile_ns():0;
    mix_to(end);
    if(profiling)prof.spu+=profile_ns()-at;
}
static void spu_write(W a,H v){
    if(a>=0x1d88&&a<0x1d90){
        for(W mask=(W)v<<((a&2)*8)&0xffffff;mask;mask&=mask-1){
            W k=__builtin_ctz(mask),reg=0x1c00+16*k;
            Voice *s=m.voice+k;
            if(a<0x1d8c){
                *s=(Voice){.addr=((W)port(reg+6)*8)&0x7fff8,.phase=28*4096,.stage=1};
                m.active|=1u<<k;m.endx&=~(1u<<k);
                memset(m.io+reg+12,0,2);
            }else if(s->stage){s->stage=4;s->wait=0;}
        }
    }else if(a==0x1da6)m.spu_ptr=(W)v*8;
    else if(a==0x1da8){
        memcpy(m.spu+m.spu_ptr,&v,2);m.spu_ptr=(m.spu_ptr+2)&0x7ffff;
    }else if(a==0x1daa&&!(v&64))m.spu_irq=0;
}
