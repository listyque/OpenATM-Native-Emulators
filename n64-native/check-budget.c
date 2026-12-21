#include "machine.h"
void __real_tick(void);
void __wrap_tick(void){
    static W first,started,at,skipped,events,draws;
    if(!first)first=atoi(getenv("FIRST_VI"));
    __real_tick();
    if(!started&&m.vi==first){
        started=1;at=m.count;skipped=idle_cycles;draws=m.draws;
    }else if(started){
        events++;
        if(m.vi!=first+180)return;
        W idle=idle_cycles-skipped;
        printf("WORK idle=%u active=%u events=%u draws=%u\n",
               idle,m.count-at-idle,events,m.draws-draws);
    }
}
