#include "psx.h"
#ifdef CORE
int sgx_project,sgx_light;
/* One immutable lighting context per stream. Only exact output-colour
 * matches are candidates. A second matrix or material falls back to RGB. */
static void record_light(W rgb,W fn,W j,W source){
    LightFrame *l=&out->light;
    W material=m.d[6]&0xffffff;
    int cue=fn==16||fn==42;
    S weight=(I)m.d[8];
    if((W)weight>4096)return;
    if(!l->valid){
        memcpy(l->c,m.c+8,sizeof l->c);l->valid=1;
    }
    if(memcmp(l->c+13,m.c+21,12))return;
    if(!cue){
        if(l->valid==1){
            memcpy(l->c,m.c+8,52);l->material=material;l->valid=2;
        }
        if(l->material!=material||memcmp(l->c,m.c+8,52))return;
    }
    W key=rgb&0xffffff;
    LightVertex *p=l->slot+light_hash(key);
    p->key=key;
    if(cue){
        p->x=(B)source;p->y=(B)(source>>8);p->z=(B)(source>>16);
        p->kind=-1-weight;
    }else{
        p->x=m.d[2*j];p->y=m.d[2*j]>>16;p->z=m.d[2*j+1];
        p->kind=fn==30||fn==32?1:fn==27||fn==63?2:3+weight;
    }
}
/* Store only value copies. The guest can replace every register before draw. */
static void source_record(W n,W xy,W z,W q){
    if(n==out->pgxp_len)return;
    const W *c=m.c;
    ProjectInput *p=out->input+n;
    p->xyz[0]=xy;p->xyz[1]=xy>>16;p->xyz[2]=z;p->xyz[3]=1;
    memcpy(p->rot,c,12);
    p->tx=c[5];p->ty=c[6];p->ox=c[24];p->oy=c[25];p->q=q;
    out->pgxp[n].source=1;
}
static inline __attribute__((always_inline)) void pgxp_record(W sxy,L sxf,L syf,S x,S y){
    W n=out->pgxp_len;
    if(__builtin_expect(pgxp_enabled&&n<MAX_PGXP&&(W)(x+1023)<2046u&&(W)(y+1023)<2046u,1)){
        out->pgxp[n].key=sxy;out->pgxp[n].source=0;
        out->pgxp[n].sub=(B)((((W)(syf>>13)&7u)<<3)|((W)(sxf>>13)&7u));
        out->pgxp_len=n+1;
    }
}
#endif
#ifndef GTE_SCALAR
W projection_changed=1;
#endif
#define D m.d
#define C m.c
#ifdef GTE_PROFILE
#include "tests/vertices.h"
#endif
static inline S sat(L v,S lo,S hi,W bit){
    if(v<lo||v>hi){C[31]|=1u<<bit;return v<lo?lo:hi;}
    return v;
}
W from_gte(W n){
    if(n==15)return D[14];
    if(n==28||n==29){
        W color=0;
        for(int i=0;i<3;i++){S v=(I)D[9+i]>>7;color|=(v<0?0:v>31?31:v)<<(5*i);}
        return color;
    }
    if(n==1||n==3||n==5||(n>=8&&n<12))return (I)D[n];
    if(n==7||(n>=16&&n<20))return (H)D[n];
    return D[n];
}
void to_gte(W n,W value){
    if(n==15){D[12]=D[13];D[13]=D[14];D[14]=value;}
    if(n==28)for(W i=0;i<3;i++)D[9+i]=((value>>(5*i))&31)*128;
    if(n==30){W v=(S)value<0?~value:value;D[31]=v?__builtin_clz(v):32;}
    if(n!=31)D[n]=value;
}
static inline void vector(W id,S v[3]){
    if(id==3)for(int j=0;j<3;j++)v[j]=(I)D[9+j];
    else {v[0]=(I)D[id*2];v[1]=(I)(D[id*2]>>16);v[2]=(I)D[id*2+1];}
}
static inline void mac(W i,L v,int shift,S lo){
    if((uint64_t)v+(1ULL<<43)>=(1ULL<<44))C[31]|=1u<<((v<0?27:30)-i);
    D[25+i]=v>>shift;D[9+i]=sat((S)D[25+i],lo,32767,24-i);
}
#if defined(__arm__) && !defined(GTE_SCALAR)
static inline __attribute__((always_inline)) S sat_ir(S v,S lo,W bit,W *flag){
    S r;
    if(lo)__asm__("ssat %0,#16,%1":"=r"(r):"r"(v));
    else __asm__("usat %0,#15,%1":"=r"(r):"r"(v));
    if(r!=v)*flag|=1u<<bit;
    return r;
}
static inline __attribute__((always_inline)) S sat_s11(S v,W bit,W *flag){
    S r;
    __asm__("ssat %0,#11,%1":"=r"(r):"r"(v));
    if(r!=v)*flag|=1u<<bit;
    return r;
}
static inline __attribute__((always_inline)) S sat_u8(S v,W bit,W *flag){
    S r;
    __asm__("usat %0,#8,%1":"=r"(r):"r"(v));
    if(r!=v)*flag|=1u<<bit;
    return r;
}
static inline __attribute__((always_inline)) W sat_u16_64(L v,W bit,W *flag){
    if((uint64_t)v>65535ULL){*flag|=1u<<bit;return v<0?0:65535;}
    return (W)v;
}
static inline __attribute__((always_inline)) S sat_ir0(S v,W *flag){
    if((W)v>4096u){*flag|=1u<<12;return v<0?0:4096;}
    return v;
}
static inline __attribute__((always_inline)) S local_mac(L sum,int shift,S lo,W i,W *flag,S *value){
    if((W)((S)(sum>>32)+2048)>=4096u)*flag|=1u<<((sum<0?27:30)-i);
    *value=(S)(sum>>shift);
    return sat_ir(*value,lo,24-i,flag);
}
static inline __attribute__((always_inline)) S mac_f(W i,L v,int shift,S lo,W *flag){
    S mv,ir=local_mac(v,shift,lo,i,flag,&mv);
    D[25+i]=mv;D[9+i]=ir;
    return ir;
}
/* Packed signed halfword MACs retain the full translation term and the
 * wide result used for FLAG. Avoid extracting nine coefficients per point. */
