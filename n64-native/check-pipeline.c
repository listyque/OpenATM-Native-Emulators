/* Headless ordering test. No GL calls or rendering. */
#include "core.c"
#undef NDEBUG
#include <assert.h>
#include <sched.h>
W calls,tris,uploads,bytes,sent_vertices,index_bytes,reused_bytes;
W loaded_vertices,cached_vertices;
static pthread_t frontend;
static W submitted,produced,shown,built,piece;
static W expected[501],polls,heard;
static int first_present;
static int released_next;
static uintptr_t buffer(void){return 123;}
static void check_main(void){assert(pthread_equal(frontend,pthread_self()));}
static void poll_input(void){check_main();polls++;}
static int16_t input(unsigned a,unsigned b,unsigned c,unsigned d){
    (void)a;(void)c;check_main();return b==RETRO_DEVICE_JOYPAD&&d==0&&(polls&1);
}
static size_t sound(const int16_t *samples,size_t count){
    assert(count&&count<=2048);
    if(!pthread_equal(frontend,pthread_self())){
        assert(servicing&&pthread_equal(feeder,pthread_self()));
        for(size_t i=0;i<2*count;i++)assert(!samples[i]);
        return count;
    }
    // Each synthetic burst begins with one impulse in the left channel.
    // Let interpolation straddle callbacks without treating a chunk as a VI.
    static int in_pulse;
    for(size_t i=0;i<count;i++){
        assert(samples[2*i+1]==0);
        if(samples[2*i]&&!in_pulse)heard++;
        in_pulse=samples[2*i]!=0;
    }
    return count;
}
static void display(const void *p,unsigned w,unsigned h,size_t pitch){
    (void)w;(void)h;(void)pitch;check_main();
    if(p){assert(p==RETRO_HW_FRAME_BUFFER_VALID);assert(submitted==++shown);}
    if(p&&shown==1){
        pthread_mutex_lock(&lock);
        assert(completed==0&&polls==2+extra_vi);
        first_present=1;
        pthread_cond_broadcast(&cv);
        pthread_mutex_unlock(&lock);
    }
}
void gfx_init(void){check_main();}
void gfx_stop(void){check_main();}
void mesh_report(void){}
void gfx_prepare(W task){
    assert(!pthread_equal(frontend,pthread_self()));
    assert(word(scene+1024)==task);
    built=task;piece=0;
    for(W i=0;i<task%4;i++){
        submit_partial();assert(piece==i+1);
        assert(word(scene+1024)==task);
    }
    sched_yield();
}
void gfx_begin(W fbo){check_main();assert(fbo==123);}
int gfx_half(W task,int permit){(void)task;(void)permit;abort();}
void gfx_insert(void){abort();}
void gfx_submit(void){check_main();piece++;}
void gfx_end(void){check_main();assert(piece==1+built%4);assert(built==++submitted);}
int boot(const char *file){(void)file;m.vi=0;return 0;}
void die(W pc,W op,const char *why){
    fprintf(stderr,"%x %x %s\n",pc,op,why);abort();
}
void advance(void){
    /* Hold VI 82 until the frontend returns VI 81. A speculative wait
     * for target+1 would deadlock even though the current slot is ready. */
    if(extra_vi&&m.vi==81){
        struct timespec until;
        clock_gettime(CLOCK_REALTIME,&until);until.tv_sec+=2;
        pthread_mutex_lock(&lock);
        while(!released_next)assert(!pthread_cond_timedwait(&cv,&lock,&until));
        pthread_mutex_unlock(&lock);
    }
    assert(m.buttons==((m.vi&1)?0:0x8000));
    if(m.vi%17==0){
        memset(m.ram,0,49152);
        for(W i=0;i<3;i++)ww(i*16384,(m.vi+10000)<<16);
        pcm(0,49152);
    }
    // Alternate long enough to defer a frame, then break the pattern
    // with three lists in one tick. Also test a transition to no draws.
    unsigned n=m.vi<17?!(m.vi&1):m.vi==17?3:
               m.vi<35?(m.vi&1):m.vi<40?0:m.vi<100?!(m.vi&1):m.vi%13==0?3:m.vi%3!=1;
    m.count+=n?400000:m.vi<40?66000:160000;
    m.event=m.vi_at+=VI_PERIOD;
    skip_wait();
    while(n--){
        ww(1024,++produced);
        frame(produced);
        ww(1024,0xffffffff);
    }
    if(!m.vi){
        pthread_mutex_lock(&lock);
        while(!first_present&&!stopping)pthread_cond_wait(&cv,&lock);
        pthread_mutex_unlock(&lock);
    }
    expected[++m.vi]=produced;
}
static W converted;
static size_t limited(const int16_t *samples,size_t count){
    for(size_t i=0;i<count;i++){
        assert(abs(samples[2*i])<=6553&&abs(samples[2*i+1])<=6553);
        if(converted>10000+LEAD)assert(samples[2*i]==6553&&samples[2*i+1]==-6553);
    }
    converted+=count;
    return count;
}
static void check_playback(void){
    struct Playback clock={0};
    int16_t samples[1068];
    for(W i=0;i<534;i++){samples[2*i]=32767;samples[2*i+1]=-32768;}
    for(W i=0;i<600;i++)play_pcm(&clock,samples,534,1000+i*16667ull,i<10,1,limited);
    assert(converted>=479500+LEAD&&converted<=480500+LEAD);
    W before=converted;
    for(W i=1;i<=240;i++)play_pcm(&clock,samples,534,1000+599*16667ull+i*25000ull,0,1,limited);
    assert(converted-before>=284000&&converted-before<=289000);
    assert(!clock.repairs);
    W start=converted;
    converted=0;
    for(W ms=1;ms<=270;ms++)service_pcm(&clock,clock.last+1000*ms,limited);
    assert(clock.services>=8&&clock.extra+clock.repeated==converted&&converted<=14000);
    assert(clock.repeated>=4*1360&&clock.repeated<=4*1520);
    assert(clock.balance+12960<LEAD-1152);
    W pad=converted;
    play_pcm(&clock,samples,534,clock.last+270000,0,1,limited);
    assert(converted-pad<2200&&!clock.repairs);
    converted=start;
    puts("PCM_LIMIT_AND_RATE_OK");
}
static W count_tone,crossings;
static I prior_tone;
static size_t tone_output(const int16_t *p,size_t n){
    for(size_t i=0;i<n;i++){
        I sample=p[2*i];
        assert(sample==p[2*i+1]&&abs(sample)<=6000);
        if(count_tone>=48000&&prior_tone<=0&&sample>0)crossings++;
        prior_tone=sample;count_tone++;
    }
    return n;
}
static void pitch_test(void){
    struct Playback clock={0};
    int16_t samples[1068];
    for(W i=0;i<240;i++){
        for(W j=0;j<534;j++)
            samples[2*j]=samples[2*j+1]=(I)(29000*sin(6.283185307179586*440*(i*534+j)/32040));
        play_pcm(&clock,samples,534,1000+i*25000ull,0,1,tone_output);
    }
    W hz=48000*crossings/(count_tone-48000);
    printf("TONE_HZ=%u stretched=%u frames=%u\n",hz,clock.stretched,count_tone);
    assert(hz>=436&&hz<=444&&clock.stretched>86000&&!clock.repairs);
}
static pthread_cond_t received=PTHREAD_COND_INITIALIZER;
static size_t notify_pcm(const int16_t *p,size_t n){
    size_t accepted=sound(p,n);
    pthread_cond_signal(&received);
    return accepted;
}
static void check_guard(void){
    batch=notify_pcm;
    playback.last=micros();
    assert(!pthread_create(&feeder,NULL,guard_audio,NULL));
    service_window(1);
    pthread_mutex_lock(&feeding);
    struct timespec until;
    clock_gettime(CLOCK_REALTIME,&until);until.tv_sec+=2;
    while(!playback.services)assert(!pthread_cond_timedwait(&received,&feeding,&until));
    assert(playback.extra==1440*playback.services);
    servicing=0;feeder_exit=1;pthread_cond_signal(&need_pcm);
    pthread_mutex_unlock(&feeding);
    assert(!pthread_join(feeder,NULL));
    feeder_exit=0;
    memset(&playback,0,sizeof playback);
    puts("AUDIO_DEADLINE_OK");
}
int main(void){
    check_playback();pitch_test();
    frontend=pthread_self();hw.get_current_framebuffer=buffer;
    check_guard();
    poll=poll_input;pad=input;video=display;batch=sound;
    for(int restart=0;restart<5;restart++){
        dual_scene=restart<3;
        snapshot_mode(dual_scene);
        extra_vi=restart%2?0:2;
        submit_early=extra_vi&&restart!=2;
        reset_gl();retro_reset();
        released_next=first_present=submitted=produced=shown=polls=heard=0;
        for(int step=0;step<500;step++){
            int i=step>(int)extra_vi?step-(int)extra_vi:0;
            retro_run();
            pthread_mutex_lock(&lock);
            int retained=staged||(scene_id&&scene_id<=i);
            if(extra_vi&&i==81){
                assert(completed==81);
                released_next=1;pthread_cond_broadcast(&cv);
            }
            assert(completed>=i&&completed<=step+1);
            if(!extra_vi&&i>=80&&i<100)assert(completed>=i+1||audio_id||waiting_id);
            if(extra_vi&&i)assert(issued==i+extra_vi+1&&issued-i<4);
            assert(shown+retained==expected[i]);
            assert(heard==3*((i+16)/17));
            pthread_mutex_unlock(&lock);
            if(i==9||i==34)assert(retained);
            if(i==10||i==18||i==35)assert(!retained);
            if(i==35)assert(shown==expected[i]);
            if(i>=70&&i<100)assert(!retained);
        }
        stop_gl();
        reset_gl();retro_reset();
        polls=heard=first_present=0;
        retro_run();
        pthread_mutex_lock(&lock);
        while(!audio_id)pthread_cond_wait(&cv,&lock);
        pthread_mutex_unlock(&lock);
        stop_gl();
    }
    puts("PIPELINE_ORDER_OK");
}
