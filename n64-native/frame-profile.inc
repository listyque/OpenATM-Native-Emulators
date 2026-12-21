#include "frame-profile.h"
struct RenderTrace *gl_trace;
struct GuestTrace {
    W vi,cpu,wall,handoff,copy,bytes,idle,work,rsp,lists,bad;
    U end;
};
static struct RenderTrace renders[360];
static struct GuestTrace guests[192],*guest_trace;
static W nrender,nguest;
static int profiling;
U trace_us(void){return micros();}
U trace_cpu(void){return guest_trace?thread_us():0;}
void trace_audio(U start,int abi){
    if(guest_trace){
        guest_trace->rsp+=thread_us()-start;
        guest_trace->lists++;
        guest_trace->bad+=abi!=1;
    }
}
static void trace_guest_begin(void){
    guest_trace=NULL;
    if(!profiling||running+extra_vi+6<bench_start||running+extra_vi>bench_start+180||
       nguest>=sizeof guests/sizeof guests[0])return;
    guest_trace=&guests[nguest++];
    *guest_trace=(struct GuestTrace){.vi=running};
}
static void trace_guest_end(struct Tick *t){
    struct GuestTrace *g=guest_trace;
    if(!g)return;
    g->cpu=t->cpu;g->wall=t->wall;g->handoff=t->draw;g->copy=t->copy;
    g->bytes=t->copied;g->idle=t->idle;g->work=t->work;g->end=t->done;
}
static void trace_scene(void){
    gl_trace=NULL;
    if(!profiling||issued+1<bench_start||issued>bench_start+180||
       nrender>=sizeof renders/sizeof renders[0])return;
    gl_trace=&renders[nrender];
    *gl_trace=(struct RenderTrace){.scene=scene_id,.start=micros(),
        .draws=calls,.triangles=tris,.vertices=sent_vertices,
        .uploads=uploads,.bytes=bytes,.wait=wait_time,.submit=submit_time};
}
static void trace_submit(void){
    struct RenderTrace *g=gl_trace;
    if(!g)return;
    g->end=micros();g->build=prepare_time;
    g->wait=(W)wait_time-g->wait;g->submit=(W)submit_time-g->submit;
    g->draws=calls-g->draws;g->triangles=tris-g->triangles;
    g->vertices=sent_vertices-g->vertices;
    g->uploads=uploads-g->uploads;g->bytes=bytes-g->bytes;
    g->loads=loaded_vertices;g->hits=cached_vertices;
}
static void trace_present(W vi,U now,U start){
    if(!gl_trace)return;
    gl_trace->vi=vi;gl_trace->present=now;gl_trace->callback=now-start;
    gl_trace->interval=previous_present?now-previous_present:0;
    nrender++;
    gl_trace=NULL;
}
/* Never format or write trace data inside the measurement window. */
static void dump_trace(void){
    for(W i=0;i<nguest;i++){
        struct GuestTrace *g=&guests[i];
        fprintf(stderr,"GUEST vi=%u cpu=%u wall=%u handoff=%u copy=%u bytes=%u idle=%u work=%u rsp=%u lists=%u bad=%u end=%llu\n",
            g->vi,g->cpu,g->wall,g->handoff,g->copy,g->bytes,g->idle,g->work,
            g->rsp,g->lists,g->bad,(unsigned long long)g->end);
    }
    for(W i=0;i<nrender;i++){
        struct RenderTrace *g=&renders[i];
        fprintf(stderr,"FRAME vi=%u scene=%u interval=%u callback=%u build=%u wait=%u submit=%u draws=%u triangles=%u vertices=%u loads=%u hits=%u uploads=%u bytes=%u parts=%u clears=%u programs=%u blend=%u depth=%u fences=%u fence_us=%u start=%llu end=%llu present=%llu\n",
            g->vi,g->scene,g->interval,g->callback,g->build,g->wait,g->submit,
            g->draws,g->triangles,g->vertices,g->loads,g->hits,g->uploads,g->bytes,
            g->parts,g->clears,g->programs,g->blend,g->depth,g->fences,g->fence_us,
            (unsigned long long)g->start,(unsigned long long)g->end,(unsigned long long)g->present);
    }
    nrender=nguest=0;gl_trace=NULL;guest_trace=NULL;
}