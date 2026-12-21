#define _GNU_SOURCE
#include "machine.h"
#include <sched.h>
#include "libretro.h"
#include "playback.h"
#include <time.h>
#include <pthread.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <linux/fb.h>
#include "openatm-monitor.h"
W width=320,height=240;
int direct_ccw;
static int bench,walk,live_prof,trace_timing;
static FILE *prof_log;
static U prof_win_start,prof_last_tick,prof_max_tick;
static W prof_slow25,prof_sgx_sum,prof_sgx_n,prof_sgx_max;
static W prof_prev_blk,prof_prev_inv;
static U prof_prev_trap,prof_prev_nat,prof_prev_int;
extern void jit_live_stats(W *blocks,W *invalidated,U *traps,U *native_ops,U *interp_ops,int *jit_on) __attribute__((weak));
extern void gfx_widescreen(float scale) __attribute__((weak));
extern void gfx_motion(int on) __attribute__((weak));
extern void gfx_motion_cancel(void) __attribute__((weak));
extern void n64_set_fps_patch(int on) __attribute__((weak));
extern int n64_rom_patched(void) __attribute__((weak));
extern int n64_expansion_pak(void) __attribute__((weak));
static int widescreen=1;
static int uncapped;
static float wide_aspect=16.f/9.f;
static W walk_intervals[120],walk_count;
static W bench_start,intervals[180],interval_count;
static U previous_present;
extern void mesh_report(void);
static cpu_set_t frontend_mask;
static int frontend_pinned;
static void place_worker(unsigned core){
    cpu_set_t allowed,one;
    if(getenv("N64_FREE_SCHEDULE")||sched_getaffinity(0,sizeof allowed,&allowed)||
       !CPU_ISSET(3,&allowed)||!CPU_ISSET(core,&allowed))return;
    CPU_ZERO(&one);CPU_SET(core,&one);
    if(core==1&&CPU_COUNT(&allowed)<4)return;
    if(!sched_setaffinity(0,sizeof one,&one)){
        if(core==1){frontend_mask=allowed;frontend_pinned=1;}
        if(bench)fprintf(stderr,"CPU worker pinned=%u\n",core);
    }
}
static W read_frequency(const char *file){
    W value=0;
    FILE *f=fopen(file,"r");
    if(f){
        if(fscanf(f,"%u",&value)!=1)value=0;
        fclose(f);
    }
    return value;
}
static U worker_us,empty_us;
static W empty_count;
static int frameskip_mode=1;
static int fps_cap=60;
static U cap_next_us;
static I skip_debt_us;
static U skip_last_us;
static int skip_streak;
static W frames_skipped;
static U micros(void);
static U cpu_wall,draw_wait,input_wait,copy_us,early_us;
static U thread_us(void){
    struct timespec ts;
    if(clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts))return 0;
    return (U)ts.tv_sec*1000000+ts.tv_nsec/1000;
}
static retro_environment_t env;
static retro_input_poll_t poll;
static retro_input_state_t pad;
static retro_video_refresh_t video;
static retro_audio_sample_batch_t batch;
#ifdef FRAME_PROFILE
// Capture post-resampler statistics in QA only. The caller serializes the
// two callback owners with service_window. Never retain the sample buffer.
static struct {
    U at;
    W frames,active,peak,jump;
    int enabled,prev[2];
} meter;
static size_t metered_batch(const int16_t *p,size_t n){
    for(size_t i=0;i<2*n;i++){
        int v=p[i];
        W mag=abs(v),delta=abs(v-meter.prev[i&1]);
        if(mag>meter.peak)meter.peak=mag;
        if(delta>meter.jump)meter.jump=delta;
        meter.prev[i&1]=v;meter.active+=v!=0;
    }
    meter.frames+=n;
    return batch(p,n);
}
static void sample_output(W vi,U now,int final){
    if(meter.at&&now-meter.at<1000000&&!final)return;
    FILE *f=fopen("/proc/asound/card0/pcm0p/sub0/status","r");
    long long hwptr=-1;
    if(f){
        char line[128];
        while(fgets(line,sizeof line,f))if(sscanf(line," hw_ptr : %lld",&hwptr)==1)break;
        fclose(f);
    }
    fprintf(stderr,"PCM_POST vi=%u us=%llu ptr=%lld frames=%u active=%u peak=%u jump=%u\n",
            vi,(unsigned long long)now,hwptr,meter.frames,meter.active,meter.peak,meter.jump);
    meter.at=now;meter.frames=meter.active=meter.peak=meter.jump=0;
}
#define PCM_SINK (meter.enabled?metered_batch:batch)
#else
#define PCM_SINK batch
#endif
static struct retro_hw_render_callback hw;
extern int boot(const char *);
extern void advance(void);
extern void gfx_init(void),gfx_stop(void),gfx_prepare(W task);
extern void gfx_begin(W fbo),gfx_submit(void),gfx_end(void);
extern W calls,tris,uploads,bytes,sent_vertices,index_bytes,reused_bytes;
extern W loaded_vertices,cached_vertices;
static W vertex_loads,vertex_hits;
static W deferred;
static int ready;
static W reuse_total,early;
static char path[2048];
static U gfx_time;
static W copy_bytes;
static unsigned frames;
/* Queue input while the simulator is busy. Two more VI slots let it
 * cross the short VI between frames during a blocking eglSwapBuffers.
 * The display list and its snapshot still have one owner at a time. */
struct Tick {
    W buttons,work,copied,pc;
    int stick_x,stick_y,posted;
    U cpu,wall,draw,copy,idle,done,entered,prior_video,last_return,render_gap,host_gap,empty;
    unsigned queued;
    int16_t samples[8192];
};
static struct Tick ticks[4],*current;
static W extra_vi;
static U last_video,last_return,render_gap,host_gap;
static U issued,completed,running,scene_id,waiting_id,audio_id;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv=PTHREAD_COND_INITIALIZER;
static pthread_t worker;
static int started,stopping;
static int staged,submit_early;
/* OpenATM's audio_batch_cb only pushes into its locked ring. Give the
 * deadline thread exclusive access while the frontend can block in EGL
 * or wait for the guest. Always take it back before callbacks return,
 * menu transitions, statistics, resets or regular PCM delivery. */
