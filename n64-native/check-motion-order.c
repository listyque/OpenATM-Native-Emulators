/* Drive the real snapshot and builder threads, without EGL or ALSA.
 * Hold each midpoint until the following list has actually been copied. */
#include "core.c"
#undef NDEBUG
#include <assert.h>

enum { LISTS=512 };
W calls,tris,uploads,bytes,sent_vertices,index_bytes,reused_bytes;
W loaded_vertices,cached_vertices;
static W prepared,submitted,midpoints,swaps,partials;
static int in_mid;
void die(W pc,W op,const char *why){
    fprintf(stderr,"%x %x %s\n",pc,op,why);abort();
}
static uintptr_t buffer(void){return 123;}
static void display(const void *p,unsigned w,unsigned h,size_t pitch){
    (void)w;(void)h;(void)pitch;
    assert(p==RETRO_HW_FRAME_BUFFER_VALID);
    assert(++swaps==midpoints);
}
void gfx_prepare(W task){
    assert(task==prepared+1&&word(scene+1024)==task);
    if(!(task%4)){
        submit_partial();
        assert(word(scene+1024)==task);
    }
    prepared=task;
}
int gfx_half(W task,int max_insert){
    if(!task){assert(phase==PARTIAL&&!max_insert);return 0;}
    assert(phase==COMPLETE&&prepared==task&&word(scene+1024)==task);
    int gap=(int)task-(int)last_motion_scene;
    (void)gap;
    if(max_insert<=0||task>=LISTS)return 0;
    return max_insert;
}
void gfx_begin(W fbo){assert(fbo==123);}
void gfx_insert(void){
    assert(!in_mid&&prepared==submitted+1);
    pthread_mutex_lock(&lock);
    assert(dual_scene||snapshot_free);
    while(!pending_id)pthread_cond_wait(&cv,&lock);
    assert(pending_id==prepared+1&&pending_task==pending_id);
    assert(word(scene+1024)==(dual_scene?prepared:pending_task));
    pthread_mutex_unlock(&lock);
    in_mid=1;midpoints++;
}
void gfx_submit(void){
    assert(!in_mid);
    if(phase==PARTIAL){partials++;return;}
    assert(prepared==++submitted);
}
void gfx_end(void){in_mid=0;}
static void *produce(void *unused){
    (void)unused;
    for(W i=1;i<=LISTS;i++){
        running=i;
        ww(1024,i);
        frame(i);
        ww(1024,~i);
    }
    return NULL;
}
int main(void){
    /* Closed-loop motion_budget() hysteresis & clamping */
    motion_rate=256;last_gpu_busy=-1;slow_ticks=0;fast_ticks=0;pace_hold=0;
    motion_budget(88);assert(motion_rate==256); /* deadband 83..90 */
    motion_budget(91);assert(motion_rate==236); /* gentle trim */
    motion_budget(95);assert(motion_rate==188); /* aggressive trim */
    motion_budget(-1);assert(motion_rate==188); /* unknown busy holds */
    pace_hold=1;motion_budget(82);assert(motion_rate==188); /* pace_hold blocks ramp */
    pace_hold=0;motion_budget(82);assert(motion_rate==204); /* ramp up */
    motion_rate=250;motion_budget(82);assert(motion_rate==256); /* clamp high */
    motion_rate=20;motion_budget(95);assert(motion_rate==0); /* clamp low */
    /* motion_slots() fixed-point accumulator */
    motion_rate=256;motion_accum=0;blocked_insert=0;
    assert(motion_slots(2)==1&&motion_slots(3)==2&&!blocked_insert);
    assert(motion_slots(1)==0&&motion_slots(4)==0);
    motion_rate=128;motion_accum=0;blocked_insert=0;
    assert(motion_slots(3)==1&&blocked_insert==1);
    assert(motion_slots(2)==0&&motion_slots(2)==1&&blocked_insert==2);
    motion_rate=0;motion_accum=0;blocked_insert=0;
    assert(motion_slots(2)==0&&motion_slots(3)==0&&blocked_insert==3);
    motion_rate=256;motion_accum=0;blocked_insert=0;last_motion_scene=0;
    hw.get_current_framebuffer=buffer;video=display;
    ready=motion=1;current=ticks;
    for(dual_scene=0;dual_scene<=1;dual_scene++){
        prepared=submitted=midpoints=swaps=partials=inserted=frames=blocked_insert=0;
        motion_rate=256;motion_accum=0;last_motion_scene=0;
        snapshot_mode(dual_scene);
        phase=EMPTY;
        assert(!pthread_create(&builder,NULL,build_lists,NULL));
        assert(!pthread_create(&worker,NULL,produce,NULL));
        for(W i=1;i<=LISTS;i++){
            pthread_mutex_lock(&lock);
            while(!scene_id)pthread_cond_wait(&cv,&lock);
            assert(scene_id==i&&!snapshot_free);
            pthread_mutex_unlock(&lock);
            /* Force gap=2 on odd/even or gap=3 every 3rd list to test spreading
             * BOTH mid==1 and mid==2 across separate VIs. */
            if(i%7==0){motion_rate=0;motion_accum=0;}
            else{motion_rate=256;motion_accum=0;}
            last_motion_scene=i>(i%3==0?3u:2u)?i-(i%3==0?3u:2u):0;
            W expected_gap=i-last_motion_scene;
            int expected_passes=(i%4&&i%7&&i<LISTS&&(expected_gap==2||expected_gap==3))?(int)expected_gap-1:0;
            int passes=0;
            while(consume(1)){
                assert(phase==COMPLETE&&prepared==i&&resume_vi==issued+1);
                issued++;passes++;
                assert(passes<=2);
            }
            assert(passes==expected_passes);
            pthread_mutex_lock(&lock);
            release_scene();
            pthread_mutex_unlock(&lock);
        }
        assert(!pthread_join(worker,NULL));
        pthread_mutex_lock(&graphics);
        publish(STOP);
        pthread_mutex_unlock(&graphics);
        assert(!pthread_join(builder,NULL));
        W wanted=0;
        for(W i=1;i<LISTS;i++){
            W eg=i-(i>(i%3==0?3u:2u)?i-(i%3==0?3u:2u):0);
            if(i%4!=0&&i%7!=0&&(eg==2||eg==3))wanted+=eg-1;
        }
        assert(submitted==LISTS&&partials==LISTS/4);
        assert(swaps==wanted&&inserted==wanted&&frames==wanted);
        assert(!scene_id&&!pending_id&&!snapshot_free&&!waiting_id);
        printf("MOTION_ORDER_OK snapshots=%d lists=%u partial=%u midpoints=%u\n",
               dual_scene+1,submitted,partials,midpoints);
    }
}
