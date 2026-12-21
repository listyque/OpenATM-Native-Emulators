/* CPU side of a single, bounded SGX texture. The GP0 producer owns VRAM.
 * Each entry holds resolved colours, including transparent black. */
#pragma once
#include "psx.h"
enum { ATLAS_W=2048, ATLAS_H=1024, CELL=32, ENTRIES=2048, BUCKETS=4096 };
typedef struct {
    W key,rect,window;
    H x,y,u,v,w,h,next,dirty;
    B visible,opaque;
} Tile;
static Tile tiles[ENTRIES+1];
static H heads[BUCKETS],shelf_x[ATLAS_H/CELL+1],shelf_y[ATLAS_H/CELL+1];
static W allocated,top;
static Tile *recent[3];
static void atlas_reset(void){
    memset(heads,0,sizeof heads);
    memset(shelf_x,0,sizeof shelf_x);
    allocated=top=0;
    memset(recent,0,sizeof recent);
}
/* UV extrema are inclusive. Large sprites can span a 256-texel wrap.
 * Coordinates are bounded by 255 + 1023 in X and 255 + 511 in Y. */
enum { ALL_TEXELS, SOLID_TEXELS, STP_TEXELS };
static Tile *atlas_tile(W page,W clut,W left,W up,W right,W bottom,W window,W plane){
    W key=(page&0x19f)|((page&256?0:clut&32767)<<9)|(plane<<24);
    W u=left&~31u,v=up&~31u,w=(right-u+CELL)&~31u,h=(bottom-v+CELL)&~31u;
    W rect=(u>>5)|(v<<1)|(w<<7)|(h<<13);
    Tile *last=recent[plane];
    if(last&&last->key==key&&last->rect==rect&&last->window==window)return last;
    W bucket=((key*2654435761u)^(rect*2246822519u)^(window*3266489917u))>>20;
    for(W i=heads[bucket];i;i=tiles[i].next){
        Tile *t=tiles+i;
        if(t->key==key&&t->rect==rect&&t->window==window)return recent[plane]=t;
    }
    W row=h/CELL;
    if(allocated==ENTRIES)return NULL;
    if(!shelf_x[row]||shelf_x[row]+w>ATLAS_W){
        if(top+h>ATLAS_H)return NULL;
        shelf_y[row]=top;shelf_x[row]=0;top+=h;
    }
    Tile *t=tiles+ ++allocated;
    *t=(Tile){key,rect,window,shelf_x[row],shelf_y[row],u,v,w,h,heads[bucket],1,1,0};
    heads[bucket]=allocated;shelf_x[row]+=w;
    return recent[plane]=t;
}
static inline H rgba5551(H a){
    return (H)((a<<11)|((a&992)<<1)|((a&31744)>>9)|(a!=0));
}
static void unpack_tile(Tile *t,H *dst){
    W mode=t->key>>7&3,tx=(t->key&15)*64,ty=(t->key&16)*16;
    W palette=((t->key>>9)&32767)*16;
    W plane=t->key>>24;
    /* Expand the window before filtering. Adjacent unwrapped coordinates
     * then sample the correct pair of texels even across a window seam. */
    if(t->window||(plane&&mode==2)){
        W mx=(t->window&31)<<3,my=(t->window>>5&31)<<3;
        W ox=(t->window>>7)&mx,oy=(t->window>>12)&my;
        W shift=2-mode,mask=mode==0?15:255,any=0,opaque=1;
        for(W j=0;j<t->h;j++){
            W v=((t->v+j)&(255^my))|oy;
            const H *row=m.vram+(ty+v)*1024;
            for(W k=0;k<t->w;k++){
                W u=((t->u+k)&(255^mx))|ox;
                H a=row[(tx+(u>>shift))&1023];
                if(mode<2){
                    W bit=(u&((1u<<shift)-1))<<(2+mode);
                    a=m.vram[(palette+((a>>bit)&mask))&0x7ffff];
                }
                if(plane&&((a>>15)+1)!=plane)a=0;
                H c=rgba5551(a);
                any|=a;opaque&=c;*dst++=c;
            }
        }
        t->visible=!!any;
        t->opaque=opaque&1;
        return;
    }
    H colors[256];
    W any=0,opaque=1;
    if(mode<2){
        for(W j=0;j<(mode?256:16);j++){
            H a=m.vram[(palette+j)&0x7ffff];
            colors[j]=!plane||(a>>15)+1==plane?rgba5551(a):0;
        }
    }
    for(W j=0;j<t->h;j++){
        const H *row=m.vram+(ty+((t->v+j)&255))*1024;
        if(!mode){
            for(W k=0;k<t->w;k+=4){
                W a=row[tx+(((t->u+k)&255)>>2)];
                H c0=colors[a&15],c1=colors[(a>>4)&15];
                H c2=colors[(a>>8)&15],c3=colors[a>>12];
                *dst++=c0;*dst++=c1;*dst++=c2;*dst++=c3;
                any|=c0|c1|c2|c3;
                opaque&=c0&c1&c2&c3;
            }
        }else if(mode==1){
            for(W k=0;k<t->w;k+=2){
                W a=row[(tx+(((t->u+k)&255)>>1))&1023];
                H c0=colors[a&255],c1=colors[a>>8];
                *dst++=c0;*dst++=c1;any|=c0|c1;
                opaque&=c0&c1;
            }
        }else{
            for(W k=0;k<t->w;k++){
                H c=rgba5551(row[(tx+((t->u+k)&255))&1023]);
                *dst++=c;opaque&=c;
            }
        }
    }
    t->visible=!plane||!!any;
    t->opaque=opaque&1;
}
static inline int intersects(W a,W n,W b,W mlen){
    return a<b+mlen&&b<a+n;
}
/* Exact source rectangles for regular UVs. Conservatively invalidate
 * wrapped pages or palettes when a write intersects their scanlines. */
static void invalidate(W x,W y,W w,W h){
    for(W i=1;i<=allocated;i++){
        Tile *t=tiles+i;
        if(t->dirty)continue;
        W mode=t->key>>7&3,tx=(t->key&15)*64,ty=(t->key&16)*16;
        if(mode<2){
            W pal=((t->key>>9)&32767)*16,px=pal&1023,py=pal>>10,n=mode?256:16;
            if((intersects(y,h,py,1)&&intersects(x,w,px,n))||
               (px+n>1024&&intersects(y,h,(py+1)&511,1))){
                t->dirty=1;continue;
            }
        }
        if(t->window){
            if(intersects(y,h,ty,256))t->dirty=1;
            continue;
        }
        W shift=2-mode,sx=tx+(t->u>>shift),width=t->w>>shift;
        if((t->v+t->h>256?intersects(y,h,ty,256):intersects(y,h,ty+t->v,t->h))&&
           (t->u+t->w>256||sx+width>1024||intersects(x,w,sx,width)))t->dirty=1;
    }
}
static void atlas_write(W x,W y,W w,W h,const H *src){
    int changed=0;
    for(W j=0;j<h;j++,src+=w){
        H *dst=m.vram+((y+j)&511)*1024;
        W n=w<1024-x?w:1024-x;
        if(memcmp(dst+x,src,n*2)){
            memcpy(dst+x,src,n*2);changed=1;
        }
        if(w>n&&memcmp(dst,src+n,(w-n)*2)){
            memcpy(dst,src+n,(w-n)*2);changed=1;
        }
    }
    if(!changed)return;
    if(x+w>1024||y+h>512)invalidate(0,0,1024,512);
    else invalidate(x,y,w,h);
}