static pthread_t feeder;
static pthread_mutex_t feeding=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t need_pcm=PTHREAD_COND_INITIALIZER;
static int servicing,feeder_exit;
static void service_window(int enable){
    pthread_mutex_lock(&feeding);
    servicing=enable;
    if(enable||feeder_exit)pthread_cond_signal(&need_pcm);
    pthread_mutex_unlock(&feeding);
}
static void *guard_audio(void *unused){
    (void)unused;
    pthread_mutex_lock(&feeding);
    while(!feeder_exit){
        if(!servicing||!batch||!playback.last){
            pthread_cond_wait(&need_pcm,&feeding);
            continue;
        }
        U now=micros(),dt=now-playback.last;
        if(dt>=600000){
            pthread_cond_wait(&need_pcm,&feeding);
            continue;
        }
        I us=(LEAD-1152-playback.balance)*1000/48-(I)dt;
        if(us<=0){
            service_pcm(&playback,now,PCM_SINK);
            us=20000;
        }
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME,&ts);
        ts.tv_nsec+=us*1000L;
        if(ts.tv_nsec>=1000000000){ts.tv_nsec-=1000000000;ts.tv_sec++;}
        pthread_cond_timedwait(&need_pcm,&feeding,&ts);
    }
    pthread_mutex_unlock(&feeding);
    return NULL;
}
/* One display list in flight, no additional VI of buffering. The simulator
 * owns scene until it posts BUILD. Only the builder can publish a batch.
 * The GL thread returns the buffers after consuming the last batch. */
enum Phase {EMPTY, BUILD, PARTIAL, COMPLETE, STOP};
static pthread_mutex_t graphics=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t available=PTHREAD_COND_INITIALIZER;
static pthread_t builder;
static enum Phase phase;
static W list,pending_task,queued_lists;
static U pending_id;
static int dual_scene,snapshot_free;
/* With alternating busy and idle VIs a display list often finishes just
 * before the idle VI. Keep the same single scene until the next busy VI
 * so presentation can overlap simulation. Drain early on a cadence change. */
static B cadence;
static W draw_work,other_work;
static int overlap;
/* Estimate the imbalance from guest work, not host scheduling noise.
 * A light VI can already hide presentation when it has enough work.
 * Use separate enter/leave thresholds to avoid toggling every frame. */
static void record_work(int posted,W work){
    W *average=posted?&draw_work:&other_work;
    *average=*average?(*average*7+work)/8:work;
    cadence=(cadence<<1)|posted;
    if(cadence!=0x55&&cadence!=0xaa)overlap=0;
    else if(cadence==0x55)overlap=draw_work>(overlap?3u:5u)*other_work;
}
static U prepare_time,submit_time,wait_time;
#ifdef FRAME_PROFILE
#include "frame-profile.inc"
#endif
static void publish(enum Phase next){
    phase=next;pthread_cond_broadcast(&available);
}
void submit_partial(void){
    pthread_mutex_lock(&graphics);
    if(phase!=STOP)publish(PARTIAL);
    while(phase==PARTIAL)pthread_cond_wait(&available,&graphics);
    int quit=phase==STOP;
    pthread_mutex_unlock(&graphics);
    if(quit)pthread_exit(NULL);
}
/* Called under lock. The old builder/GL pair has returned EMPTY. */
static void start_list(U id,W task){
    pthread_mutex_lock(&graphics);
    present_snapshot();
    list=task;scene_id=id;
    publish(BUILD);
    pthread_mutex_unlock(&graphics);
}
static void release_scene(void){
    snapshot_free=0;scene_id=0;
    if(pending_id){
        start_list(pending_id,pending_task);
        pending_id=0;
    }
    pthread_cond_broadcast(&cv);
}
static void *build_lists(void *unused){
    (void)unused;
    place_worker(2);
    pthread_mutex_lock(&graphics);
    for(;;){
        while(phase!=BUILD&&phase!=STOP)pthread_cond_wait(&available,&graphics);
        if(phase==STOP)break;
        W task=list;
        pthread_mutex_unlock(&graphics);
        U at=trace_timing?thread_us():0;
        gfx_prepare(task);
        pthread_mutex_lock(&graphics);
        if(phase==STOP)break;
        if(trace_timing)prepare_time=thread_us()-at;
        publish(COMPLETE);
    }
    pthread_mutex_unlock(&graphics);
    return NULL;
}
extern int gfx_half(W task,int max_insert);
extern void gfx_insert(void);
static int motion,inserted_here;
/* A completed packet is immutable until EMPTY. Leave it with GL across
 * callbacks so each intermediate frame occupies its own VI, without sleeping
 * or delaying input polling. The simulator can fill the next snapshot. */
static int held;
static U resume_vi;
static W inserted,blocked_insert,last_motion_scene;
static int motion_rate=256,motion_accum=0,last_gpu_busy=-1,slow_ticks=0,fast_ticks=0,pace_hold=0;
static U prev_run_us;
static U insert_cost;
/* Closed-loop variable-framerate controller: fixed-point motion_rate in
 * [0..256] controls the fraction of eligible intermediate frames emitted. */
