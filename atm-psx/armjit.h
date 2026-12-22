/* ARMv7 A32 backend for the R3000A. Only the CPU worker publishes or
 * executes blocks. A helper may compile immutable snapshots. No persistent code pointers are part of a snapshot. */
#include <stddef.h>
#include <sys/mman.h>
#include <unistd.h>
#include "loops.h"
#define OFF(field) ((W)offsetof(Machine,field))
enum { MAX_INS=63, CACHE_BYTES=12*1024*1024, MAX_WORDS=3072 };
enum { EQ=0,NE=1,CS=2,CC=3,GE=10,LT=11,GT=12,LE=13,AL=14 };
typedef uint64_t (*Entry)(Machine*,B*,W,B*,const W*);
enum { ENTRY_WORDS=2 };
static W enter_stub,budget_stub;
typedef struct { W pc,ins,older,words,direct; /* 0 independent, 1 direct link, even memory epoch tag */ W code[]; } Code;
#define STALE 0x80000000u
static B *arena;
static int compact,cross_page;
enum { RECOVERY_MAX=131072, ORIGINAL_MAX=512*1024, DIRECT_EDGES_MAX=16384 };
typedef struct {W pc;B count,slot,delay,hold,write[6];} Recovery;
typedef struct {W src_page,next;} DirectEdge;
static Recovery recovery[RECOVERY_MAX];
static W originals[ORIGINAL_MAX];
static DirectEdge direct_edges_arr[DIRECT_EDGES_MAX];
static W direct_head[RAM/256],direct_edges_used;
static int jit_step_now;
static W recovery_used,original_used,slow_stub,chain_stub,jump_stub,slow_calls;
static const W *original_code(Code *p){
    return p->words&STALE?originals+(p->words&~STALE):p->code+p->words;
}
static W used_bytes,host_page,lookup[RAM/4],generated,recycled,invalidated,executed;
/* Writable link slots are separate from the RX code arena. Only aligned
 * cached RAM targets get a link. Clear the entire page before revalidation. */
static W links[RAM/4],load_links[RAM/4];
static int v2;
static W closed_loops,retained,fast_scratch,folded,merges,shared_tails,long_blocks;
static W slots,spills,extensions,direct_edges,load_edges;
static inline W host(W i){return i<4?8+i:i==4?14:3;}
static int enabled,linking,edges,close_regions;
static W loop_edges,pair_edges;
static W packed_pairs,projection_pairs;
static int fuse_pairs;
static int grouped,burst,specialize_gte,handoff,sweep,polling,rwx,fast_mmio;
enum { PENDING=16384, RECENT=32 };
typedef struct {W pc,delay,pos,version;} Pending;
static Pending pending[PENDING];
static W versions[RAM/256];
static W recent[RECENT],cursor,queued,hand_runs,hand_blocks,reused,swept,flush_bytes,reopens;
static B polls[RAM/4];
static W batches,protected_end,rx_end,extra_blocks,mem_runs;
/* r4 Machine, r5 RAM/fastmem base, r6 instruction budget, r7 dirty bitmap.
 * r8-r11 hold guest values across C calls. r3 carries branch target over slot.
 * V2 also allocates lr and r3 between branches, saving them around BLX.
 * The return pair is r0 next PC, r1 budget left. */
typedef struct {
    B reg[6],dirty,lock,age[6],delay,hold,slot;
} Map;
typedef struct {Map map; W patch,resume,ins,target,cond,taken,indexed,span,trap;} Exit;
typedef struct {W trap_word,stub_word;} BlockTrap;
typedef struct {
    W words[MAX_WORDS],n,pc,ins,exits,predicate;
    uint64_t uses[35];
    W known,value[32],root,incoming,direct;
    Map map;
    Exit exit[3*MAX_INS];
    BlockTrap traps[4*MAX_INS];
    W trap_n;
} Emitter;
static Emitter t;
static W gte_end_ins;
static int live_gte;
#if defined(ASYNC_JIT) || defined(EMIT_WORKER)
typedef struct {
    W state,pc,count,epoch,words[MAX_INS];
    B kinds[MAX_INS];
    int target,invalid;
    Emitter result;
} CompileJob;
void bg_emit(CompileJob *j);
#endif
#ifdef ARM_SAMPLER
#include "arm_samples.h"
#else
#define TAG(n) ((void)0)
#endif
static inline void emit32(W w){
#ifdef ARM_SAMPLER
    if(t.n<MAX_WORDS)tags[t.n]=sample_tag;
#endif
    if(t.n<MAX_WORDS)t.words[t.n++]=w;
}
static void constant(W r,W x){
    if(~x<=255){emit32(0xe3e00000|r<<12|~x);return;}
    if(x<=255){emit32(0xe3a00000|r<<12|x);return;}
    emit32(0xe3000000|r<<12|((x&0xf000)<<4)|(x&4095));
    if(x>>16)emit32(0xe3400000|r<<12|((x>>12)&0xf0000)|((x>>16)&4095));
}
#ifdef ARM_TRAFFIC
/* Diagnostic build only. Preserve scratch values and condition flags even
 * between a guest CMP and its side exit. Never use these blocks for timing. */
static struct {W entries,delayed,direct,reads,spills,flushes,calls,saves,xyz,vertex_store,neon_load,rtps_inputs,attempts,matches,regions;} traffic;
static W hot_entries[RAM/4];
static void count_native(W *counter,W cond){
    emit32(0xe92d5000); /* push {ip,lr} */
    constant(12,(uintptr_t)counter);
    emit32(0xe59ce000);
    emit32(cond<<28|0x028ee001); /* add{cond} lr,lr,#1 */
    emit32(0xe58ce000);
    emit32(0xe8bd5000);
}
#define HIT(field,cond) count_native(&traffic.field,cond)
#else
#define HIT(field,cond) ((void)0)
#endif
static void move(W d,W a){if(d!=a)emit32(0xe1a00000|d<<12|a);}
static void read_field(W r,W off){emit32(0xe5940000|r<<12|off);}
static void write_field(W r,W off){emit32(0xe5840000|r<<12|off);}
static void branch(W cond,W target){emit32(cond<<28|0x0a000000|((target-t.n-2)&0xffffff));}
static void ubfx(W d,W a,W start,W bits){
    emit32(0xe7e00050|(bits-1)<<16|d<<12|start<<7|a);
}
static void call_c(uintptr_t fn){
    int save=t.map.slot||t.map.reg[4]||t.map.reg[5]||(t.map.delay&&t.map.hold>=4);
    HIT(calls,AL);
    if(save)HIT(saves,AL);
    if(save)emit32(0xe92d4008); /* push {r3,lr} */
    constant(12,fn);emit32(0xe12fff3c); /* blx ip */
    if(save)emit32(0xe8bd4008);
}
static void flush_map(Map s){
    for(W i=0;i<slots;i++)if(s.dirty&(1<<i)){
        HIT(flushes,AL);write_field(host(i),s.reg[i]*4);
    }
}
/* Per-block read positions, including HI/LO and the synthetic zero.
 * A later definition may make a hint conservative. Never omit a writeback
 * based on a hint: the scalar core can observe any side exit. */
static void plan(W pc,W count){
    memset(t.uses,0,sizeof t.uses);
    for(W i=0;i<count;i++){
        W op=ram(pc+4*i),c=op>>26,fn=op&63,rs=op>>21&31,rt=op>>16&31;
        if(!op)continue;
        if(!c&&(fn==16||fn==18))t.uses[fn==16?33:32]|=1ULL<<i;
        if((!c&&(fn==4||(fn>=6&&fn<=9)||fn==17||fn==19||fn>=24))||
           c==1||(c>=4&&c<15)||c>=32)t.uses[rs?rs:34]|=1ULL<<i;
        if((!c&&(fn<=7||fn>=24))||c==4||c==5||(c==18&&(rs==4||rs==6))||
           c==34||c==38||c==40||c==41||c==42||c==43||c==46)t.uses[rt?rt:34]|=1ULL<<i;
    }
}
static W allocate(void){
    W best=slots,score=0;
    for(W i=0;i<slots;i++)if(!(t.map.lock&(1<<i))){
        if(!t.map.reg[i]){best=i;break;}
        W cost=MAX_INS-t.map.age[i];
        if(v2){
            uint64_t reads=t.uses[t.map.reg[i]]>>(t.ins+1);
            cost=2*(reads?(W)__builtin_ctzll(reads):MAX_INS)+!(t.map.dirty&(1<<i));
        }
        if(best==slots||cost>score){best=i;score=cost;}
    }
    if(best==slots){t.n=MAX_WORDS;return 0;}
    extensions+=best>=4;
    if(t.map.dirty&(1<<best)){HIT(spills,AL);write_field(host(best),t.map.reg[best]*4);spills++;}
    t.map.dirty&=~(1<<best);
    t.map.reg[best]=0;t.map.lock|=1<<best;
    return best;
}
static W mapped(W g,int writing){
    if(!g&&writing)return 2; /* discard the result */
    W name=g?g:34,i=0;
    while(i<slots&&t.map.reg[i]!=name)i++;
    if(i==slots){
        i=allocate();t.map.reg[i]=name;
        if(!writing){
            if(g){HIT(reads,AL);read_field(host(i),4*g);}
            else constant(host(i),0);
        }
    }
    t.map.age[i]=t.ins+1;t.map.lock|=1<<i;
    if(writing)t.map.dirty|=1<<i;
    return host(i);
}
static W result(W g){
    if(g&&g<32)t.known&=~(1u<<g);
    return mapped(g,1);
}
static W source(W g){return mapped(g,0);}
static W delayed(W g){
    if(!g)return 2;
    t.map.lock|=32; /* a pending value must survive a branch using r3 */
    t.map.hold=allocate();t.map.delay=g;
    return host(t.map.hold);
}
static void retire_load(void){
    /* Sources for this instruction already refer to the old value. */
    if(!t.map.delay)return;
    for(W i=0;i<slots;i++)if(t.map.reg[i]==t.map.delay){
        t.map.reg[i]=0;t.map.dirty&=~(1<<i);
    }
    t.known&=~(1u<<t.map.delay);
    W k=t.map.hold;
    t.map.reg[k]=t.map.delay;t.map.age[k]=t.ins+1;
    t.map.dirty|=1<<k;t.map.delay=0;
}
static int cached_pc(W pc){return pc-0x80006000u<RAM-0x6000;}
static int static_target(W count,int target){
    W next=t.pc+count*4;
    if(!cached_pc(next))return 0;
    if(!target)return 1;
    W op=ram(next-8),code=op>>26;
    if(!code)return 0; /* JR or JALR */
    if(code==2||code==3)return cached_pc(((next-4)&0xf0000000)|((op&0x3ffffff)<<2));
    return cached_pc(next-4+4*(W)(I)op);
}
static void chain_tail(W count,int target,W delay){
    if(static_target(count,target)){
        /* Both successors are aligned KSEG0 RAM. Fetch the destination
         * and its dirty byte independently, without a range branch. */
        constant(2,(uintptr_t)(delay?load_links:links)-0x80000000u);
        ubfx(1,0,8,13);
        emit32(0xe792c000); /* ldr ip,[r2,r0] */
        emit32(0xe7d71001); /* ldrb r1,[r7,r1] */
    }else{
        /* r0 = guest target. Use the same physical alias and page checks as
         * the C dispatcher. Guard indirect JR/JALR targets before indexing. */
        emit32(0xe2401102); /* sub r1,r0,#0x80000000 */
        emit32(0xe3510602); /* cmp r1,#0x200000 */
        /* Outside KSEG0, force an unaligned index and take the slow path. */
        emit32(0x23a01001); /* movhs r1,#1 */
        emit32(0xe3110003); /* tst r1,#3 */
        constant(2,(uintptr_t)(delay?load_links:links));
        emit32(0x0792c001); /* ldreq ip,[r2,r1] */
        emit32(0x07d71421); /* ldrbeq r1,[r7,r1,lsr #8] */
        emit32(0x13a01000); /* movne r1,#0 */
    }
    /* r1 holds a dirty/state byte or 0 when invalid. Only live code (2)
     * sets carry and zero, then a null destination clears carry again. */
    emit32(0xe3510002); /* cmp r1,#2 */
    if(delay){
        /* Load variants carry a register tag above a 24-bit arena offset.
         * A dirty page leaves Z clear. A missing link has tag zero. */
        _Static_assert(CACHE_BYTES<=1u<<24,"load link offset");
        emit32(0xe1a02c2c); /* mov r2,ip,lsr #24 */
        emit32(0x23520000|delay); /* cmpcs r2,#delay */
        emit32(0xe3ccc4ff); /* bic ip,ip,#0xff000000 */
        constant(2,(uintptr_t)arena);
        emit32(0x0082f00c); /* addeq pc,r2,ip */
        return;
    }
    emit32(0x235c0001); /* cmpcs ip,#1 */
    emit32(0x212fff1c); /* bxcs ip */
}
/* Rare exceptions share a register recovery path. The six saved A32
 * registers are r3,r8,r9,r10,r11,lr in ascending stack order. Restore only
 * guest-visible values, including an unretired load and a branch slot. */
