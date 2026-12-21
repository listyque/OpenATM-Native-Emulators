/* Count guest instructions after skip_wait on fixed inputs. This is a
 * concentration measurement, not a timing profile or a code cache key. */
#include "cpu.h"
static W bins[RAM/256],pc_count[RAM/4],total,other;
static int sample;
static struct Mix {W fp,mem,count_read,branch; } kinds[RAM/256];
static void tally_step(W pc,W op){
    if(sample){
        total++;
        if(pc-BASE<RAM){
            W i=(pc-BASE)>>8,k=op>>26;
            bins[i]++;pc_count[(pc-BASE)>>2]++;
            struct Mix *p=&kinds[i];
            p->fp+=k==17;
            p->mem+=k>=32&&k!=47;
            p->count_read+=(op&0xffe0ffff)==0x40004800;
            p->branch+=(k>=1&&k<=7)||(k>=20&&k<=23)||
                       (!k&&((op&63)==8||(op&63)==9))||(k==17&&((op>>21)&31)==8);
        }
        else other++;
    }
    step(pc,op);
}
#define step tally_step
#define main default_main
#include "probe.c"
#undef step
#undef main
int main(int argc,char **argv){
    if(argc!=4||boot(argv[1]))return 1;
    idle=!strcmp(argv[3],"idle");new_file=!strcmp(argv[3],"new-file");
    limit=atoi(argv[2]);advance();
    sample=1;limit+=180;advance();
    printf("COUNT %u outside=%u\n",total,other);
    for(W i=0;i<32;i++){
        W k=0;
        for(W j=1;j<RAM/256;j++)if(bins[j]>bins[k])k=j;
        if(!bins[k])break;
        W hot=k*64;
        for(W j=1;j<64;j++)if(pc_count[k*64+j]>pc_count[hot])hot=k*64+j;
        struct Mix p=kinds[k];
        printf("BIN %08x %u peak=%08x hits=%u cop1=%u mem=%u count=%u ctrl=%u\n",
               BASE+256*k,bins[k],BASE+4*hot,pc_count[hot],p.fp,p.mem,p.count_read,p.branch);
        bins[k]=0;
    }
    W hash=0;
    for(W i=0;i<RAM;i+=4)hash=hash*31+word(m.ram+i);
    printf("RAM=%08x pc=%08x\n",hash,m.pc);
    printf("DONE vi=%u gfx=%u audio=%u\n",m.vi,m.draws,m.audios);
    return 0;
}
