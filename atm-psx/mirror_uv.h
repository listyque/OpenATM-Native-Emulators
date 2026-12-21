/* Four mirrored flat textured quads can encode the far UV as the
 * first sample outside the patch. Verify the shared grid, page, CLUT
 * and all mirrored endpoints before converting to inclusive centres. */
#pragma once
static int mirrored_uv(const W *p,W remaining){
    if(remaining<36||(*p>>24&0xfe)!=0x2e)return 0;
    const W *b=p+9,*c=p+18,*d=p+27;
    if(*p!=*b||*p!=*c||*p!=*d)return 0;
    if(p[3]!=b[1]||p[7]!=b[5]||b[1]!=c[5]||b[3]!=c[7]||
       c[1]!=d[3]||c[5]!=d[7]||d[5]!=p[1]||d[7]!=p[3])return 0;
    int x0=(B)p[2],x1=(B)b[2],y0=(B)(p[2]>>8),y1=(B)(d[2]>>8);
    if(abs(x1-x0)<2||abs(y1-y0)<2)return 0;
    for(W i=0;i<4;i++){
        const W *q=p+i*9;
        if(((p[2]^q[2])>>16)||((p[4]^q[4])>>16))return 0;
        if(((q[1]^q[5])&65535)||((q[3]^q[7])&65535)||
           ((q[1]^q[3])>>16)||((q[5]^q[7])>>16))return 0;
        int u=i==1||i==2?x1:x0,v=i>=2?y1:y0;
        int endu=x0+x1-u,endv=y0+y1-v;
        endu+=endu>u?1:-1;endv+=endv>v?1:-1;
        if((B)q[2]!=u||(B)(q[2]>>8)!=v||
           (B)q[4]!=endu||(B)(q[4]>>8)!=v||
           (B)q[6]!=u||(B)(q[6]>>8)!=endv||
           (B)q[8]!=endu||(B)(q[8]>>8)!=endv)return 0;
    }
    return 1;
}
static W mirrored_center(W start,W uv,W corner){
    int x=(B)uv,y=(B)(uv>>8);
    if(corner&1)x+=x>(B)start?-1:1;
    if(corner&2)y+=y>(B)(start>>8)?-1:1;
    return (uv&0xffff0000u)|(W)x|((W)y<<8);
}