static uint64_t recover(W index,const W *saved,W remaining){
    const Recovery *r=&recovery[index];
    slow_calls++;
    jit_step_now=1;
    for(W i=0;i<6;i++)if(r->write[i]){
#ifdef ARM_TRAFFIC
        traffic.flushes++;
#endif
        m.r[r->write[i]]=saved[i];
    }
    if(r->delay){m.load=r->delay;m.value=saved[r->hold+1];}
    if(r->slot){m.slot=1;m.next=saved[0];}
#ifdef JIT_AUDIT
    audit_recovery(r->pc);
#endif
    return ((uint64_t)(remaining-r->count)<<32)|r->pc;
}
static int make_stubs(void){
    /* One immutable RX page preceding the recyclable arena. Both mappings
     * start RW, and no instructions execute before publication. */
    B *base=arena-host_page;
    t.n=0;
    /* One AAPCS prologue for all C entries. The fifth argument is
     * the same entry address used by the native link tables. */
    enter_stub=(uintptr_t)base;
    emit32(0xe92d5ff0); /* push {r4-r12,lr} */
    move(4,0);move(5,1);move(6,2);move(7,3);
    emit32(0xe59df028); /* ldr pc,[sp,#40] */
    budget_stub=(uintptr_t)base+t.n*4;
    /* BLCC at entry leaves LR immediately after the budget check.
     * Recover the exact guest PC only on an exhausted chain. */
    emit32(0xe51e0000|(offsetof(Code,code)+ENTRY_WORDS*4));
    move(1,6);emit32(0xe8bd9ff0);
    slow_stub=(uintptr_t)base+t.n*4;
    emit32(0xe92d4f08); /* push {r3,r8-r11,lr} */
    move(1,13);move(2,6);constant(12,(uintptr_t)recover);
    emit32(0xe12fff3c);emit32(0xe28dd018);emit32(0xe8bd9ff0);
    t.pc=0x80010000;
    chain_stub=(uintptr_t)base+t.n*4;
    chain_tail(1,0,0);move(1,6);emit32(0xe8bd9ff0);
    t.pc=0;
    jump_stub=(uintptr_t)base+t.n*4;
    chain_tail(1,0,0);move(1,6);emit32(0xe8bd9ff0);
    if(t.n*4>host_page)return 0;
    memcpy(base,t.words,t.n*4);
    __builtin___clear_cache((char*)base,(char*)arena);
    return !mprotect(base,host_page,PROT_READ|PROT_EXEC);
}
static int stable_position(void){
    return used_bytes+sizeof(Code)+4*(MAX_WORDS+MAX_INS)<=CACHE_BYTES;
}
static void jump_stub_at(W addr){
    W start=(uintptr_t)(arena+used_bytes+sizeof(Code));
    branch(AL,(addr-start)>>2);
}
/* A native B bypasses the link table. Both ends must share a guest page
 * so one dirty byte invalidates the entire chain. Do not resurrect these
 * sources by comparing only their own guest words after a page change.
 * Never patch RX memory or reference an arena that publish may recycle. */
static int direct_tail(W dest,W delay){
    W page=(dest&(RAM-1))>>8,src_page=(t.root&(RAM-1))>>8;
    int inter=page!=src_page;
    if(!cached_pc(dest)||(inter&&(!cross_page||versions[page]||versions[src_page]))||
       used_bytes+sizeof(Code)+4*(MAX_WORDS+MAX_INS)>CACHE_BYTES)return 0;
    W start=(uintptr_t)(arena+used_bytes+sizeof(Code));
    W index=(dest&(RAM-1))>>2,entry=links[index];
    if(delay){
        W tag=load_links[index];
        entry=(tag>>24)==delay?(uintptr_t)arena+(tag&0xffffff):0;
    }
    if(dest==t.root&&delay==t.incoming&&!poll_head(dest)&&!stride_head(dest))entry=start;
    if(!entry)return 0;
    if(inter&&direct_edges_used+1>=DIRECT_EDGES_MAX)return 0;
    if(page<4096)emit32(0xe5d71000|page);
    else {constant(1,page);emit32(0xe7d71001);}
    emit32(0xe3510002);
    HIT(direct,EQ);
    branch(EQ,(entry-start)>>2); /* entry checks r6 before touching state */
    if(inter){
        direct_edges_arr[++direct_edges_used]=(DirectEdge){src_page,direct_head[page]};
        direct_head[page]=direct_edges_used;
    }
    t.direct=1;direct_edges++;
    return 1;
}
#ifndef EMIT_WORKER
static W path_sites,path_regions;
static W path_target(W pc,W op,W k){
    if(!path_links)return 0;
    ReturnPath *p=path_at(pc);
    W dest=p->dest[k];
    if(p->pc!=pc||p->op!=op||p->hits[k]<2||(dest&3)||!cached_pc(dest))return 0;
    return dest;
}
/* r0 contains the JR/JALR target captured before the delay slot.
 * On mismatch or dirty code use the normal indirect chain. */
