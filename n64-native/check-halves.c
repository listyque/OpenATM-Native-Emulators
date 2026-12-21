/* Replay the shipping packet matcher without opening EGL or ALSA. */
#include "render.c"
#include <assert.h>
static W start_vi,partial,insertions,originals;
static int max_ins=2;
/* Duplicate vertices across materials should remain coincident. Count the
 * groups whose projected positions separate, with no visibility inference. */
struct Corner { float clip[4],x,y; };
static struct Corner corners[MAXVERT];
static W joints,split_one,split_four,affected;
static int by_clip(const void *x,const void *y){
    return memcmp(x,y,sizeof corners[0].clip);
}
static void check_joints(float positions[][4]){
    W n=0,prior=split_one;
    for(W i=0;i<nranges;i++){
        struct DrawState *s=&states[i];
        if(!(ranges[i].mode&DEPTH))continue;
        for(W j=s->start;j<s->start+s->count;j++){
            float *p=corners[n].clip,*q=positions[j];
            project_point(p,verts[j].xyzw,s->raw?s->transform.m:NULL);
            if(p[3]<=.0001f||q[3]<=.0001f||fabsf(p[0])>p[3]||fabsf(p[1])>p[3])continue;
            corners[n].x=320*q[0]/q[3];corners[n].y=240*q[1]/q[3];n++;
        }
    }
    qsort(corners,n,sizeof corners[0],by_clip);
    for(W j=0,k;j<n;j=k){
        float max2=0;
        for(k=j+1;k<n&&!by_clip(corners+j,corners+k);k++){
            float dx=corners[j].x-corners[k].x,dy=corners[j].y-corners[k].y;
            max2=fmaxf(max2,dx*dx+dy*dy);
        }
        if(k-j<2)continue;
        joints++;split_one+=max2>1;split_four+=max2>16;
    }
    affected+=prior!=split_one;
}
static void measure_vertices(W addr,W n,W start){(void)addr;(void)n;(void)start;}
static void clear_packet(void){
    used=first=nranges=packed=range_start=clear_bits=0;
}
void submit_partial(void){partial=1;clear_packet();}
void check_list(W task){
    if(!m.draws){
        start_vi=atoi(getenv("FIRST_VI"));hardware=cart!=FORCE;
        if(getenv("MAX_INSERT"))max_ins=atoi(getenv("MAX_INSERT"));
        reset_atlas();motion_enabled=1;motion_reset();
    }
    if(m.vi<start_vi)return;
    partial=0;snapshot();gfx_prepare(task);
    Vertex saved[MAXVERT];
    memcpy(saved,verts,packed*sizeof(*verts));
    int half=gfx_half(partial?0:m.vi,max_ins);
    assert(!memcmp(saved,verts,packed*sizeof(*verts)));
    if(half){
        assert(!partial&&packed&&used);
        for(W i=0;i<packed;i++)for(int j=0;j<4;j++)assert(isfinite(halfway[i][j]));
        check_joints(halfway);
        if(half==2)check_joints(later);
        assert(!split_one);
    }
    insertions+=half;originals++;
    clear_packet();
    if(m.vi+3>=limit){
        printf("JOINTS repeated=%u split_one=%u split_four=%u affected=%u\n",
               joints,split_one,split_four,affected);
        printf("HALVES vi=%u originals=%u inserted=%u eligible=%u corners=%u matched=%u moving=%u\n",
               m.vi,originals,insertions,eligible,vertices_total,matched_total,moved_total);
    }
}
