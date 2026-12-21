/* Run on ARM. Compare the machine code itself against the R4300 decoder,
 * including the live register file and RAM on a partial block exit. */
#include "cpu.h"
#include "armjit.h"
#undef NDEBUG
#include <assert.h>
void die(W pc,W op,const char *s){fprintf(stderr,"%x %x %s\n",pc,op,s);abort();}
void frame(W task){(void)task;}
void pollpad(void){}
static W rng=1234;
static W rnd(void){rng=1664525*rng+1013904223;return rng;}
enum { START=0x1000, DATA=0x4000 };
static void differential(unsigned id){
    static const B specials[]={0,2,3,4,6,7,32,33,34,35,36,37,38,39,42,43};
    static const B memory_ops[]={32,33,35,36,37,39,40,41,43,55,63,49,53,57,61};
    static const B branches[]={1,4,5,6,7,20,21,22,23,2,3,0};
    for(unsigned i=1;i<32;i++){
        W hi=rnd(),lo=rnd();
        m.r[i]=(id%3)?((U)hi<<32)|lo:sx(lo);
    }
    m.wide=(id%3)?~1u:0u;
    if(id%3==0){m.hi=sx(rnd());m.lo=sx(rnd());}
    m.r[28]=sx((id&1?BASE:0xa0000000)+DATA+128);
    if(id%3==0)m.wide&=~(1u<<28);
    if(id>=2048)for(unsigned i=0;i<32;i++)m.f[i]=rnd();
    for(unsigned i=0;i<256;i++)m.ram[DATA+i]=rnd()>>16;
    for(unsigned i=0;i<10;i++){
        unsigned s=(rnd()>>16)%8,t=(rnd()>>16)%8,d=(rnd()>>16)%8;
        W op=(s<<21)|(t<<16);
        switch(rnd()>>30){
        case 0:op|=((8+(rnd()>>29))<<26)|(rnd()&65535);break;
        case 1:op=((W)memory_ops[(rnd()>>16)%(id<2048?11:15)]<<26)|(28u<<21)|(t<<16)|((rnd()>>18)&120);break;
        case 2:
            if(id>=2048){
                static const W base[]={0x44000000,0x44800000,0x46800020,0x46000000};
                W form=(rnd()>>16)%6;
                op=base[form<3?form:3]|(s<<11)|(t<<16)|(d<<6)|(form<3?0:rnd()>>29);
                if(id>=4096){
                    static const W more[]={
                        0x46200000,0x46200001,0x46200002,0x46200003,
                        0x46200020,0x46000021,0x46800021,0x46000032,
                        0x4600003c,0x4600003e,0x46200032,0x4620003c,0x4620003e,0x46000024};
                    W k=(rnd()>>16)%18;
                    if(k<14)op=more[k]|(s<<11)|(t<<16)|(d<<6);
                    else if(k<16)op=(s<<21)|(t<<16)|(24+k-14);
                    else op=(d<<11)|(k==16?16:18);
                }
                break;
            }
            /* fall through */
        default:op|=(d<<11)|((rnd()&31)<<6)|specials[rnd()>>28];break;
        }
        put(m.ram+START+i*4,op);
    }
    W b=branches[id%12],t=b==1?(id/12)%4:2;
    W op=(b<<26)|(1<<21)|(t<<16)|0xfff6;
    if(b==2||b==3)op=(b<<26)|0x401;
    if(!b)op=(28<<21)|(6<<11)|9;
    if(id>=4096)op=0x4500fff6|((id&3)<<16);
    put(m.ram+START+40,op);
    put(m.ram+START+44,id%5?0x24e70001:0xaf810008);
    if(id%7==0)m.r[1]=m.r[2];
    if(id%17==0)m.r[28]=(id%3==0)?sx(0xa4400000):0xa4400000;
    if(!b&&id%7==0)m.r[28]=0;
    m.pc=BASE+START;m.count=rnd();m.delay=0;dirty[DATA/PAGE]=0;
    U initial[32],actual[32];B bytes[256],after[256];
    W floats[32],result[32];
    memcpy(floats,m.f,sizeof floats);
    memcpy(initial,m.r,sizeof initial);memcpy(bytes,m.ram+DATA,256);
    ArmEntry a={.s32=(id%3==0)};
    assert(compile(&a,m.pc,NULL)&&a.n==12);
    ArmCode block=(ArmCode)(jit.code+a.offset);
    U hi=m.hi,lo=m.lo;
    W fcsr=m.fcsr,wide=m.wide;
    B *mem_arg=fastmem_active?(B*)(uintptr_t)0xA0000000u:m.ram;
    U out=block(&m,mem_arg,dirty,BUDGET,&jit_rt);
    jit_fault_seen=0;
    if(a.s32)for(unsigned i=1;i<32;i++)m.r[i]=sx((W)m.r[i]);
    U actual_hi=m.hi,actual_lo=m.lo;
    W actual_fcsr=m.fcsr;
    m.hi=hi;m.lo=lo;m.fcsr=fcsr;m.wide=wide;
    W delay=m.delay,mark=dirty[DATA/PAGE];
    memcpy(result,m.f,sizeof result);memcpy(m.f,floats,sizeof floats);
    memcpy(actual,m.r,sizeof actual);memcpy(after,m.ram+DATA,256);
    memcpy(m.r,initial,sizeof initial);memcpy(m.ram+DATA,bytes,256);
    dirty[DATA/PAGE]=0;m.delay=0;
    W executed=BUDGET-(W)(out>>32);
    assert(executed<=12);
    for(unsigned i=0;i<executed;i++){
        W pc=m.pc;
        m.pc=m.delay?m.delay:pc+4;m.delay=0;m.count++;
        step(pc,rw(pc));
    }
    m.wide=wide;
    if(m.pc!=(W)out||delay!=m.delay||mark!=dirty[DATA/PAGE]||
       m.hi!=actual_hi||m.lo!=actual_lo||m.fcsr!=actual_fcsr||
       memcmp(actual,m.r,sizeof actual)||memcmp(after,m.ram+DATA,256)||
       memcmp(result,m.f,sizeof result)){
        fprintf(stderr,"DIFF case=%u length=%u pc=%08x/%08x delay=%08x/%08x\n",
                id,executed,(W)out,m.pc,delay,m.delay);
        for(W i=0;i<12;i++)fprintf(stderr,"%08x ",rw(BASE+START+4*i));
        for(W i=0;i<32;i++)if(m.r[i]!=actual[i])
            fprintf(stderr,"r%u %llx/%llx\n",i,(unsigned long long)actual[i],(unsigned long long)m.r[i]);
        abort();
    }
}
/* Count remains a block boundary. Status, Cause and EPC must flow through
 * the same ARM block, including sign extension on the full-width path. */
