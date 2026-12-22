#ifdef CORE
#include "psx.h"
#include <GLES2/gl2.h>
#include <stddef.h>
#include "atlas.h"
#include "viewport.h"
#include "commands.h"

typedef struct { I x,y,u,v,left,up,right,bottom; W color; union { float z; W packed; }; } Vertex;
enum { CAP=4096, BANK_VERTS=2*CAP, MIXED=6, GROUPS=7 };
/* A stream slot stays owned until the frontend consumes END. The first
 * flush can therefore lend its arrays directly to GLES. A second flush
 * uses copied packets so no pointer can refer to overwritten vertices. */
static Vertex (*banks)[GROUPS][BANK_VERTS],scratch[GROUPS][BANK_VERTS];
static Vertex (*batch)[BANK_VERTS]=scratch;
#include "project_sgx.h"
#include "motion.h"
#include "mirror_uv.h"
static W mirrored_groups;
static Motion *motion,*recording;
static W borrowed_bytes;
static int copy_vertices;
static int decode_only,sync_upload,sampled,indexed,use_vbo,no_opaque;
int fixed_atlas;
static W tex[2],suppressed,ebo,vbo[4],vbo_idx,opaque_draws;
static void bind_page(W i){glBindTexture(GL_TEXTURE_2D,tex[i]);}
static void update_page(W x,W y,W w,W h,const H *data){
    glTexSubImage2D(GL_TEXTURE_2D,0,x,y,w,h,GL_RGBA,GL_UNSIGNED_SHORT_5_5_5_1,data);
}
#include "mirror.h"
static struct { W state, start, tris; } run[CAP];
static W used[GROUPS],used_tris[GROUPS],runs,layer,program[5],page,output;
static int layers,nearest,layout_set;
static W dropped,prepared_us,parts,stream_bytes;
static uint64_t prep_total;
static const W widths[]={256,320,512,640};
static H *pixels;
static W pixels_cap;
#include "uploads.h"
static uint64_t unpack_ns,upload_ns,unpack_frame,upload_frame;
W gpu_unpack_us,gpu_submit_us;
static GLint scale[5];
static int program_count;
static W centered_draws;
static W prev_mode,origin,offset,area,end_area,culled;
static int dx,dy,clip_x0,clip_y0,clip_x1,clip_y1;
static W hits,misses,resets,texture_bytes;
static W window,windowed,split,ignored;
static int no_window,legacy_blend,has_stencil,stencil_on;
static int stencil_emitted,opaque_used;
static W mask_mode,mask_used,opaque_mask;
enum { PGXP_MAP=16384 };
typedef struct { W key; H gen,ref; B sub; } PgxpSlot;
static PgxpSlot pgxp_map[PGXP_MAP];
static H pgxp_gen=1;
static W pgxp_verts,pgxp_hits;
static void pgxp_range(const Stream *stream,W first,W limit){
    if(!pgxp_enabled)return;
    for(W i=first;i<limit;i++){
        W k=stream->pgxp[i].key;
        PgxpSlot *s=pgxp_map+((k*2654435761u)>>18);
        s->key=k;s->gen=pgxp_gen;s->sub=stream->pgxp[i].sub;
        s->ref=sgx_project&&stream->pgxp[i].source?i+1:0;
    }
}
W draws,triangles,uploads,bytes,skipped;
static const char vs[]=
    "attribute vec4 xyuv,base,rgb;attribute float z;varying highp vec2 uv;varying highp vec4 bounds;"
    "varying lowp vec4 col;uniform vec2 scale;void main(){"
    "gl_Position=vec4(xyuv.xy*scale+vec2(-1.,1.),z,1.);"
    "uv=xyuv.zw/vec2(4096.,2048.);bounds=base/vec4(4096.,2048.,4096.,2048.);col=rgb;}";
static const char fs[]=
    "precision mediump float;uniform sampler2D atlas;varying highp vec2 uv;varying highp vec4 bounds;"
    "varying lowp vec4 col;void main(){\n"
    "#if MODE > 2\n#define TEXCOORD uv\n#else\n#define TEXCOORD clamp(uv,bounds.xy,bounds.zw)\n#endif\n"
    "#if MODE == 2 || MODE == 4\n"
    "mediump vec4 c=texture2D(atlas,TEXCOORD);"
    "gl_FragColor=vec4(c.rgb*col.rgb*1.9921875,col.a);\n"
    "#elif MODE == 1 || MODE == 3\n"
    "mediump vec4 c=texture2D(atlas,TEXCOORD);"
    "if(c.a<0.5)discard;"
    /* Only the zero word is transparent, so the atlas is premultiplied.
     * Remove the coverage weight from the surviving edge colour. */
    "gl_FragColor=vec4(c.rgb*col.rgb*(1.9921875/max(c.a,0.5)),col.a);\n"
    "#else\n"
    "gl_FragColor=vec4(col.rgb*1.9921875,col.a);\n"
    "#endif\n"
    "}";