static void return_links(W count){
    W pc=t.pc+count*4-8,op=ram(pc);
    if((op>>26)||((op&63)!=8&&(op&63)!=9))return;
    for(W i=0;i<2;i++){
        W dest=path_target(pc,op,i);
        if(!dest)continue;
        W start=t.n;
        constant(1,dest);emit32(0xe1500001);
        HIT(attempts,AL);HIT(matches,EQ);
        W miss=t.n;emit32(0);
        if(!direct_tail(dest,0)){t.n=start;continue;}
        if(miss<MAX_WORDS)t.words[miss]=0x1a000000|((t.n-miss-2)&0xffffff);
        path_sites++;
    }
}
#endif
static void finish(Map s,W count,int target,int link,W known){
    flush_map(s);
    if(s.delay){
        constant(0,s.delay);write_field(0,OFF(load));write_field(host(s.hold),OFF(value));
    }
    if(s.slot){
        constant(0,1);write_field(0,OFF(slot));write_field(3,OFF(next));
    }
    if(!target)known=t.pc+count*4;
    else if(v2&&!known&&count>=2){
        W next=t.pc+count*4-4,op=ram(next-4);
        if((op>>26)==2||(op>>26)==3)known=(next&0xf0000000)|((op&0x3ffffff)<<2);
    }
    if(linking&&link&&!s.slot&&(!s.delay||(v2&&handoff))){
        emit32(0xe2466000|count); /* sub r6,r6,#count */
        if(s.delay)load_edges++;
        /* A direct successor no longer consumes r0, even on budget
         * exhaustion. Materialize its PC only on a dirty-page miss. */
        int direct=v2&&direct_tail(known,s.delay);
        if(!target||known)constant(0,known);else move(0,3);
        if(!direct){
#ifndef EMIT_WORKER
            if(path_links&&v2&&target&&!known&&!s.delay&&count>=2)return_links(count);
#endif
            if(compact&&!s.delay&&stable_position()){
                jump_stub_at(static_target(count,target)?chain_stub:jump_stub);
                shared_tails++;return;
            }
            chain_tail(count,target,s.delay);
        }
        move(1,6);
    }else{
        if(!target||known)constant(0,known);else move(0,3);
        emit32(0xe2461000|count); /* sub r1,r6,#count */
    }
    emit32(0xe8bd9ff0); /* pop {r4-r12,pc} */
}
static Exit *side_exit(W count){
    Exit *e=&t.exit[t.exits++];
    *e=(Exit){t.map,t.n,0,count,0,NE,0,0,0,~0u};
    emit32(0);return e;
}
static Exit *trap_exit(W count){
    Exit *e=&t.exit[t.exits++];
    *e=(Exit){t.map,0,0,count,0,AL,0,0,0,t.n};
    return e;
}
static void emit_exits(void){
    for(W i=0;i<t.exits&&t.n<MAX_WORDS;i++){
        Exit *e=t.exit+i;
        if(e->trap==~0u){
            t.words[e->patch]=(e->cond<<28)|0x0a000000|((t.n-e->patch-2)&0xffffff);
            if(e->resume){
                /* r0 still contains the effective address. Only 1f800000
                 * through 1f8003ff is scratchpad. Devices take a scalar step. */
                ubfx(1,0,10,19);
                emit32(0xe3510a7e); /* cmp r1,#0x7e000 */
                W fail_sp=0;
                if(e->span){
                    fail_sp=t.n;emit32(0); /* bne fail_sp */
                    ubfx(2,0,0,10);
                    emit32(0xe2822000|e->span);
                    emit32(0xe3520b01); /* cmp r2,#1024 */
                }
                /* Indexed word loads use r5 + (r1 << 2) on either path. */
                if(fastmem_active){
                    /* r5 is fastmem_base and r0 already holds the aligned scratchpad offset. */
                }else if(e->indexed){
                    ubfx(1,0,2,8);
                    _Static_assert(OFF(io)-OFF(ram)==0x200000,"scratch offset");
                    emit32(0xe2811702); /* add r1,r1,#0x80000 words */
                }else{
                    ubfx(1,0,0,10);
                    emit32(0xe2811602); /* add r1,r1,#0x200000 bytes */
                    emit32(0xe0851001);
                }
                branch(e->span?CC:EQ,e->resume);
                if(e->span)t.words[fail_sp]=(NE<<28)|0x0a000000|((t.n-fail_sp-2)&0xffffff);
            }
        }else if(t.trap_n<sizeof t.traps/sizeof *t.traps){
            t.traps[t.trap_n++]=(BlockTrap){e->trap,t.n};
        }
        if(compact&&!e->target&&stable_position()&&recovery_used<RECOVERY_MAX){
            Recovery *r=&recovery[recovery_used];
            Map *s=&e->map;
            *r=(Recovery){.pc=t.pc+4*e->ins,.count=e->ins,.slot=s->slot,
                          .delay=s->delay,.hold=s->hold};
            for(W j=0;j<slots;j++)if(s->dirty&(1u<<j))r->write[j==5?0:j+1]=s->reg[j];
            constant(0,recovery_used++);
            jump_stub_at(slow_stub);
            continue;
        }
        if(!v2&&e->taken)constant(3,e->taken);
        finish(e->map,e->ins,e->target,e->target,v2?e->taken:0);
    }
}
static void add_offset(W dest,W base,S disp){
    if(!disp){move(dest,base);return;}
    W magnitude=(W)abs(disp);
    if(magnitude<=255||(magnitude<=1020&&!(magnitude&3))){
        W imm=magnitude<=255?magnitude:0xf00|(magnitude>>2);
        emit32((disp<0?0xe2400000:0xe2800000)|base<<16|dest<<12|imm);
    }else{
        constant(12,disp);
        emit32(0xe080000c|base<<16|dest<<12);
    }
}
static void memory_op(W op,W a,W b,int kind){
    W code=op>>26,rt=op>>16&31;
    int merge=code==42||code==46;
    int store=code==40||code==41||code==43||code==58||merge;
    W size=code==32||code==36||code==40?1:code==33||code==37||code==41?2:4;
    W rs=op>>21&31;
    int indexed=code==35||code==43||code==50||code==58||merge;
    B ak=specialize_mem?address_kinds[((t.pc&(RAM-1))>>2)+t.ins]:0;
    W addr=(t.value[rs]+(I)op)&0x1fffffff;
    int fixed=specialize_mem&&(t.known&(1u<<rs))&&!merge&&code!=34&&code!=38&&
        !(size==2&&!store&&(addr&1));
    int direct_ptr=0;
    Exit *store_trap=NULL;
    if(fixed&&(addr-0x1f800000<1024||
       (addr<0x800000&&(!store||(addr&(RAM-256))!=(t.pc&(RAM-256)))))){
        if(fastmem_active){
            if(!(store&&addr<0x800000&&(ak&16))){
                W foff=(addr<0x800000?(addr&(RAM-1)):(0x1f800000u|(addr&1023)))&-size;
                if(indexed)constant(1,foff>>2);
                else {constant(1,foff);emit32(0xe0851001);}
                if(store&&addr<0x800000){
                    store_trap=trap_exit(t.ins);
                    if(!t.direct)t.direct=memory_epoch[(t.pc&(RAM-1))>>8]+2;
                }
                folded++;
                goto access;
            }
        }else{
            W offset=addr<0x800000?(addr&(RAM-1)):RAM+(addr&1023);
            offset&=-size;
            if(indexed)constant(1,offset>>2);
            else {constant(1,offset);emit32(0xe0851001);}
            if(store&&offset<RAM){
                constant(2,offset>>8);
                emit32(0xe7d7c002); /* ldrb ip,[r7,r2] */
                emit32(0xe31c0002); /* tst ip,#2 */
                side_exit(t.ins)->cond=NE;
            }
            folded++;
            goto access;
        }
    }
    /* Zero displacement needs no temporary copy before the BIC.
     * Keep the original address for halfword alignment and MMIO. */
    int single=fastmem_active&&!merge&&code!=34&&code!=38&&!(ak&8)&&!(store&&(ak&16));
    int io=specialize_mem&&fast_mmio&&code!=50&&code!=58&&
        ((ak&15)==4||(!store&&(ak&15)==6));
    W direct_base=single&&!io&&!(I)op&&(size!=2||store)?a:0;
    if(!direct_base)add_offset(0,a,(I)op);
    if(size==2&&!store){
        emit32(0xe3100001); /* preserve the scalar odd-halfword read */
        side_exit(t.ins);
    }else if(code==34||code==38)emit32(0xe2002003); /* byte offset */
    else if(size!=1&&!indexed&&!fastmem_active)emit32(0xe3c00000|(size-1));
    if(code==34||code==38){
        /* Preserve the lane in r2. LWL/LWR can alternate between RAM
         * and scratchpad at one site. Validate before load retirement. */
        if(fastmem_active){
            emit32(0xe3c0023e); /* bic r0,r0,#0xe0000003 */
            emit32(0xe310057e); /* tst r0,#0x1f800000 */
            Exit *miss=side_exit(t.ins);
            miss->resume=t.n; /* validate all 19 scratchpad address bits */
            emit32(0xe7951000); /* ldr r1,[r5,r0] */
            goto merge_load;
        }
        emit32(0xe3c00003);
    }
    if(!fastmem_active&&specialize_mem&&(ak&15)==1){
        /* An observed address is only a prediction. Guard all 19 bits
         * before the operation. On a type change step() retrains the site. */
        ubfx(1,0,10,19);emit32(0xe3510a7e);side_exit(t.ins);
        if(indexed){ubfx(1,0,2,8);emit32(0xe2811702);}
        else {ubfx(1,0,0,10);emit32(0xe2811602);emit32(0xe0851001);}
        fast_scratch++;
        /* A code-page data write need not invalidate a still-valid
         * specialization. Retrain only after a change of memory kind. */
        if(!t.direct)t.direct=memory_epoch[(t.pc&(RAM-1))>>8]+2;
        goto access;
    }
    if(specialize_mem&&fast_mmio&&!merge&&code!=34&&code!=38&&code!=50&&code!=58&&
       (ak&15)==4){
        if(store){
            move(1,b);constant(2,size);call_c((uintptr_t)io_write_pure);
            emit32(0xe3500000); /* cmp r0,#0 */
            side_exit(t.ins)->cond=EQ;
            retire_load();
        }else{
            constant(1,size);emit32(0xe2462000|(t.ins+1));
            call_c((uintptr_t)io_read_pure);
            emit32(0xe3510000); /* cmp r1,#0 */
            side_exit(t.ins)->cond=EQ;
            retire_load();
            W d=delayed(rt);
            if(code==32)emit32(0xe6af0070|d<<12);
            else if(code==33)emit32(0xe6bf0070|d<<12);
            else move(d,0);
        }
        if(!t.direct)t.direct=memory_epoch[(t.pc&(RAM-1))>>8]+2;
        return;
    }
    if(specialize_mem&&fast_mmio&&!store&&!merge&&code!=34&&code!=38&&code!=50&&
       (ak&15)==6){
        emit32(0xe310057e); /* tst r0,#0x1f800000 */
        W to_mmio=t.n;emit32(0);
        if(indexed){
            ubfx(1,0,2,19);
            emit32(0xe7950101); /* ldr r0,[r5,r1,lsl #2] */
        }else{
            ubfx(1,0,0,21);
            emit32(0xe0851001); /* add r1,r5,r1 */
            emit32(code==32?0xe1d100d0:code==33?0xe1d100f0:
                   code==36?0xe5d10000:0xe1d100b0);
        }
        W to_done=t.n;emit32(0);
        t.words[to_mmio]=(NE<<28)|0x0a000000|((t.n-to_mmio-2)&0xffffff);
        constant(1,size);emit32(0xe2462000|(t.ins+1));
        call_c((uintptr_t)io_read_pure);
        emit32(0xe3510000); /* cmp r1,#0 */
        side_exit(t.ins)->cond=EQ;
        if(code==32)emit32(0xe6af0070);
        else if(code==33)emit32(0xe6bf0070);
        t.words[to_done]=(AL<<28)|0x0a000000|((t.n-to_done-2)&0xffffff);
        retire_load();
        move(delayed(rt),0);
        if(!t.direct)t.direct=memory_epoch[(t.pc&(RAM-1))>>8]+2;
        return;
    }
    if(single){
        emit32((size==4?0xe3c0023e:size==2?0xe3c0021e:0xe3c0020e)|direct_base<<16);
        Exit *miss=trap_exit(t.ins);
        if(!t.direct)t.direct=memory_epoch[(t.pc&(RAM-1))>>8]+2;
        retire_load();
        if(store){
            if(code==58){
                emit32(0xe0851000); /* add r1,r5,r0 */
                if(rt==28||rt==29){
                    emit32(0xe92d000a);constant(0,rt);call_c((uintptr_t)from_gte);emit32(0xe8bd000a);
                }else{
                    read_field(0,OFF(d)+4*(rt==15?14:rt));
                    if(rt==1||rt==3||rt==5||(rt>=8&&rt<12))emit32(0xe6bf0070);
                    if(rt==7||(rt>=16&&rt<20))emit32(0xe6ff0070);
                }
                miss->trap=t.n;
                emit32(0xe5810000); /* str r0,[r1] */
            }else{
                miss->trap=t.n;
                emit32((size==4?0xe7850000:size==1?0xe7c50000:0xe18500b0)|b<<12);
            }
        }else if(code==50){
            miss->trap=t.n;
            emit32(0xe7951000); /* ldr r1,[r5,r0] */
            if(rt==15||rt==28||rt==30||rt==31){constant(0,rt);call_c((uintptr_t)to_gte);}
            else write_field(1,OFF(d)+4*rt);
        }else{
            W d=delayed(rt);
            miss->trap=t.n;
            emit32((code==32?0xe19500d0:code==33?0xe19500f0:code==36?0xe7d50000:
                    code==37?0xe19500b0:0xe7950000)|d<<12);
        }
        return;
    }
    if(fastmem_active){
        direct_ptr=1;
        if(specialize_mem&&(ak&15)==1){
            ubfx(1,0,10,19);emit32(0xe3510a7e);side_exit(t.ins);
            ubfx(1,0,0,10);
            if(size!=1)emit32(0xe3c11000|(size-1));
            constant(12,(uintptr_t)scratch_mem);
            emit32(0xe08c1001); /* add r1,ip,r1 */
            fast_scratch++;
            if(!t.direct)t.direct=memory_epoch[(t.pc&(RAM-1))>>8]+2;
        }else{
            ubfx(1,0,0,21);
            if(size!=1)emit32(0xe3c11000|(size-1));
            emit32(0xe310057e); /* tst r0,#0x1f800000 */
            side_exit(t.ins);
            if(store){
                emit32(0xe7d7c421); /* ldrb ip,[r7,r1,lsr #8] */
                emit32(0xe31c0002); /* tst ip,#2 */
                side_exit(t.ins)->cond=NE;
            }
            constant(12,(uintptr_t)ram_mem);
            emit32(0xe08c1001); /* add r1,ip,r1 */
        }
    }else{
        if(indexed)ubfx(1,0,2,19);
        else ubfx(1,0,0,21);
        emit32(0xe310057e); /* tst r0,#0x1f800000 */
        Exit *miss=side_exit(t.ins);
        miss->indexed=indexed;
        if(!indexed)emit32(0xe0851001); /* add r1,r5,r1 */
        if(store){
            ubfx(2,0,8,13);
            emit32(0xe7d7c002); /* ldrb ip,[r7,r2] */
            emit32(0xe31c0002); /* tst ip,#2 */
            side_exit(t.ins)->cond=NE;
        }
        miss->resume=t.n;
    }
access:
    TAG(store?12:11);retire_load();
    if(merge){
        /* r0 still carries the byte lane. Preserve the opposite bytes of
         * the aligned RAM/scratch word. Device accesses exited above. */
        emit32(0xe2002003);emit32(0xe1a02182);
        if(code==42)emit32(0xe2622018);
        emit32(direct_ptr?0xe5910000:0xe7950101);emit32(0xe3e0c000);
        W shift=code==42?32:0;
        emit32(0xe1c0021c|shift);
        emit32(0xe1800210|shift|b);
        emit32(direct_ptr?0xe5810000:0xe7850101);merges++;
    }else if(store){
        if(code==58){
            if(rt==28||rt==29){
                emit32(0xe92d000a);constant(0,rt);call_c((uintptr_t)from_gte);emit32(0xe8bd000a);
            }else{
                read_field(0,OFF(d)+4*(rt==15?14:rt));
                if(rt==1||rt==3||rt==5||(rt>=8&&rt<12))emit32(0xe6bf0070);
                if(rt==7||(rt>=16&&rt<20))emit32(0xe6ff0070);
            }
            b=0;
        }
        if(store_trap)store_trap->trap=t.n;
        emit32(((size==4?(direct_ptr?0xe5810000:0xe7850101):size==1?0xe5c10000:0xe1c100b0))|b<<12);
    }else if(code==34||code==38){
        /* Merge the previous pending value for adjacent LWL/LWR. The
         * source can be evicted by delayed(), so preserve it first. */
        emit32(0xe5911000); /* aligned word */
merge_load:
        retire_load();
        move(0,b);
        W d=delayed(rt);
        emit32(0xe1a02182); /* byte offset * 8 */
        if(code==34)emit32(0xe2622018); /* 24 - shift */
        emit32(0xe3e0c000); /* mvn ip,#0 */
        emit32(0xe1c0021c|(code==38?32:0)); /* bic r0,r0,ip,lsl/lsr r2 */
        emit32(0xe1800211|d<<12|(code==38?32:0)); /* orr d,r0,r1,lsl/lsr r2 */
    }else if(code==50){
        emit32(direct_ptr?0xe5911000:0xe7951101);
        if(rt==15||rt==28||rt==30||rt==31){constant(0,rt);call_c((uintptr_t)to_gte);}
        else write_field(1,OFF(d)+4*rt);
    }else{
        W d=delayed(rt);
        emit32((code==32?0xe1d100d0:code==33?0xe1d100f0:code==36?0xe5d10000:
                code==37?0xe1d100b0:direct_ptr?0xe5910000:0xe7950101)|d<<12);
    }
}
/* Packet writes, stack spills and vertex loads often use one base and
 * ascending offsets. Compute the host pointer once, then use ARM offsets.
 * A range that would cross the dirty page (stores) or the scratchpad
 * boundary (loads) exits before committing any guest-visible state. */
static int vertex_jit,wide_edges,mixed_runs,wide_memory,register_edges;
static W extended_edges,mixed_groups;
static W vertex_sites,store_sites,neon_sites,project_sites;

/* Forward a pair of MTC2 operands to RTPS in ARM argument registers.
 * Only commute independent, non-trapping ALU operations. A loop entry,
 * any observer of COP2 or a possible exit ends the match. RTPS uses
 * the original inputs before the ALU is allowed to overwrite them. */
static W project_span(W at,W left,W head){
    if(!specialize_gte||left<3)return 0;
    W xy=ram(at),z=ram(at+4);
    if((xy&0xffe0ffff)!=0x48800000||(z&0xffe0ffff)!=0x48800800)return 0;
    for(W i=2;i<left&&i<=5;i++){
        if(head<=i)return 0;
        W op=ram(at+4*i),code=op>>26,fn=op&63;
        if(op>>25==0x25&&(op&0x8043f)==0x80001)return i+1;
        if(!code&&(fn==0||fn==2||fn==3||fn==33||fn==35||fn==36||fn==37||fn==38))continue;
        if(code!=9&&(code<12||code>15))return 0;
    }
    return 0;
}

/* SW xy / SH z / MTC2 xy,VXYn / MTC2 z,VZn. The store address is
 * checked before either write. No matching on guest PCs or data. */
static int vertex_tail(W at){
    W sw=ram(at),sh=ram(at+4),xy=ram(at+8),z=ram(at+12);
    W pair=xy>>11&31;
    return sw>>26==43&&sh>>26==41&&(sw>>21&31)==(sh>>21&31)&&
        (I)sh==(I)sw+4&&pair<=4&&!(pair&1)&&
        xy==(0x48800000|(sw&0x1f0000)|(pair<<11))&&
        z==(0x48800000|(sh&0x1f0000)|((pair+1)<<11));
}

/* Decode the data flow of an unsigned packed XYZ translation. Preserve
 * all three intermediate GPR results for the store fault path and exits.
 * ARM UXT(A)H and PKHBT keep the original modular arithmetic. */
