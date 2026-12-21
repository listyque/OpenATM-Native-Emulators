/* RSP audio ABI1. Keep samples in host order, DMA and state in guest order.
 * Command fields checked against parallel-n64 bf4c214e13876b0e2b3c87eb7465712708abbfae
 * (mupen64plus-rsp-hle/src/alist_audio.c). FIR taps come from the task. */
#pragma once
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif
typedef int16_t Sample;
typedef struct { I gain,goal,rate,phase; } Voice;
typedef struct { Voice channel[2]; Sample send[2]; } Envelope;
static struct {
    Sample buf[2048],book[256],fir[256];
    W src,odd,dst[4],count,loop;
    int narrow_fir;
    Envelope env;
} dsp;
static Sample clamp16(I v){return v>32767?32767:v< -32768?-32768:v;}
static Sample q15(Sample a,Sample b){return clamp16((a*b+16384)>>15);}
static void accumulate(Sample *dst,const Sample *src,const Sample *gain){
#ifdef __ARM_NEON
    int16x8_t a=vqrdmulhq_s16(vld1q_s16(src),vld1q_s16(gain));
    vst1q_s16(dst,vqaddq_s16(vld1q_s16(dst),a));
#else
    for(int k=0;k<8;k++)dst[k]=clamp16(dst[k]+q15(src[k],gain[k]));
#endif
}
static void envelope(W addr,W flags,W n){
    Envelope e=dsp.env;
    if(flags&1){
        for(int i=0;i<2;i++)e.channel[i].phase=(I)((W)(e.channel[i].gain>>16)*e.channel[i].rate);
    }else{
        for(W c=0;c<2;c++){
            W p=addr+c*16;
            e.channel[c]=(Voice){rw(BASE+p),rw(BASE+p+4),rw(BASE+p+8),rw(BASE+p+12)};
            e.send[c]=rh(BASE+addr+32+2*c);
        }
    }
    for(W i=0;i<n;i+=8){
        for(W c=0;c<2;c++){
            Voice *v=&e.channel[c];
            Sample g[2][8];
            S step=0;
            if(v->gain!=v->goal){
                v->phase=(I)(((S)v->phase*v->rate)>>16);
                step=((S)v->phase-v->gain)>>3;
            }
            if(!step){
                Sample dry=q15(v->gain>>16,e.send[0]),wet=q15(v->gain>>16,e.send[1]);
                for(W j=0;j<8;j++){g[0][j]=dry;g[1][j]=wet;}
            }else for(W j=0;j<8;j++){
                S next=v->gain+step;
                if((step>0&&next>=v->goal)||(step<0&&next<=v->goal)){
                    next=v->goal;step=0;
                }
                v->gain=(I)next;
                g[0][j]=q15(v->gain>>16,e.send[0]);
                g[1][j]=q15(v->gain>>16,e.send[1]);
            }
            for(W k=0;k<((flags&8)?2u:1u);k++)
                accumulate(dsp.buf+dsp.dst[2*k+c]+i,dsp.buf+dsp.src+i,g[k]);
        }
    }
    for(W c=0;c<2;c++){
        W p=BASE+addr+c*16;
        Voice v=e.channel[c];
        ww(p,v.gain);ww(p+4,v.goal);ww(p+8,v.rate);ww(p+12,v.phase);
        wh(BASE+addr+32+c*2,e.send[c]);
    }
}
static B sample_byte(W i){return (W)(uint16_t)dsp.buf[i/2]>>((1-(i&1))*8);}
static void decode(W addr,W flags,W in,W out,W n){
    Sample *d=dsp.buf+out;
    W last=(flags&2)?dsp.loop:addr;
    for(W i=0;i<16;i++)d[i]=(flags&1)?0:rh(BASE+last+2*i);
    for(W i=0;i<n;i+=16){
        W h=sample_byte(in++),shift=h>>4;
        const Sample *b=dsp.book+16*(h&15);
        for(W part=0;part<2;part++){
            I residual[8];
            const I scale=1<<(shift>12?12:shift);
            for(W k=0;k<8;k++){
                W packed=sample_byte(in+k/2);
                I nib=(packed>>((1-(k&1))*4))&15;
                residual[k]=((nib^8)-8)*scale;
                S y=(S)b[k]*d[14]+(S)b[k+8]*d[15]+residual[k]*2048;
                for(W j=0;j<k;j++)y+=(S)b[7+k-j]*residual[j];
                d[16+k]=clamp16(y>>11);
            }
            in+=4;d+=8;
        }
    }
    for(W i=0;i<16;i++)wh(BASE+addr+2*i,d[i]);
}
static int resample(W addr,W flags,W pitch,W n){
    if(dsp.src<4||(flags&2))return 0;
    W p=dsp.src-4;
    W frac=(flags&1)?0:rh(BASE+addr+8);
    if(p+4+((frac+n*pitch)>>16)>2048)return 0;
    for(W i=0;i<4;i++)dsp.buf[p+i]=(flags&1)?0:rh(BASE+addr+2*i);
    for(W i=0;i<n;i+=8){
        Sample tmp[8];
        for(W j=0;j<8;j++){
            Sample *t=dsp.fir+4*(frac>>10);
            if(dsp.narrow_fir){
                I sum=16384;
                for(W k=0;k<4;k++)sum+=dsp.buf[p+k]*t[k];
                tmp[j]=clamp16(sum>>15);
            }else{
                S sum=16384;
                for(W k=0;k<4;k++)sum+=dsp.buf[p+k]*t[k];
                tmp[j]=clamp16(sum>>15);
            }
            frac+=pitch;p+=frac>>16;frac&=65535;
        }
        memcpy(dsp.buf+dsp.dst[0]+i,tmp,sizeof tmp);
    }
    for(W i=0;i<4;i++)wh(BASE+addr+2*i,dsp.buf[p+i]);
    wh(BASE+addr+8,frac);
    return 1;
}
static int audio_list(W data,W size){
    W u=word(m.sp+0xfd8)&0xffffff;
    if(!m.audios)memset(&dsp,0,sizeof dsp);
    if(u>RAM-0x2c0||word(m.sp+0xfdc)<0x2c0||word(m.ram+u)!=1||
       word(m.ram+u+40)!=0x1e24138c||word(m.ram+u+48)!=0xf0000f00)return -1;
    if(size>65536||(size&7)||data>RAM-size)return 0;
    // Sum of absolute coefficients times 32768 plus rounding must fit I.
    dsp.narrow_fir=1;
    for(W i=0;i<256;i+=4){
        W norm=0;
        for(W j=i;j<i+4;j++){
            dsp.fir[j]=rh(BASE+u+0xc0+2*j);
            norm+=abs(dsp.fir[j]);
        }
        if(norm>65535)dsp.narrow_fir=0;
    }
    W seg[16]={0};
    for(W pos=0;pos<size;pos+=8){
        W a=word(m.ram+data+pos),b=word(m.ram+data+pos+4);
        W kind=a>>24,f=a>>16&255,x=a&65535,y=b>>16,z=b&65535;
        W addr=(b&0xffffff)+seg[y>>8&15],count=dsp.count;
        W n=((count+15)&~15u)/2,in=dsp.src,out=dsp.dst[0];
        Sample *buf=dsp.buf;
        if((kind==1||kind==3||kind==4||kind==5||kind==6||kind==11||kind==15)
            &&((b>>24&63)>=16||addr>=RAM))return 0;
        switch(kind){
        case 0:break;
        case 1:
            n=(count+31)/32*16;
            if(out+16+n>2048||2*in+9*(n/16)>4096||addr>RAM-32||dsp.loop>RAM-32)return 0;
            decode(addr,f,in*2+dsp.odd,out,n);
            break;
        case 2:
            n=((z&4095)+15)&~15u;
            if(x+n>4096||(x&1))return 0;
            memset(buf+x/2,0,n);break;
        case 3:
            if(addr>RAM-80||in+n>2048)return 0;
            for(W j=0;j<((f&8)?4u:2u);j++)if(dsp.dst[j]+n>2048)return 0;
            envelope(addr,f,n);break;
        case 4:case 6:{
            W start=(kind==4?in:out)&~3u;
            n=(count+7)/8*4;addr&=~7u;
            if(start+n>2048||n*2>RAM-addr)return 0;
            if(kind==4){
                for(W i=0;i<n;i++)buf[start+i]=rh(BASE+addr+2*i);
            }else{
                changed(addr,2*n);
                for(W i=0;i<n;i++){
                    uint16_t s=__builtin_bswap16((uint16_t)buf[start+i]);
                    memcpy(m.ram+addr+2*i,&s,2);
                }
            }
            break;
        }
        case 5:
            if(addr>RAM-32||out+n>2048||!resample(addr,f,x*2,n))return 0;
            break;
        case 7:if((y>>8&63)>=16)return 0;seg[y>>8&15]=b&0xffffff;break;
        case 8:
            if(f&8){dsp.dst[1]=x/2;dsp.dst[2]=y/2;dsp.dst[3]=z/2;}
            else{dsp.src=x/2;dsp.odd=x&1;dsp.dst[0]=y/2;dsp.count=z;}
            break;
        case 9:{
            Voice *v=&dsp.env.channel[!(f&2)];
            if(f&8){dsp.env.send[0]=x;dsp.env.send[1]=z;}
            else if(f&4)v->gain=(I)(x<<16);
            else{v->goal=(I)(x<<16);v->rate=(I)b;}
            break;
        }
        case 10:
            n=(z+15)&~15u;
            if(x+n>4096||y+n>4096||((x|y)&1))return 0;
            for(W i=0;i<n;i+=16){
                Sample temp[8];memcpy(temp,buf+(x+i)/2,16);memcpy(buf+(y+i)/2,temp,16);
            }
            break;
        case 11:
            if(x>sizeof dsp.book||x>RAM-addr)return 0;
            for(W i=0;i<x/2;i++)dsp.book[i]=rh(BASE+addr+2*i);
            break;
        case 12:{
            n=(count+31)/32*16;
            if(y/2+n>2048||z/2+n>2048)return 0;
            Sample g[8];for(W j=0;j<8;j++)g[j]=x;
            for(W j=0;j<n;j+=8)accumulate(buf+z/2+j,buf+y/2+j,g);
            break;
        }
        case 13:
            if(out+2*n>2048||y/2+n>2048||z/2+n>2048)return 0;
            for(W i=0;i<n;i++){
                buf[out+2*i]=buf[y/2+i];buf[out+2*i+1]=buf[z/2+i];
            }
            break;
        case 15:dsp.loop=addr;break;
        default:return 0;
        }
    }
    return 1;
}