static GLuint compile(W type,const char *s,int bits){
    GLuint sh=glCreateShader(type);
    char def[64];snprintf(def,sizeof def,"#define MODE %d\n#define LIGHT %d\n",bits,sgx_light);
    const char *src[]={def,s};
    glShaderSource(sh,2,src,NULL);glCompileShader(sh);
    GLint ok;glGetShaderiv(sh,GL_COMPILE_STATUS,&ok);
    if(!ok){char msg[2048];glGetShaderInfoLog(sh,sizeof msg,NULL,msg);fprintf(stderr,"shader %s\n",msg);return 0;}
    return sh;
}
int gpu_init(void){
    const char *renderer=(const char*)glGetString(GL_RENDERER);
    if(!renderer||!strstr(renderer,"SGX"))return 0;
    fprintf(stderr,"ATM PSX renderer=%s\n",renderer);
    centered_draws=mirrored_groups=0;
    reuse_vbo=!!getenv("ATM_PSX_STATIC_VBO");
    lit=cued=0;
    cache_hits=cache_miss=cache_saved=projected=submitted=0;
    program_count=getenv("ATM_PSX_CENTERED_UV")?5:3;
    for(int i=0;i<program_count;i++){
        GLuint a=compile(GL_VERTEX_SHADER,sgx_project?project_vs:vs,sgx_project?i:0),b=compile(GL_FRAGMENT_SHADER,fs,i);
        if(!a||!b)return 0;
        GLuint p=program[i]=glCreateProgram();glAttachShader(p,a);glAttachShader(p,b);
        glBindAttribLocation(p,0,"xyuv");glBindAttribLocation(p,1,"base");glBindAttribLocation(p,2,"rgb");
        glBindAttribLocation(p,3,sgx_project?"params":"z");
        if(sgx_project){
            glBindAttribLocation(p,4,"rx");glBindAttribLocation(p,5,"ry");glBindAttribLocation(p,6,"point");
            if(sgx_light)glBindAttribLocation(p,7,"shade");
        }
        glLinkProgram(p);glDeleteShader(a);glDeleteShader(b);
        GLint ok;glGetProgramiv(p,GL_LINK_STATUS,&ok);
        if(!ok){char msg[2048];glGetProgramInfoLog(p,sizeof msg,NULL,msg);fprintf(stderr,"link %s\n",msg);return 0;}
        if(sgx_light)lamp_location[i]=glGetUniformLocation(p,"lamp[0]");
        scale[i]=glGetUniformLocation(p,"scale");
        glUseProgram(p);glUniform1i(glGetUniformLocation(p,"atlas"),0);
    }
    indexed=!getenv("ATM_PSX_NO_INDEXED");
    use_vbo=!!getenv("ATM_PSX_VBO");
    no_opaque=!!getenv("ATM_PSX_NO_OPAQUE_SHADER");
    ebo=0;memset(vbo,0,sizeof vbo);vbo_idx=opaque_draws=0;
    if(indexed){
        static H idx[6*(BANK_VERTS/4)];
        for(W i=0;i<BANK_VERTS/4;i++){
            idx[6*i+0]=4*i+0;idx[6*i+1]=4*i+1;idx[6*i+2]=4*i+2;
            idx[6*i+3]=4*i+1;idx[6*i+4]=4*i+2;idx[6*i+5]=4*i+3;
        }
        glGenBuffers(1,&ebo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,ebo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER,sizeof idx,idx,GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,0);
    }
    if(use_vbo)glGenBuffers(4,vbo);
    mirror_reset(!!getenv("ATM_PSX_TWO_ATLAS"));
    sync_upload=!!getenv("ATM_PSX_SYNC_UPLOAD");
    sampled=fixed_atlas=suppressed=0;
    tex[0]=tex[1]=0;glGenTextures(mirror.enabled?2:1,tex);
    glActiveTexture(GL_TEXTURE0);
    if(indexed&&getenv("ATM_PSX_MOTION")){
        motion=calloc(1,sizeof *motion);
        if(motion)motion->disable_prediction=!!getenv("ATM_PSX_NO_PREDICT");
    }
    nearest=getenv("ATM_PSX_NEAREST")!=NULL;
    no_window=getenv("ATM_PSX_NO_WINDOW")!=NULL;
    legacy_blend=getenv("ATM_PSX_LEGACY_BLEND")!=NULL;
    window=no_window?0:m.draw[2]&0xfffff;
    windowed=split=ignored=0;
    has_stencil=stencil_on=stencil_emitted=opaque_used=0;mask_mode=mask_used=opaque_mask=0;
    memset(pgxp_map,0,sizeof pgxp_map);pgxp_gen=1;pgxp_verts=pgxp_hits=0;
    copy_vertices=!!getenv("ATM_PSX_COPY_VERTICES");
    borrowed_bytes=0;decode_only=0;batch=scratch;
    begin_packets(0);
    layout_set=0;dropped=parts=stream_bytes=prepared_us=0;prep_total=0;
    GLint filter=nearest?GL_NEAREST:GL_LINEAR;
    for(int i=0;i<=mirror.enabled;i++){
        bind_page(i);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,filter);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,filter);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,ATLAS_W,ATLAS_H,0,GL_RGBA,GL_UNSIGNED_SHORT_5_5_5_1,NULL);
        GLenum err=glGetError();
        if(err){
            if(!i||err!=GL_OUT_OF_MEMORY)return 0;
            mirror_reset(0);
            fprintf(stderr,"PSX second atlas unavailable, using one page\n");
        }
    }
    bind_page(0);
    atlas_reset();
    hits=misses=resets=texture_bytes=0;
    batching=!getenv("ATM_PSX_NO_BATCH");
    staged=patch_count=merged=0;
    unpack_ns=upload_ns=unpack_frame=upload_frame=0;
    output=0;layer=runs=0;culled=0;memset(used,0,sizeof used);memset(used_tris,0,sizeof used_tris);
    prev_mode=~0u;page=m.draw[1];origin=area=m.draw[3];end_area=m.draw[4];offset=m.draw[5];dx=dy=0;
    return glGetError()==GL_NO_ERROR;
}
void gpu_report(void){
    fprintf(stderr,"PSX_MIRRORED groups=%u\n",mirrored_groups);
    if(program_count==5)fprintf(stderr,"PSX_CENTERED draws=%u\n",centered_draws);
    if(motion)fprintf(stderr,"PSX_MOTION gaps=%u available=%u generated=%u matched=%u moved=%u rejected=%u predicted=%u\n",
        motion->gaps,motion->available,motion->generated,motion->matched,motion->moved,motion->rejected,motion->predicted);
    fprintf(stderr,"PSX_GPU indexed=%d vbo=%d opaque_shader=%d opaque_draws=%u culled=%u\n",
            indexed,use_vbo,!no_opaque,opaque_draws,culled);
    fprintf(stderr,"PSX_MIRROR enabled=%d rotations=%u replayed=%u overflow=%u suppressed=%u sync=%d\n",
            mirror.enabled,mirror.rotations,mirror.replayed,mirror.overflow,suppressed,sync_upload);
    fprintf(stderr,"PSX_VERTEX borrowed=%u\n",borrowed_bytes);
    fprintf(stderr,"PSX_UPLOAD batch=%d merged=%u unpack_us=%llu submit_us=%llu\n",
            batching,merged,unpack_ns/1000,upload_ns/1000);
    fprintf(stderr,"PSX_PREP threaded=%d prep_us=%llu operations=%u payload=%u\n",
            threaded,prep_total,parts,stream_bytes);
    fprintf(stderr,"PSX_STATE windowed=%u split=%u ignored=%u\n",windowed,split,ignored);
    fprintf(stderr,"PSX_LIGHT active=%d normal=%u cue=%u\n",sgx_light,lit,cued);
    fprintf(stderr,"PSX_PROJECT active=%d vertices=%u total=%u static=%d hits=%u misses=%u saved=%u\n",
            sgx_project,projected,submitted,reuse_vbo,cache_hits,cache_miss,cache_saved);
    fprintf(stderr,"PSX_PGXP enabled=%d verts=%u hits=%u\n",pgxp_enabled,pgxp_verts,pgxp_hits);
    if(getenv("ATM_PSX_BENCH"))
        fprintf(stderr,"PSX_ATLAS hits=%u misses=%u resets=%u entries=%u upload_bytes=%u\n",
                hits,misses,resets,allocated,texture_bytes);
}
void gpu_stop(void){
    static_stop();
    free(motion);motion=recording=NULL;
    for(int i=0;i<program_count;i++){glDeleteProgram(program[i]);program[i]=0;}
    if(ebo){glDeleteBuffers(1,&ebo);ebo=0;}
    if(use_vbo){glDeleteBuffers(4,vbo);memset(vbo,0,sizeof vbo);}
    glDeleteTextures(tex[1]?2:1,tex);tex[0]=tex[1]=0;
    free(banks);banks=NULL;free(pixels);pixels=NULL;pixels_cap=0;
    mirror_free();free_packets();
}
static void draw_batch(const void *v,W n,W state,W tris){
    W shader=state&3;
    /* Polygon UVs are stored at texel centres and remain inside their
     * bounds under affine interpolation. Sprites use edge coordinates
     * and still require the per-fragment clamp, including mixed batches. */
    if(shader&&program_count==5&&indexed){
        W i=0;
        if(state&32){
            const Vertex *p=v;
            for(;i<n;i+=4)if(!(p[i].u&1))break;
        }
        if(!(state&32)||i==n){shader+=2;centered_draws++;}
    }
    glUseProgram(program[shader]);
    set_lamp(shader);
    if((state&3)==2)opaque_draws++;
    if(state&4){
        W blend=(state>>3)&3;
        glEnable(GL_BLEND);
        glBlendEquationSeparate(blend==2?GL_FUNC_REVERSE_SUBTRACT:GL_FUNC_ADD,GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA,blend?GL_ONE:GL_ONE_MINUS_SRC_ALPHA,GL_ZERO,GL_ONE);
    }
    else glDisable(GL_BLEND);
    if(stencil_on){
        W mask=(state>>7)&3,check=mask&2,set=(mask&1)|!!(state&64);
        if(check){
            glStencilFunc(GL_EQUAL,0,1);
            glStencilOp(GL_KEEP,GL_KEEP,set?GL_INVERT:GL_KEEP);
        }else{
            glStencilFunc(GL_ALWAYS,set,1);
            glStencilOp(GL_KEEP,GL_KEEP,GL_REPLACE);
        }
    }
    const B *base=v;
    int resident=!sgx_project&&static_bind(v,n,sizeof(Vertex));
    if(resident)base=NULL;
    else if(use_vbo){
        glBindBuffer(GL_ARRAY_BUFFER,vbo[vbo_idx++&3]);
        glBufferData(GL_ARRAY_BUFFER,n*sizeof(Vertex),v,GL_STREAM_DRAW);
        base=NULL;
    }
    glVertexAttribPointer(0,4,GL_SHORT,GL_FALSE,sizeof(Vertex),base);
    glVertexAttribPointer(1,4,GL_SHORT,GL_FALSE,sizeof(Vertex),base+offsetof(Vertex,left));
    glVertexAttribPointer(2,4,GL_UNSIGNED_BYTE,GL_TRUE,sizeof(Vertex),base+offsetof(Vertex,color));
    if(sgx_project)project_bind(v,n,state&3);
    else glVertexAttribPointer(3,1,GL_FLOAT,GL_FALSE,sizeof(Vertex),base+offsetof(Vertex,z));
    if(resident)glBindBuffer(GL_ARRAY_BUFFER,0);
    if(state&32)glDrawElements(GL_TRIANGLES,(n/4)*6,GL_UNSIGNED_SHORT,NULL);
    else glDrawArrays(GL_TRIANGLES,0,n);
    draws++;triangles+=tris;bytes+=n*sizeof(Vertex);
}
static void execute(const Command *cmd,const void *data){
    if(recording)motion_record(recording,cmd,data);
    parts++;
    if(decode_only&&cmd->op!=END)return;
    switch(cmd->op){
    case DRAW:
        draw_batch(data,cmd->a,cmd->b,cmd->c);
        sampled|=!!(cmd->b&3);
        stream_bytes+=cmd->a*sizeof(Vertex);
        break;
    case UPLOAD:{
        uint64_t start=profiling?profile_ns():0;
        /* Without EGL swaps this SGX driver retains earlier atlas
         * revisions. The isolated draw probe freezes the warm-up atlas. */
        if(fixed_atlas){suppressed++;break;}
        if(sync_upload&&sampled){glFinish();sampled=0;}
        mirror_write(cmd->a,cmd->b,cmd->c,cmd->d,data);
        if(profiling)upload_frame+=profile_ns()-start;
        uploads++;bytes+=cmd->c*cmd->d*2;stream_bytes+=cmd->c*cmd->d*2;
        break;
    }
    case DEPTH:
        if(cmd->a==2){glDisable(GL_DEPTH_TEST);glDepthMask(GL_FALSE);}
        else if(cmd->a){glEnable(GL_DEPTH_TEST);glDepthMask(GL_TRUE);glClear(GL_DEPTH_BUFFER_BIT);}
        else glDepthMask(GL_FALSE);
        break;
    case CLIP:
        if(cmd->a==~0u)glDisable(GL_SCISSOR_TEST);
        else {glEnable(GL_SCISSOR_TEST);glScissor(cmd->a,cmd->b,cmd->c,cmd->d);}
        break;
    case CLEAR:
        glClearColor((B)cmd->a/255.f,(B)(cmd->a>>8)/255.f,(B)(cmd->a>>16)/255.f,1);
        if(has_stencil){glStencilMask(1);glClearStencil(0);glClear(GL_COLOR_BUFFER_BIT|GL_STENCIL_BUFFER_BIT);}
        else glClear(GL_COLOR_BUFFER_BIT);
        break;
    case MASK:
        if(cmd->b&&!stencil_on){glEnable(GL_STENCIL_TEST);glStencilMask(1);stencil_on=1;}
        break;
    case END:
        gpu_unpack_us=cmd->c;
        gpu_submit_us=upload_frame/1000;
        upload_ns+=upload_frame;upload_frame=0;
        skipped+=cmd->a;prepared_us=cmd->b;prep_total+=prepared_us;
        break;
    }
}
void gpu_async(int active){
    if(active&&!copy_vertices&&!banks){
        banks=malloc(3*sizeof *banks);
        if(!banks)copy_vertices=1;
    }
    begin_packets(active);
}
void gpu_cancel(void){cancel_packets();}
W gpu_cost(void){return prepared_us;}
static void send_vertices(Vertex *v,W n,W state,W tris){
    /* A chunk boundary never cuts a triangle/quad or changes draw order. */
    const W quad=!!(state&32),step=quad?4:3;
    const W limit=PAYLOAD/(step*sizeof(Vertex))*step;
    while(n){
        W count=n>limit?limit:n;
        W chunk_tris=count==n?tris:(quad?count/2:count/3);
        if(chunk_tris>tris)chunk_tris=tris;
        if(batch!=scratch){
            packet((Command){DRAW,count,state,chunk_tris},v,0,1);
            borrowed_bytes+=count*sizeof(Vertex);
        }else command((Command){DRAW,count,state,chunk_tris},v,count*sizeof(Vertex));
        n-=count;v+=count;tris-=chunk_tris;
    }
}
/* Depth represents packet order, never scene geometry. The last surviving
 * opaque fragment masks earlier blends. Later blends keep their GP0 order.
 * Uploads and clears end the sequence, preserving the accumulated color. */
