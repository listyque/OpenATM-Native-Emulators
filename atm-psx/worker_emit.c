#ifdef EMIT_WORKER
#include "psx.h"
static W ins_cycles=2;
static inline void charge_ins(W n){m.cycle+=ins_cycles*n;}
static inline W ins_budget(W c){return c>>1;}
static B address_kinds[RAM/4];
static W memory_epoch[RAM/256];
static int regions,specialize_mem;
static void *snapshot;
static W snapshot_word(W a);
#define ram(a) snapshot_word(a)
#include "armjit.h"
static W snapshot_word(W a){
    CompileJob *j=snapshot;
    W i=(a-j->pc)>>2;
    if(i>=j->count){j->invalid=1;return 0;}
    return j->words[i];
}
#endif
