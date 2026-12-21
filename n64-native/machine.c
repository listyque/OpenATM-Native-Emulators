#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "machine.h"
#include <fcntl.h>
#include <stddef.h>
#include <sys/mman.h>
#include <unistd.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif
#ifdef FRAME_PROFILE
#include "frame-profile.h"
#endif
#include "matrix-fast.h"
#include "photo.h"
#include "audio.h"

State m;
int fastmem_active;
static B *n64_ram_base;
enum { FASTMEM_ARENA_LO=0x10000000u, FASTMEM_ARENA_HI=0x60000000u,
       FASTMEM_KSEG0=0x20000000u, FASTMEM_KSEG1=0x40000000u };

#if defined(__linux__) && defined(__arm__)
static int va_overlaps(uintptr_t lo,uintptr_t hi,const uintptr_t (*maps)[2],size_t n){
    for(size_t i=0;i<n;i++)if(maps[i][0]<hi&&lo<maps[i][1])return 1;
    return 0;
}
#endif

__attribute__((constructor)) void n64_memory_init(void){
    if(n64_ram_base){m.ram=n64_ram_base;return;}
#if defined(__linux__) && defined(__arm__)
    if(!getenv("N64_NO_FASTMEM")){
        uintptr_t maps[512][2];
        size_t nmaps=0;
        FILE *fp=fopen("/proc/self/maps","r");
        if(fp){
            char line[512];
            while(fgets(line,sizeof line,fp)&&nmaps<512){
                unsigned long s=0,e=0;
                if(sscanf(line,"%lx-%lx",&s,&e)==2){
                    maps[nmaps][0]=(uintptr_t)s;
                    maps[nmaps][1]=(uintptr_t)e;
                    nmaps++;
                }
            }
            fclose(fp);
        }
        if(nmaps&&!va_overlaps(FASTMEM_ARENA_LO,FASTMEM_ARENA_HI,maps,nmaps)){
            char shm_name[64];
            snprintf(shm_name,sizeof shm_name,"/n64_ram_%ld",(long)getpid());
            int fd=shm_open(shm_name,O_CREAT|O_RDWR|O_EXCL,0600);
            if(fd>=0)shm_unlink(shm_name);
            else{
                char tmpl[]="/tmp/.n64_ram.XXXXXX";
                fd=mkstemp(tmpl);
                if(fd>=0)unlink(tmpl);
            }
            if(fd>=0){
                if(ftruncate(fd,RAM)==0){
                    void *arena=mmap((void*)(uintptr_t)FASTMEM_ARENA_LO,
                        FASTMEM_ARENA_HI-FASTMEM_ARENA_LO,PROT_NONE,
                        MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE|MAP_FIXED,-1,0);
                    if(arena==(void*)(uintptr_t)FASTMEM_ARENA_LO){
                        void *v0=mmap((void*)(uintptr_t)FASTMEM_KSEG0,RAM,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,fd,0);
                        void *v1=mmap((void*)(uintptr_t)FASTMEM_KSEG1,RAM,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,fd,0);
                        void *vc=mmap(NULL,RAM,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
                        if(v0==(void*)(uintptr_t)FASTMEM_KSEG0&&v1==(void*)(uintptr_t)FASTMEM_KSEG1&&vc!=MAP_FAILED){
                            close(fd);
                            if(!va_overlaps(0xA0000000u,0xB0000000u,maps,nmaps))
                                mmap((void*)0xA0000000u,0x10000000u,PROT_NONE,
                                     MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE|MAP_FIXED,-1,0);
                            if(!va_overlaps(FASTMEM_ARENA_HI,0x68000000u,maps,nmaps))
                                mmap((void*)(uintptr_t)FASTMEM_ARENA_HI,0x08000000u,PROT_NONE,
                                     MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE|MAP_FIXED,-1,0);
                            n64_ram_base=m.ram=(B*)vc;
                            fastmem_active=1;
                            return;
                        }
                        if(vc!=MAP_FAILED)munmap(vc,RAM);
                        munmap(arena,FASTMEM_ARENA_HI-FASTMEM_ARENA_LO);
                    }
                }
                close(fd);
            }
        }
    }
#endif
    n64_ram_base=calloc(1,RAM);
    if(!n64_ram_base)abort();
    m.ram=n64_ram_base;
    fastmem_active=0;
}
void fastmem_protect_os_page(W os_page,int ro){
    if(!fastmem_active||os_page>=RAM/4096)return;
    int prot=ro?PROT_READ:(PROT_READ|PROT_WRITE);
    mprotect((void*)(uintptr_t)(FASTMEM_KSEG0+os_page*4096u),4096u,prot);
    mprotect((void*)(uintptr_t)(FASTMEM_KSEG1+os_page*4096u),4096u,prot);
}
void n64_reset_state(void){
#ifdef NEAD
    nead_sync();
#endif
    n64_memory_init();
    memset(&m,0,offsetof(State,ram));
    m.ram=n64_ram_base;
    memset(m.sp,0,sizeof m.sp);
    memset(m.pif,0,sizeof m.pif);
    memset(m.ram,0,RAM);
}
W idle_cycles;
enum Cart cart,orig_cart;
W rom_size;
B sram[32768];
enum Gbi scene_gbi;
static enum Gbi task_gbi(void){
    if(orig_cart==MARIO)return F3D;
    if(orig_cart!=OTHER)return F3DEX;
    // Identify each task from its RSP data, independent of cartridge title.
    W p=word(m.sp+0xfd8)&0xffffff;
    W n=word(m.sp+0xfdc);
    if(n>4096)n=4096;
    if(p<=RAM-n)for(W i=0;i+34<=n;i+=4){
        const B *id=m.ram+p+i;
        if(word(id)!=0x52535020||memcmp(id,"RSP Gfx ucode F3D",17))continue;
        if(id[17]==' ')return F3D;
        return id[31]=='2'&&id[32]=='.'?F3DEX2:F3DEX;
    }
    return F3DEX;
}
/* Indexed CP0 mappings. KSEG0/1 go directly through physical_addr.
 * The face engine maps pairs of 64 KiB pages at 04000000. */
static struct Mapping {W base,mask,lo[2];} mappings[32];
void tlb_reset(void){memset(mappings,0,sizeof mappings);}
void tlb_write(void){
    W mask=(m.cp[5]&0x1ffe000)|8191;
    mappings[m.cp[0]&31]=(struct Mapping){m.cp[10]&~mask,mask,{m.cp[2],m.cp[3]}};
}
W mapped_addr(W a){
    for(unsigned i=0;i<32;i++){
        struct Mapping t=mappings[i];
        if(!t.mask||(a&~t.mask)!=t.base)continue;
        W page=(t.mask+1)>>1,lo=t.lo[!!(a&page)];
        if(lo&2)return ((lo<<6)&0x1fffffff&~(page-1))|(a&(page-1));
    }
    return a&0x1fffffff;
}
DirtyBuf dirty_buf __attribute__((aligned(256)));
int jit_code_dirty;
W changed_n,changed_overflow;
uint16_t changed_pages[RAM/PAGE];
/* Value 1 means written since the last SP task. Value 2 stays invalid
 * for native code but is already in the graphics snapshot. */
struct Snapshot {
    B data[RAM] __attribute__((aligned(64)));
    U version[RAM/TRACK_BYTES];
    B stale[RAM/PAGE];
    enum Gbi gbi;
};
static struct Snapshot slots[2];
static unsigned slot,dual;
static int oot_hfr_snap;
void snapshot_set_oot_hfr(int on){oot_hfr_snap=on!=0;}
static U epoch;
B *scene=slots[0].data;
U scene_epoch,*scene_version=slots[0].version;
void present_snapshot(void){
    scene=slots[slot].data;
    scene_version=slots[slot].version;
    scene_epoch=epoch;
    scene_gbi=slots[slot].gbi;
}
void reset_snapshot(void){
    ++epoch;slot=0;
    for(unsigned k=0;k<=dual;k++){
        memcpy(slots[k].data,m.ram,RAM);
        memset(slots[k].stale,0,sizeof slots[k].stale);
        for(unsigned i=0;i<RAM/TRACK_BYTES;i++)slots[k].version[i]=epoch;
    }
    present_snapshot();
}
void snapshot_mode(int enabled){
    dual=!!enabled;
    reset_snapshot();
}
/* The CPU owns the inactive image. Track the union of pages changed
 * since each image was last used, independently of JIT_VALID. */
#ifndef __ARM_NEON
static inline U load_u64(const B *p){U v;memcpy(&v,p,8);return v;}
#endif
static inline int any_dirty16(const B *a,const B *b){
#ifdef __ARM_NEON
    uint8x16_t v=vandq_u8(vorrq_u8(vld1q_u8(a),vld1q_u8(b)),vdupq_n_u8(1));
    uint64x2_t p=vreinterpretq_u64_u8(v);
    return (vgetq_lane_u64(p,0)|vgetq_lane_u64(p,1))!=0;
#else
    return ((load_u64(a)|load_u64(b)|load_u64(a+8)|load_u64(b+8))&0x0101010101010101ULL)!=0;
#endif
}
W capture_snapshot(int alternate){
    slot^=dual&&alternate;
    struct Snapshot *s=&slots[slot];
    s->gbi=task_gbi();
    W copied=0;
    ++epoch;
    for(W i=0;i<RAM/PAGE;){
        if(oot_hfr_snap){
            /* Static CPU-only BSS/code/HFR-buffer regions never read by RDP in OoT-HFR. */
            if(i<0x100000/PAGE){i=0x100000/PAGE;continue;}
            if(i>=0x130000/PAGE&&i<0x160000/PAGE){i=0x160000/PAGE;continue;}
            if(i>=0x400000/PAGE&&i<0x440000/PAGE){i=0x440000/PAGE;continue;}
        }
        if(!(i&15)&&!any_dirty16(dirty+i,s->stale+i)){i+=16;continue;}
        if(!((dirty[i]|s->stale[i])&1)){i++;continue;}
        W first=i;
        do {
            if(dirty[i]&1){
                if(dual)slots[slot^1].stale[i]=1;
                dirty[i]=(dirty[i]&JIT_VALID)|2;
            }
            s->stale[i++]=0;
        }while(i<RAM/PAGE&&((dirty[i]|s->stale[i])&1));
        W n=(i-first)*PAGE;
        memcpy(s->data+first*PAGE,m.ram+first*PAGE,n);
        for(W j=first*PAGE/TRACK_BYTES;j<=(i*PAGE-1)/TRACK_BYTES;j++)
            s->version[j]=epoch;
        copied+=n;
    }
    return copied;
}
W snapshot(void){
    W bytes=capture_snapshot(0);
    present_snapshot();
    return bytes;
}
B rom[ROM_CAPACITY];
unsigned limit;
#define MI m.io[3]
#define SP m.io[0]
static void irq(W bits){MI[2]|=bits;reschedule();}
static void ack(W bits){MI[2]&=~bits;reschedule();}
static W modify(W x,W cmd,int bits){
    for(int i=0;i<bits;i++,cmd>>=2){
        if((cmd&3)==1)x&=~(1u<<i);
        if((cmd&3)==2)x|=1u<<i;
    }
    return x;
}
static void joybus(void){
    int channel=0;
    for(int pos=0;pos<63;){
        B *p=m.pif+pos;
        if(*p==254)break;
        if(*p==255){pos++;continue;}
        if(!*p||*p==253){pos++;channel++;continue;}
        if(pos>60)break;
        int tx=p[0]&63,rx=p[1]&63;
        pos+=2+tx+rx;
        if(pos>63||!tx)break;
        B *out=p+2+tx;
        if(channel==0&&p[2]==1&&rx>=4){
            pollpad();
            out[0]=m.buttons>>8;out[1]=m.buttons;out[2]=m.stick_x;out[3]=m.stick_y;
        }else if(channel==0&&(p[2]==0||p[2]==255)&&rx>=3){
            out[0]=5;out[1]=0;out[2]=0;
        }else p[1]|=128;
        channel++;
    }
    m.pif[63]=0;
}
static void run_task(void){
#ifdef NEAD
    nead_sync();
#endif
    W type=word(m.sp+0xfc0),data=word(m.sp+0xff0)&0xffffff,size=word(m.sp+0xff4);
    if(m.trace||(!m.draws&&type==1))
        fprintf(stderr,"task vi=%u type=%u data=%x bytes=%u ucode=%x\n",m.vi,type,data,size,word(m.sp+0xfd0));
    if(type==1){
        if(data>=RAM)die(m.pc,data,"display list");
        frame(data);m.draws++;m.dp_at=m.count+6000;
    }else if(type==2){
#ifdef FRAME_PROFILE
        U then=trace_cpu();
#endif
        int rc=audio_list(data,size);
        const char *abi=rc<0?"unsupported":"ABI1";
#ifdef NEAD
        W u=word(m.sp+0xfd8)&0xffffff;
        if(rc<0&&u<=RAM-52&&word(m.sp+0xfdc)>=52&&word(m.ram+u)==1&&
           word(m.ram+u+48)!=0xf0000f00){
            W kind=word(m.ram+u+16);
            if(kind==0x11181350||kind==0x1f681230||kind==0x1f801250){
                extern int nead(W);
                abi=kind==0x11181350?"NEAD-MK":kind==0x1f681230?"NEAD-OOT":"NEAD-MM";
                int ok_bounds=size<=65536&&!(size&7)&&data<=RAM-size&&!(data&3);
                if(ok_bounds&&nead_async_active()){
                    rc=nead_async_start(kind);
                    if(!m.audios)fprintf(stderr,"RSP audio %s (async core0)\n",abi);
                    m.audios++;
                    /* Realistic RSP audio latency lets Core 3 run MIPS while Core 0 mixes. */
                    m.sp_at=m.count+180000;reschedule();
                    return;
                }
                rc=ok_bounds&&nead(kind);
            }
        }
#endif
#ifdef FRAME_PROFILE
        trace_audio(then,rc);
#endif
        if(!m.audios)fprintf(stderr,"RSP audio %s\n",abi);
        if(!rc){
            if(getenv("N64_AUDIO_CHECK"))die(m.pc,data,"audio invalid command");
            if(m.audios%120==0)fprintf(stderr,"audio incomplete vi=%u\n",m.vi);
        }
        m.audios++;
    }
    else if(type==4){
        // Empty startup tasks only signal completion. Check the actual
        // microcode before interpreting any task descriptor as JPEG.
        if(data||size){
            W code=word(m.sp+0xfd0)&0xffffff,sum=0;
            if(code<=RAM-1984)for(W i=0;i<1984;i++)sum+=m.ram[code+i];
            if(sum!=0x2caa6||!photo(data,size))die(m.pc,type,"SP image task");
        }
    }else die(m.pc,type,"SP task");
    m.sp_at=m.count+2000;reschedule();
}
W readio(W a){
#ifdef NEAD
    if(a>=0x4000000&&a<=0x4001ffc)nead_sync();
#endif
    if(a>=0x10000000&&a<0x10000000+ROM_CAPACITY){
        W off=a-0x10000000;
        return off+4<=rom_size?word(rom+off):0;
    }
    if(a>=0x1fc007c0&&a<=0x1fc007fc)return word(m.pif+(a&63));
    if(a>=0x4000000&&a<=0x4001ffc)return word(m.sp+(a&8191));
    if(a==0x4080000)return m.sp_pc;
    if(a>=0x4000000&&a<0x4900000){
        W i=(a>>20)&15,j=(a>>2)&31;
        if(a==0x404001c){W v=SP[7];SP[7]=1;return v;}
        if(a==0x4400010)return 524-((m.vi_at-m.count)*524u/VI_PERIOD);
        if(a==0x4500004)return m.ai_at&&!due(m.ai_at)?(W)((U)(m.ai_at-m.count)*128160/46875000)&~7u:0;
        if(a==0x4800018)return (MI[2]&2)?4096:0;
        return m.io[i][j];
    }
    if(m.trace)fprintf(stderr,"unmapped read %x pc %x\n",a,m.pc);
    return 0;
}
void writeio(W a,W val){
#ifdef NEAD
    if((a>=0x4000000&&a<=0x4001ffc)||a==0x4040008||a==0x404000c||a==0x4040010||a==0x4500004)nead_sync();
#endif
    if(a>=0x1fc007c0&&a<=0x1fc007fc){put(m.pif+(a&63),val);return;}
    if(a>=0x4000000&&a<=0x4001ffc){put(m.sp+(a&8191),val);return;}
    if(a==0x4080000){m.sp_pc=val;return;}
    if(a<0x4000000||a>=0x4900000){
        if(m.trace)fprintf(stderr,"unmapped write %x=%x pc %x\n",a,val,m.pc);
        return;
    }
    W *r=m.io[(a>>20)&15],j=(a>>2)&31;
    switch(a){
    case 0x4040008:case 0x404000c:{
        W from=SP[1]&0x7ffff8,to=SP[0]&0x1ff8,n=(val&4088)+8;
        if(from+n>RAM||to+n>8192||((val>>12)&255))die(m.pc,val,"SP DMA");
        if(a==0x4040008)memcpy(m.sp+to,m.ram+from,n);
        else {changed(from,n);memcpy(m.ram+from,m.sp+to,n);}
        SP[0]+=n;SP[1]+=n;return;
    }
    case 0x4040010:
        if(val&1)SP[4]&=~1u;
        if(val&2)SP[4]|=1;
        if(val&4)SP[4]&=~2u;
        if(val&8)ack(1);
        if(val&16)irq(1);
        SP[4]=(SP[4]&31)|(modify(SP[4]>>5,val>>5,10)<<5);
        if((val&1)&&!(SP[4]&1))run_task();
        return;
    case 0x404001c:SP[7]=0;return;
    case 0x410000c:r[j]=modify(r[j],val,3);return;
    case 0x4300000:if(val&2048)ack(32);return;
    case 0x430000c:MI[3]=modify(MI[3],val,6);reschedule();return;
    case 0x4400004:m.vi_addr=val&0xffffff;break;
    case 0x4400010:ack(8);return;
    case 0x4500004:
        if(val&0x3fff8){
#ifdef CHECK_PCM
            W start=r[0]&0x7ffff8,n=val&0x3fff8;
            if(n>RAM-start||fwrite(m.ram+start,1,n,stdout)!=n)die(m.pc,val,"PCM");
#endif
#ifdef CORE
            extern void pcm(W addr,W length);
            pcm(r[0]&0x7ffff8,val&0x3fff8);
#endif
            if(m.ai_at)r[3]|=0x80000000;
            else m.ai_at=m.count+(W)((U)(val&0x3fff8)*46875000/128160);
            r[3]|=0x40000000;reschedule();
        }break;
    case 0x450000c:ack(4);return;
    case 0x4600008:case 0x460000c:{
        W bus=r[1]&0x1fffffff,dst=r[0]&0xffffff,n=(val&0xffffff)+1;
        if(dst>=RAM||n>RAM-dst)die(m.pc,dst,"PI RAM");
        W off=bus-0x08000000;
        if(off<sizeof sram&&n<=sizeof sram-off){
            if(j==2)memcpy(sram+off,m.ram+dst,n);
            else {changed(dst,n);memcpy(m.ram+dst,sram+off,n);}
        }else{
            W src=bus-0x10000000;
            if(j==2||src>=rom_size||n>rom_size-src)die(m.pc,bus,"PI DMA");
            changed(dst,n);memcpy(m.ram+dst,rom+src,n);
        }
        r[4]|=1;m.pi_at=m.count+500+n;reschedule();break;
    }
    case 0x4600010:if(val&2)ack(16);return;
    case 0x4800004:case 0x4800010:{
        W ram=r[0]&0x7ffff8;
        if(ram+64>RAM)die(m.pc,ram,"SI DMA");
        if(j==4)memcpy(m.pif,m.ram+ram,64);
        else {joybus();changed(ram,64);memcpy(m.ram+ram,m.pif,64);}
        m.si_at=m.count+1500;reschedule();break;
    }
    case 0x4800018:ack(2);return;
    }
    r[j]=val;
}
static void schedule(W t){if(t&&(I)(t-m.event)<0)m.event=t;}
void tick(void){
    if(due(m.vi_at)){
        m.vi_at+=VI_PERIOD;m.vi++;irq(8);
        if(m.trace||m.vi%120==0
#ifndef CORE
            ||m.vi==limit
#endif
          )
            fprintf(stderr,"vi=%u gfx=%u audio=%u origin=%x pc=%08x ra=%08x status=%08x mi=%x/%x\n",
                    m.vi,m.draws,m.audios,m.vi_addr,m.pc,(W)m.r[31],m.cp[12],MI[2],MI[3]);
    }
    if(m.pi_at&&due(m.pi_at)){m.pi_at=0;m.io[6][4]&=~1u;irq(16);}
    if(m.si_at&&due(m.si_at)){m.si_at=0;irq(2);}
    if(m.sp_at&&due(m.sp_at)){
#ifdef NEAD
        if(!nead_sync()){
            if(getenv("N64_AUDIO_CHECK"))die(m.pc,0,"audio invalid command");
            if(m.audios%120==0)fprintf(stderr,"audio incomplete vi=%u\n",m.vi);
        }
#endif
        m.sp_at=0;SP[4]|=0x203;if(SP[4]&64)irq(1);
    }
    if(m.dp_at&&due(m.dp_at)){m.dp_at=0;irq(32);}
    if(m.ai_at&&due(m.ai_at)){
        W *r=m.io[5];
        m.ai_at=(r[3]>>31)?m.count+(W)((U)(r[1]&0x3fff8)*46875000/128160):0;
        r[3]=m.ai_at?0x40000000:0;irq(4);
    }
    m.event=m.vi_at;
    schedule(m.sp_at);schedule(m.dp_at);schedule(m.si_at);schedule(m.ai_at);schedule(m.pi_at);
    W delta=m.cp[11]-(m.count+m.cp[9]);
    if(m.cp[11]&&!(m.cp[13]&0x8000)){
        if(m.count+m.cp[9]-m.cp[11] < m.count-m.checked_count)m.cp[13]|=0x8000;
        else if(delta && delta<m.event-m.count)m.event=m.count+delta;
    }
    m.checked_count=m.count;
    m.cp[13]=(m.cp[13]&~1024u)|((MI[2]&MI[3])?1024:0);
    if((m.cp[12]&7)==1&&(m.cp[12]&m.cp[13]&0xff00)){
        m.cp[13]&=0xff00;m.cp[14]=m.pc;m.cp[12]|=2;m.pc=BASE+0x180;
    }
}
