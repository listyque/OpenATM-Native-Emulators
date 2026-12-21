#include "cpu.h"
#include "matrix.h"
#undef NDEBUG
#include <assert.h>
void frame(W task){abort();}
void pollpad(void){abort();}
void die(W pc,W op,const char *s){fprintf(stderr,"%x %x %s\n",pc,op,s);abort();}
static W seed=913;
static W next(void){return seed=1664525u*seed+1013904223u;}
static State initial,expected;
static B initial_ram[RAM],expected_ram[RAM],flags[RAM/PAGE];
int main(void){
    W code=0x1430;
    for(int k=1;k<=DCACHE;k++)for(int j=0;j<64;j++){
        m.count=0xffffff80;m.event=m.count+600;m.delay=0;m.pc=BASE+code;
        m.cp[12]=1u<<29;
        for(int i=1;i<32;i++)m.r[i]=sx(next());
        for(int i=0;i<32;i++)m.f[i]=next();
        m.r[4]=sx(BASE+0x8000+224);m.r[5]=sx(BASE+0x9000);
        m.r[29]=sx(BASE+0x7000);m.r[31]=sx(BASE+0x5600);
        const W *pat[]={NULL,identity,packed_pairs,packed_scalar,copy_words,affine,scale_rows,arena,segment,dcache};
        W sizes[]={0,sizeof identity,sizeof packed_pairs,sizeof packed_scalar,sizeof copy_words,
            sizeof affine,sizeof scale_rows,sizeof arena,sizeof segment,sizeof dcache};
        memcpy(m.ram+code,pat[k],sizes[k]);
        m.r[6]=sx(BASE+0xa000);
        if(k==ARENA){
            for(int i=6;i<=20;i++)if(0x1dc3c0&(1u<<i)){
                W op=word(m.ram+code+i*4);
                put(m.ram+code+i*4,op|((op>>26)==15?0x8001:i==9?0x100:0x104));
            }
            put(m.ram+0x10100,BASE+0x4000);put(m.ram+0x10104,BASE+0x80000);m.r[4]=j*33;
        }
        if(k==SEGMENT){
            put(m.ram+code+32,0x3c088001);put(m.ram+code+48,0x8d08ff80);
            m.r[4]=next();put(m.ram+0xff80+4*(m.r[4]>>24),next());
        }
        if(k==DCACHE){m.r[8]=sx(BASE);m.r[9]=sx(BASE+j*16);}
        if(k==SCALE_ROWS&&(j&1))m.r[4]=m.r[5];
        for(int i=0;i<16;i++){
            W v=(next()&0x83ffffffu)|0x3c000000;
            put(m.ram+0x9000+4*i,v);put(m.ram+0x80e0+4*i,next());
            put(m.ram+0xa000+4*i,(next()&0x83ffffffu)|0x3c000000);
        }
        memset(dirty,0,sizeof dirty);
        m.ram[code+sizes[k]-1]^=1;assert(!matrix_fold(m.pc));m.ram[code+sizes[k]-1]^=1;
        W end=m.event;m.event=m.count+4;assert(!matrix_fold(m.pc));m.event=end;
        initial=m;memcpy(initial_ram,m.ram,RAM);
        assert(matrix_fold(m.pc));
        expected=m;memcpy(expected_ram,m.ram,RAM);
        m=initial;memcpy(m.ram,initial_ram,RAM);
        memcpy(flags,dirty,sizeof dirty);memset(dirty,0,sizeof dirty);
        while(m.pc!=expected.pc){
            assert(!due(m.event));
            W pc=m.pc,op=rw(pc);m.pc=m.delay?m.delay:pc+4;m.delay=0;m.count++;step(pc,op);
        }
        if(memcmp(&expected,&m,sizeof m)||memcmp(expected_ram,m.ram,RAM)||memcmp(flags,dirty,sizeof dirty)){
            fprintf(stderr,"k=%d j=%d cycles=%u/%u\n",k,j,m.count,expected.count);
            for(int i=0;i<32;i++)if(m.r[i]!=expected.r[i]||m.f[i]!=expected.f[i])
                fprintf(stderr,"%d r %llx %llx f %x %x\n",i,(unsigned long long)m.r[i],
                    (unsigned long long)expected.r[i],m.f[i],expected.f[i]);
            return 1;
        }
    }
    puts("MATRIX_DIFFERENTIAL_OK 576");
}
