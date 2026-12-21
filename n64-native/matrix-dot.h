/* Recognize straight-line dot products by data flow. Values 0..15
 * denote A, 16..31 B, and each next group of 16 denotes one product
 * or partial sum, indexed by the destination element. */
#pragma once
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif
enum { DOT_X=32, DOT_Y=48, DOT_Z=64, DOT_W=80, DOT_XY=96, DOT_XYZ=112, DOT_OUT=128 };
typedef struct {
    B code[215*4],value[32];
    W written,words;
} DotPlan;
static DotPlan dots[2];
static int decode_dot(DotPlan *plan,const B *p,int full){
    W n=full?215:44,start=full?3:0,end=n-(full?4:2);
    if(word(p+4*(n-2))!=0x03e00008||word(p+4*(n-1))!=(full?0x27bd0018:0))return 0;
    if(full&&(word(p)!=0x27bdffe8||word(p+4)!=0xf7b60010||word(p+8)!=0xf7b40008||
              word(p+4*end)!=0xd7b40008||word(p+4*end+4)!=0xd7b60010))return 0;
    B val[32];memset(val,255,sizeof val);
    W written=0,outputs=0;
    for(W i=start;i<end;i++){
        W op=word(p+4*i),t=op>>16&31,s=op>>11&31,d=op>>6&31;
        W off=(op&65535)/4,base=op>>21&31;
        if(op>>26==49){
            if((op&3)||off>=16||(base!=4&&base!=5)||(!full&&base==5&&off>=3))return 0;
            val[t]=off+(base==5?16:0);written|=1u<<t;
        }else if(op>>26==57){
            if(base!=6||(op&3)||off>=(full?16:3)||val[t]!=DOT_OUT+off)return 0;
            outputs|=1u<<off;
        }else{
            W a=val[s],b=val[t];
            if(a>b){W tmp=a;a=b;b=tmp;}
            if((op&0xffe0003f)==0x46000002){
                if(a>=16||b<16||b>=32||a/4!=(b&3))return 0;
                val[d]=DOT_X+16*(a/4)+(a&3)+(b&12);
            }else if((op&0xffe0003f)==0x46000000){
                if(a>=DOT_X&&a<DOT_Y&&b==a+16)val[d]=DOT_XY+a-DOT_X;
                else if(a>=DOT_Z&&a<DOT_W&&b==a+32)val[d]=DOT_XYZ+a-DOT_Z;
                else if(full&&a>=DOT_W&&a<DOT_XY&&b==a+32)val[d]=DOT_OUT+a-DOT_W;
                else if(!full&&a>=12&&a<16&&b==DOT_XYZ+a-12)val[d]=DOT_OUT+a-12;
                else return 0;
            }else return 0;
            written|=1u<<d;
        }
    }
    if(outputs!=(full?65535u:7u))return 0;
    if(full)written&=~(15u<<20); // restored LDC1 pairs
    memcpy(plan->value,val,32);memcpy(plan->code,p,4*n);
    plan->written=written;plan->words=n;
    return 1;
}
int dot_kind(W pc){
    W pos=pc-BASE;
    if(pos>RAM-44*4)return 0;
    const B *p=m.ram+pos;
    int full=word(p)==0x27bdffe8;
    if(full&&pos>RAM-215*4)return 0;
    DotPlan *plan=&dots[full];
    if((plan->words&&same_code(plan->code,p,4*plan->words))||decode_dot(plan,p,full))
        return full?DOT_MATRIX:DOT_VECTOR;
    return 0;
}
typedef float Dot4 __attribute__((vector_size(16)));
static inline Dot4 dot_load(const B *src){
#ifdef __ARM_NEON
    return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(src)));
#else
    return (Dot4){load_float(src),load_float(src+4),load_float(src+8),load_float(src+12)};