static void motion_budget(int busy){
    last_gpu_busy=busy;
    if(busy<0)return;
    if(busy>=95){motion_rate-=48;fast_ticks=0;}
    else if(busy>=91){motion_rate-=20;fast_ticks=0;}
    else if(busy<=82&&!slow_ticks&&!pace_hold){motion_rate+=16;}
    if(motion_rate<0)motion_rate=0;
    else if(motion_rate>256)motion_rate=256;
}
static int motion_slots(W gap){
    if(gap!=2&&gap!=3)return 0;
    int total=(int)gap-1,want=0;
    for(int i=0;i<total;i++){
        motion_accum+=motion_rate;
        if(motion_accum>=256){motion_accum-=256;want++;}
    }
    blocked_insert+=(W)(total-want);
    return want;
}
static void mark_present(U now){
    last_video=now;
    if(issued>bench_start&&issued<=bench_start+180&&previous_present&&interval_count<180)
        intervals[interval_count++]=now-previous_present;
    previous_present=now;
}
static int consume(int split){
#ifdef FRAME_PROFILE
    trace_scene();
#endif
    int first=1;
    pthread_mutex_lock(&graphics);
    for(;;){
        U at=trace_timing?micros():0;
        while(phase!=PARTIAL&&phase!=COMPLETE)pthread_cond_wait(&available,&graphics);
        if(trace_timing){wait_time+=micros()-at;at=micros();}
        if(first){
            int mid;
            if(held){
                mid=held-1;
            }else if(motion){
                if(phase==COMPLETE){
                    W sid=(W)scene_id;
                    W gap=sid-last_motion_scene;
                    last_motion_scene=sid;
                    mid=gfx_half(sid,motion_slots(gap));
                }else{
                    last_motion_scene=0;
                    mid=gfx_half(0,0);
                }
            }else{
                mid=0;
            }
            int spread=split&&(held||mid>=1);
            held=0;
            gfx_begin(hw.get_current_framebuffer());first=0;
            if(mid){
                /* At COMPLETE all vertices, uniforms and atlas rows are
                 * detached from scene. The next guest can copy into its
                 * slot while SGX still owns the two draws. BUILD stays
                 * blocked until the last draw has consumed the packet. */
                if(!dual_scene){
                    pthread_mutex_lock(&lock);
                    snapshot_free=1;
                    pthread_cond_broadcast(&cv);
                    pthread_mutex_unlock(&lock);
                }
                for(int pass=0;pass<mid;pass++){
                    U begin=micros();
                    gfx_insert();gfx_end();
                    video(RETRO_HW_FRAME_BUFFER_VALID,width,height,0);
                    U now=micros();
                    U pass_us=now-begin;
                    insert_cost+=pass_us;
                    if(bench)mark_present(now);
                    frames++;inserted++;inserted_here=1;
                    if(pass_us>25000||(pass_us>19000&&++slow_ticks>=2)){
                        motion_rate=motion_rate>48?motion_rate-48:0;
                        slow_ticks=0;fast_ticks=0;
                    }else if(pass_us<=12000&&slow_ticks>0){
                        slow_ticks--;
                    }
                    if(spread){
                        if(mid==2&&pass_us>22000){
                            held=1;blocked_insert++;
                            if(gfx_motion_cancel)gfx_motion_cancel();
                        }else held=mid;
                        resume_vi=issued+1;
                        if(trace_timing)submit_time+=micros()-at;
                        pthread_mutex_unlock(&graphics);
                        return 1;
                    }
                    gfx_begin(hw.get_current_framebuffer());
                }
            }
        }
        gfx_submit();
        if(phase==COMPLETE){
            gfx_end();
            if(trace_timing){gfx_time+=prepare_time;submit_time+=micros()-at;}
#ifdef FRAME_PROFILE
            trace_submit();
#endif
            reuse_total+=reused_bytes;reused_bytes=0;
            vertex_loads+=loaded_vertices;vertex_hits+=cached_vertices;
            loaded_vertices=cached_vertices=0;
            publish(EMPTY);
            break;
        }
        if(trace_timing)submit_time+=micros()-at;
        publish(BUILD);
    }
    pthread_mutex_unlock(&graphics);
    return 0;
}
static void *simulate(void *unused){
    (void)unused;
    place_worker(3);
#ifdef NEAD
    nead_async_enable(1);
#endif
    U last=0;
    pthread_mutex_lock(&lock);
    for(;;){
        U starved=trace_timing&&last&&completed==issued?micros():0;
        while(completed==issued&&!stopping)pthread_cond_wait(&cv,&lock);
        if(stopping)break;
        running=completed+1;
#ifdef FRAME_PROFILE
        trace_guest_begin();
#endif
        current=&ticks[running&3];
        current->empty=starved?micros()-starved:0;
        pthread_mutex_unlock(&lock);
        U start=trace_timing?thread_us():0;
        U wall=trace_timing?micros():0;
        current->posted=current->queued=current->copied=0;
        current->draw=current->copy=0;
        m.buttons=current->buttons;
        m.stick_x=current->stick_x;m.stick_y=current->stick_y;
        W before=m.count;
        idle_cycles=0;
        limit=m.vi+1;advance();
        current->work=m.count-before-idle_cycles;
        current->pc=m.pc;
        if(trace_timing){
            current->cpu=thread_us()-start;
            current->idle=last?wall-last:0;
            U shown=current->prior_video;
            current->render_gap=last&&shown>last?shown-last:0;
            U start_host=last>current->last_return?last:current->last_return;
            current->host_gap=last&&current->entered>start_host?current->entered-start_host:0;
            current->done=last=micros();
            current->wall=last-wall;
#ifdef FRAME_PROFILE
            trace_guest_end(current);
#endif
        }
        pthread_mutex_lock(&lock);
        completed=running;
        pthread_cond_broadcast(&cv);
    }
    pthread_mutex_unlock(&lock);
    return NULL;
}
static void stop_worker(void){
    if(!started)return;
    pthread_mutex_lock(&feeding);
    feeder_exit=1;servicing=0;pthread_cond_signal(&need_pcm);
    pthread_mutex_unlock(&feeding);
    pthread_join(feeder,NULL);
    feeder_exit=staged=snapshot_free=0;
    pthread_mutex_lock(&lock);
    stopping=1;pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&lock);
    pthread_join(worker,NULL);started=0;
#ifdef NEAD
    nead_stop();
#endif
    if(bench)fprintf(stderr,"SNAPSHOTS queued=%u\n",queued_lists);
    pthread_mutex_lock(&graphics);
    publish(STOP);
    pthread_mutex_unlock(&graphics);
    pthread_join(builder,NULL);phase=EMPTY;
    if(frontend_pinned){
        sched_setaffinity(0,sizeof frontend_mask,&frontend_mask);
        frontend_pinned=0;
    }
    empty_count=0;empty_us=0;
#ifdef FRAME_PROFILE
    dump_trace();
