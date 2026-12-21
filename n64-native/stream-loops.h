/* Whole iterations only. Match register allocation, delay slots and
 * branches in guest RAM, independently of the cartridge and entry PC. */
#pragma once
#include "machine.h"
static int loop_span(W address,W size,W *physical){
    W first=physical_addr(address);
    if(!size||size>RAM||first>RAM-size||size-1>~address)return 0;
    /* An indexed TLB mapping can change at any 4 KiB boundary. */
    if(address>>30!=2){
        W end=address+size-1;
        for(W n=4096-(address&4095);n<size;n+=4096)
            if(physical_addr(address+n)!=first+n)return 0;
        if(physical_addr(end)!=first+size-1)return 0;
    }
    *physical=first;return 1;
}
static int separate(W a,W n,W b,W msize){return a+n<=b||b+msize<=a;}
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define SL_BE(x) __builtin_bswap32(x##u)
#else
#define SL_BE(x) x##u
#endif
static inline int loop_match_be(W a,const W *pattern,W count){
    typedef W Quad __attribute__((vector_size(16)));
    W bytes=count*4;
    if(a>RAM-bytes)return 0;
    const B *p=m.ram+a;
    W f0;memcpy(&f0,p,4);
    if(f0!=pattern[0])return 0;
    Quad diff={0};
    W i=0;
    for(;i+4<=count;i+=4){
        Quad l,r;
        memcpy(&l,p+i*4,16);memcpy(&r,pattern+i,16);
        diff|=l^r;
    }
    if(diff[0]|diff[1]|diff[2]|diff[3])return 0;
    for(;i<count;i++){W w;memcpy(&w,p+i*4,4);if(w!=pattern[i])return 0;}
    return 1;
}
#define SEQUENCE(at,name) loop_match_be(at,name,sizeof(name)/4)
static const W poll_word[]={SL_BE(0x01e4082a),SL_BE(0x5420fffe),SL_BE(0x8c4f0000)};
static const W clear_bytes[]={SL_BE(0x24e70001),SL_BE(0x24420001),SL_BE(0x1467fffd),SL_BE(0xa040ffff)};
static const W move_bytes[]={SL_BE(0x908e0000),SL_BE(0x24a50001),SL_BE(0x24840001),SL_BE(0xa0aeffff),SL_BE(0x00c03825),SL_BE(0x14e0fffa),SL_BE(0x24c6ffff)};
static const W stack_clear[]={SL_BE(0x8faa002c),SL_BE(0x8fab0038),0,SL_BE(0x014b6021),SL_BE(0xa1800000),SL_BE(0x8fad0038),SL_BE(0x8faf003c),SL_BE(0x25ae0001),SL_BE(0x01cf082a),SL_BE(0x1420fff6),SL_BE(0xafae0038)};
static const W visit_node[]={SL_BE(0x8fa8005c),0,SL_BE(0x8d0a0008),0,SL_BE(0xafaa0054),SL_BE(0x8fa90054),0,SL_BE(0x8d2c000c),0,SL_BE(0xafac0050),SL_BE(0x8fab005c),0,SL_BE(0x8d6d0004),0,SL_BE(0xafad0058),SL_BE(0x8fae0050),SL_BE(0x24010001),SL_BE(0x15c1000a),0};
static const W visit_call[]={SL_BE(0x8fb90050),SL_BE(0x8fa80060),0,SL_BE(0x03285024),SL_BE(0x11400009),0,SL_BE(0x8fb9004c),SL_BE(0x8fa40054),SL_BE(0x0320f809),0,SL_BE(0x8fa90028),0,SL_BE(0x252c0001),SL_BE(0xafac0028),SL_BE(0x8fab0058),0,SL_BE(0xafab005c),SL_BE(0x8fad005c),0,SL_BE(0x15a0ffd0),0};
static const W skip_node[]={SL_BE(0x27bdffc0),SL_BE(0xafbf001c),SL_BE(0xafa40040),SL_BE(0xafb00018),SL_BE(0x3c0f801c),SL_BE(0x8defa030),SL_BE(0x3c0e801c),SL_BE(0x8dceaaf0),SL_BE(0x8df8001c),SL_BE(0x3c01801c),SL_BE(0x01d88026),SL_BE(0x2e100001),SL_BE(0x25d90001),SL_BE(0x12000030),SL_BE(0xac39aaf0)};
static const W return_node[]={SL_BE(0x10000001),0,SL_BE(0x8fbf001c),SL_BE(0x8fb00018),SL_BE(0x03e00008),SL_BE(0x27bd0040)};
/* Fuse the common rejected-object path. An accepted object, nested
 * traversal, alias or pending event resumes at the original loop head. */
static int visit_rejected(W pc,W room,void (*sync)(void)){
    W node=pc-BASE;
    if(room<=61||node>RAM-196||!SEQUENCE(node,visit_node)||!SEQUENCE(node+112,visit_call))return 0;
    if(sync)sync();
    W sp=m.r[29],stack=sp-BASE;
    if(stack<64||stack>RAM-100||(sp&3))return 0;
    W fn=rw(sp+76)-BASE;
    if(fn>RAM-272||(fn&3)||!SEQUENCE(fn,skip_node)||!SEQUENCE(fn+248,return_node))return 0;
    W ptr=rw(BASE+0x1ba030)-BASE,counter=0x1baaf0;
    if(ptr>RAM-32||(ptr&3))return 0;
    W first=stack-64;
    if(!separate(first,164,node,196)||!separate(first,164,fn,272)||
       !separate(first,164,0x1ba030,4)||!separate(first,164,ptr+28,4)||
       !separate(first,164,counter,4)||!separate(counter,4,node,196)||
       !separate(counter,4,fn,272)||ptr+28==counter)return 0;
    W link=rw(sp+92),mask=rw(sp+96),match=rw(BASE+ptr+28),index=rw(BASE+counter);
    W n=0;
    while(room>61&&index!=match){
        W p=link-BASE;
        if(p>RAM-12||(p&3)||!separate(first,164,p,12))break;
        W obj=rw(link+8),q=obj-BASE;
        if(q>RAM-16||(q&3)||!separate(first,164,q,16))break;
        W kind=rw(obj+12);
        if(kind==1||!(kind&mask))break;
        W next=rw(link+4);
        ww(sp+84,obj);ww(sp+80,kind);ww(sp+88,next);
        ww(sp-36,pc+152);ww(sp,obj);ww(sp-40,m.r[16]);
        ww(BASE+counter,index+1);
        W count=rw(sp+40);
        ww(sp+40,count+1);ww(sp+92,next);
        m.r[1]=sx(0x801c0000);m.r[4]=sx(obj);m.r[8]=sx(mask);
        m.r[9]=sx(count);m.r[10]=sx(kind&mask);m.r[11]=m.r[13]=sx(next);
        m.r[12]=sx(count+1);m.r[14]=sx(index);m.r[15]=sx(BASE+ptr);
        m.r[16]=sx(m.r[16]);m.r[24]=sx(match);m.r[25]=sx(++index);
        m.r[29]=sx(sp);m.r[31]=sx(pc+152);
        link=next;room-=61;n++;
        if(!next)break;
    }
    if(!n)return 0;
    m.count+=61*n;m.pc=link?pc:pc+196;
    return 1;
}
/* A differing pair follows the short exit. Keep full comparison
 * semantics for equality, page misses and events in the decoder. */
static const W compare_string[]={
    0x27bdfff8,0x808e0000,0,0x11c00016,0,0x80af0000,0,0x11e00012,0,
    0x80b80000,0x80990000,0x24840001,0x03193026,0x0006302b,0x10c00003,0x24a50001,
    0x10000017,0x24020001,0x80880000,0,0x11000005,0,0x80a90000,0,0x1520fff0,0};
static const W string_return[]={0x03e00008,0x27bd0008};
static int mismatch(W pc,W room,void (*sync)(void)){
    W pos=pc-BASE;
    if(room<=20||pos>RAM-168||!SEQUENCE(pos,compare_string)||!SEQUENCE(pos+160,string_return))return 0;
    if(sync)sync();
    W a=m.r[4],b=m.r[5],x=a-BASE,y=b-BASE;
    if(x>RAM-32||y>RAM-32||!(W)m.r[31])return 0;
    for(W i=0;i<32&&room>20+15*i;i++){
        int8_t left=m.ram[x+i],right=m.ram[y+i];
        if(!left||!right)return 0;
        if(left==right)continue;
        m.r[14]=(S)(int8_t)m.ram[x];m.r[15]=(S)(int8_t)m.ram[y];
        m.r[24]=(S)right;m.r[25]=(S)left;
        if(i){m.r[8]=(S)left;m.r[9]=(S)right;}
        m.r[2]=m.r[6]=1;m.r[4]=sx(a+i+1);m.r[5]=sx(b+i+1);
        m.r[29]=sx(m.r[29]);m.pc=m.r[31];m.count+=20+15*i;
        return 1;
    }
    return 0;
}
/* JAL read_count; nop; LW start; LW span; SUBU; SLTU; BNEZ back; LUI.
 * Derive registers and addresses from the live code. Only skip complete
 * taken iterations with invariant RAM operands before the next event. */
static int count_poll(W pc,W head,W room,int recognize,void (*sync)(void)){
    W pos=pc-BASE,fn=(((pc+4)&0xf0000000)|((head&0x3ffffff)<<2))-BASE;
    if(head>>26!=3||pos>RAM-32||fn>RAM-12||(pc&3))return 0;
    const B *p=m.ram+pos,*q=m.ram+fn;
    W load=word(q),v=load>>16&31;
    if(!v||v==31||(load&0xffe0ffff)!=0x40004800||word(q+4)!=0x03e00008||
       word(q+8)||word(p+4))return 0;
    W x=word(p+8),y=word(p+12),a=x>>16&31,b=y>>16&31,lui=word(p+28);
    if((x>>26)!=35||(y>>26)!=35||!a||!b||a==b||v==a||v==b||a==31||b==31||
       word(p+16)!=((v<<21)|(a<<16)|(v<<11)|35)||
       word(p+20)!=((v<<21)|(b<<16)|(v<<11)|43)||
       word(p+24)!=(0x1400fff9u|(v<<21))||lui>>16!=(0x3c00|v))return 0;
    W writes=(1u<<v)|(1u<<a)|(1u<<b)|(1u<<31);
    W ra=x>>21&31,rb=y>>21&31;
    if(writes&((1u<<ra)|(1u<<rb)))return 0;
    if(recognize)return 1;
    if(sync)sync();
    W ax=(W)m.r[ra]+(int16_t)x,ay=(W)m.r[rb]+(int16_t)y,px,py;
    if(((ax|ay)&3)||ax>>30!=2||ay>>30!=2||!loop_span(ax,4,&px)||!loop_span(ay,4,&py))return 0;
    W origin=word(m.ram+px),span=word(m.ram+py),elapsed=m.cp[9]+m.count+3-origin;
    if(elapsed>=span)return 0;
    W n=(span-elapsed)/11;
    if(n>(room-1)/11)n=(room-1)/11;
    if(!n)return 0;
    m.r[31]=sx(pc+8);m.r[a]=sx(origin);m.r[b]=sx(span);m.r[v]=sx(lui<<16);
    m.count+=11*n;idle_cycles+=11*n;
    return 1;
}
// Prove the loop once for a whole range. Do not write an instruction,
// a reloaded bound, or a future source byte. Stop before the next event.
static inline int bulk_head(W h){
    return (h>>26==35&&(int16_t)h==8)||((h>>26==36||h>>26==35)&&!(h&65535));
}
static int bulk_loop(W pc,W h,W room,int recognize,void (*sync)(void)){
    W pos=pc-BASE,base=h>>21&31,tmp=h>>16&31;
    if(!base||!tmp||base==tmp||pos>RAM-24)return 0;
    const B *p=m.ram+pos;
    W inc=word(p+4),add=word(p+8),dst=inc>>21&31;
    if(!dst||dst==tmp||dst==base)return 0;
    if((int16_t)h==8){
        // LW bound, ADDIU pointer, ADDU end, SLTU, BNEL with a
        // conditional SB zero in the slot. The final store is annulled.
        W len=add>>16&31,end=add>>11&31,lt=word(p+12),flag=lt>>11&31;
        W mask=(1u<<tmp)|(1u<<dst)|(1u<<end)|(1u<<flag);
        if(!end||!flag||__builtin_popcount(mask)!=4||
           (mask&((1u<<base)|(1u<<len)))||
           inc!=(0x24000001u|dst<<21|dst<<16)||
           add!=((tmp<<21)|(len<<16)|(end<<11)|33)||
           lt!=((dst<<21)|(end<<16)|(flag<<11)|43)||
           word(p+16)!=(0x5400fffbu|flag<<21)||word(p+20)!=(0xa0000000u|dst<<21))return 0;
        if(recognize)return 1;
        if(sync)sync();
        W addr=(W)m.r[base]+8,src,start=m.r[dst],out;
        if((addr&3)||addr>>30!=2||!loop_span(addr,4,&src)||start>>30!=2)return 0;
        W bound=word(m.ram+src),limit=bound+(W)m.r[len],left=limit-start;
        if(limit<=start||left>RAM||limit>>30!=2)return 0;
        W n=(room-1)/6;
        if(n>left)n=left;
        W bytes=n-(n==left);
        if(!bytes||!loop_span(start+1,bytes,&out)||!separate(out,bytes,src,4)||
           !separate(out,bytes,pos,24))return 0;
        memset(m.ram+out,0,bytes);changed(out,bytes);
        m.r[tmp]=sx(bound);m.r[dst]=sx(start+n);m.r[end]=sx(limit);m.r[flag]=n<left;
        m.count+=6*n-(n==left);m.pc=n==left?pc+24:pc;
        return 1;
    }
    // LBU/LW, advance both pointers, BNE source,end, SB/SW -width.
    W width=h>>26==35?4:1,b=word(p+12),end=b>>16&31;
    if(end==base||end==tmp||end==dst||
       inc!=(0x24000000u|dst<<21|dst<<16|width)||
       add!=(0x24000000u|base<<21|base<<16|width)||
       b!=(0x1400fffcu|base<<21|end<<16)||
       word(p+16)!=((width==4?0xac000000u:0xa0000000u)|dst<<21|tmp<<16|(uint16_t)-width))return 0;
    if(recognize)return 1;
    if(sync)sync();
    W a=m.r[base],d=m.r[dst],limit=m.r[end],src,out,n=(room-1)/5;
    if(a>>30!=2||d>>30!=2||limit<=a||limit-a>RAM||sx(limit)!=m.r[end]||
       ((a|d|limit)&(width-1)))return 0;
    if(n>(limit-a)/width)n=(limit-a)/width;
    W bytes=n*width;
    if(!n||!loop_span(a,bytes,&src)||!loop_span(d,bytes,&out)||
       !separate(out,bytes,pos,20)||!separate(out,bytes,src,bytes))return 0;
    memcpy(m.ram+out,m.ram+src,bytes);changed(out,bytes);
    m.r[tmp]=width==4?sx(word(m.ram+src+bytes-4)):m.ram[src+bytes-1];
    m.r[base]=sx(a+bytes);m.r[dst]=sx(d+bytes);m.count+=5*n;
    m.pc=a+bytes==limit?pc+20:pc;return 1;
}
static const W vec_convert[]={
    SL_BE(0x848e0000),SL_BE(0x448e2000),0,SL_BE(0x468021a0),SL_BE(0xe4a60000),
    SL_BE(0x848f0002),SL_BE(0x448f4000),0,SL_BE(0x468042a0),SL_BE(0xe4aa0004),
    SL_BE(0x84980004),SL_BE(0x44988000),0,SL_BE(0x468084a0),SL_BE(0xe4b20008),SL_BE(0x03e00008),0};
static int flag_scan(W pos){
    static const W test[]={SL_BE(0x31cf0001),SL_BE(0x51e0000c),SL_BE(0x26100001)};
    static const W next[]={SL_BE(0x1612ffef),SL_BE(0x26310002)};
    return pos<=RAM-72&&word(m.ram+pos+4)>>16==0x2684&&
           SEQUENCE(pos+8,test)&&SEQUENCE(pos+64,next);
}
static int stream_loop_ex(W pc,W head,void (*sync)(void),int allow_vec){
    W pos=pc-BASE,room=m.event-m.count,src,dst,n;
    if((I)room<=3)return 0;
    if(head>>16==0x962e&&flag_scan(pos)){
        if(sync)sync();
        W a=(W)m.r[17]+(short)head,left=(W)m.r[18]-(W)m.r[16];
        W limit=(room-1)/7;
        if(limit>left)limit=left;
        if(limit>1024)limit=1024;
        if((a&1)||m.r[18]!=sx(m.r[18])||!loop_span(a,2*limit,&src))return 0;
        for(n=0;n<limit&&!(m.ram[src+2*n+1]&1);n++){}
        if(!n)return 0;
        B *last=m.ram+src+2*n-2;
        m.r[14]=(last[0]<<8)|last[1];m.r[15]=0;
        m.r[4]=sx((W)m.r[20]+(short)word(m.ram+pos+4));
        m.r[16]=sx((W)m.r[16]+n);m.r[17]=sx((W)m.r[17]+2*n);
        m.wide&=~0x3c010u;m.count+=7*n;m.pc=n==left?pc+72:pc;return 1;
    }
    if(allow_vec&&head==0x848e0000u&&room>17&&SEQUENCE(pos,vec_convert)){
        if(sync)sync();
        if(!(m.cp[12]&(1u<<29))||(m.r[4]&1)||(m.r[5]&3)||
           !loop_span(m.r[4],6,&src)||!loop_span(m.r[5],12,&dst)||
           !separate(src,6,dst,12)||!separate(pos,sizeof vec_convert,dst,12))return 0;
        for(W k=0;k<3;k++){
            B *p=m.ram+src+2*k;
            I value=(short)((p[0]<<8)|p[1]);
            W f=k==2?16:4+4*k;
            float converted=value;
            m.r[k==2?24:14+k]=sx(value);m.f[f]=value;
            memcpy(&m.f[f+2],&converted,4);put(m.ram+dst+4*k,m.f[f+2]);
        }
        changed(dst,12);m.wide&=~0x100c000u;m.pc=m.r[31];m.count+=17;return 1;
    }
    if(bulk_head(head)&&bulk_loop(pc,head,room,0,sync))return 1;
    if(head>>26==3)return count_poll(pc,head,room,0,sync);
    if(head==0x27bdfff8u)return mismatch(pc,room,sync);
    if(head==0x8fa8005cu)return visit_rejected(pc,room,sync);
    if(head==0x01e4082au&&SEQUENCE(pos,poll_word)){
        if(sync)sync();
        W addr=m.r[2];
        if((addr&3)||!loop_span(addr,4,&src)||sx(word(m.ram+src))!=m.r[15]||
           (S)m.r[15]>=(S)m.r[4])return 0;
        n=(room-1)/3;
        m.r[1]=1;idle_cycles+=3*n;m.count+=3*n;return 1;
    }
    if(head==0x908e0000u&&SEQUENCE(pos,move_bytes)){
        if(sync)sync();
        W a=m.r[4],b=m.r[5],c=m.r[6];
        if(sx(c)!=m.r[6]||c>=RAM)return 0;
        n=(room-1)/7;if(n>c+1)n=c+1;
        if(!n||!loop_span(a,n,&src)||!loop_span(b,n,&dst)||
           !separate(src,n,dst,n)||!separate(dst,n,pos,28))return 0;
        memcpy(m.ram+dst,m.ram+src,n);changed(dst,n);
        m.r[14]=m.ram[src+n-1];m.r[4]=sx(a+n);m.r[5]=sx(b+n);
        m.r[7]=sx(c-n+1);m.r[6]=sx(c-n);
        m.pc=n>c?pc+28:pc;m.count+=7*n;return 1;
    }
    if(head==0x24e70001u&&SEQUENCE(pos,clear_bytes)){
        if(sync)sync();
        W a=m.r[2],left=(W)m.r[3]-(W)m.r[7];
        if(!left||left>RAM||m.r[3]!=sx(m.r[3]))return 0;
        n=(room-1)/4;if(n>left)n=left;
        if(!n||!loop_span(a,n,&dst)||!separate(dst,n,pos,16))return 0;
        memset(m.ram+dst,0,n);changed(dst,n);
        m.r[7]=sx(m.r[7]+n);m.r[2]=sx(a+n);
        m.pc=n==left?pc+16:pc;m.count+=4*n;return 1;
    }
    if(head==0x8faa002cu&&SEQUENCE(pos,stack_clear)){
        if(sync)sync();
        W sp=m.r[29],s=sp-BASE;
        if(s>RAM-64||(s&3)||!separate(s,64,pos,44))return 0;
        W a=rw(sp+44),i=rw(sp+56),end=rw(sp+60);
        if(i>=end||end>0x7fffffff)return 0;
        n=(room-1)/11;if(n>end-i)n=end-i;
        if(!n||!loop_span(a+i,n,&dst)||!separate(dst,n,pos,44)||!separate(dst,n,s,64))return 0;
        memset(m.ram+dst,0,n);changed(dst,n);ww(sp+56,i+n);
        m.r[10]=sx(a);m.r[11]=m.r[13]=sx(i+n-1);m.r[12]=sx(a+i+n-1);
        m.r[14]=sx(i+n);m.r[15]=sx(end);m.r[1]=i+n<end;
        m.count+=11*n;m.pc=m.r[1]?pc:pc+44;return 1;
    }
    return 0;
}
static inline int stream_loop(W pc,W head){return stream_loop_ex(pc,head,NULL,1);}
static inline int jit_stream_candidate(W head){
    if(head>>16==0x962e)return 1;
    return head>>26==3||bulk_head(head)||head==0x27bdfff8u||head==0x8fa8005cu||head==0x01e4082au||head==0x908e0000u||
           head==0x24e70001u||head==0x8faa002cu;
}
static inline int stream_candidate(W head){
    return head==0x848e0000u||jit_stream_candidate(head);
}
#define STREAM_LOOPS 1
static inline int jit_stream_signature(W pc){
    W pos=pc-BASE;
    if(pos>RAM-4)return 0;
    W head=word(m.ram+pos);
    if(head>>16==0x962e)return flag_scan(pos);
    if(bulk_head(head)&&bulk_loop(pc,head,0,1,NULL))return 1;
    if(head>>26==3)return count_poll(pc,head,0,1,NULL);
    switch(head){
    case 0x27bdfff8:return SEQUENCE(pos,compare_string)&&SEQUENCE(pos+160,string_return);
    case 0x8fa8005c:return SEQUENCE(pos,visit_node)&&SEQUENCE(pos+112,visit_call);
    case 0x01e4082a:return SEQUENCE(pos,poll_word);
    case 0x24e70001:return SEQUENCE(pos,clear_bytes);
    case 0x908e0000:return SEQUENCE(pos,move_bytes);
    case 0x8faa002c:return SEQUENCE(pos,stack_clear);
    default:return 0;
    }
}
static inline int stream_signature(W pc){
    W pos=pc-BASE;
    if(pos<=RAM-4&&word(m.ram+pos)==0x848e0000u)return SEQUENCE(pos,vec_convert);
    return jit_stream_signature(pc);
}
#undef SEQUENCE
#undef SL_BE
