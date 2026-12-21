/* Output only. Never feed host timing or volume back into guest SPU state. */
#pragma once
#include "psx.h"
enum { PCM_PERCENT_MAX=20, PCM_PERCENT_DEFAULT=10, PCM_MAX_TICK=882,
       PCM_CAP=3*PCM_MAX_TICK };
typedef struct {
    uint64_t stamp;
    S debt;
    W fraction,percent,started;
    I tail[2],data[PCM_CAP*2];
} PcmOutput;
static W pcm_level(const char *text){
    if(!text)return PCM_PERCENT_DEFAULT;
    W n=0;
    for(;*text;text++){
        if(*text<'0'||*text>'9')return 0;
        if(n<PCM_PERCENT_MAX)n=10*n+(*text-'0');
    }
    return n>PCM_PERCENT_MAX?PCM_PERCENT_MAX:n;
}
/* Track the measured delivery interval over several ticks. The physical
 * stream runs at 44100 even when the emulated CPU misses its deadlines.
 * Slow playback lowers pitch. Keep one shared phase for both channels.
 * Never accumulate a catch-up burst from a paused or suspended session. */
static W pcm_output(PcmOutput *p,const I *src,W frames,uint64_t now){
    if(!frames||frames>PCM_MAX_TICK)return 0;
    if(p->started&&now>p->stamp&&now-p->stamp<150000){
        W units=(W)((now-p->stamp)*441+p->fraction);
        p->fraction=units%10000;
        p->debt+=(S)(units/10000)-(S)frames;
        if(p->debt<-(S)frames)p->debt=-(S)frames;
        if(p->debt>(S)frames*10)p->debt=frames*10;
    }else{
        p->fraction=p->debt=0;
        p->tail[0]=p->tail[1]=0;
    }
    W extra=p->debt>160?(W)(p->debt-160)/5:0,count=frames+extra;
    p->debt-=(S)extra;
    p->stamp=now;p->started=1;
    W gain=p->percent>PCM_PERCENT_MAX?PCM_PERCENT_MAX:p->percent;
    if(!gain)memset(p->data,0,4*count);
    else if(!extra){
        for(W i=0;i<frames*2;i++)p->data[i]=(S)src[i]*(S)gain/100;
    }else{
        W phase=0,index=0,scale=(1u<<24)/count;
        const I *left=p->tail;
        for(W i=0;i<count;i++){
            phase+=frames;
            if(phase>count){phase-=count;left=src+2*index++;}
            const I *right=src+2*index;
            S fraction=phase==count?32768:(S)(phase*scale>>9);
            for(W ch=0;ch<2;ch++){
                S v=left[ch]+(((right[ch]-left[ch])*fraction)>>15);
                p->data[i*2+ch]=v*(S)gain/100;
            }
        }
    }
    p->tail[0]=src[2*frames-2];p->tail[1]=src[2*frames-1];
    return count;
}