static int packed_xyz(W at){
    W a=ram(at),b=ram(at+4);
    W z=a>>16&31,x=b>>16&31,y=b>>21&31,src=a>>21&31;
    if((a&0xfc00ffff)!=0x3000ffff||(b&0xfc00ffff)!=0x3000ffff||
       !x||!y||!z||!src||x==y||x==z||y==z)return 0;
    W ax=ram(at+12),ay=ram(at+16),az=ram(at+20);
    W dx=ax>>16&31,dy=ay>>16&31,dz=az>>16&31;
    W changed=(1u<<x)|(1u<<y)|(1u<<z);
    if(!dx||!dy||!dz||(changed&((1u<<dx)|(1u<<dy)|(1u<<dz))))return 0;
    if(ram(at+8)!=((y<<16)|(y<<11)|0x402)||
       ax!=((x<<21)|(dx<<16)|(x<<11)|33)||
       ay!=((y<<21)|(dy<<16)|(y<<11)|33)||
       az!=((z<<21)|(dz<<16)|(z<<11)|33)||
       ram(at+24)!=((y<<16)|(y<<11)|0x400)||
       ram(at+28)!=(0x3000ffff|(x<<21)|(x<<16))||
       ram(at+32)!=((x<<21)|(y<<16)|(x<<11)|37)||
       (ram(at+36)>>16&31)!=x||(ram(at+40)>>16&31)!=z||
       !vertex_tail(at+36))return 0;
    t.map.lock=0;
    W xy=source(y),zz=source(src),rx=source(dx),ry=source(dy),rz=source(dz);
    emit32(0xe6f00070|(rx<<16)|xy);        /* uxtah r0,rx,xy */
    emit32(0xe0801820|(ry<<16)|xy);        /* add r1,ry,xy,lsr #16 */
    emit32(0xe6f02070|(rz<<16)|zz);        /* uxtah r2,rz,zz */
    t.map.lock=0;
    W ox=result(x),oy=result(y),oz=result(z);
    emit32(0xe6800811|(ox<<12));           /* pkhbt ox,r0,r1,lsl #16 */
    emit32(0xe1a00801|(oy<<12));           /* lsl oy,r1,#16 */
    move(oz,2);
    HIT(xyz,AL);vertex_sites++;
    return 1;
}

static W word_run(W count,W loop_head){
    W at=t.pc+4*t.ins,first=ram(at),code=first>>26,rs=first>>21&31;
    int half=code==33||code==37||code==41;
    int byte=code==32||code==36||code==40;
    int store=code==43||code==58||code==41||code==40;
    W align=byte?0:half?1:3;
    B ak=specialize_mem?address_kinds[((t.pc&(RAM-1))>>2)+t.ins]:0;
    if(t.map.slot||((code!=35&&code!=43&&code!=50)&&
       (!burst||(!half&&!byte&&code!=58)))||
       (t.map.delay&&t.map.delay==rs)||
       (fast_mmio&&((ak&15)==4||(!store&&(ak&15)==6))))return 0;
    W n=0,span=0;
    S low=(I)first,high=low;
    int tail=vertex_jit&&!t.map.delay&&code==43&&
        t.ins+4<=count&&(loop_head<=t.ins||loop_head>=t.ins+4)&&vertex_tail(at);
    if(tail){
        n=2;span=4;
        if(specialize_mem)ak|=address_kinds[((t.pc&(RAM-1))>>2)+t.ins+1];
    }
    int mixed=0;
    while(!tail&&t.ins+n<count&&n<12){
        W op=ram(at+4*n),rt=op>>16&31;
        S disp=(I)op;
        W kind=op>>26;
        W narrow=mixed_runs&&!fastmem_active&&burst&&
            ((code==35&&(kind==32||kind==33||kind==36||kind==37))||
             (code==43&&(kind==40||kind==41)));
        W mask=narrow?(kind&1):align;
        /* Only aligned word reads can use the wide A32 ranges. Keep
         * writes within two 256-byte invalidation pages, and signed byte
         * and halfword transfers within their split 8-bit displacement. */
        S limit=!wide_memory?124:(!store&&align==3&&!mixed&&!narrow)?1020:255-align;
        if((kind!=code&&!narrow)||(op>>21&31)!=rs||disp-low>limit||high-disp>limit||
           (narrow&&span>252)||
           ((disp-low)&mask)||(narrow&&disp<low)||(n&&t.ins+n==loop_head)||
           (!store&&code!=50&&rt==rs)||(code==50&&(rt==15||rt>=28))||
           (code==58&&(rt==15||rt==28||rt==29)))break;
        if(specialize_mem)ak|=address_kinds[((t.pc&(RAM-1))>>2)+t.ins+n];
        mixed|=narrow;
        if(disp<low)low=disp;
        if(disp>high)high=disp;
        span=high-low;
        n++;
    }
    if(n<2)return 0;
    mem_runs++;
    t.map.lock=t.map.delay?(1<<t.map.hold):0;
    W a=source(rs);
    add_offset(0,a,low);
    if(mixed)mixed_groups++;
    if(tail||mixed){emit32(0xe3100003);side_exit(t.ins);}
    else if(half&&!store){emit32(0xe3100001);side_exit(t.ins);}
    else if(align&&!fastmem_active)emit32(0xe3c00000|align);
    /* A32 rotates an 8-bit immediate by 30 bits for multiples of four.
     * With a word-aligned base and bound the last word start suffices. */
    W end_imm=span>252&&align==3?0xf00|(span>>2):span+align;
    int hw_traps=fastmem_active&&!(ak&8)&&!(store&&(ak&16));
    /* For short scalar bursts the existing page fault path is cheaper
     * than adding a second instruction to every successful read. */
    int checked_read=wide_memory&&!store&&(code==50||span>124);
    if(hw_traps){
        Exit *sp_miss=NULL;
        if(!t.direct)t.direct=memory_epoch[(t.pc&(RAM-1))>>8]+2;
        emit32(byte?0xe3c0020e:half?0xe3c0021e:0xe3c0023e);
        if(specialize_mem&&(ak&15)==1){
            ubfx(1,0,10,19);emit32(0xe3510a7e);side_exit(t.ins);
            ubfx(2,0,0,10);emit32(0xe2822000|end_imm);emit32(0xe3520b01);
            side_exit(t.ins)->cond=CS;
            fast_scratch+=n;
            if(!t.direct)t.direct=memory_epoch[(t.pc&(RAM-1))>>8]+2;
        }else if(checked_read){
            /* The masked address cannot wrap. All four 2 MiB mirrors
             * remain readable even when a code page is write protected. */
            emit32(0xe2802000|end_imm);
            emit32(0xe3520502); /* cmp r2,#0x800000 */
            sp_miss=side_exit(t.ins);sp_miss->cond=CS;sp_miss->span=end_imm;
        }else{
            emit32(0xe310057e); /* tst r0,#0x1f800000 */
            sp_miss=side_exit(t.ins);sp_miss->span=end_imm;
        }
        if(sp_miss)sp_miss->resume=t.n;
        emit32(0xe0851000); /* add r1,r5,r0 */
    }else if(!fastmem_active&&specialize_mem&&(ak&15)==1){
        ubfx(1,0,10,19);emit32(0xe3510a7e);side_exit(t.ins);
        ubfx(2,0,0,10);emit32(0xe2822000|end_imm);emit32(0xe3520b01);
        side_exit(t.ins)->cond=CS;
        ubfx(1,0,0,10);emit32(0xe2811602);emit32(0xe0851001);
        fast_scratch+=n;
        if(!t.direct)t.direct=memory_epoch[(t.pc&(RAM-1))>>8]+2;
    }else{
        if(fastmem_active&&align)emit32(0xe3c00000|align);
        ubfx(1,0,0,21);
        emit32(0xe2812000|end_imm); /* add r2,r1,#(span+align) */
        emit32(0xe3520602); /* cmp r2,#0x200000 */
        side_exit(t.ins)->cond=CS;
        emit32(0xe310057e);
        Exit *miss=side_exit(t.ins);
        if(!fastmem_active)miss->span=end_imm;
        if(store){
            emit32(0xe1a0c421); /* mov ip,r1,lsr #8 */
            emit32(0xe1a02422); /* mov r2,r2,lsr #8 */
            emit32(0xe7d7c00c); /* ldrb ip,[r7,ip] */
            emit32(0xe7d72002); /* ldrb r2,[r7,r2] */
            emit32(0xe18cc002); /* orr ip,ip,r2 */
            emit32(0xe31c0002); /* tst ip,#2 */
            side_exit(t.ins)->cond=NE;
        }
        if(fastmem_active){
            constant(2,(uintptr_t)ram_mem);
            emit32(0xe0821001); /* add r1,r2,r1 */
        }else{
            emit32(0xe0851001);
            miss->resume=t.n;
        }
    }
    TAG(13);
    if(tail){
        t.map.lock=0;
        W xy=source(first>>16&31),z=source(ram(at+4)>>16&31);
        W dest=OFF(d)+4*(ram(at+8)>>11&31);
        Exit *m0=hw_traps?trap_exit(t.ins):NULL;
        if(m0)m0->trap=t.n;
        emit32(0xe5810000|(xy<<12));
        Exit *m1=hw_traps?trap_exit(t.ins+1):NULL;
        if(m1)m1->trap=t.n;
        emit32(0xe1c100b4|(z<<12));
        HIT(vertex_store,AL);store_sites++;
        if(project_span(at+8,count-t.ins-2,loop_head-t.ins-2)){
            t.ins++;return 2;
        }
        write_field(xy,dest);write_field(z,dest+4);
        t.ins+=3;return 4;
    }
    /* A contiguous LWC2 burst can be loaded and installed in one
     * NEON transaction per side after the ordinary range guard. */
    if(vertex_jit&&(!fastmem_active||wide_memory)&&code==50&&!t.map.delay&&
       (n==4||n==6||n==8)&&(loop_head<=t.ins||loop_head>=t.ins+n)){
        W rt=first>>16&31,i=0;
        for(;i<n;i++){
            W op=ram(at+4*i);
            if((op>>16&31)!=rt+i||(I)op!=low+4*(S)i)break;
        }
        if(i==n){
            W layout=n==4?0xa00:n==6?0x600:0x200;
            add_offset(0,4,OFF(d)+4*rt);
            emit32(0xf421008f|layout);
            emit32(0xf400008f|layout);
            HIT(neon_load,AL);neon_sites++;t.ins+=n-1;return n;
        }
    }
    for(W i=0;i<n;i++){
        W op=ram(at+4*i),rt=op>>16&31,offset=(I)op-low;
        t.map.lock=t.map.delay?(1<<t.map.hold):0;
        W b=store&&code!=58?source(rt):0;
        Exit *miss=hw_traps&&!checked_read?trap_exit(t.ins):NULL;
        retire_load();
        /* All narrower accesses use the same validated base. The last
         * byte of a word bounds the whole group conservatively. */
        W code=op>>26;
        int half=code==33||code==37,byte=code==36||code==40;
        W split=(offset&15)|((offset&240)<<4);
        if(code==58){
            read_field(0,OFF(d)+4*rt);
            if(rt==1||rt==3||rt==5||(rt>=8&&rt<12))emit32(0xe6bf0070);
            if(rt==7||(rt>=16&&rt<20))emit32(0xe6ff0070);
            if(miss)miss->trap=t.n;
            emit32(0xe5810000|offset);
        }else if(code==41){
            if(miss)miss->trap=t.n;
            emit32(0xe1c100b0|b<<12|split);
        }else if(store){
            if(miss)miss->trap=t.n;
            emit32((byte?0xe5c10000:0xe5810000)|b<<12|offset);
        }else if(code==50){
            if(miss)miss->trap=t.n;
            emit32(0xe5910000|offset);
            write_field(0,OFF(d)+4*rt);
        }else{
            W d=delayed(rt);
            if(miss)miss->trap=t.n;
            if(half||code==32)
                emit32((code==37?0xe1d100b0:code==33?0xe1d100f0:0xe1d100d0)|d<<12|split);
            else emit32((byte?0xe5d10000:0xe5910000)|d<<12|offset);
        }
        t.ins++;
    }
    t.ins--; /* the outer loop advances past the last instruction */
    return n;
}
static int is_branch(W op){
    W code=op>>26;
    return (code>=1&&code<=7)||(!code&&((op&63)==8||(op&63)==9));
}
static uint64_t psx_div(W a,W b,int is_signed){
    W lo,hi;
    if(!b){hi=a;lo=is_signed&&(S)a<0?1:~0u;}
    else if(!is_signed){lo=a/b;hi=a%b;}
    else if(a==0x80000000u&&b==~0u){lo=a;hi=0;}
    else{lo=(W)((S)a/(S)b);hi=(W)((S)a%(S)b);}
    return ((uint64_t)hi<<32)|lo;
}
static int supported(W op){
    W code=op>>26,fn=op&63,rs=op>>21&31;
    if(!code)return fn==0||fn==2||fn==3||fn==4||(fn>=6&&fn<=9)||
        (fn>=16&&fn<=19)||(fn>=24&&fn<=27)||(fn>=32&&fn<=39)||fn==42||fn==43;
    if(code<16)return 1;
    if(code==16)return rs==0;
    if(code==18){
        if(rs&16)return (0xe0016701585f1042ULL>>(fn))&1; /* implemented GTE functions */
        return rs==0||rs==2||rs==4||rs==6;
    }
    return (regions&&(code==42||code==46))||code==32||code==33||code==34||code==35||code==36||code==37||code==38||code==40||
           code==41||code==43||code==50||code==58;
}
static void compare_bool(W d,W cond){
    constant(d,0);emit32(cond<<28|0x03a00001|d<<12);
}
/* Find first observers of IR1..3, MAC1..3, RGB FIFO and FLAG. A bit is
 * dead only when killed before any reader on this straight-line path.
 * Memory (including SWC2), branches and unknown instructions can leave
 * the compiled path. At such boundaries all unresolved bits stay live. */
