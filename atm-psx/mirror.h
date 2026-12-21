/* Update the inactive atlas from a bounded journal. Only the GLES owner
 * touches it. Overflow leaves the current texture complete and permanently
 * disables rotation for this context. */
enum { MIRROR_COUNT=512, MIRROR_PIXELS=1024*1024 };
typedef struct {W x,y,w,h,offset;} Region;
typedef struct {
    Region regions[MIRROR_COUNT];
    H *pixels;
    W count,used,active,rotations,overflow,replayed;
    int enabled,new_frame;
} Mirror;
static Mirror mirror;
static void mirror_free(void){
    free(mirror.pixels);mirror.pixels=NULL;
}
static void mirror_reset(int enabled){
    mirror.count=mirror.used=mirror.active=mirror.rotations=0;
    mirror.overflow=mirror.replayed=mirror.new_frame=0;
    if(enabled){
        if(!mirror.pixels)mirror.pixels=malloc(MIRROR_PIXELS*sizeof(H));
        if(!mirror.pixels)enabled=0;
    }else mirror_free();
    mirror.enabled=enabled;
}
static void mirror_write(W x,W y,W w,W h,const H *data){
    Mirror *m=&mirror;
    if(m->enabled&&m->new_frame){
        m->new_frame=0;
        if(m->count){
            m->active^=1;
            bind_page(m->active);
            for(W i=0;i<m->count;i++){
                Region *p=m->regions+i;
                update_page(p->x,p->y,p->w,p->h,m->pixels+p->offset);
            }
            m->rotations++;
            m->replayed+=2*m->used;
            m->count=m->used=0;
        }
    }
    update_page(x,y,w,h,data);
    if(!m->enabled)return;
    W n=w*h;
    if(m->count==MIRROR_COUNT||n>MIRROR_PIXELS-m->used){
        m->enabled=0;m->overflow++;return;
    }
    m->regions[m->count++]=(Region){x,y,w,h,m->used};
    memcpy(m->pixels+m->used,data,n*sizeof(H));
    m->used+=n;
}