#define DOT(acc,half,a,b) __asm__("smlal" half " %Q0,%R0,%1,%2" : "+&r"(acc) : "r"(a),"r"(b))
static int live_projection;
/* Keep the two lighting transforms in local values. Only the last
 * vector can publish MAC/IR. Earlier vectors still contribute RGB and
 * saturation flags. Signed DSP products must retain all 44 bits. */
typedef struct { S ir[3],mac[3]; } LocalVector;
static W live_lights,live_matrices,live_skipped,live_rows,live_dead,live_cues,live_reused;
static inline __attribute__((always_inline)) LocalVector local_matrix(
    W matrix,W add,W xy,W z,int shift,S lo,W *flag,W skip){
    const W *rot=C+8*matrix;
    LocalVector r={{0},{0}};
    L x=0,y=0,d=0;
    if(add!=3){
        x=(L)(S)C[8*add+5]*4096;
        y=(L)(S)C[8*add+6]*4096;
        d=(L)(S)C[8*add+7]*4096;
    }
    if(!(skip&1)){
        DOT(x,"d",xy,rot[0]);DOT(x,"bb",z,rot[1]);
        r.ir[0]=local_mac(x,shift,lo,0,flag,r.mac);
    }
    if(!(skip&2)){
        DOT(y,"bt",xy,rot[1]);DOT(y,"tb",xy,rot[2]);DOT(y,"bt",z,rot[2]);
        r.ir[1]=local_mac(y,shift,lo,1,flag,r.mac+1);
    }
    if(!(skip&4)){
        DOT(d,"d",xy,rot[3]);DOT(d,"bb",z,rot[4]);
        r.ir[2]=local_mac(d,shift,lo,2,flag,r.mac+2);
    }
    return r;
}
static inline __attribute__((always_inline)) void publish_local(const LocalVector *v,W dead){
    for(W i=0;i<3;i++){
        if(!(dead&(1u<<(25+i))))D[25+i]=v->mac[i];
        if(!(dead&(1u<<(9+i))))D[9+i]=v->ir[i];
    }
}
static inline __attribute__((always_inline)) void transform_f(W matrix,W vec,W add,int shift,S lo,W *flag){
    W xy=vec==3?(H)D[9]|(D[10]<<16):D[2*vec];
    W z=vec==3?D[11]:D[2*vec+1];
    LocalVector r=local_matrix(matrix,add,xy,z,shift,lo,flag,0);
    publish_local(&r,0);
}
static inline void transform(W matrix,W vec,W add,int shift,S lo){
    W flag=C[31];
    transform_f(matrix,vec,add,shift,lo,&flag);
    C[31]=flag;
}
/* 512-byte normalized reciprocal table + 1 Newton-Raphson refinement step
 * matches (((uint64_t)h << 17) / z + 1) >> 1 across all 16-bit h < 2*z. */
