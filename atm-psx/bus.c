#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "psx.h"
#ifdef __linux__
#include <sched.h>
cpu_set_t psx_child_mask;
#endif
Machine m;
W event_limit; /* CPU-owned, invalidated on side-effecting MMIO writes. */
B page_span[RAM/256];
#include "fastmem.h"
int profiling;
W jit_end_cycle, jit_cpi;
TickProfile prof;
int verbose;
/* Preserve elapsed scanlines across VBlank after a counter write.
 * Old snapshots have no phase, so retain their initial frame-relative read. */
static inline W timer1_count(W cycle){
    W elapsed=m.timer1_written?m.total+cycle-m.timer1_base:cycle;
    return (H)(elapsed/2150u);
}
#ifdef CORE
int pgxp_enabled;
#endif
Stream *out;
void fail(W pc,W code){
    if(!m.error)fprintf(stderr,"STOP pc=%08x op=%08x ra=%08x sp=%08x\n",pc,code,m.r[31],m.r[29]);
    m.error=1;
}
void emit(W w){
    if(out->len<MAX_GP)out->data[out->len++]=w;
    else fail(m.pc,w);
}
#include "spu.h"
#define cd m.cd
static W decimal(B x){return 10*(x>>4)+(x&15);}
static B bcd(W x){return ((x/10)<<4)|(x%10);}
static void reply(W id,W n){
    cd.flags=id;cd.pos=0;cd.len=n;
    if(cd.enable&id)m.irq|=4;
    if(verbose>=2)
        fprintf(stderr,"CD frame=%u %u cmd=%x lba=%u status=%x\n",m.frame,id,cd.command,cd.lba,cd.reply[0]);
}
void cd_event(void){
    W time=m.total+m.cycle;
    B *p=cd.reply;
    if(cd.cmd_at){
        if((S)(time-cd.cmd_at)<0)return;
        cd.cmd_at=0;
        p[0]=cd.reading?0x22:cd.playing?0x82:2;
        if(cd.done){
            cd.done=0;reply(2,1);return;
        }
        W n=1;
        switch(cd.command){
        case 2:cd.reading=0;cd.lba=(decimal(cd.param[0])*60+decimal(cd.param[1]))*75+decimal(cd.param[2])-150;break;
        case 3:{
            W track=cd.np?decimal(cd.param[0]):0;
            if(track&&track<=cd.tracks)cd.lba=cd.start[track]-150;
            cd.reading=0;cd.playing=1;cd.play_at=time;break;}
        case 6:case 27:cd.playing=0;cd.reading=1;cd.read_at=time+225792;break;
        case 7:case 8:case 9:case 10:case 21:case 22:
            cd.playing=cd.reading=0;cd.done=1;cd.cmd_at=time+18000;break;
        case 14:cd.mode=cd.param[0];break;
        case 15:p[1]=cd.mode;p[2]=0;p[3]=1;p[4]=1;n=5;break;
        case 17:{
            W pos=cd.lba+150+(cd.playing?(time-cd.play_at)/451584:0),track=1;
            while(track<cd.tracks&&pos>=cd.start[track+1])track++;
            W rel=pos-cd.start[track];
            p[0]=bcd(track);p[1]=1;p[2]=bcd(rel/4500);p[3]=bcd(rel/75%60);p[4]=bcd(rel%75);
            p[5]=bcd(pos/4500);p[6]=bcd(pos/75%60);p[7]=bcd(pos%75);n=8;break;}
        case 19:p[1]=1;p[2]=bcd(cd.tracks?cd.tracks:1);n=3;break;
        case 20:{
            W track=decimal(cd.param[0]),pos=cd.start[track<100?track:0];
            p[1]=bcd(pos/4500);p[2]=bcd(pos/75%60);n=3;break;}
        }
        cd.np=0;reply(3,n);return;
    }
    if(!cd.reading||(S)(time-cd.read_at)<0)return;
    cd.read_at=time+(cd.mode&128?225792:451584);
    int result=sector(cd.lba,cd.data);
    if(!result){fail(m.pc,cd.lba);return;}
    cd.lba++;
    if(result==2)return; /* XA audio is not a data-ready IRQ */
    /* Data IRQ follows a complete sector. */
    cd.data_pos=0;p[0]=0x22;reply(1,1);
}
static void dma(W c,W v){
    B *p=m.io+0x1080+16*c;
    W a=word(p)&0x1ffffc,b=word(p+4),n=(H)b;
    if(v&0x200)n*=b>>16;
    if(n>RAM/4){fail(m.pc,n);return;}
    if(verbose>=2)fprintf(stderr,"dma %u %x %x %x\n",c,a,b,v);
    if(c==6){
        while(n--){poke(a,n?(a-4)&0x1fffff:0xffffff);a-=4;}
    }else if(c==4){
        sync_spu();
        for(W i=0;i<n;i++){
            W val=ram(a+i*4);
            for(W j=0;j<4;j+=2){
                if(v&1)memcpy(m.spu+m.spu_ptr,(B*)&val+j,2);
                else memcpy((B*)&val+j,m.spu+m.spu_ptr,2);
                m.spu_ptr=(m.spu_ptr+2)&0x7ffff;
            }
            if(!(v&1))poke(a+i*4,val);
        }
        for(W i=0;i<16;i++)if(m.events[i][0]==0xf0000009&&m.events[i][1]==32)m.pending|=1u<<i;
    }else if(c==3){
        for(W i=0;i<n;i++,cd.data_pos+=4)
            poke(a+4*i,cd.data_pos<=sizeof cd.data-4?word(cd.data+cd.data_pos):0);
    }else if(c==2){
        if(v&0x400){
            m.lists++;
            for(W j=0;!(a&0x800000);j++){
                if(j>=65536){fail(m.pc,a);break;}
                W tag=ram(a);
                for(W i=1;i<=tag>>24;i++)emit(ram(a+i*4));
                a=tag&0xffffff;
            }
        }else if(v&1){
            m.transfers++;
            for(W i=0;i<n;i++)emit(ram(a+4*i));
        }
    }
#ifdef CORE
    if(c==2){
        extern void gp_progress(void);
        gp_progress();
    }
#endif
    p[11]&=~0x11;
    if(m.dma&(1u<<(16+c))){
        m.dma|=1u<<(24+c);
        if(m.dma&0x800000){m.irq|=8;m.dma|=0x80000000;}
    }
}
W io_read(W addr,int size){
    if((addr&65535)-0x1c00u<512)mix_barrier();
    if((addr>>16)!=0x1f80)return 0;
    H a=addr;
    if(verbose>=3)fprintf(stderr,"R %04x %x\n",a,m.pc);
    switch(a){
    case 0x1800:return cd.index|0x10|(!cd.np?8:0)|(cd.pos<cd.len?32:0)|((m.io[0x1803]&128)&&cd.data_pos<(cd.mode&32?2340u:2048u)?64:0);
    case 0x1801:return cd.pos<cd.len?cd.reply[cd.pos++]:0;
    case 0x1802:return cd.data_pos<sizeof cd.data?cd.data[cd.data_pos++]:0;
    case 0x1803:return 0xe0|(cd.index&1?cd.flags:cd.enable);
    case 0x1040:
        /* Finish the transfer on consumption. Early IRQ acknowledgement
         * during the byte shift must not swallow the following pad ACK. */
        if(m.sio_stat&2 && m.sio_pos && m.sio_pos<5 && (m.sio_ctrl&0x1000)){
            m.sio_stat|=0x200;m.irq|=128;
        }
        m.sio_stat&=~2;return m.sio_data;
    case 0x1044:return 5|m.sio_stat;
    case 0x1070:return m.irq;
    case 0x1074:return m.mask;
    case 0x10f4:return m.dma;
    case 0x1100:return (H)m.cycle;
    case 0x1120:{
        W t=m.total+m.cycle-m.timer;
        return (H)(t/((word(m.io+0x1124)&512)?8:1));}
    case 0x1110:return timer1_count(m.cycle);
    case 0x1824:return 0x8004ffff;
    case 0x1814:return 0x1e802000|(m.mode&63)<<17|(m.frame<<31)|(m.draw[1]&2047);
    case 0x1da8:{
        H v;memcpy(&v,m.spu+m.spu_ptr,2);m.spu_ptr=(m.spu_ptr+2)&0x7ffff;return v;}
    case 0x1dae:return (port(0x1daa)&63)|m.spu_irq;
    case 0x1d9c:case 0x1d9e:sync_spu();return m.endx>>((a&2)*8);
    }
    if(a>=0x1c00&&a<0x1d80&&(a&15)==12)sync_spu();
    W v=0;memcpy(&v,m.io+(a&-size),size);return v;
}
uint64_t io_read_pure(W addr,int size,W rem){
    if(verbose>=3)return 0;
    addr&=0x1fffffff;
    if((addr>>16)!=0x1f80)return 0;
    H a=addr;
    W cyc=jit_end_cycle-rem*jit_cpi;
    switch(a){
    case 0x1800:return (1ULL<<32)|(W)(cd.index|0x10|(!cd.np?8:0)|(cd.pos<cd.len?32:0)|((m.io[0x1803]&128)&&cd.data_pos<(cd.mode&32?2340u:2048u)?64:0));
    case 0x1803:return (1ULL<<32)|(W)(0xe0|(cd.index&1?cd.flags:cd.enable));
    case 0x1070:return (1ULL<<32)|(W)m.irq;
    case 0x1074:return (1ULL<<32)|(W)m.mask;
    case 0x10f4:return (1ULL<<32)|(W)m.dma;
    case 0x1100:return (1ULL<<32)|(W)(H)cyc;
    case 0x1110:return (1ULL<<32)|timer1_count(cyc);
    case 0x1120:{W t=m.total+cyc-m.timer;return (1ULL<<32)|(W)(H)(t/((word(m.io+0x1124)&512)?8:1));}
    case 0x1824:return (1ULL<<32)|0x8004ffffu;
    case 0x1814:return (1ULL<<32)|(W)(0x1e802000u|(m.mode&63)<<17|(m.frame<<31)|(m.draw[1]&2047));
    case 0x1dae:return (1ULL<<32)|(W)((port(0x1daa)&63)|m.spu_irq);
    case 0x1124:{W v=0;memcpy(&v,m.io+(a&-size),size);return (1ULL<<32)|v;}
    }
    return 0;
}
void io_write(W addr,W v,int size){
    event_limit=0;
    if((addr>>16)!=0x1f80)return;
    H a=addr;
    if(verbose>=2&&a>=0x1000)fprintf(stderr,"W %04x %x @%x\n",a,v,m.pc);
    if(a>=0x1c00&&a<0x1e00){
        sync_spu();
        memcpy(m.io+(a&-size),&v,size);
        spu_write(a,v);
        if(size==4)spu_write(a+2,v>>16);
        return;
    }
    /* The interrupt acknowledge register shares the address of BFRD. */
    if(a!=0x1803||!cd.index)memcpy(m.io+(a&-size),&v,size);
    if(a>=0x1080&&a<0x10f0&&(a&15)==8&&(v&0x1000000)){
        uint64_t at=profiling?profile_ns():0;
        dma((a>>4)&7,v);
        if(profiling)prof.dma+=profile_ns()-at;
        return;
    }
    switch(a){
    case 0x104a:
        m.sio_ctrl=v;
        if(!(v&2))m.sio_pos=0;
        if(v&16)m.sio_stat&=~0x280;
        if(v&64)m.sio_stat=0;
        break;
    case 0x1040:{
        if(m.sio_ctrl&0x2000||(!m.sio_pos&&(B)v!=1)){
            m.sio_data=255;m.sio_stat=2;break;
        }
        W p=m.sio_pos++;
        m.sio_data=p==1?0x41:p==2?0x5a:p==3?(B)~m.buttons:p==4?(B)(~m.buttons>>8):255;
        m.sio_stat=2;
        if(p<4 && !(m.sio_ctrl&0x1000))m.sio_stat|=128;
        break;}
    case 0x1070:m.irq&=v;break;
    case 0x1074:m.mask=v&2047;break;
    case 0x10f4:case 0x10f6:
        if(a==0x10f6)v=(v<<16)|(H)m.dma;
        else if(size==2)v=(H)v|(m.dma&0xff0000);
        m.dma=(m.dma&~v&0x7f000000)|(v&0xffffff);
        if(m.dma>>24)m.dma|=0x80000000;
        break;
    case 0x1110:case 0x1114:
        m.timer1_base=m.total+m.cycle-(a==0x1110?(H)v*2150u:0);
        m.timer1_written=1;
        break;
    case 0x1120:case 0x1124:case 0x1128:{
        W mode=word(m.io+0x1124),target=(H)word(m.io+0x1128),scale=(mode&512)?8:1;
        m.period=(mode&16)&&target?target*scale:0;
        m.timer=m.total+m.cycle-(a==0x1120?(H)v*scale:0);break;}
    case 0x1800:cd.index=v&3;break;
    case 0x1801:if(!cd.index){cd.command=(B)v;cd.cmd_at=m.total+m.cycle+3000;cd.done=0;}break;
    case 0x1802:
        if(!cd.index&&cd.np<16)cd.param[cd.np++]=v;
        if(cd.index==1)cd.enable=v&31;
        break;
    case 0x1803:
        if(cd.index==1){cd.flags&=~v;if(v&64)cd.np=0;}break;
    case 0x1810:emit(v);break;
    case 0x1814:
        if(v>>24==5)m.display=v;
        if(v>>24==8)m.mode=v;
        if(v>>24==0x10){W val=m.draw[v&7];memcpy(m.io+0x1810,&val,4);}
        break;
    }
}
int io_write_pure(W addr,W v,int size){
    if(verbose>=2)return 0;
    addr&=0x1fffffff;
    if((addr>>16)!=0x1f80)return 0;
    H a=addr;
    if(a==0x1800){
        memcpy(m.io+(a&-size),&v,size);
        cd.index=v&3;
        return 1;
    }
    if(a==0x1070){
        memcpy(m.io+(a&-size),&v,size);
        m.irq&=v;
        return 1;
    }
    if(a==0x1074){
        if(m.irq&(v&2047))return 0;
        memcpy(m.io+(a&-size),&v,size);
        m.mask=v&2047;
        return 1;
    }
    return 0;
}
void tick(W buttons){
    if(!m.frame){cd.enable=31;cd.data_pos=2340;}
    m.buttons=buttons;m.irq|=1;
    if(m.pad)poke(m.pad,0x4100|(~buttons<<16));
    out->len=0;m.gtes=m.lists=m.transfers=0;
#ifdef CORE
    out->pgxp_len=0;
    if(sgx_light)memset(&out->light,0,sizeof out->light);
#endif
    out->samples=0;
    for(W t=64*768;t<m.ticklen&&!m.error;t+=64*768){
        run_cpu(t);
        if((m.mask&512)&&(port(0x1daa)&64))sync_spu();
        else if(!(t%(192*768)))mix_submit();
    }
    run_cpu(m.ticklen);
    sync_spu();
    out->mode=m.mode;
    m.total+=m.cycle;m.cycle-=m.ticklen;
    m.frame++;
}
