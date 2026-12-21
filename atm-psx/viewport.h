#pragma once
#include "psx.h"
/* The draw area can be a clip rectangle inside a back buffer. Only
 * full-screen areas select a new buffer. E5 remains relative to VRAM. */
typedef struct {int x,y,w,h,dx,dy;} View;
static View viewport(W start,W end,W offset,W *origin,int width,int height){
    int x=start&1023,y=(start>>10)&511;
    int right=(end&1023)+1,bottom=((end>>10)&511)+1;
    if(right-x>=width&&bottom-y>=height*3/4)*origin=start;
    int ox=*origin&1023,oy=(*origin>>10)&511;
    x-=ox;y-=oy;right-=ox;bottom-=oy;
    if(x<0)x=0;
    if(y<0)y=0;
    if(right>width)right=width;
    if(bottom>height)bottom=height;
    if(right<x||bottom<y)x=y=right=bottom=0;
    int left=x*VIDEO_W/width,top=y*VIDEO_H/height;
    int r=right*VIDEO_W/width,b=bottom*VIDEO_H/height;
    return (View){left,VIDEO_H-b,r-left,b-top,
        ((I)(offset<<5)>>5)-ox,((I)((offset>>11)<<5)>>5)-oy};
}