static const H rec[256]={
32704,32577,32451,32326,32201,32078,31956,31835,31714,31595,31476,31359,31242,31126,31011,30897,
30783,30671,30559,30448,30338,30229,30120,30012,29905,29799,29694,29589,29485,29382,29279,29177,
29076,28976,28876,28777,28679,28581,28484,28387,28292,28197,28102,28008,27915,27822,27730,27639,
27548,27458,27369,27280,27191,27103,27016,26929,26843,26757,26672,26588,26504,26420,26337,26255,
26173,26092,26011,25930,25850,25771,25692,25614,25536,25458,25381,25305,25228,25153,25078,25003,
24928,24855,24781,24708,24636,24564,24492,24420,24350,24279,24209,24139,24070,24001,23933,23865,
23797,23730,23663,23596,23530,23464,23399,23334,23269,23205,23140,23077,23014,22951,22888,22826,
22764,22702,22641,22580,22519,22459,22399,22339,22280,22221,22162,22104,22046,21988,21931,21873,
21816,21760,21704,21648,21592,21536,21481,21426,21372,21317,21263,21210,21156,21103,21050,20997,
20945,20893,20841,20789,20738,20687,20636,20585,20535,20485,20435,20385,20336,20286,20237,20189,
20140,20092,20044,19996,19949,19901,19854,19807,19761,19714,19668,19622,19576,19531,19485,19440,
19395,19350,19306,19262,19217,19173,19130,19086,19043,19000,18957,18914,18872,18829,18787,18745,
18703,18662,18620,18579,18538,18497,18456,18416,18375,18335,18295,18255,18216,18176,18137,18098,
18059,18020,17982,17943,17905,17867,17829,17791,17753,17716,17678,17641,17604,17567,17531,17494,
17458,17421,17385,17349,17313,17278,17242,17207,17172,17137,17102,17067,17032,16998,16963,16929,
16895,16861,16827,16794,16760,16727,16693,16660,16627,16594,16561,16529,16496,16464,16432,16400
};
static inline __attribute__((always_inline)) W perspective(W h,W z){
    W shift=(W)__builtin_clz(z)-16u,zn=z<<shift,r0=rec[(zn>>7)&255u];
    S err=(S)((1u<<30)-zn*r0);
    W inv31=(r0<<16)+(W)(((L)r0*err)>>14);
    W q=(W)(((uint64_t)(h<<shift)*inv31)>>30);
    W twice=((h<<16)-q*z)*2u;
    return q+(twice>=z)+(twice>=3*z);
}
#else
static inline __attribute__((always_inline)) W perspective(W h,W z){return (((uint64_t)h<<17)/z+1)>>1;}
static inline L transform(W matrix,W vec,W add,int shift,S lo){
    S v[3];vector(vec,v);
    L sum=0;
    for(W i=0;i<3;i++){
        sum=add==3?0:(L)(S)C[8*add+5+i]*4096;
        for(W j=0;j<3;j++){
            W n=i*3+j;
            sum+=(I)(C[8*matrix+n/2]>>((n&1)*16))*v[j];
        }
        mac(i,sum,shift,lo);
    }
    return sum;
}
#endif
#if defined(__arm__) && !defined(GTE_SCALAR)
/* RTPS / RTPT ARMv7 fast paths with local FLAG accumulation and inlined math. */
static inline __attribute__((always_inline)) void project_xy(
    W xy,W zxy,int shift,S lo,W *flag,int no_flag,int no_cue){
    const W *rot=C;
    L x0=(L)(S)C[5]*4096,x1=(L)(S)C[6]*4096,x2=(L)(S)C[7]*4096;
    DOT(x0,"d",xy,rot[0]);DOT(x0,"bb",zxy,rot[1]);
    DOT(x1,"bt",xy,rot[1]);DOT(x1,"tb",xy,rot[2]);DOT(x1,"bt",zxy,rot[2]);
    DOT(x2,"d",xy,rot[3]);DOT(x2,"bb",zxy,rot[4]);
    S ir1,ir2;
    W depth;
    if(no_flag){
        S mv0=(S)(x0>>shift),mv1=(S)(x1>>shift),mv2=(S)(x2>>shift);
        if(lo){
            __asm__("ssat %0,#16,%1":"=r"(ir1):"r"(mv0));
            __asm__("ssat %0,#16,%1":"=r"(ir2):"r"(mv1));
        }else{
            __asm__("usat %0,#15,%1":"=r"(ir1):"r"(mv0));
            __asm__("usat %0,#15,%1":"=r"(ir2):"r"(mv1));
        }
        if(!no_cue){
            S ir3;
            if(lo)__asm__("ssat %0,#16,%1":"=r"(ir3):"r"(mv2));
            else __asm__("usat %0,#15,%1":"=r"(ir3):"r"(mv2));
            D[25]=mv0;D[26]=mv1;D[27]=mv2;
            D[9]=ir1;D[10]=ir2;D[11]=ir3;
        }
        L dz=x2>>12;
        depth=dz<0?0:dz>65535?65535:(W)dz;
    }else{
        ir1=mac_f(0,x0,shift,lo,flag);
        ir2=mac_f(1,x1,shift,lo,flag);
        mac_f(2,x2,shift,lo,flag);
        depth=sat_u16_64(x2>>12,18,flag);
    }
    D[16]=D[17];D[17]=D[18];D[18]=D[19];D[19]=depth;
    W h=(H)C[26],q=0x1ffff;
    if(h<2*depth)q=perspective(h,depth);
    else if(!no_flag)*flag|=1u<<17;
    L sxf=(S)C[24]+(L)ir1*q,syf=(S)C[25]+(L)ir2*q;
    S x,y;
    if(no_flag){
        __asm__("ssat %0,#11,%1":"=r"(x):"r"((S)(sxf>>16)));
        __asm__("ssat %0,#11,%1":"=r"(y):"r"((S)(syf>>16)));
    }else{
        x=sat_s11((S)(sxf>>16),14,flag);
        y=sat_s11((S)(syf>>16),13,flag);
    }
    W sxy=(H)x|((W)y<<16);
    D[12]=D[13];D[13]=D[14];D[14]=D[15]=sxy;
#ifdef CORE
    W n=out->pgxp_len;
    pgxp_record(sxy,sxf,syf,x,y);
    if(sgx_project&&shift==12&&lo==-32768)source_record(n,xy,zxy,q);
#endif
    if(!no_cue){
        L v=(S)C[28]+(L)(I)C[27]*q;
        D[24]=v;
        if(no_flag){
            S ir0=(S)(v>>12);
            D[8]=ir0<0?0:ir0>4096?4096:ir0;
        }else D[8]=sat_ir0((S)(v>>12),flag);
    }
}
static inline __attribute__((always_inline)) void project_fast(W i,int shift,S lo,W *flag){
#ifdef GTE_PROFILE
    observe(i,shift,lo);
#endif
    W xy=i==3?(H)D[9]|(D[10]<<16):D[2*i];
    W zxy=i==3?D[11]:D[2*i+1];
    project_xy(xy,zxy,shift,lo,flag,0,0);
}
static inline void project(W i,int shift,S lo){
    W flag=C[31];
    project_fast(i,shift,lo,&flag);
    C[31]=flag;
}
static inline __attribute__((always_inline)) void project_three_body(W *flag,int clipped,int replay,int no_flag,int no_cue){
    const W r0=C[0],r1=C[1],r2=C[2],r3=C[3],r4=C[4];
    const L t0=(L)(S)C[5]*4096,t1=(L)(S)C[6]*4096,t2=(L)(S)C[7]*4096;
    const W h=(H)C[26];
    const S ofx=(S)C[24],ofy=(S)C[25],dqa=(I)C[27],dqb=(S)C[28];
    W sxy[3];
    D[16]=D[19];
    for(int i=0;i<3;i++){
        W xy=D[2*i],z=D[2*i+1];
        L x0=t0,x1=t1,x2=t2;
        DOT(x0,"d",xy,r0);DOT(x0,"bb",z,r1);
        DOT(x1,"bt",xy,r1);DOT(x1,"tb",xy,r2);DOT(x1,"bt",z,r2);
        DOT(x2,"d",xy,r3);DOT(x2,"bb",z,r4);
        /* RTPT publishes only the third MAC/IR set. FLAG and both
         * FIFOs still accumulate effects from all three projections. */
        S ir1,ir2;
        W depth;
        if(no_flag){
            S a=(S)(x0>>12),b=(S)(x1>>12),c=(S)(x2>>12);
            __asm__("ssat %0,#16,%1":"=r"(ir1):"r"(a));
            __asm__("ssat %0,#16,%1":"=r"(ir2):"r"(b));
            if(i==2&&!replay&&!no_cue){
                S ir3;
                __asm__("ssat %0,#16,%1":"=r"(ir3):"r"(c));
                D[25]=a;D[26]=b;D[27]=c;
                D[9]=ir1;D[10]=ir2;D[11]=ir3;
            }
            L dz=x2>>12;
            depth=dz<0?0:dz>65535?65535:(W)dz;
        }else{
            S a,b,c;
            ir1=local_mac(x0,12,-32768,0,flag,&a);
            ir2=local_mac(x1,12,-32768,1,flag,&b);
            S ir3=local_mac(x2,12,-32768,2,flag,&c);
            if(i==2&&!replay){
                D[25]=a;D[26]=b;D[27]=c;
                D[9]=ir1;D[10]=ir2;D[11]=ir3;
            }
            depth=sat_u16_64(x2>>12,18,flag);
        }
        D[17+i]=depth;
        W q=0x1ffff;
        if(h<2*depth)q=perspective(h,depth);
        else if(!no_flag)*flag|=1u<<17;
        L sxf=ofx+(L)ir1*q,syf=ofy+(L)ir2*q;
        S x,y;
        if(no_flag){
            __asm__("ssat %0,#11,%1":"=r"(x):"r"((S)(sxf>>16)));
            __asm__("ssat %0,#11,%1":"=r"(y):"r"((S)(syf>>16)));
        }else{
            x=sat_s11((S)(sxf>>16),14,flag);
            y=sat_s11((S)(syf>>16),13,flag);
        }
        sxy[i]=(H)x|((W)y<<16);
#ifdef CORE
        if(!replay){
            W n=out->pgxp_len;
            pgxp_record(sxy[i],sxf,syf,x,y);
            if(sgx_project)source_record(n,xy,z,q);
        }
#endif
        /* With DQA zero all three depth cues (including FLAG) coincide. */
        if(no_cue||((clipped||!dqa)&&i!=2))continue;
        L v=dqb+(L)dqa*q;
        if(no_flag){
            if(i==2){
                S ir=(S)(v>>12);
                D[24]=v;D[8]=ir<0?0:ir>4096?4096:ir;
            }
        }else{
            S ir=sat_ir0((S)(v>>12),flag);
            if(i==2){D[24]=v;D[8]=ir;}
        }
    }
    D[12]=sxy[0];D[13]=sxy[1];D[14]=D[15]=sxy[2];
}
static inline void project_three_fast(W *flag){project_three_body(flag,0,0,0,0);}
static inline __attribute__((always_inline)) void local_light(W fn,S lo,W dead,W *flag){
    W count=(fn==22||fn==32||fn==63)?3:1;
    W rgb_out[3];
    for(W j=0;j<count;j++){
        LocalVector n=local_matrix(1,3,D[j*2],D[j*2+1],12,lo,flag,0);
        W xy=(H)n.ir[0]|((W)n.ir[1]<<16);
        LocalVector v=local_matrix(2,1,xy,n.ir[2],12,lo,flag,0);
        W rgb=D[6]&0xff000000;
        for(W i=0;i<3;i++){
            if(fn!=30&&fn!=32){
                L x=(L)v.ir[i]*(B)(D[6]>>(8*i))*16;
                if(fn==19||fn==22){
                    L delta=((L)(S)C[21+i]*4096-x)>>12;
                    if(delta>32767||delta< -32768){
                        *flag|=1u<<(24-i);
                        delta=delta<0?-32768:32767;
                    }
                    x+=(I)D[8]*delta;
                }
                v.ir[i]=local_mac(x,12,lo,i,flag,v.mac+i);
            }
            rgb|=(W)sat_u8(v.mac[i]>>4,21-i,flag)<<(8*i);
        }
        rgb_out[j]=rgb;
        if(j+1==count)publish_local(&v,dead);
    }
    if((dead&G_RGB)!=G_RGB){
        if(count==1){D[20]=D[21];D[21]=D[22];D[22]=rgb_out[0];}
        else memcpy(D+20,rgb_out,sizeof rgb_out);
    }
}
#undef DOT
static inline void project_three(void){
    W flag=C[31];
    project_three_fast(&flag);
    C[31]=flag;
}
#else
static inline void project(W i,int shift,S lo){
#ifdef GTE_PROFILE
    observe(i,shift,lo);
#endif
    L z=transform(0,i,0,shift,lo)>>12;
    D[16]=D[17];D[17]=D[18];D[18]=D[19];D[19]=sat(z,0,65535,18);
    W h=(H)C[26],q=0x1ffff;
    if(h<2*D[19])q=perspective(h,D[19]);
    else C[31]|=1<<17;
    L sxf=(S)C[24]+(L)(I)D[9]*q,syf=(S)C[25]+(L)(I)D[10]*q;
    S x=sat(sxf>>16,-1024,1023,14);
    S y=sat(syf>>16,-1024,1023,13);
    W sxy=(H)x|((W)y<<16);
    D[12]=D[13];D[13]=D[14];D[14]=D[15]=sxy;
#ifdef CORE
    pgxp_record(sxy,sxf,syf,x,y);
#endif
    L v=(S)C[28]+(L)(I)C[27]*q;
    D[24]=v;D[8]=sat(v>>12,0,4096,12);
}
#endif
#if defined(__arm__) && !defined(GTE_SCALAR)
/* One context shared by the working set. A hit must still advance both
 * FIFOs and OR the individual saturation flags into this instruction. */
