#include "psx.h"
#include <libchdr/chd.h>
#include <strings.h>
#ifdef CORE
#include <pthread.h>
#endif
static chd_file *cd;
static W cached, stride, count, total_hunks;
static B *buf;
#ifdef CORE
static B *pf_buf;
static W pf_hunk, pf_want;
static int pf_ready, pf_busy, pf_stop, pf_started;
static pthread_t pf_thread;
static pthread_mutex_t pf_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pf_cv=PTHREAD_COND_INITIALIZER;
static void *prefetch_worker(void *arg){
    (void)arg;
    pthread_mutex_lock(&pf_mu);
    for(;;){
        while(!pf_busy&&!pf_stop)pthread_cond_wait(&pf_cv,&pf_mu);
        if(pf_stop)break;
        W h=pf_want;
        pthread_mutex_unlock(&pf_mu);
        int ok=chd_read(cd,h,pf_buf)==CHDERR_NONE;
        pthread_mutex_lock(&pf_mu);
        pf_busy=0;
        if(ok&&!pf_stop){pf_hunk=h;pf_ready=1;}
        pthread_cond_broadcast(&pf_cv);
    }
    pthread_mutex_unlock(&pf_mu);
    return NULL;
}
#endif
/* Local test scenes carry only the sector sequence for one input replay.
 * Machine contains no host pointers. Both builds use little endian words. */
static FILE *scene,*raw;
void close_disc(void){
#if defined(CORE) || defined(ASYNC_SPU)
    extern void mix_shutdown(void);
    mix_shutdown();
#endif
    jit_close();
    patch_clear();
#ifdef CORE
    if(pf_started){
        pthread_mutex_lock(&pf_mu);
        pf_stop=1;
        pthread_cond_broadcast(&pf_cv);
        pthread_mutex_unlock(&pf_mu);
        pthread_join(pf_thread,NULL);
        pf_started=0;pf_busy=0;pf_ready=0;pf_stop=0;
    }
    free(pf_buf);pf_buf=NULL;
#endif
    free(buf);buf=NULL;
    if(cd)chd_close(cd);
    if(raw)fclose(raw);
    if(scene && fclose(scene))m.error=1;
    scene=NULL;cd=NULL;raw=NULL;
}
#ifndef CORE
int save_scene(const char *file){
    if((!cd&&!raw)||scene)return 0;
    fastmem_sync_out();
    scene=fopen(file,"wb");
    W header[]={sizeof m,1};
    return scene&&fwrite("ATMPSXQA",1,8,scene)==8&&fwrite(header,4,2,scene)==2&&fwrite(&m,sizeof m,1,scene)==1;
}
#endif
static int read_sector(W lba,B *dst){
    B *p;
    if(raw){
        if(fseeko(raw,(off_t)lba*2352,SEEK_SET)||fread(buf,1,2352,raw)!=2352)return 0;
        p=buf;
    }else if(cd){
        W h=lba/count;
        if(cached!=h){
#ifdef CORE
            if(pf_started){
                pthread_mutex_lock(&pf_mu);
                while(pf_busy)pthread_cond_wait(&pf_cv,&pf_mu);
                if(pf_ready&&pf_hunk==h){
                    B *tmp=buf;buf=pf_buf;pf_buf=tmp;
                    cached=h;pf_ready=0;
                }else{
                    pf_ready=0;
                    if(chd_read(cd,h,buf)!=CHDERR_NONE){
                        pthread_mutex_unlock(&pf_mu);
                        return 0;
                    }
                    cached=h;
                }
                if(h+1<total_hunks){
                    pf_want=h+1;pf_busy=1;
                    pthread_cond_signal(&pf_cv);
                }
                pthread_mutex_unlock(&pf_mu);
            }else
#endif
            {
                if(chd_read(cd,h,buf)!=CHDERR_NONE)return 0;
                cached=h;
            }
        }
        p=buf+stride*(lba%count);
    }else return 0;
    if(dst==m.cd.data && (m.cd.mode&64)&&p[15]==2&&(p[18]&4)){
        m.reads++;return 2;
    }
    if(dst==m.cd.data && verbose==2)
        fprintf(stderr,"sector %u mode=%x sub=%08x first=%08x\n",lba,m.cd.mode,word(p+16),word(p+24));
    if(dst==m.cd.data && (m.cd.mode&32))memcpy(dst,p+12,2340);
    else memcpy(dst,p+(p[15]==2?24:16),2048);
    m.reads++;
    return 1;
}
static int fetch_sector(W lba,B *dst){
    if(!scene||dst!=m.cd.data)return read_sector(lba,dst);
    W pair[2]={lba,0};
    if(cd||raw){
        pair[1]=read_sector(lba,dst);
        if(fwrite(pair,4,2,scene)!=2||fwrite(dst,1,2352,scene)!=2352)return 0;
    }else{
        if(fread(pair,4,2,scene)!=2||pair[0]!=lba||fread(dst,1,2352,scene)!=2352)return 0;
        m.reads++;
    }
    return pair[1];
}
int sector(W lba,B *dst){
    uint64_t at=profiling?profile_ns():0;
    int ok=fetch_sector(lba,dst);
    if(profiling)prof.cd+=profile_ns()-at;
    return ok;
}
static W find(W dir,W size,const char *name,W *length){
    B b[2048];
    if(size>0x100000)return 0;
    for(W i=0;i<size;i+=2048){
        if(!sector(dir+i/2048,b))return 0;
        for(W j=0;j+34<=2048 && b[j];j+=b[j]){
            B *p=b+j;
            if(p[0]<34 || j+p[0]>2048 || 33+p[32]>p[0])return 0;
            char s[256]={0};
            memcpy(s,p+33,p[32]);
            s[strcspn(s,";")]=0;
            if(verbose)fprintf(stderr,"ISO %s %u %u\n",s,word(p+2),word(p+10));
            if(!strcasecmp(name,s)){*length=word(p+10);return word(p+2);}
        }
    }
    return 0;
}
static int load_exe(W lba){
    B b[2048];
    if(!lba || !sector(lba,b)||memcmp(b,"PS-X EXE",8))return 0;
    W off=word(b+24)&(RAM-1),len=word(b+28);
    if(!len || len>RAM-off)return 0;
    jump(word(b+16));
    m.r[28]=word(b+20);
    m.r[29]=m.r[30]=word(b+48)?word(b+48)+word(b+52):0x801fff00;
    m.cp[12]=0x10900401;m.cp[15]=2;
    for(W i=0;i<len;i+=2048){
        if(!sector(lba+1+i/2048,b))return 0;
        memcpy(m.ram+off+i,b,len-i<2048?len-i:2048);
    }
    fprintf(stderr,"EXE pc=%08x addr=%x size=%u\n",m.pc,off,len);
    return 1;
}
/* PCSX HLE ExCB contains four 8-byte queues. Only game handlers are
 * executable in our HLE, not the low-RAM BIOS stubs chained after them. */
