#pragma once
#include <sys/stat.h>

/* This file contains executable A32, so only use a private directory on
 * a trusted filesystem. A checksum detects damage, not hostile producers. */
#ifndef ARM_ABI
#error Define ARM_ABI from the emitter, machine layout and build flags
#endif
typedef struct {
    char rom[65];
    B fastmem,pad[2];
    W abi,pages,blocks,size,cold_size,xedges,faults,checksum;
} Image;
static char image_path[1024];
static W restored;

static W digest_words(W sum,const void *data,size_t len){
    const B *p=data;
    while(len>=4){
        W w;memcpy(&w,p,4);
        sum=(sum^w)*16777619u;
        p+=4;len-=4;
    }
    return sum;
}
static int private_path(const char *path,int dir){
    struct stat s;
    return !lstat(path,&s)&&s.st_uid==geteuid()&&!(s.st_mode&077)&&
        (dir?S_ISDIR(s.st_mode):S_ISREG(s.st_mode)&&s.st_nlink==1);
}
static int read_image(FILE *f){
    Image h;
    if(fread(&h,sizeof h,1,f)!=1||h.abi!=ARM_ABI||h.fastmem!=(B)fastmem_active||memcmp(h.rom,rom_hash,65)||
       !h.blocks||!h.pages||h.pages>JIT_PAGES||h.blocks>h.pages*(PAGE/4)||
       h.size<16||h.size>COLD_BASE-TRAMPOLINE_BYTES||(h.size&3)||
       h.cold_size>JIT_BYTES-COLD_BASE||(h.cold_size&3)||h.xedges>h.size/4||h.faults>h.size/4)return 0;
    jit.saved=malloc(h.pages*PAGE);
    if(h.xedges){jit.xedges=malloc(h.xedges*sizeof(XEdge));if(!jit.xedges)return 0;jit.xedge_cap=jit.xedge_count=h.xedges;}
    if(h.faults){jit.faults=malloc(h.faults*sizeof(FaultEntry));if(!jit.faults)return 0;jit.fault_cap=jit.fault_count=h.faults;}
    if(!jit.saved||mprotect(jit.code,TRAMPOLINE_BYTES+h.size,PROT_READ|PROT_WRITE))return 0;
    if(h.cold_size&&mprotect(jit.code+COLD_BASE,h.cold_size,PROT_READ|PROT_WRITE))return 0;
    W sum=digest_words(0,&h,offsetof(Image,checksum)),blocks=0;
    for(W i=0;i<h.pages;i++){
        W p;
        ArmPage *page=&jit.pages[i];
        B *source=jit.saved+i*PAGE;
        if(fread(&p,4,1,f)!=1||p>=RAM/PAGE||jit.map[p]||
           fread(source,PAGE,1,f)!=1||fread(page,sizeof *page,1,f)!=1)return 0;
        sum=digest_words(sum,&p,4);
        sum=digest_words(sum,source,PAGE);
        sum=digest_words(sum,page,sizeof *page);
        jit.map[p]=i+1;
        for(W j=0;j<PAGE/4;j++){
            ArmEntry *a=&page->slots[j];
            if(!a->n)continue;
            if(a->offset<TRAMPOLINE_BYTES||a->offset>TRAMPOLINE_BYTES+h.size-16||(a->offset&3)||
               a->loads>NREGS||a->n>MAX_OPS+1||
               4*prefix(a)>TRAMPOLINE_BYTES+h.size-a->offset||j+a->n>PAGE/4+1||
               (a->cold_offset&&(a->cold_offset<COLD_BASE||a->cold_offset>=COLD_BASE+h.cold_size||(a->cold_offset&3))))return 0;
            blocks++;
        }
    }
    if(blocks!=h.blocks||fread(jit.code,TRAMPOLINE_BYTES+h.size,1,f)!=1||
       (h.cold_size&&fread(jit.code+COLD_BASE,h.cold_size,1,f)!=1)||
       (h.xedges&&fread(jit.xedges,sizeof(XEdge),h.xedges,f)!=h.xedges)||
       (h.faults&&fread(jit.faults,sizeof(FaultEntry),h.faults,f)!=h.faults)||
       fgetc(f)!=EOF||ferror(f))return 0;
    sum=digest_words(sum,jit.code,TRAMPOLINE_BYTES+h.size);
    if(h.cold_size)sum=digest_words(sum,jit.code+COLD_BASE,h.cold_size);
    if(h.xedges)sum=digest_words(sum,jit.xedges,h.xedges*sizeof(XEdge));
    if(h.faults)sum=digest_words(sum,jit.faults,h.faults*sizeof(FaultEntry));
    if(sum!=h.checksum)return 0;
    for(W i=0;i<jit.xedge_count;i++){
        XEdge *xe=&jit.xedges[i];
        if(xe->patch_off<TRAMPOLINE_BYTES||xe->patch_off>=TRAMPOLINE_BYTES+h.size||
           (xe->patch_off&3)||xe->dest_page>=RAM/PAGE||!jit.map[xe->dest_page])return 0;
    }
    for(W i=0;i<jit.fault_count;i++){
        FaultEntry *fe=&jit.faults[i];
        if(fe->pc_off<TRAMPOLINE_BYTES||fe->pc_off>=TRAMPOLINE_BYTES+h.size||(fe->pc_off&3)||
           (i&&fe->pc_off<=jit.faults[i-1].pc_off)||
           fe->stub_off<COLD_BASE||fe->stub_off>=COLD_BASE+h.cold_size||(fe->stub_off&3))return 0;
    }
    // Do not validate an overlay against the wrong boot contents. If a
    // later DMA populates it, page_for will compare again on first entry.
    W ready=0;
    for(W p=0;p<RAM/PAGE;p++)if(jit.map[p]&&
        !memcmp(m.ram+p*PAGE,jit.saved+(jit.map[p]-1)*PAGE,PAGE)){
        dirty[p]|=JIT_VALID;smc_guard_page(p);epochs[p]=1;ready++;
    }
    memset(targets,0,sizeof targets);changed_n=changed_overflow=0;
    for(W i=0;i<jit.xedge_count;i++){
        XEdge *xe=&jit.xedges[i];
        xe->prev=targets[xe->dest_page];
        targets[xe->dest_page]=i+1;
        if(dirty[xe->dest_page]&JIT_VALID)xe->state=1;
        else{memcpy(jit.code+xe->patch_off,&xe->unlinked_word,4);xe->state=2;}
    }
    emit_trampoline(0);
    __builtin___clear_cache((char*)jit.code,(char*)jit.code+TRAMPOLINE_BYTES+h.size);
    if(mprotect(jit.code,TRAMPOLINE_BYTES+h.size,PROT_READ|PROT_EXEC))return 0;
    if(h.cold_size){
        __builtin___clear_cache((char*)jit.code+COLD_BASE,(char*)jit.code+COLD_BASE+h.cold_size);
        if(mprotect(jit.code+COLD_BASE,h.cold_size,PROT_READ|PROT_EXEC))return 0;
    }
    jit.saved_pages=jit.allocated=h.pages;jit.used=TRAMPOLINE_BYTES+h.size;
    jit.cold_used=COLD_BASE+h.cold_size;restored=h.blocks;
    fprintf(stderr,"ARMCACHE hit=1 blocks=%u bytes=%u ready=%u pages=%u compiled=%u\n",
            restored,h.size,ready,h.pages,jit.compiled);
    return 1;
}
static void plan_begin(void){
    image_path[0]=0;restored=0;
    if(!jit.code||jit.unlinked)return;
    const char *dir=getenv("N64_AOT_DIR"),*key=rom_hash;
#ifdef CORE
    // Bound the default tmpfs footprint to the last unprofiled game.
    if(!dir&&cart==OTHER&&!getenv("N64_BENCH_WARMUP")){
        dir="/tmp/openatm-n64-arm";key="last";
        mkdir(dir,0700);
    }
#endif
    if(!dir||!*dir||!private_path(dir,1))return;
    int len=snprintf(image_path,sizeof image_path,"%s/%s.a32",dir,key);
    if(len<0||(size_t)len>=sizeof image_path){image_path[0]=0;return;}
    if(private_path(image_path,0)){
        FILE *f=fopen(image_path,"rb");
        if(f){
            int ok=read_image(f);
            fclose(f);
            if(ok)return;
            // Discard partially read metadata and non-executable pages.
            jit_start();
        }
    }
    if(!getenv("N64_ADDRESS_ORDER")){
        collect_edges=getenv("N64_PROFILE_EDGES")!=NULL;
        rank_entries=!collect_edges;
    }
    fprintf(stderr,"ARMCACHE hit=0 compiled=0\n");
}
/* Called after guest execution stops. Only resident, valid code remains
 * in the graph. The layout pass uses per-entry input contracts. Pass two
 * fixes forward and backward edges and emits to a single writable arena.
 * The process destroys the arena immediately after saving it. */