typedef struct {
    W xy,z,epoch,flags;
    W ir[4],mac[4];
    W screen,depth,padding[2];
} Point;
static Point points[128] __attribute__((aligned(64)));
static W rotation[8],projection[5],epoch=1;
static void check_context(void){
    projection_changed=0;
    if(!memcmp(rotation,C,32)&&!memcmp(projection,C+24,20))return;
    memcpy(rotation,C,32);memcpy(projection,C+24,20);
    if(!++epoch){memset(points,0,sizeof points);epoch=1;}
}
static W attempts,hits,window_hits,window_left,start;
static int cache_mode,batch_rtpt;
static W clip_pairs,deferred,replayed;
static int lazy_flag,pending_flag;
static W recent_reads,backoff,avoided;
static struct { W d[6],rot[8],proj[5]; } saved_rtpt;
/* Only CTC2 can put a one in FLAG bit zero, and explicitly cancels the
 * pending operation. All GTE commands replace FLAG, killing the marker.
 * Never expose it at CFC2 or beyond the CPU slice. */
void gte_cancel_flag(void){pending_flag=0;}
void gte_commit_flag(void){
    if(!pending_flag)return;
    pending_flag=0;
    if(C[31]!=1)return;
    W regs[64],flag=0;
    memcpy(regs,D,sizeof m.d);memcpy(regs+32,C,sizeof m.c);
    memcpy(D,saved_rtpt.d,sizeof saved_rtpt.d);
    memcpy(C,saved_rtpt.rot,sizeof saved_rtpt.rot);
    memcpy(C+24,saved_rtpt.proj,sizeof saved_rtpt.proj);
    project_three_body(&flag,0,1,0,0);
    memcpy(D,regs,sizeof m.d);memcpy(C,regs+32,sizeof m.c);
    C[31]=flag|((flag&0x7f87e000u)?0x80000000u:0);
    replayed++;recent_reads++;
}
void projection_reset(void){
    live_projection=!getenv("ATM_PSX_NO_GTE_LIVE");
    live_cues=live_reused=0;
    live_lights=live_matrices=live_skipped=live_rows=live_dead=0;
    projection_changed=1;
    attempts=hits=window_hits=window_left=start=0;
    clip_pairs=deferred=replayed=pending_flag=0;
    recent_reads=backoff=avoided=0;
    lazy_flag=getenv("ATM_PSX_LAZY_FLAG")?(getenv("ATM_PSX_ALWAYS_LAZY")?2:1):0;
    batch_rtpt=!getenv("ATM_PSX_SINGLE_RTPT");
    cache_mode=getenv("ATM_PSX_CACHE")&&!getenv("ATM_PSX_NO_CACHE")?0:-1;
}
void projection_report(void){
    fprintf(stderr,"GTE_LIVE active=%d lights=%u matrices=%u skipped=%u rows=%u dead=%u cues=%u reused=%u\n",
            live_projection,live_lights,live_matrices,live_skipped,live_rows,live_dead,live_cues,live_reused);
    fprintf(stderr,"RTPT_LAZY active=%d deferred=%u replayed=%u eager=%u\n",lazy_flag,deferred,replayed,avoided);
    fprintf(stderr,"RTPT_CLIP pairs=%u\n",clip_pairs);
    fprintf(stderr,"PROJECTION lookups=%u hits=%u\n",attempts,hits);
}
static inline void cached_project(W i,int last){
    W xy=D[2*i],z=(H)D[2*i+1];
    W h=(xy^(xy>>16)^z*17)*2654435761u>>25;
    Point *p=points+h;
    attempts++;
    if(p->epoch==epoch&&p->xy==xy&&p->z==z){
        hits++;
        D[16]=D[17];D[17]=D[18];D[18]=D[19];D[19]=p->depth;
        to_gte(15,p->screen);
        if(last){memcpy(D+8,p->ir,16);memcpy(D+24,p->mac,16);}
        C[31]|=p->flags;
#ifdef CORE
        if(__builtin_expect(pgxp_enabled&&(p->padding[0]&0x100u)&&out->pgxp_len<MAX_PGXP,1)){
            W n=out->pgxp_len;
            out->pgxp[n].key=p->screen;out->pgxp[n].source=0;
            out->pgxp[n].sub=(B)p->padding[0];
            out->pgxp_len=n+1;
        }
#endif
        return;
    }
    W prior=C[31];C[31]=0;
    project(i,12,-32768);
    p->epoch=epoch;p->xy=xy;p->z=z;
    p->depth=D[19];p->screen=D[14];p->flags=C[31];
#ifdef CORE
    p->padding[0]=pgxp_enabled&&(W)((I)p->screen+1023)<2046u&&(W)((I)(p->screen>>16)+1023)<2046u&&out->pgxp_len?0x100u|out->pgxp[out->pgxp_len-1].sub:0;
#endif
    memcpy(p->ir,D+8,16);memcpy(p->mac,D+24,16);
    C[31]|=prior;
}
static inline int use_cache(void){
    if(cache_mode<0)return 0;
    if(window_left){window_left--;return cache_mode==0;}
    /* Probe on scene changes. Avoid filling a cache on animated models
     * where very few of the previous projected positions are reusable. */
    if(cache_mode==0&&attempts&&2*(hits-window_hits)<attempts-start){
        cache_mode=1;window_left=4095;return 0;
    }
    start=attempts;window_hits=hits;cache_mode=0;window_left=255;
    return 1;
}
#endif
#if defined(__arm__) && !defined(GTE_SCALAR)
/* DPCS and DPCT with SF=1. The input colour is a multiple of 4096,
 * so subtract after shifting. Test the far colour before subtracting
 * to avoid signed wrap. 4080*4096 + 32768*32768 fits in a signed word. */
