#define _GNU_SOURCE
#include "machine.h"
#include "hle_internal.h"
#include <pthread.h>
#include <sched.h>

static struct hle_t audio;
static W sp[1024];
static int ok;
void HleWarnMessage(void *user,const char *msg,...){(void)user;(void)msg;ok=0;}
void rsp_break(struct hle_t *hle,unsigned int bits){(void)hle;(void)bits;}

static int async_on,async_started,async_work,async_quit;
static int async_pending;
static W async_kind;
static uint32_t nead_written[RAM/PAGE/32];
static pthread_t async_thr;
static pthread_mutex_t async_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t async_go=PTHREAD_COND_INITIALIZER;
static pthread_cond_t async_done=PTHREAD_COND_INITIALIZER;

static void pin_core0(void){
    cpu_set_t allowed,one;
    if(getenv("N64_FREE_SCHEDULE")||sched_getaffinity(0,sizeof allowed,&allowed)||
       !CPU_ISSET(0,&allowed)||!CPU_ISSET(3,&allowed))return;
    CPU_ZERO(&one);CPU_SET(0,&one);
    sched_setaffinity(0,sizeof one,&one);
}

void nead_changed(W a,W n){
    if(!n)return;
    if(!async_on){changed(a,n);return;}
    W hi=(a+n-1)/PAGE;
    for(W p=a/PAGE;p<=hi;p++)nead_written[p>>5]|=1u<<(p&31);
}

static void run_nead_body(W kind){
    if(kind==0x11181350)alist_process_nead_mk(&audio);
    else if(kind==0x1f801250)alist_process_nead_mm(&audio);
    else alist_process_nead_oot(&audio);
}

static void *nead_worker_main(void *unused){
    (void)unused;
    pin_core0();
    pthread_mutex_lock(&async_mu);
    for(;;){
        while(!async_work&&!async_quit)pthread_cond_wait(&async_go,&async_mu);
        if(async_quit)break;
        W kind=async_kind;
        pthread_mutex_unlock(&async_mu);
        run_nead_body(kind);
        pthread_mutex_lock(&async_mu);
        async_work=0;
        pthread_cond_signal(&async_done);
    }
    pthread_mutex_unlock(&async_mu);
    return NULL;
}

void nead_async_enable(int on){
    if(!on)nead_stop();
    async_on=on&&!getenv("N64_SYNC_NEAD");
}

int nead_async_active(void){return async_on;}

int nead_sync(void){
    if(!__atomic_load_n(&async_pending,__ATOMIC_ACQUIRE))return 1;
    pthread_mutex_lock(&async_mu);
    while(async_work)pthread_cond_wait(&async_done,&async_mu);
    pthread_mutex_unlock(&async_mu);
    __atomic_store_n(&async_pending,0,__ATOMIC_RELEASE);
    /* Audio PCM output is never rendered as RDP textures/geometry. Only
     * invalidate JIT pages if audio somehow overwrote cached code. */
    for(W w=0;w<RAM/PAGE/32;w++){
        W bits=nead_written[w];
        if(!bits)continue;
        nead_written[w]=0;
        while(bits){
            W p=(w<<5)+(W)__builtin_ctz(bits);
            bits&=bits-1;
            if(dirty[p]&JIT_VALID)mark_dirty_page(p);
        }
    }
    return ok;
}

int nead_async_start(W kind){
    nead_sync();
    if(!m.audios)memset(&audio,0,sizeof audio);
    audio.dmem=(B*)sp;
    for(W i=0xfa0/4;i<1024;i++)sp[i]=word(m.sp+4*i);
    ok=1;
    audio.dram=m.ram;
    pthread_mutex_lock(&async_mu);
    if(!async_started){
        async_quit=0;
        if(pthread_create(&async_thr,NULL,nead_worker_main,NULL)){
            pthread_mutex_unlock(&async_mu);
            async_on=0;
            run_nead_body(kind);
            return ok;
        }
        async_started=1;
    }
    async_kind=kind;
    async_work=1;
    __atomic_store_n(&async_pending,1,__ATOMIC_RELEASE);
    pthread_cond_signal(&async_go);
    pthread_mutex_unlock(&async_mu);
    return 1;
}

void nead_stop(void){
    nead_sync();
    pthread_mutex_lock(&async_mu);
    if(async_started){
        async_quit=1;
        pthread_cond_signal(&async_go);
        pthread_mutex_unlock(&async_mu);
        pthread_join(async_thr,NULL);
        pthread_mutex_lock(&async_mu);
        async_started=async_quit=async_work=0;
    }
    pthread_mutex_unlock(&async_mu);
}

int nead(W kind){
    nead_sync();
    if(!m.audios)memset(&audio,0,sizeof audio);
    audio.dmem=(B*)sp;
    // Slab seed, task descriptor and command buffer. The HLE does not
    // access DMEM below the slab for either of these two microcodes.
    for(W i=0xfa0/4;i<1024;i++)sp[i]=word(m.sp+4*i);
    ok=1;
#ifdef NEAD_REFERENCE
    static W copy[RAM/4];
    audio.dram=(B*)copy;
    for(W i=0;i<RAM/4;i++)copy[i]=word(m.ram+4*i);
#else
    audio.dram=m.ram;
#endif
    run_nead_body(kind);
#ifdef NEAD_REFERENCE
    for(W i=0;i<RAM/4;i++)if(copy[i]!=word(m.ram+4*i)){
        put(m.ram+4*i,copy[i]);changed(4*i,4);
    }
#endif
    return ok;
}
