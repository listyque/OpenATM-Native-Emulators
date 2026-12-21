#include "psx.h"
#ifndef CORE
static Stream logbuf;
/* Maintain uploaded texture data for headless scene capture. No rasterizer. */
static void transfers(void){
    static W x,y,width,n,pixel;
    for(W i=0;i<out->len;){
        W *p=out->data+i,cmd=*p>>24;
        if(n){
            for(W j=0;j<2&&n;j++,n--,pixel++){
                W col=(x+pixel%width)&1023,row=(y+pixel/width)&511;
                m.vram[1024*row+col]=*p>>(16*j);
            }
            i++;
        }else if(cmd>=160&&cmd<192&&out->len-i>=3){
            x=p[1]&1023;y=(p[1]>>16)&511;
            width=((p[2]-1)&1023)+1;
            n=width*((((p[2]>>16)-1)&511)+1);pixel=0;i+=3;
        }else if(cmd>=32&&cmd<64){
            W points=3+!!(cmd&8);
            i+=1+points*(1+!!(cmd&4))+(points-1)*!!(cmd&16);
        }else if(cmd>=64&&cmd<96){
            i+=3+!!(cmd&16);
            if(cmd&8){
                while(i<out->len&&(out->data[i]&0xf000f000)!=0x50005000)i++;
                i++;
            }
        }else if(cmd>=96&&cmd<128)i+=2+!!(cmd&4)+!(cmd&24);
        else if(cmd>=128&&cmd<160)i+=4;
        else if(cmd==2||(cmd>=192&&cmd<224))i+=3;
        else{
            if(cmd>=225&&cmd<=230)m.draw[cmd&7]=*p;
            i++;
        }
    }
}
int main(int argc,char **argv){
    if(argc<2)return 2;
    verbose=getenv("TRACE")?atoi(getenv("TRACE")):0;
    out=&logbuf;
    if(!boot(argv[1])){fprintf(stderr,"boot failed\n");return 2;}
    profiling=getenv("ATM_PSX_COST")!=NULL;
    FILE *gte_log=getenv("GTE_TRACE")?fopen("gte.bin","wb"):NULL;
    if(getenv("GTE_TRACE")&&!gte_log)return 3;
    FILE *gp=getenv("PACKETS")?fopen("stream.bin","wb"):NULL;
    int audio=gp&&!getenv("ATM_PSX_SILENT_QA");
    FILE *pcm=audio?fopen("pcm.bin","wb"):NULL;
    if(getenv("PACKETS")&&((audio&&!pcm)||!gp))return 3;
    W n=argc>2?atoi(argv[2]):5,draws=0;
    FILE *p=argc>3?fopen(argv[3],"rb"):NULL;
    const char *scene=getenv("SAVE_SCENE");
    FILE *drive=scene&&argc>4?fopen(argv[4],"rb"):NULL;
    if(argc>4&&!drive)return 3;
    if(argc>3&&!p)return 3;
    W tail=getenv("ATM_PSX_ENDURANCE")?4200:244;
    for(W i=0;i<n+(scene?tail:0)&&!m.error;i++){
        if(scene&&i==n){
            fprintf(stderr,"SCENE pad=%x mode=%x area=%08x %08x offset=%08x time=%u cd=%u\n",
                    m.pad,m.mode,m.draw[3],m.draw[4],m.draw[5],m.period,m.cd.lba);
            if(!save_scene(scene))return 3;
        }
        H pad=0;
        if(i<n&&p&&fread(&pad,2,1,p)!=1)return 3;
        if(i>=n&&drive&&fread(&pad,2,1,drive)!=1)return 3;
        tick(pad);
        if(gte_log&&(fwrite(m.d,sizeof m.d,1,gte_log)!=1||
                     fwrite(m.c,sizeof m.c,1,gte_log)!=1||
                     fwrite(&m.gtes,sizeof m.gtes,1,gte_log)!=1))return 3;
        if(scene&&i<n){transfers();continue;}
        if(pcm&&fwrite(out->pcm,4,out->samples,pcm)!=out->samples)return 3;
        if(out->len)draws++;
        if(gp&&out->len)fwrite(out->data,4,out->len,gp);
        if(i<10||i+1==n||i%60==59||m.error||verbose)
            fprintf(stderr,"%u pc=%08x ra=%08x sr=%x irq=%x/%x hook=%x gp=%u lists=%u gte=%u display=%x cd=%u\n",i+1,m.pc,m.r[31],m.cp[12],m.irq,m.mask,m.hook,out->len,m.lists,m.gtes,m.display,m.reads);
    }
    if(gte_log&&fclose(gte_log))return 3;
    if(p)fclose(p);
    if(drive)fclose(drive);
    if(pcm&&fclose(pcm))return 3;
    if(gp&&fclose(gp))return 3;
    if(getenv("DUMP")){
        FILE *f=fopen("dump.bin","wb");if(!f)return 3;
        fwrite(ram_mem,1,RAM,f);fwrite(m.r,4,34,f);fclose(f);
    }

    fprintf(stderr,"native=%u loop=%u\n",m.native,m.fast);
    if(profiling)fprintf(stderr,"ARM_PATHS loops=%u pairs=%u\n",prof.loops,prof.pairs);
    close_disc();
    fprintf(stderr,"ticks=%u active=%u pc=%08x err=%u\n",m.frame,draws,m.pc,m.error);
    return m.error;
}
#endif