static inline __attribute__((always_inline)) W cue_value(W source,S lo,W *flag,W dead){
    W rgb=D[6]&0xff000000;
    S weight=(I)D[8];
    if(!weight
#ifdef CORE
       &&!sgx_light
#endif
       &&(W)((S)C[21]+28672)<=61439u&&(W)((S)C[22]+28672)<=61439u&&(W)((S)C[23]+28672)<=61439u){
        if((dead&(G_MAC|G_IR))!=(G_MAC|G_IR)){
            for(int i=0;i<3;i++){
                S base=(B)(source>>(8*i))*16;
                if(!(dead&(1u<<(25+i))))D[25+i]=base;
                if(!(dead&(1u<<(9+i))))D[9+i]=base;
            }
        }
        return rgb|(source&0xffffff);
    }
    for(int i=0;i<3;i++){
        S base=(B)(source>>(8*i))*16,far=(S)C[21+i],delta;
        if(far<base-32768){delta=-32768;*flag|=1u<<(24-i);}
        else if(far>base+32767){delta=32767;*flag|=1u<<(24-i);}
        else delta=far-base;
        S value=base+((weight*delta)>>12);
        S ir=sat_ir(value,lo,24-i,flag);
        if(!(dead&(1u<<(25+i))))D[25+i]=value;
        if(!(dead&(1u<<(9+i))))D[9+i]=ir;
        rgb|=(W)sat_u8(value>>4,21-i,flag)<<(8*i);
    }
#ifdef CORE
    if(sgx_light)record_light(rgb,16,0,source);
#endif
    return rgb;
}
static inline __attribute__((always_inline)) void depth_color_f(W source,S lo,W *flag){
    W rgb=cue_value(source,lo,flag,0);
    D[20]=D[21];D[21]=D[22];D[22]=rgb;
}
static inline void live_cue(W fn,S lo,W *flag,W dead){
    if(fn==16){
        W rgb=cue_value(D[6],lo,flag,dead);
        D[20]=D[21];D[21]=D[22];D[22]=rgb;
        return;
    }
    /* DPCT uses one weight and far colour. Only RGB is input, CODE is
     * from RGBC. Evaluate the last point once with architectural writes,
     * then OR any extra flag bits from the two earlier colours. */
    W a=D[20]&0xffffff,b=D[21]&0xffffff,c=D[22]&0xffffff;
    W z=cue_value(c,lo,flag,dead);
    W x=a==c?z:cue_value(a,lo,flag,G_MAC|G_IR);
    W y=b==c?z:b==a?x:cue_value(b,lo,flag,G_MAC|G_IR);
    live_reused+=(a==c)+(b==c||b==a);
    D[20]=x;D[21]=y;D[22]=z;
}
static inline void depth_color(W source,S lo){
    W flag=C[31];
    depth_color_f(source,lo,&flag);
    C[31]=flag;
}
#endif
#ifdef CORE
/* Sample actual helper operands. At shutdown repeat the same register
 * copies with and without arithmetic, outside the measured frame window. */