static void stable_cp0(void){
    W pc=BASE+0x3500;
    ww(pc,0x40086000);ww(pc+4,0x40096800);ww(pc+8,0x400a7000);
    ww(pc+12,0x40084800);
    ArmEntry a={0};
    assert(compile(&a,pc,NULL)&&a.n==3);
    ArmCode block=(ArmCode)(jit.code+a.offset);
    W status=m.cp[12],cause=m.cp[13],epc=m.cp[14];
    m.cp[12]=0x80000001;m.cp[13]=0x400;m.cp[14]=pc;
    U out=block(&m,fastmem_active?(B*)(uintptr_t)0xA0000000u:m.ram,dirty,3,&jit_rt);
    assert((W)out==pc+12&&!(out>>32));
    assert(m.r[8]==sx(m.cp[12])&&m.r[9]==0x400&&m.r[10]==sx(pc));
    m.cp[12]=status;m.cp[13]=cause;m.cp[14]=epc;
}
static void guards(void){
    W pc=BASE+0x3500;
    ww(pc,0x24210001);ww(pc+4,0x10220006);ww(pc+8,0);
    ww(pc+12,0x24230005);ww(pc+16,0x40084800);
    ArmEntry a={0};
    assert(compile(&a,pc,NULL)&&a.n==4);
    ArmCode block=(ArmCode)(jit.code+a.offset);
    B *mem_arg=fastmem_active?(B*)(uintptr_t)0xA0000000u:m.ram;
    for(unsigned i=0;i<3;i++){
        m.r[1]=7;m.r[2]=i==0?8:i==1?7:0x100000008ULL;m.r[3]=9;
        U out=block(&m,mem_arg,dirty,4,&jit_rt);
        assert(m.r[1]==8&&m.r[3]==(i?13:9));
        assert((W)out==pc+(i?16:32)&&(out>>32)==(i?0:1));
    }
    puts("A32_FORWARD_GUARD_OK");
}
static void chains(void){
    W pc=BASE+0x2000;
    // Two direct edges, reversed input register order, and a back edge.
    ww(pc,0x24210001);         // addiu r1,r1,1
    ww(pc+4,0x10000002);       // b pc+16
    ww(pc+8,0x24420002);       // addiu r2,r2,2
    ww(pc+16,0x00411821);      // addu r3,r2,r1
    ww(pc+20,0x1000fffa);      // b pc
    ww(pc+24,0x24630001);
    m.r[1]=7;m.r[2]=9;m.count=0xfffffffc;m.event=8;
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.count==8&&m.pc==pc);
    assert(m.r[1]==9&&m.r[2]==13&&m.r[3]==23);
    assert(jit.edges==3&&jit.forwarded>=4);
    m.event=13;
    assert(jit_run(pc)&&m.count==11&&m.pc==pc+16);
    assert(!jit_run(pc+16));
    ww(pc+16,0x46020800); // change the successor to ADD.S
    m.cp[12]=0;m.event=17;
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.count==14&&m.pc==pc+16);
    assert(!jit_run(pc+16));
    m.cp[12]=1u<<29;sf(1,2.0f);sf(2,3.0f);
    assert(jit_run(pc+16)&&fs(0)==5.0f&&m.pc==pc);
    ww(pc+16,0x1000fffb);ww(pc+20,0x8c830000); // LW in delay slot
    m.r[4]=0xa4400000;m.event=40;
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.count==21&&m.pc==pc+20&&m.delay==pc);
    m.delay=0;
    // Store to the successor itself must return before modifying the code.
    ww(pc+16,0xac810000);m.r[4]=pc+16;
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.count==24&&m.pc==pc+16&&rw(pc+16)==0xac810000);
    puts("ARM_CHAINS_OK");
}
static void cross_page(void){
    W pc=BASE+0x3000,target=pc+PAGE;
    ww(pc,0x1000003f);ww(pc+4,0x24210001);
    ww(target,0x24210004);ww(target+4,0x40084800);
    m.r[1]=0;m.count=0;m.event=100;
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.r[1]==5&&m.pc==target+4&&jit.crossings==1);
    ww(target,0x24210008);
    assert(jit_run(pc)&&m.pc==target&&m.r[1]==6);
    for(W i=1;i<HEAT;i++)assert(!jit_run(target));
    assert(jit_run(target)&&m.r[1]==14);
    assert(jit_run(pc)&&m.pc==target+4&&m.r[1]==23&&jit.crossings==1);
    // A register's high half may be derived from its old low word on
    // a destructive update. An intervening side exit must see both.
    ww(pc,0x2401ffff);ww(pc+4,0x3421abcd);ww(pc+8,0x00210827);
    ww(pc+12,0x2421ffff);ww(pc+16,0x8c810000);m.r[4]=0xa4400000;
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.r[1]==~(U)0&&m.pc==pc+16);
    static const W bits[]={0,0x80000000,0x3fffffff,0xbfffffff,0x4effffff,
        0x4f000000,0xcf000000,0xcf000001,0x7f800000,0xff800000,0x7fc00000};
    ww(pc,0x4600088d);ww(pc+4,0x40084800);
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    for(W i=0;i<sizeof bits/4;i++){
        m.f[1]=bits[i];float x=fs(1);
        W expected=x>=-0x1p31f&&x<0x1p31f?(I)x:INT32_MAX;
        assert(jit_run(pc)&&m.f[2]==expected);
    }
    puts("ARM_CROSS_TRUNC_OK");
}
static void word_pairs(void){
    W pc=BASE+0x5300;
    ww(pc,0x8882ffff);ww(pc+4,0x98820002);ww(pc+8,0x40084800);
    ww(BASE+DATA,0x7f809102);ww(BASE+DATA+4,0x33445566);
    m.r[4]=sx(BASE+DATA+1);m.wide=m.count=m.delay=0;m.event=1;
    for(W i=0;i<HEAT;i++)assert(!jit_run(pc));
    m.event=40;
    for(W i=0;i<4;i++){
        m.r[4]=sx(BASE+DATA+1+i);
        W before=m.count;
        assert(jit_run(pc)&&m.count==before+2&&m.pc==pc+8);
        assert(m.r[2]==sx(word(m.ram+DATA+i)));
    }
    m.r[4]=sx(BASE+RAM-2);m.r[2]=17;
    assert(!jit_run(pc)&&m.r[2]==17&&m.pc==pc);
    assert(!word_pair(m.ram+(pc-BASE),0,1,0x8882ffff));
    assert(!word_pair(m.ram+(pc-BASE),0,2,0x8884ffff));
    puts("A32_WORD_PAIRS_OK");
}
static void memory_runs(void){
    mark_dirty_page(0x30);mark_dirty_page(0x31);
    W pc=BASE+0x5000;
    ww(pc,0xac810000);ww(pc+4,0xac820004);
    ww(pc+8,0x8c830000);ww(pc+12,0x8c850004);ww(pc+16,0x40084800);
    m.r[1]=7;m.r[2]=9;m.r[4]=BASE+DATA;m.count=0;m.event=100;
    W before=fused_checks;
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.r[3]==7&&m.r[5]==9&&fused_checks>=before+2);
    m.r[4]=BASE+DATA+252;W orig=rw(m.r[4]);
    assert(jit_run(pc)&&rw(m.r[4])==7&&rw(m.r[4]+4)==9);
    assert(dirty[DATA/PAGE]==1&&dirty[DATA/PAGE+1]==1);
    m.r[4]=pc-4;orig=rw(pc-4);
    if(fastmem_active){
        assert(jit_run(pc)&&rw(pc-4)==7&&rw(pc)==0xac810000&&m.pc==pc+4);
        ww(pc-4,orig);
    }else{
        assert(!jit_run(pc)&&rw(pc-4)==orig&&rw(pc)==0xac810000&&m.pc==pc);
    }
    m.r[4]=BASE+RAM-4;orig=rw(m.r[4]);
    if(fastmem_active){
        assert(jit_run(pc)&&rw(BASE+RAM-4)==7&&m.pc==pc+4);
        ww(BASE+RAM-4,orig);
    }else{
        assert(!jit_run(pc)&&rw(m.r[4])==orig&&m.pc==pc);
    }
    ArmEntry loads={0};
    assert(compile(&loads,pc+8,NULL)&&loads.n==2);
    ArmCode pair_load=(ArmCode)(jit.code+loads.offset);
    B *mem_arg=fastmem_active?(B*)(uintptr_t)0xA0000000u:m.ram;
    m.r[4]=BASE+DATA+252;
    ww(BASE+DATA+252,91);ww(BASE+DATA+256,17);
    assert((W)pair_load(&m,mem_arg,dirty,BUDGET,&jit_rt)==pc+16&&m.r[3]==91&&m.r[5]==17);
    m.r[4]=BASE+RAM-4;
    assert((W)pair_load(&m,mem_arg,dirty,BUDGET,&jit_rt)==(fastmem_active?pc+12:pc+8));jit_fault_seen=0;
    m.r[4]=BASE+DATA+1;
    if(fastmem_active){
        assert(jit_run(pc)&&m.r[3]==7&&m.r[5]==9);
    }else{
        assert(!jit_run(pc)&&m.pc==pc);
    }
    m.r[4]=0xa4400000;
    assert(!jit_run(pc)&&m.pc==pc);
    // The second load must use the new base after the first load.
    ww(pc,0x8c840000);ww(pc+4,0x8c820004);ww(pc+8,0x40084800);
    m.r[4]=BASE+DATA;ww(BASE+DATA,BASE+DATA+8);ww(BASE+DATA+12,4711);
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.r[2]==4711);
    // Descending, repeated and sparse offsets, including FP and LWU.
    ww(pc,0xac81000c);ww(pc+4,0xac82fffc);ww(pc+8,0xac81000c);
    ww(pc+12,0xc483000c);ww(pc+16,0x9c85fffc);ww(pc+20,0x40084800);
    m.r[4]=BASE+DATA+16;m.r[1]=123;m.r[2]=~(U)0;
    before=fused_checks;
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.f[3]==123&&m.r[5]==0xffffffffu&&(m.wide&(1u<<5))&&fused_checks>=before+3);
    m.r[4]=BASE+DATA;orig=rw(m.r[4]+12);m.r[1]=321;
    assert(jit_run(pc)&&rw(m.r[4]+12)==321&&rw(m.r[4]-4)==0xffffffffu);
    m.r[4]=BASE;orig=rw(BASE+12);
    if(fastmem_active){
        assert(jit_run(pc)&&rw(BASE+12)==321&&m.pc==pc+4);
        ww(BASE+12,orig);
    }else{
        assert(!jit_run(pc)&&rw(BASE+12)==orig&&m.pc==pc);
    }
    assert(elided_stores);
    puts("ARM_RUNS_OK");
}
static void interleaved(void){
    W pc=BASE+0x6400;
    // Two independent streams, with an arithmetic use between the loads.
    ww(pc,0x8c810008);ww(pc+4,0x8ca20000);ww(pc+8,0x24230001);
    ww(pc+12,0x8c860000);ww(pc+16,0x40084800);
    m.r[4]=BASE+DATA;m.r[5]=BASE+DATA+32;
    ww(m.r[4],12);ww(m.r[4]+8,18);ww(m.r[5],32);
    m.count=0;m.event=100;
    W before=fused_checks;
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.r[6]==12&&m.r[3]==19&&m.r[2]==32&&(fastmem_active||fused_checks>before));
    m.r[4]=BASE-4;
    if(fastmem_active)assert(jit_run(pc)&&m.pc==pc+12);
    else assert(!jit_run(pc)&&m.pc==pc);
    // An intervening redefinition ends the proof. Exit with r4 updated.
    ww(pc+8,0x00a02021);m.r[4]=BASE+DATA;
    ww(pc+4,0x24a50000);m.r[5]=sx(0xa4400000);
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.pc==pc+12&&m.r[4]==m.r[5]);
    puts("A32_INTERLEAVED_OK");
}
static void fp_chain(void){
    W pc=BASE+0x6100;
    // Two full blocks, a reused input, and a store that can leave early.
    for(W i=0;i<64;i++)ww(pc+i*4,0x46020000); // add.s f0,f0,f2
    ww(pc+256,0xe4800000);ww(pc+260,0x40084800);
    m.r[4]=BASE+DATA;m.count=0;m.event=100;m.wide=0;sf(0,0);sf(2,0.5f);
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.count==65&&fs(0)==32&&rw(BASE+DATA)==m.f[0]);
    m.event=m.count+MAX_OPS;
    assert(jit_run(pc)&&m.pc==pc+4*MAX_OPS&&fs(0)==32.0f+0.5f*MAX_OPS);
    m.r[4]=0xa4400000;m.event+=100;
    assert(jit_run(pc)&&m.pc==pc+256&&fs(0)==64.0f+0.5f*MAX_OPS);
    puts("A32_FP_CHAIN_OK");
}
static void stage_b_checks(void){
    W pc=BASE+0x6800;
    // f24..f30 single-precision ops, fcsr/hi/lo transfers, no fp_sync barriers.
    ww(pc,0x4481c000);    // mtc1 r1,f24
    ww(pc+4,0x4482d000);  // mtc1 r2,f26
    ww(pc+8,0x461ac700);  // add.s f28,f24,f26
    ww(pc+12,0x4600e787); // neg.s f30,f28
    ww(pc+16,0x4600f785); // abs.s f30,f30
    ww(pc+20,0x4600f604); // sqrt.s f24,f30
    ww(pc+24,0x4618c032); // c.eq.s f24,f24
    ww(pc+28,0x4403c000); // mfc1 r3,f24
    ww(pc+32,0x4445f800); // cfc1 r5,f31
    ww(pc+36,0x44c0f800); // ctc1 r0,f31
    ww(pc+40,0x00200011); // mthi r1
    ww(pc+44,0x00400013); // mtlo r2
    ww(pc+48,0x00003010); // mfhi r6
    ww(pc+52,0x00003812); // mflo r7
    ww(pc+56,0x40084800); // mfc0
    sf(0,5.0f);sf(1,4.0f);
    m.r[1]=m.f[0];m.r[2]=m.f[1];m.fcsr=0;m.count=0;m.event=100;
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&fs(24)==3.0f&&fs(26)==4.0f&&fs(28)==9.0f&&fs(30)==9.0f);
    assert(m.r[3]==m.f[24]&&m.r[5]==(1u<<23)&&m.fcsr==0&&m.r[6]==m.r[1]&&m.r[7]==m.r[2]);
    // Double precision trunc.w.d edge cases.
    double dc[]={-2147483648.0,-2147483649.0,2147483647.0,2147483648.0,0.0/0.0};
    I de[]={INT32_MIN,0x7fffffff,INT32_MAX,0x7fffffff,0x7fffffff};
    W dpc=BASE+0x6900;
    ww(dpc,0x4620110d);ww(dpc+4,0x40084800); // trunc.w.d f4,f2
    for(W c=0;c<5;c++){
        U bits;memcpy(&bits,&dc[c],8);
        m.f[2]=(W)bits;m.f[3]=(W)(bits>>32);m.f[4]=0;
        if(!c)for(W i=1;i<HEAT;i++)assert(!jit_run(dpc));
        assert(jit_run(dpc)&&(I)m.f[4]==de[c]);
    }
    // Non-NOP forward guards (bgez, bgtz, bc1t) execute delay slot on both outcomes.
    W gpc=BASE+0x6a00;
    ww(gpc,0x04210004);    // bgez r1,+4 -> gpc+20
    ww(gpc+4,0x2484000a);  // addiu r4,r4,10
    ww(gpc+8,0x45010002);  // bc1t +2 -> gpc+20
    ww(gpc+12,0x24a50014); // addiu r5,r5,20
    ww(gpc+16,0x24c6001e); // addiu r6,r6,30
    ww(gpc+20,0x40084800);
    m.r[1]=(S)-1;m.r[4]=1;m.r[5]=2;m.r[6]=3;m.fcsr=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(gpc));
    assert(jit_run(gpc)&&m.pc==gpc+20&&m.r[4]==11&&m.r[5]==22&&m.r[6]==33);
    m.r[1]=5;m.r[4]=1;m.r[5]=2;m.r[6]=3;
    assert(jit_run(gpc)&&m.pc==gpc+20&&m.r[4]==11&&m.r[5]==2&&m.r[6]==3);
    m.r[1]=(S)-1;m.r[4]=1;m.r[5]=2;m.r[6]=3;m.fcsr=1u<<23;
    assert(jit_run(gpc)&&m.pc==gpc+20&&m.r[4]==11&&m.r[5]==22&&m.r[6]==3);
    puts("A32_STAGE_B_OK");
}
static void stage_c_checks(void){
    // 1. Cross-page JIT store trap & zero-overhead XEdge invalidation.
    W tpc=BASE+0x7000,target=BASE+0x8000,spc=BASE+0x9000;
    ww(tpc,0x100003ff);ww(tpc+4,0);
    ww(target,0x24210005);ww(target+4,0x40084800);
    ww(spc,0xac820000);ww(spc+4,0x40084800);
    m.r[1]=0;m.r[2]=0x24210009;m.r[4]=target;m.count=0;m.event=200;
    for(W i=1;i<HEAT;i++)assert(!jit_run(tpc));
    assert(jit_run(tpc)&&m.r[1]==5&&m.pc==target+4);
    for(W i=1;i<HEAT;i++)assert(!jit_run(spc));
    assert(!jit_run(spc)&&m.pc==spc&&rw(target)==0x24210005);
    ww(target,0x24210009);
    assert(jit_code_dirty==1);
    assert(jit_run(tpc)&&jit_code_dirty==0&&m.pc==target&&m.r[1]==5);
    // 2. Direct CPSR conditional branches (flag-preserving & flag-clobbering slot).
    W cpc=BASE+0xa020,taken=BASE+0xa000;
    ww(taken,0x24040002);ww(taken+4,0x40084800);
    ww(cpc,0x1022fff7);ww(cpc+4,0x00221821);
    ww(cpc+8,0x24040001);ww(cpc+12,0x40084800);
    m.r[1]=3;m.r[2]=3;m.r[3]=0;m.r[4]=0;m.count=0;m.event=200;
    for(W i=1;i<HEAT;i++)assert(!jit_run(cpc));
    assert(jit_run(cpc)&&m.r[3]==6&&m.r[4]==2&&m.pc==taken+4);
    m.r[1]=3;m.r[2]=4;m.r[3]=0;m.r[4]=0;
    assert(jit_run(cpc)&&m.r[3]==7&&m.r[4]==1&&m.pc==cpc+12);
    ww(cpc+4,0x0022182a); // slt r3,r1,r2
    m.r[1]=3;m.r[2]=4;m.r[3]=0;m.r[4]=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(cpc));
    assert(jit_run(cpc)&&m.r[3]==1&&m.r[4]==1&&m.pc==cpc+12);
    m.r[1]=4;m.r[2]=4;m.r[3]=9;m.r[4]=0;
    assert(jit_run(cpc)&&m.r[3]==0&&m.r[4]==2&&m.pc==taken+4);
    // 3. Branch-likely dual-path linking (taken runs slot, not-taken annuls slot).
    W lpc=BASE+0xb000;
    ww(lpc,0x54220003);ww(lpc+4,0x24630064);
    ww(lpc+8,0x2404000a);ww(lpc+12,0x40084800);
    ww(lpc+16,0x24040014);ww(lpc+20,0x40084800);
    m.r[1]=1;m.r[2]=2;m.r[3]=0;m.r[4]=0;m.count=0;m.event=200;
    for(W i=1;i<HEAT;i++)assert(!jit_run(lpc));
    for(W i=1;i<HEAT;i++)assert(!jit_run(lpc+8));
    assert(jit_run(lpc+8)&&m.r[4]==10);
    m.count=0;m.r[1]=1;m.r[2]=2;m.r[3]=0;m.r[4]=0;
    assert(jit_run(lpc)&&m.count==3&&m.r[3]==100&&m.r[4]==20&&m.pc==lpc+20);
    m.count=0;m.r[1]=2;m.r[2]=2;m.r[3]=7;m.r[4]=0;
    assert(jit_run(lpc)&&m.count==2&&m.r[3]==7&&m.r[4]==10&&m.pc==lpc+12);
    // 4. Shared dispatch_indirect trampoline (jal -> jr r31 + budget<50 + CU1 check).
    W fpc=BASE+0xc000,ipc=BASE+0xc100;
    ww(fpc,0x03e00008);ww(fpc+4,0x24420007);
    ww(ipc,0x0c000000|((fpc-BASE)>>2));ww(ipc+4,0);
    ww(ipc+8,0x24420001);ww(ipc+12,0x40084800);
    m.count=0;m.event=200;m.r[2]=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(ipc+8));
    assert(jit_run(ipc+8));
    for(W i=1;i<HEAT;i++)assert(!jit_run(ipc));
    m.r[2]=0;m.count=0;m.event=100;
    assert(jit_run(ipc)&&m.pc==ipc+12&&m.r[2]==8&&m.count==5);
    m.r[2]=0;m.count=0;m.event=10;
    assert(jit_run(ipc)&&m.pc==ipc+8&&m.r[2]==7&&m.count==4);
    ww(ipc+8,0x46020800);ww(ipc+12,0x40084800); // FP target after jr r31
    m.cp[12]=1u<<29;m.event=200;
    for(W i=1;i<HEAT;i++)assert(!jit_run(ipc+8));
    assert(jit_run(ipc+8));
    for(W i=1;i<HEAT;i++)assert(!jit_run(ipc));
    m.cp[12]=0;m.count=0;m.event=100;m.r[2]=0;
    assert(jit_run(ipc)&&m.pc==ipc+8&&m.r[2]==7);
    m.cp[12]=1u<<29;
    assert(jit_run(ipc)&&m.pc==ipc+12&&m.r[2]==14);
    puts("A32_STAGE_C_OK");
}
static void psp_breakthrough_checks(void){
    // 1. KSEG0/KSEG1 fastmem coherence + SMC OS page trap.
    W mpc=BASE+0xd000;
    ww(mpc,0xac810000);   // sw r1,0(r4)
    ww(mpc+4,0x8ca20000); // lw r2,0(r5)
    ww(mpc+8,0x40084800); // mfc0
    m.r[1]=0x12345678;m.r[2]=0;m.r[4]=0xa0000000+DATA+32;m.r[5]=BASE+DATA+32;
    m.count=0;m.event=200;m.wide=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(mpc));
    assert(jit_run(mpc)&&m.r[2]==0x12345678&&rw(BASE+DATA+32)==0x12345678);
    W before_traps=jit.fault_traps;
    // Trap inside a store when pointing at compiled OS page.
    m.r[4]=mpc;m.r[1]=0xdeadbeef;
    assert(!jit_run(mpc)&&m.pc==mpc&&rw(mpc)==0xac810000);
    if(fastmem_active)assert(jit.fault_traps==before_traps+1);
    // 2. Fastmem delay-slot CPSR: normal taken/not-taken AND SIGSEGV in delay slot.
    W bpc=BASE+0xd200,btgt=BASE+0xd240;
    ww(bpc,0x1485000f);   // bne r4,r5,btgt
    ww(bpc+4,0xa201ffff); // sb r1,-1(r16)
    ww(bpc+8,0x24020001); // addiu r2,r0,1
    ww(bpc+12,0x40084800);
    ww(btgt,0x24020002);  // addiu r2,r0,2
    ww(btgt+4,0x40084800);
    m.r[1]=0x5a;m.r[16]=BASE+DATA+65;m.r[4]=1;m.r[5]=2;m.r[2]=0;m.delay=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(bpc));
    assert(jit_run(bpc)&&m.pc==btgt+4&&m.r[2]==2&&rb(BASE+DATA+64)==0x5a);
    m.r[1]=0x7c;m.r[4]=3;m.r[5]=3;m.r[2]=0;m.delay=0;
    assert(jit_run(bpc)&&m.pc==bpc+12&&m.r[2]==1&&rb(BASE+DATA+64)==0x7c);
    // Fault in delay slot (taken & not-taken CPSR preservation across SIGSEGV):
    m.r[16]=0xa4400000+1;m.r[4]=1;m.r[5]=2;m.delay=0;
    assert(jit_run(bpc)&&m.pc==bpc+4&&m.delay==btgt);
    m.r[16]=0xa4400000+1;m.r[4]=2;m.r[5]=2;m.delay=0;
    assert(jit_run(bpc)&&m.pc==bpc+4&&m.delay==bpc+8);
    m.delay=0;
    // 3. Hot-MMIO auto-promotion stops trapping after threshold.
    W hpc=BASE+0xd300;
    ww(hpc,0x8c820000);ww(hpc+4,0x40084800); // lw r2,0(r4); mfc0
    m.r[4]=0xa4400000;
    for(W i=1;i<HEAT;i++)assert(!jit_run(hpc));
    for(W i=0;i<12;i++)assert(!jit_run(hpc)&&m.pc==hpc);
    W traps_after_promo=jit.fault_traps;
    for(W i=0;i<12;i++)assert(!jit_run(hpc)&&m.pc==hpc);
    assert(jit.fault_traps==traps_after_promo);
    // 4. Yaz0-style s32 self-loop (lbu/addiu/addiu/bne/sb) with zero backedge spills.
    W lpc=BASE+0xd400;
    ww(lpc,0x908c0000);   // lbu t4,0(a0)
    ww(lpc+4,0x24840001); // addiu a0,a0,1
    ww(lpc+8,0x26100001); // addiu s0,s0,1
    ww(lpc+12,0x1483fffc);// bne a0,v1,lpc
    ww(lpc+16,0xa20cffff);// sb t4,-1(s0)
    ww(lpc+20,0x40084800);// mfc0
    for(W i=0;i<16;i++){ww(BASE+DATA+i*4,(0x10+i*4)*0x01010101u);m.ram[DATA+128+i]=0;}
    m.r[4]=sx(BASE+DATA);m.r[3]=sx(BASE+DATA+16);m.r[16]=sx(BASE+DATA+128);
    m.count=0;m.event=500;m.wide=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(lpc));
    assert(jit_run(lpc)&&m.pc==lpc+20&&m.count==80);
    assert(!memcmp(m.ram+DATA,m.ram+DATA+128,16));
    // Non-s32 m.wide skips s32 JIT cleanly.
    m.r[5]=0x1234000080001000ULL;m.wide=1u<<5;
    W w0=jit.wide_skips;
    assert(!jit_run(lpc)&&jit.wide_skips==w0+1);
    m.r[5]=sx(0x80001000);
    assert(jit_run(lpc));
    assert(jit.wide_skips==w0+1&&m.wide==0);
    // Wide ld/lwu inside a non-s32 block must set m.wide so later s32 blocks preserve upper half.
    W wpc=BASE+0xd100;
    ww(wpc,0xdc860000);   // ld r6,0(r4)
    ww(wpc+4,0x9c870000); // lwu r7,0(r4)
    ww(wpc+8,0x40084800); // mfc0
    wd(BASE+DATA+192,0xccccccccccccccccULL);
    m.r[4]=sx(BASE+DATA+192);m.r[6]=0;m.r[7]=0;m.wide=0;m.count=0;m.event=200;
    for(W i=1;i<HEAT;i++)assert(!jit_run(wpc));
    assert(jit_run(wpc)&&m.r[6]==0xccccccccccccccccULL&&m.r[7]==0x00000000ccccccccULL);
    assert((m.wide&(1u<<6))&&(m.wide&(1u<<7)));
    w0=jit.wide_skips;
    assert(!jit_run(lpc)&&jit.wide_skips==w0+1);
    jit_sync_s32();
    assert(m.r[6]==0xccccccccccccccccULL&&m.r[7]==0x00000000ccccccccULL);
    m.r[6]=m.r[7]=0;m.wide=0;
    // 5. DIV, DIVU and CVT.W.S (including fcsr rounding guard).
    W xpc=BASE+0xd500;
    ww(xpc,0x0085001a);   // div a0,a1
    ww(xpc+4,0x00001012); // mflo v0
    ww(xpc+8,0x00001810); // mfhi v1
    ww(xpc+12,0x00c7001b);// divu a2,a3
    ww(xpc+16,0x00004012);// mflo t0
    ww(xpc+20,0x00004810);// mfhi t1
    ww(xpc+24,0x460008a4);// cvt.w.s f2,f1
    ww(xpc+28,0x40084800);// mfc0
    m.r[4]=(S)(I)0x80000000;m.r[5]=(S)-1;m.r[6]=100;m.r[7]=0;
    sf(1,2.5f);m.fcsr=0;m.count=0;m.event=200;m.wide=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(xpc));
    assert(jit_run(xpc)&&m.r[2]==sx(0x80000000u)&&m.r[3]==0&&m.r[8]==~(U)0&&m.r[9]==100&&(I)m.f[2]==2);
    m.r[4]=(S)-23;m.r[5]=5;m.r[6]=23;m.r[7]=5;sf(1,-1.5f);
    assert(jit_run(xpc)&&(I)m.r[2]==-4&&(I)m.r[3]==-3&&m.r[8]==4&&m.r[9]==3&&(I)m.f[2]==-2);
    m.fcsr=1;
    assert(jit_run(xpc)&&m.pc==xpc+24);
    m.fcsr=0;
    // 6. Static MMIO filter: lui + lw must never trigger fastmem SIGSEGV.
    W spc=BASE+0xd600;
    ww(spc,0x3c08a440);   // lui t0,0xa440
    ww(spc+4,0x8d020000); // lw v0,0(t0)
    ww(spc+8,0x40084800); // mfc0
    W tr0=jit.fault_traps;
    m.count=0;m.event=200;m.wide=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(spc));
    assert(jit_run(spc)&&m.pc==spc+4&&jit.fault_traps==tr0);
    // 7. Unlinked cross-page XEdge stays in ARM via icache instead of C exit.
    W xapage=BASE+0xd700,xbpage=BASE+0xd800;
    ww(xapage,0x08000000|((xbpage-BASE)>>2)); // j xbpage
    ww(xapage+4,0x24020007);                   // addiu v0,r0,7
    ww(xbpage,0x24420003);                     // addiu v0,v0,3
    ww(xbpage+4,0x40084800);                   // mfc0
    m.count=0;m.event=200;m.wide=0;m.r[2]=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(xapage));
    assert(jit_run(xapage)&&m.pc==xbpage+4&&m.r[2]==10);
    invalidate_slow_page((xbpage-BASE)/PAGE);
    for(W i=1;i<HEAT;i++)assert(!jit_run(xbpage));
    assert(jit_run(xbpage));
    m.r[2]=0;m.count=0;m.event=200;
    W cr0=jit.crossings;
    assert(jit_run(xapage)&&m.pc==xbpage+4&&m.r[2]==10&&jit.crossings==cr0);
    // 8. Lazy jit_sync_s32 defers 64-bit sign extension until non-s32 exit.
    W lspc=BASE+0xd900;
    ww(lspc,0x2401ffff);   // addiu r1,r0,-1
    ww(lspc+4,0x40084800); // mfc0
    m.r[1]=0;m.count=0;m.event=200;m.wide=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(lspc));
    m.r[1]=0;jit_s32_dirty=0;
    assert(jit_run_inner(lspc)&&m.pc==lspc+4&&(W)m.r[1]==0xffffffffu&&jit_s32_dirty==1);
    jit_decoder_inputs(0x40084800); // Count reads do not inspect GPRs
    assert(jit_s32_dirty);
    m.r[2]=0xffffffffu;
    jit_decoder_inputs(0x10220001); // beq r1,r2
    assert(jit_s32_dirty&&m.r[1]==~0ull&&m.r[2]==~0ull);
    m.r[3]=0x80000000u;
    jit_decoder_inputs(0xdc830000); // ld r3,0(r4) may produce a wide result
    assert(m.r[3]==sx(0x80000000u));
    assert(jit_s32_dirty==0&&m.r[1]==0xffffffffffffffffULL);
    // 9. Targeted jit_decoder_inputs keeps s32 dirty for non-widening ops.
    m.r[1]=0x80000001u;m.r[2]=0x80000002u;m.r[3]=0x80000003u;m.r[4]=0x80000004u;
    m.wide=0;jit_s32_dirty=1;
    jit_decoder_inputs(0x00220018); // mult r1,r2
    assert(jit_s32_dirty&&m.r[1]==0x80000001u);
    jit_decoder_inputs(0x00002810); // mfhi r5 (m.wide&1 == 0)
    assert(jit_s32_dirty);
    jit_decoder_inputs(0x00222825); // or r5,r1,r2
    assert(jit_s32_dirty&&m.r[1]==sx(0x80000001u)&&m.r[2]==sx(0x80000002u)&&m.r[3]==0x80000003u);
    jit_decoder_inputs(0x346500ff); // ori r5,r3,0xff
    assert(jit_s32_dirty&&m.r[3]==sx(0x80000003u)&&m.r[4]==0x80000004u);
    jit_decoder_inputs(0xfca40000); // sd r4,0(r5)
    assert(jit_s32_dirty&&m.r[4]==sx(0x80000004u));
    jit_decoder_inputs(0x44050800); // mfc1 r5,f1
    assert(jit_s32_dirty);
    jit_decoder_inputs(0x44250800); // dmfc1 r5,f1 must full sync
    assert(!jit_s32_dirty);
    // 10. ArmEntry.kind caches negative non-matrix/non-stream & uncompilable PC, resets on SMC.
    W kpc=BASE+0xda00;
    ww(kpc,0x0000000c); // syscall (uncompilable, not matrix/stream)
    m.count=0;m.event=200;
    for(W i=0;i<HEAT;i++)assert(!jit_run_inner(kpc));
    ArmPage *kp=page_for((kpc-BASE)/PAGE);
    ArmEntry *ke=slot_at(kp,kpc);
    assert(ke->kind==2);
    ww(kpc,0x24020037);ww(kpc+4,0x40084800); // overwrite with addiu v0,r0,55; mfc0
    assert(!jit_run_inner(kpc)); // invalidates page & resets kind
    kp=page_for((kpc-BASE)/PAGE);ke=slot_at(kp,kpc);
    assert(ke->kind==1);
    for(W i=2;i<HEAT;i++)assert(!jit_run_inner(kpc));
    assert(jit_run(kpc)&&m.r[2]==55);
    // 11. Reverse-index cross-page invalidation + overflow fallback.
    W rxa=BASE+0xdb00,rxb=BASE+0xdc00;
    ww(rxa,0x08000000|((rxb-BASE)>>2));
    ww(rxa+4,0x2402000b);
    ww(rxb,0x24420005);
    ww(rxb+4,0x40084800);
    m.count=0;m.event=200;m.r[2]=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(rxa));
    assert(jit_run(rxa)&&m.pc==rxb+4&&m.r[2]==16);
    ww(rxb,0x24420009); // triggers changed_pages reverse index
    assert(jit_code_dirty&&changed_n>0);
    jit_sync_invalidations();
    assert(!jit_code_dirty&&!changed_n);
    for(W i=1;i<HEAT;i++)assert(!jit_run(rxb));
    assert(jit_run(rxb));
    m.r[2]=0;m.count=0;m.event=200;
    assert(jit_run(rxa)&&m.pc==rxb+4&&m.r[2]==20);
    ww(rxb,0x2442000c); // test changed_overflow fallback
    changed_overflow=1;
    jit_sync_invalidations();
    assert(!changed_overflow&&!changed_n&&!jit_code_dirty);
    for(W i=1;i<HEAT;i++)assert(!jit_run(rxb));
    assert(jit_run(rxb));
    m.r[2]=0;m.count=0;m.event=200;
    assert(jit_run(rxa)&&m.pc==rxb+4&&m.r[2]==23);
    // 12. Page-boundary branch at offset 0xfc + delay slot on next page with SMC guard.
    W bfc=BASE+0xddfc,slotp=BASE+0xde00;
    ww(bfc,0x03e00008);   // jr ra
    ww(slotp,0x24420011); // addiu v0,v0,17
    m.r[31]=sx(BASE+0xdf00);m.r[2]=5;m.count=0;m.event=200;m.wide=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(bfc));
    assert(jit_run(bfc)&&m.pc==BASE+0xdf00&&m.r[2]==22);
    ww(slotp,0x24420022); // modify delay slot on next page -> SMC guard must exit
    m.r[2]=5;m.count=0;m.event=200;
    assert(!jit_run(bfc)&&m.pc==bfc&&m.r[2]==5);
    // 13. Odd-aligned dirty buffer (dirty low byte == 1 for strb r2,[r2,...]).
    assert(((uintptr_t)dirty&0xffu)==1u);
    // 14. CU1==0 non-FP block linking to FP block exits before FP block.
    W nf_pc=BASE+0xe000,fp_pc=BASE+0xe040;
    ww(nf_pc,0x08000000|((fp_pc-BASE)>>2)); // j fp_pc
    ww(nf_pc+4,0x2402000d);                  // addiu v0,r0,13
    ww(fp_pc,0x46020800);                    // add.s f0,f1,f2
    ww(fp_pc+4,0x40084800);                  // mfc0
    sf(0,0.0f);sf(1,2.0f);sf(2,1.5f);
    m.cp[12]=1u<<29;m.r[2]=0;m.count=0;m.event=200;m.wide=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(nf_pc));
    assert(jit_run(nf_pc)&&m.pc==fp_pc+4&&m.r[2]==13&&fs(0)==3.5f);
    sf(0,0.0f);m.cp[12]=0;m.r[2]=0;m.count=0;m.event=200;
    assert(jit_run(nf_pc)&&m.pc==fp_pc&&m.r[2]==13&&fs(0)==0.0f);
    // 15. Inline MTC0 EPC and guarded MTC0 Status.
    W c0_pc=BASE+0xe100;
    ww(c0_pc,0x40847000);   // mtc0 a0,epc
    ww(c0_pc+4,0x40807000); // mtc0 zero,epc
    ww(c0_pc+8,0x40857000); // mtc0 a1,epc
    ww(c0_pc+12,0x40866000);// mtc0 a2,status
    ww(c0_pc+16,0x40084800);// mfc0
    m.cp[12]=1u<<29;m.cp[13]=0;m.cp[14]=0;
    m.r[4]=sx(0x80012340u);m.r[5]=sx(0x80056780u);m.r[6]=1u<<29;
    m.count=0;m.event=200;m.wide=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(c0_pc));
    assert(jit_run(c0_pc)&&m.pc==c0_pc+16&&m.cp[14]==0x80056780u&&m.cp[12]==(1u<<29));
    // IE=1, Cause=0 -> stays in JIT and writes Status.
    m.cp[12]=1u<<29;m.cp[13]=0;m.r[6]=(1u<<29)|0x0401u;m.count=0;m.event=200;
    assert(jit_run(c0_pc)&&m.pc==c0_pc+16&&m.cp[12]==((1u<<29)|0x0401u));
    // IE=1, matching Cause bit -> side-exits at MTC0 Status before writing.
    m.cp[12]=1u<<29;m.cp[13]=0x0400u;m.r[6]=(1u<<29)|0x0401u;m.count=0;m.event=200;
    assert(jit_run(c0_pc)&&m.pc==c0_pc+12&&m.cp[12]==(1u<<29));
    // CU1=0 in non-FP block -> stays in JIT and writes Status.
    m.cp[12]=1u<<29;m.cp[13]=0;m.r[6]=0x0401u;m.count=0;m.event=200;
    assert(jit_run(c0_pc)&&m.pc==c0_pc+16&&m.cp[12]==0x0401u);
    // CU1=0 in FP block -> side-exits at MTC0 Status before writing.
    W c0_fp=BASE+0xe180;
    ww(c0_fp,0x40866000);   // mtc0 a2,status
    ww(c0_fp+4,0x46020800); // add.s f0,f1,f2
    ww(c0_fp+8,0x40084800); // mfc0
    m.cp[12]=1u<<29;m.cp[13]=0;m.r[6]=1u<<29;m.count=0;m.event=200;m.wide=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(c0_fp));
    assert(jit_run(c0_fp)&&m.pc==c0_fp+8&&m.cp[12]==(1u<<29));
    m.cp[12]=1u<<29;m.cp[13]=0;m.r[6]=0x0401u;m.count=0;m.event=200;
    assert(!jit_run(c0_fp)&&m.pc==c0_fp&&m.cp[12]==(1u<<29));
    // 16. Fused SWL/SWR pair across alignments and page boundary.
    W sw_pc=BASE+0xe200;
    ww(sw_pc,0xaa050000);   // swl a1,0(s0)
    ww(sw_pc+4,0xba050003); // swr a1,3(s0)
    ww(sw_pc+8,0x40084800); // mfc0
    m.cp[12]=1u<<29;m.r[5]=sx(0x11223344u);
    for(W i=1;i<HEAT;i++){m.r[16]=sx(BASE+DATA);m.count=0;m.event=200;m.wide=0;assert(!jit_run(sw_pc));}
    for(W off=0;off<4;off++){
        memset(m.ram+DATA,0xaa,8);dirty[DATA/PAGE]=0;
        m.r[16]=sx(BASE+DATA+off);m.count=0;m.event=200;m.wide=0;
        assert(jit_run(sw_pc)&&m.pc==sw_pc+8&&dirty[DATA/PAGE]==1);
        assert(m.ram[DATA+off]==0x11&&m.ram[DATA+off+1]==0x22&&m.ram[DATA+off+2]==0x33&&m.ram[DATA+off+3]==0x44);
    }
    memset(m.ram+DATA+0xfc,0x55,8);dirty[DATA/PAGE]=0;dirty[DATA/PAGE+1]=0;
    m.r[16]=sx(BASE+DATA+0xfe);m.count=0;m.event=200;m.wide=0;
    assert(jit_run(sw_pc)&&m.pc==sw_pc+8&&dirty[DATA/PAGE]==1&&dirty[DATA/PAGE+1]==1);
    assert(m.ram[DATA+0xfe]==0x11&&m.ram[DATA+0xff]==0x22&&m.ram[DATA+0x100]==0x33&&m.ram[DATA+0x101]==0x44);
    // 17. Expanded can_fuse_guard (BLEZ, BGTZ, BLTZ, BGEZ, BC1F).
    static const W g_ops[5]={0x18800002,0x1c800002,0x04800002,0x04810002,0x45000002};
    static const I g_vals[5][2]={{0,1},{1,0},{-1,0},{0,-1},{0,1}};
    for(W gi=0;gi<5;gi++){
        W gpc=BASE+0xe300+gi*0x100;
        ww(gpc,g_ops[gi]);
        ww(gpc+4,0);
        ww(gpc+8,0x24020001);   // fallthrough: v0=1
        ww(gpc+12,0x40084800);  // mfc0
        m.cp[12]=1u<<29;m.r[4]=sx((W)g_vals[gi][0]);m.fcsr=0;m.r[2]=0;m.count=0;m.event=200;m.wide=0;
        for(W i=1;i<HEAT;i++)assert(!jit_run(gpc));
        assert(jit_run(gpc)&&m.pc==gpc+12&&m.r[2]==0); // taken
        m.r[4]=sx((W)g_vals[gi][1]);m.fcsr=(gi==4)?(1u<<23):0;m.r[2]=0;m.count=0;m.event=200;
        assert(jit_run(gpc)&&m.pc==gpc+12&&m.r[2]==1); // not taken
    }
    // 18. Non-FP prefix must not fuse a guard into fallthrough FP ops.
    W np_pc=BASE+0xe800;
    ww(np_pc,0x24420005);    // addiu v0,v0,5
    ww(np_pc+4,0x10800002);  // beq a0,zero,np_pc+16
    ww(np_pc+8,0);           // nop
    ww(np_pc+12,0x46020800); // add.s f0,f1,f2
    ww(np_pc+16,0x40084800); // mfc0
    sf(0,0.0f);sf(1,2.0f);sf(2,1.5f);
    m.cp[12]=1u<<29;m.r[2]=0;m.r[4]=0;m.count=0;m.event=200;m.wide=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(np_pc));
    assert(jit_run(np_pc)&&m.pc==np_pc+16&&m.r[2]==5);
    m.cp[12]=0;m.r[2]=0;m.r[4]=0;m.count=0;m.event=200;
    assert(jit_run(np_pc)&&m.pc==np_pc+16&&m.r[2]==5&&fs(0)==0.0f);
    puts("PSP_BREAKTHROUGH_OK");
}
static void wave1_60tick_checks(void){
    jit_clear();
    m.cp[12]=1u<<29;m.wide=0;
    /* cvt.w.s across all 4 IEEE-754 rounding modes including edge cases. */
    static const W inputs[]={0x3fc00000u,0x40200000u,0xbfc00000u,0xc0200000u,
                             0x3f99999au,0xbf99999au,0xcf000000u,0x4f000000u,0x7fc00000u,0x00000000u};
    W pc=BASE+0xf000;
    ww(pc,0x460020a4); // cvt.w.s f2,f4
    ww(pc+4,0x40084800); // mfc0 (exit)
    for(W mode=0;mode<4;mode++){
        for(unsigned i=0;i<sizeof inputs/sizeof inputs[0];i++){
            m.f[4]=inputs[i];m.f[2]=0xdeadbeefu;m.fcsr=mode;m.count=0;m.event=200;m.delay=0;
            step(pc,0x460020a4);
            W exp=m.f[2];
            m.f[4]=inputs[i];m.f[2]=0xdeadbeefu;m.fcsr=mode;m.count=0;m.event=200;m.delay=0;
            for(W h=1;h<HEAT&&(mode==0&&i==0);h++)assert(!jit_run(pc));
            assert(jit_run(pc)&&m.f[2]==exp&&m.pc==pc+4);
        }
    }
    /* Double unary ops: sqrt.d, abs.d, mov.d, neg.d. */
    static const W dops[]={0x46202084,0x46202085,0x46202086,0x46202087};
    W dpc=BASE+0xf100;
    for(unsigned k=0;k<4;k++)ww(dpc+k*4,dops[k]);
    ww(dpc+16,0x40084800);
    sd(4,-2.25);sd(2,0.0);m.count=0;m.event=200;m.delay=0;
    for(unsigned k=0;k<4;k++)step(dpc+k*4,dops[k]);
    U exp_d=pair(2);
    sd(4,-2.25);sd(2,0.0);m.count=0;m.event=200;m.delay=0;
    for(W h=1;h<HEAT;h++)assert(!jit_run(dpc));
    assert(jit_run(dpc)&&pair(2)==exp_d&&m.pc==dpc+16);
    /* Direct j target; nop compilation (UN64 hook pattern). */
    W jpc=BASE+0xf200,jtgt=BASE+0xf300;
    ww(jpc,0x08000000u|((jtgt&0x0fffffffu)>>2));ww(jpc+4,0);
    ww(jtgt,0x24420007);ww(jtgt+4,0x40084800);
    m.r[2]=10;m.count=0;m.event=200;m.delay=0;
    for(W h=1;h<HEAT;h++)assert(!jit_run(jpc));
    assert(jit_run(jpc)&&m.r[2]==17&&m.pc==jtgt+4);
    /* MI_INTR_MASK fast read/write (slow_pc path). */
    W mpc=BASE+0xf400;
    ww(mpc,0x8c82000c);   // lw v0,12(a0)
    ww(mpc+4,0xac83000c); // sw v1,12(a0)
    ww(mpc+8,0x40084800); // mfc0
    mark_slow_pc(mpc);mark_slow_pc(mpc+4);
    m.io[3][2]=0;m.io[3][3]=0x15;m.r[4]=sx(0xa4300000u);m.r[3]=0x01;m.r[2]=0;
    m.cp[12]=1u<<29;m.cp[13]=0;m.count=0;m.event=200;m.delay=0;
    for(W h=1;h<HEAT;h++)assert(!jit_run(mpc));
    assert(jit_run(mpc)&&m.r[2]==0x15&&m.io[3][3]==0x14&&m.pc==mpc+8);
    /* MI_INTR_MASK write enabling a pending IRQ must exit to 0x80000180 with EPC=mpc+8. */
    m.io[3][2]=8;m.io[3][3]=0;m.r[3]=0x80;m.cp[12]=0x0000ff01u;m.cp[13]=0;
    m.count=0;m.event=200;m.delay=0;
    assert(jit_run(mpc)&&m.pc==BASE+0x180&&m.cp[14]==mpc+8&&(m.cp[12]&2));
    puts("WAVE1_60TICK_OK");
    /* Wave 2: SP_STATUS read, osGetCount (mfc0 Count; jr ra; nop), ERET (normal + pending IRQ + IE=0). */
    W spc=BASE+0xf500;
    ww(spc,0x8c820010);   // lw v0,16(a0)
    ww(spc+4,0x40084800); // mfc0 t0,Count (boundary)
    mark_slow_pc(spc);
    m.io[0][4]=0x241;m.r[4]=sx(0xa4040000u);m.r[2]=0;
    m.cp[12]=1u<<29;m.count=10;m.event=200;m.delay=0;
    for(W h=1;h<HEAT;h++)assert(!jit_run(spc));
    assert(jit_run(spc)&&m.r[2]==0x241&&m.pc==spc+4);
    W cpc=BASE+0xf580,cret=BASE+0xf780;
    ww(cpc,0x40034800);   // mfc0 v1,Count
    ww(cpc+4,0x03e00008); // jr ra
    ww(cpc+8,0);          // nop
    m.cp[9]=1000;m.r[3]=0;m.r[31]=cret;m.count=10;m.event=200;m.delay=0;
    for(W h=1;h<HEAT;h++)assert(!jit_run(cpc));
    assert(jit_run(cpc)&&m.r[3]==1011&&m.pc==cret);
    W epc_blk=BASE+0xf600,eret_tgt=BASE+0xf700;
    ww(epc_blk,0x42000018u); // eret
    m.cp[14]=eret_tgt;m.cp[12]=0x0000ff03u;m.cp[13]=0;m.count=0;m.event=200;m.delay=0;
    for(W h=1;h<HEAT;h++)assert(!jit_run(epc_blk));
    assert(jit_run(epc_blk)&&m.pc==eret_tgt&&!(m.cp[12]&2));
    m.cp[14]=eret_tgt;m.cp[12]=0x0000ff03u;m.cp[13]=0x0400u;m.count=0;m.event=200;m.delay=0;
    assert(jit_run(epc_blk)&&m.pc==BASE+0x180&&m.cp[14]==eret_tgt&&(m.cp[12]&2));
    m.cp[14]=eret_tgt;m.cp[12]=0x0000ff02u;m.cp[13]=0x0400u;m.count=0;m.event=200;m.delay=0;
    assert(jit_run(epc_blk)&&m.pc==eret_tgt&&!(m.cp[12]&2));
    puts("WAVE2_60TICK_OK");
    /* Wave 3: lwc1;swc1 direct copy peephole + 8-byte fastmem (ldc1/sdc1/ld/sd). */
    W w3=BASE+0xf800,src_a=BASE+0x12000,dst_a=BASE+0x12100;
    ww(src_a,0x3f800000u);ww(src_a+4,0x40200000u);ww(src_a+8,0x40400000u);ww(src_a+12,0x40800000u);
    ww(dst_a,0);ww(dst_a+4,0);ww(dst_a+8,0);ww(dst_a+12,0);
    ww(w3,0xc4840000u);    // lwc1 f4,0(a0)
    ww(w3+4,0xe4a40000u);  // swc1 f4,0(a1)
    ww(w3+8,0xd4860008u);  // ldc1 f6,8(a0)
    ww(w3+12,0xf4a60008u); // sdc1 f6,8(a1)
    ww(w3+16,0x40084800u); // mfc0 t0,Count
    m.r[4]=sx(src_a);m.r[5]=sx(dst_a);m.f[4]=0;m.f[6]=0;m.f[7]=0;
    m.cp[12]=1u<<29;m.count=0;m.event=200;m.delay=0;
    for(W h=1;h<HEAT;h++)assert(!jit_run(w3));
    assert(jit_run(w3)&&m.pc==w3+16&&rw(dst_a)==0x3f800000u&&m.f[4]==0x3f800000u);
    assert(rw(dst_a+8)==0x40400000u&&rw(dst_a+12)==0x40800000u);
    assert(m.f[6]==0x40800000u&&m.f[7]==0x40400000u);
    /* 8-byte fastmem in branch delay slot must not clobber branch CPSR flags via tst #7. */
    W ds=BASE+0xf880,dtgt=BASE+0xf8a0;
    ww(ds,0x18400007u);   // blez v0,+7 -> dtgt
    ww(ds+4,0xf4a60008u); // sdc1 f6,8(a1) (delay slot)
    ww(ds+8,0x40084800u);
    ww(dtgt,0x40084800u);
    m.r[2]=(S)-1;m.r[5]=sx(dst_a);ww(dst_a+8,0);ww(dst_a+12,0);
    m.count=0;m.event=200;m.delay=0;
    for(W h=1;h<HEAT;h++)assert(!jit_run(ds));
    assert(jit_run(ds)&&m.pc==dtgt&&rw(dst_a+8)==0x40400000u);
    m.r[2]=5;ww(dst_a+8,0);ww(dst_a+12,0);
    assert(jit_run(ds)&&m.pc==ds+8&&rw(dst_a+8)==0x40400000u);
    /* Subsequent swc1 reusing peephole ft must not hoist stale ft into block prologue. */
    W p2=BASE+0xf8c0;
    ww(p2,0xc4800000u);    // lwc1 f0,0(a0)
    ww(p2+4,0xe4a00000u);  // swc1 f0,0(a1)
    ww(p2+8,0xe4a00004u);  // swc1 f0,4(a1)
    ww(p2+12,0x40084800u);
    m.r[4]=sx(src_a);m.r[5]=sx(dst_a);m.f[0]=0xdeadbeefu;ww(dst_a,0);ww(dst_a+4,0);
    m.count=0;m.event=200;m.delay=0;
    for(W h=1;h<HEAT;h++)assert(!jit_run(p2));
    assert(jit_run(p2)&&rw(dst_a)==0x3f800000u&&rw(dst_a+4)==0x3f800000u&&m.f[0]==0x3f800000u);
    puts("WAVE3_60TICK_OK");
}
int main(void){
    cart=OTHER;jit_start();assert(jit.code);
    m.cp[12]=1u<<29;
    for(unsigned i=0;i<4096;i++)differential(i);
    for(unsigned i=4096;i<6144;i++)differential(i);
    puts("ARM_FP64_MULT_OK 2048");
    jit_clear();
    memset(m.r,0,sizeof m.r);m.hi=m.lo=0;m.wide=0;
    W pc=BASE+START;
    ww(pc,0x2402002a);ww(pc+4,0x40084800); // one ADDIU before MFC0
    m.count=0xfffffff0;m.event=10;m.delay=0;
    for(W i=1;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.r[2]==42);
    snapshot();assert(word(scene+START)==0x2402002a&&jit_run(pc));
    ww(pc,0x24020009);snapshot();
    assert(!jit_run(pc)&&jit.invalidated==1);
    for(W i=2;i<HEAT;i++)assert(!jit_run(pc));
    assert(jit_run(pc)&&m.r[2]==9);
    ww(pc,0xac820000);m.r[4]=pc;
    for(W i=0;i<HEAT;i++)assert(!jit_run(pc));
    assert(rw(pc)==0xac820000);
    ww(pc,0x46020800);sf(1,2.25f);sf(2,1.5f);sf(0,0);
    m.cp[12]=0;
    for(W i=0;i<HEAT;i++)assert(!jit_run(pc));
    assert(fs(0)==0);
    m.cp[12]=1u<<29;
    assert(jit_run(pc)&&fs(0)==3.75f);
    jit.stats_on=1;
    stable_cp0();guards();chains();
    cross_page();
    word_pairs();memory_runs();
    fp_chain();
    interleaved();
    stage_b_checks();
    stage_c_checks();
    psp_breakthrough_checks();
    wave1_60tick_checks();
    jit_report();
    jit_stop();assert(!jit.code&&!jit.pages);
    puts("ARM_JIT_DIFFERENTIAL_OK 4096");
}
