#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

typedef uint64_t U;
typedef int64_t S;
typedef uint32_t W;
typedef int32_t I;
typedef uint8_t B;
enum { RAM=0x800000, VI_PERIOD=781250, BASE=0x80000000u };
typedef struct {
    U r[32], hi,lo;
    W cp[32], f[32], fcsr, wide, pc, delay, count, event;
    W vi, vi_at, ai_at, sp_at, dp_at, pi_at, si_at, checked_count;
    W io[9][32], sp_pc;
    W draws,audios,vi_addr,buttons;
    int stick_x,stick_y,trace;
    B *ram;
    B sp[8192], pif[64];
} State;
#define N64_HIDDEN __attribute__((visibility("hidden")))
N64_HIDDEN extern int fastmem_active;
N64_HIDDEN void n64_memory_init(void);
N64_HIDDEN void n64_reset_state(void);
N64_HIDDEN void fastmem_protect_os_page(W os_page,int ro);
N64_HIDDEN extern State m;
enum Cart {OTHER, FORCE, MARIO, KART};
N64_HIDDEN extern enum Cart cart,orig_cart;
N64_HIDDEN extern W rom_size;
N64_HIDDEN void tlb_write(void);
N64_HIDDEN void tlb_reset(void);
N64_HIDDEN W mapped_addr(W a);
static inline W physical_addr(W a){
    return (a>>30)==2?a&0x1fffffff:mapped_addr(a);
}
enum { ROM_CAPACITY=64*1024*1024 };
N64_HIDDEN extern B rom[ROM_CAPACITY];
N64_HIDDEN extern B sram[32768];
enum Gbi {F3DEX, F3D, F3DEX2};
N64_HIDDEN extern enum Gbi scene_gbi;
N64_HIDDEN extern unsigned limit;
/* All writes assign 1, dropping the code-valid bit. The graphics
 * snapshot consumes only the low bit and preserves JIT validity. */
enum { PAGE=256, JIT_VALID=128 };
typedef struct { B pad; B data[RAM/PAGE]; } DirtyBuf;
_Static_assert(offsetof(DirtyBuf,data)==1,"dirty low byte");
N64_HIDDEN extern DirtyBuf dirty_buf __attribute__((aligned(256)));
#define dirty (dirty_buf.data)
N64_HIDDEN extern int jit_code_dirty;
N64_HIDDEN extern W changed_n,changed_overflow;
N64_HIDDEN extern uint16_t changed_pages[RAM/PAGE];
N64_HIDDEN extern B *scene;
enum { TRACK_BYTES=1024 };
N64_HIDDEN extern U scene_epoch,*scene_version;
N64_HIDDEN void snapshot_mode(int dual);
N64_HIDDEN void snapshot_set_oot_hfr(int on);
N64_HIDDEN W capture_snapshot(int alternate);
N64_HIDDEN void present_snapshot(void);
N64_HIDDEN void reset_snapshot(void);
N64_HIDDEN extern W snapshot(void);
static inline void mark_dirty_page(W p){
    if(dirty[p]&JIT_VALID){
        if(changed_n<RAM/PAGE)changed_pages[changed_n++]=(uint16_t)p;
        else changed_overflow=1;
        jit_code_dirty=1;
    }
    dirty[p]=1;
}
static inline void changed(W addr,W n){
    if(!n)return;
    W hi=(addr+n-1)/PAGE;
    for(W p=addr/PAGE;p<=hi;p++)mark_dirty_page(p);
}
N64_HIDDEN extern void frame(W task);
N64_HIDDEN void nead_changed(W addr,W n);
N64_HIDDEN void nead_async_enable(int on);
N64_HIDDEN int nead_async_active(void);
N64_HIDDEN int nead_async_start(W kind);
N64_HIDDEN int nead_sync(void);
N64_HIDDEN void nead_stop(void);
N64_HIDDEN extern void pollpad(void);
N64_HIDDEN extern void tick(void);
N64_HIDDEN extern W readio(W a);
N64_HIDDEN extern void writeio(W a,W val);
N64_HIDDEN extern void die(W pc,W op,const char *why) __attribute__((noreturn));
static inline U sx(W x){return (S)(I)x;}
static inline W word(const B *p){W v; memcpy(&v,p,4); return __builtin_bswap32(v);}
static inline void put(B *p,W v){v=__builtin_bswap32(v); memcpy(p,&v,4);}
static inline W rw(W a){
    a=physical_addr(a);
    return a<=RAM-4 ? word(m.ram+a) : readio(a);
}
static inline void ww(W a,W v){
    a=physical_addr(a);
    if(a<=RAM-4){mark_dirty_page(a/PAGE);put(m.ram+a,v);} else writeio(a,v);
}
static inline W rb(W a){
    W p=physical_addr(a);
    return p<RAM?m.ram[p]:(rw(a&~3u)>>(24-8*(a&3)))&255;
}
static inline void wb(W a,W x){
    W p=physical_addr(a);
    if(p<RAM){mark_dirty_page(p/PAGE);m.ram[p]=x;}
    else {int sh=24-8*(a&3); ww(a&~3u,(rw(a&~3u)&~(255u<<sh))|((x&255)<<sh));}
}
static inline W rh(W a){
    W p=physical_addr(a);
    if(p<RAM-1) {uint16_t v;memcpy(&v,m.ram+p,2); return __builtin_bswap16(v);}
    return rb(a)*256+rb(a+1);
}
static inline void wh(W a,W v){
    W p=physical_addr(a);
    if(p<RAM-1){mark_dirty_page(p/PAGE);uint16_t h=__builtin_bswap16((uint16_t)v);memcpy(m.ram+p,&h,2);}
    else {wb(a,v>>8);wb(a+1,v);}
}
static inline U rd(W a){return ((U)rw(a)<<32)|rw(a+4);}
static inline void wd(W a,U v){ww(a,v>>32);ww(a+4,v);}
N64_HIDDEN extern W idle_cycles;
static inline int due(W t){return (I)(m.count-t)>=0;}
/* After a direct J, two unconditional jumps with empty delay slots may
 * form an idle loop. Preserve both the pending jump and the event phase. */
static inline void jump_pair(W pc){
    W next=m.delay;
    if(pc-BASE>RAM-8||next-BASE>RAM-8||due(m.event)||
       word(m.ram+(pc-BASE)+4)||word(m.ram+(next-BASE)+4)||
       word(m.ram+(next-BASE))!=(0x08000000|((pc-BASE)>>2)))return;
    W cycles=(m.event-m.count-1)&~3u;
    m.count+=cycles;idle_cycles+=cycles;
}
static inline void reschedule(void){m.event=m.count;}
static inline void skip_wait(void){
    if(!due(m.event)){
        idle_cycles+=m.event-m.count;
        m.count=m.event;
    }
}
