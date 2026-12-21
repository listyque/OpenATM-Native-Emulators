#pragma once
#include "machine.h"

/* Hash the entire word-aligned, normalized image, including overlays. */
static char rom_hash[65];
static inline W ror32(W x,unsigned n){return (x>>n)|(x<<(32-n));}
static void rom_sha256(B digest[32]){
    static const W k[]={
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
    W s[]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    W padded=(rom_size+9+63)&~63u;
    for(W i=0;i<padded;i+=64){
        W w[64]={0};
        for(W j=0;j<16&&i+4*j<rom_size;j++)w[j]=word(rom+i+4*j);
        if(rom_size>=i&&rom_size<i+64)w[(rom_size-i)/4]=0x80000000u;
        if(i+64==padded)w[15]=rom_size*8;
        W a=s[0],b=s[1],c=s[2],d=s[3],e=s[4],f=s[5],g=s[6],h=s[7];
        for(int j=0;j<64;j++){
            if(j>=16){
                W x=w[j-15],y=w[j-2];
                w[j]=w[j-16]+(ror32(x,7)^ror32(x,18)^(x>>3))+w[j-7]+(ror32(y,17)^ror32(y,19)^(y>>10));
            }
            W t=h+(ror32(e,6)^ror32(e,11)^ror32(e,25))+((e&f)^(~e&g))+k[j]+w[j];
            W u=(ror32(a,2)^ror32(a,13)^ror32(a,22))+((a&b)^(a&c)^(b&c));
            h=g;g=f;f=e;e=d+t;d=c;c=b;b=a;a=t+u;
        }
        s[0]+=a;s[1]+=b;s[2]+=c;s[3]+=d;s[4]+=e;s[5]+=f;s[6]+=g;s[7]+=h;
    }
    for(int i=0;i<8;i++){
        digest[i*4]=(B)(s[i]>>24);digest[i*4+1]=(B)(s[i]>>16);
        digest[i*4+2]=(B)(s[i]>>8);digest[i*4+3]=(B)s[i];
    }
}
static enum Cart identify(void){
    B digest[32];
    rom_sha256(digest);
    for(int i=0;i<32;i++)snprintf(rom_hash+i*2,3,"%02x",digest[i]);
    if(!strcmp(rom_hash,"951b6e3ae20fa5eed054f55e9c345b7eaa913930b330cd87e0ade373233bc417"))return FORCE;
    if(!strcmp(rom_hash,"17ce077343c6133f8c9f2d6d6d9a4ab62c8cd2aa57c40aea1f490b4c8bb21d91"))return MARIO;
    if(!strcmp(rom_hash,"d6b8538dd63f0132ecb2856e7d32816ed3c30e3e479aecd23cf83fb6ba17a5da"))return KART;
    return OTHER;
}
