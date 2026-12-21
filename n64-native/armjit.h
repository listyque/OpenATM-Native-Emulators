#pragma once
#include "machine.h"
#include "matrix.h"
#include "stream-loops.h"
#include <signal.h>
#include <stddef.h>
#include <sys/mman.h>
#if defined(__linux__) && defined(__arm__)
#include <ucontext.h>
#endif

/* One AAPCS frame per chain. r0-r2 hold State, fastmem base (or RAM) and dirty,
 * r4-r8,r11 cache low words, r9 holds remaining budget, r3/r12 are scratch.
 * All exits return the next PC in r0 and remaining budget in r1. */
/* Lazily committed. Both segments must remain in A32 branch range. */
enum { JIT_BYTES=28*1024*1024, TRAMPOLINE_BYTES=128, COLD_BASE=12*1024*1024,
       JIT_PAGES=4096, ICACHE_SIZE=65536, ICACHE_MASK=ICACHE_SIZE-1,
       HEAT=8, MAX_OPS=48, NREGS=6, GROUP=16, BUDGET=0x40000000, PROLOGUE=3 };
_Static_assert((ICACHE_SIZE%(PAGE/4))==0,"icache page alignment");
static const B gpr_reg[NREGS]={4,5,6,7,8,11};
static inline W slot_idx(W r){return r==11?5:r-4;}
typedef struct { W offset,cold_offset,overwrite,order; uint16_t counter,fin,foverwrite; B kind,pad; B heat,n,fp,loads,s32,input[NREGS]; } ArmEntry;
typedef struct { ArmEntry slots[PAGE/4]; } ArmPage;
typedef struct { W patch_off,unlinked_word,linked_word; uint16_t dest_page; B state,pad; W prev; } XEdge;
static W targets[RAM/PAGE];
typedef struct { W pc_off,stub_off; } FaultEntry;
enum { EDGE_BASE=RAM/PAGE, PROFILE_BLOCKS=32768, NORMAL_ORDER=0|(1<<3)|(2<<6)|(3<<9)|(4<<12)|(5<<15) };
typedef struct { W pc,target; } ICacheEntry;
typedef struct {
    ICacheEntry *icache;
    W *epochs;
    W stats[3];
    void (*div_fn)(State *,W,W);
    void (*divu_fn)(State *,W,W);
    int (*matrix_fn)(State *,W,W,W);
    int (*mi_write_fn)(State *,W,W);
} JitRuntime;
_Static_assert(offsetof(JitRuntime,epochs)==4 && offsetof(JitRuntime,stats)==8 &&
               offsetof(JitRuntime,div_fn)==20 && offsetof(JitRuntime,divu_fn)==24 &&
               offsetof(JitRuntime,matrix_fn)==28 && offsetof(JitRuntime,mi_write_fn)==32,"JitRuntime layout");
static void jit_div(State *st,W x,W y){
    if(!y){st->lo=(I)x<0?1:~0ull;st->hi=sx(x);}
    else if(x==0x80000000u&&y==~0u){st->lo=sx(x);st->hi=0;}
    else{st->lo=(I)x/(I)y;st->hi=(I)x%(I)y;}
    st->wide&=~1u;
}
static void jit_divu(State *st,W x,W y){
    st->lo=y?x/y:~0ull;st->hi=y?x%y:x;
    st->wide&=~1u;
}
static int jit_matrix_run(State *st,W pc,W k,W rem);
static int jit_mi_write(State *st,W val,W next_pc){
    W mask=st->io[3][3],cmd=val;
    for(int i=0;i<6;i++,cmd>>=2){
        if((cmd&3)==1)mask&=~(1u<<i);
        if((cmd&3)==2)mask|=1u<<i;
    }
    st->io[3][3]=mask;
    st->cp[13]=(st->cp[13]&~1024u)|((st->io[3][2]&mask)?1024u:0u);
    if((st->cp[12]&7)==1&&(st->cp[12]&st->cp[13]&0xff00u)){
        st->cp[13]&=0xff00u;st->cp[14]=next_pc;st->cp[12]|=2u;
        return 1;
    }
    return 0;
}
static W epochs[EDGE_BASE+2*PROFILE_BLOCKS];
static ICacheEntry icache[ICACHE_SIZE];
static JitRuntime jit_rt={.icache=icache,.epochs=epochs,.div_fn=jit_div,.divu_fn=jit_divu,.matrix_fn=jit_matrix_run,.mi_write_fn=jit_mi_write};
static int collect_edges,rank_entries,jit_wide_mode;
static W fused_checks,elided_stores;
static B slow_pc_bits[RAM/32];
static W fault_pc[2048];
static B fault_cnt[2048];
static inline int is_slow_pc(W pc){
    W idx=(pc-BASE)>>2;
    return idx<RAM/4&&((slow_pc_bits[idx>>3]>>(idx&7))&1);
}
static inline void mark_slow_pc(W pc){
    W idx=(pc-BASE)>>2;
    if(idx<RAM/4)slow_pc_bits[idx>>3]|=(B)(1u<<(idx&7));
}
typedef struct {
    W words[2048],size,pc,fp,next[2],exit_pc;
    W cold[4096],cold_size,exits;
    struct { W at,cond,offset; } patch[2*(MAX_OPS+8)];
    struct { W at,stub_off; } faults[MAX_OPS+8];
    W fault_n;
    W live,modified,barrier,fblocked;
    U proven;
    int tag[NREGS];
    unsigned pending,signed_low;
    W known_signed,kvalid,kval[32];
    W ops[MAX_OPS+2],op_end,cur_n;
    ArmEntry *entry,*target[2];
    W remote[2],span,align,in_run,blocked,reuse;
    I step,run_lo;
    W fix[2],likely_branch,cold_tramp[MAX_OPS+8],cold_tramp_n,main_tramp[8],main_tramp_n,xpatch[2],xcold[2],xcost[2],xvalid[2];
    W br_taken,br_fall;
    B br_mode,br_cond,likely,use_icache,s32_mode,jr_reg,has_fp;
    struct { int tag[NREGS]; unsigned pending,signed_low; W live,modified; } lsnap;
} Emitter;
enum { EQ=0,NE=1,CS=2,CC=3,HI=8,GE=10,LT=11,GT=12,LE=13,AL=14 };
static void emit(Emitter *e,W op){
    if(e->size<sizeof e->words/4)e->words[e->size++]=op;
}
static void constant(Emitter *e,W r,W v){
    if(v<=255)emit(e,0xe3a00000|(r<<12)|v);
    else if(~v<=255)emit(e,0xe3e00000|(r<<12)|~v);
    else{
        emit(e,0xe3000000|(r<<12)|((v&0xf000)<<4)|(v&4095));
        if(v>>16)emit(e,0xe3400000|(r<<12)|((v>>12)&0xf0000)|((v>>16)&4095));
    }
}
static void mov(Emitter *e,W dst,W src){
    if(dst!=src)emit(e,0xe1a00000|(dst<<12)|src);
}
// A signed 32-bit result needs only its low word until the backing
// register is exposed. Use r3 for spills.
static void spill(Emitter *e,W i){
    W r=gpr_reg[i],off=e->tag[i]*8;
    emit(e,0xe5800000|(r<<12)|off);
    if(!e->s32_mode&&(e->signed_low&(1u<<i))){
        emit(e,0xe1a03fc0|r);
        emit(e,0xe5803004|off);
    }
}
static void writeback(Emitter *e){
    for(W i=0;i<NREGS;i++)if(e->pending&(1u<<i))spill(e,i);
}
static void op_regs(W op,W *r1,W *r2,W *w){
    W maj=op>>26,s=op>>21&31,t=op>>16&31,d=op>>11&31,f=op&63;
    *r1=*r2=*w=0;
    if(!maj){
        if(f<4){*r1=t;*w=d;}
        else if(f==8||f==9){*r1=s;if(f==9)*w=d;}
        else if(f==16||f==18){*w=d;}
        else if(f==17||f==19){*r1=s;}
        else if(f==24||f==25||f==26||f==27){*r1=s;*r2=t;}
        else if(f!=15){*r1=s;*r2=t;*w=d;}
    }else if(maj==15){*w=t;}
    else if(maj>=8&&maj<=14){*r1=s;*w=t;}
    else if(maj==16&&s==0)*w=t;
    else if(maj==16&&s==4)*r1=t;
    else if(maj==17){W fmt=op>>21&31;if(fmt==0||fmt==2)*w=t;else if(fmt==4||fmt==6)*r1=t;}
    else if(maj==4||maj==5||maj==20||maj==21){*r1=s;*r2=t;}
    else if(maj==1||maj==6||maj==7||maj==22||maj==23){*r1=s;if(maj==1&&(t&16))*w=31;}
    else if(maj==3){*w=31;}
    else if(maj>=32){
        *r1=s;
        if(maj&8){if(maj!=49&&maj!=53&&maj!=57&&maj!=61)*r2=t;}
        else if(maj!=49&&maj!=53)*w=t;
    }
}
static W evict_score(const Emitter *e,W slot){
    W id=(W)e->tag[slot],dirty_bit=(e->pending>>slot)&1u,dist=1000;
    for(W j=e->cur_n+1;j<e->op_end;j++){
        W r1,r2,w;op_regs(e->ops[j],&r1,&r2,&w);
        if(r1==id||r2==id){dist=j;break;}
        if(w==id){dist=dirty_bit?j:500+j;break;}
    }
    return dist*2+(dirty_bit?0:1);
}
static W cached(Emitter *e,W id,W pin_mask,int read){
    for(W i=0;i<NREGS;i++)if(e->tag[i]==(int)id)return gpr_reg[i];
    W victim=NREGS,best=0;
    for(W pos=0;pos<NREGS;pos++){
        W i=(e->entry->order>>(3*pos))&7;
        if(e->tag[i]<0){victim=i;break;}
        if(pin_mask&(1u<<i))continue;
        W score=evict_score(e,i);
        if(victim==NREGS||score>best){best=score;victim=i;}
    }
    W i=victim,r=gpr_reg[i];
    if(e->pending&(1u<<i)){
        spill(e,i);
        e->pending&=~(1u<<i);e->signed_low&=~(1u<<i);
    }else if(e->s32_mode&&e->tag[i]>0){
        e->blocked|=1u<<e->tag[i];
    }
    // Hoist only the first read of a previously unused host register.
    // An incoming edge supplies these inputs and skips the load prefix.
    if(read&&e->tag[i]<0){
        e->entry->input[i]=id+1;
        e->entry->loads++;
        read=0;
    }
    e->tag[i]=id;
    if(e->s32_mode)e->signed_low|=1u<<i;
    if(read){
        e->blocked|=1u<<id;
        if(id)emit(e,0xe5900000|(r<<12)|(id*8));
        else constant(e,r,0);
    }
    return r;
}
static int is_signed(const Emitter *e,W id,W *reg_out){
    if(!id){if(reg_out)*reg_out=0;return 1;}
    if(e->s32_mode){
        if(reg_out)for(W i=0;i<NREGS;i++)if(e->tag[i]==(int)id){*reg_out=gpr_reg[i];break;}
        return 1;
    }
    for(W i=0;i<NREGS;i++)if(e->tag[i]==(int)id){
        if(reg_out)*reg_out=gpr_reg[i];
        return (e->signed_low&(1u<<i))!=0;
    }
    return (e->known_signed&(1u<<id))!=0;
}
static void high(Emitter *e,W dst,W id){
    if(!id){constant(e,dst,0);return;}
    for(W i=0;i<NREGS;i++)if((e->signed_low&(1u<<i))&&e->tag[i]==(int)id){
        emit(e,0xe1a00fc0|(dst<<12)|gpr_reg[i]);return;
    }
    e->blocked|=1u<<id;
    emit(e,0xe5900004|(dst<<12)|(id*8));
}
static W arm_bit_imm(W id){
    W rot=((32-(id&~1u))>>1)&15u;
    return (rot<<8)|((id&1u)?2u:1u);
}
static void save_reg(Emitter *e,W id,W lo,int sign){
    if(!id)return;
    // Only prefix inputs can be forwarded without a backing store.
    // A prior reload, high-half read or possible side exit needs that store.
    e->entry->overwrite|=(1u<<id)&~e->blocked;
    W bit=1u<<slot_idx(lo);
    e->pending|=bit;
    if(sign){
        e->signed_low|=bit;
        e->known_signed|=1u<<id;
    }else{
        e->signed_low&=~bit;
        e->known_signed&=~(1u<<id);
        emit(e,0xe5803004|(id*8));
        // Keep m.wide accurate for non-sign-extended 64-bit results (ld/lwu/etc.)
        // so later s32_mode blocks and jit_sync_s32() never clobber their upper half.
        emit(e,0xe1530fc0|lo); // cmp r3,lo,asr #31
        emit(e,0x1590c000|offsetof(State,wide)); // ldrne r12,[r0,#wide]
        emit(e,0x138cc000|arm_bit_imm(id)); // orrne r12,r12,#(1u<<id)
        emit(e,0x1580c000|offsetof(State,wide)); // strne r12,[r0,#wide]
    }
}
// Even FPRs f0..f30 map to s4..s19 (s16..s19 are callee-saved d8..d9).
static W lane(W f){return !(f&1)?4+f/2:0;}
static W vd(W r){return ((r&1)<<22)|((r>>1)<<12);}
static W vm(W r){return ((r&1)<<5)|(r>>1);}
static W vn(W r){return ((r&1)<<7)|((r>>1)<<16);}
static W fp_transfer(W r,int load){
    return (load?0xed900a00:0xed800a00)|vd(r)|(offsetof(State,f)/4+2*(r-4));
}
static void fp_mask(Emitter *e,W mask,int load){
    while(mask){
        emit(e,fp_transfer(4+__builtin_ctz(mask),load));
        mask&=mask-1;
    }
}
static void fp_read(Emitter *e,W r){
    W bit=1u<<(r-4);
    if(e->live&bit)return;
    e->fblocked|=bit;
    if(e->barrier)emit(e,fp_transfer(r,1));
    else e->entry->fin|=bit;
    e->live|=bit;
}
static void fp_write(Emitter *e,W r){
    W bit=1u<<(r-4);
    e->entry->foverwrite|=bit&~e->fblocked;
    e->live|=bit;e->modified|=bit;
}
static void fp_sync(Emitter *e){
    fp_mask(e,e->modified,0);
    e->fblocked|=0xffffu;
    e->modified=e->live=0;e->barrier=1;
}
static W prefix(const ArmEntry *a){
    return PROLOGUE+a->loads+__builtin_popcount(a->fin);
}
static void emit_jr_target(Emitter *e,W dst){
    if(e->jr_reg){
        for(W i=0;i<NREGS;i++)if(e->tag[i]==(int)e->jr_reg){
            mov(e,dst,gpr_reg[i]);return;
        }
        emit(e,0xe5900000|(dst<<12)|(e->jr_reg*8));
    }else emit(e,dst==0?0xe59d0010:0xe59d3010);
}
static void leave(Emitter *e,W n,W pc){
    e->blocked=~0u;e->fblocked=0xffffu;
    fp_mask(e,e->modified,0);
    // A side exit is conditional. The continuing path still owns its values.
    writeback(e);
    emit(e,0xe2491000|n); // sub r1,r9,#n
    if(pc)constant(e,0,pc);else emit_jr_target(e,0);
    emit(e,0xecbd8b04); // vpop {d8-d9}
    emit(e,0xe8bd8ff8); // pop {r3,r4-r11,pc}
}
static void skip_to_here(Emitter *e,W pos,W cond){
    if(pos>=sizeof e->words/4)return;
    e->words[pos]=(cond<<28)|0x0a000000|(e->size-pos-2);
}
static void add_patch(Emitter *e,W at,W cond,W offset){
    if(e->exits>=sizeof e->patch/sizeof e->patch[0]){
        e->size=sizeof e->words/4;
        return;
    }
    e->patch[e->exits++]=(__typeof__(e->patch[0])){at,cond,offset};
}
static W cold_stub(Emitter *e,W n,W pc,int indirect){
    W first=e->size,off=e->cold_size;
    if(indirect){
        fp_mask(e,e->modified,0);
        writeback(e);
        emit(e,0xe2499000|n); // sub r9,r9,#n
        if(pc)constant(e,3,pc);else emit_jr_target(e,3);
        W tramp=e->size;emit(e,0);
        if(e->cold_tramp_n>=sizeof e->cold_tramp/sizeof e->cold_tramp[0]){
            e->size=sizeof e->words/4;
            return off;
        }
        e->cold_tramp[e->cold_tramp_n++]=off+(tramp-first);
    }else leave(e,n,pc);
    W len=e->size-first;
    if(e->size>=sizeof e->words/4||e->cold_size+len>sizeof e->cold/4){
        e->size=sizeof e->words/4;
        return off;
    }
    memcpy(e->cold+e->cold_size,e->words+first,len*4);
    e->cold_size+=len;e->size=first;
    return off;
}
// Keep register recovery and decoder returns off the straight-line path.
// Build the stub while the allocation still describes this exact exit.
static void adjust(Emitter *e,W dst,W src,I delta);
static void fault_stub(Emitter *e,W at,W n,W pc,int slot,I dlo,I dhi){
    W first=e->size,off=e->cold_size;
    if(slot){
        if(e->br_mode==1){
            constant(e,12,e->br_fall);
            constant(e,3,e->br_taken);
            emit(e,(e->br_cond<<28)|0x01a0c003);
        }else if(e->br_taken)constant(e,12,e->br_taken);
        else emit(e,0xe59dc010);
        emit(e,0xe580c000|offsetof(State,delay));
    }
    if(dlo<=dhi){
        adjust(e,12,10,dlo);
        emit(e,0xe7ee345c);
        emit(e,0xe7c22003); // strb r2,[r2,r3] (dirty low byte is 1)
        if((dhi>>8)!=(dlo>>8)||dhi>dlo){
            adjust(e,12,10,dhi);
            emit(e,0xe7ee345c);
            emit(e,0xe7c22003);
        }
    }
    leave(e,n,pc);
    W len=e->size-first;
    if(e->size>=sizeof e->words/4||e->cold_size+len>sizeof e->cold/4||
       e->fault_n>=sizeof e->faults/sizeof e->faults[0]){
        e->size=sizeof e->words/4;
        return;
    }
    memcpy(e->cold+e->cold_size,e->words+first,len*4);
    e->cold_size+=len;e->size=first;
    e->faults[e->fault_n++]=(__typeof__(e->faults[0])){at,off};
}
static void side_exit(Emitter *e,W guard,W cond,W n,W pc,int slot,W bounds){
    W first=e->size;
    if(slot){
        emit(e,0xe59dc010); // ldr r12,[sp,#16]
        emit(e,0xe580c000|offsetof(State,delay));
    }
    leave(e,n,pc);
    W len=e->size-first;
    if(e->size>=sizeof e->words/4||e->cold_size+len>sizeof e->cold/4||
       e->exits+2>sizeof e->patch/sizeof e->patch[0]){
        e->size=sizeof e->words/4;
        return;
    }
    if(bounds!=guard)e->patch[e->exits++]=(__typeof__(e->patch[0])){bounds,CS,e->cold_size};
    e->patch[e->exits++]=(__typeof__(e->patch[0])){guard,cond,e->cold_size};
    memcpy(e->cold+e->cold_size,e->words+first,len*4);
    e->cold_size+=len;e->size=first;
}
static void adjust(Emitter *e,W dst,W src,I delta){
    if(!delta)mov(e,dst,src);
    else if(delta>=-255&&delta<=255)
        emit(e,(delta<0?0xe2400000:0xe2800000)|(src<<16)|(dst<<12)|(W)abs(delta));
    else{
        constant(e,12,(W)delta);
        emit(e,0xe080000c|(src<<16)|(dst<<12));
    }
}
/* Compare complete 64-bit operands. Subtract the low words before the
 * high halves so the final C and V flags include the low-word borrow. */
