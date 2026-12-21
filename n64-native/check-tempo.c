/* Offline signal tests. Nothing is sent to ALSA. */
#include "machine.h"
#include "libretro.h"
#include "playback.h"
#include <assert.h>

static int peak,jump,prev[2];
static W begin,frames,crossings;
static U power;
static size_t readout(const int16_t *p,size_t n){
    assert(n>0&&n<=2048);
    for(size_t i=0;i<n;i++,frames++){
        for(int ch=0;ch<2;ch++){
            I s=p[i*2+ch];
            if(abs(s)>peak)peak=abs(s);
            if(frames>=begin){
                I diff=abs(s-prev[ch]);
                if(diff>jump)jump=diff;
                if(!ch&&prev[ch]<=0&&s>0)crossings++;
                power+=s*s;
            }
            prev[ch]=s;
        }
    }
    return n;
}
int main(int argc,char **argv){
    if(argc!=2)return 2;
    /* Input is the last three seconds before the machine-state trailer. */
    FILE *f=fopen(argv[1],"rb");
    static B pcm[180*534*4];
    assert(f&&fread(pcm,1,sizeof pcm,f)==sizeof pcm);
    fclose(f);
    struct Playback clock={0};
    begin=LEAD+4800;
    for(W i=0;i<32;i++){
        int16_t block[1068];
        for(W j=0;j<534;j++)
            block[2*j]=block[2*j+1]=(I)(29000*sin(6.283185307179586*440*(i*534+j)/32040));
        U offset=i>15?120000:0;
        if(i==16)for(W ms=1;ms<=135;ms++)
            service_pcm(&clock,clock.last+1000*ms,readout);
        play_pcm(&clock,block,534,1000+i*16667ull+offset,0,1,readout);
    }
    printf("gap=120ms bridge=%u silence=%u jump=%d\n",clock.repeated,clock.extra,jump);
    assert(clock.repeated>=2720&&!clock.extra&&jump<450);
    for(W fps=30;fps>=18;fps-=3){
        for(int hz=0;hz<=880;hz+=220){
            struct Playback s={0};
            power=peak=jump=frames=crossings=0;
            begin=LEAD+4800;
            for(W block=0;block<180;block++){
                int16_t samples[1068];
                for(W i=0;i<534;i++){
                    W j=block*534+i;
                    W w=word(pcm+4*j);
                    samples[2*i]=w>>16;samples[2*i+1]=w;
                    if(hz)samples[2*i]=samples[2*i+1]=(I)(29000*sin(6.283185307179586*hz*j/32040));
                }
                U now=1000+(U)block*500000/fps;
                play_pcm(&s,samples,534,now,0,1,readout);
            }
            double measured=48000.*crossings/(frames-begin);
            double rms=sqrt(power/(2.*(frames-begin)));
            printf("fps=%u input=%d frames=%u peak=%d jump=%d rms=%.1f rate=%.2f added=%u\n",
                   fps,hz,frames,peak,jump,rms,measured,s.extra);
            assert(peak<=6553&&rms>30&&s.extra==0);
            assert(abs((I)frames-LEAD-4320000/(I)fps)<4500);
            if(hz)assert(fabs(measured-hz)<hz*0.015);
        }
    }
}
