#include "psx.h"
#ifdef ARMJIT
static __attribute__((noinline)) void bios(W pc);
#else
static void bios(W pc);
#endif
/* Guest timing experiment. Keep timers, CD and vblank in master cycles.
 * Both execution engines charge the same number of cycles per instruction. */
#include "vsync.h"
static W ins_cycles=2, clock_pct, cycle_phase, single_wait;
static inline void charge_ins(W n){
    if(!clock_pct){m.cycle+=ins_cycles*n;return;}
    uint64_t total=(uint64_t)n*100u+cycle_phase;
    m.cycle+=(W)(total/clock_pct);
    cycle_phase=(W)(total%clock_pct);
}
static inline W ins_budget(W cycles){
    if(!clock_pct)return ins_cycles==2?cycles>>1:ins_cycles==1?cycles:cycles/3;
    return (W)(((uint64_t)(cycles+1)*clock_pct-1u-cycle_phase)/100u);
}
#ifdef CPU_PROFILE
static W frequency[RAM/4];
static void report_hot(void){
    W samples=0;
    for(W i=0;i<RAM/4;i++)samples+=frequency[i];
    fprintf(stderr,"samples=%u\n",samples);
    for(W pass=0;pass<16;pass++){
        W top=0;
        for(W i=0;i<RAM/4;i++)if(frequency[i]>frequency[top])top=i;
        if(!frequency[top])break;
        fprintf(stderr,"hot %06x %8u ",4*top,frequency[top]);
        for(W i=0;i<16;i++)fprintf(stderr,"%08x ",ram(4*(top+i)));
        fprintf(stderr,"\n");
        for(W i=0;i<16&&top+i<RAM/4;i++)frequency[top+i]=0;
    }
}
#endif
#ifdef ARMJIT
/* Learn only from actual scalar execution, including the two cold visits
 * before translation. A mixed site stays generic until the next reset. */
static B address_kinds[RAM/4];
static W memory_epoch[RAM/256];
static W smc_frame,smc_base;
static int regions, specialize_mem,cache_events;
enum { PATH_BUCKETS=4096 };
typedef struct {W pc,op,dest[2],hits[2];} ReturnPath;
static ReturnPath paths[PATH_BUCKETS];
static int path_links,path_regions_enabled;
static ReturnPath *path_at(W pc){
    return paths+(((pc>>2)^(pc>>14))&(PATH_BUCKETS-1));
}
/* Sample cold scalar exits before JIT publication. Predictions never
 * supply the architectural target, including after a code overlay. */
