/* Run the real CPU, input queue and snapshot handoff in ARM QEMU.
 * The display-list consumer is a sink. No rendering, swap or audio device. */
#define _GNU_SOURCE
#include <pthread.h>
static int timed_wait(pthread_cond_t *,pthread_mutex_t *);
#define pthread_cond_wait timed_wait
#define advance limited_step
#include "core.c"
#undef advance
#undef pthread_cond_wait
#undef NDEBUG
#include <assert.h>
extern void advance(void);
extern void release_code(void);
enum { START_VI=18000, STOP_VI=18180 };
static B replay[STOP_VI][6];
static W submitted,displayed;
static U empty_time;
static W starvations;
static int timed_wait(pthread_cond_t *cond,pthread_mutex_t *mutex){
    if(mutex!=&lock||cond!=&cv||!pthread_equal(pthread_self(),worker)||
       completed<START_VI||completed>=STOP_VI||completed!=issued)
        return pthread_cond_wait(cond,mutex);
    U at=micros();
    int rc=pthread_cond_wait(cond,mutex);
    empty_time+=micros()-at;
    starvations++;
    return rc;
}
W calls,tris,uploads,bytes,sent_vertices,index_bytes,reused_bytes;
W loaded_vertices,cached_vertices;
void limited_step(void){if(m.vi<STOP_VI)advance();}
static void poll_input(void){}
static int16_t input(unsigned port,unsigned device,unsigned index,unsigned id){
    (void)port;(void)index;
    if(issued>=STOP_VI)return 0;
    B *p=replay[issued];
    if(device==RETRO_DEVICE_JOYPAD)return ((p[0]|(p[1]<<8))>>id)&1;
    return (int16_t)(p[2+2*id]|(p[3+2*id]<<8));
}
static uintptr_t buffer(void){return 1;}
static void display(const void *p,unsigned w,unsigned h,size_t pitch){
    (void)w;(void)h;(void)pitch;
    if(p){displayed++;assert(displayed==submitted);}
}
void gfx_init(void){}
void gfx_stop(void){}
void mesh_report(void){}
void gfx_prepare(W task){(void)task;}
void gfx_begin(W fbo){(void)fbo;}
int gfx_half(W task,int permit){(void)task;(void)permit;abort();}
void gfx_insert(void){abort();}
void gfx_submit(void){}
void gfx_end(void){submitted++;}
int main(void){
    FILE *f=fopen("scene.pad","rb");
    assert(f&&fread(replay,1,sizeof replay,f)==sizeof replay);fclose(f);
    poll=poll_input;pad=input;video=display;hw.get_current_framebuffer=buffer;
    assert(!boot("zelda.n64"));
    snapshot_mode(0);extra_vi=2;submit_early=1;trace_timing=1;reset_gl();
    U idle=0,wall=0,work=0,draw=0;
    W ready_next=0,frames_before=0;
    for(W i=1;i<=STOP_VI+extra_vi+1;i++){
        retro_run();
        if(i<=START_VI+extra_vi+1){frames_before=displayed;continue;}
        W goal=i-extra_vi-1;
        pthread_mutex_lock(&lock);
        assert(completed>=goal&&completed<=issued);
        ready_next+=completed>goal;
        struct Tick *t=&ticks[goal&3];
        idle+=t->idle;wall+=t->wall;work+=t->cpu;draw+=t->draw;
        pthread_mutex_unlock(&lock);
    }
    stop_gl();
    W hash=0;
    for(W i=0;i<RAM;i+=4)hash=hash*31+word(m.ram+i);
    printf("QUEUE vi=%u draws=%u packets=%u next_ready=%u idle_us=%llu wall_us=%llu cpu_us=%llu draw_us=%llu\n",
           m.vi,m.draws,displayed-frames_before,ready_next,idle,wall,work,draw);
    printf("EMPTY waits=%u time_us=%llu\n",starvations,empty_time);
    printf("STATE RAM=%08x pc=%08x\n",hash,m.pc);
    assert(m.vi==STOP_VI&&displayed-frames_before==60&&m.pc==0x80000180&&hash==0xddb6478d);
    release_code();
}