static int guest_code(W a){
    return !(a&3)&&a>=0x80010000u&&a<0x80200000u;
}
static void snapshot_handlers(void){
    W base=ram(0x100);
    if(!base||ram(0x104)!=32||(base&3)||(base&0x1fffffff)>RAM-32)return;
    for(W i=0;i<4;i++){
        W p=ram(base+8*i);
        if(!guest_code(p)||p>0x801ffff4u)continue;
        W service=ram(p+4),verify=ram(p+8);
        if(guest_code(verify)&&(!service||guest_code(service)))m.handlers[i]=p;
    }
}
static int snapshot(FILE *f){
    B sub[792],gpu[1032];
    if(fseek(f,0x9025,SEEK_SET)||fread(m.ram,1,RAM,f)!=RAM||
       fseek(f,524288,SEEK_CUR)||fread(m.io,1,65536,f)!=65536||
       fread(sub,1,sizeof sub,f)!=sizeof sub||fread(gpu,1,sizeof gpu,f)!=sizeof gpu||
       fread(m.vram,1,sizeof m.vram,f)!=sizeof m.vram)return 0;
    B header[20];
    if(fread(header,1,20,f)==20&&!memcmp(header+4,"PBOSS",5)&&word(header+12)==5){
        if(fread(m.io+0x1c00,1,512,f)!=512||fread(m.spu,1,sizeof m.spu,f)!=sizeof m.spu)return 0;
    }
    memcpy(m.r,sub,136);memcpy(m.cp,sub+136,128);
    memcpy(m.d,sub+264,128);memcpy(m.c,sub+392,128);
    jump(word(sub+520));
    m.hook=ram(0x75d0);m.irq=word(m.io+0x1070);m.mask=word(m.io+0x1074);
    snapshot_handlers();
    m.pad=ram(0x74c8);
    if((m.pad&0x1fffffff)>RAM-4 || (ram(m.pad)&0xffff)!=0x4100)m.pad=0;
    m.dma=word(m.io+0x10f4);m.display=word(gpu+8+5*4);
    m.mode=word(gpu+8+8*4);
    if(m.pc==0x80000080){jump(m.cp[14]);m.cp[12]=(m.cp[12]&~15u)|((m.cp[12]>>2)&15);}
    fprintf(stderr,"RESUME pc=%08x hook=%08x sr=%08x\n",m.pc,m.hook,m.cp[12]);
    return m.hook>=0x80000000 && m.hook<0x80200000;
}
static int load(const char *file){
    close_disc();
    memset(&m,0,sizeof m);
    m.ticklen=564480;
    FILE *f=fopen(file,"rb");if(!f)return 0;
    B b[2049]={0};
    int state=fread(b,1,40,f)==40&&!memcmp(b,"STv4 PCSXra",11)&&word(b+32)==0x8b410006 && b[36];
    if(!memcmp(b,"ATMPSXQA",8)){
        if(getenv("ATM_PSX_BENCH") && (word(b+8)==sizeof m || word(b+8)==__builtin_offsetof(Machine,timer1_base)) && word(b+12)==1 &&
           !fseek(f,16,SEEK_SET)&&fread(&m,word(b+8),1,f)==1&&m.load<32&&
           m.cd.tracks<100&&m.cd.pos<=16&&m.cd.len<=16&&m.cd.np<=16&&
           m.spu_ptr<sizeof m.spu&&!(m.spu_ptr&1)&&m.active<0x1000000&&(m.ticklen==564480||m.ticklen==677376)){
            for(W i=0;i<24;i++){
                Voice *v=m.voice+i;
                if(v->phase>=32*4096||v->env<0||v->env>32767||v->stage>4){fclose(f);return 0;}
            }
            scene=f;patch_load("");return 1;
        }
        fclose(f);return 0;
    }
    int ok=state && snapshot(f);
    fclose(f);
    if(state){if(ok)patch_load("");return ok;}
    if(chd_open(file,CHD_OPEN_READ,NULL,&cd)==CHDERR_NONE){
        const chd_header *hdr=chd_get_header(cd);
        stride=hdr->unitbytes;cached=~0u;total_hunks=hdr->totalhunks;
        W position=150;
        for(W i=0;i<99;i++){
            char meta[256]={0};W frames;
            if(chd_get_metadata(cd,CDROM_TRACK_METADATA2_TAG,i,meta,255,NULL,NULL,NULL)!=CHDERR_NONE &&
               chd_get_metadata(cd,CDROM_TRACK_METADATA_TAG,i,meta,255,NULL,NULL,NULL)!=CHDERR_NONE)break;
            const char *p=strstr(meta,"FRAMES:");
            if(!p||sscanf(p,"FRAMES:%u",&frames)!=1)break;
            m.cd.start[++m.cd.tracks]=position;
            position+=frames;
        }
        m.cd.start[0]=position;
        if(stride<2352 || !hdr->hunkbytes || hdr->hunkbytes>(16u<<20) || hdr->hunkbytes%stride || !(count=hdr->hunkbytes/stride))return 0;
        buf=malloc(hdr->hunkbytes);
        if(!buf)return 0;
#ifdef CORE
        pf_buf=malloc(hdr->hunkbytes);
        if(pf_buf){
            pf_stop=pf_busy=pf_ready=0;
            if(!pthread_create(&pf_thread,NULL,prefetch_worker,NULL))pf_started=1;
            else{free(pf_buf);pf_buf=NULL;}
        }
#endif
    }else{
        raw=fopen(file,"rb");
        if(!raw||fseeko(raw,0,SEEK_END))return 0;
        off_t sz=ftello(raw);
        if(sz<=16*2352||sz%2352)return 0;
        buf=malloc(2352);
        if(!buf)return 0;
        m.cd.tracks=1;m.cd.start[1]=150;m.cd.start[0]=150+(W)(sz/2352);
    }
    if(!sector(16,b)||memcmp(b+1,"CD001",5))return 0;
    W dir=word(b+158),size=word(b+166),len;
    W cnf=find(dir,size,"SYSTEM.CNF",&len);
    if(!cnf)return load_exe(find(dir,size,"PSX.EXE",&len));
    if(!sector(cnf,b))return 0;
    char *s=strchr((char*)b,':');if(!s)return 0;
    while(*++s=='\\'||*s=='/'){}
    s[strcspn(s,";\r\n \t")]=0;
    const char *ov=getenv("ATM_PSX_BOOT_EXE");
    if(ov&&*ov)s=(char*)ov;
    if(!strncasecmp(s,"SLES",4)||!strncasecmp(s,"SCES",4))m.ticklen=677376;
    fprintf(stderr,"BOOT %s\n",s);
    patch_load(s);
    if(!strcasecmp(s,"SLUS_004.33")&&!getenv("ATM_PSX_FULL_BOOT")){
        W game=find(dir,size,"GAME.EXE",&len);
        if(game&&load_exe(game))return 1;
    }
    return load_exe(find(dir,size,s,&len));
}
int boot(const char *file){
    if(!load(file)){close_disc();return 0;}
    reset_cpu();
    return 1;
}