static void compare(Emitter *e,W a,W b,W s,W t,int equality){
    if(is_signed(e,s,NULL)&&is_signed(e,t,NULL)){
        emit(e,0xe1500000|(a<<16)|b);return;
    }
    high(e,3,s);high(e,12,t);
    emit(e,0xe1500000|(a<<16)|b);
    emit(e,equality?0x0153000c:0xe0d3300c); // cmpeq r3,r12 or sbcs r3,r3,r12
}
static int memory_op(W major){
    switch(major){
    case 32:case 33:case 35:case 36:case 37:case 39:
    case 40:case 41:case 43:case 49:case 53:case 55:case 57:case 61:case 63:return 1;
    default:return 0;
    }
}
static W width(W major){
    if(major>=48&&(major&3)==1)return major&4?8:4;
    return major>=55?8:(major&3)==3?4:(major&1)?2:1;
}
static int fastmem_ok(const Emitter *e,W op,W pc){
    if(!fastmem_active)return 0;
    W major=op>>26,bytes=width(major);
    if(bytes>8||is_slow_pc(pc))return 0;
    W s=op>>21&31;
    if(e->kvalid&(1u<<s)){
        W vaddr=e->kval[s]+(int16_t)op;
        W phys=vaddr&0x1fffffff;
        if((vaddr>>30)!=2||(phys&(bytes-1))||phys>RAM-bytes)return 0;
    }
    return 1;
}
static void memory(Emitter *e,W op,W n,int slot,I dlo,I dhi,int last_store){
    W major=op>>26,s=op>>21&31,t=op>>16&31;
    /* A paired LWL/LWR is a single unaligned load only inside direct
     * RAM. Check all four bytes before either guest instruction commits. */
    int pair_load=(major==34||major==42);
    if(major==34)major=35;
    else if(major==42)major=43;
    int store=major&8;
    int fp=major>=48&&(major&3)==1;
    W bytes=width(major);
    int use_fastmem=!pair_load&&fastmem_ok(e,op,e->pc+4*n);
    int ptr_mode=e->in_run||(fastmem_active&&!use_fastmem);
    W addr_reg=10;
    if(use_fastmem){
        if(e->in_run){
            if(!e->reuse){
                if(s){
                    W base=cached(e,s,0,1);
                    adjust(e,10,base,e->run_lo);
                }else constant(e,10,(W)e->run_lo);
                emit(e,0xe081a00a);
            }
        }else if(s){
            W base=cached(e,s,0,1);
            if((int16_t)op)adjust(e,10,base,(int16_t)op);
            else addr_reg=base;
        }else constant(e,10,(W)(int16_t)op);
        W off=e->in_run?(W)((int16_t)op-e->run_lo):0;
        if(bytes==8){
            // Guard alignment so 8-byte fastmem accesses never straddle a 4 KiB OS page.
            W chk_reg=e->in_run?10:addr_reg;
            if(e->in_run&&off)emit(e,0xe31a0007); // base checked; run offsets remain 8-byte aligned
            else emit(e,0xe3100007|(chk_reg<<16)); // tst chk_reg,#7
            W unalign=e->size;emit(e,0);
            side_exit(e,unalign,NE,n,e->pc+4*n,slot,unalign);
            W p_reg=e->in_run?10:3;
            if(fp){
                if(!e->in_run)emit(e,0xe0813000|addr_reg); // add r3,r1,addr_reg
                e->fp=1;
                W first=offsetof(State,f)+4*(t&30);
                W r=lane(t&30),bit=r?1u<<(r-4):0;
                if(store){
                    // Block predecessor VFP forwarding elision so State.f[t] is always up to date.
                    if(bit){
                        e->fblocked|=bit;
                        if(e->modified&bit){emit(e,fp_transfer(r,0));e->modified&=~bit;}
                    }
                    emit(e,0xe590c000|(first+4));emit(e,0xe6bfcf3c);
                    fault_stub(e,e->size,n,e->pc+4*n,slot,dlo,dhi);
                    emit(e,0xe580c000|(p_reg<<16)|off);
                    emit(e,0xe590c000|first);emit(e,0xe6bfcf3c);
                    emit(e,0xe580c000|(p_reg<<16)|(off+4));
                }else{
                    fault_stub(e,e->size,n,e->pc+4*n,slot,dlo,dhi);
                    emit(e,0xe590c000|(p_reg<<16)|off);emit(e,0xe6bfcf3c);
                    emit(e,0xe580c000|(first+4));
                    emit(e,0xe590c000|(p_reg<<16)|(off+4));emit(e,0xe6bfcf3c);
                    emit(e,0xe580c000|first);
                    if(bit){
                        e->fblocked|=bit;
                        emit(e,fp_transfer(r,1));
                        e->live|=bit;e->modified&=~bit;
                    }
                }
            }else if(store){
                W pin=(addr_reg!=10)?(1u<<slot_idx(addr_reg)):0;
                W b=t?cached(e,t,pin,1):0;
                if(!t)constant(e,12,0);
                else{high(e,12,t);emit(e,0xe6bfcf3c);}
                if(!e->in_run)emit(e,0xe0813000|addr_reg); // add r3,r1,addr_reg after cached/high
                fault_stub(e,e->size,n,e->pc+4*n,slot,dlo,dhi);
                emit(e,0xe580c000|(p_reg<<16)|off);
                if(t)emit(e,0xe6bfcf30|b);
                emit(e,0xe580c000|(p_reg<<16)|(off+4));
            }else if(t){
                W dst=cached(e,t,0,0);
                if(!e->in_run)emit(e,0xe0813000|addr_reg); // add r3,r1,addr_reg after cached
                fault_stub(e,e->size,n,e->pc+4*n,slot,dlo,dhi);
                emit(e,0xe590c000|(p_reg<<16)|off);
                emit(e,0xe5900000|(p_reg<<16)|(dst<<12)|(off+4));
                emit(e,0xe6bf3f3c); // rev r3,r12 (high word for save_reg)
                emit(e,0xe6bf0f30|(dst<<12)|dst);
                save_reg(e,t,dst,0);
                e->kvalid&=~(1u<<t);
            }else{
                if(!e->in_run)emit(e,0xe0813000|addr_reg);
                fault_stub(e,e->size,n,e->pc+4*n,slot,dlo,dhi);
                emit(e,0xe590c000|(p_reg<<16)|off);
            }
            if(store){
                if(!e->in_run){
                    emit(e,0xe7ee3450|addr_reg);
                    emit(e,0xe7c22003);
                }else if(last_store){
                    emit(e,0xe7ee345a);
                    emit(e,0xe7c22003);
                    if(e->span>1){
                        adjust(e,3,10,e->span-1);
                        emit(e,0xe7ee3453);
                        emit(e,0xe7c22003);
                    }
                }
            }
            return;
        }
        if(fp){
            e->fp=1;
            W first=offsetof(State,f)+4*t;
            W r=lane(t);
            if(r){
                W move=0xee00ca10|((r>>1)<<16)|((r&1)<<7);
                if(store){
                    fp_read(e,r);emit(e,move|0x100000);
                    emit(e,0xe6bfcf3c);
                    fault_stub(e,e->size,n,e->pc+4*n,slot,dlo,dhi);
                    emit(e,e->in_run?(0xe58a0000|(12<<12)|off):(0xe781c000|addr_reg));
                }else{
                    fault_stub(e,e->size,n,e->pc+4*n,slot,dlo,dhi);
                    emit(e,e->in_run?(0xe59a0000|(12<<12)|off):(0xe791c000|addr_reg));
                    emit(e,0xe6bfcf3c);
                    emit(e,move);fp_write(e,r);
                }
            }else{
                fp_sync(e);
                if(store){
                    emit(e,0xe590c000|first);emit(e,0xe6bfcf3c);
                    fault_stub(e,e->size,n,e->pc+4*n,slot,dlo,dhi);
                    emit(e,e->in_run?(0xe58a0000|(12<<12)|off):(0xe781c000|addr_reg));
                }else{
                    fault_stub(e,e->size,n,e->pc+4*n,slot,dlo,dhi);
                    emit(e,e->in_run?(0xe59a0000|(12<<12)|off):(0xe791c000|addr_reg));
                    emit(e,0xe6bfcf3c);emit(e,0xe580c000|first);
                }
            }
        }else if(store){
            W pin=(addr_reg!=10)?(1u<<slot_idx(addr_reg)):0;
            W b=t?cached(e,t,pin,1):0;
            if(!t){constant(e,12,0);b=12;}
            else if(bytes==2){emit(e,0xe6bfcfb0|b);b=12;}
            else if(bytes==4){emit(e,0xe6bfcf30|b);b=12;}
            fault_stub(e,e->size,n,e->pc+4*n,slot,dlo,dhi);
            if(e->in_run){
                if(bytes==1)emit(e,0xe5ca0000|(b<<12)|off);
                else if(bytes==2)emit(e,0xe1ca00b0|(b<<12)|((off&0xf0)<<4)|(off&15));
                else emit(e,0xe58a0000|(b<<12)|off);
            }else{
                if(bytes==1)emit(e,0xe7c10000|(b<<12)|addr_reg);
                else if(bytes==2)emit(e,0xe18100b0|(b<<12)|addr_reg);
                else emit(e,0xe7810000|(b<<12)|addr_reg);
            }
        }else{
            int existing=-1;
            if(t&&bytes==1)for(W i=0;i<NREGS;i++)if(e->tag[i]==(int)t){existing=i;break;}
            W rload=(t&&bytes==1&&existing>=0)?gpr_reg[existing]:12;
            fault_stub(e,e->size,n,e->pc+4*n,slot,dlo,dhi);
            if(e->in_run){
                if(bytes==1)emit(e,major==32?(0xe1da00d0|(rload<<12)|((off&0xf0)<<4)|(off&15))
                                            :(0xe5da0000|(rload<<12)|off));
                else if(bytes==2)emit(e,0xe1da00b0|(12<<12)|((off&0xf0)<<4)|(off&15));
                else emit(e,0xe59a0000|(12<<12)|off);
            }else{
                if(bytes==1)emit(e,(major==32?0xe19100d0:0xe7d10000)|(rload<<12)|addr_reg);
                else if(bytes==2)emit(e,0xe19100b0|(12<<12)|addr_reg);
                else emit(e,0xe7910000|(12<<12)|addr_reg);
            }
            if(t){
                W dst=existing>=0?gpr_reg[existing]:cached(e,t,0,0);
                if(bytes==1)mov(e,dst,rload);
                else if(bytes==2)emit(e,(major==33?0xe6ff0fbc:0xe6bf0fbc)|(dst<<12));
                else emit(e,0xe6bf0f3c|(dst<<12));
                if(major==39)constant(e,3,0);
                save_reg(e,t,dst,major!=39);
                e->kvalid&=~(1u<<t);
            }
        }
        if(store){
            if(!e->in_run){
                emit(e,0xe7ee3450|addr_reg);
                emit(e,0xe7c22003);
            }else if(last_store){
                emit(e,0xe7ee345a);
                emit(e,0xe7c22003);
                if(e->span>1){
                    adjust(e,3,10,e->span-1);
                    emit(e,0xe7ee3453);
                    emit(e,0xe7c22003);
                }
            }
        }
        return;
    }
    if(e->reuse){
        if(!ptr_mode)adjust(e,10,10,e->step);
        goto access_ram;
    }
    int kconst=0;
    if(e->kvalid&(1u<<s)){
        W vaddr=e->kval[s]+(int16_t)op-e->step;
        W phys=vaddr&0x1fffffff;
        W calign=e->align?e->align:bytes;
        W cspan=e->span>bytes?e->span:bytes;
        if((vaddr>>30)==2&&!(phys&(calign-1))&&phys<=RAM-cspan){
            constant(e,10,(fastmem_active&&!store)?0x20000000u+phys+(e->in_run?0:(W)e->step):phys);
            kconst=1;
        }
    }
    if(!kconst){
        if(s){
            W base=cached(e,s,0,1);
            adjust(e,10,base,(int16_t)op-e->step);
        }else constant(e,10,(W)((int16_t)op-e->step));
        // Both direct segments map to the first 8 MiB. Do not mask away
        // any other bit, even on a load into the guest zero register.
        emit(e,0xe3caa202); // bic r10,r10,#0x20000000
        emit(e,0xe24aa102); // sub r10,r10,#0x80000000
    }
    W mi_done=0,mi_done2=0;
    if(!kconst&&!fp&&bytes==4&&!e->in_run&&!slot&&is_slow_pc(e->pc+4*n)&&!(store&&(e->live&0x0fffu))){
        // Fast path for MI_INTR_MASK (0x0430000c) and SP_STATUS read (0x04040010); misses fall through.
        if(store){
            W mb=t?cached(e,t,0,1):0;
            constant(e,12,0x0430000cu);
            emit(e,0xe15a000c); // cmp r10,r12
            W not_mi=e->size;emit(e,0);
            emit(e,0xe92d4007); // push {r0,r1,r2,lr}
            if(t)mov(e,1,mb);else constant(e,1,0);
            constant(e,2,e->pc+4*(n+1));
            emit(e,0xe59d3048); // ldr r3,[sp,#72]
            emit(e,0xe5933000|offsetof(JitRuntime,mi_write_fn));
            emit(e,0xe12fff33); // blx r3
            emit(e,0xe1a0c000); // mov r12,r0
            emit(e,0xe8bd4007); // pop {r0,r1,r2,lr}
            emit(e,0xe35c0000); // cmp r12,#0
            W irq_fire=e->size;emit(e,0);
            side_exit(e,irq_fire,NE,n+1,BASE+0x180,0,irq_fire);
            mi_done=e->size;emit(e,0);
            skip_to_here(e,not_mi,NE);
        }else if(t){
            W dst=cached(e,t,0,0);
            constant(e,12,0x0430000cu);
            emit(e,0xe15a000c); // cmp r10,r12
            emit(e,0x05900000|(dst<<12)|offsetof(State,io[3][3])); // ldreq
            mi_done2=e->size;emit(e,0); // beq done
            constant(e,12,0x04040010u);
            emit(e,0xe15a000c); // cmp r10,r12
            W not_io=e->size;emit(e,0);
            emit(e,0xe5900000|(dst<<12)|offsetof(State,io[0][4]));
            mi_done=e->size;emit(e,0); // b done
            skip_to_here(e,not_io,NE);
        }
    }
    if(!kconst&&(slot||!(e->proven&(1ULL<<n)))){
        // Rotate alignment bits into the high end. One unsigned comparison
        // rejects both a misaligned address and a range outside direct RAM.
        W calign=e->align?e->align:bytes;
        W shift=__builtin_ctz(calign);
        if(shift)emit(e,0xe1a0306a|(shift<<7));
        W r=shift?3:10;
        if(e->span>(1u<<shift)){
            constant(e,12,((RAM-e->span)>>shift)+1);
            emit(e,0xe150000c|(r<<16));
        }else{
            static const W limit[]={0x502,0x501,0x602,0x601};
            emit(e,0xe3500000|(r<<16)|limit[shift]);
        }
        W bounds=e->size;
        if(store)emit(e,0);
        if(store){
            // Any write to a page carrying valid JIT code exits before modifying RAM.
            emit(e,0xe7d2342a); // ldrb r3,[r2,r10,lsr #8]
            emit(e,0xe3130080); // tst r3,#128
            if(e->span>bytes||e->align<bytes){
                adjust(e,12,10,e->span-1);
                emit(e,0x07d2342c); // ldrbeq r3,[r2,r12,lsr #8]
                emit(e,0x03130080); // tsteq r3,#128
            }
        }
        W pass=e->size;emit(e,0);
        side_exit(e,pass,store?NE:CS,n,e->pc+4*n,slot,bounds);
    }else if(store&&!(e->proven&(1ULL<<n))){
        emit(e,0xe7d2342a);
        emit(e,0xe3130080);
        if(e->span>bytes||e->align<bytes){
            adjust(e,12,10,e->span-1);
            emit(e,0x07d2342c);
            emit(e,0x03130080);
        }
        W pass=e->size;emit(e,0);
        side_exit(e,pass,NE,n,e->pc+4*n,slot,pass);
    }
    if(store){
        emit(e,0xe7c2242a); // strb r2,[r2,r10,lsr #8] (dirty low byte is 1)
        if(e->span>bytes||e->align<bytes)emit(e,0xe7c2242c);
    }
    if(fastmem_active){
        if(!store){
            if(!kconst){
                emit(e,0xe28aa202); // add r10,r10,#0x20000000
                if(!e->in_run&&e->step)adjust(e,10,10,e->step);
            }
        }else{
            emit(e,0xe5903000|offsetof(State,ram));
            emit(e,0xe083a00a);
            if(!e->in_run&&e->step)adjust(e,10,10,e->step);
        }
    }else if(e->in_run)emit(e,0xe081a00a); // add r10,r1,r10
    else if(e->step)adjust(e,10,10,e->step);
access_ram:
    ;
    W off=e->in_run?(W)((int16_t)op-e->run_lo):0;
    if(fp){
        // Paired registers store the low word in the even register.
        e->fp=1;
        W first=offsetof(State,f)+4*(bytes==8?t&30:t);
        W r=lane(t);
        if(bytes==4&&r){
            W move=0xee00ca10|((r>>1)<<16)|((r&1)<<7);
            if(store){
                fp_read(e,r);emit(e,move|0x100000);
                emit(e,0xe6bfcf3c);
                emit(e,ptr_mode?(0xe58a0000|(12<<12)|off):0xe781c00a);
            }else{
                emit(e,ptr_mode?(0xe59a0000|(12<<12)|off):0xe791c00a);
                emit(e,0xe6bfcf3c);
                emit(e,move);fp_write(e,r);
            }
            return;
        }
        if(bytes==8)fp_sync(e);
        if(!ptr_mode&&bytes==8)emit(e,0xe081300a);
        for(W i=0;i<bytes;i+=4){
            W foff=first+bytes-4-i;
            W rmem=ptr_mode?(0xe59a0000|(12<<12)|(off+i))
                           :(bytes==4?0xe791c00a:0xe593c000|i);
            W wmem=ptr_mode?(0xe58a0000|(12<<12)|(off+i))
                           :(bytes==4?0xe781c00a:0xe583c000|i);
            emit(e,store?0xe590c000|foff:rmem);
            emit(e,0xe6bfcf3c); // rev r12,r12
            emit(e,store?wmem:0xe580c000|foff);
        }
    }else if(store){
        W b=t?cached(e,t,0,1):0;
        if(!t){
            constant(e,12,0);
            if(ptr_mode){
                if(bytes==1)emit(e,0xe5ca0000|(12<<12)|off);
                else if(bytes==2)emit(e,0xe1ca00b0|(12<<12)|((off&0xf0)<<4)|(off&15));
                else{emit(e,0xe58a0000|(12<<12)|off);if(bytes==8)emit(e,0xe58a0000|(12<<12)|(off+4));}
            }else{
                if(bytes==1)emit(e,0xe7c1c00a);
                else if(bytes==2)emit(e,0xe181c0ba);
                else if(bytes==4)emit(e,0xe781c00a);
                else{emit(e,0xe081300a);emit(e,0xe583c000);emit(e,0xe583c004);}
            }
        }else if(ptr_mode){
            if(bytes==1)emit(e,0xe5ca0000|(b<<12)|off);
            else if(bytes==2){
                emit(e,0xe6bfcfb0|b);
                emit(e,0xe1ca00b0|(12<<12)|((off&0xf0)<<4)|(off&15));
            }else if(bytes==4){
                emit(e,0xe6bfcf30|b);emit(e,0xe58a0000|(12<<12)|off);
            }else{
                high(e,12,t);emit(e,0xe6bfcf3c);emit(e,0xe58a0000|(12<<12)|off);
                emit(e,0xe6bfcf30|b);emit(e,0xe58a0000|(12<<12)|(off+4));
            }
        }else{
            if(bytes==1)emit(e,0xe7c1000a|(b<<12));
            else if(bytes==2){
                emit(e,0xe6bfcfb0|b);emit(e,0xe181c0ba);
            }else if(bytes==4){
                emit(e,0xe6bfcf30|b);emit(e,0xe781c00a);
            }else{
                emit(e,0xe081300a); // add r3,r1,r10
                high(e,12,t);emit(e,0xe6bfcf3c);emit(e,0xe583c000);
                emit(e,0xe6bfcf30|b);emit(e,0xe583c004);
            }
        }
        if(mi_done)skip_to_here(e,mi_done,AL);
    }else if(t){
        W dst=cached(e,t,0,0);
        if(ptr_mode){
            if(bytes==1){
                emit(e,major==32?(0xe1da00d0|(dst<<12)|((off&0xf0)<<4)|(off&15))
                                :(0xe5da0000|(dst<<12)|off));
            }else if(bytes==2){
                emit(e,0xe1da00b0|(dst<<12)|((off&0xf0)<<4)|(off&15));
                emit(e,(major==33?0xe6ff0fb0:0xe6bf0fb0)|(dst<<12)|dst);
            }else if(bytes==4){
                emit(e,0xe59a0000|(dst<<12)|off);emit(e,0xe6bf0f30|(dst<<12)|dst);
            }else{
                emit(e,0xe59a0000|(12<<12)|off);emit(e,0xe59a0000|(dst<<12)|(off+4));
                emit(e,0xe6bf3f3c);emit(e,0xe6bf0f30|(dst<<12)|dst);
            }
        }else{
            if(bytes==1){
                emit(e,(major==32?0xe19100da:0xe7d1000a)|(dst<<12));
            }else if(bytes==2){
                emit(e,0xe19100ba|(dst<<12));
                emit(e,(major==33?0xe6ff0fb0:0xe6bf0fb0)|(dst<<12)|dst);
            }else if(bytes==4){
                emit(e,0xe791000a|(dst<<12));emit(e,0xe6bf0f30|(dst<<12)|dst);
            }else{
                emit(e,0xe081300a);
                emit(e,0xe593c000);emit(e,0xe5930004|(dst<<12));
                emit(e,0xe6bf3f3c);emit(e,0xe6bf0f30|(dst<<12)|dst);
            }
        }
        if(mi_done)skip_to_here(e,mi_done,AL);
        if(mi_done2)skip_to_here(e,mi_done2,EQ);
        if(major==39)constant(e,3,0);
        save_reg(e,t,dst,major!=39&&bytes!=8);
        e->kvalid&=~(1u<<t);
    }
}
static int plain(W op){
    W major=op>>26,f=op&63;
    /* Status, Cause and EPC are stable up to the next event or CP0 write.
       Count is time-dependent and must still materialize the cycle budget. */
    if(major==16){
        if((op&0xffe007ff)==0x40000000)return (op>>11&31)>=12&&(op>>11&31)<=14;
        if((op&0xffe0ffff)==0x40807000)return 1; // MTC0 EPC
        if((op&0xffe0ffff)==0x40806000)return (op>>16&31)!=0; // MTC0 Status
        return 0;
    }
    if(major==17){
        W fmt=op>>21&31;
        if(fmt==16||fmt==17){
            if(f==50||f==60||f==62||f==13)return 1;
            return fmt==16?(f<8||f==33||f==36):(f<=7||f==32);
        }
        return fmt==0||fmt==2||fmt==4||fmt==6||(fmt==20&&(f==32||f==33));
    }
    if(!major)return f==0||f==2||f==3||f==4||f==6||f==7||f==15||
                     (f>=16&&f<=19)||(f>=24&&f<=27)||
                     (f>=32&&f<=39)||f==42||f==43;
    return (major>=8&&major<=15)||major==47||memory_op(major);
}
static void cop1(Emitter *e,W op,W n,int slot){
    W fmt=op>>21&31,t=op>>16&31,s=op>>11&31,d=op>>6&31,f=op&63;
    W off=offsetof(State,f);
    e->fp=1;
    W x=lane(s),y=lane(t),z=lane(d);
    if(fmt==2){
        if(!t)return;
        W dst=cached(e,t,0,0);
        emit(e,0xe5900000|(dst<<12)|offsetof(State,fcsr));
        save_reg(e,t,dst,1);e->kvalid&=~(1u<<t);
        return;
    }
    if(fmt==6){
        W src=t?cached(e,t,0,1):0;
        if(!t){constant(e,12,0);src=12;}
        emit(e,0xe5800000|(src<<12)|offsetof(State,fcsr));
        return;
    }
    if(fmt==0&&x){
        if(!t)return;
        fp_read(e,x);
        W dst=cached(e,t,0,0);
        emit(e,0xee100a10|(dst<<12)|vn(x));
        save_reg(e,t,dst,1);e->kvalid&=~(1u<<t);
        return;
    }
    if(fmt==4&&x){
        W src=t?cached(e,t,0,1):0;
        if(!t){constant(e,12,0);src=12;}
        emit(e,0xee000a10|(src<<12)|vn(x));
        fp_write(e,x);
        return;
    }
    if(fmt==16&&f<4&&x&&y&&z){
        static const W arithmetic[]={0xee300a00,0xee300a40,0xee200a00,0xee800a00};
        fp_read(e,x);fp_read(e,y);
        emit(e,arithmetic[f]|vd(z)|vn(x)|vm(y));
        fp_write(e,z);
        return;
    }
    if(fmt==16&&(f==4||f==5||f==6||f==7)&&x&&z){
        static const W uops[]={0xeeb10ac0,0xeeb00ac0,0xeeb00a40,0xeeb10a40};
        fp_read(e,x);
        if(f!=6||x!=z)emit(e,uops[f-4]|vd(z)|vm(x));
        fp_write(e,z);
        return;
    }
    if(fmt==20&&f==32&&x&&z){
        fp_read(e,x);
        emit(e,0xeeb80ac0|vd(z)|vm(x));
        fp_write(e,z);
        return;
    }
    if(fmt==16&&(f==13||f==36)&&x&&z){
        fp_read(e,x);
        emit(e,0xee103a10|vn(x)); // vmov r3,sn
        if(f==36){
            emit(e,0xe590c000|offsetof(State,fcsr));
            emit(e,0xe31c0003); // tst r12,#3
            emit(e,0x0ebd0a40|vm(x)); // vcvtr.s32.f32 s2,sn (RN)
            W done_rm=e->size;emit(e,0);
            emit(e,0xe92d1008); // push {r3,r12}
            emit(e,0xe20cc003); // and r12,r12,#3
            emit(e,0xe35c0001); // cmp r12,#1 (RZ)
            emit(e,0x0ebd0ac0|vm(x)); // vcvt.s32.f32 s2,sn (always RZ)
            W done_rz=e->size;emit(e,0);
            emit(e,0xe35c0002); // cmp r12,#2 (RP vs RM)
            emit(e,0xeef1ca10); // vmrs r12,fpscr
            emit(e,0xe3ccc503); // bic r12,r12,#0x00c00000
            emit(e,0x038c3501); // orreq r3,r12,#0x00400000 (RP)
            emit(e,0x138c3502); // orrne r3,r12,#0x00800000 (RM)
            emit(e,0xeee13a10); // vmsr fpscr,r3
            emit(e,0xeebd0a40|vm(x)); // vcvtr.s32.f32 s2,sn
            emit(e,0xeee1ca10); // vmsr fpscr,r12
            skip_to_here(e,done_rz,EQ);
            emit(e,0xe8bd1008); // pop {r3,r12}
            skip_to_here(e,done_rm,EQ);
        }else emit(e,0xeebd0ac0|vm(x));
        emit(e,0xe1a0c083);emit(e,0xe35c049e);
        emit(e,0xee10ca10);emit(e,0x23e0c102);
        emit(e,0xe35304cf);emit(e,0x03a0c102);
        emit(e,0xee00ca10|vn(z));
        fp_write(e,z);
        return;
    }
    if(fmt==16&&f>=48&&x&&y){
        fp_read(e,x);fp_read(e,y);
        emit(e,0xeeb40a40|vd(x)|vm(y));
        emit(e,0xeef1fa10);
        emit(e,0xe5903000|offsetof(State,fcsr));
        emit(e,0xe3c33502);
        emit(e,f==50?0x03833502:f==60?0x43833502:0x93833502);
        emit(e,0xe5803000|offsetof(State,fcsr));
        return;
    }
    // Paired operations, conversions and odd transfers alias the same words.
    fp_sync(e);
    if(fmt==0){
        if(!t)return;
        W dst=cached(e,t,0,0);
        emit(e,0xe5900000|(dst<<12)|(off+s*4));save_reg(e,t,dst,1);
        e->kvalid&=~(1u<<t);
    }else if(fmt==4){
        W src=t?cached(e,t,0,1):0;
        if(!t){constant(e,12,0);src=12;}
        emit(e,0xe5800000|(src<<12)|(off+s*4));
    }else if(fmt==17&&f==13){
        emit(e,0xed900b00|(off/4+(s&30)));
        emit(e,0xeebd0bc0);
        emit(e,0xe5903000|(off+((s&30)+1)*4));
        constant(e,12,0x83c00000);
        emit(e,0xe15c0083);
        emit(e,0x8e10ca10);
        W bhi=e->size;emit(e,0);
        constant(e,12,0xc1e00000);
        emit(e,0xe153000c);
        emit(e,0xe3e0c102);
        W bne=e->size;emit(e,0);
        emit(e,0xe5903000|(off+(s&30)*4));
        emit(e,0xe3530602);
        emit(e,0x33a0c102);
        skip_to_here(e,bhi,HI);skip_to_here(e,bne,NE);
        emit(e,0xe580c000|(off+d*4));
    }else if(fmt==17||f==33||f>=48){
        // The guest's paired FPRs store the low half first, matching Dn.
        W wide=fmt==17;
        emit(e,(wide?0xed900b00:0xed900a00)|(off/4+(wide?s&30:s)));
        if(f>=48||f<=3)
            emit(e,(wide?0xed901b00:0xed901a00)|(off/4+(wide?t&30:t)));
        if(f>=48){
            emit(e,wide?0xeeb40b41:0xeeb40a41); // vcmp
            emit(e,0xeef1fa10); // vmrs APSR_nzcv,fpscr
            emit(e,0xe5903000|offsetof(State,fcsr));
            emit(e,0xe3c33502);
            // EQ, MI and LS all reject the unordered VFP flag pattern.
            emit(e,f==50?0x03833502:f==60?0x43833502:0x93833502);
            emit(e,0xe5803000|offsetof(State,fcsr));
        }else if(f==32){
            emit(e,0xeeb70bc0);
            emit(e,0xed800a00|(off/4+d));
        }else{
            static const W ops[]={0xee300b01,0xee300b41,0xee200b01,0xee800b01,
                                  0xeeb10bc0,0xeeb00bc0,0xeeb00b40,0xeeb10b40};
            emit(e,f==33?(fmt==20?0xeeb80bc0:0xeeb70ac0):ops[f]);
            emit(e,0xed800b00|(off/4+(d&30)));
        }
    }else if(fmt==16&&(f==13||f==36)){
        // VCVT/VCVTR.S32.F32. Override saturation and unordered results
        // to match the R4300 decoder, including -2^31.
        if(f==36){
            emit(e,0xe5903000|offsetof(State,fcsr));
            emit(e,0xe3130003);
            W fail=e->size;emit(e,0);
            side_exit(e,fail,NE,n,e->pc+4*n,slot,fail);
        }
        emit(e,0xed900a00|(off/4+s));
        emit(e,0xe5903000|(off+s*4));
        emit(e,f==36?0xeebd0a40:0xeebd0ac0);
        emit(e,0xe1a0c083);emit(e,0xe35c049e);
        emit(e,0xee10ca10);emit(e,0x23e0c102);
        emit(e,0xe35304cf);emit(e,0x03a0c102);
        emit(e,0xe580c000|(off+d*4));
    }else{
        static const W ops[]={0xee300a01,0xee300a41,0xee200a01,0xee800a01,
                              0xeeb10ac0,0xeeb00ac0,0,0xeeb10a40};
        emit(e,0xed900a00|(off/4+s));
        if(fmt==20)emit(e,0xeeb80ac0); // vcvt.f32.s32
        else{
            if(f<=3)emit(e,0xed901a00|(off/4+t));
            if(ops[f])emit(e,ops[f]);
        }
        emit(e,0xed800a00|(off/4+d));
    }
}
static void boolean(Emitter *e,W dst,W cond){
    constant(e,dst,0);
    emit(e,(cond<<28)|0x03a00001|(dst<<12));
}
static void straight(Emitter *e,W op,W n,int slot){
    W major=op>>26,s=op>>21&31,t=op>>16&31,f=op&63;
    W d=major?t:(op>>11&31),k=op>>6&31,imm=op&65535;
    if(memory_op(major)){memory(e,op,n,slot,1,0,0);return;}
    if(major==17){cop1(e,op,n,slot);return;}
    if(!major&&(f==26||f==27)){
        if(e->live&0x0fffu)fp_sync(e);
        W x=s?cached(e,s,0,1):0,y=t?cached(e,t,x?(1u<<slot_idx(x)):0,1):0;
        emit(e,0xe92d4007); // push {r0,r1,r2,lr}
        if(s)mov(e,1,x);else constant(e,1,0);
        if(t)mov(e,2,y);else constant(e,2,0);
        emit(e,0xe59d3048); // ldr r3,[sp,#72]
        emit(e,0xe5933000|(f==26?offsetof(JitRuntime,div_fn):offsetof(JitRuntime,divu_fn)));
        emit(e,0xe12fff33); // blx r3
        emit(e,0xe8bd4007); // pop {r0,r1,r2,lr}
        return;
    }
    if(!major&&(f==24||f==25)){
        W lo=offsetof(State,lo),hi=offsetof(State,hi);
        if(!s||!t){
            constant(e,3,0);
            emit(e,0xe5803000|lo);emit(e,0xe5803000|hi);
            emit(e,0xe5803004|lo);emit(e,0xe5803004|hi);
            return;
        }
        W x=cached(e,s,0,1),y=cached(e,t,1u<<slot_idx(x),1);
        emit(e,(f==24?0xe0cc3090:0xe08c3090)|(y<<8)|x);
        emit(e,0xe5803000|lo);emit(e,0xe580c000|hi);
        emit(e,0xe1a03fc3);emit(e,0xe1a0cfcc);
        emit(e,0xe5803004|lo);emit(e,0xe580c004|hi);
        return;
    }
    if(!major&&(f==17||f==19)){
        W off=f==17?offsetof(State,hi):offsetof(State,lo);
        if(!s){
            constant(e,3,0);
            emit(e,0xe5803000|off);emit(e,0xe5803004|off);
        }else{
            W src=cached(e,s,0,1);
            emit(e,0xe5800000|(src<<12)|off);
            high(e,3,s);emit(e,0xe5803004|off);
        }
        return;
    }
    if(major==16&&(op>>21&31)==4){
        W reg=(op>>11)&31;
        W src=t?cached(e,t,0,1):0;
        if(!t){constant(e,12,0);src=12;}
        if(reg==14){
            emit(e,0xe5800000|(src<<12)|(offsetof(State,cp)+14*4));
            return;
        }
        emit(e,0xe2003007|(src<<16));
        emit(e,0xe3530001);
        emit(e,0x13a0c000);
        emit(e,0x0590c000|(offsetof(State,cp)+13*4));
        emit(e,0x000cc000|src);
        if(e->has_fp){
            emit(e,0xe3100202|(src<<16));
            emit(e,0x038ccc01);
        }
        emit(e,0xe31c0cff);
        W fail=e->size;emit(e,0);
        side_exit(e,fail,NE,n,e->pc+4*n,slot,fail);
        emit(e,0xe5800000|(src<<12)|(offsetof(State,cp)+12*4));
        return;
    }
    if(!d||major==47||(!major&&f==15))return;
    if(major==16){
        W dst=cached(e,d,0,0),off=offsetof(State,cp)+4*((op>>11)&31);
        emit(e,0xe5900000|(dst<<12)|off);
        save_reg(e,d,dst,1);e->kvalid&=~(1u<<d);
        return;
    }
    if(!major&&(f==16||f==18)){
        W dst=cached(e,d,0,0),off=f==16?offsetof(State,hi):offsetof(State,lo);
        emit(e,0xe5900000|(dst<<12)|off);
        if(!e->s32_mode)emit(e,0xe5903004|off);
        save_reg(e,d,dst,e->s32_mode);e->kvalid&=~(1u<<d);
        return;
    }
    if(major==15){
        W dst=cached(e,d,0,0);
        constant(e,dst,imm<<16);
        save_reg(e,d,dst,1);
        e->kvalid|=1u<<d;e->kval[d]=imm<<16;
        return;
    }
    if(major==8||major==9){
        W a=s?cached(e,s,0,1):0;
        W pin=a?(1u<<slot_idx(a)):0;
        W dst=cached(e,d,pin,0);
        if(s)adjust(e,dst,a,(int16_t)imm);else constant(e,dst,(W)(I)(int16_t)imm);
        save_reg(e,d,dst,1);
        if(e->kvalid&(1u<<s)){e->kvalid|=1u<<d;e->kval[d]=e->kval[s]+(int16_t)imm;}
        else e->kvalid&=~(1u<<d);
        return;
    }
    if(major==10||major==11){
        W a=s?cached(e,s,0,1):0;
        W pin=a?(1u<<slot_idx(a)):0;
        W dst=cached(e,d,pin,0);
        if(!s){
            I v=(int16_t)imm;
            constant(e,dst,major==10?(0<v):(0ULL<(U)(S)v));
        }else if(is_signed(e,s,NULL)){
            W v=(W)(I)(int16_t)imm;
            if(v<=255)emit(e,0xe3500000|(a<<16)|v);
            else if(-(I)v>0&&-(I)v<=255)emit(e,0xe3700000|(a<<16)|(W)(-(I)v));
            else{constant(e,12,v);emit(e,0xe150000c|(a<<16));}
            boolean(e,dst,major==10?LT:CC);
        }else{
            high(e,3,s);constant(e,12,(W)(I)(int16_t)imm);
            emit(e,0xe150000c|(a<<16));
            constant(e,12,(imm&32768)?~0u:0);
            emit(e,0xe0d3300c);
            boolean(e,dst,major==10?LT:CC);
        }
        save_reg(e,d,dst,1);e->kvalid&=~(1u<<d);
        return;
    }
    if(major){
        W a=s?cached(e,s,0,1):0;
        W pin=a?(1u<<slot_idx(a)):0;
        W dst=cached(e,d,pin,0);
        if(!s){
            constant(e,dst,major==12?0:imm);
            save_reg(e,d,dst,1);
        }else{
            int sign=(major==12)||is_signed(e,s,NULL);
            if(!sign)high(e,3,s);
            W ins=major==12?0xe0000000:major==13?0xe1800000:0xe0200000;
            if(imm<=255)emit(e,ins|0x02000000|(a<<16)|(dst<<12)|imm);
            else{constant(e,12,imm);emit(e,ins|(a<<16)|(dst<<12)|12);}
            save_reg(e,d,dst,sign);
        }
        if(major==13&&(e->kvalid&(1u<<s))){e->kvalid|=1u<<d;e->kval[d]=e->kval[s]|imm;}
        else e->kvalid&=~(1u<<d);
        return;
    }
    if(f<8){
        W a=(f>=4&&s)?cached(e,s,0,1):0;
        W pin=a?(1u<<slot_idx(a)):0;
        W b=t?cached(e,t,pin,1):0;
        if(b)pin|=1u<<slot_idx(b);
        W dst=cached(e,d,pin,0);
        if(!t)constant(e,dst,0);
        else{
            W shift=f&3,type=shift==3?2:shift==2?1:0;
            if(f>=4&&s){
                emit(e,0xe200301f|(a<<16));
                emit(e,0xe1a00310|(dst<<12)|(type<<5)|b);
            }else if(f<4&&k)emit(e,0xe1a00000|(dst<<12)|(k<<7)|(type<<5)|b);
            else mov(e,dst,b);
        }
        save_reg(e,d,dst,1);e->kvalid&=~(1u<<d);
        return;
    }
    W a=s?cached(e,s,0,1):0;
    W pin=a?(1u<<slot_idx(a)):0;
    W b=t?cached(e,t,pin,1):0;
    if(b)pin|=1u<<slot_idx(b);
    W dst=cached(e,d,pin,0);
    int sign=1;
    if(f<=35){
        if(!s&&!t)constant(e,dst,0);
        else if(!s){if(f<34)mov(e,dst,b);else emit(e,0xe2600000|(b<<16)|(dst<<12));}
        else if(!t)mov(e,dst,a);
        else emit(e,(f<34?0xe0800000:0xe0400000)|(a<<16)|(dst<<12)|b);
    }else if(f<=39){
        sign=is_signed(e,s,NULL)&&is_signed(e,t,NULL);
        if(!s&&!t){constant(e,dst,f==39?~0u:0);sign=1;}
        else if(!s||!t){
            W v=s?a:b;
            if(!sign)high(e,3,s?s:t);
            if(f==36){constant(e,dst,0);sign=1;}
            else if(f==39){emit(e,0xe1e00000|(dst<<12)|v);if(!sign)emit(e,0xe1e03003);}
            else mov(e,dst,v);
        }else{
            if(!sign){high(e,3,s);high(e,12,t);}
            W ins=f==36?0xe0000000:f==38?0xe0200000:0xe1800000;
            emit(e,ins|(a<<16)|(dst<<12)|b);
            if(!sign)emit(e,ins|(3<<16)|(3<<12)|12);
            if(f==39){emit(e,0xe1e00000|(dst<<12)|dst);if(!sign)emit(e,0xe1e03003);}
        }
    }else{
        if(!s&&!t)constant(e,dst,0);
        else if(!t){
            if(f==43)constant(e,dst,0);
            else if(is_signed(e,s,NULL)){emit(e,0xe3500000|(a<<16));boolean(e,dst,LT);}
            else{high(e,3,s);emit(e,0xe3530000);boolean(e,dst,LT);}
        }else if(!s){
            if(f==43){
                if(is_signed(e,t,NULL))emit(e,0xe3500000|(b<<16));
                else{high(e,3,t);emit(e,0xe1903003|(b<<16));}
                boolean(e,dst,NE);
            }else if(is_signed(e,t,NULL)){emit(e,0xe3500000|(b<<16));boolean(e,dst,GT);}
            else{constant(e,3,0);high(e,12,t);emit(e,0xe1530000|b);emit(e,0xe0d3300c);boolean(e,dst,LT);}
        }else{
            compare(e,a,b,s,t,0);boolean(e,dst,f==42?LT:CC);
        }
    }
    save_reg(e,d,dst,sign);e->kvalid&=~(1u<<d);
}
static int slot_preserves_flags(W op,int fast_mem,int s32){
    if(!op)return 1;
    if(!plain(op))return 0;
    W major=op>>26,f=op&63;
    if(!s32&&(major==39||major==13||major==14||(!major&&(f==16||f==18||(f>=36&&f<=39)))))return 0;
    if(memory_op(major))return fast_mem&&width(major)<=4;
    if(major==10||major==11)return 0;
    if(major==16&&(op>>21&31)==4&&((op>>11)&31)==12)return 0;
    if(!major&&(f==26||f==27||f==42||f==43))return 0;
    if(major==17){
        W fmt=op>>21&31;
        return fmt==0||fmt==2||fmt==4||fmt==6||
               (fmt==16&&f<=7)||(fmt==17&&(f<=7||f==32))||fmt==20;
    }
    return 1;
}
static W guard_cond(Emitter *e,W op){
    W major=op>>26,s=op>>21&31,t=op>>16&31;
    if(major==17&&s==8&&t<4){
        e->fp=1;
        emit(e,0xe5903000|offsetof(State,fcsr));emit(e,0xe3130502);
        return (t&1)?NE:EQ;
    }
    if(major==4||major==5||major==20||major==21){
        if(s==t)emit(e,0xe1530003);
        else if(!s||!t){
            W x=s?s:t,rx=cached(e,x,0,1);
            if(is_signed(e,x,NULL))emit(e,0xe3500000|(rx<<16));
            else{high(e,3,x);emit(e,0xe1903003|(rx<<16));}
        }else{
            W a=cached(e,s,0,1),b=cached(e,t,1u<<slot_idx(a),1);
            compare(e,a,b,s,t,1);
        }
        return (major&1)?NE:EQ;
    }
    if(major==1&&t<4){
        if(!s){emit(e,0xe3a03000);emit(e,0xe3530000);}
        else{
            W a=cached(e,s,0,1);
            if(is_signed(e,s,NULL))emit(e,0xe3500000|(a<<16));
            else{high(e,3,s);emit(e,0xe3530000);}
        }
        return (t&1)?GE:LT;
    }
    if(major==6||major==7||major==22||major==23){
        if(!s){emit(e,0xe3a03000);emit(e,0xe3530000);return (major&1)?GT:LE;}
        W a=cached(e,s,0,1);
        if(is_signed(e,s,NULL)){
            emit(e,0xe3500000|(a<<16));
            return (major&1)?GT:LE;
        }
        high(e,3,s);emit(e,0xe3500001|(a<<16));emit(e,0xe2d33000);
        return (major&1)?GE:LT;
    }
    return AL;
}
static inline int fp_op_code(W op){
    W m=op>>26;
    return m==17||m==49||m==53||m==57||m==61;
}
static int can_fuse_guard(const B *src,W n,W room,int seen_fp){
    if(n+2>=room||n+2>=MAX_OPS)return 0;
    W op=word(src+4*n),major=op>>26,s=op>>21&31,t=op>>16&31;
    if((int16_t)op<=1||word(src+4*n+4)||!plain(word(src+4*n+8)))return 0;
    if(!(((major==4||major==5)&&s!=t)||
         ((major==6||major==7)&&s)||
         (major==1&&t<2)||
         (major==17&&s==8&&t<2)))return 0;
    if(!seen_fp&&!fp_op_code(op)){
        for(W k=n+2;k<room&&k<MAX_OPS;k++){
            W q=word(src+4*k);
            if(fp_op_code(q))return 0;
            if(!plain(q))break;
        }
    }
    return 1;
}
static int control(Emitter *e,W op,W n,W slot){
    W major=op>>26,s=op>>21&31,t=op>>16&31,f=op&63;
    W pc=e->pc+4*n,target=pc+4+4u*(int16_t)op;
    W link=0,cond=AL;
    if(!plain(slot))return 0;
    int slot_mem=memory_op(slot>>26);
    int fast_slot=slot_mem&&fastmem_ok(e,slot,pc+4);
    int slot_cvt=((slot>>26)==17&&((slot>>21)&31)==16&&(slot&63)==36);
    int slot_mtc0_status=((slot&0xffe0ffff)==0x40806000);
    int slot_slow_exit=(slot_mem&&(!fast_slot||width(slot>>26)>4))||slot_cvt||slot_mtc0_status||(!e->s32_mode&&(slot>>26)==39);
    if(major==2||major==3){
        target=((pc+4)&0xf0000000)|((op&0x3ffffff)<<2);
        // The dispatcher handles single and paired jump idle loops.
        if(!slot&&target==pc)return 0;
        if(!slot&&major==2){
            W tp=target-BASE;
            if(tp>RAM-8||(!word(m.ram+tp+4)&&word(m.ram+tp)==(0x08000000u|((pc&0x0fffffffu)>>2))))return 0;
        }
        if(major==3)link=31;
    }else if(!major&&(f==8||f==9)){
        if(!s)return 0;
        W rs=cached(e,s,0,1);
        if(f==9)link=op>>11&31;
        W sr1,sr2,sw;op_regs(slot,&sr1,&sr2,&sw);
        int keep_reg=!slot_mem&&!slot_slow_exit&&(slot>>26)!=16&&(slot>>26)!=17&&link!=s&&sw!=s;
        if(keep_reg)e->jr_reg=(B)s;
        else emit(e,0xe58d0010|(rs<<12)); // str rs,[sp,#16]
        // Zero is also the interpreter's no-delay sentinel.
        emit(e,0xe3500000|(rs<<16));
        W valid=e->size;emit(e,0);
        side_exit(e,valid,EQ,n,pc,0,valid);
        if(!slot){
            constant(e,12,pc);emit(e,0xe150000c|(rs<<16));
            valid=e->size;emit(e,0);
            side_exit(e,valid,EQ,n,pc,0,valid);
        }
    }else{
        if(target==pc&&!slot)return 0;
        if((major==4||major==5)&&s==t){
            // Both paths have a delay slot. The successor is fixed.
            if(major==5)target=pc+8;
        }else{
            cond=guard_cond(e,op);
            if(cond==AL)return 0;
        }
    }
    if(link)e->kvalid&=~(1u<<link);
    int is_likely=cond!=AL&&(major>=20||((major==1||major==17)&&(t&2)));
    if(is_likely){
        e->likely=1;e->br_cond=cond;e->br_taken=target;e->br_fall=pc+8;
        e->likely_branch=e->size;emit(e,0);
        memcpy(e->lsnap.tag,e->tag,sizeof e->tag);
        e->lsnap.pending=e->pending;e->lsnap.signed_low=e->signed_low;
        e->lsnap.live=e->live;e->lsnap.modified=e->modified;
        e->blocked=~0u;e->fblocked=0xffffu;e->barrier=1;
        if(slot_slow_exit){constant(e,12,target);emit(e,0xe58dc010);}
    }else if(cond!=AL&&target!=pc+8){
        if(slot_preserves_flags(slot,fast_slot,e->s32_mode)){
            e->br_mode=1;e->br_cond=cond;e->br_taken=target;e->br_fall=pc+8;
        }else if(!slot_slow_exit){
            boolean(e,10,cond);
            e->br_mode=2;e->br_cond=NE;
        }else{
            constant(e,12,pc+8);
            I delta=(I)(target-(pc+8));
            if(delta>=-255&&delta<=255){
                if(delta)emit(e,(cond<<28)|(delta<0?0x024cc000:0x028cc000)|(W)abs(delta));
            }else if(delta>=-1020&&delta<=1020){
                // All PC deltas are word aligned. ROR 30 multiplies by four.
                emit(e,(cond<<28)|(delta<0?0x024ccf00:0x028ccf00)|(W)(abs(delta)/4));
            }else{constant(e,3,target);emit(e,(cond<<28)|0x01a0c003);}
            emit(e,0xe58dc010); // str r12,[sp,#16]
        }
    }else if(major){
        e->br_taken=target;e->br_fall=target;
        if(slot_slow_exit){constant(e,12,target);emit(e,0xe58dc010);}
        else e->exit_pc=target;
    }
    if(link){
        W dst=cached(e,link,0,0);
        constant(e,dst,pc+8);save_reg(e,link,dst,1);
        e->kvalid&=~(1u<<link);
    }
    e->cur_n=n+1;
    straight(e,slot,n+1,1);
    if(major)e->next[0]=target;
    if(is_likely||(cond!=AL&&target!=pc+8))e->next[1]=pc+8;
    return 1;
}
static int word_pair(const B *src,W n,W room,W op){
    W m1=op>>26;
    if((m1!=34&&m1!=42)||n+1>=room||n+1>=MAX_OPS)return 0;
    W t=op>>16&31;
    if((m1==34&&(!t||t==(op>>21&31)))||(int16_t)op>32764)return 0;
    W second=word(src+4*n+4);
    return second>>26==(m1==34?38:46)&&!((second^op)&0x03ff0000)&&
           (int16_t)second==(int16_t)op+3;
}
static void scan_block(Emitter *e,const B *src,W room){
    W n=0;
    int seen_fp=0;
    while(n<MAX_OPS&&n<room){
        W op=word(src+4*n);
        e->ops[n]=op;
        if(word_pair(src,n,room,op)){
            e->ops[n+1]=word(src+4*n+4);
            n+=2;continue;
        }
        if(!plain(op)){
#ifdef STREAM_LOOPS
            if(n&&op>>26==3&&stream_signature(e->pc+4*n))break;
#endif
            if(can_fuse_guard(src,n,room,seen_fp)){
                if(fp_op_code(op))seen_fp=1;
                e->ops[n+1]=word(src+4*n+4);
                n+=2;continue;
            }
            if(n+1<room&&plain(word(src+4*n+4))){
                e->ops[n+1]=word(src+4*n+4);
                n+=2;
            }
            break;
        }
        if(fp_op_code(op))seen_fp=1;
        n++;
    }
    e->op_end=n;
}
static W generate(Emitter *e,W pc){
    e->live=e->modified=e->barrier=e->fblocked=0;
    e->cold_size=e->exits=e->cold_tramp_n=e->main_tramp_n=e->fault_n=0;e->proven=0;
    e->br_mode=e->br_cond=e->likely=e->jr_reg=0;e->br_taken=e->br_fall=0;
    e->likely_branch=e->xpatch[0]=e->xpatch[1]=e->xvalid[0]=e->xvalid[1]=0;
    e->entry->fin=e->entry->foverwrite=0;
    if(!e->entry->order)e->entry->order=NORMAL_ORDER;
    e->pending=e->signed_low=0;e->kvalid=1;e->kval[0]=0;
    e->size=e->fp=e->next[0]=e->next[1]=e->exit_pc=0;e->pc=pc;
    for(W i=0;i<NREGS;i++)e->tag[i]=-1;
    W n=0,room=(PAGE-(pc%PAGE))/4;
    e->span=e->align=e->in_run=e->reuse=e->step=e->run_lo=e->blocked=0;
    // Let the dispatcher run a checked whole-function implementation.
    // No direct edge may skip its deadline and alias guards.
    if(matrix_kind(pc))return 0;
#ifdef STREAM_LOOPS
    if(jit_stream_signature(pc))return 0;
#endif
    const B *src=m.ram+(pc-BASE);
    scan_block(e,src,room);
    int has_wide=0,has_fp=0;
    for(W i=0;i<e->op_end;i++){
        W m2=e->ops[i]>>26;
        if(m2==39||m2==55||m2==63)has_wide=1;
        if(m2==17||m2==49||m2==53||m2==57||m2==61)has_fp=1;
    }
    e->has_fp=(B)has_fp;
    e->s32_mode=(!has_wide&&!jit_wide_mode&&e->entry->s32!=0);
    e->entry->s32=e->s32_mode;
    e->known_signed=e->s32_mode?~0u:1u;
    if(e->s32_mode){
        W written=0,pre_mask=0,pre_n=0;
        for(W i=0;i<e->op_end&&pre_n<NREGS;i++){
            W r1,r2,w;op_regs(e->ops[i],&r1,&r2,&w);
            W rs[2]={r1,r2};
            for(W k=0;k<2&&pre_n<NREGS;k++){
                W id=rs[k];
                if(id&&!(written&(1u<<id))&&!(pre_mask&(1u<<id))){
                    W slot=(e->entry->order>>(3*pre_n))&7;
                    e->tag[slot]=id;
                    e->entry->input[slot]=id+1;
                    e->entry->loads++;
                    e->signed_low|=1u<<slot;
                    pre_mask|=1u<<id;
                    pre_n++;
                }
            }
            if(w)written|=1u<<w;
        }
    }
    int seen_fp=0;
    while(n<MAX_OPS&&n<room){
        e->cur_n=n;
        W op=word(src+4*n);
        if(word_pair(src,n,room,op)){
            e->align=1;e->span=4;
            memory(e,op,n,0,1,0,0);
            e->align=e->span=0;
            n+=2;continue;
        }
        if((op>>26)==49&&n+1<room&&n+1<MAX_OPS){
            W next=word(src+4*(n+1)),ft=op>>16&31,r=lane(ft),bit=r?1u<<(r-4):0;
            I off2=(int16_t)next;
            if((next>>26)==57&&(next>>16&31)==ft&&off2>=-255&&off2<=255&&
               (!bit||!(e->live&bit))&&
               fastmem_ok(e,op,pc+4*n)&&fastmem_ok(e,next,pc+4*(n+1))){
                // Direct big-endian word copy for lwc1;swc1 pairs avoids ARM<->VFP stalls.
                W rs=op>>21&31,rd=next>>21&31;
                e->fp=1;
                W b1=rs?cached(e,rs,0,1):0;
                W pin1=b1?(1u<<slot_idx(b1)):0;
                W b2=rd?(rd==rs?b1:cached(e,rd,pin1,1)):0;
                W ar1=10;
                if(rs){if((int16_t)op)adjust(e,10,b1,(int16_t)op);else ar1=b1;}
                else constant(e,10,(W)(int16_t)op);
                e->cur_n=n;
                fault_stub(e,e->size,n,pc+4*n,0,1,0);
                emit(e,0xe791c000|ar1); // ldr r12,[r1,ar1]
                emit(e,0xe6bf3f3c);     // rev r3,r12
                emit(e,0xe5803000|(offsetof(State,f)+4*ft));
                if(bit){e->fblocked|=bit;e->barrier=1;}
                W ar2=10;
                if(rd){if(off2)adjust(e,10,b2,off2);else ar2=b2;}
                else constant(e,10,(W)off2);
                e->cur_n=n+1;
                fault_stub(e,e->size,n+1,pc+4*(n+1),0,1,0);
                emit(e,0xe781c000|ar2); // str r12,[r1,ar2]
                emit(e,0xe7ee3450|ar2); // ubfx r3,ar2,#8,#15
                emit(e,0xe7c22003);     // strb r2,[r2,r3]
                n+=2;continue;
            }
        }
        if(memory_op(op>>26)){
            W major=op>>26,base=op>>21&31,size=width(major),align=size,run=1;
            W prev=op;
            int op_fast=fastmem_ok(e,op,pc+4*n);
            I lo=(int16_t)op,hi=lo+(I)size;
            // Keep a single direction and compatible alignment within one page.
            while(n+run<room&&n+run<MAX_OPS&&!(e->proven&(1ULL<<n))){
                W pm=prev>>26;
                if(!(pm&8)&&pm!=49&&pm!=53&&base&&(prev>>16&31)==base)break;
                W next=word(src+4*(n+run)),nm=next>>26;
                if(!memory_op(nm)||((nm^major)&8)||(next>>21&31)!=base)break;
                W nsize=width(nm);
                int next_fast=fastmem_ok(e,next,pc+4*(n+run));
                if(next_fast!=op_fast)break;
                I off=(int16_t)next;
                W req=off<lo?(nsize>align?nsize:align):nsize;
                if((off-lo)&(req-1))break;
                I l=off<lo?off:lo,h=off+(I)nsize>hi?off+(I)nsize:hi;
                if(h-l>PAGE)break;
                lo=l;hi=h;if(nsize>align)align=nsize;prev=next;run++;
            }
            // Hoist bounds/JIT checks through interleaved ops on the same base when not using fastmem.
            if(!op_fast&&!(e->proven&(1ULL<<n))&&
               ((prev>>26)==49||(prev>>26)==53||((prev>>26)&8)||!base||(prev>>16&31)!=base)){
                for(W j=n+run;j<room&&j<MAX_OPS;j++){
                    W q=word(src+4*j),k=q>>26,t=q>>16&31;
                    if(!plain(q))break;
                    if(memory_op(k)){
                        if(!((k^major)&8)&&(q>>21&31)==base&&!fastmem_ok(e,q,pc+4*j)){
                            W qsize=width(k);
                            I off=(int16_t)q,l=off<lo?off:lo,h=off+(I)qsize>hi?off+(I)qsize:hi;
                            W req=off<lo?(qsize>align?qsize:align):qsize;
                            if(!((off-lo)&(req-1))&&h-l<=PAGE){
                                lo=l;hi=h;if(qsize>align)align=qsize;e->proven|=1ULL<<j;
                            }
                        }
                        if(!(k&8)&&k!=49&&k!=53&&base&&t==base)break;
                    }else if(k==17){
                        if(((q>>21&31)==0||(q>>21&31)==2)&&base&&t==base)break;
                    }else if(k==16){
                        if((q>>21&31)==0&&base&&t==base)break;
                    }else if(base&&(k?t:(q>>11&31))==base)break;
                }
            }
            fused_checks+=run-1+(W)((e->proven>>n)&1);
            e->span=hi-lo;e->align=align;e->in_run=(run>1);e->run_lo=lo;
            I last=lo,dirty_lo=1,dirty_hi=0;
            for(W j=0;j<run;j++,n++){
                e->cur_n=n;
                W current=word(src+4*n);
                if(fp_op_code(current))seen_fp=1;
                e->reuse=j;e->step=(int16_t)current-last;
                memory(e,current,n,0,dirty_lo,dirty_hi,j==run-1);
                if(major&8){
                    I rel=(int16_t)current-e->run_lo;
                    I rhi=rel+(I)width(current>>26)-1;
                    if(dirty_lo>dirty_hi){dirty_lo=rel;dirty_hi=rhi;}
                    else{if(rel<dirty_lo)dirty_lo=rel;if(rhi>dirty_hi)dirty_hi=rhi;}
                }
                last=(int16_t)current;
            }
            e->span=e->align=e->in_run=e->reuse=e->step=e->run_lo=0;
            continue;
        }
        if(!plain(op)){
#ifdef STREAM_LOOPS
            if(n&&op>>26==3&&stream_signature(pc+4*n))break;
#endif
            // Fuse a short forward guard into its fallthrough.
            if(can_fuse_guard(src,n,room,seen_fp)){
                if(fp_op_code(op))seen_fp=1;
                W cond=guard_cond(e,op);
                W stub=cold_stub(e,n+2,pc+4*n+4+4u*(int16_t)op,e->use_icache);
                e->blocked=~0u;e->fblocked=0xffffu;
                W branch=e->size;emit(e,0);
                add_patch(e,branch,cond,stub);
                n+=2;continue;
            }
            if(n+1<room&&control(e,op,n,word(src+4*n+4)))return n+2;
            if(n+1==room&&(pc+4*n+4)-BASE<RAM){
                W slot=word(src+4*n+4),sm=slot>>26;
                if(plain(slot)&&(!e->s32_mode||(sm!=39&&sm!=55&&sm!=63))){
                    W ss=e->size,sc=e->cold_size,se=e->exits,sb=e->blocked,sfb=e->fblocked;
                    W sp_off=(pc+4*n+4)-BASE,raw;
                    memcpy(&raw,src+4*n+4,4);
                    if(fastmem_active){
                        emit(e,0xe5903000|offsetof(State,ram));
                        constant(e,12,sp_off);
                        emit(e,0xe793300c);
                    }else{
                        constant(e,12,sp_off);
                        emit(e,0xe791300c);
                    }
                    constant(e,12,raw);
                    emit(e,0xe153000c);
                    W pass=e->size;emit(e,0);
                    side_exit(e,pass,NE,n,pc+4*n,0,pass);
                    e->blocked=~0u;e->fblocked=0xffffu;
                    if(control(e,op,n,slot))return n+2;
                    e->size=ss;e->cold_size=sc;e->exits=se;e->blocked=sb;e->fblocked=sfb;
                }
            }
            if(!n&&(op&0xffe0ffff)==0x40004800&&room>=2&&word(src+4)==0x03e00008u){
                // Inline osGetCount (mfc0 t,Count; jr ra) while keeping standalone mfc0 Count as a block boundary.
                W t=op>>16&31;
                if(t){
                    W dst=cached(e,t,0,0);
                    emit(e,0xe5903000|offsetof(State,event));
                    emit(e,0xe0433009); // sub r3,r3,r9
                    emit(e,0xe2833001); // add r3,r3,#1 (probe.c increments m.count before step)
                    emit(e,0xe5900000|(dst<<12)|(offsetof(State,cp)+9*4));
                    emit(e,0xe0800003|(dst<<16)|(dst<<12));
                    save_reg(e,t,dst,1);e->kvalid&=~(1u<<t);
                }
                n++;continue;
            }
            if(op==0x42000018u){
                // Inline ERET: clear EXL, raise pending IRQ immediately or dispatch EPC.
                emit(e,0xe5903000|(offsetof(State,cp)+12*4));
                emit(e,0xe3c33002); // bic r3,r3,#2
                emit(e,0xe5803000|(offsetof(State,cp)+12*4));
                emit(e,0xe203c007); // and r12,r3,#7
                emit(e,0xe35c0001); // cmp r12,#1
                W no_irq=e->size;emit(e,0);
                emit(e,0xe590c000|(offsetof(State,cp)+13*4));
                emit(e,0xe20cccff); // and r12,r12,#0xff00
                emit(e,0xe113000c); // tst r3,r12
                emit(e,0x1580c000|(offsetof(State,cp)+13*4)); // strne cp[13]=r12
                emit(e,0x13833002); // orrne r3,r3,#2
                emit(e,0x15803000|(offsetof(State,cp)+12*4)); // strne cp[12]=r3
                W irq_fire=e->size;emit(e,0);
                side_exit(e,irq_fire,NE,n+1,BASE+0x180,0,irq_fire);
                skip_to_here(e,no_irq,NE);
                fp_mask(e,e->modified,0);
                writeback(e);
                emit(e,0xe5903000|(offsetof(State,cp)+14*4)); // ldr r3,[r0,#epc]
                emit(e,0xe2499000|(n+1)); // sub r9,r9,#(n+1)
                if(e->s32_mode&&e->use_icache&&e->main_tramp_n<sizeof e->main_tramp/sizeof e->main_tramp[0]){
                    e->main_tramp[e->main_tramp_n++]=e->size;
                    emit(e,0);
                }else{
                    emit(e,0xe1a00003); // mov r0,r3
                    emit(e,0xe1a01009); // mov r1,r9
                    emit(e,0xecbd8b04); // vpop {d8-d9}
                    emit(e,0xe8bd8ff8); // pop {r3,r4-r11,pc}
                }
                e->exit_pc=0;
                return n+1;
            }
            break;
        }
        if(fp_op_code(op))seen_fp=1;
        straight(e,op,n,0);n++;
    }
    e->exit_pc=pc+4*n;
    if(n==MAX_OPS||n==room)e->next[0]=e->exit_pc;
    return n;
}

