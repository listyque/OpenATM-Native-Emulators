/* One CPU producer and one compiler. Only the producer publishes executable
 * code. Recheck both instruction bytes and observed memory types on reuse. */
#include <pthread.h>
#include "affinity.h"
static CompileJob jobs[32];
static W fifo[32],put_id,get_id,accepted;
static pthread_mutex_t bg_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t bg_cv=PTHREAD_COND_INITIALIZER;
static pthread_t compiler;
static int started,checked,stopping;
static void *compile_worker(void *arg){
    (void)arg;
    pin_child(3,"compiler");
    pthread_mutex_lock(&bg_lock);
    for(;;){
        while(!stopping&&put_id==get_id)pthread_cond_wait(&bg_cv,&bg_lock);
        if(stopping)break;
        CompileJob *j=jobs+fifo[get_id++&31];
        pthread_mutex_unlock(&bg_lock);
        bg_emit(j);
        __atomic_store_n(&j->state,2,__ATOMIC_RELEASE);
        pthread_mutex_lock(&bg_lock);
    }
    pthread_mutex_unlock(&bg_lock);
    return NULL;
}
static void bg_offer(W pc){
    if(!checked){
        checked=1;
        if(getenv("ATM_PSX_BACKGROUND"))started=!pthread_create(&compiler,NULL,compile_worker,NULL);
    }
    if(!started||fastmem_active||!regions||!burst||!vertex_jit||!fuse_pairs||
       !specialize_mem||!fast_mmio||!specialize_gte||!mixed_runs)return;
    W id=(pc*2654435761u)>>27;
    CompileJob *j=jobs+id;
    if(__atomic_load_n(&j->state,__ATOMIC_ACQUIRE)==1)return;
    W n=scan_block(pc),i=(pc&(RAM-1))>>2;
    if(n<6||i+n>RAM/4)return;
    j->pc=pc;j->count=n;j->epoch=memory_epoch[i>>6];j->invalid=0;
    memcpy(j->words,ram_mem+4*i,4*n);
    memcpy(j->kinds,address_kinds+i,n);
    __atomic_store_n(&j->state,1,__ATOMIC_RELEASE);
    pthread_mutex_lock(&bg_lock);
    fifo[put_id++&31]=id;
    pthread_cond_signal(&bg_cv);
    pthread_mutex_unlock(&bg_lock);
}
static int bg_take(W pc,W n){
    if(!started||fastmem_active)return -1;
    CompileJob *j=jobs+((pc*2654435761u)>>27);
    if(__atomic_load_n(&j->state,__ATOMIC_ACQUIRE)!=2||j->pc!=pc)return -1;
    W i=(pc&(RAM-1))>>2;
    Emitter *e=&j->result;
    if(j->invalid||j->count!=n||e->n>=MAX_WORDS||e->trap_n||
       j->epoch!=memory_epoch[i>>6]||memcmp(j->words,ram_mem+4*i,4*n)||
       memcmp(j->kinds,address_kinds+i,n))return -1;
    t.ins=e->ins;t.n=e->n;t.direct=e->direct;t.map=e->map;t.exits=e->exits;
    memcpy(t.words+ENTRY_WORDS,e->words+ENTRY_WORDS,4*(t.n-ENTRY_WORDS));
    memcpy(t.exit,e->exit,sizeof(Exit)*t.exits);
    accepted++;
    return j->target;
}
static void bg_close(void){
    if(started){
        pthread_mutex_lock(&bg_lock);stopping=1;
        pthread_cond_signal(&bg_cv);pthread_mutex_unlock(&bg_lock);
        pthread_join(compiler,NULL);
        fprintf(stderr,"PSX_BG submitted=%u accepted=%u\n",put_id,accepted);
        for(W i=0;i<32;i++)jobs[i].state=0;
    }
    started=checked=stopping=put_id=get_id=accepted=0;
}
