/* Stable until run_cpu's next IRQ/CD/tick deadline. Never sample a
 * destructive port or a continuously running counter speculatively. */
static W long_steps,short_runs,short_steps;
static int short_polls;
static int short_head(W a){
    if(!short_polls||a>RAM-16||ram(a)>>26!=35||ram(a+4))return 0;
    W i=8;
    if(ram(a+i)>>26==12)i+=4;
    if(a>RAM-i-8)return 0;
    W b=ram(a+i);
    return (b>>26==4||b>>26==5)&&(I)b==-(int)(i/4+1)&&!ram(a+i+4);
}
static int short_poll(W a,W end){
    W lw=ram(a),reg=lw>>16&31,base=lw>>21&31;
    if(!reg||reg==base)return 0;
    W addr=(m.r[base]+(I)lw)&0x1fffffff;
    if((addr&3)||(addr>=0x800000&&addr-0x1f800000>=1024&&
        addr!=0x1f801070&&addr!=0x1f801814))return 0;
    W value=readmem(addr,4),b=ram(a+8),len=4;
    if(b>>26==12){
        if((b>>21&31)!=reg||(b>>16&31)!=reg)return 0;
        value&=(H)b;b=ram(a+12);len++;
    }
    W rs=b>>21&31,rt=b>>16&31;
    if(rs!=reg&&rt!=reg)return 0;
    if(((rs==reg?value:m.r[rs])==(rt==reg?value:m.r[rt]))!=(b>>26==4))return 0;
    W n=ins_budget(end-m.cycle)/len;
    if(!n)return 0;
    m.r[reg]=value;m.fast+=n*len;m.cycle+=n*len*ins_cycles;
    short_runs++;short_steps+=n*len;
    return 1;
}
/* Detect a RAM countdown or a read-only poll. Never infer idleness from a
 * repeated PC. Prove the executed path on every visit, including both
 * kinds of delay slots. The only live output may be one accumulator. */
static int poll_head(W pc){
    W a=pc&(RAM-1);
    if(a>RAM-16)return 0;
    W op=ram(a);
    if(op>>26==35)return (!ram(a+4)&&ram(a+8)>>26==9&&(I)ram(a+8)==-1)||short_head(a);
    return op>>26==15&&ram(a+4)>>26==35&&!ram(a+8)&&(ram(a+12)&63)==35;
}
static inline int poll_loop(W pc,W end){
    W start=pc&(RAM-1),acc=ram(start)>>16&31,at=start,len=0;
    if(!acc)return 0;
    W v=0,cell=0,trips=~0u;
    if(ram(at)>>26==35){
        /* lw tmp,disp(base) / nop / addiu tmp,-1 / sw / lw / nop /
         * bne tmp,minus_one,continue / nop. Stop before underflow. */
        if(at>RAM-32)return 0;
        W lw=ram(at),base=lw>>21&31,b=ram(at+24),limit=b>>16&31;
        if(base==acc||ram(at+8)!=(0x2400ffff|acc<<21|acc<<16)||
           ram(at+12)!=(lw|(8u<<26))||ram(at+16)!=lw||ram(at+20)||
           b>>21!=(5<<5|acc)||limit==acc||m.r[limit]!=~0u||ram(at+28))return 0;
        cell=(m.r[base]+(I)lw)&0x1fffffff;
        if((cell&3)||(cell>=RAM&&cell-0x1f800000>=1024)||cell-start<32)return 0;
        trips=readmem(cell,4);
        if(!trips)return 0;
        at+=28+4*(W)(I)b;len=8;
    }
    /* Every path begins by overwriting tmp. All loads are aligned RAM
     * with a NOP delay. No skipped write may alias code or a poll word. */
    if(at>RAM-4||ram(at)>>26!=15)return 0;
    do{
        if(at>RAM-8||len>=32||(cell-at<8))return 0;
        W op=ram(at),rs=op>>21&31,rt=op>>16&31,rd=op>>11&31;
        W a=rs==acc?v:m.r[rs],b=rt==acc?v:m.r[rt];
        at+=4;len++;
        switch(op>>26){
        case 15: if(rs||rt!=acc)return 0;v=op<<16;break;
        case 35:{
            W addr=(a+(I)op)&0x1fffffff;
            if(rt!=acc||addr>=RAM||(addr&3)||addr==cell||ram(at))return 0;
            v=ram(addr);len++;at+=4;break;
        }
        case 0:
            if(rd!=acc||((op&0x7ff)!=35&&(op&0x7ff)!=42))return 0;
            v=(op&63)==35?a-b:(S)a<(S)b;break;
        case 10: if(rt!=acc)return 0;v=(S)a<(I)op;break;
        case 4: case 5:
            if(ram(at))return 0;
            at+=((a==b)==(op>>26==4))?4*(W)(I)op:4;
            len++;break;
        default:return 0;
        }
    }while(at!=start);
    W n=ins_budget(end-m.cycle)/len;
    if(n>trips)n=trips;
    if(!n)return 0;
    if(ram(start)>>26==35)storemem(cell,trips-n,4);
    m.r[acc]=v;m.cycle+=ins_cycles*len*n;m.fast+=len*n;long_steps+=len*n;
    return 1;
}

/* Linked-list initialization: tmp=ptr+4, store tmp, branch on tmp!=end,
 * advance ptr in the delay slot. Never span a physical page, touch MMIO,
 * write code or advance past an event. No assumptions about the game PC. */
static W stride_runs,stride_steps;
static int strides;
static inline int stride_head(W pc){
    W op=ram(pc);
    return (op&0xf800ffff)==0x20000004&&(pc&255)<=240&&ram(pc+4)>>26==43;
}
static int stride_loop(W pc,W end){
    W a=ram(pc),base=a>>21&31,tmp=a>>16&31,b=ram(pc+8),limit=(b>>16&31)==tmp?b>>21&31:b>>16&31;
    if(!base||!tmp||base==tmp||limit==base||limit==tmp||
       ram(pc+4)!=(0xac000000u|base<<21|tmp<<16)||
       (b!=(0x1400fffdu|tmp<<21|limit<<16)&&b!=(0x1400fffdu|limit<<21|tmp<<16))||
       (ram(pc+12)&0xfbffffff)!=(0x20000004u|base<<21|base<<16))return 0;
    W ptr=m.r[base],addr=ptr&0x1fffffff,diff=m.r[limit]-ptr;
    if((addr|diff)&3||!diff||addr>=RAM||((addr^(pc&(RAM-1)))>>8)==0)return 0;
    W count=ins_budget(end-m.cycle)>>2;
    W room=(256-(addr&255))>>2;
    if(count>room)count=room;
    if(count>diff/4)count=diff/4;
    if(count<2)return 0;
    dirty_page(addr>>8);
    for(W i=0;i<count;i++){
        ptr+=4;
        memcpy(ram_mem+addr+4*i,&ptr,4);
    }
    m.r[base]=m.r[tmp]=ptr;
    if(ptr==m.r[limit])jump(pc+16);
    m.cycle+=ins_cycles*4*count;m.fast+=4*count;
    stride_runs++;stride_steps+=4*count;
    return 1;
}
