/* Minimal DuckStation-compatible GameShark patch loader/applier (EndFrame). */
#include <ctype.h>
#ifdef CORE
#include <dlfcn.h>
#endif

typedef struct {
    B op;
    W addr, val, count, start;
} PatchOp;

static PatchOp *patch_ops;
static W patch_n, patch_cap;
static W *patch_words;
static W patch_wn, patch_wcap;
static int patch_logged, patch_overclock;
static char patch_name[64];

static int patch_push_op(PatchOp op){
    if(patch_n==patch_cap){
        W cap=patch_cap?patch_cap*2:64;
        PatchOp *p=realloc(patch_ops,cap*sizeof *p);
        if(!p)return 0;
        patch_ops=p;patch_cap=cap;
    }
    patch_ops[patch_n++]=op;
    return 1;
}
static int patch_push_word(W w){
    if(patch_wn==patch_wcap){
        W cap=patch_wcap?patch_wcap*2:256;
        W *p=realloc(patch_words,cap*sizeof *p);
        if(!p)return 0;
        patch_words=p;patch_wcap=cap;
    }
    patch_words[patch_wn++]=w;
    return 1;
}
void patch_clear(void){
    free(patch_ops);patch_ops=NULL;patch_n=patch_cap=0;
    free(patch_words);patch_words=NULL;patch_wn=patch_wcap=0;
    patch_logged=patch_overclock=0;patch_name[0]=0;
}
static int parse_hex_pair(const char *s,W *a,W *b,int *nb){
    while(isspace((B)*s))s++;
    if(!*s||*s=='#'||*s==';')return 0;
    char ha[16],hb[16];
    int n=sscanf(s,"%15[0-9A-Fa-f] %15[0-9A-Fa-f]",ha,hb);
    if(n<1)return 0;
    *a=(W)strtoul(ha,NULL,16);
    if(n==2)*b=(W)strtoul(hb,NULL,16);
    if(nb)*nb=n;
    return n;
}
static int load_patch_file(const char *path){
    FILE *f=fopen(path,"r");
    if(!f)return 0;
    char line[512];
    int in_sec=0,found=0,want_sec=0,ram8=0;
    /* Pass 1: prefer [60 FPS], fallback to [50 FPS]. */
    while(fgets(line,sizeof line,f)){
        char *s=line;while(isspace((B)*s))s++;
        if(!strcasecmp(s,"[60 FPS]\n")||!strcasecmp(s,"[60 FPS]\r\n")||!strcasecmp(s,"[60 FPS]")){want_sec=1;break;}
        if(!strcasecmp(s,"[50 FPS]\n")||!strcasecmp(s,"[50 FPS]\r\n")||!strcasecmp(s,"[50 FPS]"))want_sec=2;
    }
    if(!want_sec){fclose(f);return 0;}
    const char *target=want_sec==1?"[60 FPS]":"[50 FPS]";
    rewind(f);
    W block_op=0,block_left=0,block_idx=0;
    while(fgets(line,sizeof line,f)){
        char *s=line;while(isspace((B)*s))s++;
        if(*s=='['&&strchr(s,']')){
            char *end=strchr(s,']');
            end[1]=0;
            if(in_sec)break;
            if(!strcasecmp(s,target)){
                in_sec=found=1;
                snprintf(patch_name,sizeof patch_name,"%s",s);
            }
            continue;
        }
        if(!in_sec)continue;
        if(!*s||*s=='#'||*s==';')continue;
        {char *cm=strpbrk(s,";#");if(cm)*cm=0;}
        if(!*s)continue;
        if(!strncasecmp(s,"OverrideCPUOverclock",20)){
            char *eq=strchr(s,'=');
            if(eq)patch_overclock=atoi(eq+1);
            continue;
        }
        if(!strncasecmp(s,"OverrideRAMSize",15)){
            char *eq=strchr(s,'=');
            if(eq&&strchr(eq+1,'8'))ram8=1;
            continue;
        }
        if(strchr(s,'='))continue;
        W a=0,b=0;int n=0;
        if(!parse_hex_pair(s,&a,&b,&n))continue;
        if(block_left){
            if(block_op==0xA9){
                patch_push_word(a);block_left--;
                if(n==2&&block_left){patch_push_word(b);block_left--;}
            }else if((block_op==0xAA||block_op==0xAB)&&n==2){
                patch_push_word(a);patch_push_word(b);block_left--;
            }
            if(!block_left)patch_ops[block_idx].count=
                block_op==0xA9?(patch_wn-patch_ops[block_idx].start):(patch_wn-patch_ops[block_idx].start)/2;
            continue;
        }
        if(n<2)continue;
        B op=a>>24;
        W addr=a&0x1fffffu;
        if(op==0xA9||op==0xAA||op==0xAB){
            block_op=op;block_left=b;block_idx=patch_n;
            patch_push_op((PatchOp){op,addr,0,0,patch_wn});
        }else{
            patch_push_op((PatchOp){op,addr,b,0,0});
        }
    }
    fclose(f);
    if(ram8){patch_clear();fprintf(stderr,"PSX_PATCH skipped=%s reason=8MB\n",path);return 0;}
    if(!found||!patch_n){patch_clear();return 0;}
    fprintf(stderr,"PSX_PATCH loaded=%s section=%s ops=%u words=%u overclock=%d\n",
            path,patch_name,patch_n,patch_wn,patch_overclock);
    return 1;
}
void patch_load(const char *serial){
    patch_clear();
    const char *en=getenv("ATM_PSX_PATCHES");
    if(en&&!strcmp(en,"0"))return;
    const char *explicit_file=getenv("ATM_PSX_PATCH");
    if(explicit_file&&*explicit_file){
        load_patch_file(explicit_file);
        return;
    }
    if(!serial||!*serial)return;
    char norm[32]={0};
    W j=0;
    for(W i=0;serial[i]&&j<30;i++){
        char c=serial[i];
        if(c=='.')continue;
        if(c=='_')c='-';
        norm[j++]=(char)toupper((B)c);
    }
    char path[512];
    const char *dir=getenv("ATM_PSX_PATCH_DIR");
    if(dir&&*dir){
        snprintf(path,sizeof path,"%s/%s.cht",dir,norm);
        if(load_patch_file(path))return;
    }
#ifdef CORE
    Dl_info info;
    if(dladdr((void*)patch_load,&info)&&info.dli_fname){
        const char *slash=strrchr(info.dli_fname,'/');
        if(slash){
            int len=(int)(slash-info.dli_fname);
            snprintf(path,sizeof path,"%.*s/patches/%s.cht",len,info.dli_fname,norm);
            if(load_patch_file(path))return;
        }
    }
#endif
    snprintf(path,sizeof path,"ports/atm-psx/patches/%s.cht",norm);
    if(load_patch_file(path))return;
    snprintf(path,sizeof path,"patches/%s.cht",norm);
    load_patch_file(path);
}
static inline W patch_write_changed(W addr,W val,int size){
    addr&=RAM-size;
    W cur=0;
    memcpy(&cur,ram_mem+addr,size);
    if(cur==val)return 0;
    dirty_page(addr>>8);
    memcpy(ram_mem+addr,&val,size);
    return 1;
}
void patch_apply(void){
    if(!patch_n)return;
    W changed=0;
    int skip_next=0,skip_block=0;
    for(W i=0;i<patch_n;i++){
        const PatchOp *o=patch_ops+i;
        if(o->op==0x00&&o->addr==0&&o->val==0xFFFF){skip_block=0;continue;}
        if(skip_block)continue;
        if(skip_next){skip_next=0;continue;}
        W a=o->addr&(RAM-1);
        switch(o->op){
        case 0x30: changed+=patch_write_changed(a,o->val&0xff,1); break;
        case 0x80: changed+=patch_write_changed(a,o->val&0xffff,2); break;
        case 0x90: changed+=patch_write_changed(a,o->val,4); break;
        case 0xE0: if(ram_mem[a]!=(o->val&0xff))skip_next=1; break;
        case 0xD0: { H v; memcpy(&v,ram_mem+(a&-2u),2); if(v!=(H)o->val)skip_next=1; break; }
        case 0xA0: if(word(ram_mem+(a&-4u))!=o->val)skip_next=1; break;
        case 0xA4: if(word(ram_mem+(a&-4u))!=o->val)skip_block=1; break;
        case 0xA6: case 0xA7: {
            W off=a&-2u;H cur;memcpy(&cur,ram_mem+off,2);
            if(cur==(H)(o->val>>16))changed+=patch_write_changed(off,o->val&0xffff,2);
            break;
        }
        case 0xA9: {
            W base=a&-4u;
            for(W k=0;k<o->count;k++)
                changed+=patch_write_changed((base+4*k)&(RAM-4),patch_words[o->start+k],4);
            break;
        }
        case 0xAA: case 0xAB: {
            W base=a&-4u;int ok=1;
            for(W k=0;k<o->count;k++){
                W cur=word(ram_mem+((base+4*k)&(RAM-4)));
                W exp=patch_words[o->start+2*k],rep=patch_words[o->start+2*k+1];
                if(cur!=exp&&cur!=rep){ok=0;break;}
            }
            if(ok)for(W k=0;k<o->count;k++)
                changed+=patch_write_changed((base+4*k)&(RAM-4),patch_words[o->start+2*k+1],4);
            break;
        }
        default: break;
        }
    }
    if(changed&&!patch_logged){
        patch_logged=1;
        fprintf(stderr,"PSX_PATCH applied=%u\n",changed);
    }
}
