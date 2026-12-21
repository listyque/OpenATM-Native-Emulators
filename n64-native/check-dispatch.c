/* Headless ARM only. Count decoder work on the last 180 VI of a replay.
 * Keep the counter table and updates out of the installed core. */
#include "cpu.h"
static W first_vi,decoded[64][33][64],dispatches,guest;
static void count_step(W pc,W op){
    if(m.vi>=first_vi){
        W major=op>>26,fmt=major==17?(op>>21&31):32;
        W sub=major==0||(major==17&&fmt>=16)?op&63:0;
        decoded[major][fmt][sub]++;
    }
    step(pc,op);
}
#include "armjit.h"
static int count_run(W pc){
    W before=m.count;
    int ok=jit_run_inner(pc);
    if(m.vi>=first_vi&&ok){dispatches++;guest+=m.count-before;}
    return ok;
}
#define step count_step
#define jit_run_inner count_run
#define main verify_main
#include "probe.c"
#undef main

int main(int argc,char **argv){
    if(argc<3||atoi(argv[2])<180)return 1;
    first_vi=atoi(argv[2])-180;
    int rc=verify_main(argc,argv);
    if(rc||!guest)return 1;
    W total=0;
    for(unsigned op=0;op<64;op++)for(unsigned fmt=0;fmt<33;fmt++)
        for(unsigned fn=0;fn<64;fn++){
            W n=decoded[op][fmt][fn];
            if(n)fprintf(stderr,"DECODE %u op=%u fmt=%u fn=%u\n",n,op,fmt,fn);
            total+=n;
        }
    fprintf(stderr,"DISPATCH start=%u native=%u calls=%u interpreted=%u\n",
            first_vi,guest,dispatches,total);
    return 0;
}
