#include "cpu.h"
#include "cartridge.h"
#include "rompatch.h"
#if defined(AOT) || defined(NATIVE_JIT)
#include "stream-loops.h"
#endif
#ifdef NATIVE_JIT
#include "armjit.h"
#include <unistd.h>
#include "plan.h"
void release_code(void){plan_finish();jit_stop();}
#endif
void jit_live_stats(W *blocks,W *invalidated,U *traps,U *native_ops,U *interp_ops,int *jit_on){
#ifdef NATIVE_JIT
    *blocks=jit.compiled;*invalidated=jit.invalidated;*traps=jit.fault_traps;
    *native_ops=jit.translated;*interp_ops=jit.slow;*jit_on=(jit.code!=NULL);
#else
    *blocks=*invalidated=0;*traps=*native_ops=*interp_ops=0;*jit_on=0;
#endif
}
static W recent[32],ri;
static W mips_base;
#ifdef PROFILE
static W hits[RAM/4],entry[RAM/4];
static B *profile_image;
#endif
#ifdef AOT
static int code_matches(W addr,W size,W base,W source){
    W offset=source-base;
    for(W i=addr/PAGE;i<=(addr+size-1)/PAGE;i++){
        if(dirty[i]!=2)continue;
        W page=i*PAGE;
        if(!memcmp(m.ram+page,rom+(page+offset),PAGE))dirty[i]=0;
    }
    return !memcmp(m.ram+addr,rom+(addr+offset),size);
}
#include "blocks.h"
#include "mario.h"
#include "kart.h"
#include "mario_overlay.h"
#include "mario_intro.h"
_Static_assert((W)mario_intro_end<=mario_overlay_base||(W)mario_overlay_end<=mario_intro_base,
               "overlapping regions require separate page validation");
