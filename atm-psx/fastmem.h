/* 512 MiB MMU fastmem mirrors + mprotect self-modifying code guard (ARM32 Linux). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

B *ram_mem=m.ram;
B *scratch_mem=m.io;
B *fastmem_base;
int fastmem_active;
B *fastmem_arena;
B fastmem_ro[RAM/4096];
W fastmem_faults,fastmem_smc,fastmem_mixed,fastmem_traps;

typedef struct { W trap_off,stub_off; } FastTrap;
enum { FASTMEM_TRAPS_MAX=262144 };
static FastTrap *fast_traps;
static W fast_traps_n;
static B *ram_rw;

void fastmem_sync_in(void){
    if(!fastmem_active)return;
    memcpy(ram_rw,m.ram,RAM);
    memcpy(scratch_mem,m.io,1024);
}
void fastmem_sync_out(void){
    if(!fastmem_active)return;
    memcpy(m.ram,ram_rw,RAM);
    memcpy(m.io,scratch_mem,1024);
}
void fastmem_reset_traps(void){
    fast_traps_n=0;
    fastmem_traps=0;
}
int fastmem_add_trap(W trap_off,W stub_off){
    if(!fastmem_active||!fast_traps||fast_traps_n>=FASTMEM_TRAPS_MAX)return 0;
    if(fast_traps_n&&trap_off<=fast_traps[fast_traps_n-1].trap_off)return 0;
    fast_traps[fast_traps_n++]=(FastTrap){trap_off,stub_off};
    fastmem_traps=fast_traps_n;
    return 1;
}
void fastmem_protect_4k(W pg){
    if(!fastmem_active||pg>=RAM/4096||fastmem_ro[pg])return;
    for(W k=0;k<4;k++)mprotect(fastmem_base+(k<<21)+(pg<<12),4096,PROT_READ);
    fastmem_ro[pg]=1;
}
void fastmem_unprotect_4k(W pg){
    if(!fastmem_active||pg>=RAM/4096||!fastmem_ro[pg])return;
    fastmem_ro[pg]=0;
    for(W k=0;k<4;k++)mprotect(fastmem_base+(k<<21)+(pg<<12),4096,PROT_READ|PROT_WRITE);
}
void fastmem_unprotect_all(void){
    if(!fastmem_active)return;
    for(W pg=0;pg<RAM/4096;pg++)if(fastmem_ro[pg])fastmem_unprotect_4k(pg);
}

#ifdef __arm__
static struct sigaction fastmem_old_sa;
static int fastmem_sa_installed;
static void fastmem_segv(int sig,siginfo_t *si,void *ucv){
    if(fastmem_active&&fastmem_arena&&ucv){
        ucontext_t *uc=(ucontext_t*)ucv;
        uintptr_t pc=uc->uc_mcontext.arm_pc;
        uintptr_t base=(uintptr_t)fastmem_arena;
        uintptr_t addr=(uintptr_t)si->si_addr;
        if(addr-(uintptr_t)fastmem_base<0x20001000u&&pc>=base&&pc<base+(12u<<20)){
            W off=(W)(pc-base),lo=0,hi=fast_traps_n;
            while(lo<hi){
                W mid=lo+((hi-lo)>>1);
                W t=fast_traps[mid].trap_off;
                if(t==off){
                    fastmem_faults++;
                    uc->uc_mcontext.arm_pc=base+fast_traps[mid].stub_off;
                    return;
                }
                if(t<off)lo=mid+1; else hi=mid;
            }
        }
    }
    if(fastmem_sa_installed){
        sigaction(SIGSEGV,&fastmem_old_sa,NULL);
        fastmem_sa_installed=0;
    }else{
        signal(SIGSEGV,SIG_DFL);
    }
    raise(sig);
}
static int fastmem_open_shm(void){
    static const char *const dirs[3]={"/dev/shm",NULL,"/tmp"};
    for(int i=0;i<3;i++){
        const char *dir=i==1?getenv("TMPDIR"):dirs[i];
        if(!dir||!*dir)continue;
        char path[192];
        int n=snprintf(path,sizeof path,"%s/.atm_psx_mem.XXXXXX",dir);
        if(n<=0||(size_t)n>=sizeof path)continue;
        int fd=mkstemp(path);
        if(fd>=0){
            unlink(path);
            if(!ftruncate(fd,(off_t)(RAM+4096)))return fd;
            close(fd);
        }
    }
    return -1;
}
#endif

void fastmem_init(void){
#ifdef __arm__
    if(fastmem_active||!getenv("ATM_PSX_FASTMEM")||getenv("ATM_PSX_INTERPRETER"))return;
    long page=sysconf(_SC_PAGESIZE);
    if(page!=4096)return;
    int fd=fastmem_open_shm();
    if(fd<0)return;
    B *base=(B*)mmap(NULL,0x20001000u,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if(base==MAP_FAILED){close(fd);return;}
    B *rw=(B*)mmap(NULL,RAM,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if(rw==MAP_FAILED){munmap(base,0x20001000u);close(fd);return;}
    for(W k=0;k<4;k++){
        if(mmap(base+(k<<21),RAM,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,fd,0)==MAP_FAILED){
            munmap(rw,RAM);munmap(base,0x20001000u);close(fd);return;
        }
    }
    if(mmap(base+0x1f800000u,4096,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,fd,RAM)==MAP_FAILED){
        munmap(rw,RAM);munmap(base,0x20001000u);close(fd);return;
    }
    close(fd);
    FastTrap *traps=(FastTrap*)mmap(NULL,FASTMEM_TRAPS_MAX*sizeof *traps,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if(traps==MAP_FAILED){munmap(rw,RAM);munmap(base,0x20001000u);return;}
    struct sigaction sa;
    memset(&sa,0,sizeof sa);
    sa.sa_sigaction=fastmem_segv;
    sa.sa_flags=SA_SIGINFO|SA_RESTART;
    sigemptyset(&sa.sa_mask);
    if(sigaction(SIGSEGV,&sa,&fastmem_old_sa)){
        munmap(traps,FASTMEM_TRAPS_MAX*sizeof *traps);
        munmap(rw,RAM);munmap(base,0x20001000u);return;
    }
    fastmem_sa_installed=1;
    fast_traps=traps;fast_traps_n=0;
    fastmem_faults=fastmem_smc=fastmem_mixed=fastmem_traps=0;
    memset(fastmem_ro,0,sizeof fastmem_ro);
    ram_rw=rw;fastmem_base=base;
    ram_mem=rw;scratch_mem=base+0x1f800000u;
    fastmem_active=1;
    fastmem_sync_in();
#endif
}

void fastmem_close(void){
#ifdef __arm__
    if(!fastmem_active)return;
    fastmem_sync_out();
    if(fastmem_sa_installed){
        sigaction(SIGSEGV,&fastmem_old_sa,NULL);
        fastmem_sa_installed=0;
    }
    fastmem_active=0;
    memset(fastmem_ro,0,sizeof fastmem_ro);
    ram_mem=m.ram;scratch_mem=m.io;
    if(fast_traps){munmap(fast_traps,FASTMEM_TRAPS_MAX*sizeof *fast_traps);fast_traps=NULL;}
    if(ram_rw){munmap(ram_rw,RAM);ram_rw=NULL;}
    if(fastmem_base){munmap(fastmem_base,0x20001000u);fastmem_base=NULL;}
    fastmem_arena=NULL;fast_traps_n=0;
#endif
}