#endif
    if(prof_log){
        fflush(prof_log);
        if(prof_log!=stderr)fclose(prof_log);
        prof_log=NULL;
    }
    live_prof=trace_timing=0;
    skip_debt_us=0;skip_last_us=0;skip_streak=0;frames_skipped=0;cap_next_us=0;
    stopping=cadence=held=0;resume_vi=0;
    inserted_here=0;inserted=blocked_insert=last_motion_scene=0;insert_cost=0;
    motion_rate=256;motion_accum=0;last_gpu_busy=-1;slow_ticks=fast_ticks=pace_hold=0;prev_run_us=0;
    previous_present=interval_count=0;
    last_video=last_return=render_gap=host_gap=0;
    memset(&playback,0,sizeof playback);
    issued=completed=scene_id=waiting_id=audio_id=pending_id=queued_lists=0;
    reused_bytes=0;
    vertex_loads=vertex_hits=loaded_vertices=cached_vertices=0;
    draw_work=other_work=overlap=0;
}
static U micros(void){
    struct timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);
    return (U)ts.tv_sec*1000000+ts.tv_nsec/1000;
}
static void reset_gl(void){
    direct_ccw=(width==640||width==800)&&height==480&&
               hw.get_current_framebuffer()==0;
    gfx_init();ready=1;
}
static void stop_gl(void){stop_worker();if(ready)gfx_stop();ready=0;}
static float detect_wide_aspect(void){
    const char *e=getenv("N64_WIDE_ASPECT");
    if(e&&e[0]){
        float a=strtof(e,NULL);
        if(a>1.35f&&a<=2.4f)return a;
    }
    const char *sess=getenv("OPENATM_PORT_SESSION");
    if((sess&&!strcmp(sess,"desktop"))||(getenv("DISPLAY")&&!sess))return 16.f/9.f;
    const char *fb=getenv("OPENATM_PORT_FB");
    FILE *ff=fopen(fb&&fb[0]?fb:"/dev/fb0","rb");
    if(ff){
        struct fb_var_screeninfo vi={0};
        int ok=ioctl(fileno(ff),FBIOGET_VSCREENINFO,&vi)==0;
        fclose(ff);
        if(ok&&vi.xres&&vi.yres){
            float hi=vi.xres>vi.yres?(float)vi.xres:(float)vi.yres;
            float lo=vi.xres>vi.yres?(float)vi.yres:(float)vi.xres;
            float a=lo>0.f?hi/lo:0.f;
            if(a>1.35f&&a<=2.4f)return a;
        }
    }
    return getenv("N64_DIRECT_CCW")?(5.f/3.f):(16.f/9.f);
}
static void sync_widescreen(int notify){
    int on=1;
    if(env){
        struct retro_variable v={"n64_widescreen",NULL};
        if(env(RETRO_ENVIRONMENT_GET_VARIABLE,&v)&&v.value&&!strcmp(v.value,"Off"))on=0;
    }
    const char *e=getenv("N64_WIDESCREEN");
    if(e&&e[0])on=strcmp(e,"0")!=0;
    widescreen=on;
    float aspect=on?wide_aspect:4.f/3.f;
    float scale=on?(4.f/3.f)/wide_aspect:1.f;
    if(gfx_widescreen)gfx_widescreen(scale);
    if(notify&&env){
        struct retro_game_geometry g={width,height,width,height,aspect};
        env(RETRO_ENVIRONMENT_SET_GEOMETRY,&g);
    }
}
static void parse_resolution(const char *s,W *w,W *h){
    if(!s||!s[0])return;
    int v=atoi(s);
    if(v==320){*w=320;*h=240;}
    else if(v==428){*w=428;*h=320;}
    else if(v==480){*w=480;*h=360;}
    else if(v==640){*w=640;*h=480;}
    else if(v==800){*w=800;*h=480;}
}
static void sync_options(int notify){
    sync_widescreen(notify);
    if(!getenv("FORCE_WIDTH")&&!direct_ccw){
        W nw=480,nh=360;
        if(env){
            struct retro_variable v={"n64_resolution",NULL};
            if(env(RETRO_ENVIRONMENT_GET_VARIABLE,&v)&&v.value)parse_resolution(v.value,&nw,&nh);
        }
        if(nw!=width||nh!=height){
            width=nw;height=nh;
            if(notify&&env){
                struct retro_game_geometry g={width,height,width,height,widescreen?wide_aspect:4.f/3.f};
                env(RETRO_ENVIRONMENT_SET_GEOMETRY,&g);
            }
        }
    }
    int fs_on=1;
    if(env){
        struct retro_variable v={"n64_frameskip",NULL};
        if(env(RETRO_ENVIRONMENT_GET_VARIABLE,&v)&&v.value&&!strcmp(v.value,"Off"))fs_on=0;
    }
    const char *fe=getenv("N64_FRAMESKIP");
    if(fe&&fe[0])fs_on=strcmp(fe,"0")!=0;
    if(fs_on!=frameskip_mode){
        frameskip_mode=fs_on;
        __atomic_store_n(&skip_debt_us,0,__ATOMIC_RELEASE);
        __atomic_store_n(&skip_streak,0,__ATOMIC_RELAXED);
        skip_last_us=0;
    }
    int cap=60;
    if(env){
        struct retro_variable v={"n64_fps_cap",NULL};
        if(env(RETRO_ENVIRONMENT_GET_VARIABLE,&v)&&v.value){
            int parsed=atoi(v.value);
            if(parsed==20||parsed==30||parsed==40||parsed==50||parsed==60)cap=parsed;
        }
    }
    const char *ce=getenv("N64_FPS_CAP");
    if(ce&&ce[0]){
        int parsed=atoi(ce);
        if(parsed==20||parsed==30||parsed==40||parsed==50||parsed==60)cap=parsed;
    }
    if(cap!=fps_cap){fps_cap=cap;cap_next_us=0;}
    int m_on=0;
    if(env){
        struct retro_variable v={"n64_motion",NULL};
        if(env(RETRO_ENVIRONMENT_GET_VARIABLE,&v)&&v.value&&!strcmp(v.value,"On"))m_on=1;
    }
    const char *me=getenv("N64_MOTION");
    if(me&&me[0])m_on=strcmp(me,"0")!=0;
#ifdef FRAME_PROFILE
    if(profiling)m_on=0;
#endif
    if(m_on!=motion){
        motion=m_on;
        motion_rate=256;motion_accum=0;last_motion_scene=0;
        last_gpu_busy=-1;slow_ticks=fast_ticks=pace_hold=0;prev_run_us=0;
        if(!m_on){held=0;resume_vi=0;}
    }
    if(gfx_motion)gfx_motion(m_on);
    if(!started){
        W ev=1;
        if(env){
            struct retro_variable v={"n64_latency",NULL};
            if(env(RETRO_ENVIRONMENT_GET_VARIABLE,&v)&&v.value){
                if(!strcmp(v.value,"Low"))ev=0;
                else if(!strcmp(v.value,"Buffered"))ev=2;
            }
        }
        const char *ee=getenv("N64_EXTRA_VI");
        if(ee&&ee[0]){int v=atoi(ee);ev=v<0?0:(v>2?2:(W)v);}
        if(getenv("N64_SHALLOW"))ev=0;
        extra_vi=ev;
        submit_early=extra_vi&&!getenv("N64_LATE_SUBMIT");
    }
}
void retro_set_environment(retro_environment_t cb){
    env=cb;
    static const struct retro_variable vars[]={
        {"n64_widescreen","Widescreen; On|Off"},
        {"n64_resolution","Resolution; 480x360|320x240|428x320|640x480|800x480"},
        {"n64_fps_patch","60 FPS Patch; Auto|Off"},
        {"n64_frameskip","Auto Frameskip; Auto|Off"},
        {"n64_fps_cap","Frame Cap; 60|50|40|30|20"},
        {"n64_motion","60 FPS Motion; Off|On"},
        {"n64_latency","Input Latency; Balanced|Low|Buffered"},
        {NULL,NULL}
    };
    if(env)env(RETRO_ENVIRONMENT_SET_VARIABLES,(void*)vars);
}
void retro_set_video_refresh(retro_video_refresh_t cb){video=cb;}
void retro_set_input_state(retro_input_state_t cb){pad=cb;}
void retro_set_input_poll(retro_input_poll_t cb){poll=cb;}
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb){batch=cb;}
void retro_set_audio_sample(retro_audio_sample_t cb){(void)cb;}
void retro_set_controller_port_device(unsigned port,unsigned device){(void)port;(void)device;}
void retro_init(void){}
static void unload(void){
    stop_worker();stop_gl();
#ifdef NATIVE_JIT
    extern void release_code(void);
    release_code();
#endif
}
void retro_deinit(void){unload();}
unsigned retro_api_version(void){return RETRO_API_VERSION;}
void retro_get_system_info(struct retro_system_info *info){
    *info=(struct retro_system_info){"Force Native","0.2","z64|n64|v64",true,false};
}
void retro_get_system_av_info(struct retro_system_av_info *info){
    *info=(struct retro_system_av_info){{width,height,width,height,widescreen?wide_aspect:4.f/3},{60.02,48000}};
}
bool retro_load_game(const struct retro_game_info *game){
    if(n64_set_fps_patch){
        int fp=1;
        if(env){
            struct retro_variable v={"n64_fps_patch",NULL};
            if(env(RETRO_ENVIRONMENT_GET_VARIABLE,&v)&&v.value&&!strcmp(v.value,"Off"))fp=0;
        }
        const char *fe=getenv("N64_FPS_PATCH");
        if(fe&&fe[0])fp=strcmp(fe,"0")!=0;
        n64_set_fps_patch(fp);
    }
    if(!game||!game->path||strlen(game->path)>=sizeof path||boot(game->path))return false;
    dual_scene=!getenv("N64_SINGLE_SCENE");
    snapshot_mode(dual_scene);
    strcpy(path,game->path);
    const char *size=getenv("FORCE_WIDTH");
    width=480;height=360;
    if(size&&size[0]){
        width=atoi(size);
        if(width!=320&&width!=428&&width!=480&&width!=640&&width!=800)return false;
        height=width==800?480:(width==428?320:width*3/4);
    }else if(env){
        struct retro_variable v={"n64_resolution",NULL};
        if(env(RETRO_ENVIRONMENT_GET_VARIABLE,&v)&&v.value)parse_resolution(v.value,&width,&height);
    }
    wide_aspect=detect_wide_aspect();
    sync_widescreen(0);
    bench=getenv("N64_BENCH_WARMUP")!=NULL;
    walk=bench&&getenv("N64_WALK")!=NULL;
    const char *lp=!bench?getenv("N64_LIVE_PROFILE"):NULL;
    live_prof=(lp!=NULL&&lp[0]!=0);
    trace_timing=bench||live_prof;
    if(prof_log&&prof_log!=stderr)fclose(prof_log);
    prof_log=NULL;
    if(live_prof){
        prof_log=(strcmp(lp,"-")==0)?stderr:fopen(lp,"a");
        if(!prof_log)prof_log=stderr;
        prof_win_start=prof_last_tick=prof_max_tick=0;
        prof_slow25=prof_sgx_sum=prof_sgx_n=prof_sgx_max=0;
        prof_prev_blk=prof_prev_inv=0;
        prof_prev_trap=prof_prev_nat=prof_prev_int=0;
        int jit_on=0;
        if(jit_live_stats)jit_live_stats(&prof_prev_blk,&prof_prev_inv,&prof_prev_trap,&prof_prev_nat,&prof_prev_int,&jit_on);
        fprintf(prof_log,"PROF_START game=%s render=%ux%u jit=%d wide=%d aspect=%.3f\n",game->path,width,height,jit_on,widescreen,widescreen?wide_aspect:4.f/3.f);
        fflush(prof_log);
    }
#ifdef FRAME_PROFILE
    profiling=bench&&getenv("N64_FRAME_PROFILE")!=NULL;
    memset(&meter,0,sizeof meter);
    meter.enabled=bench&&getenv("N64_PCM_STATS")!=NULL;
#endif
    walk_count=0;
    bench_start=bench?atoi(getenv("N64_BENCH_WARMUP")):0;
    uncapped=getenv("N64_BENCH_UNCAPPED")!=NULL;
    sync_options(0);
    if(bench)fprintf(stderr,"N64 snapshots=%d\n",1+dual_scene);
    if(bench)fprintf(stderr,"N64 pipeline extra_vi=%u\n",extra_vi);
    if(bench)fprintf(stderr,"N64 QA output limited to 20 percent, start after VI %u\n",walk?2760:bench_start-extra_vi);
    int patched=n64_rom_patched?n64_rom_patched():0;
    int exp=n64_expansion_pak?n64_expansion_pak():0;
    if(getenv("N64_EXPANSION_PAK"))exp=1;
    fprintf(stderr,"Force Native render=%ux%u wide=%d aspect=%.3f fps_patch=%d rdram=%uMB frameskip=%d fps_cap=%d motion=%d extra_vi=%u\n",width,height,widescreen,widescreen?wide_aspect:4.f/3.f,patched,exp?8u:4u,frameskip_mode,fps_cap,motion,extra_vi);
    hw=(struct retro_hw_render_callback){.context_type=RETRO_HW_CONTEXT_OPENGLES2,
        .context_reset=reset_gl,.context_destroy=stop_gl,.depth=true,.bottom_left_origin=true};
    return env(RETRO_ENVIRONMENT_SET_HW_RENDER,&hw);
}
void retro_unload_game(void){unload();}
void retro_reset(void){stop_worker();if(boot(path))die(0,0,"cartridge");}
void pollpad(void){}
void pcm(W addr,W length){
    if(addr>=RAM||length>RAM-addr)return;
    while(length){
        if(current->queued==sizeof current->samples){
            pthread_mutex_lock(&lock);
            audio_id=running;
            pthread_cond_broadcast(&cv);
            while(audio_id&&!stopping)pthread_cond_wait(&cv,&lock);
            int quit=stopping;
            pthread_mutex_unlock(&lock);
            if(quit)return;
        }
        W n=sizeof current->samples-current->queued;
        if(n>length)n=length;
        for(W i=0;i<n/2;i++)current->samples[current->queued/2+i]=rh(BASE+addr+i*2);
        current->queued+=n;addr+=n;length-=n;
    }
}
void frame(W task){
    if(!ready)return;
    U at=trace_timing?micros():0;
    pthread_mutex_lock(&lock);
    // Optional output FPS cap (20/30/40/50/60): drops rendering only, keeping 60 Hz logic & audio.
    if(fps_cap<60&&!motion&&!uncapped){
        U now=micros(),period=1000000u/(U)fps_cap;
        if(!cap_next_us||now>cap_next_us+200000u)cap_next_us=now;
        if(now+1500u<cap_next_us){
            frames_skipped++;
            pthread_mutex_unlock(&lock);
            return;
        }
        cap_next_us+=period;
        if(cap_next_us<now)cap_next_us=now+period;
    }
    // Drop rendering (never game logic or IRQs) when behind 60.02 Hz real-time.
    // Cap streak at 1 so visual rate never collapses below half the native rate.
    if(frameskip_mode&&!motion&&!uncapped&&__atomic_load_n(&skip_streak,__ATOMIC_RELAXED)<1){
        I debt=__atomic_load_n(&skip_debt_us,__ATOMIC_ACQUIRE);
        if(debt>16661||(debt>8330&&scene_id)){
            __atomic_store_n(&skip_streak,1,__ATOMIC_RELAXED);
            frames_skipped++;
            pthread_mutex_unlock(&lock);
            return;
        }
    }
    __atomic_store_n(&skip_streak,0,__ATOMIC_RELAXED);
    if(scene_id&&((!dual_scene&&!snapshot_free)||pending_id)){
        waiting_id=running;
        pthread_cond_broadcast(&cv);
        while(scene_id&&((!dual_scene&&!snapshot_free)||pending_id)&&!stopping)pthread_cond_wait(&cv,&lock);
        waiting_id=0;
    }
    int quit=stopping,alternate=scene_id!=0&&dual_scene;
    pthread_mutex_unlock(&lock);
    if(quit)return;
    U copy_start=trace_timing?micros():0;
    current->copied+=capture_snapshot(alternate);
    if(trace_timing)current->copy+=micros()-copy_start;
    current->posted=1;
    pthread_mutex_lock(&lock);
    if(scene_id){
        pending_task=task;pending_id=running;queued_lists++;
    }else start_list(running,task);
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&lock);
    if(trace_timing)current->draw+=micros()-at;
}
static void input_now(struct Tick *t){
    static const unsigned masks[16]={0x8000,0x4000,0x2000,0x1000,0x800,0x400,0x200,0x100,
        1,2,32,16,0x2000,4,8,0};
    t->buttons=0;
    for(unsigned i=0;i<16;i++)if(pad(0,RETRO_DEVICE_JOYPAD,0,i))t->buttons|=masks[i];
    t->stick_x=pad(0,RETRO_DEVICE_ANALOG,0,0)*80/32768;
    t->stick_y=-pad(0,RETRO_DEVICE_ANALOG,0,1)*80/32768;
    if(!t->stick_x)t->stick_x=!!(t->buttons&256)*70-!!(t->buttons&512)*70;
    if(!t->stick_y)t->stick_y=!!(t->buttons&2048)*70-!!(t->buttons&1024)*70;
}
static void audio_now(struct Tick *t){
    // Keep the mixer and system volume intact. Limit all replay output.
    if(batch&&t->queued){
        int mute=bench&&(issued<=(walk?2760+extra_vi:bench_start)||issued>bench_start+180);
        play_pcm(&playback,t->samples,t->queued/4,micros(),mute,bench,PCM_SINK);
    }
    t->queued=0;
}
void retro_run(void){
    if(env){
        bool updated=false;
        if(env(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE,&updated)&&updated)sync_options(1);
    }
    if(frameskip_mode&&!motion&&!uncapped){
        U rnow=micros();
        if(skip_last_us){
            U dt=rnow-skip_last_us;
            I d=__atomic_load_n(&skip_debt_us,__ATOMIC_RELAXED);
            // Reset across menu pauses and one-time compile/load stalls.
            if(dt>50000){
                d=0;
                __atomic_store_n(&skip_streak,0,__ATOMIC_RELAXED);
            }else if(dt>17500){
                d+=(I)dt-16661;
            }else{
                // Frontend paces on-time frames to ~16.66 ms; drain debt explicitly.
                d-=4000;
            }
            if(d<0)d=0;
            if(d>33322)d=33322;
            __atomic_store_n(&skip_debt_us,d,__ATOMIC_RELEASE);
        }
        skip_last_us=rnow;
    }
    if(motion&&!uncapped){
        U run_now=micros();
        U dt=prev_run_us?run_now-prev_run_us:0;
        prev_run_us=run_now;
        if(dt>19500&&dt<200000){
            fast_ticks=0;pace_hold=15;
            if(++slow_ticks>=3){
                motion_rate=motion_rate>32?motion_rate-32:0;
                slow_ticks=0;
            }
        }else if(dt>0&&dt<=17500){
            if(slow_ticks>0)slow_ticks--;
            if(pace_hold>0)pace_hold--;
            if(!pace_hold&&(last_gpu_busy<0||last_gpu_busy<=82)&&++fast_ticks>=15){
                if(motion_rate<256)motion_rate=motion_rate+16>256?256:motion_rate+16;
                fast_ticks=0;
            }
        }
    }
    inserted_here=0;
    struct Tick *next=&ticks[(issued+1)&3];
    if(trace_timing){
        next->entered=micros();next->prior_video=last_video;next->last_return=last_return;
    }
    poll();input_now(next);
    pthread_mutex_lock(&lock);
    U target=issued>extra_vi?issued-extra_vi:0;
    issued++;
    W vi=issued>extra_vi?(W)(issued-extra_vi):0;
    struct Tick *prev=&ticks[target&3];
    if(!started){
        if(pthread_create(&feeder,NULL,guard_audio,NULL))die(0,0,"audio deadline worker");
        if(pthread_create(&builder,NULL,build_lists,NULL))die(0,0,"graphics worker");
        if(pthread_create(&worker,NULL,simulate,NULL))die(0,0,"CPU worker");
        /* Pin GLES after the other threads inherit the launcher mask. */
        place_worker(1);
        started=1;
    }else pthread_cond_broadcast(&cv);
    int defer=!motion&&overlap&&(B)((cadence<<1)|1)==0x55;
    service_window(1);
    int shown=0;
    for(;;){
        if(audio_id&&audio_id<=target){
            pthread_mutex_unlock(&lock);
            service_window(0);audio_now(prev);service_window(1);
            pthread_mutex_lock(&lock);
            audio_id=0;
            pthread_cond_broadcast(&cv);
            continue;
        }
        /* Another list for this VI must never wait behind a held scene. */
        int drain=(waiting_id&&waiting_id<=target)||(pending_id&&pending_id<=target);
        if(held&&issued<resume_vi&&!drain){
            if(completed>=target)break;
            pthread_cond_wait(&cv,&lock);
            continue;
        }
        if(staged||(scene_id&&scene_id<=target&&
           (scene_id<target||!defer||waiting_id==target||pending_id==target))){
            U at=bench&&completed<target?micros():0;
            if(staged)staged=0;
            else{
                pthread_mutex_unlock(&lock);
                int partial=consume(!drain);
                pthread_mutex_lock(&lock);
                if(partial)continue;
                release_scene();
            }
            pthread_mutex_unlock(&lock);
#ifdef FRAME_PROFILE
            U callback_start=gl_trace?micros():0;
#endif
            video(RETRO_HW_FRAME_BUFFER_VALID,width,height,0);
            if(bench){
                U now=micros();
                last_video=now;
#ifdef FRAME_PROFILE
                trace_present(vi,now,callback_start);
#endif
                if(walk&&vi>2760&&vi<=9960&&previous_present&&walk_count<120)
                    walk_intervals[walk_count++]=now-previous_present;
                mark_present(now);
            }
            frames++;shown=1;
            pthread_mutex_lock(&lock);
            if(at){
                U end=completed>=target?prev->done:micros();
                if(end>at){early++;early_us+=end-at;}
            }
            continue;
        }
        if(completed>=target)break;
        pthread_cond_wait(&cv,&lock);
    }
    if(!held&&scene_id&&scene_id==target){
        deferred++;
        /* This tick is complete, so no additional list can write this
         * frame. Release the snapshot now, keep the same presentation VI. */
        if(submit_early){
            pthread_mutex_unlock(&lock);
            consume(0);
            pthread_mutex_lock(&lock);
            release_scene();staged=1;
        }
    }
    /* With queued input the frontend owns only target. Let simulation
     * finish the next VI concurrently with presentation. Keep the
     * original drain in shallow mode, where no extra slots are issued. */
    while(!extra_vi&&!motion&&target&&!overlap&&completed<target+1&&!waiting_id&&!audio_id)
        pthread_cond_wait(&cv,&lock);
    pthread_mutex_unlock(&lock);
    if(!shown&&!inserted_here)video(NULL,width,height,0);
    service_window(0);
    if(target){
        record_work(prev->posted,prev->work);
        audio_now(prev);
        if(trace_timing){
            worker_us+=prev->cpu;cpu_wall+=prev->wall;
            draw_wait+=prev->draw;copy_us+=prev->copy;
            input_wait+=prev->idle;copy_bytes+=prev->copied;
            empty_us+=prev->empty;empty_count+=prev->empty!=0;
            render_gap+=prev->render_gap;host_gap+=prev->host_gap;
        }
    }
#ifdef FRAME_PROFILE
    if(meter.enabled)sample_output(vi,micros(),issued==bench_start+180);
#endif
    if((bench||motion)&&vi&&!(vi%5)){
        int busy=openatm_monitor_gpu(micros()/1000);
        if(motion)motion_budget(busy);
        if(bench&&busy>=0)fprintf(stderr,"SGX vi=%u busy=%d\n",vi,busy);
    }
    if(bench&&vi&&!(vi%60)){
        if(walk&&vi>2760&&vi<=9960){
            fprintf(stderr,"WALK vi=%u",vi);
            for(W j=0;j<walk_count;j++)fprintf(stderr," %u",walk_intervals[j]);
            fputc('\n',stderr);
            walk_count=0;
        }
        fprintf(stderr,"TEMPO pitch_q16=%d stretch=%u shorten=%u bridge=%u\n",
                NOMINAL,playback.stretched,playback.shortened,playback.repeated);
        playback.stretched=playback.shortened=playback.repeated=0;
        mesh_report();
        if(motion)fprintf(stderr,"MOTION originals=%u inserted=%u budget_skips=%u pass_us=%llu pending=%u rate=%d\n",
            frames-inserted,inserted,blocked_insert,(unsigned long long)insert_cost,held==2,motion_rate);
        inserted=blocked_insert=0;insert_cost=0;
        fprintf(stderr,"RATE q16=%d min=%u max=%u balance=%d\n",playback.speed,
                playback.min_step,playback.max_step,playback.balance);
        playback.min_step=playback.max_step=0;
        fprintf(stderr,"FEED gap_us=%u max_debt=%d repairs=%u added=%u services=%u\n",
                playback.max_gap,playback.worst_debt,playback.repairs,playback.extra,playback.services);
        playback.services=0;
        playback.max_gap=playback.worst_debt=playback.repairs=playback.extra=0;
        if(issued==bench_start+180){
            fprintf(stderr,"PRESENT_US");
            for(W j=0;j<interval_count;j++)fprintf(stderr," %u",intervals[j]);
            fputc('\n',stderr);
        }
        if(issued==bench_start+60){
            W cpu=read_frequency("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq");
            W gpu=read_frequency("/sys/module/pvrsrvkm_sgx540_130/parameters/gpu_mhz");
            fprintf(stderr,"CLOCK cpu_khz=%u gpu_mhz=%u\n",cpu,gpu);
        }
        FILE *file=fopen("/proc/meminfo","r");
        if(file){
            char line[128];unsigned kb=0,inactive=0,dirty_kb=0,writing=0;
            while(fgets(line,sizeof line,file)){
                if(sscanf(line,"MemFree: %u",&kb)==1&&kb>=32768)break;
                if(sscanf(line,"Inactive(file): %u",&inactive)==1)continue;
                if(sscanf(line,"Dirty: %u",&dirty_kb)==1)continue;
                if(sscanf(line,"Writeback: %u",&writing)==1)break;
            }
            fclose(file);
            fprintf(stderr,"Free RAM %u kB\n",kb);
            // SD reads populate the Linux file cache. Count at most half
            // the clean inactive pages, excluding tmpfs and anonymous RAM.
            if(kb&&kb<32768){
                unsigned clean=inactive>dirty_kb+writing?inactive-dirty_kb-writing:0;
                fprintf(stderr,"Inactive clean file estimate %u kB\n",clean);
                if(kb+clean/2<32768||(kb<16384&&clean<32768))die(prev->pc,kb,"memory pressure");
            }
        }
        fprintf(stderr,"NATIVE vi=%u frames=%u draws=%u triangles=%u uploads=%u bytes=%u gfx_us=%llu pc=%08x\n",
                vi,frames,calls,tris,uploads,bytes,(unsigned long long)gfx_time,prev->pc);
        if(frames_skipped)fprintf(stderr,"FRAMESKIP vi=%u skipped=%u debt_us=%d\n",
                vi,frames_skipped,__atomic_load_n(&skip_debt_us,__ATOMIC_RELAXED));
        frames_skipped=0;
        fprintf(stderr,"SNAPSHOT bytes=%u worker_us=%llu\n",copy_bytes,(unsigned long long)worker_us);
        fprintf(stderr,"STREAM vertices=%u index_bytes=%u deferred=%u reused_bytes=%u\n",sent_vertices,index_bytes,deferred,reuse_total);
        sent_vertices=index_bytes=deferred=reuse_total=0;
        fprintf(stderr,"VTX requested=%u hits=%u\n",vertex_loads,vertex_hits);
        vertex_loads=vertex_hits=0;
        fprintf(stderr,"SYNC cpu_wall=%llu draw_wait=%llu copy_us=%llu input_wait=%llu\n",
                (unsigned long long)cpu_wall,(unsigned long long)draw_wait,
                (unsigned long long)copy_us,(unsigned long long)input_wait);
        fprintf(stderr,"QUEUE empty=%u empty_us=%llu\n",empty_count,(unsigned long long)empty_us);
        empty_count=0;empty_us=0;
        fprintf(stderr,"PIPELINE early=%u overlap_us=%llu\n",early,(unsigned long long)early_us);
        fprintf(stderr,"GAPS through_video_us=%llu frontend_us=%llu\n",
                (unsigned long long)render_gap,(unsigned long long)host_gap);
        render_gap=host_gap=0;
        early=0;early_us=0;
        cpu_wall=draw_wait=copy_us=input_wait=0;
        fprintf(stderr,"BUILD submit_us=%llu ready_wait_us=%llu\n",
                (unsigned long long)submit_time,(unsigned long long)wait_time);
        submit_time=wait_time=0;
        worker_us=0;
        frames=calls=tris=uploads=bytes=copy_bytes=0;gfx_time=0;
    }
    if(live_prof){
        U now_tick=micros();
        if(!prof_win_start)prof_win_start=now_tick;
        if(prof_last_tick){
            U dt=now_tick-prof_last_tick;
            if(dt>prof_max_tick)prof_max_tick=dt;
            if(dt>25000)prof_slow25++;
        }
        prof_last_tick=now_tick;
        if(vi&&!(vi%15)){
            int busy=openatm_monitor_gpu(now_tick/1000);
            if(busy>=0){prof_sgx_sum+=(W)busy;prof_sgx_n++;if((W)busy>prof_sgx_max)prof_sgx_max=(W)busy;}
        }
        if(prof_log&&vi&&!(vi%60)){
            U wall_us=now_tick>prof_win_start?now_tick-prof_win_start:1;
            double wall_s=wall_us/1e6;
            W blk=0,inv=0;U trap=0,nat=0,intr=0;int jit_on=0;
            if(jit_live_stats)jit_live_stats(&blk,&inv,&trap,&nat,&intr,&jit_on);
            unsigned ram_kb=0;
            FILE *mf=fopen("/proc/meminfo","r");
            if(mf){
                char ln[128];
                while(fgets(ln,sizeof ln,mf))if(sscanf(ln,"MemFree: %u",&ram_kb)==1)break;
                fclose(mf);
            }
            fprintf(prof_log,
                "PROF vi=%u wall_ms=%u vi_s=%.1f fps=%.1f max_tick_ms=%.1f slow25=%u "
                "cpu_ms=%u draw_wait_ms=%u copy_ms=%u gfx_ms=%u submit_ms=%u wait_ms=%u "
                "sgx_avg=%u sgx_max=%u draws=%u tris=%u up=%u up_kb=%u "
                "jit_blk=+%u jit_inv=+%u jit_trap=+%llu jit_nat=%llu jit_int=%llu ram_kb=%u pc=%08x\n",
                vi,(unsigned)(wall_us/1000),60.0/wall_s,frames/wall_s,prof_max_tick/1000.0,prof_slow25,
                (unsigned)(worker_us/1000),(unsigned)(draw_wait/1000),(unsigned)(copy_us/1000),
                (unsigned)(gfx_time/1000),(unsigned)(submit_time/1000),(unsigned)(wait_time/1000),
                prof_sgx_n?prof_sgx_sum/prof_sgx_n:0,prof_sgx_max,
                calls,tris,uploads,bytes/1024,
                blk-prof_prev_blk,inv-prof_prev_inv,(unsigned long long)(trap-prof_prev_trap),
                (unsigned long long)(nat-prof_prev_nat),(unsigned long long)(intr-prof_prev_int),
                ram_kb,prev->pc);
            fflush(prof_log);
            prof_prev_blk=blk;prof_prev_inv=inv;prof_prev_trap=trap;prof_prev_nat=nat;prof_prev_int=intr;
            prof_win_start=now_tick;prof_max_tick=0;prof_slow25=0;
            prof_sgx_sum=prof_sgx_n=prof_sgx_max=0;
            worker_us=cpu_wall=draw_wait=copy_us=input_wait=gfx_time=submit_time=wait_time=0;
            frames=calls=tris=uploads=bytes=copy_bytes=0;
        }
    }
    if(trace_timing)last_return=micros();
}