static void flush(void){
    if(patch_count)flush_uploads();
    if(!layer)return;
    if(mask_used&&!stencil_emitted){command((Command){MASK,0,1},NULL,0);stencil_emitted=1;}
    if(layers){
        if(opaque_used){
            static const W order[MIXED]={0,3,2,5,1,4};
            command((Command){DEPTH,1},NULL,0);
            for(W k=0;k<MIXED;k++){W i=order[k];if(used[i])send_vertices(batch[i],used[i],(i>=3?((i-3)|32):i)|(opaque_mask<<7),used_tris[i]);}
            if(runs)command((Command){DEPTH,0},NULL,0);
        }else if(runs){
            command((Command){DEPTH,2},NULL,0);
        }
    }
    for(W i=0;i<runs;i++){
        W start=run[i].start,end=i+1<runs?run[i+1].start:used[MIXED];
        send_vertices(batch[MIXED]+start,end-start,run[i].state,run[i].tris);
    }
    memset(used,0,sizeof used);memset(used_tris,0,sizeof used_tris);layer=runs=0;opaque_used=0;batch=scratch;
}
/* Texture coordinates are stored in half texels. Clamp the footprint to
 * the primitive's own texels, including on sprites packed edge to edge. */
static int resolve(Vertex *v,W n,W cmd,W clut,W plane){
    W x=v[0].u,y=v[0].v,right=x,bottom=y;
    for(W i=1;i<n;i++){
        W u=v[i].u,t=v[i].v;
        if(u<x)x=u;
        if(t<y)y=t;
        if(u>right)right=u;
        if(t>bottom)bottom=t;
    }
    int sprite=cmd>=96;
    if(sprite){
        if(right==x||bottom==y)return 0;
        right--;bottom--;
    }
    Tile *tile=atlas_tile(page,clut,x,y,right,bottom,window,plane);
    if(!tile){
        flush();atlas_reset();resets++;
        tile=atlas_tile(page,clut,x,y,right,bottom,window,plane);
        if(!tile){dropped++;return 0;}
    }
    if(tile->dirty){
        W size=tile->w*tile->h*2;
        W need=size/2;
        if(need<UPLOAD_PIXELS)need=UPLOAD_PIXELS;
        if(need>pixels_cap){
            if(patch_count)flush_uploads();
            H *next=realloc(pixels,need*sizeof(H));
            if(!next){dropped++;return 0;}
            pixels=next;pixels_cap=need;
        }
        H *dst=reserve_tile(size/2);
        uint64_t start=profiling?profile_ns():0;
        unpack_tile(tile,dst);
        if(profiling)unpack_frame+=profile_ns()-start;
        if(!tile->visible){tile->dirty=0;return 0;}
        submit_tile(tile->x,tile->y,tile->w,tile->h);
        texture_bytes+=size;misses++;
        tile->dirty=0;
    }else hits++;
    if(!tile->visible)return 0;
    int ox=tile->x-tile->u,oy=tile->y-tile->v;
    for(W i=0;i<n;i++){
        v[i].u=2*(v[i].u+ox)+!sprite;
        v[i].v=2*(v[i].v+oy)+!sprite;
        v[i].left=2*(x+ox)+1;v[i].up=2*(y+oy)+1;
        v[i].right=2*(right+ox)+1;v[i].bottom=2*(bottom+oy)+1;
    }
    return tile->opaque&&!no_opaque?2:1;
}
static void submit_plane(Vertex *v,W n,W cmd,W clut,W plane){
    W mode=cmd&4?resolve(v,n,cmd,clut,plane):0;
    if((cmd&4)&&!mode)return;
    W blend=(page>>5)&3;
    if(legacy_blend&&blend!=1)blend=0;
    W quad=indexed&&n==4&&(!(cmd&2)||cmd>=96);
    W s=mode|((cmd&2)?(4|(blend<<3)):0)|(quad?32:0)|(mask_used&&plane==STP_TEXELS?64:0)|(mask_mode<<7);
    W bucket=layers&&!(s&4)?(mode+(quad?3:0)):MIXED;
    W need=quad?4:(n==4?6:3);
    if(bucket!=MIXED&&((opaque_used&&mask_mode!=opaque_mask)||(runs&&(mask_mode&2))))flush();
    if(layer==CAP||used[bucket]+need>BANK_VERTS)flush();
    if(bucket!=MIXED&&!opaque_used){opaque_mask=mask_mode;opaque_used=1;}
    if(bucket==MIXED&&(!runs||run[runs-1].state!=s)){
        run[runs].start=used[MIXED];run[runs].tris=0;run[runs++].state=s;
    }
    float z=(float)++layer*(2.f/CAP)-1.f;
    if(recording)recording->ids[layer]=recording->id;
    for(W i=0;i<n;i++){
        if(sgx_project)v[i].packed=(v[i].packed<<12)|(layer-1);
        else v[i].z=z;
        W rgb=v[i].color&0xffffff;
        if(mode&&(cmd&1))rgb=0x808080;
        if(!mode)rgb=(rgb&0xfefefe)>>1;
        W alpha=!(s&4)?255:blend==0?128:blend==3?64:255;
        v[i].color=rgb|(alpha<<24);
    }
    Vertex *dst=batch[bucket]+used[bucket];
    W tris=n==4?2:1;
    if(quad){
        dst[0]=v[0];dst[1]=v[1];dst[2]=v[2];dst[3]=v[3];
        used[bucket]+=4;
    }else{
        dst[0]=v[0];dst[1]=v[1];dst[2]=v[2];
        if(n==4){dst[3]=v[1];dst[4]=v[2];dst[5]=v[3];}
        used[bucket]+=need;
    }
    used_tris[bucket]+=tris;
    if(bucket==MIXED)run[runs-1].tris+=tris;
}
static int tri_zero(Vertex a,Vertex b,Vertex c){
    return (L)(b.x-a.x)*(c.y-a.y)==(L)(c.x-a.x)*(b.y-a.y);
}
static void submit(Vertex *v,W n,W cmd,W clut){
    if((cmd&4)&&((page>>7)&3)==3){dropped++;return;}
    if((n==3&&tri_zero(v[0],v[1],v[2]))||(n==4&&tri_zero(v[0],v[1],v[2])&&tri_zero(v[1],v[2],v[3]))){
        culled++;return;
    }
    int minx=v[0].x,maxx=minx,miny=v[0].y,maxy=miny;
    for(W i=1;i<n;i++){
        if(v[i].x<minx)minx=v[i].x;if(v[i].x>maxx)maxx=v[i].x;
        if(v[i].y<miny)miny=v[i].y;if(v[i].y>maxy)maxy=v[i].y;
    }
    if(maxx<clip_x0||minx>clip_x1||maxy<clip_y0||miny>clip_y1){culled++;return;}
    if((cmd&4)&&window)windowed++;
    if((cmd&6)==6&&!legacy_blend){
        Vertex solid[4];
        memcpy(solid,v,n*sizeof *v);
        split++;
        submit_plane(solid,n,cmd&~2u,clut,SOLID_TEXELS);
        submit_plane(v,n,cmd,clut,STP_TEXELS);
    }else submit_plane(v,n,cmd,clut,ALL_TEXELS);
}
static Vertex vertex(W xy,W uv,W col,int use_pgxp){
    S x=(I)(xy<<5)>>5,y=(I)(xy>>11&0xffe0)>>5;
    S sx=(x+dx)<<3,sy=(y+dy)<<3;
    W ref=0;
    if(use_pgxp&&pgxp_enabled){
        W key=(H)x|((W)(H)y<<16);
        const PgxpSlot *s=pgxp_map+((key*2654435761u)>>18);
        pgxp_verts++;
        if(s->gen&&s->key==key&&(H)(pgxp_gen-s->gen)<=4){
            if(s->gen==pgxp_gen)ref=s->ref;
            pgxp_hits++;sx+=s->sub&7;sy+=(s->sub>>3)&7;
        }
    }
    return (Vertex){.x=(I)sx,.y=(I)sy,.u=(B)uv,.v=(B)(uv>>8),.color=col,.packed=ref};
}
/* Expand one guest pixel along the minor axis. Extend the far end
 * along the major axis so both endpoints and single dots survive. */
