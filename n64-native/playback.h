/* Continuous stereo conversion to the native 48 kHz sink. Use the same
 * clock as video. An integral correction keeps a slow emulator from
 * draining ALSA on every other buffer. No per-block phase resets. */
#pragma once
struct Playback {
    U last,serviced;
    I previous[2],phase;
    int balance,speed;
    W min_step,max_step,max_gap,repairs,extra,fade,tail_us,services;
    I worst_debt,stretch_q8;
    W stretched,shortened;
    I last_out[2];
    W valid,extensions,repeated;
    int16_t history[4096*2];
};
static struct Playback playback;
/* Keep enough PCM for an irregular pair of VIs, including a slow swap.
 * The frontend accepts up to 8192 stereo frames plus ALSA's own FIFO.
 * Track elapsed fractions so truncation does not drain it over time. */
enum { LEAD=4320, RAMP=192 };
static void fade_tail(struct Playback *s,W frames,retro_audio_sample_batch_t output){
    int16_t tail[2048]={0};
    W len=frames<RAMP?frames:RAMP;
    for(W i=0;i<len;i++)for(W c=0;c<2;c++)
        tail[2*i+c]=s->last_out[c]*(I)(len-1-i)/(I)len;
    while(frames){
        W chunk=frames>1024?1024:frames;
        output(tail,chunk);
        frames-=chunk;
        if(frames)memset(tail,0,sizeof tail);
    }
    s->previous[0]=s->previous[1]=0;
    s->valid=s->extensions=0;
    memset(s->history,0,2048*4);
    s->stretch_q8=0;s->last_out[0]=s->last_out[1]=0;
    s->fade=RAMP;
}
/* Charge each short fade to silence against the output clock once.
 * The port serializes service and regular delivery inside retro_run. */
static W bridge(struct Playback *s,retro_audio_sample_batch_t output);
static void service_pcm(struct Playback *s,U now,retro_audio_sample_batch_t output){
    if(!s->last||now-s->last>=600000)return;
    I due=s->balance+(I)((now-s->last)*48/1000);
    if(due<LEAD-1152)return;
    W pad=bridge(s,output);
    if(pad)s->repeated+=pad;
    else{pad=1440;fade_tail(s,pad,output);s->extra+=pad;}
    s->serviced=now;
    s->balance-=pad;
    s->services++;
}
/* Synchronous overlap-add on the two channels together. A local
 * waveform match chooses the splice, the time servo chooses the budget.
 * Fractional debt crosses DMA boundaries. The resampler never changes
 * pitch to make up missing wall time. */
enum { JOIN=128, MIN_SLIP=96, NOMINAL=43745 };
static W match_period(const int16_t *p,W center,W wish,W max){
    W first=wish>MIN_SLIP+JOIN?wish-JOIN:MIN_SLIP;
    W last=wish+JOIN<max?wish+JOIN:max;
    W best=wish,score=~0u;
    for(W i=first;i<=last;i++){
        W error=0;
        for(W j=0;j<JOIN;j+=4){
            W a=2*(center+j),b=a-2*i;
            error+=abs((I)p[a]-p[b])+abs((I)p[a+1]-p[b+1]);
            if(error>=score)break;
        }
        if(error<score||(error==score&&abs((I)i-(I)wish)<abs((I)best-(I)wish))){
            score=error;best=i;
        }
    }
    return best;
}
static void splice(int16_t *out,const int16_t *a,const int16_t *b){
    for(I i=0;i<JOIN;i++)for(I c=0;c<2;c++){
        I j=2*i+c;
        out[j]=(a[j]*(JOIN-i)+b[j]*i)>>7;
    }
}
/* Keep the final 128 stereo frames (2.67 ms) unsubmitted. If a
 * deadline expires, crossfade this real continuation onto a matching
 * earlier period, ending exactly where normal output can resume.
 * Bound repetition to four periods per gap, then fade out. */
