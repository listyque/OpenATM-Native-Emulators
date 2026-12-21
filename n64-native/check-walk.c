/* Same guest inputs as device.py walk(), without the frontend queue. */
#define main replay_main
#define pollpad normal_pad
#include "probe.c"
#undef main
#undef pollpad
#include "walk-input.h"
int main(int argc,char **argv){
    recording=fopen("walk.pad","rb");
    if(!recording)return 2;
    int result=replay_main(argc,argv);
    fclose(recording);
    return result;
}
