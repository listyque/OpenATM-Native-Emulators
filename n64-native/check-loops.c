#include "cpu.h"
#include "loops.h"
#include <assert.h>
void frame(W task){(void)task;abort();}
void pollpad(void){abort();}
void die(W pc,W op,const char *why){
    fprintf(stderr,"%x %x %s\n",pc,op,why);abort();
}
static State initial,expected;
static B initial_ram[RAM],expected_ram[RAM],flags[RAM/PAGE];
static W seed=17;
static W random32(void){return seed=1664525u*seed+1013904223u;}
static void check(W pc,int which,int n,W room){
    for(int j=1;j<32;j++)m.r[j]=sx(random32());
    m.pc=BASE+pc;m.count=0xffffff80;m.event=m.count+room;m.delay=0;
    for(W i=0;i<0x3000;i++)m.ram[i]=random32()>>24;
    memset(dirty,0,sizeof dirty);
    m.r[4]=sx(BASE+0x1000);m.r[5]=sx(BASE+0x2000);
    if(which==0){m.r[9]=320-n;m.r[13]=m.r[5];m.r[18]=sx(BASE);}
    if(which==1){m.r[5]=n;m.r[4]=sx(BASE+0x104000);dirty[0x824]=2;}
    if(which==2){
        m.r[6]=n;
        put(m.ram+0x1000,32768u*8);
        put(m.ram+0x1004,(W)(-32767*8));
    }
    if(which==3||which==4){
        m.r[8]=n;m.r[2]=sx(BASE);
        m.r[24]=(random32()&1)?0:~0ull;
        m.r[25]=0;
    }
    if(which==5){m.r[16]=m.r[4];m.r[17]=sx(BASE+0x110000);m.r[23]=n;}
    if(which==6){
        m.r[4]=sx(BASE+0x104000);m.r[17]=sx(BASE+0x110000);m.r[6]=n;
        for(W i=0;i<65544;i++)m.ram[0xfc000+i]=random32()>>24;
    }
    if(which==7){
        m.r[8]=sx(0x80001100);
        m.r[9]=sx(0x80001100u+n*16+(random32()&15)-32);
    }
    initial=m;memcpy(initial_ram,m.ram,RAM);
    int ok=which==0?texture_row():which==1?stereo_ramp():
        which==2?pcm_convert():which==5?model_xyz():which==6?model_quads():
        which==7?cache_lines(BASE+pc):mix_voice(which==3);
    if(!ok){assert(!memcmp(&initial,&m,sizeof m)&&!memcmp(initial_ram,m.ram,RAM));return;}
    expected=m;memcpy(expected_ram,m.ram,RAM);memcpy(flags,dirty,sizeof dirty);
    m=initial;memcpy(m.ram,initial_ram,RAM);
    memset(dirty,0,sizeof dirty);
    if(which==1)dirty[0x824]=2;
    assert(expected.count-m.count<room);
    while(m.count!=expected.count){
        W at=m.pc,op=word(rom+(at-BASE)+0xc00);
        m.pc=m.delay?m.delay:at+4;m.delay=0;m.count++;step(at,op);
    }
    if(memcmp(&expected,&m,sizeof m)||memcmp(expected_ram,m.ram,RAM)||memcmp(flags,dirty,sizeof dirty)){
        fprintf(stderr,"mismatch %x n=%u room=%u pc=%x/%x\n",pc,n,room,m.pc,expected.pc);
        for(int j=0;j<32;j++)if(m.r[j]!=expected.r[j])
            fprintf(stderr,"r%d %llx/%llx\n",j,(unsigned long long)m.r[j],(unsigned long long)expected.r[j]);
        abort();
    }
}
int main(int argc,char **argv){
    assert(argc==2);
    FILE *f=fopen(argv[1],"rb");
    assert(f&&fread(rom,1,sizeof rom,f)==0x1000000&&feof(f)&&!ferror(f));
    rom_size=0x1000000;
    fclose(f);
    const W pc[]={0x313d0,0x82488,0x81a30,0x82224,0x823a0,0x75308,0x755d8,0x9524c};
    for(int j=0;j<8;j++)for(W k=0;k<64;k++){
        int n=1+random32()%320;
        W room=k<8?k*5:k%2?10000:random32()%2000+1;
        check(pc[j],j,n,room);
    }
    puts("512 kernel comparisons OK");
}
