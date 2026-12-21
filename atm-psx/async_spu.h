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
static void mix_submit(void){
    if(!mix_checked){
        mix_checked=1;
        if(getenv("ATM_PSX_ASYNC_SPU")&&!pthread_create(&mixer,NULL,mix_worker,NULL))mix_live=1;
    }
    if(!mix_live||(port(0x1daa)&64))return;
    mix_barrier();
    W end=m.cycle/768;
    if(!m.active||end<=out->samples+95||end>m.ticklen/768)return;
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
static inline void mix_submit(void){}
static inline void mix_barrier(void){}
#endif
