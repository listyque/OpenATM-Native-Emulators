#pragma once
#include <dirent.h>
#include "cartridge.h"
#ifdef CORE
#include <dlfcn.h>
#endif

static int rom_patch_enabled=1;
static int rom_patched,rom_expansion_pak;
static char rom_patch_name[128];

void n64_set_fps_patch(int on){rom_patch_enabled=on!=0;}
int n64_rom_patched(void){return rom_patched;}
int n64_expansion_pak(void){return rom_expansion_pak;}

static W le32(const B *p){
    return (W)p[0]|((W)p[1]<<8)|((W)p[2]<<16)|((W)p[3]<<24);
}

static int apply_n64p(const char *path,const char *name,const B src_sha[32]){
    FILE *f=fopen(path,"rb");
    if(!f)return 0;
    B hdr[88];
    if(fread(hdr,1,sizeof hdr,f)!=sizeof hdr||memcmp(hdr,"N64P",4)){fclose(f);return 0;}
    W ver=le32(hdr+4),flags=le32(hdr+8),src_sz=le32(hdr+12),dst_sz=le32(hdr+16);
    W runs=le32(hdr+84);
    if(ver!=1||src_sz!=rom_size||dst_sz<src_sz||dst_sz>ROM_CAPACITY||
       memcmp(hdr+20,src_sha,32)){fclose(f);return 0;}
    W orig_size=rom_size;
    /* Validate full file before mutating the ROM image. */
    long body=ftell(f);
    for(W i=0;i<runs;i++){
        B rhdr[8];
        if(fread(rhdr,1,8,f)!=8){fclose(f);return 0;}
        W off=le32(rhdr),len=le32(rhdr+4);
        if(len>dst_sz||off>dst_sz-len||fseek(f,(long)len,SEEK_CUR)){fclose(f);return 0;}
    }
    if(fgetc(f)!=EOF||ferror(f)||fseek(f,body,SEEK_SET)){fclose(f);return 0;}
    if(dst_sz>rom_size)memset(rom+rom_size,0,dst_sz-rom_size);
    for(W i=0;i<runs;i++){
        B rhdr[8];
        if(fread(rhdr,1,8,f)!=8){rom_size=orig_size;fclose(f);return -1;}
        W off=le32(rhdr),len=le32(rhdr+4);
        if(fread(rom+off,1,len,f)!=len){rom_size=orig_size;fclose(f);return -1;}
    }
    fclose(f);
    rom_size=dst_sz;
    B dst_sha[32];
    rom_sha256(dst_sha);
    if(memcmp(dst_sha,hdr+52,32)){
        fprintf(stderr,"ROMPATCH verify failed %s\n",name);
        return -1;
    }
    for(int i=0;i<32;i++)snprintf(rom_hash+i*2,3,"%02x",dst_sha[i]);
    rom_patched=1;
    rom_expansion_pak=(flags&1)!=0;
    snprintf(rom_patch_name,sizeof rom_patch_name,"%s",name);
    fprintf(stderr,"ROMPATCH applied=%s bytes=%u->%u expansion_pak=%d runs=%u\n",
            name,orig_size,rom_size,rom_expansion_pak,runs);
    return 1;
}

static W crc32_buf(const B *p,size_t n){
    static W tab[256];
    if(!tab[1])for(W i=0;i<256;i++){
        W c=i;
        for(int k=0;k<8;k++)c=(c>>1)^((c&1)?0xedb88320u:0u);
        tab[i]=c;
    }
    W c=0xffffffffu;
    for(size_t i=0;i<n;i++)c=tab[(c^p[i])&255u]^(c>>8);
    return ~c;
}

static int bps_vli(const B *buf,size_t end,size_t *pos,uint64_t *out){
    uint64_t d=0,sh=1;
    for(int i=0;i<10;i++){
        if(*pos>=end)return 0;
        B x=buf[(*pos)++];
        d+=(uint64_t)(x&0x7fu)*sh;
        if(x&0x80u){*out=d;return 1;}
        sh<<=7;
        d+=sh;
    }
    return 0;
}

