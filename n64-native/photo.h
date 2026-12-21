#pragma once
#include "machine.h"

/* RSP JPEG task with RGBA5551 output. The game has already decoded
 * the entropy stream. Use a separable floating-point inverse DCT here,
 * so rounding can differ from the original fixed-point vector unit. */
static W channel5(float f){
    return f<=0?0:f>=248?31:(W)f>>3;
}
static int photo(W data,W size){
    if(size<24||data>RAM-24)return 0;
    W addr=word(m.ram+data),count=word(m.ram+data+4),mode=word(m.ram+data+8);
    if(mode!=0&&mode!=2)return 0;
    W luma=2+mode,stride=(luma+2)*128;
    if(addr>RAM||count>(RAM-addr)/stride)return 0;
    int16_t q[3][64];
    for(int c=0;c<3;c++){
        W p=word(m.ram+data+12+4*c);
        if(p>RAM-128)return 0;
        for(int i=0;i<64;i++)q[c][i]=(int16_t)rh(BASE+p+2*i);
    }
    float basis[8][8];
    for(int i=0;i<8;i++)for(int k=0;k<8;k++)
        basis[i][k]=k?0.5f*cosf((2*i+1)*k*0.19634954084936f):0.35355339059327f;
    for(W block=0;block<count;block++,addr+=stride){
        float samples[6][64];
        for(W c=0;c<luma+2;c++){
            float freq[8][8],tmp[8][8];
            unsigned i=0;
            for(int sum=0;sum<15;sum++){
                int lo=sum<8?0:sum-7,hi=sum<8?sum:7;
                for(int j=lo;j<=hi;j++){
                    int row=(sum&1)?j:sum-j;
                    int val=(int16_t)rh(BASE+addr+128*c+2*i);
                    freq[row][sum-row]=(float)(val*q[c<luma?0:c-luma+1][i++]);
                }
            }
            for(int y=0;y<8;y++)for(int x=0;x<8;x++){
                float v=0;
                for(int k=0;k<8;k++)v+=freq[y][k]*basis[x][k];
                tmp[y][x]=v;
            }
            for(int y=0;y<8;y++)for(int x=0;x<8;x++){
                float v=0;
                for(int k=0;k<8;k++)v+=tmp[k][x]*basis[y][k];
                samples[c][8*y+x]=v;
            }
        }
        for(W y=0;y<luma*4;y++)for(W x=0;x<16;x++){
            W ix=8*(mode?y/2:y)+x/2;
            float cb=samples[luma][ix],cr=samples[luma+1][ix];
            float level=128.001f+samples[(y/8)*2+x/8][8*(y&7)+(x&7)];
            W r=channel5(level+1.402f*cr),b=channel5(level+1.772f*cb);
            W g=channel5(level-0.344136f*cb-0.714136f*cr);
            wh(BASE+addr+2*(y*16+x),(r<<11)|(g<<6)|(b<<1)|1);
        }
    }
    return 1;
}
