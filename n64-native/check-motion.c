/* Offline geometry only. Observe packed triangle corners before the driver.
 * Drop the middle task and test screen-space reconstruction and prediction.
 * The matching key contains no PC, ROM ID or transformed coordinates. */
#include "machine.h"
static void measure_triangle(W,W,W,W,W);
#define CHECK_MOTION
#include "render.c"

enum { CAP=32768 };
struct Key { B xyz[3][6]; };
struct Point { float x,y; };
struct Face { struct Key key; struct Point p[3]; int valid,ambiguous; W ordinal,multiplicity,rank; };
struct Sample { struct Face face[CAP]; W n,vi; };
static struct Sample ring[3],*dst;
static B model[128][6],known[128];
static W begin,scenes;
static int ranked;
static void measure_vertices(W addr,W n,W start){
    for(W i=0;i<n;i++){
        memcpy(model[start+i],scene+addr+i*16,6);
        known[start+i]=1;
    }
}
static void measure_triangle(W a,W b,W c,W raw,W f){
    if(!(f&DEPTH))return;
    if(dst->n==CAP||used<3)abort();
    struct Face *face=&dst->face[dst->n++];
    W order[3]={a,b,c};
    face->valid=1;face->ambiguous=0;face->ordinal=dst->n;
    for(W j=0;j<3;j++){
        memcpy(face->key.xyz[j],model[order[j]],6);
        const float *p=verts[indices[used-3+j]].xyzw;
        float q[4];
        if(raw){
            const float *u=active.m;
            for(W k=0;k<4;k++)
                q[k]=p[0]*u[k]+p[1]*u[4+k]+p[2]*u[8+k]+p[3]*u[12+k];
            p=q;
        }
        if(!known[order[j]]||!isfinite(p[3])||p[3]<=0.0001f){
            face->valid=0;continue;
        }
        float x=p[0]/p[3],y=p[1]/p[3];
        if(!isfinite(x)||!isfinite(y)||fabsf(x)>1||fabsf(y)>1)face->valid=0;
        face->p[j]=(struct Point){320*x,240*y};
    }
}
static int compare_face(const void *x,const void *y){
    return memcmp(&((const struct Face*)x)->key,&((const struct Face*)y)->key,sizeof(struct Key));
}
static int compare_order(const void *x,const void *y){
    int d=compare_face(x,y);
    return d?d:(int)((const struct Face*)x)->ordinal-(int)((const struct Face*)y)->ordinal;
}
static struct Face *find_face(struct Sample *s,const struct Face *f){
    struct Face *p=bsearch(f,s->face,s->n,sizeof(*f),compare_face);
    if(!p||p->multiplicity!=f->multiplicity)return NULL;
    p=p-p->rank+f->rank;
    return p->valid&&!p->ambiguous?p:NULL;
}
static float error2(struct Face *a,struct Face *c,struct Face *ref,float t){
    float peak=0;
    for(W j=0;j<3;j++){
        float x=a->p[j].x+t*(c->p[j].x-a->p[j].x)-ref->p[j].x;
        float y=a->p[j].y+t*(c->p[j].y-a->p[j].y)-ref->p[j].y;
        peak=fmaxf(peak,x*x+y*y);
    }
    return peak;
}
static void score(struct Sample *a,struct Sample *b,struct Sample *c){
    if(a->vi>=b->vi||b->vi>=c->vi)return;
    W inside=0,unique=0,pairs=0,moving=0,good=0,bad=0,next_move=0,next_good=0,next_bad=0;
    W fixed_good=0,fixed_bad=0,fixed_next=0,fixed_wrong=0,candidate=0;
    for(W i=0;i<a->n;i++){
        struct Face *left=&a->face[i];
        if(left->valid&&!left->ambiguous&&find_face(c,left))candidate++;
    }
    float t=(float)(b->vi-a->vi)/(c->vi-a->vi);
    for(W i=0;i<b->n;i++){
        struct Face *mid=&b->face[i];
        if(!mid->valid)continue;
        inside++;
        if(mid->ambiguous)continue;
        unique++;
        struct Face *left=find_face(a,mid),*right=find_face(c,mid);
        if(!left||!right)continue;
        pairs++;
        if(error2(left,left,mid,0)>1){
            float e=error2(left,right,mid,t);
            float fixed=error2(left,right,mid,.5f);
            fixed_good+=fixed<=1;fixed_bad+=fixed>16;
            moving++;good+=e<=1;bad+=e>16;
        }
        if(error2(mid,mid,right,0)>1){
            float e=error2(left,mid,right,1/t);
            float fixed=error2(left,mid,right,2.f);
            fixed_next+=fixed<=1;fixed_wrong+=fixed>16;
            next_move++;next_good+=e<=1;next_bad+=e>16;
        }
    }
    printf("MOTION %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u\n",
           a->vi,b->vi,c->vi,b->n,inside,unique,pairs,moving,good,bad,next_move,next_good,next_bad,
           fixed_good,fixed_bad,fixed_next,fixed_wrong,candidate);
}
void submit_partial(void){
    close_range();
    used=first=nranges=packed=range_start=clear_bits=0;
}
void check_list(W task){
    if(!m.draws){
        reset_atlas();
        begin=getenv("FIRST_VI")?atoi(getenv("FIRST_VI")):0;
        hardware=cart!=FORCE;
        ranked=getenv("MATCH_RANK")!=NULL;
    }
    if(m.vi<begin)return;
    dst=&ring[scenes%3];
    dst->vi=m.vi;dst->n=0;
    memset(known,0,sizeof known);
    snapshot();gfx_prepare(task);submit_partial();
    qsort(dst->face,dst->n,sizeof(struct Face),compare_order);
    for(W i=0;i<dst->n;){
        W end=i+1;
        while(end<dst->n&&!compare_face(&dst->face[i],&dst->face[end]))end++;
        for(W k=i;k<end;k++){
            dst->face[k].multiplicity=end-i;
            dst->face[k].rank=k-i;
            dst->face[k].ambiguous=!ranked&&end-i>1;
        }
        i=end;
    }
    if(scenes>=2)score(&ring[(scenes-2)%3],&ring[(scenes-1)%3],dst);
    scenes++;
}
