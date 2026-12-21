#ifdef CORE
#define _GNU_SOURCE
#include "affinity.h"
#include "psx.h"
#include "cadence.h"
#include "output_pcm.h"
#include <time.h>
#include <pthread.h>
#include <GLES2/gl2.h>
#include "libretro.h"
#include "openatm-monitor.h"
extern int gpu_init(void),render(const Stream*,W,const Stream*);
extern void gpu_stop(void),gpu_report(void);
extern void gpu_prepare(const Stream *,W),gpu_decode(const Stream *),gpu_async(int),gpu_cancel(void);
extern W gpu_cost(void);
extern int fixed_atlas;
extern W gpu_unpack_us,gpu_submit_us;
extern W draws,triangles,uploads,bytes,skipped;
static retro_environment_t env;
static retro_input_poll_t poll;
static retro_input_state_t pad;
static retro_video_refresh_t video;
static retro_audio_sample_t sample;
static retro_audio_sample_batch_t batch;
static W pcm_frames,pcm_peak,pcm_signal;
static PcmOutput speaker;
static W sent_frames,output_peak;
static struct retro_hw_render_callback hw;
/* One displayed stream, one completed stream, one being generated. The
 * worker can fill the spare slot while the LCD flip blocks the frontend. */
static Stream queue[3];
static W consumed,errors[3];
static uint64_t times[3];
static pthread_t worker;
static pthread_t geometry;
static pthread_cond_t job=PTHREAD_COND_INITIALIZER;
static int has_geometry,layout_ready;
static cpu_set_t initial;
static int pinned;
static pthread_cond_t cv=PTHREAD_COND_INITIALIZER;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static W ahead,key_frame,max_age,late_keys;
static W request,done,keys,stop,started,ready,bench,presented;
static uint64_t cpu,begin,swap,draw;
static W total_presented;
enum { SHORT=244, RACE=4200 };
static W end_tick,free_run,rate,rendered,limited;
static DisplayClock display_clock;
enum { FULL, CPU_ONLY, GP0_ONLY, NO_LCD };
static int stage,pipeline,streaming;
enum { STEP=1024 };
typedef struct { W len,pgxp,mode; } Prefix;
static struct { W tick,count; Prefix part[MAX_GP/STEP]; } feed[3];
static W reading,part,next_word;
extern void gpu_prefix(const Stream *,W,W,W,W);
extern uint64_t fifo_empty_us,fifo_full_us;
extern void gte_probe_init(int),gte_probe_finish(void);
static H replay[RACE];
static struct { uint64_t time; W shown; } pace[RACE];
static struct {
    uint64_t at,finish,idle,geometry,geometry_end,refill,full,empty,render,flip,end;
    W prefixes,early_words,mode_change;
    TickProfile p;
    uint64_t wall,wait,pcm,gl,video;
    W submitted,draws,triangles,uploads,bytes,prep,unpack,submit;
} trace[244];
static uint64_t thread_ns(void){
    struct timespec ts;
    if(clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts))return 0;
    return (uint64_t)ts.tv_sec*1000000000+ts.tv_nsec;
}
static void report_ticks(void){
    for(W i=0;i<244;i++){
        const typeof(trace[0]) *r=trace+i;
        const TickProfile *p=&r->p;
        fprintf(stderr,"PSX_FLOW tick=%u cpu=%llu finish=%llu idle=%llu gp=%llu gp_end=%llu refill=%llu full=%llu empty=%llu gl=%llu flip=%llu end=%llu prefixes=%u early=%u mode_change=%u\n",
            i+1,r->at,r->finish,r->idle,r->geometry,r->geometry_end,r->refill,r->full,r->empty,r->render,r->flip,r->end,r->prefixes,r->early_words,r->mode_change);
        fprintf(stderr,"PSX_COST tick=%u wall=%llu thread=%llu compile=%llu publish=%llu spu=%llu cd=%llu dma=%llu gte_ns=%llu samples=%u calls=%u blocks=%u words=%u ops=%u native=%u fast=%u wait=%llu pcm=%llu gl=%llu video=%llu shown=%u draws=%u triangles=%u uploads=%u bytes=%u loops=%u pairs=%u prep=%u unpack=%u upload=%u\n",
            i+1,r->wall,p->thread/1000,p->compile/1000,p->publish/1000,p->spu/1000,p->cd/1000,p->dma/1000,
            p->gte,p->samples,p->calls,p->blocks,p->words,p->ops,p->native,p->fast,
            r->wait,r->pcm,r->gl,r->video,r->submitted,r->draws,r->triangles,r->uploads,r->bytes,p->loops,p->pairs,r->prep,r->unpack,r->submit);
    }
}
static uint64_t us(void){
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000+t.tv_nsec/1000;
}
/* First frame queries depth on the GL owner. For later frames the producer
 * owns atlas state and VRAM. A queue slot is reusable only after its END
 * command has been consumed and the frontend requests the following tick. */
