/* XGB35 only. Use the pinned OpenATM fbdev backend for window validation,
 * SGX memory ownership and vblank pan. The panel exposes two scanout pages.
 * Three separate SGX render targets let EGL submit while the panel latches. */
#include "services.h"
#include <stdlib.h>
static IMG_UINT32 staging_flags(void){
    return getenv("ATM_PSX_WC")?PVRSRV_MEM_WRITECOMBINE:PVRSRV_MEM_CACHED;
}
#define WSEGL_GetFunctionTablePointer base_functions
#include "wsegl-fbdev.c"
#undef WSEGL_GetFunctionTablePointer
#include <pthread.h>
#include <arm_neon.h>
#include "../affinity.h"

enum { SLOTS=3, TRACE_LIMIT=4200 };
typedef struct {
    FbWindow *screen,*slot[SLOTS];
    unsigned fence[SLOTS],write,read,queued,failed,stop,started,bench;
    pthread_mutex_t lock;
    pthread_cond_t cv;
    pthread_t tid;
    uint64_t blocked,done[TRACE_LIMIT],gpu,copy,pan_ns;
    unsigned submitted,flips,verified,cached;
    FILE *movie;
    uint32_t samples;
} Queue;

static WSEGLError lcd_open(NativeDisplayType display,WSEGLDisplayHandle *handle,
                           const WSEGLCaps **available,WSEGLConfig **cfg){
    WSEGLError result=open_display(display,handle,available,cfg);
    if(result==WSEGL_SUCCESS){async_display=0;*available=async_caps;}
    return result;
}
static void copy565(unsigned char *dst,const unsigned char *src,size_t bytes){
    /* Both mappings are page aligned and the stride is a multiple of 64. */
    for(size_t i=0;i<bytes;i+=64){
        uint8x16_t a=vld1q_u8(src+i),b=vld1q_u8(src+i+16);
        uint8x16_t c=vld1q_u8(src+i+32),d=vld1q_u8(src+i+48);
        vst1q_u8(dst+i,a);vst1q_u8(dst+i+16,b);
        vst1q_u8(dst+i+32,c);vst1q_u8(dst+i+48,d);
    }
    __sync_synchronize();
}
/* CPU writes the initial black page only. Clean and invalidate it before
 * the first render, then invalidate after each completed SGX write. */
