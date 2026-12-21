/* Replay the first occurrences of each folded path with the decoder.
 * Run on the host. Include stack scratch, CPU state and all guest RAM. */
#include "cpu.h"
#include "stream-loops.h"
#include <assert.h>
static State before,after;
static B before_ram[RAM],after_ram[RAM],marks[RAM/PAGE],expected[RAM/PAGE];
static W taken[7],cycles[7],tested[7];
static int compare_loop(W pc,W head){
    if(head>>26==3&&!count_poll(pc,head,0,1,NULL))return 0;
    W id=head>>26==3?6:head==0x01e4082au?0:head==0x24e70001u?1:
         head==0x908e0000u?2:head==0x8faa002cu?3:head==0x8fa8005cu?4:5;
    int check=tested[id]<6;
    if(check){before=m;memcpy(before_ram,m.ram,RAM);memcpy(marks,dirty,sizeof marks);}
    W at=m.count;
    if(!stream_loop(pc,head))return 0;
    taken[id]++;cycles[id]+=m.count-at;
    if(!check)return 1;
    tested[id]++;
    after=m;memcpy(after_ram,m.ram,RAM);m=before;memcpy(m.ram,before_ram,RAM);
    memcpy(expected,dirty,sizeof expected);memcpy(dirty,marks,sizeof marks);
    do{
        W p=m.pc,op=rw(p);
        m.pc=m.delay?m.delay:p+4;m.delay=0;m.count++;
        step(p,op);
    }while(m.count!=after.count);
    if(memcmp(&m,&after,sizeof m)||memcmp(m.ram,after_ram,RAM)||memcmp(dirty,expected,sizeof expected)){
        fprintf(stderr,"mismatch id=%u vi=%u pc=%08x cycles=%u got=%08x want=%08x\n",
                id,m.vi,pc,m.count-at,m.pc,after.pc);
        for(W i=0;i<32;i++)if(m.r[i]!=after.r[i])fprintf(stderr,"r%u\n",i);
        abort();
    }
    return 1;
}
#define stream_loop compare_loop
#define main replay_main
#include "probe.c"
#undef main
int main(int argc,char **argv){
    if(replay_main(argc,argv))return 1;
    for(W i=0;i<7;i++)
        printf("STREAM_LOOP id=%u hits=%u tested=%u cycles=%u\n",i,taken[i],tested[i],cycles[i]);
    return 0;
}