static W bridge(struct Playback *s,retro_audio_sample_batch_t output){
    if(s->valid<1664||s->extensions>=4)return 0;
    W end=2048-JOIN;
    W lag=match_period(s->history,end,1440,1520);
    if(lag<1360)lag=match_period(s->history,end,1488,1520);
    int16_t cross[2*JOIN];
    splice(cross,s->history+2*end,s->history+2*(end-lag));
    output(cross,JOIN);
    output(s->history+2*(end-lag+JOIN),lag-JOIN);
    s->extensions++;
    return lag;
}
static void deliver(struct Playback *s,const int16_t *p,W n,retro_audio_sample_batch_t output){
    if(!n)return;
    int16_t *now=s->history+2*(2048-JOIN);
    memcpy(s->history+4096,p,n*4);
    s->last_out[0]=now[2*n-2];s->last_out[1]=now[2*n-1];
    output(now,n);s->balance-=(I)n;
    memmove(s->history,s->history+2*n,2048*4);
    s->valid=s->valid+n<2048?s->valid+n:2048;
    s->extensions=0;
}
static void tempo(struct Playback *s,const int16_t *p,W n,retro_audio_sample_batch_t output){
    I delta=(I)((S)n*256*(NOMINAL-s->speed)/s->speed);
    s->stretch_q8+=delta;
    if(s->stretch_q8>8192*256)s->stretch_q8=8192*256;
    if(s->stretch_q8< -2048*256)s->stretch_q8=-2048*256;
    if(n<JOIN+MIN_SLIP+48||abs(s->stretch_q8)<MIN_SLIP*256){
        deliver(s,p,n,output);return;
    }
    W max=n-JOIN-48;
    W center=n-JOIN-24;
    W wish=abs(s->stretch_q8)/256;
    if(wish>max)wish=max;
    W lag=match_period(p,center,wish,max);
    int16_t cross[2*JOIN];
    if(s->stretch_q8<0){
        W pos=center-lag;
        deliver(s,p,pos,output);
        splice(cross,p+2*pos,p+2*center);deliver(s,cross,JOIN,output);
        s->stretch_q8+=lag*256;s->shortened+=lag;
    }else{
        deliver(s,p,center,output);
        /* For very slow VIs reuse a full period, keeping joins disjoint. */
        W pos=center-lag;
        do{
            splice(cross,p+2*center,p+2*pos);deliver(s,cross,JOIN,output);
            s->stretch_q8-=(I)lag*256;s->stretched+=lag;
            if(lag<JOIN||s->stretch_q8<(I)lag*192){
                deliver(s,p+2*(pos+JOIN),lag,output);
                break;
            }
            deliver(s,p+2*(pos+JOIN),lag-JOIN,output);
        }while(1);
    }
    deliver(s,p+2*(center+JOIN),n-center-JOIN,output);
}
static void play_pcm(struct Playback *s,const int16_t *in,W frames,U now,
                     int muted,int test,retro_audio_sample_batch_t output){
    if(!frames)return;
    const I one=65536,nominal=NOMINAL; // 32040/48000, Q16
    W dt=now-s->last>1000000?1000000:(W)(now-s->last);
    if(s->last&&s->max_gap<dt)s->max_gap=dt;
    if(!s->last||(dt>200000&&(!s->serviced||now-s->serviced>90000))){
        s->speed=nominal;s->balance=800;s->phase=0;s->tail_us=0;
        s->previous[0]=s->previous[1]=0;
        fade_tail(s,LEAD,output);
    }else{
        W time=dt*48+s->tail_us;
        I elapsed=(I)(time/1000);
        s->tail_us=time%1000;
        // Positive balance = output falling behind the sink.
        s->balance+=elapsed;
        if(s->balance>s->worst_debt)s->worst_debt=s->balance;
        // A delayed DMA burst can outrun the tempo servo. Limit
        // the additional latency and join both edges through zero.
        if(s->balance>LEAD+640){
            W pad=s->balance-2000;
            if(pad>LEAD)pad=LEAD;
            fade_tail(s,pad,output);
            s->repairs++;s->extra+=pad;
            s->balance-=pad;
            if(s->balance>2000)s->balance=2000;
        }
        if(s->balance< -4800)s->balance=-4800;
        I gap=s->balance-800;
        I goal=nominal-gap*8;
        if(goal<17000)goal=17000;
        if(goal>45000)goal=45000;
        s->speed+=(goal-s->speed)/(s->balance>2600&&goal<s->speed?3:8);
    }
    s->last=now;
    if(!s->min_step||s->speed<(I)s->min_step)s->min_step=s->speed;
    if(s->speed>(I)s->max_step)s->max_step=s->speed;
    int16_t out[4096];
    if(muted)s->fade=RAMP;
    W used=0;
    for(W i=0;i<frames;i++,in+=2){
        I l=muted?0:test?in[0]/5:in[0];
        I r=muted?0:test?in[1]/5:in[1];
        if(!muted&&s->fade){
            s->fade--;
            l=l*(I)(RAMP-s->fade)/RAMP;r=r*(I)(RAMP-s->fade)/RAMP;
        }
        while(s->phase<one){
            // Q15 weights keep signed products and their sum within 32 bits.
            I f=s->phase>>1;
            out[used++]=(s->previous[0]*(32768-f)+l*f)>>15;
            out[used++]=(s->previous[1]*(32768-f)+r*f)>>15;
            s->phase+=nominal;
            if(used==4096){tempo(s,out,2048,output);used=0;}
        }
        s->phase-=one;s->previous[0]=l;s->previous[1]=r;
    }
    if(used)tempo(s,out,used/2,output);
    if(muted)s->valid=0;
}