static void line(Vertex a,Vertex b,W cmd){
    int horizontal=abs(a.x-b.x)>=abs(a.y-b.y);
    if(horizontal?a.x>b.x:a.y>b.y){Vertex tmp=b;b=a;a=tmp;}
    if(horizontal)b.x+=8;else b.y+=8;
    Vertex v[4]={a,b,a,b};
    if(horizontal){v[2].y+=8;v[3].y+=8;}
    else {v[2].x+=8;v[3].x+=8;}
    submit(v,4,cmd&2,0);
}
void gpu_prepare(const Stream *stream,W slot);
int render(const Stream *stream,W fbo,const Stream *future){
    render_stream=stream;lamp_set=0;
    glBindFramebuffer(GL_FRAMEBUFFER,fbo);glViewport(0,0,VIDEO_W,VIDEO_H);
    if(!layout_set||output!=fbo){
        output=fbo;
        GLint depth=0,sbits=0,name=0;
        glGetIntegerv(GL_DEPTH_BITS,&depth);
        glGetIntegerv(GL_STENCIL_BITS,&sbits);
        has_stencil=sbits>=1;
        if(!layout_set)layers=depth>=16&&!getenv("ATM_PSX_ORDERED");
        layout_set=1;
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,
            GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,&name);
        fprintf(stderr,"ATM PSX depth=%d stencil=%d layers=%d target=%dx%d filter=%s fbo_tex=%d\n",
                depth,sbits,layers,VIDEO_W,VIDEO_H,nearest?"nearest":"bilinear",name);
    }
    Motion *s=!threaded&&!fixed_atlas?motion:NULL;
    int gap=s&&motion_gap(stream),middle=0;
    W generation=resets;
    if(gap){
        s->gaps++;
        if(future)s->available++;
        if(stream->mode==s->mode)middle=motion_midpoint(s,future);
        if(s->age<2)s->age++; /* No chaining of synthesized frames. */
        if(!middle)s->rejected++;
    }
    if(!stream->len&&!middle){
        if(threaded)consume_packets();
        else {pgxp_range(stream,0,stream->pgxp_len);prepared_us=0;}
        return 0;
    }
    glDisable(GL_CULL_FACE);glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);stencil_on=0;
    if(layers){glEnable(GL_DEPTH_TEST);glDepthFunc(GL_GEQUAL);glClearDepthf(0);}
    else glDisable(GL_DEPTH_TEST);
    glBindBuffer(GL_ARRAY_BUFFER,0);
    if(indexed)glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,ebo);
    glPixelStorei(GL_UNPACK_ALIGNMENT,2);
    glActiveTexture(GL_TEXTURE0);bind_page(mirror.active);mirror.new_frame=1;
    for(int i=0;i<(sgx_project?7+sgx_light:4);i++)glEnableVertexAttribArray(i);
    W w=stream->mode&64?368:widths[stream->mode&3];
    W h=stream->mode&8?256:240;
    if(stream->mode!=prev_mode){
        prev_mode=stream->mode;
        for(int i=0;i<program_count;i++){glUseProgram(program[i]);glUniform2f(scale[i],2.f/(w*8),-2.f/(h*8));}
    }
    W before=draws;
    if(threaded)consume_packets();
    else {
        if(s&&!gap){motion_begin(s,stream->mode);recording=s;}
        if(stream->len)gpu_prepare(stream,0);
        else pgxp_range(stream,0,stream->pgxp_len);
        if(recording){
            if(resets!=generation||draws==before||dropped)recording->valid=0;
            recording=NULL;
        }
        if(middle&&generation==resets){
            for(W i=0;i<s->count;i++){
                Command *op=s->ops+i;
                execute(op,op->op==DRAW?s->data+op->offset:NULL);
            }
            s->generated++;
        }
    }
    if(layers){glDepthMask(GL_TRUE);glDisable(GL_DEPTH_TEST);}
    if(stencil_on){glDisable(GL_STENCIL_TEST);stencil_on=0;}
    for(int i=0;i<(sgx_project?7+sgx_light:4);i++)glDisableVertexAttribArray(i);
    if(use_vbo)glBindBuffer(GL_ARRAY_BUFFER,0);
    if(indexed)glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,0);
    glDisable(GL_BLEND);glBlendEquation(GL_FUNC_ADD);glUseProgram(0);glActiveTexture(GL_TEXTURE0);glPixelStorei(GL_UNPACK_ALIGNMENT,4);
    return draws!=before;
}
void gpu_decode(const Stream *stream){
    decode_only=1;
    gpu_prepare(stream,0);
    decode_only=0;
}
extern int gp_refill(W *,W *,W);
static void prepare_range(const Stream *stream,W slot,W len,W pgxp,W mode,int more){
    pgxp_range(stream,0,pgxp);
    batch=threaded&&!copy_vertices&&banks?banks[slot]:scratch;
    if(!len){command((Command){END},NULL,0);return;}
    uint64_t start=profile_ns();
    W w=mode&64?368:widths[mode&3];
    W h=mode&8?256:240;
    dropped=0;
    mask_used=mask_mode!=0;stencil_emitted=0;opaque_used=0;opaque_mask=mask_mode;
    int setup=1,clipped=0;
    W mirror_end=0;
    for(W j=0;j<len||more;){
        /* Never enter a partial packet. A polyline has no fixed upper
         * bound, so wait for the final watermark before emitting it. */
        while(more){
            W rem=len-j;
            if(rem>=12){
                const W *q=stream->data+j;
                W op=q[0]>>24;
                if(op>=160&&op<192){
                    W x=((q[2]-1)&1023)+1,y=(((q[2]>>16)-1)&511)+1;
                    if(rem>=3+(x*y+1)/2)break;
                }else if(op<64||op>=96||!(op&8))break;
            }
            W first=pgxp;
            more=gp_refill(&len,&pgxp,j);
            pgxp_range(stream,first,pgxp);
        }
        if(j==len)break;
        const W *p=stream->data+j;
        W cmd=*p>>24,rem=len-j,count=1;
        W texd=!!(cmd&4),smooth=!!(cmd&16);
        Vertex v[4];
        if(setup&&cmd>=32&&cmd<128){
            View view=viewport(area,end_area,offset,&origin,w,h);
            dx=view.dx;dy=view.dy;
            if(end_area){
                int ox=origin&1023,oy=(origin>>10)&511;
                int cx0=(int)(area&1023)-ox,cy0=(int)((area>>10)&511)-oy;
                int cx1=(int)(end_area&1023)+1-ox,cy1=(int)((end_area>>10)&511)+1-oy;
                if(cx0<0)cx0=0;if(cy0<0)cy0=0;
                if(cx1>(int)w)cx1=(int)w;if(cy1>(int)h)cy1=(int)h;
                if(cx1<=cx0||cy1<=cy0){clip_x0=1;clip_x1=0;clip_y0=1;clip_y1=0;}
                else{clip_x0=(cx0<<3)-8;clip_y0=(cy0<<3)-8;clip_x1=(cx1<<3)+8;clip_y1=(cy1<<3)+8;}
            }else{
                clip_x0=-8;clip_y0=-8;clip_x1=((int)w<<3)+8;clip_y1=((int)h<<3)+8;
            }
            int clip=end_area&&(view.w!=VIDEO_W||view.h!=VIDEO_H);
            if(clip||clipped){
                flush();
                if(clip){
                    command((Command){CLIP,view.x,view.y,view.w,view.h},NULL,0);
                }else command((Command){CLIP,~0u},NULL,0);
                clipped=clip;
            }
            setup=0;
        }
        if(cmd>=32&&cmd<64){
            W n=cmd&8?4:3;
            count=1+n*(1+texd)+(n-1)*smooth;
            if(count>rem)goto partial;
            if(j>=mirror_end&&(cmd&0xfe)==0x2e&&mirrored_uv(p,rem)){
                mirror_end=j+36;mirrored_groups++;
            }
            W pos=1,color=*p,pal=0;
            for(W i=0;i<n;i++){
                if(i&&smooth)color=p[pos++];
                W xy=p[pos++],uv=texd?p[pos++]:0;
                if(texd&&!i)pal=uv>>16;
                if(texd&&i==1)page=uv>>16;
                if(j<mirror_end)uv=mirrored_center(p[2],uv,i);
                v[i]=vertex(xy,uv,color,j>=mirror_end);
            }
            if(recording)motion_poly(recording,p);
            submit(v,n,cmd,pal);
            if(recording)recording->id=0;
        }else if(cmd>=96&&cmd<128){
            W size=cmd>>3&3;
            count=2+texd+!size;
            if(count>rem)goto partial;
            W uv=texd?p[2]:0,w=size?(size==1?1:size==2?8:16):p[count-1]&1023,h=size?w:p[count-1]>>16&511;
            W sx=w<<3,sy=h<<3;
            for(int i=0;i<4;i++){
                v[i]=vertex(p[1],uv,*p,0);
                if(i&1){v[i].x+=sx;v[i].u+=w;}
                if(i&2){v[i].y+=sy;v[i].v+=h;}
            }
            submit(v,4,cmd,uv>>16);
        }else if(cmd>=160&&cmd<192){
            if(rem<3)goto partial;
            W w=((p[2]-1)&1023)+1,h=(((p[2]>>16)-1)&511)+1;
            count=3+(w*h+1)/2;
            if(count>rem)goto partial;
            flush();atlas_write(p[1]&1023,p[1]>>16&511,w,h,(const H*)(p+3));
        }else if(cmd==225)page=*p;
        else if(cmd==226)window=no_window?0:*p&0xfffff;
        else if(cmd==230){
            W next=*p&3;
            if(has_stencil){
                if(next)mask_used=1;
                mask_mode=next;
            }else if(next)ignored++;
        }
        else if(cmd>=227&&cmd<=229){
            if(cmd==227)area=*p;
            else if(cmd==228)end_area=*p;
            else offset=*p;
            setup=1;
        }else if(cmd==2){
            count=3;if(count>rem)goto partial;
            flush();
            if(clipped){command((Command){CLIP,~0u},NULL,0);clipped=0;setup=1;}
            command((Command){CLEAR,*p},NULL,0);
        }else if(cmd>=64&&cmd<96){
            count=3+smooth;
            if(count>rem)goto partial;
            Vertex a=vertex(p[1],0,*p,0),b=vertex(p[2+smooth],0,smooth?p[2]:*p,0);
            line(a,b,cmd);
            if(cmd&8){
                while(count<rem&&(p[count]&0xf000f000)!=0x50005000){
                    if(count+smooth>=rem)goto partial;
                    a=b;b=vertex(p[count+smooth],0,smooth?p[count]:*p,0);
                    line(a,b,cmd);count+=1+smooth;
                }
                if(count==rem)goto partial;
                count++;
            }
        }else if(cmd>=128&&cmd<160){
            count=4;
            if(rem<count)goto partial;
            if(!has_stencil||!motion_self_copy(p,mask_mode))dropped++;
        }
        else if(cmd>=192&&cmd<224){count=3;dropped++;}
        if(count>rem){partial:dropped++;break;}
        j+=count;
    }
    flush();
    if(clipped)command((Command){CLIP,~0u},NULL,0);
    if(!++pgxp_gen){memset(pgxp_map,0,sizeof pgxp_map);pgxp_gen=1;}
    W cost=unpack_frame/1000;
    unpack_ns+=unpack_frame;unpack_frame=0;
    command((Command){END,dropped,(W)((profile_ns()-start)/1000),cost},NULL,0);
}
void gpu_prepare(const Stream *stream,W slot){
    prepare_range(stream,slot,stream->len,stream->pgxp_len,stream->mode,0);
}
void gpu_prefix(const Stream *stream,W slot,W len,W pgxp,W mode){
    prepare_range(stream,slot,len,pgxp,mode,1);
}
#endif
