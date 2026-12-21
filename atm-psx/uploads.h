/* Stage independently decoded tiles until the next render/VRAM barrier.
 * A shelf can contain transparent holes. Only join exact neighbours. */
enum { UPLOAD_TILES=128, UPLOAD_PIXELS=PAYLOAD/sizeof(H) };
static struct Upload { W x,y,w,h,offset; } patches[UPLOAD_TILES];
static H packed[UPLOAD_PIXELS];
static W staged,patch_count,merged;
static int batching;
static void flush_uploads(void){
    for(W i=0;i<patch_count;){
        struct Upload *a=patches+i;
        W end=i+1,w=a->w;
        while(end<patch_count&&patches[end].y==a->y&&patches[end].h==a->h&&
              patches[end].x==a->x+w)w+=patches[end++].w;
        H *data=pixels+a->offset;
        if(end>i+1){
            W x=0;
            for(W j=i;j<end;j++){
                struct Upload p=patches[j];
                for(W r=0;r<p.h;r++)
                    memcpy(packed+r*w+x,pixels+p.offset+r*p.w,p.w*sizeof(H));
                x+=p.w;
            }
            data=packed;
            merged+=end-i-1;
        }
        command((Command){UPLOAD,a->x,a->y,w,a->h},data,w*a->h*sizeof(H));
        i=end;
    }
    staged=patch_count=0;
}
static H *reserve_tile(W size){
    if(patch_count==UPLOAD_TILES||staged+size>UPLOAD_PIXELS)flush_uploads();
    return pixels+staged;
}
static void submit_tile(W x,W y,W w,W h){
    if(!batching||w*h>UPLOAD_PIXELS){
        W rows=UPLOAD_PIXELS/w;
        for(W row=0;row<h;row+=rows){
            W n=h-row<rows?h-row:rows;
            command((Command){UPLOAD,x,y+row,w,n},pixels+row*w,n*w*sizeof(H));
        }
        return;
    }
    W i=patch_count++;
    while(i&&(patches[i-1].y>y||(patches[i-1].y==y&&patches[i-1].x>x))){
        patches[i]=patches[i-1];i--;
    }
    patches[i]=(struct Upload){x,y,w,h,staged};
    staged+=w*h;
}
