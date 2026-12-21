#pragma once
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>

/* Respect a restricted launcher CPU mask. Leave one CPU for system work
 * and keep the original mask for the frontend's main thread. */
extern cpu_set_t psx_child_mask;
static inline int pin_worker(int rank,const char *label,cpu_set_t *restore){
    cpu_set_t allowed;
    if(getenv("ATM_PSX_FREE_CPUS")||sched_getaffinity(0,sizeof allowed,&allowed)||
       CPU_COUNT(&allowed)<4)return 0;
    for(int i=CPU_SETSIZE-1;i>=0;i--){
        if(!CPU_ISSET(i,&allowed)||rank--!=0)continue;
        if(restore)*restore=allowed;
        CPU_ZERO(&allowed);CPU_SET(i,&allowed);
        if(sched_setaffinity(0,sizeof allowed,&allowed))return 0;
        fprintf(stderr,"PSX_WORKER %s cpu=%d\n",label,i);
        return 1;
    }
    return 0;
}

/* Helpers are created by the already pinned simulation thread. Restore
 * its original permitted set before selecting a different CPU. */
static inline void pin_child(int rank,const char *label){
    if(CPU_COUNT(&psx_child_mask)>=4)
        sched_setaffinity(0,sizeof psx_child_mask,&psx_child_mask);
    pin_worker(rank,label,NULL);
}
