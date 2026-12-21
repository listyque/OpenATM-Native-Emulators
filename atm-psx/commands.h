/* Single GP0 producer, one GLES consumer. A stream may span any number
 * of chunks. Release a chunk only after GL has consumed its client data. */
#pragma once
#include "psx.h"
#include <pthread.h>
enum { CHUNKS=3, PAYLOAD=256*1024, COMMANDS=1024 };
enum { DRAW, UPLOAD, DEPTH, CLIP, CLEAR, MASK, END };
typedef struct {W op,a,b,c,d,offset;} Command;
typedef struct {
    W count,size;
    Command ops[COMMANDS];
    const void *borrowed[COMMANDS];
    W data[PAYLOAD/4];
} Chunk;
static Chunk *chunks;
static pthread_mutex_t gate=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t available=PTHREAD_COND_INITIALIZER;
static W put,get,filled;
uint64_t fifo_empty_us,fifo_full_us;
static int cancelled,threaded,aborted;
static void execute(const Command *cmd,const void *data);
static void free_packets(void){
    free(chunks);chunks=NULL;
}
static void begin_packets(int async){
    if(async){
        if(!chunks)chunks=calloc(CHUNKS,sizeof *chunks);
        if(!chunks)async=0;
    }else free_packets();
    threaded=async;
    put=get=filled=cancelled=aborted=0;
    if(chunks)for(W i=0;i<CHUNKS;i++)chunks[i].count=chunks[i].size=0;
}
static void cancel_packets(void){
    pthread_mutex_lock(&gate);
    cancelled=1;
    pthread_cond_broadcast(&available);
    pthread_mutex_unlock(&gate);
}
static int send_chunk(void){
    pthread_mutex_lock(&gate);
    filled++;
    put=(put+1)%CHUNKS;
    pthread_cond_signal(&available);
    if(filled==CHUNKS){
        uint64_t t=profiling?profile_ns():0;
        while(filled==CHUNKS&&!cancelled)pthread_cond_wait(&available,&gate);
        if(profiling)fifo_full_us+=(profile_ns()-t)/1000;
    }
    int ok=!cancelled;
    pthread_mutex_unlock(&gate);
    aborted=!ok;
    return ok;
}
static void packet(Command op,const void *data,W size,int borrow){
    if(!threaded){execute(&op,data);return;}
    if(aborted)return;
    Chunk *p=chunks+put;
    if(p->count==COMMANDS||p->size+size>PAYLOAD){
        if(!send_chunk())return;
        p=chunks+put;
    }
    op.offset=p->size;
    p->borrowed[p->count]=borrow?data:NULL;
    p->ops[p->count++]=op;
    if(size)memcpy(p->data+p->size/4,data,size);
    p->size+=size;
    /* Start GLES submission during GP0 preparation. Retain the full
     * chunk capacity for a single large texture or vertex batch. */
    if(op.op==END||(borrow&&op.a>=3072)||p->size>=48*1024)send_chunk();
}
static void command(Command op,const void *data,W size){
    packet(op,data,size,0);
}
static void consume_packets(void){
    for(;;){
        pthread_mutex_lock(&gate);
        if(!filled){
            uint64_t t=profiling?profile_ns():0;
            while(!filled&&!cancelled)pthread_cond_wait(&available,&gate);
            if(profiling)fifo_empty_us+=(profile_ns()-t)/1000;
        }
        if(cancelled){pthread_mutex_unlock(&gate);return;}
        Chunk *p=chunks+get;
        pthread_mutex_unlock(&gate);
        for(W i=0;i<p->count;i++)execute(p->ops+i,p->borrowed[i]?p->borrowed[i]:p->data+p->ops[i].offset/4);
        int last=p->ops[p->count-1].op==END;
        pthread_mutex_lock(&gate);
        p->count=p->size=0;
        get=(get+1)%CHUNKS;filled--;
        pthread_cond_signal(&available);
        pthread_mutex_unlock(&gate);
        if(last)return;
    }
}
