/* CPU-side display list validation only. Never creates a graphics context. */
#include "render.c"
static W vertices,world,gpu,runs;
/* Compare the previous use of each source range before any strip or
 * ModifyVtx fixup. Exact output equality is an upper bound on reuse. */
static struct {
    W addr,n;
    B source[32*16];
    float transform[16];
    Vertex out[32];
} history[4096];
static W requested,identical,stable,same_vertices;
static W packet_hash;
static void measure_vertices(W addr,W n,W start){
    requested+=n;
    if(n>32||!n)return;
    unsigned slot=((addr>>4)*2654435761u)>>20;
    typeof(history[0]) *h=&history[slot];
    if(h->addr==addr&&h->n==n&&!memcmp(h->source,scene+addr,n*16)){
        identical+=n;
        if(!memcmp(h->transform,matrix,sizeof matrix))stable+=n;
        if(!memcmp(h->out,cache+start,n*sizeof(Vertex)))same_vertices+=n;
    }
    h->addr=addr;h->n=n;
    memcpy(h->transform,matrix,sizeof matrix);
    memcpy(h->source,scene+addr,n*16);
    memcpy(h->out,cache+start,n*sizeof(Vertex));
}
void submit_partial(void){
    close_range();
    if(gpu_palette){
        const B *data=(const B*)indices;
        for(W j=0;j<used*sizeof(*indices);j++)packet_hash=(packet_hash^data[j])*16777619u;
        data=(const B*)verts;
        for(W j=0;j<packed*sizeof(*verts);j++)packet_hash=(packet_hash^data[j])*16777619u;
    }
    for(unsigned i=0;i<nranges;i++){
        struct Range r=ranges[i];
        if(r.first+r.size>used||r.size%3)abort();
        W kind=r.mode>>PROGRAM_SHIFT;
        if(gpu_palette&&kind!=DIRECT&&kind!=OPAQUE&&kind!=SHADE_ALPHA&&kind!=COPY_RECT){
            for(W j=states[i].start;j<states[i].start+states[i].count;j++){
                const B *data=(const B*)region[j];
                for(W k=0;k<sizeof(region[j]);k++)packet_hash=(packet_hash^data[k])*16777619u;
                for(W k=0;k<4;k++)packet_hash=(packet_hash^bias[j][k])*16777619u;
            }
        }
        if(gpu_palette&&states[i].raw){
            Palette *p=palettes+i;
            if(!p->count||p->count>PAL_COUNT)abort();
            const B *data=(const B*)p->data;
            for(W j=0;j<p->count*sizeof(p->data[0]);j++)packet_hash=(packet_hash^data[j])*16777619u;
            for(W j=r.first;j<r.first+r.size;j++){
                if(indices[j]>=packed)abort();
                float slot=verts[indices[j]].xyzw[3];
                if(!(slot>=0&&slot<p->count&&floorf(slot)==slot))abort();
            }
        }
        if(r.mode&DEPTH)world+=r.size;
        if(states[i].raw)gpu+=states[i].count;
        runs++;
    }
    for(W i=0;i<used;i++){
        W ix=indices[i];
        if(ix>=packed)abort();
        for(W j=0;j<4;j++)if(!isfinite(verts[ix].xyzw[j]))abort();
    }
    vertices+=used;
    used=first=nranges=packed=range_start=clear_bits=0;
    palettes[0].count=0;
}
void check_list(W task){
    if(!m.draws)reset_atlas();
    snapshot();
    requested=identical=stable=same_vertices=0;
    loaded_vertices=cached_vertices=0;
    vertices=world=gpu=runs=0;
    hardware=getenv("CHECK_MESH")!=NULL;
    packet_hash=2166136261u;
    gpu_palette=hardware&&getenv("N64_VERTEX_PALETTE");
    gfx_prepare(task);
    submit_partial();
    if(gpu_palette)printf("PACKET %u %08x\n",m.vi,packet_hash);
    if(hardware)printf("MESH vi=%u gpu=%u draws=%u\n",m.vi,gpu,runs);
    printf("CACHE vi=%u requested=%u hits=%u\n",m.vi,loaded_vertices,cached_vertices);
    printf("VTX vi=%u requested=%u source=%u matrix=%u output=%u\n",
           m.vi,requested,identical,stable,same_vertices);
    printf("LIST vi=%u gbi=%u commands=%u triangles=%u depth=%u\n",
           m.vi,scene_gbi,gen,vertices/3,world/3);
    if(gen>=100000)die(m.pc,task,"display list budget");
}