typedef struct {W op,fast,d[32],c[32];} GteInput;
static GteInput *probe;
static W probes,seen;
void gte_probe_init(int on){
    free(probe);probe=on?calloc(2048,sizeof *probe):NULL;
    probes=seen=0;
}
static void gte_capture(W op,W fast){
    if(++seen%337||probes==2048)return;
    GteInput *p=probe+probes++;
    p->op=op;p->fast=fast;
    memcpy(p->d,D,sizeof p->d);memcpy(p->c,C,sizeof p->c);
}
void gte_probe_finish(void){
    if(!probe)return;
    GteInput *samples=probe;
    probe=NULL;
    W saved[64],count=m.gtes,dirty=projection_changed;
    int cache=cache_mode;
    cache_mode=-1;
    memcpy(saved,D,sizeof m.d);memcpy(saved+32,C,sizeof m.c);
    uint64_t times[2]={0};
    W sums[2]={0};
    for(W i=0;i<32;i++)for(W j=0;j<2;j++){
        W active=j^(i&1);
        uint64_t start=profile_ns();
        for(W k=0;k<probes;k++){
            GteInput *p=samples+k;
            memcpy(D,p->d,sizeof p->d);memcpy(C,p->c,sizeof p->c);
            if(active){
                if(p->fast)gte_fast(p->op);else gte(p->op);
            }
            __asm__ volatile("":::"memory");
            sums[active]+=D[14]^D[25]^C[31];
        }
        times[active]+=profile_ns()-start;
    }
    memcpy(D,saved,sizeof m.d);memcpy(C,saved+32,sizeof m.c);
    m.gtes=count;projection_changed=dirty;cache_mode=cache;
    fprintf(stderr,"PSX_GTE samples=%u count=%u calls=%u bypass_ns=%llu compute_ns=%llu checksum=%08x/%08x\n",
            probes,32*probes,seen,times[0],times[1],sums[0],sums[1]);
    free(samples);
}
#endif
static inline uint64_t gte_begin(W op,W fast){
    (void)op;(void)fast;
#ifdef CORE
    if(probe)gte_capture(op,fast);
    if(profiling&&!(++prof.calls%67))return profile_ns();
#endif
    return 0;
}
static inline void gte_end(uint64_t at){
    if(C[31]&0x7f87e000)C[31]|=1u<<31;
#ifdef CORE
    if(at){prof.gte+=profile_ns()-at;prof.samples++;}
#else
    (void)at;
#endif
}
#if defined(__arm__) && !defined(GTE_SCALAR)
/* The translator has already checked SF=1, LM=0 and the function.
 * Preserve all FIFO side effects and accumulate saturation across RTPT. */