static int flush_cpu(FbWindow *b){
    PVRSRV_MISC_INFO info={
        .ui32StateRequest=PVRSRV_MISC_INFO_CPUCACHEOP_PRESENT,
        .sCacheOpCtl={.eCacheOpType=PVRSRV_MISC_INFO_CPUCACHEOP_FLUSH,
            .u.psClientMemInfo=b->mem,.pvBaseVAddr=b->mem->pvLinAddr,.ui32Length=b->length}
    };
    return PVRSRVGetMiscInfo(b->connection,&info)==PVRSRV_OK;
}
static int present(Queue *q,unsigned i){
    FbWindow *w=q->screen;
    PVRSRV_CLIENT_MEM_INFO *mem=q->slot[i]->mem;
    volatile PVRSRV_SYNC_DATA *sync=mem->psClientSyncInfo->psSyncData;
    const struct timespec pause={0,150000};
    uint64_t start=now();
    while((int32_t)(sync->ui32WriteOpsComplete-q->fence[i])<0){
        if(now()-start>500000000ull)return 1;
        nanosleep(&pause,NULL);
    }
    __sync_synchronize();
    uint64_t ready=now();
    size_t bytes=w->stride*w->height;
    unsigned char *dst=(unsigned char*)w->pixels+w->back*w->stride;
    if(q->cached&&!flush_cpu(q->slot[i]))return 4;
    copy565(dst,mem->pvLinAddr,bytes);
    if(q->bench){
        /* Deterministic samples across the final rotated image, including
         * every reuse of a slot. Compare cached and uncached runs. */
        const uint32_t *p=mem->pvLinAddr;
        for(size_t j=0;j<bytes/4;j+=257)q->samples=(q->samples^p[j])*16777619u;
    }
    uint64_t copied=now();
    if(pan(w,w->back))return 2;
    unsigned old=w->front;w->front=w->back;w->back=old;
    uint64_t end=now();
    q->gpu+=ready-start;q->copy+=copied-ready;q->pan_ns+=end-copied;
    if(q->bench&&q->flips<TRACE_LIMIT)q->done[q->flips]=end;
    /* The completed SGX slot still belongs to the presenter. Read it
     * before releasing it, avoiding slow reads from uncached /dev/fb0. */
    if(q->movie&&q->flips<244){
        uint64_t stamp=end/1000;
        if(fwrite(&stamp,8,1,q->movie)!=1||fwrite(mem->pvLinAddr,bytes,1,q->movie)!=1)return 5;
    }
    q->flips++;
    if(q->bench&&q->flips==5){
        struct fb_var_screeninfo v;
        if(ioctl(w->fd,FBIOGET_VSCREENINFO,&v)||v.yoffset!=w->front||
           memcmp(dst,mem->pvLinAddr,bytes))return 3;
        q->verified=1;
    }
    return 0;
}
static void *flip_thread(void *arg){
    pin_worker(2,"lcd",NULL);
    Queue *q=arg;
    pthread_mutex_lock(&q->lock);
    for(;;){
        while(!q->queued&&!q->stop)pthread_cond_wait(&q->cv,&q->lock);
        if(!q->queued)break;
        unsigned i=q->read;
        pthread_mutex_unlock(&q->lock);
        int fail=present(q,i);
        pthread_mutex_lock(&q->lock);
        q->read=(i+1)%SLOTS;q->queued--;
        if(fail&&!q->failed)q->failed=fail;
        pthread_cond_broadcast(&q->cv);
    }
    pthread_mutex_unlock(&q->lock);
    return NULL;
}
static WSEGLError lcd_delete(WSEGLDrawableHandle handle){
    Queue *q=handle;
    if(!q)return WSEGL_BAD_DRAWABLE;
    if(q->started){
        pthread_mutex_lock(&q->lock);q->stop=1;pthread_cond_signal(&q->cv);
        pthread_mutex_unlock(&q->lock);
        pthread_join(q->tid,NULL);
        fprintf(stderr,"PSX_LCD submitted=%u flips=%u failed=%u verified=%u blocked_us=%llu fence_us=%llu copy_us=%llu pan_us=%llu\n",
            q->submitted,q->flips,q->failed,q->verified,(unsigned long long)(q->blocked/1000),
            (unsigned long long)(q->gpu/1000),(unsigned long long)(q->copy/1000),(unsigned long long)(q->pan_ns/1000));
        if(q->bench){
            fprintf(stderr,"PSX_SCAN cached=%u samples=%08x\n",q->cached,q->samples);
            for(unsigned i=0;i<q->flips&&i<TRACE_LIMIT;i++)
                fprintf(stderr,"PSX_FLIP %u %llu\n",i+1,(unsigned long long)(q->done[i]/1000));
        }
    }
    if(q->movie&&fclose(q->movie))fprintf(stderr,"LCD movie close failed\n");
    for(unsigned i=0;i<SLOTS;i++)if(q->slot[i])destroy_window(q->slot[i]);
    if(q->screen)destroy_window(q->screen);
    pthread_cond_destroy(&q->cv);pthread_mutex_destroy(&q->lock);
    free(q);
    return WSEGL_SUCCESS;
}
static WSEGLError lcd_window(WSEGLDisplayHandle display,WSEGLConfig *config,
                              WSEGLDrawableHandle *out,NativeWindowType window,
                              WSEGLRotationAngle *rotation){
    if((uintptr_t)window!=1)return WSEGL_BAD_NATIVE_WINDOW;
    Queue *q=calloc(1,sizeof *q);
    if(!q)return WSEGL_OUT_OF_MEMORY;
    if(pthread_mutex_init(&q->lock,NULL)){free(q);return WSEGL_OUT_OF_MEMORY;}
    if(pthread_cond_init(&q->cv,NULL)){pthread_mutex_destroy(&q->lock);free(q);return WSEGL_OUT_OF_MEMORY;}
    WSEGLDrawableHandle base;
    if(create_window(display,config,&base,window,rotation)!=WSEGL_SUCCESS)goto fail;
    FbWindow *w=q->screen=base;
    if(w->initial.yres_virtual!=2*w->height||w->stride!=w->width*2)goto fail;
    q->cached=staging_flags()==PVRSRV_MEM_CACHED;
    for(unsigned i=0;i<SLOTS;i++){
        /* A negative fd selects the driver's SGX general heap. No framebuffer
         * page is ever returned to EGL as a render target. */
        FbWindow *b=q->slot[i]=calloc(1,sizeof *b);
        if(!b)goto fail;
        b->fd=-1;b->pixels=MAP_FAILED;
        b->length=(w->stride*w->height+4095u)&~4095u;
        if(map_pixels(b)!=PVRSRV_OK||!b->mem||!b->mem->pvLinAddr||
           !b->mem->psClientSyncInfo||!b->mem->psClientSyncInfo->psSyncData)goto fail;
        memset(b->mem->pvLinAddr,0,b->length);
        if(q->cached&&!flush_cpu(b))goto fail;
        q->fence[i]=b->mem->psClientSyncInfo->psSyncData->ui32WriteOpsPending;
    }
    q->bench=getenv("ATM_PSX_BENCH")!=NULL;
    if(q->bench&&getenv("ATM_PSX_RECORD_LCD")&&w->width==320&&w->height==480){
        q->movie=fopen("movie.raw","wbx");
        if(!q->movie)goto fail;
    }
    if(pthread_create(&q->tid,NULL,flip_thread,q))goto fail;
    q->started=1;*out=q;
    fprintf(stderr,"PSX_LCD ring=3 scanout=2 bytes=%zu\n",SLOTS*q->slot[0]->length);
    return WSEGL_SUCCESS;
fail:
    fprintf(stderr,"PSX_LCD initialization failed\n");
    lcd_delete(q);
    return WSEGL_BAD_NATIVE_WINDOW;
}
static WSEGLDrawableParams params(Queue *q,unsigned i){
    FbWindow *w=q->screen;
    PVRSRV_CLIENT_MEM_INFO *mem=q->slot[i]->mem;
    return (WSEGLDrawableParams){
        .ui32Width=w->width,.ui32Height=w->height,.ui32Stride=w->stride/2,
        .ePixelFormat=WSEGL_PIXELFORMAT_RGB565,.pvLinearAddress=mem->pvLinAddr,
        .ui32HWAddress=mem->sDevVAddr.uiAddr,.hPrivateData=mem,.eRotationAngle=WSEGL_ROTATE_0
    };
}
static WSEGLError lcd_buffers(WSEGLDrawableHandle handle,WSEGLDrawableParams *src,WSEGLDrawableParams *dst){
    Queue *q=handle;
    if(!q)return WSEGL_BAD_DRAWABLE;
    *src=params(q,(q->write+SLOTS-1)%SLOTS);
    *dst=params(q,q->write);
    return WSEGL_SUCCESS;
}
static WSEGLError lcd_swap(WSEGLDrawableHandle handle,unsigned long count){
    (void)count;
    Queue *q=handle;
    if(!q)return WSEGL_BAD_DRAWABLE;
    unsigned i=q->write;
    unsigned fence=q->slot[i]->mem->psClientSyncInfo->psSyncData->ui32WriteOpsPending;
    if(fence==q->fence[i])return WSEGL_BAD_DRAWABLE;
    pthread_mutex_lock(&q->lock);
    q->fence[i]=fence;q->submitted++;q->queued++;
    pthread_cond_signal(&q->cv);
    uint64_t start=now();
    while(q->queued==SLOTS)pthread_cond_wait(&q->cv,&q->lock);
    q->blocked+=now()-start;
    q->write=(i+1)%SLOTS;
    int error=q->failed;
    pthread_mutex_unlock(&q->lock);
    return error?WSEGL_BAD_DRAWABLE:WSEGL_SUCCESS;
}
static WSEGLError lcd_disconnect(WSEGLDrawableHandle handle){
    Queue *q=handle;
    if(!q)return WSEGL_BAD_DRAWABLE;
    pthread_mutex_lock(&q->lock);
    while(q->queued)pthread_cond_wait(&q->cv,&q->lock);
    pthread_mutex_unlock(&q->lock);
    return disconnect_window(q->screen);
}
static WSEGLError no_pixmap(WSEGLDisplayHandle d,WSEGLConfig *c,WSEGLDrawableHandle *out,
                            NativePixmapType native,WSEGLRotationAngle *rot){
    return WSEGL_BAD_NATIVE_PIXMAP;
}
static WSEGL_FunctionTable table;
static pthread_once_t once=PTHREAD_ONCE_INIT;
static void setup(void){
    table=*base_functions();
    table.pfnWSEGL_InitialiseDisplay=lcd_open;
    table.pfnWSEGL_CreateWindowDrawable=lcd_window;
    table.pfnWSEGL_CreatePixmapDrawable=no_pixmap;
    table.pfnWSEGL_DeleteDrawable=lcd_delete;
    table.pfnWSEGL_SwapDrawable=lcd_swap;
    table.pfnWSEGL_GetDrawableParameters=lcd_buffers;
    table.pfnWSEGL_DisconnectDrawable=lcd_disconnect;
}
WSEGL_EXPORT const WSEGL_FunctionTable *WSEGL_GetFunctionTablePointer(void){
    pthread_once(&once,setup);
    return &table;
}