#include "kart_overlay.h"
#ifdef SNAPSHOT_AOT
#include "snapshots.h"
static int (*snapshot_run)(W);
static void select_snapshot(void){
    snapshot_run=NULL;
    if(cart!=OTHER||getenv("N64_FORCE_JIT")||getenv("N64_AOT_DIR")||
       getenv("N64_INTERPRET")||!getenv("N64_SNAPSHOT_AOT"))return;
    for(W i=0;i<sizeof snapshots/sizeof snapshots[0];i++){
        if(strcmp(snapshots[i].hash,rom_hash))continue;
        snapshot_run=snapshots[i].run;
        memset(dirty,2,sizeof dirty);
        fprintf(stderr,"Snapshot AOT %.12s\n",rom_hash);
        break;
    }
}
#endif
#endif
void die(W pc,W op,const char *why){
#ifdef NATIVE_JIT
    jit_sync_s32();
#endif
    fprintf(stderr,"stop %s vi=%u pc=%08x op=%08x\n",why,m.vi,pc,op);
    for(int i=0;i<32;i++)fprintf(stderr,"%08x%c",recent[(ri+i)&31],i%8==7?'\n':' ');
    for(int i=0;i<32;i++)fprintf(stderr,"r%d=%08x%c",i,(W)m.r[i],i%4==3?'\n':' ');
    exit(2);
}
#ifndef CORE
static int idle;
static int new_file;
static W run_from;
void pollpad(void){
    if(idle)return;
    W i=m.vi;
    if(new_file&&i>=455){
        if(run_from&&i>=run_from){
            m.buttons=0;m.stick_y=65;return;
        }
        m.buttons=(i>=795&&i<802)?0x1000:(i%50>=30&&i%50<36?0x8000:0);
        return;
    }
    if(cart==MARIO||cart==KART){
        int sm=cart==MARIO;
        int start=sm?(i>=145&&i<1000&&i%48<16):(i>=145&&i<430&&i%36<16);
        int a=sm?((i>=280&&i<1500&&i%48>=24&&i%48<40)||(i>=1500&&i%72<14)):
                 (i>=1680||(i>=220&&i<1680&&i%36<15));
        m.buttons=(start?0x1000:0)|(a?0x8000:0);
        m.stick_y=sm&&i>=2450&&i%180<95?53:0;
        m.stick_x=sm?(m.stick_y&&i%180>=62?31:0):(i>=1760&&i%190>=130?-43:0);
        return;
    }
    m.buttons=(i>=60&&i<1900&&i%60<5?0x1000:0)|(i>=420&&i%60>=30&&i%60<36?0x8000:0);
    m.stick_x=i>=2800?58:0;
}
static unsigned capture;
void frame(W task){
#ifdef CHECK_LISTS
    extern void check_list(W task);
    check_list(task);
#endif
    if(getenv("CHECK_SNAPSHOT")){
        snapshot();
        if(memcmp(m.ram,scene,RAM))die(m.pc,task,"scene mismatch");
    }
    if(capture&&m.vi>=capture){
        FILE *f=fopen("frame.bin","wb");
        if(!f||fwrite(m.ram,1,RAM,f)!=RAM)die(m.pc,0,"frame dump");
        fclose(f);fprintf(stderr,"FRAME vi=%u task=%x\n",m.vi,task);capture=0;
    }
}
#endif
int boot(const char *file){
    FILE *f=fopen(file,"rb");
    if(!f)return 1;
    rom_size=fread(rom,1,sizeof rom,f);
    int bad=fgetc(f)!=EOF||ferror(f);
    fclose(f);
    if(bad||rom_size<=0x1000||(rom_size&3))return 1;
    W magic=word(rom);
    if(magic==0x40123780)for(W i=0;i<rom_size;i+=4)put(rom+i,__builtin_bswap32(word(rom+i)));
    if(magic==0x37804012)for(W i=0;i<rom_size;i+=2){B b=rom[i];rom[i]=rom[i+1];rom[i+1]=b;}
    if(word(rom)!=0x80371240)return 1;
    cart=orig_cart=identify();
    B src_sha[32];
    for(int i=0;i<32;i++){
        unsigned v=0;
        sscanf(rom_hash+i*2,"%2x",&v);
        src_sha[i]=(B)v;
    }
    int patch_res=apply_rom_patches(src_sha);
    if(patch_res<0)return 1;
    if(patch_res>0)cart=OTHER;
    W entry=word(rom+8);
    if(entry<BASE+0x400||entry>BASE+RAM-0x100000||(entry&3))return 1;
    fprintf(stderr,"ROM %.20s bytes=%u entry=%08x cart=%d\n",rom+32,rom_size,entry,cart);
    n64_reset_state();
    memset(sram,0,sizeof sram);
    tlb_reset();
    m.trace=getenv("FORCE_TRACE")!=NULL;
    W payload=rom_size-4096;
    memcpy(m.ram+(entry-BASE),rom+4096,payload<0x100000?payload:0x100000);
    reset_snapshot();
    memset(dirty,0,sizeof dirty);
#ifdef AOT
    /* A region populated by PI starts invalid, even before its first DMA. */
    if(cart==MARIO){init_mario_overlay();init_mario_intro();}
    if(cart==KART)init_kart_overlay();
#ifdef SNAPSHOT_AOT
    select_snapshot();
#endif
#endif
    W rdram_size=(rom_expansion_pak||getenv("N64_EXPANSION_PAK")||!memcmp(rom+0x3b,"NZS",3))?0x800000:0x400000;
    int is_oot_hfr=strstr(rom_patch_name,"OoT-HFR")!=NULL;
#ifdef CORE
    snapshot_set_oot_hfr(is_oot_hfr&&!getenv("N64_FULL_SNAPSHOT"));
#endif
    const char *hfr_env=getenv("N64_HFR_MODE");
    if((hfr_env&&hfr_env[0])||(is_oot_hfr&&memcmp(sram+0x10,"HFRS",4))){
        W mv=(hfr_env&&hfr_env[0])?(W)atoi(hfr_env):3u;
        if(mv<=3){
            memcpy(sram+0x10,"HFRS",4);
            put(sram+0x14,mv);put(sram+0x18,0);put(sram+0x1c,0);
        }
    }
    ww(0x300,1);ww(0x308,0xb0000000);ww(0x318,rdram_size);ww(0x3f0,rdram_size);
    mips_base=m.pc=word(rom+8);
    m.cp[12]=0x34000000;m.cp[15]=0xb22;
    m.io[3][1]=0x02020102;m.io[0][4]=1;
    m.vi_at=m.event=VI_PERIOD;
#ifdef NATIVE_JIT
#ifdef SNAPSHOT_AOT
    if(snapshot_run){jit_stop();use_decoder=0;return 0;}
#endif
    jit_start();
    plan_begin();
    if(jit.code)fprintf(stderr,"ARMv7 JIT enabled, links=%s\n",jit.unlinked?"off":"on");
    else
#endif
    if(cart==OTHER)fprintf(stderr,"Unprofiled cartridge, interpreter only\n");
    return 0;
}
void advance(void){
#ifdef PROFILE
    int start=1;
#endif
    while(m.vi<limit){
        if(!m.delay&&due(m.event)){
#if defined(NATIVE_JIT) && defined(CORE)
            W before=m.vi;
#endif
            tick();
#if defined(NATIVE_JIT) && defined(CORE)
            if(jit.code&&before!=m.vi&&m.vi%60==0)jit_report();
#endif
            continue;
        }
        W pc=m.pc;
#if defined(AOT) || defined(NATIVE_JIT)
#ifdef NATIVE_JIT
        if(!use_decoder)
#endif
        if(!m.delay&&pc-BASE<=RAM-4){
            W head=word(m.ram+(pc-BASE));
            if(stream_candidate(head)&&stream_loop(pc,head))continue;
        }
#endif
#ifdef NATIVE_JIT
        if(use_decoder){
            if(!m.delay&&jit_run_inner(pc))continue;
            jit.slow++;
        }
#ifdef AOT
        else
#endif
#endif
#ifdef AOT
        if(cart==FORCE){
            if(!m.delay&&pc>=BASE+0x400&&pc<BASE+0x100400&&run_native(pc))continue;
        }else if(!m.delay&&!(pc&3)){
#ifdef SNAPSHOT_AOT
            if(snapshot_run&&snapshot_run(pc))continue;
#endif
            if(cart==MARIO&&(run_mario(pc)||run_mario_overlay(pc)||run_mario_intro(pc)))continue;
            if(cart==KART&&(run_kart(pc)||run_kart_overlay(pc)))continue;
        }
#endif
        W op=rw(pc);
#ifdef NATIVE_JIT
        if(use_decoder)jit_decoder_inputs(op);
#endif
#ifdef PROFILE
        if(pc>=BASE&&pc<BASE+RAM&&
           (profile_image ? op==word(profile_image+(pc-BASE)) :
            (pc<mips_base||pc>=mips_base+0x100000||op==word(rom+(pc-mips_base)+0x1000)))){
            W ix=(pc-BASE)/4;
            hits[ix]++;
            if(start)entry[ix]++;
        }
        start=m.delay!=0;
#endif
        if(m.trace&&(pc==0x80096d40||pc==0x80096c10||pc==0x80096eb0||pc==0x80097000||pc==0x800952a0||pc==0x80095270))
            fprintf(stderr,"OS %x ra=%x args %x %x %x %x\n",pc,(W)m.r[31],(W)m.r[4],(W)m.r[5],(W)m.r[6],(W)m.r[7]);
        if((pc&0x1fffffff)>=RAM||(pc&3))die(pc,op,"pc");
        recent[ri++&31]=pc;
        m.pc=m.delay?m.delay:pc+4;m.delay=0;m.count++;
        step(pc,op);
        if(m.delay==pc&&!rw(pc+4))skip_wait();
        else if(cart==OTHER&&(op>>26)==2&&m.pc==pc+4)jump_pair(pc);
        if(cart==FORCE&&pc==0x80024e9c&&m.delay==pc-4&&op==0x1040fffe)skip_wait();
    }
#ifdef NATIVE_JIT
    jit_sync_s32();
#endif
}
#ifndef CORE
int main(int argc,char **argv){
    if(argc<3||boot(argv[1]))return 1;
    limit=atoi(argv[2]);
    capture=argc>=4?atoi(argv[3]):0;
    idle=argc>=5&&!strcmp(argv[4],"idle");
    new_file=argc>=5&&!strcmp(argv[4],"new-file");
    if(new_file&&argc>=6)run_from=atoi(argv[5]);
#ifdef PROFILE
    /* A snapshot can contain relocated or decompressed code even inside
     * the initial 1 MiB mapping. Count only the opcodes we will emit. */
    const char *image=getenv("N64_PROFILE_IMAGE");
    if(image){
        FILE *input=fopen(image,"rb");
        profile_image=malloc(RAM);
        if(!input||!profile_image||fread(profile_image,1,RAM,input)!=RAM||
           fgetc(input)!=EOF||ferror(input)||fclose(input))return 2;
    }
#endif
    advance();
#ifdef NATIVE_JIT
    jit_report();
    if(getenv("N64_REQUIRE_JIT")&&(!(jit.compiled||restored)||!jit.translated))return 3;
    if(getenv("N64_REQUIRE_LINKS")&&(!jit.edges||!jit.forwarded))return 4;
    release_code();
#endif
#ifdef PROFILE
    FILE *stats=fopen("hits","w");
    for(unsigned i=0;i<sizeof hits/4;i++)if(hits[i])fprintf(stats,"%x %u %u\n",i*4,hits[i],entry[i]);
    fclose(stats);
#endif
    W sum=0;
    for(W i=0;i<RAM;i+=4)sum=sum*31+word(m.ram+i);
    printf("RAM=%08x pc=%08x\n",sum,m.pc);
    printf("DONE vi=%u gfx=%u audio=%u\n",m.vi,m.draws,m.audios);
    return 0;
}
#endif