typedef U (*ArmCode)(State *,B *,B *,W,JitRuntime *);
static struct {
    B *code;
    ArmPage *pages;
    XEdge *xedges;
    FaultEntry *faults;
    B *saved;
    W used,cold_used,allocated,compiled,invalidated,resets,xedge_count,xedge_cap,fault_count,fault_cap,saved_pages;
    int unlinked,frozen,stats_on;
    U translated,slow,edges,forwarded,crossings,fault_traps,wide_skips;
    uint16_t map[RAM/PAGE];
    B os_page_ro[RAM/4096];
    U os_ro_bits[RAM/4096/64];
} jit;
static int use_decoder;
static volatile W jit_fault_seen;
static volatile uintptr_t jit_fault_addr;
static int jit_s32_dirty;
static inline void jit_sync_s32(void){
    if(__builtin_expect(jit_s32_dirty,0)){
        jit_s32_dirty=0;
        for(W i=1;i<32;i++)m.r[i]=sx((W)m.r[i]);
    }
}
/* After a signed-word chain the low halves are authoritative. Only defer
 * across operations which neither consume a high half nor produce a wide
 * GPR. Branches need at most two canonical operands. */
static inline void jit_decoder_inputs(W op){
    if(!jit_s32_dirty)return;
    W major=op>>26;
    switch(major){
    case 0:
        if((op&63)<=9||(op&63)==15||((op&63)>=24&&(op&63)<=27)||((op&63)>=32&&(op&63)<=35))return;
        if((op&63)==17||(op&63)==19){W s=op>>21&31;if(s)m.r[s]=sx((W)m.r[s]);return;}
        if(((op&63)>=36&&(op&63)<=39)||(op&63)==42||(op&63)==43){
            W s=op>>21&31,t=op>>16&31;
            if(s)m.r[s]=sx((W)m.r[s]);
            if(t)m.r[t]=sx((W)m.r[t]);
            return;
        }
        if(((op&63)==16||(op&63)==18)&&!(m.wide&1u))return;
        break;
    case 1:case 6:case 7:case 10:case 11:case 13:case 14:case 22:case 23:{
        W s=op>>21&31;if(s)m.r[s]=sx((W)m.r[s]);return;
    }
    case 2:case 3:case 8:case 9:case 12:case 15:case 16:
    case 32:case 33:case 34:case 35:case 36:case 37:case 38:
    case 40:case 41:case 42:case 43:case 46:case 47:
    case 49:case 53:case 57:case 61:return;
    case 17:
        if((op>>21&31)!=1)return;
        break;
    case 63:{
        W t=op>>16&31;if(t)m.r[t]=sx((W)m.r[t]);return;
    }
    case 4:case 5:case 20:case 21:{
        W s=op>>21&31,t=op>>16&31;
        if(s)m.r[s]=sx((W)m.r[s]);
        if(t)m.r[t]=sx((W)m.r[t]);
        return;
    }
    }
    jit_sync_s32();
}
#if defined(__linux__) && defined(__arm__)
static int jit_segv_installed;
static void jit_segv_handler(int sig,siginfo_t *si,void *uctx){
    (void)sig;
    ucontext_t *uc=(ucontext_t*)uctx;
    uintptr_t pc=(uintptr_t)uc->uc_mcontext.arm_pc;
    if(jit.code&&pc>=(uintptr_t)jit.code+TRAMPOLINE_BYTES&&
       pc<(uintptr_t)jit.code+COLD_BASE&&jit.fault_count){
        W off=(W)(pc-(uintptr_t)jit.code);
        W lo=0,hi=jit.fault_count;
        while(lo<hi){
            W mid=lo+(hi-lo)/2;
            if(jit.faults[mid].pc_off<off)lo=mid+1;
            else hi=mid;
        }
        if(lo<jit.fault_count&&jit.faults[lo].pc_off==off){
            uc->uc_mcontext.arm_pc=(uintptr_t)jit.code+jit.faults[lo].stub_off;
            jit_fault_addr=(uintptr_t)si->si_addr;
            jit_fault_seen=1;
            return;
        }
    }
    signal(SIGSEGV,SIG_DFL);
    raise(SIGSEGV);
}
#endif
static void smc_guard_page(W p){
    W op=p>>4;
    if(fastmem_active&&!jit.os_page_ro[op]){
        fastmem_protect_os_page(op,1);
        jit.os_page_ro[op]=1;
        jit.os_ro_bits[op>>6]|=1ull<<(op&63);
    }
}
static void smc_unprotect_stale(void){
    if(!fastmem_active)return;
    for(W w=0;w<RAM/4096/64;w++){
        U mask=jit.os_ro_bits[w];
        while(mask){
            int bit=__builtin_ctzll(mask);
            mask&=mask-1;
            W op=w*64+bit,valid=0;
            for(W j=0;j<16;j++)if(dirty[op*16+j]&JIT_VALID){valid=1;break;}
            if(!valid){
                fastmem_protect_os_page(op,0);
                jit.os_page_ro[op]=0;
                jit.os_ro_bits[w]&=~(1ull<<bit);
            }
        }
    }
}
static void smc_unprotect_all(void){
    if(!fastmem_active)return;
    for(W w=0;w<RAM/4096/64;w++){
        U mask=jit.os_ro_bits[w];
        jit.os_ro_bits[w]=0;
        while(mask){
            int bit=__builtin_ctzll(mask);
            mask&=mask-1;
            W op=w*64+bit;
            fastmem_protect_os_page(op,0);
            jit.os_page_ro[op]=0;
        }
    }
}
static void add_fault(W pc_off,W stub_off){
    if(jit.fault_count==jit.fault_cap){
        W cap=jit.fault_cap?jit.fault_cap*2:512;
        FaultEntry *n=realloc(jit.faults,cap*sizeof *n);
        if(!n)return;
        jit.faults=n;jit.fault_cap=cap;
    }
    jit.faults[jit.fault_count++]=(FaultEntry){pc_off,stub_off};
}
static void emit_trampoline(int make_exec){
    W ic=(W)(uintptr_t)icache;
    W words[19]={
        0xe3590032,0x3a00000c,
        0xe3004000|((ic&0xf000u)<<4)|(ic&0xfffu),
        0xe3404000|(((ic>>16)&0xf000u)<<4)|((ic>>16)&0xfffu),
        0xe7efc153,0xe084418c,0xe8940060,
        0xe1550003,0x1a000005,
        0xe3160001,0x012fff16,
        0xe5905000|offsetof(State,cp[12]),0xe3150202,0x13c66001,0x112fff16,
        0xe1a00003,0xe1a01009,0xecbd8b04,0xe8bd8ff8
    };
    if(make_exec&&mprotect(jit.code,TRAMPOLINE_BYTES,PROT_READ|PROT_WRITE))return;
    memcpy(jit.code,words,sizeof words);
    if(make_exec){
        __builtin___clear_cache((char*)jit.code,(char*)jit.code+TRAMPOLINE_BYTES);
        mprotect(jit.code,TRAMPOLINE_BYTES,PROT_READ|PROT_EXEC);
    }
}
static void add_xedge(W patch_off,W unlinked_word,W linked_word,W dest_page){
    if(jit.xedge_count==jit.xedge_cap){
        W cap=jit.xedge_cap?jit.xedge_cap*2:256;
        XEdge *n=realloc(jit.xedges,cap*sizeof *n);
        if(!n)return;
        jit.xedges=n;jit.xedge_cap=cap;
    }
    jit.xedges[jit.xedge_count++]=(XEdge){patch_off,unlinked_word,linked_word,(uint16_t)dest_page,1,0,targets[dest_page]};
    targets[dest_page]=jit.xedge_count;
}
static void patch_code_word(W off,W word){
    B *page=jit.code+(off&~4095u);
    if(mprotect(page,4096,PROT_READ|PROT_WRITE))return;
    memcpy(jit.code+off,&word,4);
    __builtin___clear_cache((char*)(jit.code+off),(char*)(jit.code+off+4));
    mprotect(page,4096,PROT_READ|PROT_EXEC);
}
static void jit_sync_invalidations(void){
    jit_code_dirty=0;
    if(__builtin_expect(changed_overflow,0)){
        changed_overflow=changed_n=0;
        memset(icache,0,sizeof icache);
        for(W i=0;i<jit.xedge_count;i++){
            XEdge *xe=&jit.xedges[i];
            if(xe->state==1&&!(dirty[xe->dest_page]&JIT_VALID)){
                patch_code_word(xe->patch_off,xe->unlinked_word);
                xe->state=0;
            }
        }
    }else while(changed_n){
        W p=changed_pages[--changed_n];
        memset(&icache[(p*(PAGE/4))&ICACHE_MASK],0,(PAGE/4)*sizeof(ICacheEntry));
        for(W id=targets[p];id;){
            XEdge *xe=&jit.xedges[id-1];
            if(xe->state==1&&!(dirty[p]&JIT_VALID)){
                patch_code_word(xe->patch_off,xe->unlinked_word);
                xe->state=0;
            }
            id=xe->prev;
        }
    }
    smc_unprotect_stale();
}
static void invalidate_slow_page(W p){
    if(epochs[p]<=1)epochs[p]=2;
    dirty[p]&=~JIT_VALID;
    memset(&icache[(p*(PAGE/4))&ICACHE_MASK],0,(PAGE/4)*sizeof(ICacheEntry));
    for(W id=targets[p];id;){
        XEdge *xe=&jit.xedges[id-1];
        if(xe->state==1){
            patch_code_word(xe->patch_off,xe->unlinked_word);
            xe->state=0;
        }
        id=xe->prev;
    }
}
static void jit_stop(void){
    jit_sync_s32();
    smc_unprotect_all();
    if(jit.code)munmap(jit.code,JIT_BYTES);
    free(jit.pages);
    free(jit.saved);
    free(jit.xedges);
    free(jit.faults);
    memset(targets,0,sizeof targets);changed_n=changed_overflow=0;
    memset(&jit,0,sizeof jit);
}
static void jit_start(void){
    n64_memory_init();
    jit_stop();
    memset(targets,0,sizeof targets);changed_n=changed_overflow=0;
    jit_code_dirty=0;jit_fault_seen=0;jit_s32_dirty=0;jit_wide_mode=0;
    memset(slow_pc_bits,0,sizeof slow_pc_bits);memset(fault_pc,0,sizeof fault_pc);memset(fault_cnt,0,sizeof fault_cnt);
    fused_checks=elided_stores=0;collect_edges=rank_entries=0;
    memset(epochs,0,sizeof epochs);
    memset(icache,0,sizeof icache);
    jit_rt.icache=icache;jit_rt.epochs=epochs;
    jit_rt.matrix_fn=jit_matrix_run;jit_rt.mi_write_fn=jit_mi_write;
    memset(jit_rt.stats,0,sizeof jit_rt.stats);
    use_decoder=((cart!=FORCE)&&!getenv("N64_STATIC_AOT"))||getenv("N64_FORCE_JIT")!=NULL||getenv("N64_AOT_DIR")!=NULL;
    if(!use_decoder||m.trace||getenv("N64_INTERPRET"))return;
    jit.unlinked=getenv("N64_UNLINKED")!=NULL;
    jit.stats_on=getenv("N64_REQUIRE_LINKS")!=NULL||getenv("N64_JIT_STATS")!=NULL;
    void *p=mmap(NULL,JIT_BYTES,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if(p==MAP_FAILED)return;
    jit.code=p;
    jit.used=TRAMPOLINE_BYTES;jit.cold_used=COLD_BASE;
    jit.pages=calloc(JIT_PAGES,sizeof(ArmPage));
    if(!jit.pages){jit_stop();return;}
#if defined(__linux__) && defined(__arm__)
    if(fastmem_active&&!jit_segv_installed){
        struct sigaction sa={0};
        sa.sa_sigaction=jit_segv_handler;
        sa.sa_flags=SA_SIGINFO;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGSEGV,&sa,NULL);
        jit_segv_installed=1;
    }
#endif
    emit_trampoline(1);
}
static void jit_clear(void){
    smc_unprotect_all();
    free(jit.saved);jit.saved=NULL;
    memset(jit.map,0,sizeof jit.map);
    memset(icache,0,sizeof icache);
    memset(targets,0,sizeof targets);changed_n=changed_overflow=0;
    jit_code_dirty=0;jit_fault_seen=0;jit_s32_dirty=0;
    memset(slow_pc_bits,0,sizeof slow_pc_bits);memset(fault_pc,0,sizeof fault_pc);memset(fault_cnt,0,sizeof fault_cnt);
    jit.used=TRAMPOLINE_BYTES;jit.cold_used=COLD_BASE;
    jit.allocated=0;jit.xedge_count=0;jit.fault_count=0;jit.resets++;
    if(jit.code)emit_trampoline(1);
}
static W input_load(W i,W key){
    return (key==1?0xe3a00000:0xe5900000|((key-1)*8))|(gpr_reg[i]<<12);
}
// Parallel copy from the outgoing allocation to the next block using r3 to break cycles.
static W forward(Emitter *e,const ArmEntry *to){
    W src[NREGS]={0},dst_mask=0,hits=0;
    for(W i=0;i<NREGS;i++){
        W key=to->input[i];
        if(!key)continue;
        if(key>=2)for(W j=0;j<NREGS;j++)if(e->tag[j]==(int)key-1){
            hits++;src[i]=gpr_reg[j];break;
        }
        if(src[i]!=gpr_reg[i])dst_mask|=1u<<i;
    }
    while(dst_mask){
        W picked=NREGS;
        for(W i=0;i<NREGS;i++){
            if(!(dst_mask&(1u<<i)))continue;
            int busy=0;
            for(W k=0;k<NREGS;k++)if(k!=i&&(dst_mask&(1u<<k))&&src[k]==gpr_reg[i]){busy=1;break;}
            if(!busy){picked=i;break;}
        }
        if(picked<NREGS){
            if(src[picked])mov(e,gpr_reg[picked],src[picked]);
            else emit(e,input_load(picked,to->input[picked]));
            dst_mask&=~(1u<<picked);
        }else{
            W c=__builtin_ctz(dst_mask),saved=gpr_reg[c];
            mov(e,3,saved);
            for(W k=0;k<NREGS;k++)if((dst_mask&(1u<<k))&&src[k]==saved)src[k]=3;
        }
    }
    return hits;
}
static void emit_stat(Emitter *e,W idx,W delta){
    W off=8+4*idx;
    emit(e,0xe59d3038); // ldr r3,[sp,#56]
    emit(e,0xe593c000|off); // ldr r12,[r3,#off]
    emit(e,0xe28cc000|delta); // add r12,r12,#delta
    emit(e,0xe583c000|off); // str r12,[r3,#off]
}
static W edge_accepts(const Emitter *e,const ArmEntry *to){
    (void)e;
    return (!to||!to->n)?0:to->overwrite;
}
static void link_edge(Emitter *e,W i,W cost){
    ArmEntry *to=e->target[i];
    W target_pc=e->next[i];
    if(!to||!to->n||to->s32!=e->s32_mode){
        W ind=e->s32_mode&&((target_pc||e->exit_pc==0)?e->use_icache:0);
        if(ind&&e->main_tramp_n<sizeof e->main_tramp/sizeof e->main_tramp[0]){
            fp_mask(e,e->modified,0);
            writeback(e);
            emit(e,0xe2499000|cost);
            if(target_pc)constant(e,3,target_pc);
            else emit_jr_target(e,3);
            e->main_tramp[e->main_tramp_n++]=e->size;
            emit(e,0);
            return;
        }
        W stub=cold_stub(e,cost,target_pc,ind);
        W br=e->size;emit(e,0);
        add_patch(e,br,AL,stub);
        return;
    }
    W cold=cold_stub(e,cost,target_pc,0);
    if(e->remote[i]){
        W xcold=(e->s32_mode&&e->use_icache)?cold_stub(e,cost,target_pc,1):cold;
        e->xpatch[i]=e->size;
        e->xvalid[i]=1;e->xcold[i]=xcold;e->xcost[i]=cost;
    }
    W disabled=0;
    if(to->fp&&!e->fp){
        emit(e,0xe5903000|offsetof(State,cp[12]));
        emit(e,0xe3130202); // tst r3,#CU1
        disabled=e->size;emit(e,0);
    }
    emit(e,0xe3590000|(cost+to->n)); // finish both blocks before the event
    W short_run=e->size;emit(e,0);
    W accept=edge_accepts(e,to);
    for(W j=0;j<NREGS;j++)if(e->pending&(1u<<j)){
        if(accept&(1u<<e->tag[j]))elided_stores++;
        else spill(e,j);
    }
    if(collect_edges&&!jit.frozen&&e->entry->counter){
        /* The counter ID is local to this compilation pass.
         * Count taken links only after all guards have succeeded. */
        W index=EDGE_BASE+(e->entry->counter-1)*2+i;
        constant(e,12,index);
        emit(e,0xe59d3038);emit(e,0xe5933004);
        emit(e,0xe083310c); // add r3,r3,r12,lsl #2
        emit(e,0xe593c000);emit(e,0xe28cc001);emit(e,0xe583c000);
    }
    fp_mask(e,e->modified&~to->foverwrite,0);
    W hits=forward(e,to);
    fp_mask(e,to->fin&~e->live,1);
    emit(e,0xe2499000|cost);
    if(jit.stats_on){
        emit_stat(e,0,1);
        if(hits)emit_stat(e,1,hits);
        if(e->remote[i])emit_stat(e,2,1);
    }
    e->fix[i]=e->size;emit(e,0);
    add_patch(e,short_run,CC,cold);
    if(disabled)add_patch(e,disabled,EQ,cold);
}
static void link_tail(Emitter *e){
    W n=e->entry->n;
    if(e->likely){
        link_edge(e,0,n);
        skip_to_here(e,e->likely_branch,e->br_cond^1);
        memcpy(e->tag,e->lsnap.tag,sizeof e->tag);
        e->pending=e->lsnap.pending;e->signed_low=e->lsnap.signed_low;
        e->live=e->lsnap.live;e->modified=e->lsnap.modified;
        link_edge(e,1,n-1);
        return;
    }
    W fomit=0,omit=0;
    for(W i=0;i<2;i++)if(e->target[i]&&e->target[i]->n){
        fomit|=e->target[i]->foverwrite;
        if(e->target[i]->s32==e->s32_mode)omit|=edge_accepts(e,e->target[i]);
    }
    fp_mask(e,e->modified&~fomit,0);
    e->modified&=fomit;
    for(W j=0;j<NREGS;j++)if((e->pending&(1u<<j))&&!(omit&(1u<<e->tag[j]))){
        spill(e,j);e->pending&=~(1u<<j);
    }
    if(e->br_mode){
        if(e->br_mode==2)emit(e,0xe35a0000); // cmp r10,#0
        W not_taken=e->size;emit(e,0);
        link_edge(e,0,n);
        skip_to_here(e,not_taken,e->br_cond^1);
        link_edge(e,1,n);
        return;
    }
    if(!e->next[0]&&e->exit_pc){
        leave(e,n,e->exit_pc);
        return;
    }
    W other=0;
    if(e->next[1]){
        emit(e,0xe59dc010); // ldr r12,[sp,#16]
        constant(e,3,e->next[0]);emit(e,0xe15c0003); // cmp r12,r3
        other=e->size;emit(e,0);
    }
    link_edge(e,0,n);
    if(other){
        skip_to_here(e,other,NE);
        link_edge(e,1,n);
    }
}
static ArmEntry *slot_at(ArmPage *page,W pc){
    return &page->slots[(pc%PAGE)/4];
}
static __attribute__((noinline)) ArmPage *page_for_slow(W p){
    W index=jit.map[p];
    if(jit.frozen)return NULL;
    if(index&&jit.saved&&index<=jit.saved_pages&&epochs[p]<=1&&
       !memcmp(m.ram+p*PAGE,jit.saved+(index-1)*PAGE,PAGE)){
        epochs[p]=1;
        dirty[p]|=JIT_VALID;
        smc_guard_page(p);
        for(W id=targets[p];id;){
            XEdge *xe=&jit.xedges[id-1];
            if(xe->state==2){
                patch_code_word(xe->patch_off,xe->linked_word);
                xe->state=1;
            }
            id=xe->prev;
        }
        return &jit.pages[index-1];
    }
    if(!index){
        if(jit.allocated==JIT_PAGES)return NULL;
        jit.map[p]=index=++jit.allocated;
    }else{
        jit.invalidated++;
        if(!epochs[p])epochs[p]=1;
    }
    ArmPage *page=&jit.pages[index-1];
    memset(page->slots,0,sizeof page->slots);
    epochs[p]++;
    dirty[p]|=JIT_VALID;
    smc_guard_page(p);
    return page;
}
static inline ArmPage *page_for(W p){
    W index=jit.map[p];
    if(__builtin_expect(index&&(dirty[p]&JIT_VALID),1))return &jit.pages[index-1];
    return page_for_slow(p);
}
static int jit_matrix_run(State *st,W pc,W k,W rem){
    if(k==DCACHE)jit_sync_s32();
    W saved=st->count;
    st->count=st->event-rem;
    int ok=matrix_run(pc,(int)k);
    W spent=ok?(st->count-(st->event-rem)):0;
    st->count=saved;
    if(!ok)return -1;
    if(__builtin_expect(jit_code_dirty,0))jit_sync_invalidations();
    return (int)spent;
}
static int compile_matrix(ArmEntry *entry,W pc,int mk){
    if(jit.frozen||!jit.code)return 0;
    W words[24],sz=0;
    words[sz++]=0xe92d4ff8; // push {r3,r4-r11,lr}
    words[sz++]=0xed2d8b04; // vpush {d8-d9}
    words[sz++]=0xe1a09003; // mov r9,r3
    // Body (direct branch target skips PROLOGUE).
    words[sz++]=0xe92d4007; // push {r0,r1,r2,lr}
    words[sz++]=0xe3001000|((pc&0xf000u)<<4)|(pc&0xfffu);
    if(pc>>16)words[sz++]=0xe3401000|(((pc>>16)&0xf000u)<<4)|((pc>>16)&0xfffu);
    words[sz++]=0xe3a02000|(W)mk;
    words[sz++]=0xe1a03009; // mov r3,r9
    words[sz++]=0xe59dc048; // ldr r12,[sp,#72] (&jit_rt)
    words[sz++]=0xe59cc000|offsetof(JitRuntime,matrix_fn);
    words[sz++]=0xe12fff3c; // blx r12
    words[sz++]=0xe1a0c000; // mov r12,r0
    words[sz++]=0xe8bd4007; // pop {r0,r1,r2,lr}
    words[sz++]=0xe35c0000; // cmp r12,#0
    W bail_at=sz;words[sz++]=0;
    words[sz++]=0xe049900c; // sub r9,r9,r12
    words[sz++]=0xe5903000|offsetof(State,pc);
    W tramp_at=sz;words[sz++]=0;
    W bail_pos=sz;
    words[sz++]=0xe3000000|((pc&0xf000u)<<4)|(pc&0xfffu);
    if(pc>>16)words[sz++]=0xe3400000|(((pc>>16)&0xf000u)<<4)|((pc>>16)&0xfffu);
    words[sz++]=0xe1a01009; // mov r1,r9
    words[sz++]=0xecbd8b04; // vpop {d8-d9}
    words[sz++]=0xe8bd8ff8; // pop {r3,r4-r11,pc}
    W bytes=sz*4;
    if(jit.used+bytes>COLD_BASE){jit_clear();return 0;}
    W off=jit.used,at_tramp=off/4+tramp_at;
    words[bail_at]=0xba000000|((bail_pos-bail_at-2)&0xffffff); // blt bail
    words[tramp_at]=0xea000000|((0-at_tramp-2)&0xffffff); // b trampoline
    W first=off&~4095u,span=off+bytes-first;
    if(mprotect(jit.code+first,span,PROT_READ|PROT_WRITE))return 0;
    memcpy(jit.code+off,words,bytes);
    __builtin___clear_cache((char*)(jit.code+off),(char*)(jit.code+off+bytes));
    if(mprotect(jit.code+first,span,PROT_READ|PROT_EXEC))return 0;
    *entry=(ArmEntry){
        .offset=off,.heat=HEAT,.n=48,.s32=(B)!jit_wide_mode,.order=NORMAL_ORDER,
        .fp=(B)(mk!=COPY16&&mk!=DCACHE&&mk!=SEGMENT&&mk!=ARENA&&mk!=OOT_MEMSET0)
    };
    if(!jit_wide_mode&&!jit.unlinked&&!collect_edges&&!rank_entries)
        icache[(pc>>2)&ICACHE_MASK]=(ICacheEntry){pc,(W)(uintptr_t)(jit.code+off+4*PROLOGUE)|(entry->fp?1u:0u)};
    jit.used+=bytes;jit.compiled++;
    return 1;
}
static int compile(ArmEntry *entry,W pc,ArmPage *page){
    if(page&&!jit.frozen&&!jit.unlinked&&!collect_edges){
        W head=word(m.ram+(pc-BASE));
        if(matrix_head(head)){
            int mk=matrix_kind(pc);
            if(mk)return compile_matrix(entry,pc,mk);
        }
    }
    // One writer, no guest execution while the group is under construction.
    // Same-page stores exit to the decoder. Cross-page edges guard the
    // destination at execution time. Never recycle pages mid-group.
    static Emitter group[GROUP];
    W count=1,size=0,csize=0;
    group[0].entry=entry;group[0].pc=pc;
    for(W k=0;k<count;k++){
        Emitter *e=&group[k];
        ArmEntry *a=e->entry;
        W order=jit.frozen?a->order:NORMAL_ORDER;
        B want_s32=jit.frozen?a->s32:(page!=NULL||a->s32);
        *a=(ArmEntry){.heat=HEAT,.order=order,.s32=want_s32};
        e->use_icache=(page!=NULL&&!jit.unlinked&&!collect_edges&&(!rank_entries||jit.frozen));
        a->n=generate(e,e->pc);a->fp=e->fp;
        for(W i=0;i<2;i++){
            W dest=e->next[i];
            e->target[i]=NULL;e->fix[i]=0;e->remote[i]=0;
            if(!page||jit.unlinked||dest-BASE>=RAM)continue;
            W dest_p=(dest-BASE)/PAGE;
            if(jit.saved&&jit.map[dest_p]&&!epochs[dest_p])continue;
            ArmPage *dest_page=page_for((dest-BASE)/PAGE);
            if(!dest_page)continue;
            if(dest/PAGE!=e->pc/PAGE)e->remote[i]=epochs[(dest-BASE)/PAGE];
            ArmEntry *to=slot_at(dest_page,dest);
            if(!jit.frozen&&!to->n&&to->heat<HEAT&&count<GROUP){
                to->heat=HEAT;
                group[count].pc=dest;group[count++].entry=to;
            }
            e->target[i]=to;
        }
    }
    if(!entry->n)return 0;
    W ordinal=jit.compiled;
    for(W k=0;k<count;k++){
        Emitter *e=&group[k];
        if(!e->entry->n)continue;
        if(collect_edges&&!jit.frozen&&ordinal<PROFILE_BLOCKS)e->entry->counter=++ordinal;
        link_tail(e);
        if(e->size>=sizeof e->words/4){jit_clear();return 0;}
        e->entry->offset=jit.used+size;
        e->entry->cold_offset=e->cold_size?jit.cold_used+csize:0;
        size+=4*(prefix(e->entry)+e->size);
        csize+=4*e->cold_size;
    }
    if(jit.used+size>COLD_BASE||jit.cold_used+csize>JIT_BYTES){jit_clear();return 0;}
    if(jit.frozen==1){jit.used+=size;jit.cold_used+=csize;return 1;}
    // Code runs only on the emulation thread. Switch the affected pages
    // to RW only while publishing, then RX before making the entry live.
    W first=jit.used&~4095u,span=jit.used+size-first;
    W cfirst=jit.cold_used&~4095u,cspan=jit.cold_used+csize-cfirst;
    B *p=jit.code+jit.used,*cp=jit.code+jit.cold_used;
    if(!jit.frozen&&mprotect(jit.code+first,span,PROT_READ|PROT_WRITE))goto fail;
    if(!jit.frozen&&csize&&mprotect(jit.code+cfirst,cspan,PROT_READ|PROT_WRITE))goto fail;
    W *out=(W*)p,*cout=(W*)cp;
    for(W k=0;k<count;k++){
        Emitter *e=&group[k];
        ArmEntry *a=e->entry;
        if(!a->n)continue;
        *out++=0xe92d4ff8; // push {r3,r4-r11,lr}
        *out++=0xed2d8b04; // vpush {d8-d9}
        *out++=0xe1a09003; // mov r9,r3
        for(W i=0;i<NREGS;i++)if(a->input[i])*out++=input_load(i,a->input[i]);
        for(W mask=a->fin;mask;mask&=mask-1)*out++=fp_transfer(4+__builtin_ctz(mask),1);
        for(W i=0;i<e->exits;i++){
            W at=a->offset/4+prefix(a)+e->patch[i].at;
            W dest=a->cold_offset/4+e->patch[i].offset;
            e->words[e->patch[i].at]=(e->patch[i].cond<<28)|0x0a000000|((dest-at-2)&0xffffff);
        }
        for(W i=0;i<2;i++)if(e->fix[i]){
            ArmEntry *to=e->target[i];
            W dest=to->offset/4+prefix(to);
            W at=a->offset/4+prefix(a)+e->fix[i];
            e->words[e->fix[i]]=0xea000000|((dest-at-2)&0xffffff);
        }
        for(W i=0;i<e->cold_tramp_n;i++){
            W pos=e->cold_tramp[i],at=a->cold_offset/4+pos;
            e->cold[pos]=0xea000000|((0-at-2)&0xffffff);
        }
        for(W i=0;i<e->main_tramp_n;i++){
            W pos=e->main_tramp[i],at=a->offset/4+prefix(a)+pos;
            e->words[pos]=0xea000000|((0-at-2)&0xffffff);
        }
        for(W i=0;i<2;i++)if(e->xvalid[i]){
            W at=a->offset/4+prefix(a)+e->xpatch[i];
            W dest=a->cold_offset/4+e->xcold[i];
            add_xedge(4*at,0xea000000|((dest-at-2)&0xffffff),e->words[e->xpatch[i]],(e->next[i]-BASE)/PAGE);
        }
        for(W i=0;i<e->fault_n;i++)
            add_fault(a->offset+4*(prefix(a)+e->faults[i].at),a->cold_offset+4*e->faults[i].stub_off);
        memcpy(out,e->words,4*e->size);out+=e->size;
        if(e->cold_size){memcpy(cout,e->cold,4*e->cold_size);cout+=e->cold_size;}
        if(!jit.frozen&&page&&!jit.unlinked&&!collect_edges&&!rank_entries&&a->s32)
            icache[(e->pc>>2)&ICACHE_MASK]=(ICacheEntry){e->pc,(W)(uintptr_t)(jit.code+a->offset+4*PROLOGUE)|(a->fp?1u:0u)};
        jit.compiled++;
    }
    if(!jit.frozen){
        __builtin___clear_cache((char*)p,(char*)p+size);
        if(mprotect(jit.code+first,span,PROT_READ|PROT_EXEC))goto fail;
        if(csize){
            __builtin___clear_cache((char*)cp,(char*)cp+csize);
            if(mprotect(jit.code+cfirst,cspan,PROT_READ|PROT_EXEC))goto fail;
        }
    }
    jit.used+=size;jit.cold_used+=csize;
    return 1;
fail:
    fprintf(stderr,"JIT page publication failed, using interpreter\n");
    jit_stop();
    return 0;
}
static __attribute__((noinline)) void jit_handle_fault(W fpc){
    jit_fault_seen=0;
    jit.fault_traps++;
    uintptr_t fa=jit_fault_addr;
    int smc_hit=0;
    if((fa>=0x20000000u&&fa<0x20000000u+RAM)||(fa>=0x40000000u&&fa<0x40000000u+RAM)){
        W tpage=(W)((fa&(RAM-1))/PAGE);
        if(dirty[tpage]&JIT_VALID)smc_hit=1;
    }
    if(!smc_hit&&fpc-BASE<RAM&&!is_slow_pc(fpc)){
        W slot=(fpc>>2)&2047;
        if(fault_pc[slot]!=fpc){fault_pc[slot]=fpc;fault_cnt[slot]=1;}
        else if(++fault_cnt[slot]>=3){
            mark_slow_pc(fpc);
            fault_cnt[slot]=0;
            invalidate_slow_page((fpc-BASE)/PAGE);
        }
    }
}
static inline int jit_run_inner(W pc){
    if(__builtin_expect(!jit.code||pc-BASE>=RAM||(pc&3),0))return 0;
    if(__builtin_expect(jit_code_dirty,0))jit_sync_invalidations();
    if(__builtin_expect(!m.wide&&!jit.stats_on,1)){
        ICacheEntry *ic=&icache[(pc>>2)&ICACHE_MASK];
        if(__builtin_expect(ic->pc==pc,1)){
            W budget=m.event-m.count;
            if(__builtin_expect(budget>=MAX_OPS+2,1)){
                W tgt=ic->target;
                if(__builtin_expect(!(tgt&1u)||(m.cp[12]&(1u<<29)),1)){
                    if(budget>BUDGET)budget=BUDGET;
                    ArmCode code=(ArmCode)((uintptr_t)(tgt&~1u)-4*PROLOGUE);
                    B *mem_arg=fastmem_active?(B*)(uintptr_t)0xA0000000u:m.ram;
                    U out=code(&m,mem_arg,dirty,budget,&jit_rt);
                    W rem=(W)(out>>32),count=budget-rem;
                    jit_s32_dirty=1;
                    if(__builtin_expect(jit_fault_seen,0))jit_handle_fault((W)out);
                    m.pc=(W)out;m.count+=count;
                    jit.translated+=count;
                    return count!=0;
                }
                return 0;
            }
        }
    }
    W p=(pc-BASE)/PAGE;
    ArmPage *page=page_for(p);
    if(__builtin_expect(!page,0)){jit_clear();return 0;}
    ArmEntry *entry=slot_at(page,pc);
    if(!entry->n){
        if(entry->kind==2)return 0;
        int is_sc=0,is_mh=0;
        W head=0;
        if(entry->kind==0){
            head=word(m.ram+(pc-BASE));
            is_sc=jit_stream_candidate(head);
            is_mh=matrix_head(head);
            if(!is_sc&&!is_mh)entry->kind=1;
        }
#ifdef STREAM_LOOPS
        if(is_sc&&(head>>26!=3||jit_stream_signature(pc))&&
           stream_loop_ex(pc,head,jit_s32_dirty?jit_sync_s32:NULL,0))return 1;
#endif
        if(is_mh){
            int mk=matrix_kind(pc);
            if(mk){
                if(!jit.frozen&&!jit.unlinked&&!collect_edges&&compile_matrix(entry,pc,mk))
                    return jit_run_inner(pc);
                if(mk==DCACHE)jit_sync_s32();
                if(matrix_run(pc,mk))return 1;
            }else entry->kind=1;
        }
        if(entry->heat>=HEAT){if(entry->kind==1)entry->kind=2;return 0;}
        if(++entry->heat<HEAT)return 0;
        int plain_head=(entry->kind==1);
        if(!compile(entry,pc,page)){if(plain_head)entry->kind=2;return 0;}
    }
    if(entry->s32&&__builtin_expect(m.wide,0)){
        W w=m.wide;
        if((w&1u)&&m.hi==sx((W)m.hi)&&m.lo==sx((W)m.lo))w&=~1u;
        for(W msk=w>>1;msk;msk&=msk-1){
            W r=1+__builtin_ctz(msk);
            if(m.r[r]==sx((W)m.r[r]))w&=~(1u<<r);
        }
        m.wide=w;
        if(w){
            jit.wide_skips++;
            if(!jit_wide_mode&&jit.wide_skips>=1024){
                jit_sync_s32();jit_wide_mode=1;jit_clear();
                fprintf(stderr,"ARMJIT wide_mode=1 vi=%u wskips=%llu\n",m.vi,(unsigned long long)jit.wide_skips);
            }
            return 0;
        }
    }
    // During interactive play, profile dispatcher entries without
    // inserting a memory update into every executed ARM edge.
    if(__builtin_expect(rank_entries&&entry->counter!=65535,0))entry->counter++;
    W budget=m.event-m.count;
    if(entry->n>budget)return 0;
    if(budget>BUDGET)budget=BUDGET;
    // CP0 writes terminate or guard CU1. One CU1 check covers the entire block.
    if(entry->fp&&!(m.cp[12]&(1u<<29)))return 0;
    if(!jit.unlinked&&!collect_edges&&!rank_entries&&entry->s32){
        ICacheEntry *ic=&icache[(pc>>2)&ICACHE_MASK];
        if(__builtin_expect(ic->pc!=pc,0))
            *ic=(ICacheEntry){pc,(W)(uintptr_t)(jit.code+entry->offset+4*PROLOGUE)|(entry->fp?1u:0u)};
    }
    if(__builtin_expect(jit.stats_on,0))jit_rt.stats[0]=jit_rt.stats[1]=jit_rt.stats[2]=0;
    if(__builtin_expect(!entry->s32,0))jit_sync_s32();
    ArmCode code=(ArmCode)(jit.code+entry->offset);
    B *mem_arg=fastmem_active?(B*)(uintptr_t)0xA0000000u:m.ram;
    U out=code(&m,mem_arg,dirty,budget,&jit_rt);
    W rem=(W)(out>>32),count=budget-rem;
    if(entry->s32)jit_s32_dirty=1;
    if(__builtin_expect(jit_fault_seen,0))jit_handle_fault((W)out);
    if(jit.stats_on){
        jit.edges+=jit_rt.stats[0];
        jit.forwarded+=jit_rt.stats[1];
        jit.crossings+=jit_rt.stats[2];
    }
    m.pc=(W)out;m.count+=count;
    jit.translated+=count;
    return count!=0;
}
static inline int jit_run(W pc){
    int r=jit_run_inner(pc);
    jit_sync_s32();
    return r;
}
static void jit_report(void){
    if(jit.code)fprintf(stderr,"ARMJIT vi=%u blocks=%u bytes=%u pages=%u invalidated=%u resets=%u native=%llu interpreted=%llu links=%llu forwarded=%llu cross=%llu traps=%llu wskips=%llu\n",
        m.vi,jit.compiled,jit.used,jit.allocated,jit.invalidated,jit.resets,
        (unsigned long long)jit.translated,(unsigned long long)jit.slow,
        (unsigned long long)jit.edges,(unsigned long long)jit.forwarded,(unsigned long long)jit.crossings,
        (unsigned long long)jit.fault_traps,(unsigned long long)jit.wide_skips);
}