static void learn_path(W pc,W op,W target){
    ReturnPath *p=path_at(pc);
    if(p->pc!=pc||p->op!=op)*p=(ReturnPath){.pc=pc,.op=op};
    W k=p->dest[0]==target?0:1;
    if(p->dest[k]!=target){p->dest[k]=target;p->hits[k]=0;}
    if(p->hits[k]<65535)p->hits[k]++;
    if(p->hits[1]>p->hits[0]){
        W d=p->dest[0],h=p->hits[0];
        p->dest[0]=p->dest[1];p->hits[0]=p->hits[1];
        p->dest[1]=d;p->hits[1]=h;
    }
}
#endif
#ifdef ARMJIT
static __attribute__((noinline)) void step(W pc,W op){
#else
static inline __attribute__((always_inline)) void step(W pc,W op){
#endif
#ifdef FRAME_AUDIT
    audit_step(pc,op);
#endif
    if(single_wait&&op==0x18800007&&m.r[4]==2&&sdk_double_wait(pc,op))m.r[4]=0;
    W *r=m.r,fn=op&63,rs=op>>21&31,rt=op>>16&31,rd=op>>11&31,h=op>>6&31;
    W a=r[rs],b=r[rt],ea=a+(I)op,br=pc+4+4*(W)(I)op,k=(ea&3)*8;
#ifdef ARMJIT
    if(path_links&&!(op>>26)&&(fn==8||fn==9))learn_path(pc,op,a);
    if(specialize_mem&&op>>26>=32){
        W i=(pc&(RAM-1))>>2,p=ea&0x1fffffff,c=op>>26;
        B old_kind=address_kinds[i],kind=8;
        if(p-0x1f800000u<1024u)kind=1;
        else if(p<0x800000u){
            kind=2;
            if(fastmem_active&&c>=40&&c!=42&&c!=46&&!(m.cp[12]&0x10000)){
                W pa=p&(RAM-1);
                if(fastmem_ro[pa>>12]){
                    if(m.dirty[pa>>8]==2)fastmem_smc++;
                    else fastmem_mixed++;
                    if(!(old_kind&16))kind|=16;
                }
            }
        }
        else if((p>>16)==0x1f80u){
            H a=p;
            if(a==0x1800||a==0x1070||a==0x1074||a==0x1048||a==0x104c||
               a==0x1040||a==0x104a||a==0x104e||
               (c<40&&(a==0x1044||a==0x1801||a==0x1802||a==0x1803||a==0x10f4||a==0x1824||a==0x1814||
                       a==0x1dae||a==0x1124||a==0x1100||a==0x1110||a==0x1120)))kind=4;
        }
        address_kinds[i]|=kind;
        if((((old_kind&15)==1||(old_kind&15)==4||(old_kind&15)==6)&&(address_kinds[i]&15)!=(old_kind&15))||
           (fastmem_active&&((!(old_kind&8)&&(kind&8))||(!(old_kind&16)&&(kind&16))||
             /* An unobserved MMIO load may already be a faulting RAM
              * access in a linked block. Retrain on its first slow exit. */
             (kind==4&&!(old_kind&4)&&m.dirty[i>>6]==2)))){
            memory_epoch[i>>6]+=2;dirty_page(i>>6);
        }
    }
#endif
    W prior=m.load,old=m.value;
    if(prior)r[prior]=old;
    m.load=0;
    m.pc=m.next;m.next+=4;m.slot=0;
    charge_ins(1);
#define LOAD(v) do{m.load=rt;m.value=(v);}while(0)
#define BR(cond) do{m.slot=1;if(cond)m.next=br;}while(0)
    switch(op>>26){
    case 0:
        switch(fn){
        case 0:r[rd]=b<<h;break;
        case 2:r[rd]=b>>h;break;
        case 3:r[rd]=(S)b>>h;break;
        case 4:r[rd]=b<<(a&31);break;
        case 6:r[rd]=b>>(a&31);break;
        case 7:r[rd]=(S)b>>(a&31);break;
        case 8:m.next=a;m.slot=1;break;
        case 9:r[rd]=pc+8;m.next=a;m.slot=1;break;
        case 12:
            if(r[4]==1){r[2]=m.cp[12]&1;m.cp[12]&=~0x401;}
            else if(r[4]==2)m.cp[12]|=0x401;
            break;
        case 16:r[rd]=r[33];break;
        case 17:r[33]=a;break;
        case 18:r[rd]=r[32];break;
        case 19:r[32]=a;break;
        case 24:case 25:{
            uint64_t p=fn==24?(uint64_t)((L)(S)a*(S)b):(uint64_t)a*b;
            r[32]=p;r[33]=p>>32;break;}
        case 26:case 27:
            if(!b){r[33]=a;r[32]=fn==26&&(S)a<0?1:~0u;}
            else if(fn==27){r[32]=a/b;r[33]=a%b;}
            else if(a==0x80000000 && b==~0u){r[32]=a;r[33]=0;}
            else {r[32]=(S)a/(S)b;r[33]=(S)a%(S)b;}
            break;
        case 32:case 33:r[rd]=a+b;break;
        case 34:case 35:r[rd]=a-b;break;
        case 36:r[rd]=a&b;break;
        case 37:r[rd]=a|b;break;
        case 38:r[rd]=a^b;break;
        case 39:r[rd]=~(a|b);break;
        case 42:r[rd]=(S)a<(S)b;break;
        case 43:r[rd]=a<b;break;
        default:fail(pc,op);
        }break;
    case 1:if((rt&30)==16)r[31]=pc+8;BR(((S)a<0)^(rt&1));break;
    case 3:r[31]=pc+8; /* fall through */
    case 2:m.next=((pc+4)&0xf0000000)|((op&0x3ffffff)<<2);m.slot=1;break;
    case 4:BR(a==b);break;
    case 5:BR(a!=b);break;
    case 6:BR((S)a<=0);break;
    case 7:BR((S)a>0);break;
    case 8:case 9:r[rt]=ea;break;
    case 10:r[rt]=(S)a<(I)op;break;
    case 11:r[rt]=a<(W)(I)op;break;
    case 12:r[rt]=a&(H)op;break;
    case 13:r[rt]=a|(H)op;break;
    case 14:r[rt]=a^(H)op;break;
    case 15:r[rt]=op<<16;break;
    case 16:
        if(rs==0)LOAD(m.cp[rd]);
        else if(rs==4)m.cp[rd]=b;
        else if(rs==16&&fn==16)m.cp[12]=(m.cp[12]&~15u)|((m.cp[12]>>2)&15);
        else fail(pc,op);
        break;
    case 18:
        if(rs&16)gte(op);
        else if(rs==0)LOAD(from_gte(rd));
        else if(rs==2){
#ifdef ARMJIT
            if(rd==31)gte_commit_flag();
#endif
            LOAD(m.c[rd]);
        }
        else if(rs==4)to_gte(rd,b);
        else if(rs==6){
#ifdef ARMJIT
            if(rd==31)gte_cancel_flag();
#endif
            m.c[rd]=(rd==4||rd==12||rd==20||rd==26||rd==27||rd==29||rd==30)?(W)(I)b:b;
            if(rd<8||(rd>=24&&rd<=28))projection_changed=1;
        }
        else fail(pc,op);
        break;
    case 32:LOAD((int8_t)readmem(ea,1));break;
    case 33:LOAD((I)readmem(ea,2));break;
    case 34:LOAD(((prior==rt?old:b)&(0xffffffu>>k))|(readmem(ea&~3u,4)<<(24-k)));break;
    case 35:LOAD(readmem(ea,4));break;
    case 36:LOAD(readmem(ea,1));break;
    case 37:LOAD(readmem(ea,2));break;
    case 38:LOAD(((prior==rt?old:b)&(0xffffff00u<<(24-k)))|(readmem(ea&~3u,4)>>k));break;
    case 40:storemem(ea,b,1);break;
    case 41:storemem(ea,b,2);break;
    case 42:storemem(ea&~3u,(readmem(ea&~3u,4)&(0xffffff00u<<k))|(b>>(24-k)),4);break;
    case 43:storemem(ea,b,4);break;
    case 46:storemem(ea&~3u,(readmem(ea&~3u,4)&(0xffffffu>>(24-k)))|(b<<k),4);break;
    case 50:to_gte(rt,readmem(ea,4));break;
    case 58:storemem(ea,from_gte(rt),4);break;
    default:fail(pc,op);
    }
#ifdef ARMJIT
    if(path_regions_enabled&&m.slot&&(op>>26)>=1&&(op>>26)<=7)
        learn_path(pc,op,m.next);
#endif
    r[0]=0;
}
static void context(W p,int save){
    static const B reg[]={31,29,30,16,17,18,19,20,21,22,23,28};
    for(W i=0;i<sizeof reg;i++){
        if(save)poke(p+i*4,m.r[reg[i]]);
        else m.r[reg[i]]=ram(p+i*4);
    }
}
#ifdef ARMJIT
static __attribute__((noinline)) void bios(W pc){
#else
static void bios(W pc){
#endif
    W *r=m.r,fn=(pc&255)*256+(B)r[9],a=r[4],b=r[5],n=r[6];
    if(verbose>0&&fn!=0xb017&&fn!=0xb00b)fprintf(stderr,"BIOS %04x %x %x %x ra=%x\n",fn,a,b,n,r[31]);
    m.cycle+=40;
    switch(fn){
    case 0xa010:case 0xa011:{
        /* PS1 atoi/atol read decimal fields from guest strings. Limit the
         * scan to a RAM image even for an unterminated mirrored buffer. */
        W value=0,neg=0,k=0;
        if(a){
            W ch=readmem(a,1);
            while(k<RAM&&(ch==' '||(ch>=9&&ch<=13)))ch=readmem(a+(++k),1);
            if(ch=='-'||ch=='+'){neg=ch=='-';ch=readmem(a+(++k),1);}
            while(k<RAM&&ch>='0'&&ch<='9'){
                value=value*10+ch-'0';ch=readmem(a+(++k),1);
            }
        }
        r[2]=neg?0u-value:value;break;}
    case 0xa013: context(a,1);r[2]=0;break;
    case 0xa014: context(a,0);r[2]=b?b:1;break;
    case 0xa015:case 0xa016:case 0xa019:case 0xa01a:{
        W dst=a;
        if(fn<=0xa016)while(dst-a<RAM&&readmem(dst,1))dst++;
        if(fn==0xa015||fn==0xa019)n=RAM;
        W ch=1;
        for(W i=0;i<n&&i<RAM;i++){
            if(ch)ch=readmem(b+i,1);
            storemem(dst+i,ch,1);if(!ch&&fn!=0xa01a)break;
        }
        r[2]=a;break;}
    case 0xa017:case 0xa018:case 0xa029:case 0xa02d:
        if(fn==0xa017)n=RAM;
        r[2]=0;
        for(W i=0;i<n&&i<RAM;i++){
            W x=readmem(a+i,1),y=readmem(b+i,1);
            if(x!=y||(!x&&fn<=0xa018)){r[2]=x-y;break;}
        }break;
    case 0xa01b:case 0xa01e:case 0xa01f:
        r[2]=0;
        for(W i=0;i<RAM;i++){
            W x=readmem(a+i,1);
            if(fn!=0xa01b&&x==(B)b){r[2]=a+i;if(fn==0xa01e)break;}
            if(!x){if(fn==0xa01b)r[2]=i;break;}
        }break;
    case 0xa025:r[2]=a>='a'&&a<='z'?a-32:a;break;
    case 0xa026:r[2]=a>='A'&&a<='Z'?a+32:a;break;
    case 0xa027:case 0xa028:case 0xa02a:case 0xa02b:case 0xa02c:{
        if(fn==0xa027){W t=a;a=b;b=t;}
        if(fn==0xa028){n=b;b=0;}
        W i=a&(RAM-1),j=b&(RAM-1);
        if(n<=RAM-i){
            if(n){
                W p0=i>>8,p1=(i+n-1)>>8;
                for(W p=p0;p<=p1;p++)dirty_page(p);
            }
            if(fn==0xa028||fn==0xa02b)memset(ram_mem+i,b,n);
            else if(n<=RAM-j)memmove(ram_mem+i,ram_mem+j,n);
        }
        r[2]=a;break;}
    case 0xa02f:m.seed=m.seed*1103515245+12345;r[2]=m.seed>>16&32767;break;
    case 0xa030:m.seed=a;break;
    case 0xa039:m.heap=a;m.heap_end=a+b;break;
    case 0xa033:r[2]=0;if(m.heap<m.heap_end&&a<m.heap_end-m.heap){r[2]=m.heap;m.heap+=(a+7)&~7u;}break;
    case 0xa043:{
        W entry=ram(a),sp=ram(a+32);
        if(!entry||(entry&3)||(entry&0x1fffffff)>=RAM){r[2]=0;break;}
        if(sp)r[29]=r[30]=sp+ram(a+36);
        r[28]=ram(a+4);r[4]=b;r[5]=n;
        if(verbose)fprintf(stderr,"EXEC pc=%x sp=%x\n",entry,r[29]);
        jump(entry);return;}
    case 0xb008:{
        W i=m.event_count++&15;m.events[i][0]=a;m.events[i][1]=b;m.events[i][2]=n==0x2000?0:r[7];
        r[2]=0xf1000000+i;break;}
    case 0xb009:if((a>>24)==0xf1)m.events[a&15][2]=0;r[2]=1;break;
    case 0xb007:
        for(int i=0;i<16;i++)if(m.events[i][0]==a&&m.events[i][1]==b)m.pending|=1u<<i;
        r[2]=1;break;
    case 0xb00b:r[2]=(m.pending>>(a&15))&1;m.pending&=~(1u<<(a&15));break;
    case 0xa0ab:case 0xa0ac:
        for(int i=0;i<16;i++)if(m.events[i][0]==0xf4000001&&m.events[i][1]==0x100){
            if(!m.events[i][2]){m.pending|=1u<<i;break;}
            jump(m.events[i][2]);return;
        }
        r[2]=0;break;
    case 0xc002:if(a<4)m.handlers[a]=b;r[2]=0;break;
    case 0xc003:if(a<4&&m.handlers[a]==b)m.handlers[a]=0;r[2]=0;break;
    case 0xb012:m.pad=a;r[2]=1;break;
    case 0xb017:
        if(!m.resume){fail(pc,fn);return;}
        memcpy(r,m.saved,sizeof m.saved);m.cp[12]=m.saved_sr;
        jump(m.resume);m.resume=0;return;
    case 0xb018:m.hook=0;break;
    case 0xb019:m.hook=a;break;
    case 0xb056:r[2]=0x674;break;
    case 0xb057:r[2]=0x874;poke(0x874+0x5b*4,0x5000);break;
    default:r[2]=1;break;
    }
    jump(r[31]);
}
/* SysEnqIntRP entries run their verifier before the service routine.
 * Resume through a private BIOS trampoline, never through guest RAM. */
static void dispatch_irq(void){
    W target=m.callback;
    m.callback=0;
    if(target&&m.r[2]){m.r[31]=0xbfc00100;jump(target);return;}
    while(m.priority<4){
        W p=m.handlers[m.priority++];
        if(!p||!ram(p+8))continue;
        m.callback=ram(p+4);m.r[31]=0xbfc00100;jump(ram(p+8));return;
    }
    context(m.hook,0);m.r[2]=1;jump(m.r[31]);
}
#ifdef ARMJIT
static __attribute__((noinline)) void interrupt(void){
#else
static void interrupt(void){
#endif
    if((m.irq&64)&&(m.mask&64)){
        for(int i=0;i<16;i++){
            W h=m.events[i][2];
            if(m.events[i][0]==0xf2000002&&m.events[i][1]==2&&h>=0x80000000&&h<0x80200000&&!(h&3)){
                m.irq&=~64;
                memcpy(m.saved,m.r,sizeof m.r);
                m.resume=m.pc;m.saved_sr=m.cp[12];
                m.cp[14]=m.pc;m.cp[13]=0x400;
                m.cp[12]=(m.cp[12]&~63u)|((m.cp[12]<<2)&63);
                m.r[31]=0xbfc00104;
                jump(h);return;
            }
        }
    }
    if(!m.hook){m.irq&=~m.mask;return;}
    memcpy(m.saved,m.r,sizeof m.r);
    m.resume=m.pc;m.saved_sr=m.cp[12];
    m.cp[14]=m.pc;m.cp[13]=0x400;
    m.cp[12]=(m.cp[12]&~63u)|((m.cp[12]<<2)&63);
    m.priority=m.callback=0;
    dispatch_irq();
}
#ifdef ARMJIT
#include "armjit.h"
#else
void jit_close(void){}
#endif
void reset_cpu(void){
    const char *cpi=getenv("ATM_PSX_CPI");
    const char *clk=getenv("ATM_PSX_CLOCK");
    int bench=getenv("ATM_PSX_BENCH")!=NULL;
    cycle_phase=0;clock_pct=0;
    if(clk){
        int v=atoi(clk);
        if(v==100)ins_cycles=1;
        else if(v==50)ins_cycles=2;
        else if(v>50&&v<=200){ins_cycles=2;clock_pct=(W)v;}
        else ins_cycles=2;
    }else ins_cycles=cpi&&bench&&!strcmp(cpi,"3")?3:cpi&&bench&&!strcmp(cpi,"1")?1:2;
    single_wait=bench&&getenv("ATM_PSX_SINGLE_WAIT")!=NULL;
#ifdef CPU_PROFILE
    atexit(report_hot);
#endif
#ifdef ARMJIT
    path_regions_enabled=getenv("ATM_PSX_PATH_REGIONS")!=NULL;
    path_links=path_regions_enabled||getenv("ATM_PSX_PATH_LINKS")!=NULL;
    if(path_links)memset(paths,0,sizeof paths);
    cache_events=!getenv("ATM_PSX_NO_EVENT_CACHE");
    fastmem_init();
    fastmem_sync_in();
    smc_frame=m.frame;smc_base=fastmem_smc;
    init_jit();
#endif
}
#ifdef ARMJIT
extern W event_limit;
static inline W deadline(W until){
    if(m.period){
        W timer=m.timer+m.period-m.total;
        if(m.total+m.cycle-m.timer>=m.period)return m.cycle;
        if(timer<until)until=timer;
    }
    if(!m.cd.flags&&(m.cd.cmd_at||m.cd.reading)){
        W next=(m.cd.cmd_at?m.cd.cmd_at:m.cd.read_at)-m.total;
        if((S)(m.cycle-next)>=0)return m.cycle;
        if(next<until)until=next;
    }
    return until;
}
#endif
void run_cpu(W until){
#ifdef ARMJIT
    /* SMC unprotects 4 KiB at a time. Avoid repeated invalidations on
     * busy pages and ignore sparse hits accumulated over long sessions.
     * Only change memory mappings between native chains. */
    if(fastmem_active&&m.frame-smc_frame>=8){
        if(fastmem_smc-smc_base>=16){
            fastmem_close();
            empty_arena();
            memset(address_kinds,0,sizeof address_kinds);
            memset(memory_epoch,0,sizeof memory_epoch);
        }
        smc_frame=m.frame;smc_base=fastmem_smc;
    }
    event_limit=0;
#endif
#ifdef DISPATCH_AUDIT
    mix.slices++;
#endif
    while(m.cycle<until&&!m.error){
#ifdef DISPATCH_AUDIT
        mix.dispatch++;
#endif
#ifdef ARMJIT
        if(!cache_events||m.cycle>=event_limit)
#endif
        {
#ifdef DISPATCH_AUDIT
            mix.refresh++;
#endif
            if(m.period&&m.total+m.cycle-m.timer>=m.period){
                m.irq|=64;m.timer+=m.period;
                if(!(word(m.io+0x1124)&64))m.period=0;
            }
            if(!m.cd.flags && (m.cd.cmd_at||m.cd.reading))cd_event();
#ifdef ARMJIT
            event_limit=deadline(until);
#endif
        }
        if(!m.slot&&!m.load&&!m.resume&&(m.irq&m.mask)&&(m.cp[12]&0x401)==0x401)interrupt();
        W pc=m.pc,addr=pc&0x1fffffff;
        if(pc==0xbfc00100&&m.resume){dispatch_irq();continue;}
        if(pc==0xbfc00104&&m.resume){memcpy(m.r,m.saved,sizeof m.saved);m.cp[12]=m.saved_sr;jump(m.resume);m.resume=0;continue;}
        if(addr==0xa0||addr==0xb0||addr==0xc0){bios(pc);continue;}
        if(addr==0x5884||addr==0x5894){jump(m.r[31]);continue;}
        if(addr>=0x800000||(pc&3)||!addr){fail(pc,0);break;}
#ifdef ARMJIT
        if(enabled&&!m.slot&&(!m.load||(handoff&&!((m.irq&m.mask)&&(m.cp[12]&0x401)==0x401)))&&m.next==pc+4&&!(m.cp[12]&65536)){
            W limit=event_limit;
            /* A native chain cannot change CP0 or touch MMIO. Return at
             * the first deadline, scalar instruction, BIOS or delay hazard. */
#ifdef DISPATCH_AUDIT
            mix.deadlines++;
            mix.limited+=limit<until;
#endif
            W start=m.cycle,start_n=m.native,start_f=m.fast;
            while(m.cycle<limit){
                jit_step_now=0;
                int ok=jit_run(m.pc,limit);
                if(jit_step_now){
                    if(m.cycle<limit&&!m.slot&&!m.resume&&m.next==m.pc+4&&
                       m.pc-0x80006000u<RAM-0x6000&&!(m.pc&3)&&!(m.cp[12]&65536)&&
                       !((m.irq&m.mask)&&(m.cp[12]&0x401)==0x401)){
                        pc=m.pc;goto do_step;
                    }
                    break;
                }
                if(!ok||m.slot||(m.load&&!handoff))break;
                if(m.pc-0x80006000u>=RAM-0x6000||(m.pc&3))break;
            }
            if(m.cycle!=start||m.native!=start_n||m.fast!=start_f)continue;
        }
#endif
#ifdef ARMJIT
do_step: ;
#endif
#ifdef CPU_PROFILE
        frequency[(pc&(RAM-1))>>2]++;
#endif
        W ins=ram(pc);
#ifdef CPU_TRACE
        static W history[32][4],head;
        if(verbose){
            W *h=history[head++&31];h[0]=pc;h[1]=ins;h[2]=m.r[29];h[3]=m.r[31];
        }
#endif
        step(pc,ins);
#ifdef CPU_TRACE
        if(verbose&&!m.pc)for(W i=0;i<32;i++){
            W *h=history[(head+i)&31];
            fprintf(stderr,"%08x %08x sp=%08x ra=%08x\n",h[0],h[1],h[2],h[3]);
        }
#endif
    }
#ifdef ARMJIT
    gte_commit_flag();
#endif
}
