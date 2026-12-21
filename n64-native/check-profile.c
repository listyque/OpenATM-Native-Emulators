/* Replay partial batches, repeated lists and an early submit without GL. */
#define main check_order
#include "check-pipeline.c"
#undef main
int main(void){
    frontend=pthread_self();hw.get_current_framebuffer=buffer;
    poll=poll_input;pad=input;video=display;
    profiling=bench=1;bench_start=6;extra_vi=2;submit_early=1;
    reset_gl();retro_reset();
    for(W i=0;i<250;i++)retro_run();
    pthread_mutex_lock(&lock);
    assert(nguest==184&&guests[0].vi==1&&guests[183].vi==184);
    pthread_mutex_unlock(&lock);
    W count=0,deferred_lists=0,same=0;
    for(W i=0;i<nrender;i++){
        struct RenderTrace *r=&renders[i];
        if(r->vi<=4)continue;
        count++;
        assert(r->vi<=184&&r->scene<r->vi&&r->scene>=r->vi-2);
        assert(r->start<=r->end&&r->end<=r->present-r->callback);
        if(i)assert(r->present-renders[i-1].present==r->interval);
        deferred_lists+=r->scene==r->vi-2;
        same+=i&&r->scene==renders[i-1].scene;
    }
    fprintf(stderr,"frames %u/%u deferred %u same %u\n",count,interval_count,deferred_lists,same);
    assert(count==interval_count&&deferred_lists&&same);
    // This synthetic window ends on VI 184, between the 60 VI reports.
    fprintf(stderr,"PRESENT_US");
    for(W i=0;i<interval_count;i++)fprintf(stderr," %u",intervals[i]);
    fputc('\n',stderr);
    stop_gl();
    assert(!nguest&&!nrender);
    printf("PROFILE_MATCH frames=%u deferred=%u repeated=%u\n",count,deferred_lists,same);
    return 0;
}
