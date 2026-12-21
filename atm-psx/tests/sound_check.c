/* Headless register and timing checks without the frontend. */
#include "psx.h"
#include <assert.h>
void run_cpu(W until){m.cycle=until;}
int sector(W lba,B *dst){(void)lba;(void)dst;return 0;}
static void reg(W a,W v){io_write(0x1f800000+a,v,2);}
static Stream frame;
int main(void){
    out=&frame;
    m.ticklen=564480;
    reg(0x1da6,65535);
    for(W i=0;i<5;i++)reg(0x1da8,0x1234+i);
    assert(m.spu_ptr==2&&m.spu[0]==0x38&&m.spu[1]==0x12);
    reg(0x1da6,0x200);
    reg(0x1da8,0x0700); /* loop start, end, repeat, filter zero */
    for(W i=0;i<7;i++)reg(0x1da8,0xf1f1);
    reg(0x1c00,0x3fff);reg(0x1c02,0);
    reg(0x1c04,4096);reg(0x1c06,0x200);reg(0x1c08,15);
    reg(0x1d80,0x3fff);reg(0x1d82,0x3fff);
    reg(0x1da4,0x201);reg(0x1daa,0xc040);
    m.mask=512;reg(0x1d88,1);
    tick(0);
    assert(m.active==1&&m.endx==1&&m.spu_irq==64&&(m.irq&512));
    assert(frame.samples==735);
    /* Check alternating nibbles after the envelope reaches full volume. */
    assert(frame.pcm[30]==4093&&frame.pcm[32]==-4096);
    for(W i=0;i<735;i++)assert(frame.pcm[2*i+1]==0);
    reg(0x1daa,0xc000);reg(0x1d8c,1);
    m.ticklen=677376;tick(0);
    assert(!m.spu_irq&&!m.active&&frame.samples==882&&frame.pcm[1762]==0);
    /* Verify odd 8-byte-aligned ADPCM block start (0x203 = 0x1018 bytes). */
    reg(0x1da6,0x202);
    for(W i=0;i<8;i++)reg(0x1da8,0);
    reg(0x1da6,0x203);
    reg(0x1da8,0x0700);
    for(W i=0;i<7;i++)reg(0x1da8,0xf1f1);
    m.ticklen=564480;
    reg(0x1c06,0x203);reg(0x1c08,15);reg(0x1c0e,0x203);
    reg(0x1daa,0xc000);reg(0x1d88,1);
    tick(0);
    assert(m.active==1&&frame.samples==735&&frame.pcm[30]==4093&&frame.pcm[32]==-4096);
    reg(0x1d8c,1);m.active=0;
    m.cd.mode=0xa0;m.cd.data_pos=2060;
    io_write(0x1f801803,128,1);
    io_write(0x1f801800,1,1);
    io_write(0x1f801803,7,1);
    assert(io_read(0x1f801800,1)&64);
    m.cd.data_pos=2340;
    assert(!(io_read(0x1f801800,1)&64));
    puts("SPU ADPCM, IRQ, loop, release, stereo, PAL/NTSC and raw CD FIFO OK");
}