/* Only publish append-only ranges. Each boundary records its own PGXP
 * watermark so thread scheduling cannot change the coordinates used. */
void gp_progress(void){
    if(!streaming||done==0||out->len<next_word)return;
    next_word=out->len+STEP;
    pthread_mutex_lock(&lock);
    typeof(feed[0]) *f=feed+(done+1)%3;
    if(f->tick!=done+1){f->tick=done+1;f->count=0;}
    f->part[f->count++]=(Prefix){out->len,out->pgxp_len,m.mode};
    pthread_cond_signal(&job);
    pthread_mutex_unlock(&lock);
}
int gp_refill(W *len,W *pgxp,W decoded){
    uint64_t at=profiling?us():0;
    pthread_mutex_lock(&lock);
    typeof(feed[0]) *f=feed+reading%3;
    if(profiling&&done<reading)trace[reading-1].early_words=decoded;
    while(!stop&&done<reading&&part==f->count)pthread_cond_wait(&job,&lock);
    int more=!stop&&part<f->count;
    if(more){
        Prefix p=f->part[part++];*len=p.len;*pgxp=p.pgxp;
    }else if(!stop){
        *len=queue[reading%3].len;*pgxp=queue[reading%3].pgxp_len;
    }
    pthread_mutex_unlock(&lock);
    if(profiling)trace[reading-1].refill+=us()-at;
    return more;
}
static void *prepare(void *unused){
    (void)unused;
    pin_worker(3,"geometry",NULL);
    W processed=1;
    pthread_mutex_lock(&lock);
    for(;;){
        typeof(feed[0]) *f=feed+(processed+1)%3;
        while(!stop&&(!layout_ready||(processed==done&&f->tick!=processed+1)))pthread_cond_wait(&job,&lock);
        if(stop)break;
        W slot=(++processed)%3;
        reading=processed;part=1;
        int early=f->tick==reading;
        Prefix p=early?f->part[0]:(Prefix){0};
        if(profiling){
            trace[reading-1].geometry=us();
            fifo_full_us=0;
        }
        pthread_mutex_unlock(&lock);
        if(early)gpu_prefix(queue+slot,slot,p.len,p.pgxp,p.mode);
        else gpu_prepare(queue+slot,slot);
        if(profiling){
            typeof(trace[0]) *r=trace+reading-1;
            pthread_mutex_lock(&lock);
            r->geometry_end=us();r->full=fifo_full_us;
            if(reading==244)pthread_cond_signal(&job);
            pthread_mutex_unlock(&lock);
        }
        pthread_mutex_lock(&lock);
    }
    pthread_mutex_unlock(&lock);
    return NULL;
}
#ifdef ARM_SAMPLER
extern void arm_observe(W,int,long),arm_report(void);
#endif
static void *simulate(void *unused){
#ifdef ARM_SAMPLER
    const char *arg=getenv("ATM_ARM_SAMPLE_NS");
    long interval=bench&&arg&&end_tick==244?atol(arg):0;
    if(interval<100000||interval>10000000)interval=0;
#endif
    (void)unused;
    CPU_ZERO(&psx_child_mask);
    pin_worker(0,"emulation",&psx_child_mask);
    pthread_mutex_lock(&lock);
    for(;;){
        uint64_t idle=profiling?us():0;
        while(!stop&&done==request)pthread_cond_wait(&cv,&lock);
        if(stop)break;
        /* Measure the age of the sampled frontend state at the point
         * where live input is latched. Replays use their own tick index. */
        W age=done+1-key_frame;
        if(age>max_age)max_age=age;
        late_keys+=age>1;
        W buttons=bench?replay[done]:keys;
        W slot=(done+1)%3;
        out=&queue[slot];
        pthread_mutex_unlock(&lock);
        uint64_t at=us(),start=0;
        if(profiling){prof=(TickProfile){.native=m.native,.fast=m.fast};start=thread_ns();}
        next_word=STEP;
        if(profiling){trace[done].at=at;trace[done].idle=at-idle;}
#ifdef ARM_SAMPLER
        if(interval)arm_observe(done+1,1,interval);
#endif
        tick(buttons);
#ifdef ARM_SAMPLER
        if(interval)arm_observe(done+1,0,interval);
#endif
        if(profiling){
            typeof(trace[0]) *r=trace+done;
            r->finish=us();
            if(feed[slot].tick==done+1){
                r->prefixes=feed[slot].count;
                r->mode_change=feed[slot].part[0].mode!=out->mode;
            }
        }
        if(profiling){
            prof.thread=thread_ns()-start;
            prof.native=m.native-prof.native;prof.fast=m.fast-prof.fast;
            prof.words=out->len;prof.ops=m.gtes;
            trace[done].p=prof;
        }
        if(bench&&done+1==end_tick){
            fprintf(stderr,"PSX_INPUT ahead=%u max_age=%u late=%u\n",ahead,max_age,late_keys);
            gte_probe_finish();
#ifdef ARM_SAMPLER
            if(interval)arm_report();
#endif
            jit_close();
        }
        pthread_mutex_lock(&lock);
        times[slot]=us()-at;errors[slot]=m.error;done++;
        if(has_geometry)pthread_cond_signal(&job);
        if(m.error){pthread_cond_signal(&cv);break;}
        pthread_cond_signal(&cv);
    }
    pthread_mutex_unlock(&lock);return NULL;
}
static void reset_gl(void){ready=gpu_init();}
static void cleanup(void){
    if(started){
        pthread_mutex_lock(&lock);stop=1;pthread_cond_signal(&cv);pthread_cond_signal(&job);pthread_mutex_unlock(&lock);
        if(has_geometry){gpu_cancel();pthread_join(geometry,NULL);}
        pthread_join(worker,NULL);started=0;
        has_geometry=layout_ready=0;
    }
    gte_probe_init(0);
    if(pinned){sched_setaffinity(0,sizeof initial,&initial);pinned=0;}
    if(ready){gpu_stop();ready=0;}
}
void retro_set_environment(retro_environment_t cb){env=cb;}
void retro_set_input_state(retro_input_state_t cb){pad=cb;}
void retro_set_input_poll(retro_input_poll_t cb){poll=cb;}
void retro_set_video_refresh(retro_video_refresh_t cb){video=cb;}
void retro_set_audio_sample(retro_audio_sample_t cb){sample=cb;}
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb){batch=cb;}
void retro_set_controller_port_device(unsigned p,unsigned d){(void)p;(void)d;}
unsigned retro_api_version(void){return RETRO_API_VERSION;}
void retro_init(void){}
void retro_deinit(void){cleanup();close_disc();}
void retro_unload_game(void){retro_deinit();}
void retro_get_system_info(struct retro_system_info *i){
    *i=(struct retro_system_info){"ATM PSX","0.1","state|chd",true,false};
}
void retro_get_system_av_info(struct retro_system_av_info *i){
    /* The pinned frontend paces rates in [1,240]. Zero disables its
     * deadline loop for throughput tests only. Never change guest time. */
    *i=(struct retro_system_av_info){{VIDEO_W,VIDEO_H,VIDEO_W,VIDEO_H,4.f/3},{free_run?0:rate,44100}};
}
bool retro_load_game(const struct retro_game_info *game){
    if(!game||!game->path||!boot(game->path))return false;
    request=done=keys=stop=consumed=presented=0;
    memset(feed,0,sizeof feed);
    memset(trace,0,sizeof trace);
    streaming=!!getenv("ATM_PSX_STREAM");
    pipeline=streaming||!!getenv("ATM_PSX_PIPELINE");
    ahead=getenv("ATM_PSX_LOW_LATENCY")?1:2;
    display_clock=(DisplayClock){0};
    rendered=limited=0;
    key_frame=max_age=late_keys=0;
    pcm_frames=pcm_peak=pcm_signal=0;
    cpu=swap=draw=0;total_presented=0;
    bench=getenv("ATM_PSX_BENCH")!=NULL;
    pgxp_enabled=!getenv("ATM_PSX_NO_PGXP");
    sgx_project=pgxp_enabled&&getenv("ATM_PSX_SGX_PROJECT")&&!getenv("ATM_PSX_MOTION");
    sgx_light=sgx_project&&getenv("ATM_PSX_SGX_LIGHT");
    speaker=(PcmOutput){.percent=bench?0:pcm_level(getenv("ATM_PSX_VOLUME"))};
    sent_frames=output_peak=0;
    profiling=bench&&getenv("ATM_PSX_COST");
    end_tick=SHORT;free_run=0;
    const char *race=bench?getenv("ATM_PSX_RACE_MODE"):NULL;
    if(race){
        if(profiling)return false;
        if(!strcmp(race,"free"))free_run=1;
        else if(strcmp(race,"target")&&strcmp(race,"native")&&strcmp(race,"long"))return false;
        end_tick=!strcmp(race,"long")?RACE:3000;
        fprintf(stderr,"PSX_RACE mode=%s ticks=%u guest=%u\n",race,end_tick,33868800/m.ticklen);
    }
    const char *isolate=bench?getenv("ATM_PSX_STAGE"):NULL;
    stage=FULL;
    if(isolate){
        if(race||profiling)return false;
        if(!strcmp(isolate,"cpu"))stage=CPU_ONLY;
        else if(!strcmp(isolate,"gp0"))stage=GP0_ONLY;
        else if(!strcmp(isolate,"gles"))stage=NO_LCD;
        else return false;
    }
    rate=tick_rate(m.ticklen,bench?end_tick==SHORT&&!getenv("ATM_PSX_REALTIME"):!!getenv("ATM_PSX_TURBO"));
    fprintf(stderr,"PSX_CLOCK guest=%u target=%u lcd=60 stage=%d ahead=%u\n",
            tick_rate(m.ticklen,0),free_run?0:rate,stage,ahead);
    gte_probe_init(bench&&!profiling&&getenv("ATM_PSX_GTE_PROBE"));
    memset(replay,0,sizeof replay);
    const char *path=getenv("ATM_PSX_REPLAY");
    if(race&&!path)return false;
    if(bench&&path){
        FILE *input=fopen(path,"rb");
        if(!input)return false;
        W count=race?RACE:SHORT;
        int ok=fread(replay,sizeof *replay,count,input)==count&&fgetc(input)==EOF&&!ferror(input);
        fclose(input);
        if(!ok)return false;
        fprintf(stderr,"PSX_REPLAY ticks=%u\n",count);
    }
    hw=(struct retro_hw_render_callback){.context_type=RETRO_HW_CONTEXT_OPENGLES2,
        .context_reset=reset_gl,.context_destroy=cleanup,.bottom_left_origin=true,.depth=true,.stencil=true};
    return env(RETRO_ENVIRONMENT_SET_HW_RENDER,&hw);
}
void retro_run(void){
    static const H map[]={0x4000,0x8000,1,8,16,64,128,32,0x2000,0x1000,1024,2048,256,512};
    if(!ready){env(RETRO_ENVIRONMENT_SHUTDOWN,NULL);return;}
    poll();W buttons=0;
    for(W i=0;i<14;i++)if(pad(0,RETRO_DEVICE_JOYPAD,0,i))buttons|=map[i];
    if(!started){
        if(pthread_create(&worker,NULL,simulate,NULL)){env(RETRO_ENVIRONMENT_SHUTDOWN,NULL);return;}
        started=1;
        if(stage==FULL&&(pipeline||getenv("ATM_PSX_ASYNC_GPU"))&&!getenv("ATM_PSX_SERIAL_GPU")&&
           !pthread_create(&geometry,NULL,prepare,NULL))has_geometry=1;
        pinned=pin_worker(1,"gles",&initial);
    }
    pthread_mutex_lock(&lock);
    keys=buttons;
    key_frame=consumed+1;
    if(!request){request++;pthread_cond_signal(&cv);}
    uint64_t waiting=profiling?us():0;
    while(done==consumed)pthread_cond_wait(&cv,&lock);
    W frame=++consumed,error=errors[frame%3];
    /* The three-slot ring cannot overwrite frame+1 while this call owns
     * frame. Only borrow a fully published slot. Never wait for it. */
    const Stream *future=done>frame&&!errors[(frame+1)%3]?&queue[(frame+1)%3]:NULL;
    cpu+=times[frame%3];
    if(frame==20){begin=us();cpu=swap=draw=rendered=limited=presented=draws=triangles=uploads=bytes=skipped=0;}
    uint64_t elapsed_cpu=cpu;
    if(!error){
        request=frame+ahead;
        if(bench&&request>end_tick)request=end_tick;
        pthread_cond_signal(&cv);
    }
    pthread_mutex_unlock(&lock);
    if(error){env(RETRO_ENVIRONMENT_SHUTDOWN,NULL);return;}
    const Stream *audio=&queue[frame%3];
    uint64_t pcm_at=profiling?us():0;
    W samples=pcm_output(&speaker,audio->pcm,audio->samples,us());
    if(batch)sent_frames+=batch(speaker.data,samples);
    else if(sample){
        for(W i=0;i<samples;i++)sample(speaker.data[2*i],speaker.data[2*i+1]);
        sent_frames+=samples;
    }
    if(bench){
        pcm_frames+=audio->samples;
        for(W i=0;i<samples*2;i++){
            W v=abs(speaker.data[i]);
            if(v>output_peak)output_peak=v;
        }
        if(frame==end_tick)fprintf(stderr,"PSX_PCM volume=%u output_peak=%u sent=%u\n",
                                    speaker.percent,output_peak,sent_frames);
        for(W i=0;i<audio->samples*2;i++){
            W v=abs(audio->pcm[i]);
            if(v>pcm_peak)pcm_peak=v;
            pcm_signal+=!!v;
        }
        if(frame==end_tick)fprintf(stderr,"SPU frames=%u peak=%u nonzero=%u\n",pcm_frames,pcm_peak,pcm_signal);
    }
    uint64_t t=us();
    if(profiling)fifo_empty_us=0;
    W d0=draws,tr0=triangles,u0=uploads,b0=bytes;
    /* Ablations keep the real SGX context and exercise normal boot and
     * shutdown. The isolated window has no representative image output. */
    int isolate=stage!=FULL&&frame>20&&frame<=240;
    int drawn=0;
    if(!isolate||stage==NO_LCD){
        fixed_atlas=isolate;
        drawn=render(&queue[frame%3],hw.get_current_framebuffer(),future);
        fixed_atlas=0;
        if(isolate&&drawn)glFinish();
    }else if(stage==GP0_ONLY)gpu_decode(&queue[frame%3]);
    if(stage!=FULL&&(frame==20||frame==240))glFinish();
    int shown=drawn&&!isolate;
    if(shown&&rate>60&&!present_due(&display_clock,us())){limited++;shown=0;}
    rendered+=drawn;
    if(frame==1&&has_geometry){
        gpu_async(1);
        pthread_mutex_lock(&lock);layout_ready=1;pthread_cond_signal(&job);pthread_mutex_unlock(&lock);
    }
    if(bench&&(frame==18||frame==244||(frame==19&&end_tick==SHORT&&getenv("ATM_PSX_MOTION"))||(end_tick>SHORT&&frame==end_tick))){
        W *pixels=malloc(VIDEO_W*VIDEO_H*sizeof *pixels);
        if(pixels){
            glReadPixels(0,0,VIDEO_W,VIDEO_H,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
            FILE *f=fopen(frame==18?"scene.rgba":frame==244?"next.rgba":"finish.rgba","wbx");
            if(f){fwrite(pixels,4,VIDEO_W*VIDEO_H,f);fclose(f);}
            free(pixels);
        }
        fprintf(stderr,"CAPTURE tick=%u gl=%x\n",frame,glGetError());
    }
    uint64_t submit=us();draw+=submit-t;
    video(shown?RETRO_HW_FRAME_BUFFER_VALID:NULL,VIDEO_W,VIDEO_H,0);
    uint64_t now=us();swap+=now-submit;
    if(profiling){
        typeof(trace[0]) *r=trace+frame-1;
        r->render=t;r->flip=submit;r->end=now;r->empty=fifo_empty_us;
        r->wall=times[frame%3];r->wait=pcm_at-waiting;r->pcm=t-pcm_at;
        r->gl=submit-t;r->video=now-submit;r->submitted=shown;
        r->prep=gpu_cost();r->unpack=gpu_unpack_us;r->submit=gpu_submit_us;
        r->draws=draws-d0;r->triangles=triangles-tr0;r->uploads=uploads-u0;r->bytes=bytes-b0;
        if(frame==244){
            if(has_geometry){
                pthread_mutex_lock(&lock);
                while(!trace[243].geometry_end)pthread_cond_wait(&job,&lock);
                pthread_mutex_unlock(&lock);
            }
            report_ticks();
        }
    }
    presented+=shown;total_presented+=shown;
    if(bench&&(frame==20||frame==240||frame==244))
        fprintf(stderr,"PSX_OUTPUT tick=%u total=%u\n",frame,total_presented);
    if(bench&&frame>=20&&frame%20==0)
        fprintf(stderr,"ATM_PSX tick=%u presented=%u rendered=%u limited=%u elapsed_us=%llu cpu_us=%llu gl_us=%llu video_us=%llu draws=%u triangles=%u uploads=%u bytes=%u skipped=%u gpu=%d\n",
            frame,presented,rendered,limited,(unsigned long long)(now-begin),(unsigned long long)elapsed_cpu,
            (unsigned long long)draw,(unsigned long long)swap,draws,triangles,uploads,bytes,skipped,openatm_monitor_gpu(now/1000));
    if(bench){
        pace[frame-1]=(typeof(pace[0])){now,shown};
        if(frame==end_tick){
            for(W i=0;i<frame;i++)
                fprintf(stderr,"PSX_PACE %u %llu %u\n",i+1,(unsigned long long)pace[i].time,pace[i].shown);
        }
    }
    if(bench&&frame==end_tick){gpu_report();env(RETRO_ENVIRONMENT_SHUTDOWN,NULL);}
}
#endif
