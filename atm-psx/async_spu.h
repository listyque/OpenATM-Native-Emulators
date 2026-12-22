/* Mix only elapsed samples. The worker owns voices and PCM until a
 * register access, DMA or the end of the tick. Never defer SPU IRQs. */
#if defined(CORE) || defined(ASYNC_SPU)
#include <pthread.h>
#include "affinity.h"
static pthread_t mixer;
static pthread_cond_t mix_cv=PTHREAD_COND_INITIALIZER;
static pthread_mutex_t mix_lock=PTHREAD_MUTEX_INITIALIZER;
static int mix_live,mix_stop,mix_checked,mix_pending;
static W mix_end,mix_jobs,mix_samples,mix_waits;
static void *mix_worker(void *arg){
    (void)arg;
    pin_child(2,"spu");
    pthread_mutex_lock(&mix_lock);
    for(;;){
        while(!mix_stop&&!mix_end)pthread_cond_wait(&mix_cv,&mix_lock);
        if(mix_stop)break;
        W end=mix_end;
        pthread_mutex_unlock(&mix_lock);
        mix_to(end);
        pthread_mutex_lock(&mix_lock);
        mix_end=0;
        pthread_cond_signal(&mix_cv);
    }
    pthread_mutex_unlock(&mix_lock);
    return NULL;
}
static void mix_barrier(void){
    if(!mix_pending)return;
    pthread_mutex_lock(&mix_lock);
    if(mix_end)mix_waits++;
    while(mix_end)pthread_cond_wait(&mix_cv,&mix_lock);
    pthread_mutex_unlock(&mix_lock);
    mix_pending=0;
}
static int spu_irq_reachable(W end){
    if((port(0x1daa)&0x8040)!=0x8040||m.spu_irq||!m.active)return 0;
    mix_barrier();
    if(end<=out->samples)return 0;
    W n=end-out->samples,irq=port(0x1da4);
    for(W mask=m.active;mask;mask&=mask-1){
        W k=__builtin_ctz(mask),reg=0x1c00+16*k;
        const Voice *v=&m.voice[k];
        W pitch=port(reg+4);if(pitch>0x4000)pitch=0x4000;
        uint64_t total=(uint64_t)v->phase+(uint64_t)n*pitch;
        if(total<28*4096)continue;
        W blocks=(W)(total/(28*4096));
        W a=v->addr&0x7fff8,flags=v->flags,rep=((W)port(reg+14)*8)&0x7fff8;
        for(W b=0;b<blocks;b++){
            if(flags&1){
                a=rep;
                if(!(flags&2))break;
            }
            if((a>>3)==irq||(((a+8)&0x7fff8)>>3)==irq)return 1;
            flags=m.spu[a+1];
            if(flags&4)rep=a;
            a=(a+16)&0x7fff8;
        }
    }
    return 0;
}
static void mix_submit(void){
    if(!mix_checked){
        mix_checked=1;
        if(getenv("ATM_PSX_ASYNC_SPU")&&!pthread_create(&mixer,NULL,mix_worker,NULL))mix_live=1;
    }
    if(!mix_live)return;
    mix_barrier();
    W end=m.cycle/768;
    if(!m.active||end<=out->samples+95||end>m.ticklen/768||spu_irq_reachable(end))return;
    mix_jobs++;mix_samples+=end-out->samples;
    pthread_mutex_lock(&mix_lock);
    mix_pending=1;mix_end=end;
    pthread_cond_signal(&mix_cv);
    pthread_mutex_unlock(&mix_lock);
}
void mix_shutdown(void){
    if(mix_live){
        mix_barrier();
        pthread_mutex_lock(&mix_lock);
        mix_stop=1;pthread_cond_signal(&mix_cv);
        pthread_mutex_unlock(&mix_lock);
        pthread_join(mixer,NULL);
        fprintf(stderr,"PSX_MIX jobs=%u samples=%u waits=%u\n",mix_jobs,mix_samples,mix_waits);
    }
    mix_checked=mix_live=mix_stop=0;mix_jobs=mix_samples=mix_waits=0;
}
#else
static inline int spu_irq_reachable(W end){(void)end;return (port(0x1daa)&64)!=0;}
static inline void mix_submit(void){}
static inline void mix_barrier(void){}
#endif