static int apply_bps(const char *path,const char *name,W src_crc){
    FILE *f=fopen(path,"rb");
    if(!f)return 0;
    if(fseek(f,0,SEEK_END)){fclose(f);return 0;}
    long sz=ftell(f);
    if(sz<16||sz>16*1024*1024||fseek(f,0,SEEK_SET)){fclose(f);return 0;}
    size_t len=(size_t)sz;
    B *buf=malloc(len);
    if(!buf||fread(buf,1,len,f)!=len){free(buf);fclose(f);return 0;}
    fclose(f);
    if(memcmp(buf,"BPS1",4)||le32(buf+len-12)!=src_crc){free(buf);return 0;}
    W dst_crc=le32(buf+len-8),patch_crc=le32(buf+len-4);
    if(crc32_buf(buf,len-4)!=patch_crc){
        fprintf(stderr,"ROMPATCH bad bps crc %s\n",name);
        free(buf);return -1;
    }
    size_t end=len-12,pos=4;
    uint64_t ssz=0,dsz=0,msz=0;
    if(!bps_vli(buf,end,&pos,&ssz)||!bps_vli(buf,end,&pos,&dsz)||!bps_vli(buf,end,&pos,&msz)||
       ssz!=rom_size||dsz<4||dsz>ROM_CAPACITY||(dsz&3)||msz>end-pos){
        free(buf);return 0;
    }
    pos+=(size_t)msz;
    B *dst=malloc((size_t)dsz);
    if(!dst){free(buf);return -1;}
    size_t out_off=0;
    int64_t srel=0,drel=0;
    while(pos<end){
        uint64_t cmd=0;
        if(!bps_vli(buf,end,&pos,&cmd)){free(dst);free(buf);return -1;}
        uint64_t act=cmd&3,n=(cmd>>2)+1;
        if(n>dsz-out_off){free(dst);free(buf);return -1;}
        if(act==0){
            if(n>ssz-out_off){free(dst);free(buf);return -1;}
            memcpy(dst+out_off,rom+out_off,(size_t)n);
            out_off+=(size_t)n;
        }else if(act==1){
            if(n>end-pos){free(dst);free(buf);return -1;}
            memcpy(dst+out_off,buf+pos,(size_t)n);
            pos+=(size_t)n;out_off+=(size_t)n;
        }else if(act==2){
            uint64_t d=0;
            if(!bps_vli(buf,end,&pos,&d)){free(dst);free(buf);return -1;}
            int64_t delta=(int64_t)(d>>1);
            srel+=(d&1)?-delta:delta;
            if(srel<0||(uint64_t)srel>ssz||n>ssz-(uint64_t)srel){free(dst);free(buf);return -1;}
            memcpy(dst+out_off,rom+srel,(size_t)n);
            srel+=(int64_t)n;out_off+=(size_t)n;
        }else{
            uint64_t d=0;
            if(!bps_vli(buf,end,&pos,&d)){free(dst);free(buf);return -1;}
            int64_t delta=(int64_t)(d>>1);
            drel+=(d&1)?-delta:delta;
            if(drel<0||(uint64_t)drel>=out_off){free(dst);free(buf);return -1;}
            for(uint64_t i=0;i<n;i++)dst[out_off++]=dst[drel++];
        }
    }
    free(buf);
    if(out_off!=(size_t)dsz||crc32_buf(dst,(size_t)dsz)!=dst_crc){
        fprintf(stderr,"ROMPATCH bps target verify failed %s\n",name);
        free(dst);return -1;
    }
    W orig_size=rom_size;
    memcpy(rom,dst,(size_t)dsz);
    free(dst);
    rom_size=(W)dsz;
    B dst_sha[32];
    rom_sha256(dst_sha);
    for(int i=0;i<32;i++)snprintf(rom_hash+i*2,3,"%02x",dst_sha[i]);
    rom_patched=1;
    rom_expansion_pak=(dst_crc==0x4a04b357u);
    snprintf(rom_patch_name,sizeof rom_patch_name,"%s",name);
    fprintf(stderr,"ROMPATCH applied=%s bytes=%u->%u expansion_pak=%d\n",
            name,orig_size,rom_size,rom_expansion_pak);
    return 1;
}

static void find_patch_dir(char *out,size_t cap){
    const char *env=getenv("OPENATM_N64_PATCH_DIR");
    if(env&&env[0]){snprintf(out,cap,"%s",env);return;}
#ifdef CORE
    Dl_info info;
    if(dladdr((const void*)&find_patch_dir,&info)&&info.dli_fname){
        const char *slash=strrchr(info.dli_fname,'/');
        if(slash){
            size_t len=(size_t)(slash-info.dli_fname);
            if(len+9<cap){
                memcpy(out,info.dli_fname,len);
                strcpy(out+len,"/patches");
                return;
            }
        }
    }
#endif
    snprintf(out,cap,"patches");
}

static int apply_rom_patches(const B src_sha[32]){
    rom_patched=0;
    rom_expansion_pak=0;
    rom_patch_name[0]=0;
    int enabled=rom_patch_enabled;
    const char *env=getenv("N64_FPS_PATCH");
    if(env&&env[0])enabled=strcmp(env,"0")!=0;
    if(!enabled)return 0;
    char dirpath[1024];
    find_patch_dir(dirpath,sizeof dirpath);
    DIR *dir=opendir(dirpath);
    if(!dir)return 0;
    struct dirent *ent;
    int res=0,have_crc=0;
    W src_crc=0;
    while((ent=readdir(dir))!=NULL){
        size_t n=strlen(ent->d_name);
        int is_n64p=(n>5&&!strcmp(ent->d_name+n-5,".n64p"));
        int is_bps=(n>4&&!strcmp(ent->d_name+n-4,".bps"));
        if(!is_n64p&&!is_bps)continue;
        char full[1280];
        int w=snprintf(full,sizeof full,"%s/%s",dirpath,ent->d_name);
        if(w<0||(size_t)w>=sizeof full)continue;
        if(is_n64p)res=apply_n64p(full,ent->d_name,src_sha);
        else{
            if(!have_crc){src_crc=crc32_buf(rom,rom_size);have_crc=1;}
            res=apply_bps(full,ent->d_name,src_crc);
        }
        if(res)break;
    }
    closedir(dir);
    return res;
}