static W dead_gte(W pc,W left){
    W open=G_IR|G_MAC|G_RGB|G_FLAG|G_IR0|G_MAC0,dead=0;
    for(W i=1;i<left&&open;i++){
        W op=ram(pc+4*i),kind=op>>26,fn=op&63,rs=op>>21&31,rd=op>>11&31;
        W read=0,write=0;
        if(kind==18){
            if(rs==0){
                if(rd==28||rd==29)read=G_IR;
                else if(rd!=31)read=1u<<rd;
            }else if(rs==2){
                if(rd==31)read=G_FLAG;
            }else if(rs==4){
                if(rd==28)write=G_IR;
                else if(rd!=31)write=1u<<rd;
            }else if(rs==6){
                if(rd==31)write=G_FLAG;
            }else if(rs&16){
                write=G_FLAG;
                switch(fn){
                case 6:case 45:case 46:write|=G_MAC0;break;
                case 18:
                    if(((op>>15)&3)==3)read=G_IR;
                    write|=G_IR|G_MAC;break;
                case 1:case 48:write|=G_IR|G_MAC|G_IR0|G_MAC0;break;
                case 22:read=G_IR0;write|=G_IR|G_MAC|G_RGB;break;
                case 32:case 63:write|=G_IR|G_MAC|G_RGB;break;
                case 16:case 19:case 42:
                    read=G_RGB|G_IR0;write|=G_IR|G_MAC;break;
                case 27:case 30:
                    read=G_RGB;write|=G_IR|G_MAC;break;
                default:return dead;
                }
            }else break;
        }else if(!((kind>=9&&kind<=15)||(!kind&&(fn==0||fn==2||fn==3||
                   fn==33||fn==35||(fn>=36&&fn<=39)||fn==42||fn==43))))break;
        open&=~read;
        dead|=open&write;
        open&=~write;
    }
    return dead;
}
static void translate(W op,int more,int simple_slot){
    W code=op>>26,fn=op&63,rs=op>>21&31,rt=op>>16&31,rd=op>>11&31,h=op>>6&31;
    W pc=t.pc+4*t.ins,a=0,b=0,d;
    t.map.lock=t.map.delay?(1<<t.map.hold):0;
    if(v2&&(t.map.slot||is_branch(op))){
        if(t.map.dirty&32){HIT(spills,AL);write_field(3,t.map.reg[5]*4);spills++;}
        t.map.reg[5]=0;t.map.dirty&=~32u;t.map.lock|=32;
    }
    if(!op){retire_load();return;}
    /* Zero is implicit in these encodings. Keep its register slot free. */
    if((code==8||code==9||code==13)&&!rs){
        retire_load();
        if(rt){
            W imm=code==13?(W)(H)op:(W)(I)op;
            constant(result(rt),imm);
            t.known|=1u<<rt;t.value[rt]=imm;
        }
        return;
    }
    if(!code&&(fn==32||fn==33||fn==37)&&(!rs||!rt)){
        W v=source(rs|rt);
        retire_load();
        if(rd)move(result(rd),v);
        return;
    }
    if(!code){
        if(fn==17||fn==19||fn==8||fn==9||fn==4||fn==6||fn==7||fn>=24)a=source(rs);
        if(fn<=7||fn>=24)b=source(rt);
        if(fn==16||fn==18)a=source(fn==16?33:32);
    }else if(code>=32){
        a=source(rs);
        if(code==40||code==41||code==42||code==43||code==46)b=source(rt);
        if(code==34||code==38)b=rt&&t.map.delay==rt?host(t.map.hold):source(rt);
        memory_op(op,a,b,more);
        return;
    }else if(code==18||code==16){
        if(rs==4||rs==6)b=source(rt);
    }else{
        if(code==1||(code>=4&&code<15))a=source(rs);
        if((code==4||code==5)&&rt)b=source(rt);
    }
    retire_load();
    if(is_branch(op)){
        if(!code){
            move(3,a);
            if(fn==9&&rd)constant(result(rd),pc+8);
        }else if(code==2||code==3){
            constant(3,((pc+4)&0xf0000000)|((op&0x3ffffff)<<2));
            if(code==3)constant(result(31),pc+8);
        }else{
            W cond=code==1?(rt&1?GE:LT):code==4?EQ:code==5?NE:code==6?LE:GT;
            if(b)emit32(0xe1500000|a<<16|b);
            else emit32(0xe3500000|a<<16);
            if(simple_slot==2)t.predicate=cond;
            else{
                constant(3,simple_slot?0:pc+8);constant(0,pc+4+4*(W)(I)op);
                emit32(cond<<28|0x01a03000);
            }
            if(code==1&&(rt&30)==16)constant(result(31),pc+8);
        }
        t.map.slot=1;
    }else if(!code){
        if(fn>=16&&fn<=19){
            if(fn&1)move(result(fn==17?33:32),a);
            else if(rd)move(result(rd),a);
        }else if(fn==24||fn==25){
            W l=result(32),u=result(33);
            emit32((fn==24?0xe0c00090:0xe0800090)|u<<16|l<<12|b<<8|a);
        }else if(fn==26||fn==27){
            move(0,a);move(1,b);constant(2,fn==26);
            call_c((uintptr_t)psx_div);
            W l=result(32),u=result(33);
            move(l,0);move(u,1);
        }else if(rd){
            d=result(rd);
            if(fn<=3){
                if(!h)move(d,b);
                else emit32(0xe1a00000|d<<12|h<<7|(fn==0?0:fn-1)<<5|b);
            }else if(fn<=7){
                emit32(0xe200001f|a<<16);
                emit32(0xe1a00010|d<<12|(fn==4?0:fn-5)<<5|b);
            }else if(fn>=42){
                emit32(0xe1500000|a<<16|b);compare_bool(d,fn==42?LT:CC);
            }else{
                static const W alu[]={4,4,2,2,0,12,1,12};
                emit32(0xe0000000|alu[fn-32]<<21|a<<16|d<<12|b);
                if(fn==39)emit32(0xe1e00000|d<<12|d);
            }
        }
    }else if(code<16){
        if(!rt)return;
        W base=t.value[rs],known=t.known&(1u<<rs);
        d=result(rt);
        /* Load retirement may invalidate a base. Never infer a constant
         * from a load retiring over the operand. */
        if(code==15||(known&&(code==8||code==9||code==13))){
            t.value[rt]=code==15?op<<16:code==13?base|(H)op:base+(I)op;
            t.known|=1u<<rt;
        }
        if(code==15)constant(d,op<<16);
        else if(code<=9)add_offset(d,a,(I)op);
        else if(code<=11){
            if((H)op<=255)emit32(0xe3500000|a<<16|(H)op);
            else {constant(0,(I)op);emit32(0xe1500000|a<<16);}
            compare_bool(d,code==10?LT:CC);
        }else if(code==12&&(H)op==65535){
            emit32(0xe6ff0070|d<<12|a); /* uxth */
        }else{
            W ins=code==12?0xe0000000:code==13?0xe1800000:0xe0200000;
            if((H)op<=255)ins|=0x02000000|(H)op;
            else constant(0,(H)op);
            emit32(ins|a<<16|d<<12);
        }
    }else if(code==16){
        read_field(delayed(rt),OFF(cp)+4*rd);
    }else if(rs&16){
        if(live_gte&&specialize_gte&&(fn==18||((op&0x80000)&&
            (fn==16||fn==42||fn==19||fn==22||fn==27||fn==30||fn==32||fn==63)))){
            W dead=t.map.slot?0:dead_gte(pc,gte_end_ins-t.ins);
            if(fn!=18||dead){
                constant(0,op);constant(1,dead);call_c((uintptr_t)gte_live);
            }else {constant(0,op);call_c((uintptr_t)gte_mvmva);}
        }else if(fn==6){
            /* NCLIP = cross(A,B) + cross(B,C) + cross(C,A), mod 2^32.
             * Signed halfwords in SXY are already in DSP operand order. */
            read_field(0,OFF(d)+48);read_field(1,OFF(d)+52);read_field(2,OFF(d)+56);
            emit32(0xe70cf170); /* smusdx ip,r0,r1 */
            emit32(0xe70cc271); /* smlsdx ip,r1,r2,ip */
            emit32(0xe70cc072); /* smlsdx ip,r2,r0,ip */
            write_field(12,OFF(d)+96);
            constant(0,0);write_field(0,OFF(c)+124);
            read_field(1,OFF(gtes));emit32(0xe2811001);write_field(1,OFF(gtes));
        }else if(fn==45||fn==46){
            /* AVSZ3/4. MAC0 wraps, but OTZ and FLAG use the full product. */
            read_field(1,OFF(d)+76);emit32(0xe6ff1071); /* uxth r1,r1 */
            for(int i=18;i>=(fn==45?17:16);i--){
                read_field(2,OFF(d)+4*i);emit32(0xe6ff2072);
                emit32(0xe0811002); /* add r1,r1,r2 */
            }
            read_field(2,OFF(c)+4*(fn-16));emit32(0xe6bf2072); /* sxth */
            emit32(0xe0cc0291); /* smull r0,ip,r1,r2 */
            write_field(0,OFF(d)+96);
            emit32(0xe1a01620);emit32(0xe1811a0c); /* product >> 12 */
            emit32(0xe6f02011); /* usat r2,#16,r1 */
            emit32(0xe1510002); /* cmp r1,r2 */
            write_field(2,OFF(d)+28);
            constant(0,0);emit32(0x13480004); /* movtne r0,#0x8004 */
            write_field(0,OFF(c)+124);
            read_field(1,OFF(gtes));emit32(0xe2811001);write_field(1,OFF(gtes));
        }else if(specialize_gte&&(op&0x80400)==0x80000&&fn==1){
            W dead=t.map.slot?0:dead_gte(pc,gte_end_ins-t.ins);
            W chain=G_FLAG|G_IR|G_MAC|G_IR0|G_MAC0;
            call_c((uintptr_t)((dead&chain)==chain?gte_rtps_chain:(dead&G_FLAG)?gte_rtps_noflag:gte_rtps));
        }else if(specialize_gte&&(op&0x80400)==0x80000&&fn==48){
            W dead=t.map.slot?0:dead_gte(pc,gte_end_ins-t.ins);
            W chain=G_FLAG|G_IR|G_MAC|G_IR0|G_MAC0;
            call_c((uintptr_t)((dead&chain)==chain?gte_rtpt_chain:(dead&G_FLAG)?gte_rtpt_noflag:gte_rtpt));
        }else if(specialize_gte&&(op&0x80400)==0x80000&&fn==16){
            call_c((uintptr_t)gte_dpcs);
        }else if(specialize_gte&&(op&0x80400)==0x80000&&fn==42){
            call_c((uintptr_t)gte_dpct);
        }else if(specialize_gte&&fn==18){
            constant(0,op);call_c((uintptr_t)gte_mvmva);
        }else {constant(0,op);call_c((uintptr_t)gte);}
    }else if(rs==0){
        if(rd==28||rd==29){
            constant(0,rd);call_c((uintptr_t)from_gte);move(delayed(rt),0);
        }else{
            d=delayed(rt);
            read_field(d,OFF(d)+4*(rd==15?14:rd));
            if(rd==1||rd==3||rd==5||(rd>=8&&rd<12))emit32(0xe6bf0070|d<<12|d);
            if(rd==7||(rd>=16&&rd<20))emit32(0xe6ff0070|d<<12|d);
        }
    }else if(rs==2){
        if(rd==31)call_c((uintptr_t)gte_commit_flag);
        read_field(delayed(rt),OFF(c)+4*rd);
    }else if(rs==4){
        if(rd==15||rd==28||rd==30||rd==31){
            move(1,b);constant(0,rd);call_c((uintptr_t)to_gte);
        }else write_field(b,OFF(d)+4*rd);
    }else{
        if(rd==4||rd==12||rd==20||rd==26||rd==27||rd==29||rd==30){
            emit32(0xe6bf0070|b);b=0;
        }
        write_field(b,OFF(c)+4*rd);
        if(rd==31)call_c((uintptr_t)gte_cancel_flag);
        if(rd<8||(rd>=24&&rd<=28)){
            /* A straight-line CTC2 run has no intermediate observer.
             * The last write marks the matrix dirty, including after a
             * direct entry into a suffix of the sequence. */
            if(fuse_pairs&&more&&!t.map.slot){
                W next=ram(pc+4),ctrl=next>>11&31;
                if(next>>21==0x246&&(ctrl<8||(ctrl>=24&&ctrl<=28))){
                    projection_pairs++;return;
                }
            }
            constant(0,(uintptr_t)&projection_changed);
            emit32(0xe5800000); /* str r0,[r0], nonzero dirty marker */
        }
    }
}
static void empty_arena(void){
#ifdef ARM_SAMPLER
    block_count=0;
#endif
    memset(lookup,0,sizeof lookup);
    memset(pending,0,sizeof pending);
    memset(polls,0,sizeof polls);
    cursor=queued=0;
    memset(links,0,sizeof links);
    if(v2)memset(load_links,0,sizeof load_links);
    memset(m.dirty,0,sizeof m.dirty);
    memset(page_span,0,sizeof page_span);
    memset(direct_head,0,sizeof direct_head);
    fastmem_unprotect_all();
    fastmem_reset_traps();
    used_bytes=16;recovery_used=original_used=direct_edges_used=0;
}
static void init_jit(void){
    projection_reset();
    generated=recycled=invalidated=executed=0;
    enabled=0;
    v2=!getenv("ATM_PSX_JIT_V1");
    regions=v2&&!getenv("ATM_PSX_JIT_V2");
    cross_page=regions&&!getenv("ATM_PSX_NO_CROSS_PAGE");
    slow_calls=0;compact=regions&&!getenv("ATM_PSX_NO_COMPACT");
    close_regions=regions&&!getenv("ATM_PSX_NO_REGION_LOOP");
    specialize_mem=regions&&!getenv("ATM_PSX_GENERIC_MEMORY");
    if(specialize_mem){
        memset(address_kinds,0,sizeof address_kinds);
        memset(memory_epoch,0,sizeof memory_epoch);
    }
    closed_loops=retained=fast_scratch=folded=merges=shared_tails=long_blocks=0;
    slots=v2?6:4;
    spills=extensions=direct_edges=load_edges=0;
    linking=!getenv("ATM_PSX_NO_LINK");
    edges=linking&&!getenv("ATM_PSX_NO_EDGE");
    loop_edges=pair_edges=0;
    handoff=!getenv("ATM_PSX_NO_HANDOFF");
    sweep=getenv("ATM_PSX_SWEEP")&&!getenv("ATM_PSX_NO_SWEEP");
    stride_runs=stride_steps=0;
    strides=!getenv("ATM_PSX_NO_STRIDE");
    polling=!getenv("ATM_PSX_NO_POLL");
    long_steps=short_runs=short_steps=packed_pairs=projection_pairs=0;
    short_polls=polling&&!getenv("ATM_PSX_NO_SHORT_POLL");
    fuse_pairs=regions&&!getenv("ATM_PSX_NO_FUSE");
#ifdef FRAME_AUDIT
    if(audit_generic)polling=strides=0;
#endif
    hand_runs=hand_blocks=reused=swept=flush_bytes=reopens=0;
    grouped=!getenv("ATM_PSX_NO_GROUP");
    wide_edges=regions&&!getenv("ATM_PSX_NO_WIDE_EDGES");
#ifndef EMIT_WORKER
    path_sites=path_regions=0;
#endif
    register_edges=regions&&getenv("ATM_PSX_REGISTER_EDGES");
    wide_memory=regions&&!getenv("ATM_PSX_NO_WIDE_MEMORY");
    mixed_runs=regions&&!getenv("ATM_PSX_NO_MIXED_RUNS");
    extended_edges=mixed_groups=0;
    vertex_sites=store_sites=neon_sites=project_sites=0;
    vertex_jit=regions&&!getenv("ATM_PSX_NO_VERTEX_JIT");
    burst=!getenv("ATM_PSX_NO_BURST");
    live_gte=!getenv("ATM_PSX_NO_GTE_LIVE");
    specialize_gte=!getenv("ATM_PSX_GENERIC_GTE");
    rwx=!getenv("ATM_PSX_NO_RWX");
    fast_mmio=!getenv("ATM_PSX_NO_FAST_MMIO");
    batches=extra_blocks=mem_runs=0;
    if(getenv("ATM_PSX_INTERPRETER"))return;
    if(!arena){
        long page=sysconf(_SC_PAGESIZE);
        if(page<=0||page>CACHE_BYTES||(page&(page-1)))return;
        host_page=page;
        void *base=mmap(NULL,CACHE_BYTES+page,rwx?PROT_READ|PROT_WRITE|PROT_EXEC:PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        if(base==MAP_FAILED&&rwx){
            rwx=0;
            base=mmap(NULL,CACHE_BYTES+page,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        }
        if(base==MAP_FAILED){perror("JIT mmap");return;}
        arena=(B*)base+page;rx_end=0;
        fastmem_arena=arena;
        if(!make_stubs()){
            munmap(base,CACHE_BYTES+page);arena=NULL;fastmem_arena=NULL;return;
        }
    }
    empty_arena();enabled=1;
}
static W publish(W older){
    int separate=compact&&original_used+t.ins<=ORIGINAL_MAX;
    W bytes=sizeof(Code)+4*(t.n+(separate?0:t.ins));
    if(used_bytes+bytes>CACHE_BYTES){empty_arena();recycled++;older=0;}
    W pos=used_bytes,base=pos&-host_page;
    if(!rwx&&!protected_end){
        /* Reserve space for the whole group. Only the CPU worker enters
         * native code and it cannot dispatch while this span is writable. */
        W end=pos+(grouped?6:1)*(sizeof(Code)+4*(MAX_WORDS+MAX_INS));
        protected_end=end<CACHE_BYTES?end:CACHE_BYTES;
        /* Unused pages are already RW. Usually only the last partially
         * filled RX page needs reopening. After recycling, cover old RX too. */
        W writable=rx_end<protected_end?rx_end:protected_end;
        if(writable>base)reopens++;
        if(writable>base&&mprotect(arena+base,writable-base,PROT_READ|PROT_WRITE))goto failed;
    }
    Code *p=(Code*)(arena+pos);
    p->pc=t.pc;p->ins=t.ins;p->older=older;p->words=t.n;p->direct=t.direct;
    if(separate){
        p->words=STALE|original_used;
        memcpy(originals+original_used,ram_mem+(t.pc&(RAM-1)),4*t.ins);
        original_used+=t.ins;
    }else memcpy(p->code+t.n,ram_mem+(t.pc&(RAM-1)),4*t.ins);
    /* Resolve the conditional call after any arena recycle. */
    W after=(uintptr_t)(p->code+ENTRY_WORDS+1);
    t.words[ENTRY_WORDS-1]=0x3b000000|(((budget_stub-after)>>2)&0xffffff);
    memcpy(p->code,t.words,t.n*4);
#ifdef ARM_SAMPLER
    if(block_count<MAX_SAMPLE_BLOCKS)blocks_pc[block_count++]=(SampleBlock){pos,t.pc};
    memcpy(jit_tags+(pos+offsetof(Code,code))/4,tags,t.n);
#endif
    for(W i=1;i<t.trap_n;i++){
        BlockTrap key=t.traps[i];W j=i;
        while(j>0&&t.traps[j-1].trap_word>key.trap_word){t.traps[j]=t.traps[j-1];j--;}
        t.traps[j]=key;
    }
    for(W i=0;i<t.trap_n;i++){
        W base_off=pos+(W)offsetof(Code,code);
        fastmem_add_trap(base_off+4*t.traps[i].trap_word,base_off+4*t.traps[i].stub_word);
    }
    used_bytes+=bytes;generated++;return pos;
failed:
    perror("JIT protection");enabled=0;return 0;
}
/* A region has a straight-line prefix, forward conditional side exits,
 * and optionally a single in-page backedge to a guest instruction boundary.
 * There is one copy of the loop. Its incoming map is the contract on every
 * iteration, including paths that return to the interpreter mid-loop. */
static struct { W head,entry; Map map; } cycle_edge;
static void find_cycle(W pc,W count){
    cycle_edge.head=MAX_INS;cycle_edge.entry=0;
    if(!close_regions||!edges||count<3||!cached_pc(pc))return;
    W next=pc+4*(count-1),op=ram(next-4),bc=op>>26;
    if(!bc||bc>7)return;
    W dest=(bc==2||bc==3)?((next&0xf0000000)|((op&0x3ffffff)<<2)):next+4*(W)(I)op;
    if(dest<pc||dest>=next-4||poll_head(dest)||stride_head(dest))return;
    cycle_edge.head=(dest-pc)/4;
}
static void open_cycle(void){
    if(t.map.slot||t.map.delay)return;
    /* Constants derived from the prefix need not survive the backedge.
     * Seed unused slots with operands read early in the loop. Never use
     * r3 for a carried value, as it holds the branch destination. */
    t.known=1;
    if(t.map.dirty&32){HIT(spills,AL);write_field(3,t.map.reg[5]*4);}
    t.map.dirty&=~32u;t.map.reg[5]=0;
    for(W i=0;i<5;i++){
        if(t.map.reg[i]||i>=4)continue;
        W best=0,score=0;
        for(W g=1;g<=33;g++){
            uint64_t uses=t.uses[g]>>t.ins;
            if(!uses)continue;
            W weight=2*__builtin_popcountll(uses)+(__builtin_ctzll(uses)<4);
            if(weight<=score||memchr(t.map.reg,g,5))continue;
            best=g;score=weight;
        }
        if(!best)break;
        t.map.reg[i]=best;
        HIT(reads,AL);read_field(host(i),best*4);
    }
    for(W i=0;i<5;i++)if(t.map.reg[i]&&t.map.reg[i]!=34)t.map.dirty|=1u<<i;
    cycle_edge.map=t.map;cycle_edge.entry=t.n;
}
static int body(W pc,W count){
    gte_end_ins=count;
    int target=0,simple=0;
    if(v2)plan(pc,count);
    for(t.ins=0;t.ins<count;t.ins++){
        TAG(2);target=t.map.slot;
        if(pc==t.root&&t.ins==cycle_edge.head)open_cycle();
        /* No branch slot, pending load, memory fault or block exit may
         * separate the projection from the unconditional FLAG overwrite. */
        if(specialize_gte&&!target&&!t.map.delay&&t.ins+1<count&&
           (ram(pc+4*t.ins)&0xfe08043fu)==0x4a080030u){
            W next=t.ins+1;
            for(;next<count;next++){
                W w=ram(pc+4*next),kind=w>>26,fn=w&63;
                if((kind>=9&&kind<=15)||(!kind&&(fn==0||fn==2||fn==3||
                    fn==33||fn==35||(fn>=36&&fn<=39)||fn==42||fn==43)))continue;
                break;
            }
            W kill=next<count?ram(pc+4*next)&0xfe00003fu:0;
            if((kill==0x4a000006u||kill==0x4a00002du||kill==0x4a00002eu)&&
               (cycle_edge.head<=t.ins||cycle_edge.head>next)){
                t.map.lock=0;
                call_c((uintptr_t)gte_rtpt_clip);
                while(t.ins+1<next){t.ins++;translate(ram(pc+4*t.ins),1,0);}
                continue;
            }
        }
        if(vertex_jit&&!target&&!t.map.delay&&ram(pc+4*t.ins)>>21==0x244){
            W at=pc+4*t.ins;
            W span=project_span(at,count-t.ins,cycle_edge.head-t.ins);
            if(span){
                t.map.lock=0;
                W xy=source(ram(at)>>16&31),z=source(ram(at+4)>>16&31);
                move(0,xy);move(1,z);
                W dead=dead_gte(at+4*(span-1),count-(t.ins+span-1));
                W chain=G_FLAG|G_IR|G_MAC|G_IR0|G_MAC0;
                call_c((uintptr_t)((dead&chain)==chain?gte_rtps_inputs_chain:(dead&G_FLAG)?gte_rtps_inputs_noflag:gte_rtps_inputs));
                t.ins+=2;
                for(W i=2;i+1<span;i++,t.ins++)translate(ram(at+4*i),1,0);
                HIT(rtps_inputs,AL);project_sites++;continue;
            }
        }
        if(vertex_jit&&!target&&!t.map.delay&&t.ins+13<=count&&
           (cycle_edge.head<=t.ins||cycle_edge.head>=t.ins+13)&&
           packed_xyz(pc+4*t.ins))t.ins+=9;
        TAG(3);if(word_run(count,cycle_edge.head))continue;
        W op=ram(pc+t.ins*4);
        TAG((op>>26)>=32?((op>>26)>=40&&(op>>26)!=50?5:4):
            (op>>26)==18?6:is_branch(op)?7:8);
        /* A memory operation can escape to the interpreter in the slot.
         * Otherwise zero is a compact internal fallthrough sentinel. */
        if(!target){
            simple=0;
            if(is_branch(op)&&t.ins+2<count){
                W delay=ram(pc+t.ins*4+4),kind=delay>>26;
                /* These slots leave CPSR flags intact. Materialize the
                 * taken PC out of line and branch on the original CMP. */
                if((kind==0&&(delay&63)<42)||kind==8||kind==9||(kind>=12&&kind<=15))simple=2;
                else if(kind<32)simple=1;
            }
        }
        /* SLL tmp,src,L + SRL tmp,tmp,R -> UBFX tmp,src,R-L,32-R.
         * No intermediate observer. Preserve both guest cycles. */
        if(fuse_pairs&&!target&&t.ins+1<count&&cycle_edge.head!=t.ins+1&&
           !(op&0xffe0003f)){
            W tmp=op>>11&31,src=op>>16&31,left=op>>6&31;
            W next=ram(pc+4*t.ins+4),right=next>>6&31;
            /* SLL tmp,src,n / ADD(U) tmp,base,tmp. The second operand
             * observes a retiring load, the shift reads its old value. */
            if(tmp&&src&&left&&(next&0xfc0007fe)==32&&(next>>11&31)==tmp){
                W x=next>>21&31,y=next>>16&31,base=x==tmp?y:x;
                if((x==tmp||y==tmp)&&base&&base!=tmp){
                    t.map.lock=t.map.delay?(1<<t.map.hold):0;
                    W input=source(src);
                    retire_load();
                    W add=source(base),dest=result(tmp);
                    emit32(0xe0800000|add<<16|dest<<12|left<<7|input);
                    t.ins++;continue;
                }
            }
            if(tmp&&src&&left&&left<=right&&
               (next&~0x7c0u)==((tmp<<16)|(tmp<<11)|2)){
                t.map.lock=t.map.delay?(1<<t.map.hold):0;
                W input=source(src);
                retire_load();
                W dest=result(tmp);
                emit32(0xe7e00050|((31-right)<<16)|(dest<<12)|((right-left)<<7)|input);
                packed_pairs++;t.ins++;continue;
            }
        }
        translate(op,t.ins+1<count,simple);
        if(target){
            t.map.slot=0;
            if(t.ins+1<count){
                if(simple==2){
                    Exit *e=side_exit(t.ins+1);
                    e->cond=t.predicate;e->target=1;
                    e->taken=pc+4*t.ins+4*(W)(I)ram(pc+4*t.ins-4);
                    target=0;
                    continue;
                }
                if(simple)emit32(0xe3530000);
                else {constant(0,pc+4*(t.ins+1));emit32(0xe1530000);}
                side_exit(t.ins+1)->target=1;
                target=0;
            }
        }
    }
    return target;
}
#ifdef EMIT_WORKER
void bg_emit(CompileJob *j){
    snapshot=j;
    W i=(j->pc&(RAM-1))>>2;
    memcpy(address_kinds+i,j->kinds,j->count);
    memory_epoch[i>>6]=j->epoch;
    slots=6;
    wide_memory=!getenv("ATM_PSX_NO_WIDE_MEMORY");
    v2=regions=burst=vertex_jit=fuse_pairs=specialize_mem=fast_mmio=specialize_gte=mixed_runs=1;
    cycle_edge.head=MAX_INS;cycle_edge.entry=0;
    t.known=1;t.root=t.pc=j->pc;t.direct=t.incoming=t.exits=t.trap_n=0;
    t.map=(Map){0};t.n=ENTRY_WORDS;
    live_gte=!getenv("ATM_PSX_NO_GTE_LIVE");
    j->target=body(j->pc,j->count);
    j->result=t;
}
#else
static int linkable(W pc){
    return cached_pc(pc)&&!polls[(pc&(RAM-1))>>2];
}
static void patch_branch(W at,W cond,W to){
    if(at<MAX_WORDS)t.words[at]=(cond<<28)|0x0a000000|((to-at-2)&0xffffff);
}
static int close_cycle(W count,int target){
    if(!cycle_edge.entry||!target||t.map.slot||t.map.delay)return 0;
    W head=cycle_edge.head,dest=t.pc+4*head;
    W bc=ram(t.pc+4*count-8)>>26;
    W miss=0;
    if(bc!=2&&bc!=3){
        constant(0,dest);emit32(0xe1530000);
        miss=t.n;emit32(0);
    }
    /* The only store allowed to modify this page is in the terminating
     * delay slot. All earlier stores exit before an aliasing write. */
    W slot=ram(t.pc+4*count-4)>>26,dirty=0;
    if((slot>=40&&slot<=46)||slot==58){
        W page=(t.pc&(RAM-1))>>8;
        if(page<4096)emit32(0xe5d70000|page);
        else {constant(0,page);emit32(0xe7d70000);}
        emit32(0xe3500002);dirty=t.n;emit32(0);
    }
    emit32(0xe3560000|(2*count-head));
    W short_budget=t.n;emit32(0);
    emit32(0xe2466000|(count-head));
    Map at=cycle_edge.map,end=t.map;
    /* Parallel copy. Use scratch registers to break arbitrary cycles
     * before overwriting a source. r3 is free on the taken path. */
    W move_from[5]={0},temps[]={0,1,2,12,3},n=0;
    for(W i=0;i<slots;i++)if((end.dirty&(1u<<i))&&!memchr(at.reg,end.reg[i],5)){
        HIT(flushes,AL);write_field(host(i),end.reg[i]*4);
    }
    for(W i=0;i<5;i++){
        W reg=at.reg[i];
        if(!reg||reg==34)continue;
        for(W j=0;j<slots;j++)if(end.reg[j]==reg){
            retained++;
            if(j!=i){move(temps[n],host(j));move_from[i]=1+temps[n++];}
            break;
        }
    }
    for(W i=0;i<5;i++){
        W reg=at.reg[i];
        if(!reg||reg==end.reg[i])continue;
        if(reg==34)constant(host(i),0);
        else if(move_from[i])move(host(i),move_from[i]-1);
        else {HIT(reads,AL);read_field(host(i),reg*4);}
    }
    HIT(direct,AL);branch(AL,cycle_edge.entry);
    patch_branch(short_budget,CC,t.n);
    if(dirty)patch_branch(dirty,NE,t.n);
    if(miss)patch_branch(miss,NE,t.n);
    closed_loops++;
    return 1;
}
/* Do not cut a straight-line block for an observed edge unless the
 * compiled destination can be embedded. Recheck at emission time. */
static W short_successor(W dest){
    if(!linkable(dest))return 0;
    W entry=links[(dest&(RAM-1))>>2];
    if(!entry||!stable_position())return 0;
    Code *p=(Code*)(uintptr_t)(entry-offsetof(Code,code));
    if(p->pc!=dest||p->ins>(wide_edges?24:12))return 0;
    if((dest&255)+4*p->ins>256||m.dirty[(dest&(RAM-1))>>8]!=2)return 0;
    return p->ins;
}
/* A local edge keeps r8-r11 live. Guard the real branch result, remaining
 * budget and code page before making any change to the register map.
 * The fallthrough path still runs the normal chain with the original r3. */
static void local_edge(W pc,W count,int target){
    if(!edges||!target||t.map.slot||t.map.delay||count<2||!cached_pc(pc))return;
    W op=ram(pc+count*4-8),bc=op>>26;
    W next=pc+count*4-4;
    W dest=!bc?path_target(next-4,op,0):(bc==2||bc==3)?((next&0xf0000000)|((op&0x3ffffff)<<2)):next+4*(W)(I)op;
    if(!dest||!linkable(dest))return;
    int trained=path_regions_enabled&&path_target(next-4,op,0)==dest;
    int distant=(dest^pc)>=256||(pc^next)>=256;
    if(distant&&(!wide_edges||dest==pc||(fastmem_active&&!register_edges&&bc&&!trained)))return;
    W successor=count,entry=0;
    if(dest!=pc){
        /* Specialize only already-linked short successors. The exact slot
         * identity guards revalidation when only the successor was edited.
         * Reject near-end arenas so the embedded address cannot be recycled
         * while publishing this block. */
        successor=short_successor(dest);
        if(!successor)return;
        entry=links[(dest&(RAM-1))>>2];
        if(distant&&fastmem_active){
            /* The source block owns only its own fastmem epoch. Never
             * embed an access whose fault could retrain another page. */
            for(W j=0;j<successor;j++)if(ram(dest+4*j)>>26>=32)return;
            plan(dest,successor);
            W live=0;
            for(W j=0;j<slots;j++)
                if(t.map.reg[j]&&t.uses[t.map.reg[j]])live++;
            if(!live)return;
        }
        if(distant||successor>12)extended_edges++;
    }
    if(!bc||trained)path_regions++;
    W fail[4],n=0;
    if(bc!=2&&bc!=3){
        constant(0,dest);emit32(0xe1530000);
        fail[n++]=t.n;emit32(0);
    }
    W page=(dest&(RAM-1))>>8;
    if(page<4096)emit32(0xe5d70000|page);
    else {constant(0,page);emit32(0xe7d70000);}
    emit32(0xe3500002);fail[n++]=t.n;emit32(0);
    if(entry){
        constant(0,(uintptr_t)&links[(dest&(RAM-1))>>2]);
        emit32(0xe5900000);constant(1,entry);emit32(0xe1500001);
        fail[n++]=t.n;emit32(0);
    }
    emit32(0xe3560000|(count+successor));W short_budget=t.n;emit32(0);
    W top=t.n;
    if(!bc||trained)HIT(regions,AL);
    if(profiling){
        constant(0,(uintptr_t)(entry?&prof.pairs:&prof.loops));
        emit32(0xe5901000);emit32(0xe2811001);emit32(0xe5801000);
    }
    emit32(0xe2466000|count);
    Map incoming=t.map;
    memset(t.map.age,0,sizeof t.map.age);
    W saved_exits=t.exits;
    Exit saved[3*MAX_INS];
    memcpy(saved,t.exit,saved_exits*sizeof *saved);
    t.pc=dest;t.exits=0;t.known=1;
    int last=body(dest,successor);
    /* A fixed point can iterate directly. Every dirty value at the end
     * must be marked dirty at entry so early exits spill it correctly. */
    if(dest==pc&&last&&!t.map.delay&&!t.map.slot&&
       !memcmp(t.map.reg,incoming.reg,sizeof incoming.reg)&&!(t.map.dirty&~incoming.dirty)){
        constant(0,pc);emit32(0xe1530000);
        W miss=t.n;emit32(0);
        if(page<4096)emit32(0xe5d70000|page);
        else {constant(0,page);emit32(0xe7d70000);}
        emit32(0xe3500002);
        W dirty=t.n;emit32(0);
        emit32(0xe3560000|(count*2));
        branch(CS,top);
        patch_branch(dirty,NE,t.n);
        patch_branch(miss,NE,t.n);
    }
    TAG(9);finish(t.map,successor,last,1,0);
    TAG(10);emit_exits();
    t.pc=pc;t.ins=count;t.map=incoming;t.exits=saved_exits;
    memcpy(t.exit,saved,saved_exits*sizeof *saved);
    for(W i=0;i<n;i++)patch_branch(fail[i],NE,t.n);
    patch_branch(short_budget,CC,t.n);
    if(entry)pair_edges++;else loop_edges++;
}
static void invalidate_page(W p){
    m.dirty[p]=0;page_span[p]=0;
    W index=p<<6,*page=lookup+index;
    for(W i=0;i<64;i++)page[i]=page[i]>=16?page[i]|STALE:0;
    memset(links+index,0,64*sizeof(W));
    if(v2)memset(load_links+index,0,64*sizeof(W));
    versions[p]++;
    memset(polls+index,0,64);
    invalidated++;
    W e=direct_head[p];
    direct_head[p]=0;
    while(e){
        DirectEdge edge=direct_edges_arr[e];
        e=edge.next;
        if(edge.src_page!=p&&m.dirty[edge.src_page])
            invalidate_page(edge.src_page);
    }
}
static void mark_live(W pc,W count){
    if(!count)return;
    W p0=(pc&(RAM-1))>>8,p1=((pc+4*count-1)&(RAM-1))>>8;
    for(W q=p0;q<=p1;q++){
        m.dirty[q]=2;
        if(fastmem_active)fastmem_protect_4k(q>>4);
        B span=(B)(q-p0);
        if(span>page_span[q])page_span[q]=span;
    }
}
static W scan_block(W pc){
    W count=0,slot=0,start_page=(pc&(RAM-1))>>8;
    int wide=cross_page&&!versions[start_page];
    while(count<(regions?MAX_INS:24)&&
          (wide?((pc&4095)+4*count)<4096:((pc&255)+4*count)<256)){
        W at=pc+4*count,ins=ram(at);
        if(wide&&((at&(RAM-1))>>8)!=start_page&&versions[(at&(RAM-1))>>8])break;
        /* Join a hot published suffix instead of duplicating it. */
        if(regions&&!slot&&count>=12&&links[(at&(RAM-1))>>2])break;
#ifndef EMIT_WORKER
        /* Inspect the complete live signature in step(), including words
         * beyond this block. A worker only translates the scanned prefix. */
        if(single_wait&&ins==0x18800007)break;
#endif
        if(!supported(ins)||(slot&&is_branch(ins)))break;
        if(count&&((at&0x1fffffff)==0xa0||(at&0x1fffffff)==0xb0||
            (at&0x1fffffff)==0xc0||(at&0x1fffffff)==0x5884||(at&0x1fffffff)==0x5894))break;
        count++;
        if(slot){
            /* A store in a delay slot may modify the rest of the block. */
            W prev=ram(at-4),bc=prev>>26,sc=ins>>26;
            if(!linking||!cached_pc(pc)||(bc!=1&&(bc<4||bc>7))||
               (I)prev<0||sc==40||sc==41||sc==42||sc==43||sc==46||sc==58)break;
            /* A repeated taken path can retain its map into the linked
             * successor. An untrained or unavailable exit stays generic. */
            if(path_regions_enabled&&edges&&(I)prev>1&&sc<32){
                W dest=at+4*(W)(I)prev;
                if(path_target(at-4,prev,0)==dest&&((dest^pc)<256||!fastmem_active)
                   &&short_successor(dest))break;
            }
            slot=0;
        }else slot=is_branch(ins);
    }
    return count;
}
#ifdef ASYNC_JIT
#include "background.h"
#endif
static W translate_block(W pc,W older,W delay){
    W count=scan_block(pc);
    if(!count)return 4;
    W p0=(pc&(RAM-1))>>8,p1=((pc+4*count-1)&(RAM-1))>>8;
    for(W q=p0;q<=p1;q++)if(m.dirty[q]==1)invalidate_page(q);
    if(count>24)long_blocks++;
    t.known=1;
    t.root=pc;t.incoming=delay;t.direct=0;
    TAG(1);t.n=t.exits=t.trap_n=0;t.pc=pc;t.map=(Map){0};
    emit32(0xe3560000|count);
    emit32(0); /* blcc budget_stub, resolved by publish */
    HIT(entries,AL);
#ifdef ARM_TRAFFIC
    count_native(hot_entries+((pc&(RAM-1))>>2),AL);
#endif
    if(delay){
        HIT(delayed,AL);
        /* Never enter this variant through a plain link. Preserve the old
         * GPR for first-use hazards and let finish restore any early exit. */
        t.map.delay=delay;t.map.hold=0;
        read_field(8,OFF(value));constant(0,0);write_field(0,OFF(load));
    }
    find_cycle(pc,count);
    int target=-1;
#ifdef ASYNC_JIT
    if(!delay&&t.n==ENTRY_WORDS&&cycle_edge.head==MAX_INS)target=bg_take(pc,count);
#endif
    if(target<0)target=body(pc,count);
    TAG(9);if(!close_cycle(count,target))local_edge(pc,count,target);
    finish(t.map,t.ins,target,1,0);
    TAG(10);emit_exits();
    if(t.n>=MAX_WORDS)return 4;
    if(!profiling){
        W pos=publish(older);
        if(pos>=16)mark_live(t.pc,t.ins);
        return pos;
    }
    uint64_t at=profile_ns();
    W pos=publish(older);
    if(pos>=16)mark_live(t.pc,t.ins);
    prof.publish+=profile_ns()-at;prof.blocks++;
    return pos;
}
static W compile_block(W pc,W older,W delay){
    uint64_t at=profiling?profile_ns():0;
    protected_end=0;
    W pos=translate_block(pc,older,delay);
    if(pos>=16){
        W head=pc,n=1;
        for(;grouped&&n<6&&used_bytes+sizeof(Code)+4*(MAX_WORDS+MAX_INS)<=CACHE_BYTES;n++){
            W next=t.pc+4*t.ins;
            if(t.ins>=2&&is_branch(ram(next-8))){
                W op=ram(next-8),code=op>>26;
                if(!code)break;
                next=(code==2||code==3)?(((next-4)&0xf0000000)|((op&0x3ffffff)<<2)):
                    next-4+4*(W)(I)op;
            }
            if(next==head||!linkable(next)||m.dirty[(next&(RAM-1))>>8]==1)break;
            W *slot=lookup+((next&(RAM-1))>>2);
            if(*slot!=2)break;
            W child=translate_block(next,0,0);
            if(child<16)break;
            *slot=child;extra_blocks++;
            if(linking&&linkable(next)&&m.dirty[(next&(RAM-1))>>8]==2&&
               (!strides||!stride_head(next))&&(!polling||!poll_head(next)))
                links[(next&(RAM-1))>>2]=(uintptr_t)(((Code*)(arena+child))->code);
        }
        /* Fill spare slots from recent repeat visits. Validate again at
         * publication, since a page can have changed while queued. */
        while(grouped&&sweep&&queued&&n<6&&
              used_bytes+sizeof(Code)+4*(MAX_WORDS+MAX_INS)<=CACHE_BYTES){
            W next=recent[--cursor&(RECENT-1)];queued--;
            W offset=next&(RAM-1),*slot=lookup+(offset>>2);
            if(next==head||*slot!=2||m.dirty[offset>>8]==1)continue;
            W child=translate_block(next,0,0);
            if(child<16)continue;
            *slot=child;extra_blocks++;swept++;n++;
        }
        uint64_t stamp=profiling?profile_ns():0;
        W base=pos&-host_page;
        flush_bytes+=used_bytes-pos;
        __builtin___clear_cache((char*)arena+pos,(char*)arena+used_bytes);
        if(!rwx){
            if(mprotect(arena+base,used_bytes-base,PROT_READ|PROT_EXEC)){
                perror("JIT publish");enabled=0;return 0;
            }
            if(used_bytes>rx_end)rx_end=(used_bytes+host_page-1)&-host_page;
        }
        batches++;
        if(profiling)prof.publish+=profile_ns()-stamp;
    }
    if(profiling)prof.compile+=profile_ns()-at;
    return pos;
}
static int reusable(Code *p){
    return !p->direct||p->direct==memory_epoch[(p->pc&(RAM-1))>>8]+2;
}
static W revalidate(W pc,W pos){
    /* Race overlays write code and data on the same page. Reuse an old
     * translation only after matching every word including delay slots. */
    W cursor=pos;
    for(W i=0;cursor&&i<8;i++){
        Code *p=(Code*)(arena+cursor);
        if(reusable(p)&&p->pc==pc&&!memcmp(original_code(p),ram_mem+(pc&(RAM-1)),4*p->ins)){
            W p0=(p->pc&(RAM-1))>>8,p1=((p->pc+4*p->ins-1)&(RAM-1))>>8;
            for(W q=p0;q<=p1;q++)if(m.dirty[q]==1)invalidate_page(q);
            mark_live(p->pc,p->ins);
            return cursor;
        }
        cursor=p->older;
    }
    return compile_block(pc,pos,0);
}
static inline int jit_run(W pc,W end){
    W addr=pc&(RAM-1),index=addr>>2;
    if(m.dirty[addr>>8]==1)invalidate_page(addr>>8);
    Code *p;
    /* The native chain already maintains tagged load continuations.
     * Returning from the dispatcher need not probe a second hash table
     * for the same live continuation. Page invalidation clears both. */
    if(v2&&linking&&cached_pc(pc)&&m.dirty[addr>>8]==2){
        W tag=m.load?load_links[index]:links[index];
        if(m.load){
            if((tag>>24)==m.load){
                p=(Code*)(arena+(tag&0xffffff)-offsetof(Code,code));
                hand_runs++;
                goto execute_block;
            }
        }else if(tag){
            p=(Code*)(uintptr_t)(tag-offsetof(Code,code));
            goto execute_block;
        }
    }
    if(m.load){
        W version=versions[addr>>8];
        W hash=((index*2654435761u)^(m.load*2246822519u))>>19;
        Pending *slot=&pending[hash*2];
        if(slot->pc!=pc||slot->delay!=m.load){
            if(slot[1].pc==pc&&slot[1].delay==m.load)slot++;
            else if(slot[0].pos>=16&&slot[1].pos<16)slot++;
        }
        if(slot->pc==pc&&slot->delay==m.load&&slot->version!=version&&slot->pos>=16){
            /* A write to unrelated data in the same page must not force a
             * second translation. Compare the entire original block. The
             * local edge independently checks its successor's live link. */
            Code *old=(Code*)(arena+slot->pos);
            if(reusable(old)&&!memcmp(original_code(old),ram_mem+addr,4*old->ins)){
                W p0=(old->pc&(RAM-1))>>8,p1=((old->pc+4*old->ins-1)&(RAM-1))>>8;
                for(W q=p0;q<=p1;q++)if(m.dirty[q]==1)invalidate_page(q);
                mark_live(old->pc,old->ins);
                slot->version=version;reused++;
            }
        }
        if(slot->pc!=pc||slot->delay!=m.load||slot->version!=version){
            *slot=(Pending){pc,m.load,1,version};return 0;
        }
        if(slot->pos<3){slot->pos++;return 0;}
        if(slot->pos==3){
            W pos=compile_block(pc,0,m.load);
            *slot=(Pending){pc,m.load,pos,version};
            if(pos>=16)hand_blocks++;
        }
        if(slot->pos<16)return 0;
        p=(Code*)(arena+slot->pos);
        if(v2&&linking&&cached_pc(pc))
            load_links[index]=(m.load<<24)|((B*)(p->code)-arena);
        hand_runs++;
    }else{
        W pos=lookup[index];
        if(pos<2){
            lookup[index]++;
#ifdef ASYNC_JIT
            if(pos&&cached_pc(pc)&&index&&lookup[index-1]!=2)bg_offer(pc);
#endif
            /* A scalar walk hits every word. Avoid speculatively compiling
             * the overlapping suffixes of a straight-line block. */
            if(pos&&cached_pc(pc)&&grouped&&sweep&&lookup[index-1]!=2){
                recent[cursor++&(RECENT-1)]=pc;
                if(queued<RECENT)queued++;
            }
            return 0;
        }
        if(pos==4)return 0;
        if(pos==2){
            lookup[index]=pos=compile_block(pc,0,0);
            if(pos<16)return 0;
        }
        p=(Code*)(arena+(pos&~STALE));
        if((pos&STALE)||p->pc!=pc){
            lookup[index]=pos=revalidate(pc,pos&~STALE);
            if(pos<16)return 0;
            p=(Code*)(arena+pos);
        }
        if(!links[index]&&strides&&stride_head(pc)){
            polls[index]=1;
            if(stride_loop(pc,end))return 1;
        }
        if(!links[index]&&polling&&poll_head(pc)){
            polls[index]=1;
            if(short_head(addr)&&short_poll(addr,end))return 1;
            if(poll_loop(pc,end))return 1;
        }
        links[index]=linking&&linkable(pc)?(uintptr_t)(p->code):0;
    }
execute_block: ;
    W budget=ins_budget(end-m.cycle);
    if(p->ins>budget)return 0;
    jit_clock_pct=clock_pct;
    if(clock_pct){jit_start_cycle=m.cycle;jit_start_budget=budget;jit_start_phase=cycle_phase;}
    jit_end_cycle=m.cycle+budget*ins_cycles;
    jit_cpi=ins_cycles;
    uint64_t out=((Entry)(uintptr_t)enter_stub)(&m,fastmem_active?fastmem_base:ram_mem,budget,m.dirty,p->code);
    W n=budget-(W)(out>>32);
    if(!n)return 0;
    m.pc=(W)out;
    if(!m.slot)m.next=m.pc+4;
    charge_ins(n);m.native+=n;executed++;
    return 1;
}
void jit_close(void){
#ifdef ASYNC_JIT
    bg_close();
#endif
    if(arena){
        if(path_links)fprintf(stderr,"ARM_PATH_LINKS guards=%u regions=%u\n",path_sites,path_regions);
        projection_report();
        fprintf(stderr,"ARM_EXTRA edge_sites=%u mixed_sites=%u\n",extended_edges,mixed_groups);
        fprintf(stderr,"ARM_VERTEX packed=%u stores=%u neon=%u project=%u\n",vertex_sites,store_sites,neon_sites,project_sites);
        fprintf(stderr,"ARM_FUSION ubfx_sites=%u ctc2_sites=%u poll_runs=%u poll_ops=%u existing_poll_ops=%u\n",
                packed_pairs,projection_pairs,short_runs,short_steps,long_steps);
        fprintf(stderr,"PSX_TIMING cpi=%u clock=%u stride_runs=%u stride_ops=%u\n",ins_cycles,clock_pct?clock_pct:100u/ins_cycles,stride_runs,stride_steps);
        fprintf(stderr,"ARM_BACKEND gen=%u slots=%u extended=%u spills=%u direct=%u load_edges=%u\n",
                regions?3:v2?2:1,slots,extensions,spills,direct_edges,load_edges);
        fprintf(stderr,"ARM_STORAGE cold=%u cold_bytes=%u original_bytes=%u slow_calls=%u stub_bytes=%u\n",
                recovery_used,(W)(sizeof(Recovery)*recovery_used),4*original_used,slow_calls,host_page);
        fprintf(stderr,"ARM_REGION long=%u loops=%u kept=%u scratch=%u fixed=%u merge=%u tails=%u\n",
                long_blocks,closed_loops,retained,fast_scratch,folded,merges,shared_tails);
        fprintf(stderr,"ARM_DISPATCH hand_runs=%u variants=%u reused=%u swept=%u reopens=%u flush_bytes=%u\n",
                hand_runs,hand_blocks,reused,swept,reopens,flush_bytes);
        fprintf(stderr,"ARM_GROUP batches=%u extra=%u memory_runs=%u\n",batches,extra_blocks,mem_runs);
        fprintf(stderr,"ARM_EDGES loops=%u pairs=%u\n",loop_edges,pair_edges);
        fprintf(stderr,"ARMJIT enabled=%d blocks=%u bytes=%u runs=%u native=%u loops=%u invalidations=%u resets=%u\n",
            enabled,generated,used_bytes,executed,m.native,m.fast,invalidated,recycled);
        fprintf(stderr,"ARM_FASTMEM active=%d traps=%u faults=%u smc=%u mixed=%u\n",
            fastmem_active,fastmem_traps,fastmem_faults,fastmem_smc,fastmem_mixed);
        munmap(arena-host_page,CACHE_BYTES+host_page);arena=NULL;
    }
    fastmem_close();
    enabled=0;
}
#undef HIT
#undef OFF

#endif /* EMIT_WORKER */