static int layout(Image *h){
    if(jit.resets||!jit.compiled)return 0;
    for(W p=0;p<RAM/PAGE;p++)if(jit.map[p]){
        if(!(dirty[p]&JIT_VALID)){jit.map[p]=0;continue;}
        epochs[p]=1;
        h->pages++;
    }
    if(!h->pages)return 0;
    W capacity=jit.compiled;
    if(!capacity)return 0;
    struct Rank {W pc,next;};
    struct Rank *rank=calloc(capacity+1,sizeof *rank);
    W *order=malloc(capacity*sizeof *order);
    int ok=0;
    if(!rank||!order)goto done;
    W bins[33]={0},count=0,used=0,joined=0,aligned=0;
    /* Reverse insertion preserves guest address order for equal weights.
     * Each chain follows its most frequent observed outgoing edge. */
    for(W p=RAM/PAGE;p--;)if(jit.map[p]){
        ArmPage *page=&jit.pages[jit.map[p]-1];
        for(W j=PAGE/4;j--;){
            ArmEntry *a=&page->slots[j];
            if(!a->n)continue;
            if(count==capacity)goto done;
            W weight=0,bin=0;
            if(rank_entries)weight=a->counter;
            else if(a->counter){
                W *v=epochs+EDGE_BASE+(a->counter-1)*2;
                weight=v[0]|v[1];
            }
            while(weight){weight>>=1;bin++;}
            rank[++count]=(struct Rank){BASE+p*PAGE+4*j,bins[bin]};
            bins[bin]=count;
        }
    }
    for(W b=33;b--;)for(W r=bins[b];r;r=rank[r].next){
        W pc=rank[r].pc;
        int previous[NREGS];
        for(W j=0;j<NREGS;j++)previous[j]=-1;
        while(pc-BASE<RAM&&jit.map[(pc-BASE)/PAGE]){
            ArmEntry *a=slot_at(&jit.pages[jit.map[(pc-BASE)/PAGE]-1],pc);
            if(!a->n||a->heat>HEAT)break;
            W next=0,perm=0,taken=0;
            /* Match physical registers at the hot entry. Permute the
             * complete round-robin sequence, including all later evictions. */
            for(W j=0;j<NREGS;j++)if(a->input[j]>1){
                for(W k=0;k<NREGS;k++)if(previous[k]==a->input[j]-1&&!(taken&(1u<<k))){
                    perm|=k<<(3*j);taken|=1u<<k;next|=1u<<j;
                    break;
                }
            }
            for(W j=0;j<NREGS;j++)if(!(next&(1u<<j))){
                W k=j;
                while(taken&(1u<<k))k=(k+1)%NREGS;
                perm|=k<<(3*j);taken|=1u<<k;
            }
            W target=0;
            if(collect_edges&&a->counter){
                W *v=epochs+EDGE_BASE+(a->counter-1)*2;
                if(v[0]|v[1]){target=1+(v[1]>v[0]);joined++;}
            }
            ArmEntry entry={.order=perm,.heat=HEAT+1,.s32=a->s32};
            Emitter e={.entry=&entry};
            entry.n=generate(&e,pc);entry.fp=e.fp;
            if(entry.n!=a->n||used>=count)goto done;
            if(rank_entries){
                W best=0;
                for(W i=0;i<2;i++){
                    W dest=e.next[i],p=(dest-BASE)/PAGE;
                    if(dest-BASE>=RAM||!jit.map[p])continue;
                    ArmEntry *to=slot_at(&jit.pages[jit.map[p]-1],dest);
                    if(!to->n||to->heat>HEAT)continue;
                    if(!target||to->counter>best){target=i+1;best=to->counter;}
                }
                if(a->counter)joined++;
            }
            if(perm!=NORMAL_ORDER)aligned++;
            *a=entry;order[used++]=pc;
            if(!target)break;
            memcpy(previous,e.tag,sizeof previous);
            pc=e.next[target-1];
        }
    }
    if(!count||used!=count)goto done;
    fprintf(stderr,"ARMORDER blocks=%u profiled=%u remapped=%u mode=%s\n",count,joined,aligned,rank_entries?"entry":collect_edges?"edge":"address");
    collect_edges=0;
    for(W i=0;i<count;i++){
        W pc=order[i];
        slot_at(&jit.pages[jit.map[(pc-BASE)/PAGE]-1],pc)->heat=HEAT;
    }
    for(jit.frozen=1;jit.frozen<=2;jit.frozen++){
        jit.used=TRAMPOLINE_BYTES;jit.cold_used=COLD_BASE;
        if(jit.frozen==2){jit.xedge_count=0;jit.fault_count=0;memset(targets,0,sizeof targets);emit_trampoline(0);}
        for(W i=0;i<count;i++){
            W pc=order[i];
            ArmPage *page=&jit.pages[jit.map[(pc-BASE)/PAGE]-1];
            ArmEntry *a=slot_at(page,pc),before=*a;
            if(!compile(a,pc,page))goto done;
            if(jit.frozen==1)before.offset=a->offset,before.cold_offset=a->cold_offset;
            if(memcmp(&before,a,sizeof before))goto done;
        }
        if(jit.frozen==1){
            h->blocks=count;h->size=jit.used-TRAMPOLINE_BYTES;h->cold_size=jit.cold_used-COLD_BASE;
            if(!count||mprotect(jit.code,TRAMPOLINE_BYTES+h->size,PROT_READ|PROT_WRITE))goto done;
            if(h->cold_size&&mprotect(jit.code+COLD_BASE,h->cold_size,PROT_READ|PROT_WRITE))goto done;
        }else if(h->size!=jit.used-TRAMPOLINE_BYTES||h->cold_size!=jit.cold_used-COLD_BASE)goto done;
    }
    h->xedges=jit.xedge_count;h->faults=jit.fault_count;
    ok=1;
done:
    free(rank);free(order);
    return ok;
}
static int write_image(FILE *f,Image *h){
    W sum=digest_words(0,h,offsetof(Image,checksum));
    if(fwrite(h,sizeof *h,1,f)!=1)return 0;
    for(W p=0;p<RAM/PAGE;p++)if(jit.map[p]){
        ArmPage *page=&jit.pages[jit.map[p]-1];
        const B *source=m.ram+p*PAGE;
        sum=digest_words(sum,&p,4);
        sum=digest_words(sum,source,PAGE);
        sum=digest_words(sum,page,sizeof *page);
        if(fwrite(&p,4,1,f)!=1||fwrite(source,PAGE,1,f)!=1||fwrite(page,sizeof *page,1,f)!=1)return 0;
    }
    sum=digest_words(sum,jit.code,TRAMPOLINE_BYTES+h->size);
    if(h->cold_size)sum=digest_words(sum,jit.code+COLD_BASE,h->cold_size);
    if(h->xedges)sum=digest_words(sum,jit.xedges,h->xedges*sizeof(XEdge));
    if(h->faults)sum=digest_words(sum,jit.faults,h->faults*sizeof(FaultEntry));
    h->checksum=sum;
    return fwrite(jit.code,TRAMPOLINE_BYTES+h->size,1,f)==1&&
           (!h->cold_size||fwrite(jit.code+COLD_BASE,h->cold_size,1,f)==1)&&
           (!h->xedges||fwrite(jit.xedges,sizeof(XEdge),h->xedges,f)==h->xedges)&&
           (!h->faults||fwrite(jit.faults,sizeof(FaultEntry),h->faults,f)==h->faults)&&
           !fseek(f,0,SEEK_SET)&&fwrite(h,sizeof *h,1,f)==1;
}
static void plan_finish(void){
    if(!jit.code)return;
    fprintf(stderr,"ARMEMIT compiled=%u merged=%u elided=%u restored=%u\n",
        jit.compiled,fused_checks,elided_stores,restored);
    if(!image_path[0]||restored||jit.stats_on)return;
    Image h={.abi=ARM_ABI,.fastmem=(B)fastmem_active};
    memcpy(h.rom,rom_hash,65);
    if(!layout(&h))return;
    char tmp[sizeof image_path+8];
    snprintf(tmp,sizeof tmp,"%s.XXXXXX",image_path);
    int fd=mkstemp(tmp);
    if(fd<0)return;
    FILE *f=fdopen(fd,"wb");
    int ok=f&&write_image(f,&h);
    if(f){if(fclose(f))ok=0;}else close(fd);
    if(!ok||rename(tmp,image_path))unlink(tmp);
    else fprintf(stderr,"ARMCACHE saved=%u bytes=%u pages=%u\n",h.blocks,h.size,h.pages);
}
