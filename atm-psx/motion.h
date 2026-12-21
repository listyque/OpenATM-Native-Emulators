/* Optional, synchronous GLES path only. Capture resolved draws for one
 * interval. Never replay a texture upload or touch guest memory. */
enum { MOTION_POLYS=3072, MOTION_HASH=4096, MOTION_VERTS=16384 };
typedef struct {
    W key[5],link,first,best,dist;
    I xy[8];
} MotionPoly;
typedef struct {
    MotionPoly banks[2][MOTION_POLYS+1],*old,*next;
    W history,age,interval,predicted,disable_prediction;
    struct { W key; I dx,dy; } anchors[4096];
    W heads[MOTION_HASH],ids[CAP+1],id,n,count,verts,mode,valid;
    Command ops[512];
    Vertex data[MOTION_VERTS];
    W gaps,available,generated,matched,moved,rejected;
} Motion;

/* GP0 80..9F uses 10-bit X and 9-bit Y. With force-mask off,
 * even a wrapped transfer to the same origin leaves VRAM unchanged. */
static int motion_self_copy(const W *p,W mask){
    return !(mask&1)&&!((p[1]^p[2])&0x01ff03ffu);
}
static W motion_packet(const W *p,W left){
    W c=*p>>24,n=1;
    if(c>=32&&c<64)n=(c&8?4:3)*(1+!!(c&4)+!!(c&16))+!(c&16);
    else if(c>=64&&c<96){
        if(c&8)return 0; /* variable length polyline */
        n=3+!!(c&16);
    }else if(c>=96&&c<128)n=2+!!(c&4)+!(c&24);
    else if(c>=128&&c<160)n=4;
    else if(c>=160&&c<192){
        if(left<3)return 0;
        W w=((p[2]-1)&1023)+1,h=(((p[2]>>16)-1)&511)+1;
        n=3+(w*h+1)/2;
    }else if(c==2||(c>=192&&c<224))n=3;
    return n<=left?n:0;
}
static int motion_gap(const Stream *s){
    for(W i=0;i<s->len;){
        W c=s->data[i]>>24;
        if(c>1&&(c<160||c>=192))return 0;
        W n=motion_packet(s->data+i,s->len-i);
        if(!n)return 0;
        i+=n;
    }
    return 1;
}
static W motion_key(MotionPoly *a,const W *p){
    W c=*p>>24,n=c&8?4:3,stride=c&16?3:2;
    a->key[0]=c;a->key[4]=0;
    W h=c;
    for(W i=0;i<n;i++){
        W xy=p[1+i*stride],uv=p[2+i*stride];
        a->key[i+1]=i<2?uv:uv&65535;
        h=(h^a->key[i+1])*2654435761u;
        a->xy[2*i]=(I)(xy<<5)>>5;
        a->xy[2*i+1]=(I)(xy>>11&0xffe0)>>5;
    }
    a->best=0;a->dist=~0u;a->first=~0u;
    return h>>20;
}
static void motion_begin(Motion *m0,W mode){
    /* Keep the last real positions irrespective of how a gap was drawn.
     * Exchange banks rather than copying the previous polygon stream. */
    m0->history=m0->valid&&m0->mode==mode&&m0->age<=1?m0->n:0;
    m0->interval=m0->age?2:1;
    m0->age=0;
    m0->old=m0->old==m0->banks[0]?m0->banks[1]:m0->banks[0];
    m0->next=m0->old==m0->banks[0]?m0->banks[1]:m0->banks[0];
    m0->count=m0->verts=m0->n=m0->id=0;
    m0->mode=mode;m0->valid=1;
    memset(m0->heads,0,sizeof m0->heads);
}
static void motion_poly(Motion *s,const W *p){
    W c=*p>>24;
    if(!s->valid||!(c&4)||(c&2))return;
    if(s->n==MOTION_POLYS){s->valid=0;return;}
    MotionPoly *a=s->old+(s->id=++s->n);
    W h=motion_key(a,p);
    a->link=s->heads[h];s->heads[h]=s->id;
}
static void motion_record(Motion *s,const Command *cmd,const void *data){
    if(!s->valid||cmd->op==UPLOAD||cmd->op==END)return;
    if(s->count==512){s->valid=0;return;}
    Command *o=s->ops+s->count++;*o=*cmd;
    if(cmd->op!=DRAW)return;
    if(cmd->a>MOTION_VERTS-s->verts){s->valid=0;return;}
    o->offset=s->verts;
    const Vertex *v=data;
    memcpy(s->data+s->verts,v,cmd->a*sizeof *v);
    /* Depth is the exact layer number, reset after each flush. */
    for(W i=0;i<cmd->a;i+=cmd->b&32?4:3){
        W l=(W)((v[i].z+1.f)*(CAP/2));
        if(l&&l<=CAP&&s->ids[l])s->old[s->ids[l]].first=s->verts+i;
    }
    s->verts+=cmd->a;
}
static void motion_candidate(MotionPoly *p,W k,W d){
    if(d==p->dist)p->best=0;
    else if(d<p->dist){p->best=k;p->dist=d;}
}
static int motion_midpoint(Motion *s,const Stream *future){
    if(!s->valid||s->n<16||s->age)return 0;
    int predict=!future;
    if(predict){
        if(!s->history||s->disable_prediction)return 0;
    }else if(future->mode!=s->mode)return 0;
    /* Compare displacement per tick. The two real samples bracketing
     * an idle tick are twice as far apart as consecutive updates. */
    int single=predict&&s->interval==1;
    W total=0,budget=32768;
    W i=0;
    while(predict?total<s->history:i<future->len){
        W h,c;
        if(total==MOTION_POLYS)return 0;
        MotionPoly *b=s->next+total+1;
        if(predict){
            c=b->key[0];h=c;
            for(W j=1;j<=(c&8?4:3);j++)h=(h^b->key[j])*2654435761u;
            h>>=20;b->best=0;b->dist=~0u;
        }else{
            const W *p=future->data+i;
            c=*p>>24;
            W len=motion_packet(p,future->len-i);
            if(!len)return 0;
            i+=len;
            if(c<32||c>=64||!(c&4)||(c&2))continue;
            h=motion_key(b,p);
        }
        total++;
        W n=c&8?8:6;
        for(W k=s->heads[h];k;k=s->old[k].link){
            if(!budget--)return 0;
            MotionPoly *a=s->old+k;
            if(a->first==~0u||memcmp(a->key,b->key,sizeof b->key))continue;
            W d=0,j=0;
            for(;j<n;j++){
                int diff=a->xy[j]-b->xy[j];
                if(abs(diff)>(single?12:24))break;
                d+=diff*diff;
            }
            if(j==n){motion_candidate(a,total,d);motion_candidate(b,k,d);}
        }
    }
    W matched=0,moved=0;
    /* Weld positions across UV seams. Use final screen coordinates,
     * including draw offset, so different viewports cannot alias by raw XY. */
    memset(s->anchors,0,sizeof s->anchors);
    for(W k=1;k<=s->n;k++){
        MotionPoly *a=s->old+k;
        W candidate=a->best;
        a->best=0;
        if(!candidate)continue;
        MotionPoly *b=s->next+candidate;
        if(b->best!=k)continue;
        W n=a->key[0]&8?4:3;
        if(a->first>=s->verts||n>s->verts-a->first)return 0;
        /* Reject large changes of shape even when UVs line up. */
        int delta[8],ok=1;
        for(W j=0;j<2*n;j++){
            delta[j]=b->xy[j]-a->xy[j];
            if(abs(delta[j]-delta[j&1])>(single?5:8))ok=0;
        }
        if(!ok)continue;
        for(W j=0;j<n;j++){
            Vertex *v=s->data+a->first+j;
            W key=1+(((W)(H)v->x>>3)|(((W)(H)v->y>>3)<<13));
            W h=(key*2654435761u)>>20;
            for(W probe=0;probe<4;probe++){
                typeof(s->anchors[0]) *r=s->anchors+((h+probe)&4095);
                if(!r->key){r->key=key;r->dx=delta[2*j];r->dy=delta[2*j+1];break;}
                if(r->key!=key)continue;
                if(r->dx!=delta[2*j]||r->dy!=delta[2*j+1])r->dx=100;
                break;
            }
        }
        matched++;
        moved+=!!a->dist;
    }
    W largest=total>s->n?total:s->n;
    if(!moved||matched*5<2*largest)return 0;
    /* One displacement for every occurrence, even on a face that did
     * not match. Texel edges (even U) belong to sprites, never move them. */
    int scale=predict?(s->interval==2?-4:-8):4;
    W shifted=0;
    for(W j=0;j<s->verts;j++){
        Vertex *v=s->data+j;
        if(!(v->u&1))continue;
        W key=1+(((W)(H)v->x>>3)|(((W)(H)v->y>>3)<<13));
        W h=(key*2654435761u)>>20;
        for(W probe=0;probe<4;probe++){
            typeof(s->anchors[0]) *r=s->anchors+((h+probe)&4095);
            if(!r->key)break;
            if(r->key!=key)continue;
            if(r->dx!=100&&(r->dx||r->dy)){
                v->x+=scale*r->dx;v->y+=scale*r->dy;shifted++;
            }
            break;
        }
    }
    if(!shifted)return 0;
    s->predicted+=predict;
    s->matched+=matched;s->moved+=moved;
    return 1;
}
