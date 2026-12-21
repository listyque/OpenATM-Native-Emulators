#pragma once
#include <stdint.h>
/* Wall time in 1/60 microsecond units keeps NTSC phase exact. Allow one
 * early submission for jitter, and never build up credit while stalled. */
typedef struct {uint64_t due;} DisplayClock;
static inline int present_due(DisplayClock *clock,uint64_t us){
    uint64_t now=us*60;
    if(now+1000000<clock->due)return 0;
    if(clock->due<now)clock->due=now;
    clock->due+=1000000;
    return 1;
}
static inline unsigned tick_rate(unsigned ticklen,int turbo){
    return turbo?120:33868800u/ticklen;
}
