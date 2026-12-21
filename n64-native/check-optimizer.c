/* Replay whole substitutions against the decoder before trusting a speedup.
 * No graphics or sound device. Run with the unmodified local fixture. */
#include "cpu.h"
#include "matrix.h"
#include "stream-loops.h"
#undef NDEBUG
#include <assert.h>
#define main ordinary_main
#include "probe.c"
#undef main
static State initial,after;
static B initial_ram[RAM],after_ram[RAM],marks[RAM/PAGE],expected[RAM/PAGE];
static W hits[6],checks[6],cycles[6];
static void one(void){
    W pc=m.pc,op=rw(pc);
    m.pc=m.delay?m.delay:pc+4;m.delay=0;m.count++;
    step(pc,op);
}
static int compare(W pc,W head,W id){
    int check=checks[id]<5;
    if(check){initial=m;memcpy(initial_ram,m.ram,RAM);memcpy(marks,dirty,sizeof marks);}
    W at=m.count;
    if(id>=4?!stream_loop(pc,head):id<2?!matrix_fold(pc):!bulk_loop(pc,head,m.event-m.count,0,NULL))return 0;
    W n=m.count-at;
    hits[id]++;cycles[id]+=n;
    if(!check)return 1;
    checks[id]++;
    after=m;memcpy(after_ram,m.ram,RAM);m=initial;memcpy(m.ram,initial_ram,RAM);
    memcpy(expected,dirty,sizeof expected);memcpy(dirty,marks,sizeof marks);
    for(W i=0;i<n;i++)one();
    assert(!memcmp(&after,&m,sizeof m)&&!memcmp(after_ram,m.ram,RAM)&&!memcmp(expected,dirty,sizeof marks));
    return 1;
}
static void copies(void){
    W pc=BASE+0x1000;
    for(W width=1;width<=4;width+=3){
        W h=width==1?0x90880000:0x8c880000;
        ww(pc,h);ww(pc+4,0x24a50000|width);ww(pc+8,0x24840000|width);
        ww(pc+12,0x1486fffc);ww(pc+16,width==1?0xa0a8ffff:0xaca8fffc);
        for(W i=0;i<512;i++)m.ram[0x3400+i]=i^141;
        for(W room=5;room<=2000;room*=6){
            m.pc=pc;m.count=0xfffffffe;m.event=m.count+room;
            m.r[4]=sx(BASE+0x3400);m.r[5]=sx(BASE+0x3404);m.r[6]=sx(BASE+0x3540);
            assert(stream_signature(pc));
            assert(!bulk_loop(pc,h,5000,0,NULL));
            m.r[5]=sx(BASE+0x4ff8);
            assert(compare(pc,h,3)==(room>5));
        }
    }
}
static void streams(void){
    W pc=BASE+0x2000;
    const W scan[]={0x962e0004,0x2684ffff,0x31cf0001,0x51e0000c,0x26100001,
                    [16]=0x1612ffef,0x26310002};
    for(W i=0;i<18;i++)ww(pc+i*4,scan[i]);
    m.r[17]=sx(BASE+0x4000);m.r[18]=5;m.r[16]=0;
    ww(BASE+0x4004,0x80000002);ww(BASE+0x4008,0x00010000);
    m.pc=pc;m.event=m.count+50;
    assert(stream_signature(pc)&&compare(pc,scan[0],4)&&m.r[16]==2);
    assert(!stream_loop(pc,scan[0]));
    ww(BASE+0x4008,0);
    assert(compare(pc,scan[0],4)&&m.pc==pc+72);
    for(W i=0;i<sizeof vec_convert/4;i++)ww(pc+i*4,word((const B*)(vec_convert+i)));
    m.pc=pc;m.event=m.count+18;m.cp[12]|=1u<<29;
    m.r[4]=sx(BASE+0x4004);m.r[5]=m.r[4];m.r[31]=sx(pc+80);
    assert(!stream_loop(pc,word((const B*)vec_convert)));
    m.r[5]=sx(BASE+0x5000);
    assert(stream_signature(pc)&&compare(pc,word((const B*)vec_convert),5));
}
int main(int argc,char **argv){
    if(argc!=2)return 1;
    copies();
    streams();
    if(boot(argv[1]))return 1;
    idle=1;limit=540;
    while(m.vi<limit){
        if(!m.delay&&due(m.event)){tick();continue;}
        W pc=m.pc,op=rw(pc);
        if(!m.delay&&pc-BASE<=RAM-4){
            W k=matrix_kind(pc);
            if((k==DOT_MATRIX||k==DOT_VECTOR)&&compare(pc,op,k==DOT_MATRIX))continue;
            if(bulk_head(op)&&bulk_loop(pc,op,0,1,NULL)&&compare(pc,op,2))continue;
        }
        one();
        if(m.delay==pc&&!rw(pc+4))skip_wait();
        else if((op>>26)==2&&m.pc==pc+4)jump_pair(pc);
    }
    for(W i=0;i<6;i++){
        printf("KERNEL %u hits=%u checks=%u cycles=%u\n",i,hits[i],checks[i],cycles[i]);
        assert(hits[i]&&checks[i]);
    }
    W hash=0;
    for(W i=0;i<RAM;i+=4)hash=hash*31+word(m.ram+i);
    assert(hash==0x3e41a0cf&&m.pc==0x80000180&&m.draws==314);
    puts("OPTIMIZER_KERNELS_OK");
    return 0;
}
