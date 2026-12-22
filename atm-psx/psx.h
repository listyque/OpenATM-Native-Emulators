#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t B;
typedef uint16_t H;
typedef uint32_t W;
typedef int32_t S;
typedef int16_t I;
typedef int64_t L;
#include <time.h>
/* Optional per-tick telemetry. Only the worker touches these accumulators. */
typedef struct {
    uint64_t thread,compile,publish,spu,cd,dma,gte;
    W samples,calls,blocks,words,ops,native,fast,loops,pairs;
} TickProfile;
extern int profiling __attribute__((visibility("hidden")));
extern W jit_end_cycle __attribute__((visibility("hidden")));
extern W jit_cpi __attribute__((visibility("hidden")));
extern W jit_clock_pct __attribute__((visibility("hidden")));
extern W jit_start_cycle __attribute__((visibility("hidden")));
extern W jit_start_budget __attribute__((visibility("hidden")));
extern W jit_start_phase __attribute__((visibility("hidden")));
extern TickProfile prof;
static inline uint64_t profile_ns(void){
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC,&ts);
    return (uint64_t)ts.tv_sec*1000000000+ts.tv_nsec;
}
enum { RAM=2097152, MAX_GP=262144, VIDEO_W=640, VIDEO_H=480 };
typedef struct {
    W addr,phase,flags,stage,wait;
    S env;
    I block[30]; /* two predictor samples followed by 28 decoded samples */
} Voice;
typedef struct {
    W r[34], cp[32], d[32], c[32], pc, next, load, value, slot;
    W saved[34], resume, saved_sr, hook, irq, mask, dma, ticks, ticklen, cycle, total;
    W frame, buttons, sio_pos, sio_data, sio_ctrl, sio_stat, pad, error, gtes, lists, transfers, reads;
    W native, fast, pending, spu_ptr, period, timer;
    W handlers[4], priority, callback;
    B dirty[RAM/256];
    W mode, draw[8], display, events[16][3], event_count, heap, heap_end, seed;
    struct {
        W index, flags, enable, command, cmd_at, done, read_at, lba, mode, reading;
        W np, pos, len, data_pos, playing, tracks, start[100], play_at;
        B param[16], reply[16], data[2352];
    } cd;
    B ram[RAM], io[65536], spu[524288];
    H vram[512*1024];
    Voice voice[24];
    W active,endx,spu_irq;
    W timer1_base, timer1_written;
} Machine;
#ifdef __GNUC__
extern Machine m __attribute__((visibility("hidden")));
extern B page_span[RAM/256] __attribute__((visibility("hidden")));
extern B *ram_mem __attribute__((visibility("hidden")));
extern B *scratch_mem __attribute__((visibility("hidden")));
extern B *fastmem_base __attribute__((visibility("hidden")));
extern B *fastmem_arena __attribute__((visibility("hidden")));
extern int fastmem_active __attribute__((visibility("hidden")));
extern B fastmem_ro[RAM/4096] __attribute__((visibility("hidden")));
extern W fastmem_faults,fastmem_smc,fastmem_mixed,fastmem_traps;
void fastmem_init(void);
void fastmem_close(void);
void fastmem_sync_in(void);
void fastmem_sync_out(void);
void fastmem_reset_traps(void);
int fastmem_add_trap(W trap_off,W stub_off);
void fastmem_protect_4k(W pg);
void fastmem_unprotect_4k(W pg);
void fastmem_unprotect_all(void);
#else
extern Machine m;
extern B page_span[RAM/256];
#endif
extern int verbose;
#ifdef CORE
enum { MAX_PGXP=8192 };
typedef struct { W key; B sub, source, pad[2]; } PgxpRec;
typedef struct { I xyz[4], rot[6]; S tx,ty,ox,oy; W q; } ProjectInput;
extern int sgx_project,sgx_light;
typedef struct { W key; I x,y,z,kind; } LightVertex;
typedef struct {
    W c[16],material,valid;
    LightVertex slot[1024];
} LightFrame;
static inline W light_hash(W rgb){return (rgb*2654435761u)>>22;}
extern int pgxp_enabled __attribute__((visibility("hidden")));
#endif
typedef struct {
    W mode,len,data[MAX_GP],samples; I pcm[882*2];
#ifdef CORE
    W pgxp_len; PgxpRec pgxp[MAX_PGXP];
    ProjectInput input[MAX_PGXP];
    LightFrame light;
#endif
} Stream;
extern Stream *out;
void emit(W w);
W io_read(W addr,int size);
uint64_t io_read_pure(W addr,int size,W rem);
void io_write(W addr,W value,int size);
int io_write_pure(W addr,W value,int size);
void gte(W ins);
void gte_fast(W fn);
void gte_mvmva(W op);
void gte_dpcs(void);
void gte_dpct(void);
void gte_rtps(void);
void gte_rtps_noflag(void);
void gte_rtps_chain(void);
void gte_rtps_inputs(W xy,W z);
void gte_rtps_inputs_noflag(W xy,W z);
void gte_rtps_inputs_chain(W xy,W z);
void gte_rtpt(void);
void gte_rtpt_noflag(void);
void gte_rtpt_chain(void);
void gte_rtpt_clip(void);
#define G_IR0 (1u<<8)
#define G_MAC0 (1u<<24)
#define G_IR (7u<<9)
#define G_MAC (7u<<25)
#define G_RGB (7u<<20)
#define G_FLAG (1u<<31)
void gte_live(W op,W dead);
void gte_commit_flag(void);
void gte_cancel_flag(void);
extern W projection_changed;
void projection_reset(void);
void projection_report(void);
W from_gte(W n);
void to_gte(W n,W value);
int boot(const char *file);
int save_scene(const char *file);
void reset_cpu(void);
void jit_close(void);
void close_disc(void);
void patch_load(const char *serial);
void patch_apply(void);
void patch_clear(void);
int sector(W lba,B *dst);
void cd_event(void);
void tick(W buttons);
void fail(W pc,W code);
void run_cpu(W until);
static inline void dirty_page(W p){
    if(m.dirty[p]==2){
        m.dirty[p]=1;
        if(fastmem_active&&fastmem_ro[p>>4]){
            W base=p&~15u;
            fastmem_unprotect_4k(p>>4);
            for(W s=base;s<base+16;s++)if(m.dirty[s]==2)m.dirty[s]=1;
        }
    }
    for(W k=1;k<=page_span[p]&&k<=p;k++)if(m.dirty[p-k]==2){
        m.dirty[p-k]=1;
        if(fastmem_active&&fastmem_ro[(p-k)>>4]){
            W q=p-k,base=q&~15u;
            fastmem_unprotect_4k(q>>4);
            for(W s=base;s<base+16;s++)if(m.dirty[s]==2)m.dirty[s]=1;
        }
    }
}
static inline W word(const void *p){ W v; memcpy(&v,p,4); return v; }
static inline W ram(W a){return word(ram_mem+(a&(RAM-4)));}
static inline void poke(W a,W v){dirty_page((a&(RAM-1))>>8);memcpy(ram_mem+(a&(RAM-4)),&v,4);}
static inline void jump(W pc){m.pc=pc; m.next=pc+4; m.slot=0;}
static inline W readmem(W a,int size){
    a&=0x1fffffff;
    if(a<0x800000){
        if(size==4)return ram(a);
        W v=ram(a)>>((a&3)*8);
        return size==1?(B)v:size==2?(H)v:v;
    }
    if((a>>10)==0x7e000){
        W v=0;memcpy(&v,scratch_mem+(a&1023&-size),size);return v;
    }
    return io_read(a,size);
}
static inline void storemem(W a,W v,int size){
    a&=0x1fffffff;
    if(a<0x800000){
        if(m.cp[12]&0x10000)return;
        dirty_page((a&(RAM-1))>>8);
        memcpy(ram_mem+(a&(RAM-size)),&v,size);
    }else if((a>>10)==0x7e000)memcpy(scratch_mem+(a&1023&-size),&v,size);
    else io_write(a,v,size);
}
