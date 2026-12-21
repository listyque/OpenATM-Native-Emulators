#include "cpu.h"
#include "photo.h"
#include <assert.h>

void pollpad(void){}
void frame(W task){(void)task;}
void die(W pc,W op,const char *why){
    fprintf(stderr,"%08x %08x %s\n",pc,op,why);
    abort();
}
int main(void){
    W pc=BASE+0x1000;
    m.pc=pc+4;m.r[1]=0x7fffffff;
    step(pc,0x24220001); /* addiu v0,at,1 */
    assert(m.r[2]==0xffffffff80000000ull);
    step(pc,0x50200002); /* beql at,zero,+2 annuls its slot */
    assert(!m.delay&&m.pc==pc+8);
    m.pc=pc+4;
    step(pc,0x14200002);
    assert(m.delay==pc+12&&m.pc==pc+4);
    m.delay=0;
    wd(0xa0001230,0x123456789abcdef0ull);
    assert(dirty[0x12]&&rd(0x80001230)==0x123456789abcdef0ull);
    assert(rb(0x1231)==0x34&&rh(0x1236)==0xdef0);
    ww(0x2000,0x12345678);ww(0x2004,0x9abcdef0);
    m.r[1]=0x2001;
    step(pc,0x88220000);step(pc,0x98220003);
    assert(m.r[2]==0x3456789a);
    reset_snapshot();
    U epoch=scene_epoch;
    memset(dirty,0,sizeof dirty);
    wb(BASE+1023,1);wb(BASE+1024,2);
    assert(snapshot()==2*PAGE);
    assert(scene_version[0]>epoch&&scene_version[1]>epoch&&scene_version[2]==epoch);
    assert(scene[1023]==1&&scene[1024]==2);
    epoch=scene_epoch;
    assert(!snapshot()&&scene_version[1]==epoch);
    reset_snapshot();
    assert(scene_version[1]>epoch&&scene_version[2]>epoch);
    snapshot_mode(1);
    for(unsigned n=0;n<80;n++){
        W address=(n*31817)%(RAM-8);
        wb(BASE+address,n+3);
        wb(BASE+1024,n+17);
        B *prior=scene;
        W value=prior[1024];
        capture_snapshot(n%3!=0);
        if(n%3)assert(scene==prior&&prior[1024]==value);
        present_snapshot();
        assert(!memcmp(m.ram,scene,RAM));
    }
    snapshot_mode(0);
    m.cp[12]=1u<<29;
    m.f[19]=0x3fe00000;m.f[18]=0;
    assert(fd(18)==0.5);
    sf(2,1.25f);sf(4,-2.f);step(pc,0x46041182);
    assert(fs(6)==-2.5f);
    m.cp[12]=0;m.count=0xfffffff0;m.checked_count=m.count;
    m.vi_at=0x20000;m.cp[11]=11;
    tick();assert(m.event==11);
    m.count=11;tick();assert(m.cp[13]&0x8000);
    m.r[2]=11;step(pc,0x40825800);
    m.count++;tick();assert(!(m.cp[13]&0x8000));
    rom_size=0x2000000;put(rom+rom_size-4,0xabcdef98);
    assert(readio(0x11fffffc)==0xabcdef98&&readio(0x12000000)==0);
    writeio(0x4600000,0x1000);writeio(0x4600004,0x11fffffc);
    writeio(0x460000c,3);
    assert(rw(0x1000)==0xabcdef98);
    writeio(0x4600004,0x08007ffc);writeio(0x4600008,3);
    writeio(0x4600000,0x1100);writeio(0x460000c,3);
    assert(rw(0x1100)==0xabcdef98&&dirty[0x1100/PAGE]);
    m.delay=pc+16;ww(pc+4,0);ww(pc+16,0x08000400);ww(pc+20,0);
    m.count=0xfffffff0;m.event=4;jump_pair(pc);
    assert(m.count==0&&m.delay==pc+16);
    m.event=40;ww(pc+20,1);jump_pair(pc);
    assert(m.count==0);
    ww(0x4000,0x5000);ww(0x4004,1);ww(0x4008,2);
    for(int i=0;i<3;i++)ww(0x400c+i*4,0x6000);
    wh(0x6000,1);wh(0x5000,512);wh(0x5080,-512);
    assert(photo(0x4000,32));
    assert(rh(0x5000)==(24*0x842+1)&&rh(0x5010)==(8*0x842+1));
    assert(rh(0x51fe)==(16*0x842+1)&&dirty[0x51]);
    ww(0x4000,RAM-16);
    assert(!photo(0x4000,32)&&!photo(RAM-4,32));
    puts("CPU tests OK");
}
