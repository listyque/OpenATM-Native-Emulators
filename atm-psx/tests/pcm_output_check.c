#include "output_pcm.h"
#undef NDEBUG
#include <assert.h>

static void limits(void){
    assert(pcm_level(NULL)==10&&pcm_level("15")==15&&pcm_level("0")==0);
    assert(pcm_level("20")==20&&pcm_level("999999999999")==20);
    assert(!pcm_level("-1")&&!pcm_level("20%")&&!pcm_level(""));
    I input[1764];
    for(W i=0;i<882;i++){
        input[2*i]=(i&1)?32767:-32768;
        input[2*i+1]=(i&1)?-32768:32767;
    }
    for(W n=735;n<=882;n+=147){
        PcmOutput p={.percent=100};
        uint64_t now=100;
        assert(pcm_output(&p,input,n,now)==n);
        for(W i=0;i<n*2;i++)assert(p.data[i]==input[i]/5);
        for(W j=0;j<320;j++){
            now+=16666+j*235;
            W out=pcm_output(&p,input,n,now);
            assert(out>=n&&out<=3*n);
            for(W i=0;i<out;i++){
                assert(abs(p.data[2*i])<=6553&&abs(p.data[2*i+1])<=6553);
                assert(abs(p.data[2*i]+p.data[2*i+1])<=1);
            }
            assert(p.data[2*out-1]==input[2*n-1]/5);
        }
        p.percent=0;
        assert(pcm_output(&p,input,n,now+9000000)==n);
        for(W i=0;i<2*n;i++)assert(!p.data[i]);
    }
    puts("PCM ceiling, silence, stereo phase, PAL/NTSC and pause OK");
}

/* Feed a captured schedule into a virtual 44.1 kHz sink with 60 ms
 * prebuffer. No ALSA device is opened. Use the same raw input twice. */
int main(int argc,char **argv){
    limits();
    if(argc==1)return 0;
    assert(argc==3);
    FILE *log=fopen(argv[1],"r"),*raw=fopen(argv[2],"rb");
    assert(log&&raw);
    char line[2048];
    I input[1470];
    PcmOutput p={.percent=20};
    W tick=0,peak=0,total=0;
    int64_t level[2]={0},missing[2]={0},highest=0;
    unsigned long long prev=0;
    while(fgets(line,sizeof line,log)){
        unsigned long long now;
        W i;
        if(sscanf(line,"PSX_PACE %u %llu",&i,&now)!=2)continue;
        tick++;
        if(i!=tick||now<=prev||fread(input,4,735,raw)!=735)return 2;
        W out=pcm_output(&p,input,735,now);
        for(W k=0;k<out*2;k++)if(abs(p.data[k])>peak)peak=abs(p.data[k]);
        for(W j=0;j<2;j++){
            if(prev&&tick>4){
                level[j]-=(now-prev)*441;
                if(level[j]<0){missing[j]-=level[j];level[j]=0;}
            }
            level[j]+=10000*(j?out:735);
        }
        if(level[1]>highest)highest=level[1];
        total+=out;prev=now;
    }
    printf("Trace ticks=%u output=%u peak=%u queue_max=%lld gap_frames_before=%lld after=%lld\n",
           tick,total,peak,(long long)(highest/10000),(long long)(missing[0]/10000),(long long)(missing[1]/10000));
    assert(tick==4200&&peak>0&&peak<=6553&&highest<8192*10000&&missing[1]*10<missing[0]);
    fclose(raw);fclose(log);
}
