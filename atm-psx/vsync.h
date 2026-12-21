#pragma once
/* Recognize the paired SDK waits, not a title or a fixed address. */
static inline int sdk_double_wait(W pc,W op){
    W a=pc&(RAM-1);
    return op==0x18800007&&a<RAM-96&&!ram(a+4)&&ram(a+20)==0x2442ffff&&
       ram(a+28)==0x00441021&&ram(a+40)==0x18800002&&ram(a+48)==0x2485ffff&&
       ram(a+52)>>26==3&&ram(a+52)==ram(a+88)&&ram(a+92)==0x24840001;
}