void gte_fast(W fn){
    uint64_t at=gte_begin(fn,1);
    C[31]=0;m.gtes++;
    if(fn==1||fn==48){
        if(use_cache()){
            if(projection_changed)check_context();
            if(fn==1)cached_project(0,1);
            else{
                cached_project(0,0);cached_project(1,0);cached_project(2,1);
            }
        }else if(fn==48&&batch_rtpt)project_three();
        else{
            project(0,12,-32768);
            if(fn==48){project(1,12,-32768);project(2,12,-32768);}
        }
    }else if(fn==16)depth_color(D[6],-32768);
    else {
        depth_color(D[20],-32768);
        depth_color(D[20],-32768);
        depth_color(D[20],-32768);
    }
    gte_end(at);
}
static inline __attribute__((always_inline)) void rtps_core_xy(W xy,W z,int no_flag,int no_cue){
    if(cache_mode>=0
#ifdef CORE
       ||profiling||probe
#endif
    ){gte_fast(1);return;}
    W flag=0;m.gtes++;
    project_xy(xy,z,12,-32768,&flag,no_flag,no_cue);
    if(!no_flag)C[31]=flag|((flag&0x7f87e000u)?0x80000000u:0u);
}
void gte_rtps(void){rtps_core_xy(D[0],D[1],0,0);}
void gte_rtps_noflag(void){rtps_core_xy(D[0],D[1],1,0);}
void gte_rtps_chain(void){rtps_core_xy(D[0],D[1],1,1);}
void gte_rtps_inputs(W xy,W z){D[0]=xy;D[1]=z;rtps_core_xy(xy,z,0,0);}
void gte_rtps_inputs_noflag(W xy,W z){D[0]=xy;D[1]=z;rtps_core_xy(xy,z,1,0);}
void gte_rtps_inputs_chain(W xy,W z){D[0]=xy;D[1]=z;rtps_core_xy(xy,z,1,1);}
void gte_rtpt(void){
    if(cache_mode>=0
#ifdef CORE
       ||profiling||probe
#endif
    ){gte_fast(48);return;}
    W flag=0;m.gtes++;
    if(lazy_flag==1&&backoff){backoff--;avoided++;}
    else if(lazy_flag&&batch_rtpt){
        /* Resample every 2048 eager projections after a read-heavy window. */
        if(lazy_flag==1&&!(deferred&127)){
            if(recent_reads>16)backoff=2048;
            recent_reads=0;
        }
        memcpy(saved_rtpt.d,D,sizeof saved_rtpt.d);
        memcpy(saved_rtpt.rot,C,sizeof saved_rtpt.rot);
        memcpy(saved_rtpt.proj,C+24,sizeof saved_rtpt.proj);
        pending_flag=1;deferred++;
        project_three_body(&flag,1,0,1,0);
        C[31]=1;return;
    }
    if(batch_rtpt)project_three_fast(&flag);
    else{project_fast(0,12,-32768,&flag);project_fast(1,12,-32768,&flag);project_fast(2,12,-32768,&flag);}
    C[31]=flag|((flag&0x7f87e000u)?0x80000000u:0u);
}
void gte_rtpt_noflag(void){
    if(cache_mode>=0
#ifdef CORE
       ||profiling||probe
#endif
    ){gte_fast(48);return;}
    W discarded=0;m.gtes++;
    project_three_body(&discarded,1,0,1,0);
}
void gte_rtpt_chain(void){
    if(cache_mode>=0
#ifdef CORE
       ||profiling||probe
#endif
    ){gte_fast(48);return;}
    W discarded=0;m.gtes++;
    project_three_body(&discarded,1,0,1,1);
}
/* Only legal inside one compiled span ending in NCLIP or AVSZ. FLAG and MAC0
 * die there. IR0, MAC1..3, IR1..3 and both FIFOs remain observable. */
