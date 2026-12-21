/* Diagnostic ARM build only. Thread-directed timer, adapted from the ATM
 * PSP sampler (88b2956). No symbol lookup or I/O in the signal handler. */
#include <signal.h>
#include <sys/syscall.h>
#include <linux/perf_event.h>
#include <ucontext.h>
#include <errno.h>
#include <time.h>
static B sample_tag,tags[MAX_WORDS],jit_tags[CACHE_BYTES/4];
#define TAG(n) (sample_tag=(n))
enum { SAMPLE_CAP=32768 };
static volatile sig_atomic_t pcs[SAMPLE_CAP],sample_count,in_tick;
static timer_t sample_timer;
static struct sigaction old_prof;
static int sampling;
enum { MAX_SAMPLE_BLOCKS=65536 };
typedef struct {W pos,guest;} SampleBlock;
static SampleBlock blocks_pc[MAX_SAMPLE_BLOCKS];
static W block_count,initial_epoch;
static uint64_t worker_ns,wall_ns,start_thread,start_wall;
static struct {
    const char *name;
    W type,config;
    int fd,error;
    uint64_t result[3];
} events[]={
    {"cycles",0,PERF_COUNT_HW_CPU_CYCLES},
    {"instructions",0,PERF_COUNT_HW_INSTRUCTIONS},
    {"branches",0,PERF_COUNT_HW_BRANCH_INSTRUCTIONS},
    {"branch_misses",0,PERF_COUNT_HW_BRANCH_MISSES},
    {"cache_misses",0,PERF_COUNT_HW_CACHE_MISSES},
    {"l1d_misses",PERF_TYPE_HW_CACHE,PERF_COUNT_HW_CACHE_L1D|(PERF_COUNT_HW_CACHE_RESULT_MISS<<16)},
    {"l1i_misses",PERF_TYPE_HW_CACHE,PERF_COUNT_HW_CACHE_L1I|(PERF_COUNT_HW_CACHE_RESULT_MISS<<16)}
};
static void sample_handler(int signo,siginfo_t *info,void *context){
    int i=sample_count;
    if(in_tick&&info->si_code==SI_TIMER&&i<SAMPLE_CAP){
        pcs[i]=(sig_atomic_t)((ucontext_t *)context)->uc_mcontext.arm_pc;
        sample_count=i+1;
    }
}
static uint64_t worker_clock(void){
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts);
    return (uint64_t)ts.tv_sec*1000000000+ts.tv_nsec;
}
static void sample_begin(long period){
    sample_count=0;worker_ns=wall_ns=0;initial_epoch=recycled;
    struct sigaction sa={.sa_sigaction=sample_handler,.sa_flags=SA_SIGINFO|SA_RESTART};
    sigemptyset(&sa.sa_mask);
    if(sigaction(SIGPROF,NULL,&old_prof)||old_prof.sa_handler!=SIG_DFL||
       sigaction(SIGPROF,&sa,NULL))return;
    struct sigevent ev={.sigev_notify=SIGEV_THREAD_ID,.sigev_signo=SIGPROF};
    ev.sigev_notify_thread_id=syscall(SYS_gettid);
    if(timer_create(CLOCK_MONOTONIC,&ev,&sample_timer)){
        sigaction(SIGPROF,&old_prof,NULL);return;
    }
    struct itimerspec ts={{0,period},{0,period}};
    if(timer_settime(sample_timer,0,&ts,NULL)){
        timer_delete(sample_timer);sigaction(SIGPROF,&old_prof,NULL);return;
    }
    sampling=1;
    for(W i=0;i<sizeof events/sizeof *events;i++){
        struct perf_event_attr a={.size=PERF_ATTR_SIZE_VER0,.type=events[i].type,
            .config=events[i].config,.exclude_kernel=1,.exclude_hv=1,
            .read_format=PERF_FORMAT_TOTAL_TIME_ENABLED|PERF_FORMAT_TOTAL_TIME_RUNNING};
        int fd=syscall(SYS_perf_event_open,&a,0,-1,-1,0);
        events[i].fd=fd;events[i].error=fd<0?errno:0;
    }
}
void arm_observe(W frame,int before,long period){
    if(before&&frame==21)sample_begin(period);
    if(!sampling||frame<21||frame>240)return;
    if(before){
        start_wall=profile_ns();start_thread=worker_clock();in_tick=1;
    }else{
        in_tick=0;worker_ns+=worker_clock()-start_thread;wall_ns+=profile_ns()-start_wall;
        if(frame==240){
            timer_delete(sample_timer);
            for(W i=0;i<sizeof events/sizeof *events;i++)if(events[i].fd>=0){
                if(read(events[i].fd,events[i].result,24)!=24)events[i].error=EIO;
                close(events[i].fd);
            }
        }
    }
}
void arm_report(void){
    if(!sampling){fprintf(stderr,"ARM_SAMPLE unavailable\n");return;}
    sampling=0;sigaction(SIGPROF,&old_prof,NULL);
    for(W i=0;i<sizeof events/sizeof *events;i++){
        uint64_t *v=events[i].result;
        fprintf(stderr,"ARM_PMU %s errno=%d count=%llu enabled=%llu running=%llu\n",
            events[i].name,events[i].error,v[0],v[1],v[2]);
    }
    fprintf(stderr,"ARM_SAMPLE n=%d cpu_ns=%llu wall_ns=%llu resets=%u\n",
            sample_count,worker_ns,wall_ns,recycled-initial_epoch);
    for(int i=0;i<sample_count;i++){
        W pc=pcs[i],off=pc-(uintptr_t)arena;
        if(off<CACHE_BYTES){
            W tag=recycled==initial_epoch?jit_tags[off/4]:0;
            W lo=0,hi=block_count;
            while(lo<hi){
                W mid=(lo+hi)/2;
                if(blocks_pc[mid].pos<=off)lo=mid+1;else hi=mid;
            }
            W guest=lo&&block_count<MAX_SAMPLE_BLOCKS?blocks_pc[lo-1].guest:0;
            fprintf(stderr,"ARM_PC J %u %x\n",tag,guest);
        }else fprintf(stderr,"ARM_PC C %d\n",(S)(pc-(uintptr_t)tick));
    }
}