#endif
}
static inline Dot4 dot_mul(Dot4 a,float b){
#ifdef __ARM_NEON
    return vmulq_n_f32(a,b);
#else
    return a*b;
#endif
}
static inline Dot4 dot_add(Dot4 a,Dot4 b){
#ifdef __ARM_NEON
    return vaddq_f32(a,b);
#else
    return a+b;
#endif
}
static inline float dot_fmul_vfp(float a,float b){
#if defined(__arm__) && defined(__ARM_NEON)
    float r; __asm__("vmul.f32 %0,%1,%2":"=t"(r):"t"(a),"t"(b)); return r;
#else
    return a*b;
#endif
}
static inline float dot_fadd_vfp(float a,float b){
#if defined(__arm__) && defined(__ARM_NEON)
    float r; __asm__("vadd.f32 %0,%1,%2":"=t"(r):"t"(a),"t"(b)); return r;
#else
    return a+b;
#endif
}
static int run_dot(W pc,int full){
    DotPlan *plan=&dots[full];
    W n=plan->words,len=full?64:12;
    if(!n||(I)(m.event-m.count)<=(I)n||!(W)m.r[31]||!(m.cp[12]&(1u<<29)))return 0;
    W a=direct(m.r[4]),b=direct(m.r[5]),c=direct(m.r[6]),sp=direct((W)m.r[29]-16);
    if(a>RAM-64||b>RAM-len||c>RAM-len||((a|b|c)&3)||touches(c,len,pc-BASE,4*n))return 0;
    if(full&&(sp>RAM-16||(sp&7)||touches(sp,16,a,64)||touches(sp,16,b,len)||
              touches(sp,16,c,len)||touches(sp,16,pc-BASE,4*n)))return 0;
    // NEON flushes subnormals. Use VFP scalar IEEE-754 when any operand is outside [2^-40, 2^40].
    Dot4 v[36];
    for(W i=0;i<4;i++)v[i]=dot_load(m.ram+a+16*i);
    if(full)for(W i=0;i<4;i++)v[4+i]=dot_load(m.ram+b+16*i);
    else v[4]=(Dot4){load_float(m.ram+b),load_float(m.ram+b+4),load_float(m.ram+b+8),0};
    int use_neon=1;
    for(W i=0;i<(full?32u:20u);i++){
        W x;memcpy(&x,(B*)v+4*i,4);x&=0x7fffffff;
        if(x&&(x<0x2b800000||x>0x53800000)){use_neon=0;break;}
    }
    if(use_neon){
        for(W j=0;j<(full?4u:1u);j++){
            Dot4 r=v[4+j];
            v[8+j]=dot_mul(v[0],r[0]);v[12+j]=dot_mul(v[1],r[1]);
            v[16+j]=dot_mul(v[2],r[2]);
            v[20+j]=full?dot_mul(v[3],r[3]):v[3];
            v[24+j]=dot_add(v[8+j],v[12+j]);
            v[28+j]=dot_add(v[24+j],v[16+j]);
            v[32+j]=dot_add(v[28+j],v[20+j]);
        }
    }else{
        for(W j=0;j<(full?4u:1u);j++){
            Dot4 r=v[4+j];
            for(W k=0;k<4;k++){
                float p0=dot_fmul_vfp(v[0][k],r[0]);
                float p1=dot_fmul_vfp(v[1][k],r[1]);
                float p2=dot_fmul_vfp(v[2][k],r[2]);
                float p3=full?dot_fmul_vfp(v[3][k],r[3]):v[3][k];
                float s0=dot_fadd_vfp(p0,p1);
                float s1=dot_fadd_vfp(s0,p2);
                float s2=dot_fadd_vfp(s1,p3);
                v[8+j][k]=p0;v[12+j][k]=p1;v[16+j][k]=p2;v[20+j][k]=p3;
                v[24+j][k]=s0;v[28+j][k]=s1;v[32+j][k]=s2;
            }
        }
    }
    if(full){
        wd(BASE+sp,pair(20));wd(BASE+sp+8,pair(22));
        m.r[29]=sx((W)m.r[29]);
    }
    for(W i=0;i<len;i+=4)store_float(m.ram+c+i,v[32+i/16][i/4%4]);
    changed(c,len);
    for(W mask=plan->written;mask;mask&=mask-1){
        W i=__builtin_ctz(mask),id=plan->value[i];
        sf(i,v[id/4][id%4]);
    }
    m.pc=(W)m.r[31];m.count+=n;
    return 1;
}