void gte_rtpt_clip(void){
    if(cache_mode>=0||!batch_rtpt
#ifdef CORE
       ||profiling||probe
#endif
    ){gte_rtpt();return;}
    W discarded=0;
    clip_pairs++;m.gtes++;
    project_three_body(&discarded,1,0,1,0);
}
void gte_live(W op,W dead){
#ifdef CORE
    if(probe||profiling||sgx_light){gte(op);return;}
#endif
    W fn=op&63,flag=0;
    S lo=op&1024?0:-32768;
    m.gtes++;
    if(dead&(G_IR|G_MAC))live_dead++;
    if(fn==18){
        live_matrices++;
        W skip=(dead&G_FLAG)?((dead>>9)&(dead>>25)&7):0;
        if(skip==7){live_skipped++;C[31]=0;return;}
        if(skip)live_rows+=!!(skip&1)+!!(skip&2)+!!(skip&4);
        W vec=op>>15&3;
        W xy=vec==3?(H)D[9]|(D[10]<<16):D[2*vec];
        W z=vec==3?D[11]:D[2*vec+1];
        int shift=(op>>19&1)*12;
        if((dead&(G_IR|G_FLAG))==(G_IR|G_FLAG)){
            W discard=0;
            LocalVector v=local_matrix(op>>17&3,op>>13&3,xy,z,shift,lo,&discard,skip);
            publish_local(&v,dead|G_IR);
        }else{
            LocalVector v=local_matrix(op>>17&3,op>>13&3,xy,z,shift,lo,&flag,skip);
            publish_local(&v,dead);
        }
    }else if(fn==16||fn==42){
        live_cues++;
        live_cue(fn,lo,&flag,dead);
    }else{
        live_lights++;
        if((dead&(G_IR|G_MAC|G_RGB|G_FLAG))==(G_IR|G_MAC|G_RGB|G_FLAG)){
            live_skipped++;C[31]=0;return;
        }
        if(dead&G_FLAG){
            W discard=0;
            local_light(fn,lo,dead,&discard);
        }else local_light(fn,lo,dead,&flag);
    }
    C[31]=flag|((flag&0x7f87e000u)?0x80000000u:0);
}
void gte_mvmva(W op){
#ifdef CORE
    if(profiling||probe){gte(op);return;}
#endif
    W flag=0;m.gtes++;
    transform_f(op>>17&3,op>>15&3,op>>13&3,(op>>19&1)*12,op&1024?0:-32768,&flag);
    C[31]=flag|((flag&0x7f87e000u)?0x80000000u:0u);
}
void gte_dpcs(void){
#ifdef CORE
    if(profiling||probe){gte_fast(16);return;}
#endif
    W flag=0;m.gtes++;
    depth_color_f(D[6],-32768,&flag);
    C[31]=flag|((flag&0x7f87e000u)?0x80000000u:0u);
}
void gte_dpct(void){
#ifdef CORE
    if(profiling||probe){gte_fast(42);return;}
#endif
    W flag=0;m.gtes++;
    W a=D[20]&0xffffff,b=D[21]&0xffffff,c=D[22]&0xffffff;
    W z=cue_value(c,-32768,&flag,0);
    W x=a==c?z:cue_value(a,-32768,&flag,G_MAC|G_IR);
    W y=b==c?z:b==a?x:cue_value(b,-32768,&flag,G_MAC|G_IR);
    D[20]=x;D[21]=y;D[22]=z;
    C[31]=flag|((flag&0x7f87e000u)?0x80000000u:0u);
}
#endif
void gte(W op){
    uint64_t at=gte_begin(op,0);
    W fn=op&63;
    int shift=(op>>19&1)*12,lo=op&1024?0:-32768;
#ifdef GTE_PROFILE
    static int reporting;
    if(!reporting){atexit(vertex_report);reporting=1;}
    opcount[fn]++;
#endif
    C[31]=0;m.gtes++;
    switch(fn){
    case 1:case 48:{
        W n=fn==1?1:3;
        if(shift==12&&lo==-32768){
#if defined(__arm__) && !defined(GTE_SCALAR)
            if(use_cache()){
                if(projection_changed)check_context();
                for(W i=0;i<n;i++)cached_project(i,i+1==n);
                break;
            }
            if(fn==48&&batch_rtpt){project_three();break;}
#endif
            for(W i=0;i<n;i++)project(i,12,-32768);
        }else for(W i=0;i<n;i++)project(i,shift,lo);
        break;}
    case 6:
        D[24]=(W)(I)D[12]*((I)(D[13]>>16)-(I)(D[14]>>16))+
              (W)(I)D[13]*((I)(D[14]>>16)-(I)(D[12]>>16))+
              (W)(I)D[14]*((I)(D[12]>>16)-(I)(D[13]>>16));break;
    case 12:{
        S v[3];vector(3,v);
        for(int i=0;i<3;i++){int j=(i+1)%3,k=(i+2)%3;mac(i,(I)C[2*j]*v[k]-(I)C[2*k]*v[j],shift,lo);}
        break;}
    case 18:transform(op>>17&3,op>>15&3,op>>13&3,shift,lo);break;
    case 40:for(int i=0;i<3;i++)mac(i,(I)D[9+i]*(I)D[9+i],shift,lo);break;
    case 45:case 46:{
        L v=(L)(I)C[fn-16]*((H)D[19]+(H)D[18]+(H)D[17]+(fn==46?(H)D[16]:0));
        D[24]=v;D[7]=sat(v>>12,0,65535,18);break;}
    case 16:case 17:case 19:case 20:case 22:case 27:case 28:case 30:
    case 32:case 41:case 42:case 61:case 62:case 63:
#if defined(__arm__) && !defined(GTE_SCALAR)
        if(shift&&(fn==16||fn==42)){
            if(fn==16)depth_color(D[6],lo);
            else for(int j=0;j<3;j++)depth_color(D[20],lo);
            break;
        }
#endif
        for(int j=0;j<((fn==22||fn==32||fn==42||fn==63)?3:1);j++){
            if(fn==19||fn==22||fn==27||fn==30||fn==32||fn==63){
                transform(1,j,3,shift,lo);transform(2,3,1,shift,lo);
            }else if(fn==20||fn==28)transform(2,3,1,shift,lo);
            W rgb=D[6]&0xff000000;
            for(int i=0;i<3;i++){
                S col=(B)((fn==42?D[20]:D[6])>>(8*i));
                L t=(I)D[9+i];
                if(fn==61||fn==62)t=t*(I)D[8]+(fn==62?((L)(S)D[25+i]*(1<<shift)):0);
                else if(fn==30||fn==32)t=(L)(S)D[25+i]*(1<<shift);
                else {
                    t=(fn==16||fn==42)?col*65536:fn==17?t*4096:t*col*16;
                    if(fn!=27&&fn!=28&&fn!=63)
                        t+=(L)(I)D[8]*sat(((L)(S)C[21+i]*4096-t)>>shift,-32768,32767,24-i);
                }
                mac(i,t,shift,lo);
                rgb|=(W)sat((S)D[25+i]>>4,0,255,21-i)<<(8*i);
            }
#ifdef CORE
            if(sgx_light&&shift==12&&!lo&&(fn==19||fn==22||fn==27||fn==30||fn==32||fn==63))
                record_light(rgb,fn,j,0);
#endif
            D[20]=D[21];D[21]=D[22];D[22]=rgb;
        }break;
    default:fail(m.pc-4,op);
    }
    gte_end(at);
}
