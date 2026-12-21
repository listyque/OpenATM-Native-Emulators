#include "psx.h"
#include <time.h>
Machine m;
void gte_ref(W op);
void fail(W pc,W code){fprintf(stderr,"unexpected op %x pc %x\n",code,pc);exit(2);}
static W random_word(void){
    static W v=0x9fe0c215;
    v^=v<<13;v^=v>>17;v^=v<<5;return v;
}
static uint64_t ns(void){
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000000+t.tv_nsec;
}
static W bench(void (*fn)(W),W op,W n,W *checksum){
    memset(m.c,0,sizeof m.c);memset(m.d,0,sizeof m.d);
    m.c[0]=m.c[2]=m.c[4]=4096;
    m.c[1]=0x1000080;m.c[3]=0x20000a0;m.c[7]=1200;m.c[26]=320;
    m.d[0]=0x0013ffdb;m.d[2]=0x00200035;m.d[4]=0xffcc0037;
    m.d[3]=300;m.d[5]=600;
    projection_changed=1;
    W acc=0;
    uint64_t start=ns();
    for(W i=0;i<n;i++){
        m.d[1]=i&1023;fn(op);
        acc+=m.d[14]^m.d[27]^m.c[31];
    }
    *checksum=acc;
    return (W)(ns()-start);
}
static int benchmark(void){
    projection_reset();
    const W ops[]={0x80030,0x80012};
    for(int k=0;k<2;k++){
        W sums[2],times[2];
        for(W trial=0;trial<6;trial++){
            for(W j=0;j<2;j++){
                W i=j^(trial&1);
                times[i]=bench(i?gte:gte_ref,ops[k],100000,&sums[i]);
            }
            if(sums[0]!=sums[1])return 1;
            if(trial)printf("GTE op=%x count=100000 scalar_ns=%u arm_ns=%u checksum=%08x\n",
                            ops[k],times[0],times[1],sums[0]);
        }
    }
    return 0;
}
int main(int argc,char **argv){
    projection_reset();
    if(argc==2&&!strcmp(argv[1],"bench"))return benchmark();
    static const W ops[]={1,48,18,19,22,27,28,30,32,63,20,16,17,42,61,62,12,40,45,46,6};
    W d[32],c[32],expect[32],flags[32];
    for(W i=0;i<262144;i++){
        for(int k=0;k<32;k++){m.d[k]=d[k]=random_word();m.c[k]=c[k]=random_word();}
        W op=(random_word()&0xfffc0)|ops[i%(sizeof ops/sizeof *ops)];
        if(i<131072){
            /* Identity-depth transform with every possible saturated SZ
             * and both random and near-overflow projection distances. */
            op=0x80001;
            m.c[3]=c[3]=m.c[4]=c[4]=0;
            m.c[7]=c[7]=(H)i;
            if(i<65536)m.c[26]=c[26]=(H)(i*2-1);
        }
        /* Repeated keys exercise FIFO and accumulated FLAG on cache hits.
         * Mutate projection state while keeping the coordinates fixed. */
        if(i>=253952){
            op=i&1?0x80030:0x80001;
            for(W j=0;j<6;j++)m.d[j]=d[j]=j*33+44;
            for(W j=0;j<29;j++)m.c[j]=c[j]=j*8193;
            m.c[7]=c[7]=100+(i>>6);
            if(!(i%11))m.c[24]=c[24]=random_word();
        }
        if((op&63)==42){
            if(i&1)m.d[20]=d[20]=d[22]^0xff000000;
            if(i&2)m.d[21]=d[21]=d[20];
        }
        projection_changed=1;
        gte_ref(op);
        memcpy(expect,m.d,sizeof d);memcpy(flags,m.c,sizeof c);
        memcpy(m.d,d,sizeof d);memcpy(m.c,c,sizeof c);
        W fn=op&63;
        if(getenv("ATM_PSX_GTE_LIVE")&&(fn==18||((op&0x80000)&&
           (fn==16||fn==42||fn==19||fn==22||fn==27||fn==30||fn==32||fn==63))))gte_live(op,0);
        else if((op&0x80400)==0x80000&&(fn==1||fn==48||fn==16||fn==42))gte_fast(fn);
        else gte(op);
        if(memcmp(m.d,expect,sizeof d)||memcmp(m.c,flags,sizeof c)){
            fprintf(stderr,"GTE mismatch i=%u op=%x\n",i,op);return 1;
        }
    }
    projection_report();
    puts("GTE scalar vs ARM registers and flags OK (262144 vectors)");
    return 0;
}
