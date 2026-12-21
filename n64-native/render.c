/* Fast3D/F3DEX with ordered batches over one GLES2 texture atlas. */
#include "machine.h"
#ifdef FRAME_PROFILE
#include "frame-profile.h"
#endif
#include <GLES2/gl2.h>
#include <stddef.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

static inline W scene32(W a){return a<=RAM-4?word(scene+a):0;}
static inline W scene16(W a){return a<=RAM-2?((W)scene[a]<<8)|scene[a+1]:0;}
static inline W scene8(W a){return a<RAM?scene[a]:0;}

enum { SIDE=1024, MAXVERT=18000, SLOTS=2048 };
typedef struct {float xyzw[4],uv[2]; B rgba[4];} Vertex;
typedef struct {W src,pal,w,h,format;uint16_t x,y;B edges,opaque;W stride,phase;} Tile;
enum { COMBINE, DIRECT, OPAQUE, REPEAT, MIXED, HIGHLIGHT, COPY_RECT, SHADE_ALPHA,
       DECAL, TINT_ADD, CUTOUT, COMBINE_OPAQUE, PROGRAMS };
static inline int has_endpoints(unsigned k){
    return k==COMBINE||k==TINT_ADD||k==CUTOUT||k==COMBINE_OPAQUE;
}
static inline int has_box(unsigned k){
    return k==COMBINE||k==TINT_ADD||k==CUTOUT||k==DECAL||
           k==REPEAT||k==MIXED||k==HIGHLIGHT||k==COMBINE_OPAQUE;
}
enum { DEPTH=1, WRITE_Z=2, NO_BLEND=4, PROGRAM_SHIFT=3, ATLAS_RING=3, MAX_DIRTY_RECTS=24 };
typedef struct { uint16_t x,y,w,h; } DirtyRect;
static GLuint prog[PROGRAMS],tex[ATLAS_RING];
static unsigned tex_slot,tex_used_in_frame;
static DirtyRect tex_rects[ATLAS_RING][MAX_DIRTY_RECTS];
static unsigned tex_nrects[ATLAS_RING];
static W tex_dirty_lo[ATLAS_RING],tex_dirty_hi[ATLAS_RING];
static W subbuf[18432];
extern int direct_ccw;
static W current_program;
static GLuint streams[3];
static unsigned stream_slot;
static Vertex verts[MAXVERT],cache[128];
/* DIRECT and OPAQUE have no per-vertex region or bias. In the compact
 * atlas path identical finished vertices can share one SGX transform. */
static uint16_t indices[MAXVERT],previous[128];
/* Only consecutive triangle commands can reuse fully packed vertices.
 * A new range also invalidates the slot numbers, even with the same mux. */
static W pack_epoch,packed_at[128];
static void invalidate_packing(void){
    if(!++pack_epoch){memset(packed_at,0,sizeof packed_at);pack_epoch=1;}
}
static unsigned packed,range_start;
W sent_vertices,index_bytes;
W loaded_vertices,cached_vertices;
static int reuse_vertices;
/* Coordinates on large surfaces span many texture periods. Interpolate
 * before wrapping, and stay half a texel away from adjacent atlas tiles. */
static float region[MAXVERT][4];
static W tile_flags,environment;
static float tile_origin[2];
static B bias[MAXVERT][4];
static unsigned used,flags;
static struct Range {unsigned first,size,mode;} ranges[512];
static unsigned first,nranges;
static W clear_bits,clear_fill;
extern void submit_partial(void);
static uint16_t atlas[SIDE*SIDE];
static Tile tiles[SLOTS],tile;
static W nextx,nexty,rowh,nslots,gen;
static W image,palette,format,geo,mode,comb,primitive,fill,target,enabled;
static W fog_color,fog_params;
static void fog_endpoints(B *lo,B *hi,const float *p,const float *matrix){
    float clip[4];
    if(matrix){
        for(int i=2;i<=3;i++)
            clip[i]=p[0]*matrix[i]+p[1]*matrix[i+4]+p[2]*matrix[i+8]+p[3]*matrix[i+12];
        p=clip;
    }
    if(!(p[3]>0))return;
    float alpha=(p[2]/p[3])*(int16_t)(fog_params>>16)+(int16_t)fog_params;
    if(!(alpha>=1))return;
    W a=alpha>=255?255:(W)alpha;
    for(int j=0;j<3;j++){
        W bias=((fog_color>>(24-8*j))&255)*a+127;
        lo[j]=(lo[j]*(255-a)+bias)/255;
        hi[j]=(hi[j]*(255-a)+bias)/255;
    }
}
static W image_width,image_size,window_x,window_y,windowed,combine_hi;
/* SetTextureImage changes the DMA source, not a loaded tile. */
typedef struct {W addr,width,size,x,y,window,valid;} TextureLoad;
static TextureLoad loads[512];
static W tile_base[8],tile_fmt[8],tile_tw[8],tile_th[8],tile_fl[8];
static float tile_orig[8][2];
static W tile_mode_active,alpha_mask;
static float proj[16],view[16],matrix[16],ss,st;
static volatile float wide_scale=1.f;
static float frame_wide=1.f;
static int proj_wide;
void gfx_widescreen(float scale){wide_scale=scale;}
static float scale[2],offset[2];
static float look[2][3];
static W preceding;
static W segments[16],depth_target,tw,th,need_tile,cycle_type,text_filt=2;
static float model_stack[32][16];
static unsigned stack_top;
static W light[7],ambient,light_count;
static float direction[7][3];
static uint16_t sorted_idx[MAXVERT];
#include "mesh.h"
#include "vertex-palette.h"
static struct DrawState {Transform transform;W start,count,raw,cull;} states[512];
static W resolve(W addr){
    return (segments[addr>>24&15]+(addr&0xffffff))&0x7fffff;
}
static W rgba[SIDE*SIDE];
W calls,tris,uploads,bytes;
static GLuint shader(GLenum type,const char *src){
    GLuint id=glCreateShader(type);
    const char *source[]={gpu_palette?"#define N64_PALETTE 1\n":gpu_light?"#define N64_LIT 1\n":"",
        direct_ccw?"#define LCD_TURN gl_Position.xy=vec2(-gl_Position.y,gl_Position.x);\n":
                   "#define LCD_TURN\n",
        orig_cart==KART?"#define N64_ROAD_HIGHP 1\n":"",src};
    glShaderSource(id,4,source,NULL);glCompileShader(id);
    GLint ok=0;glGetShaderiv(id,GL_COMPILE_STATUS,&ok);
    if(!ok){char msg[1024];glGetShaderInfoLog(id,sizeof msg,NULL,msg);die(0,id,msg);}
    return id;
}
static void mark_atlas_rect(W x,W y,W w,W h){
    if(!w||!h||x>=SIDE||y>=SIDE)return;
    if(x+w>SIDE)w=SIDE-x;
    if(y+h>SIDE)h=SIDE-y;
    for(unsigned k=0;k<ATLAS_RING;k++){
        if(y<tex_dirty_lo[k])tex_dirty_lo[k]=y;
        if(y+h>tex_dirty_hi[k])tex_dirty_hi[k]=y+h;
        unsigned n=tex_nrects[k];
        if(n<=MAX_DIRTY_RECTS){
            int merged=0;
            for(unsigned i=0;i<n;i++){
                DirtyRect *r=&tex_rects[k][i];
                if(r->x==x&&r->y==y&&r->w==w&&r->h==h){merged=1;break;}
            }
            if(!merged){
                if(n<MAX_DIRTY_RECTS&&w*h<=18432)
                    tex_rects[k][tex_nrects[k]++]=(DirtyRect){(uint16_t)x,(uint16_t)y,(uint16_t)w,(uint16_t)h};
                else
                    tex_nrects[k]=MAX_DIRTY_RECTS+1;
            }
        }
    }
}
static void reset_atlas(void){
    memset(tiles,0,sizeof tiles);nslots=0;nextx=2;nexty=0;rowh=2;
    atlas[0]=65535;rgba[0]=~0u;
    for(unsigned k=0;k<ATLAS_RING;k++){
        tex_nrects[k]=MAX_DIRTY_RECTS+1;
        tex_dirty_lo[k]=0;tex_dirty_hi[k]=1;
    }
}
/* Do not run reflection math or discard on the opaque world. The SGX
 * can resolve hidden surfaces before running these fragment programs. */
static GLuint program(unsigned kind){
    int endpoints=has_endpoints(kind);
    int boxed=has_box(kind);
    // On wide road polygons half-precision interpolation of a constant
    // atlas origin can move a marking by a visible fraction of a texel.
#define ROAD_PRECISION "#if defined(GL_FRAGMENT_PRECISION_HIGH) && defined(N64_ROAD_HIGHP)\n#define UVP highp\n#else\n#define UVP mediump\n#endif\n"
#define COPY_PRECISION "#ifdef GL_FRAGMENT_PRECISION_HIGH\n#define UVP highp\n#else\n#define UVP mediump\n#endif\n"
#define XFORM "\n#ifdef N64_PALETTE\n" PALETTE_VS "\n#else\n" \
    "uniform highp mat4 mvp;uniform highp mat3 normal;uniform highp vec3 ambient,light,sun;" \
    "void main(){gl_Position=mvp*pos; LCD_TURN tc=uv;c=tint;" \
    "\n#ifdef N64_LIT\nif(ambient.x>=0.0){highp vec3 b=floor(vec3(tint.rgb)*255.0+0.5);" \
    "highp vec3 n=normal*(b-step(vec3(128.0),b)*256.0);" \
    "highp float k=max(0.0,dot(n,sun)*inversesqrt(max(dot(n,n),1.0e-12)));" \
    "c.rgb=floor(min(vec3(255.0),ambient+k*light))/255.0;}\n#endif\n#endif\n"
    GLuint vs=shader(GL_VERTEX_SHADER,(endpoints&&boxed)?
       ROAD_PRECISION "attribute highp vec4 pos;attribute UVP vec2 uv;attribute lowp vec4 tint;"
       "attribute UVP vec4 area;varying UVP vec4 box;attribute lowp vec4 add;varying lowp vec4 base;"
       "varying UVP vec2 tc;varying lowp vec4 c;"
       XFORM "box=area;base=add;\n#ifdef N64_PALETTE\nbase.rgb=mix(base.rgb,fogC,fogA);\n#endif\n}":endpoints?
       "attribute highp vec4 pos;attribute mediump vec2 uv;attribute lowp vec4 tint;"
       "attribute lowp vec4 add;varying lowp vec4 base;"
       "varying mediump vec2 tc;varying lowp vec4 c;"
       XFORM "base=add;\n#ifdef N64_PALETTE\nbase.rgb=mix(base.rgb,fogC,fogA);\n#endif\n}":boxed?
       ROAD_PRECISION "attribute highp vec4 pos;attribute UVP vec2 uv;attribute lowp vec4 tint;"
       "attribute UVP vec4 area;varying UVP vec4 box;"
       "varying UVP vec2 tc;varying lowp vec4 c;"
       XFORM "box=area;}":kind==COPY_RECT?
       ROAD_PRECISION "attribute highp vec4 pos;attribute UVP vec2 uv;varying UVP vec2 tc;"
       "attribute lowp vec4 tint;varying lowp vec4 c;"
       "void main(){gl_Position=pos; LCD_TURN tc=uv;c=tint;}":
       "attribute highp vec4 pos;attribute mediump vec2 uv;attribute lowp vec4 tint;"
       "varying mediump vec2 tc;varying lowp vec4 c;"
       XFORM "}");
#undef XFORM
#define BASIC "precision mediump float;uniform sampler2D atlas;varying mediump vec2 tc;varying lowp vec4 c;"
#define ROAD ROAD_PRECISION "precision UVP float;uniform sampler2D atlas;varying UVP vec2 tc;varying lowp vec4 c;varying UVP vec4 box;"
#define RGB "gl_FragColor=vec4(texture2D(atlas,p).rgb*c.rgb,1.0);}"
#define SAMPLE_BOX "void main(){vec2 w=fract(tc);" \
       "w=mix(w,1.0-abs(2.0*w-1.0),step(box.xy,vec2(0.0)));" \
       "vec2 f=mix(w,clamp(tc,0.0,1.0),step(box.zw,vec2(0.0)));" \
       "vec2 p=abs(box.xy)+f*abs(box.zw);"
    GLuint fs=shader(GL_FRAGMENT_SHADER,kind==DECAL?
       ROAD SAMPLE_BOX "lowp vec4 t=texture2D(atlas,p);gl_FragColor=vec4(mix(c.rgb,t.rgb,t.a),c.a);}":
       kind==TINT_ADD?ROAD "varying lowp vec4 base;" SAMPLE_BOX
       "lowp vec4 t=texture2D(atlas,p);lowp float a=c.a*t.a;if(a<0.004)discard;"
       "gl_FragColor=vec4(min(vec3(1.0),c.rgb+base.rgb*t.rgb),a);}":
       kind==CUTOUT?ROAD "varying lowp vec4 base;" SAMPLE_BOX
       "lowp vec4 v=mix(base,c,texture2D(atlas,p));if(v.a<0.5)discard;gl_FragColor=vec4(v.rgb,1.0);}":
       kind==COMBINE?ROAD "varying lowp vec4 base;" SAMPLE_BOX
       "lowp vec4 v=mix(base,c,texture2D(atlas,p));if(v.a<0.004)discard;gl_FragColor=v;}":
       kind==COMBINE_OPAQUE?ROAD "varying lowp vec4 base;" SAMPLE_BOX
       "gl_FragColor=vec4(mix(base.rgb,c.rgb,texture2D(atlas,p).rgb),1.0);}":
       kind==HIGHLIGHT?ROAD "void main(){vec2 p=box.xy+fract(tc)*box.zw;"
            "gl_FragColor=vec4(mix(c.rgb,vec3(1.0),texture2D(atlas,p).rgb),1.0);}":
       kind==COPY_RECT?COPY_PRECISION "precision UVP float;uniform sampler2D atlas;varying UVP vec2 tc;"
            "varying lowp vec4 c;void main(){gl_FragColor=texture2D(atlas,(floor(tc)+0.5)/1024.0)*c;}":
       kind==REPEAT?ROAD "void main(){vec2 p=box.xy+fract(tc)*box.zw;" RGB:
       kind==MIXED?ROAD "void main(){vec2 f=mix(fract(tc),clamp(tc,0.0,1.0),step(box.zw,vec2(0.0)));"
                       "vec2 p=box.xy+f*abs(box.zw);" RGB:
       kind==SHADE_ALPHA?"precision mediump float;varying lowp vec4 c;void main(){gl_FragColor=c;}":
       kind==OPAQUE?BASIC "void main(){vec2 p=tc;" RGB:
       cart==FORCE?BASIC "void main(){lowp vec4 v=texture2D(atlas,tc)*c;if(v.a<0.08)discard;gl_FragColor=v;}":
       BASIC "void main(){gl_FragColor=texture2D(atlas,tc)*c;}");
#undef SAMPLE_BOX
#undef RGB
#undef ROAD
#undef ROAD_PRECISION
#undef COPY_PRECISION
#undef BASIC
    GLuint id=glCreateProgram();glAttachShader(id,vs);glAttachShader(id,fs);
    glBindAttribLocation(id,0,"pos");glBindAttribLocation(id,1,"uv");glBindAttribLocation(id,2,"tint");
    if(boxed)glBindAttribLocation(id,3,"area");
    if(endpoints)glBindAttribLocation(id,4,"add");
    if(gpu_palette)glBindAttribLocation(id,5,"objectNormal");
    glLinkProgram(id);GLint ok=0;glGetProgramiv(id,GL_LINK_STATUS,&ok);
    if(!ok)die(0,0,"link");
    glDeleteShader(vs);glDeleteShader(fs);
    locate(id,kind);
    if(gpu_palette){
        pal_active[kind]=glGetUniformLocation(id,"packedDraw");
        pal_rows[kind]=glGetUniformLocation(id,"rows[0]");
    }
    return id;
}
static void close_range(void);
#include "motion.h"
void gfx_init(void){
    const char *me=getenv("N64_MOTION");
    motion_enabled=me?strcmp(me,"0")!=0:motion_want;
    if(getenv("N64_VERTEX_PALETTE"))motion_enabled=0;
    motion_want=motion_enabled;
    motion_reset();
    reuse_vertices=getenv("N64_VERTEX_CACHE")!=NULL;
    hardware=cart!=FORCE&&!reuse_vertices&&getenv("N64_GPU_GEOMETRY")!=NULL;
    gpu_palette=hardware&&!motion_enabled&&getenv("N64_VERTEX_PALETTE");
    if(gpu_palette)fprintf(stderr,"SGX palette slots=%d rows=%d\n",PAL_COUNT,PAL_ROWS);
    gpu_light=getenv("N64_GPU_LIGHT")!=NULL;
    if(getenv("N64_VBO_RING")){
        glGenBuffers(3,streams);
        if(streams[0]&&streams[1]&&streams[2])fprintf(stderr,"SGX vertex streams=3\n");
    }
    stream_slot=0;
    for(unsigned i=0;i<PROGRAMS;i++)
        if(i==DIRECT||i==OPAQUE||i==COPY_RECT||i==SHADE_ALPHA||cart!=FORCE)prog[i]=program(i);
    glGenTextures(ATLAS_RING,tex);glActiveTexture(GL_TEXTURE0);
    for(unsigned k=0;k<ATLAS_RING;k++){
        glBindTexture(GL_TEXTURE_2D,tex[k]);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,SIDE,SIDE,0,GL_RGBA,cart==FORCE?GL_UNSIGNED_SHORT_5_5_5_1:GL_UNSIGNED_BYTE,NULL);
    }
    tex_slot=0;tex_used_in_frame=0;
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);reset_atlas();
}
void gfx_stop(void){
    free_meshes();
    if(streams[0])glDeleteBuffers(3,streams);
    memset(streams,0,sizeof streams);
    for(unsigned i=0;i<PROGRAMS;i++)if(prog[i]){glDeleteProgram(prog[i]);prog[i]=0;}
    glDeleteTextures(ATLAS_RING,tex);memset(tex,0,sizeof tex);
}
static void close_range(void){
    if(first==used)return;
    /* A mixed depth-writing run can stay in the alpha-tested program.
     * Opaque modulation has the same output there. Preserve the order
     * of the indices, including cutouts interleaved with solid geometry. */
    if(cart==FORCE&&nranges&&(flags&WRITE_Z)){
        struct Range *last=&ranges[nranges-1];
        unsigned a=last->mode>>PROGRAM_SHIFT,b=flags>>PROGRAM_SHIFT;
        if(!((last->mode^flags)&(DEPTH|WRITE_Z))&&
           (a==DIRECT||a==OPAQUE)&&(b==DIRECT||b==OPAQUE)){
            states[nranges-1].count=packed-states[nranges-1].start;
            last->size+=used-first;
            if(a==DIRECT||b==DIRECT)
                last->mode=(flags&(DEPTH|WRITE_Z))|(DIRECT<<PROGRAM_SHIFT);
            first=used;range_start=packed;
            return;
        }
    }
    if(active_id)states[nranges]=(struct DrawState){active,range_start,packed-range_start,active_id,active_cull};
    else{states[nranges].raw=0;states[nranges].cull=active_cull;}
    ranges[nranges++]=(struct Range){first,used-first,flags};first=used;
    if(gpu_palette){
        invalidate_packing();
        if(nranges<512)palettes[nranges].count=0;
    }
    range_start=packed;
}
// Keep EGL ownership in the frontend. Rotate storage for submitted SGX
// geometry independently of the number of physical LCD pages.
static void bind_stream(void){
    GLuint vbo=streams[stream_slot];
    glBindBuffer(GL_ARRAY_BUFFER,vbo);
    size_t v=packed*sizeof(Vertex),a=packed*sizeof region[0],b=packed*sizeof bias[0];
    if(vbo){
        stream_slot=(stream_slot+1)%3;
        glBufferData(GL_ARRAY_BUFFER,cart==FORCE?v:v+a+b,NULL,GL_STREAM_DRAW);
        glBufferSubData(GL_ARRAY_BUFFER,0,v,verts);
        if(cart!=FORCE){
            glBufferSubData(GL_ARRAY_BUFFER,v,a,region);
            glBufferSubData(GL_ARRAY_BUFFER,v+a,b,bias);
        }
    }
    uintptr_t base=vbo?0:(uintptr_t)verts;
    if(middle_pass)glVertexAttribPointer(0,4,GL_FLOAT,GL_FALSE,0,middle_pass==2?later:halfway);
    else glVertexAttribPointer(0,4,GL_FLOAT,GL_FALSE,sizeof(Vertex),(void*)base);
    glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,sizeof(Vertex),(void*)(base+offsetof(Vertex,uv)));
    glVertexAttribPointer(2,4,GL_UNSIGNED_BYTE,GL_TRUE,sizeof(Vertex),(void*)(base+offsetof(Vertex,rgba)));
    if(gpu_palette)glVertexAttribPointer(5,3,GL_BYTE,GL_FALSE,sizeof(Vertex),(void*)(base+offsetof(Vertex,rgba)));
    if(cart!=FORCE){
        glVertexAttribPointer(3,4,GL_FLOAT,GL_FALSE,0,vbo?(void*)v:region);
        glVertexAttribPointer(4,4,GL_UNSIGNED_BYTE,GL_TRUE,0,vbo?(void*)(v+a):bias);
    }
}
/* Called only on the context thread, with the CPU builder parked. */
void gfx_submit(void){
    /* Finish only the previous scene. Clearing before this fence can
     * submit an extra tile pass and force a reload for the first draw. */
#ifdef FRAME_PROFILE
    if(gl_trace){gl_trace->parts++;gl_trace->clears+=!!clear_bits;}
#endif
    /* Only fence when updating the same atlas slot already drawn in this
     * frame (partial flush). Across frames the 3-slot ring is retired. */
    W dlo=tex_dirty_lo[tex_slot],dhi=tex_dirty_hi[tex_slot];
    unsigned nr=tex_nrects[tex_slot];
    int has_dirty=dhi>dlo;
    if(used&&has_dirty&&tex_used_in_frame){
#ifdef FRAME_PROFILE
        U then=gl_trace?trace_us():0;
#endif
        glFinish();
#ifdef FRAME_PROFILE
        if(gl_trace){gl_trace->fences++;gl_trace->fence_us+=trace_us()-then;}
#endif
    }
    if(clear_bits){
        glDepthMask(GL_TRUE);
        glClearColor((clear_fill>>11&31)/31.f,(clear_fill>>6&31)/31.f,(clear_fill>>1&31)/31.f,1);
        glClear(clear_bits);clear_bits=0;
    }
    if(!used)return;
    close_range();
    if(has_dirty){
        if(nr<=MAX_DIRTY_RECTS){
            for(unsigned i=0;i<nr;i++){
                DirtyRect r=tex_rects[tex_slot][i];
                if(cart==FORCE){
                    uint16_t *dst=(uint16_t*)subbuf;
                    for(W row=0;row<r.h;row++)
                        memcpy(dst+row*r.w,atlas+(r.y+row)*SIDE+r.x,r.w*2);
                    glTexSubImage2D(GL_TEXTURE_2D,0,r.x,r.y,r.w,r.h,GL_RGBA,GL_UNSIGNED_SHORT_5_5_5_1,dst);
                    bytes+=r.w*r.h*2;
                }else{
                    for(W row=0;row<r.h;row++)
                        memcpy(subbuf+row*r.w,rgba+(r.y+row)*SIDE+r.x,r.w*4);
                    glTexSubImage2D(GL_TEXTURE_2D,0,r.x,r.y,r.w,r.h,GL_RGBA,GL_UNSIGNED_BYTE,subbuf);
                    bytes+=r.w*r.h*4;
                }
                uploads++;
            }
        }else{
            glTexSubImage2D(GL_TEXTURE_2D,0,0,dlo,SIDE,dhi-dlo,
                            GL_RGBA,cart==FORCE?GL_UNSIGNED_SHORT_5_5_5_1:GL_UNSIGNED_BYTE,
                            cart==FORCE?(void*)(atlas+dlo*SIDE):(void*)(rgba+dlo*SIDE));
            uploads++;bytes+=(dhi-dlo)*SIDE*(cart==FORCE?2:4);
        }
        tex_nrects[tex_slot]=0;
        tex_dirty_lo[tex_slot]=SIDE;tex_dirty_hi[tex_slot]=0;
    }
    int bound=0,cull=0;
    unsigned last=~0u;
    static struct Range coalesced[512];
    static struct DrawState cstates[512];
    unsigned nc=0;
    if(!middle_pass&&!gpu_palette&&cart!=FORCE&&nranges>1){
        /* Partition into: [pre-3D !DEPTH] [3D DZO coalesced] [3D other] [post-3D !DEPTH]
         * Preserves skybox before 3D, translucent order inside 3D, and HUD after 3D. */
        unsigned first_d=nranges,last_d=0;
        for(unsigned i=0;i<nranges;i++){
            if(ranges[i].mode&DEPTH){
                if(i<first_d)first_d=i;
                last_d=i+1;
            }
        }
        unsigned sidx=0;
        #define EMIT_COPY(r,s) do { \
            if(nc&&!(s)->raw&&!cstates[nc-1].raw&&coalesced[nc-1].mode==(r).mode&& \
               cstates[nc-1].cull==(s)->cull&&coalesced[nc-1].first+coalesced[nc-1].size==sidx){ \
                memcpy(sorted_idx+sidx,indices+(r).first,(r).size*2); \
                sidx+=(r).size;coalesced[nc-1].size+=(r).size; \
            }else{ \
                cstates[nc]=*(s); \
                coalesced[nc]=(struct Range){sidx,(r).size,(r).mode}; \
                memcpy(sorted_idx+sidx,indices+(r).first,(r).size*2); \
                sidx+=(r).size;nc++; \
            } \
        } while(0)
        /* 1. Pre-3D (skybox / clears) in original order */
        for(unsigned i=0;i<first_d;i++)EMIT_COPY(ranges[i],&states[i]);
        /* 2. Coalesced 3D DZO opaque world (COMBINE_OPAQUE then CUTOUT, raw==0) */
        const unsigned kpass[2]={
            (DEPTH|WRITE_Z|NO_BLEND)|(COMBINE_OPAQUE<<PROGRAM_SHIFT),
            (DEPTH|WRITE_Z|NO_BLEND)|(CUTOUT<<PROGRAM_SHIFT)
        };
        for(int p=0;p<2;p++){
            for(unsigned c=0;c<2;c++){
                for(unsigned i=first_d;i<last_d;i++){
                    if(!states[i].raw&&states[i].cull==c&&ranges[i].mode==kpass[p]){
                        EMIT_COPY(ranges[i],&states[i]);
                    }
                }
            }
        }
        /* 3. Coalesced 3D DZB depth-writing blended (COMBINE DZB, raw==0) */
        const unsigned kdzb=(DEPTH|WRITE_Z)|(COMBINE<<PROGRAM_SHIFT);
        for(unsigned i=first_d;i<last_d;i++){
            if(!states[i].raw&&ranges[i].mode==kdzb)EMIT_COPY(ranges[i],&states[i]);
        }
        /* 4. Remaining 3D ranges (raw!=0, D-B, non-DZO) in original order */
        for(unsigned i=first_d;i<last_d;i++){
            if(!states[i].raw&&(ranges[i].mode==kpass[0]||ranges[i].mode==kpass[1]||
                                ranges[i].mode==kdzb))continue;
            EMIT_COPY(ranges[i],&states[i]);
        }
        /* 5. Post-3D (HUD / 2D overlays) in original order */
        for(unsigned i=last_d;i<nranges;i++)EMIT_COPY(ranges[i],&states[i]);
        #undef EMIT_COPY
    }else{
        for(unsigned i=0;i<nranges;i++){coalesced[i]=ranges[i];cstates[i]=states[i];}
        memcpy(sorted_idx,indices,used*2);
        nc=nranges;
    }
    for(unsigned i=0;i<nc;i++){
        struct Range r=coalesced[i];
        unsigned diff=i?last^r.mode:~0u;
        W kind=r.mode>>PROGRAM_SHIFT;
#ifdef FRAME_PROFILE
        if(gl_trace){
            gl_trace->programs+=current_program!=kind;
            gl_trace->blend+=!(r.mode&NO_BLEND);
            gl_trace->depth+=!!(r.mode&DEPTH);
        }
#endif
        if(current_program!=kind){glUseProgram(prog[kind]);current_program=kind;}
        struct DrawState *s=&cstates[i];
        if(s->cull!=(W)cull){
            cull=s->cull;
            if(cull){glEnable(GL_CULL_FACE);glFrontFace(GL_CCW);glCullFace(GL_BACK);}
            else glDisable(GL_CULL_FACE);
        }
        if(gpu_palette)palette_bind(kind,i,s->raw);
        else apply_uniforms(kind,s->raw&&!middle_pass?&s->transform:NULL);
        if(diff&DEPTH){if(r.mode&DEPTH)glEnable(GL_DEPTH_TEST);else glDisable(GL_DEPTH_TEST);}
        if(diff&WRITE_Z)glDepthMask((r.mode&WRITE_Z)!=0);
        if(diff&NO_BLEND){if(r.mode&NO_BLEND)glDisable(GL_BLEND);else glEnable(GL_BLEND);}
        last=r.mode;
        int cached=0;
        if(s->raw&&!middle_pass){
            gpu_vertices+=s->count;
            if(!streams[0])cached=mesh_draw(s->start,s->count,r.first,r.size,
                                     has_box(kind)||has_endpoints(kind));
        }
        if(cached)bound=0;
        if(cached<=0){
            if(!bound){bind_stream();bound=1;}
            glDrawElements(GL_TRIANGLES,r.size,GL_UNSIGNED_SHORT,sorted_idx+r.first);
        }
        calls++;tris+=r.size/3;
    }
    sent_vertices+=packed;
    tex_used_in_frame=1;
    if(cull)glDisable(GL_CULL_FACE);
    index_bytes+=sizeof(*indices)*used;
    if(!middle_pass){used=first=nranges=packed=range_start=0;palettes[0].count=0;}
}
void gfx_insert(void){
    W clear=clear_bits;
    middle_pass=next_pass++;
    gfx_submit();
    middle_pass=0;
    clear_bits=clear;
}
static void flush(void){
    if(used)submit_partial();
}
/* A full colour clear erases all pending colour-only fragments. Keep
 * previous clears and any packets that could affect the depth buffer. */
static int discard_colour_only(void){
    if(!used)return 1;
    if(first!=used&&(flags&WRITE_Z))return 0;
    for(W i=0;i<nranges;i++)if(ranges[i].mode&WRITE_Z)return 0;
    used=first=nranges=packed=range_start=0;
    palettes[0].count=0;
    return 1;
}
static void batch(unsigned f){
    if(flags!=f)close_range();
    if(nranges>=511||used>=MAXVERT-6)flush();
    flags=f;
}
static void select_state(W id,W ref,W cull,W depth_bias){
    if(id==active_id&&active_cull==cull&&active_bias==depth_bias)return;
    close_range();
    active_id=id;active_cull=cull;active_bias=depth_bias;
    if(id){
        active=state[ref];
        if(depth_bias)for(W i=0;i<16;i+=4)active.m[i+2]-=active.m[i+3]/2048.f;
    }
}
static W digest(W addr,W n,W value){
    for(W i=0;i+4<=n;i+=4)value=(value^word(scene+addr+i))*16777619u;
    for(W i=n&~3u;i<n;i++)value=value*33+scene[addr+i];
    return value;
}
static W sums[SLOTS];
/* The snapshot is immutable throughout one task. Repeated tile loads
 * can reuse a validated atlas entry until the next task or atlas reset. */
static W serial;
static struct Hit {W serial,slot;U checked;} hits[SLOTS];
W reused_bytes;
static int unchanged(W addr,W len,U since){
    if(!len)return 1;
    for(W i=addr/TRACK_BYTES;i<=(addr+len-1)/TRACK_BYTES;i++)
        if(scene_version[i]>since)return 0;
    return 1;
}
static int wraps(W axis){return !(axis&768)&&(axis&240);}
/* One texel on all sides isolates bilinear taps from adjacent entries.
 * Periodic samples cross into the opposite edge, including corners. */
static void border(W x,W y,W w,W h,unsigned edges){
    for(W i=0;i<h;i++){
        W *p=rgba+(y+i)*SIDE+x;
        p[-1]=p[(edges&1)?w-1:0];
        p[w]=p[(edges&1)?0:w-1];
    }
    W *p=rgba+y*SIDE+x-1,*q=p+(h-1)*SIDE;
    memcpy(p-SIDE,(edges&2)?q:p,(w+2)*sizeof(W));
    memcpy(q+SIDE,(edges&2)?p:q,(w+2)*sizeof(W));
}
static void load_rows(W w,W h,W stride,W phase){
    tile=(Tile){0};
    W count=w*h;
    W pad=cart!=FORCE,span=w+2*pad,rows=h+2*pad;
    W edges=pad?(wraps(tile_flags)|(wraps(tile_flags>>10)<<1)):0;
    if(!count||count>16384||span>SIDE||rows>SIDE)return;
    W len=(((h-1)*stride+w+phase)*(4u<<(format&3))+7)/8;
    W mask_fmt=format|(alpha_mask?0x100u:0);
    W palbytes=alpha_mask?(count+1)/2:format==8?32:format==9?512:0;
    W palkey=alpha_mask?alpha_mask:palette;
    if(len>RAM||image>RAM-len||palkey>RAM-palbytes)return;
    struct Hit *hit=hits+(((image>>4)^(palkey>>5)^mask_fmt)&(SLOTS-1));
    int reuse_slot=-1;
    if(hit->serial==serial||hit->checked){
        Tile t=tiles[hit->slot];
        if(t.src==image&&t.pal==palkey&&t.w==w&&t.h==h&&t.format==mask_fmt&&t.edges==edges&&
           t.stride==stride&&t.phase==phase){
            if(hit->serial==serial||(unchanged(image,len,hit->checked)&&
                                     unchanged(palkey,palbytes,hit->checked))){
                if(hit->serial!=serial)reused_bytes+=len+palbytes;
                hit->serial=serial;hit->checked=scene_epoch;
                tile=t;return;
            }
            reuse_slot=(int)hit->slot;
        }
    }
    W check=digest(image,len,2166136261u);
    if(palbytes)check=digest(palkey,palbytes,check);
    W slot=check&(SLOTS-1);
    while(tiles[slot].w){
        Tile t=tiles[slot];
        if(check==sums[slot]&&t.src==image&&t.pal==palkey&&t.w==w&&t.h==h&&t.format==mask_fmt&&
           t.edges==edges&&t.stride==stride&&t.phase==phase){
            *hit=(struct Hit){serial,slot,scene_epoch};tile=t;return;
        }
        slot=(slot+1)&(SLOTS-1);
    }
    W x,y,alloc=reuse_slot<0;
    if(alloc){
        if(nextx+span>SIDE){nextx=0;nexty+=rowh;rowh=0;}
        if(nexty+rows>SIDE||nslots>SLOTS-20){
            flush();reset_atlas();serial++;slot=check&(SLOTS-1);
            if(nextx+span>SIDE){nextx=0;nexty=2;}
            if(nexty+rows>SIDE)return;
        }
        x=nextx+pad;y=nexty+pad;
    }else{
        slot=(W)reuse_slot;
        x=tiles[slot].x;y=tiles[slot].y;
    }
    W opaque=255;
    for(W row=0;row<h;row++)for(W col=0;col<w;col++){
        W i=row*stride+col+phase,dst=(y+row)*SIDE+x+col;
        if(format==8||format==9||format==2){
            W v;
            if(format==8){
                W ix=(scene[image+i/2]>>((1-i%2)*4))&15;
                v=scene16(palette+2*ix);
            }else if(format==9)v=scene16(palette+2*scene[image+i]);
            else v=scene16(image+2*i);
            if(cart==FORCE)atlas[dst]=v;
            else{
                W rgb=(v>>11)<<3 | (v>>6&31)<<11 | (v>>1&31)<<19;
                W a=alpha_mask?(((W)(scene[alpha_mask+i/2]>>((1-i%2)*4))&15u)*17u<<24):(-(v&1)<<24);
                rgba[dst]=rgb|((rgb>>5)&0x070707)|a;
            }
        }else if(format==3){
            W c=scene32(image+4*i);
            if(cart==FORCE)atlas[dst]=((c>>16)&0xf800)|((c>>13)&0x7c0)|((c>>10)&62)|(c>>7&1);
            else put((B*)&rgba[dst],c);
        }else{
            W l,a;
            if(format==12||format==16){
                W v=(scene[image+i/2]>>((1-i%2)*4))&15;
                l=format==12?(v>>1)*255/7:v*17;
                a=format==12?(v&1)*255:l;
            }else if(format==14){
                l=scene[image+2*i];a=scene[image+2*i+1];
            }else if(format==13){
                W v=scene[image+i];l=(v>>4)*17;a=(v&15)*17;
            }else l=a=scene[image+(i*(4u<<(format&3)))/8];
            if(cart==FORCE)atlas[dst]=(l>>3)*0x842+(a>>7);
            else rgba[dst]=l*0x010101|(a<<24);
        }
        if(pad)opaque&=rgba[dst]>>24;
        else if(!(atlas[dst]&1))opaque=0;
    }
    if(pad)border(x,y,w,h,edges);
    tile=tiles[slot]=(Tile){image,palkey,w,h,mask_fmt,x,y,edges,opaque==255,stride,phase};sums[slot]=check;
    if(alloc)nslots++;
    *hit=(struct Hit){serial,slot,scene_epoch};
    mark_atlas_rect(x-pad,y-pad,span,rows);
    if(alloc){nextx+=span;if(rows>rowh)rowh=rows;}
}
static void load_tile(W w,W h){load_rows(w,h,w,0);}
static void resolve_source(void){
    if(!need_tile||!tw||!th)return;
    need_tile=0;
    if(!windowed){load_tile(tw,th);return;}
    /* LoadTile addresses a subrectangle of SetTextureImage. The RDP
     * tile bounds can include a filtering tap past the right edge. */
    tile=(Tile){0};
    if(window_x>=image_width)return;
    // LoadTile can read packed pairs as I8 and draw them as I4.
    // Compute the row pitch in bits before converting to draw texels.
    W pitch=image_width*(4u<<image_size);
    W bits=window_y*pitch+window_x*(4u<<image_size);
    W pixel_bits=4u<<(format&3);
    W stride=pitch/pixel_bits;
    W width=(pitch-window_x*(4u<<image_size))/pixel_bits;
    if(!width||pitch%pixel_bits||bits%pixel_bits)return;
    W base=image;
    image+=bits/8;
    load_rows(tw<width?tw:width,th,stride,(bits&7)/4);
    image=base;
}
/* Dual-tile combiners: mode 1 samples only TEXEL1 (I4 glyph/mask);
 * mode 2 multiplies TEXEL0 RGB by SHADE and bakes TEXEL1 I4 into alpha. */
static W tex1_mode(void){
    if(cart==FORCE||scene_gbi==F3D)return 0;
    if(combine_hi==0xfc522bff&&(comb==0xff13fe3f||comb==0xfffffe38))return 1;
    if(combine_hi==0xfc122bff&&comb==0xfffffe38)return 2;
    return 0;
}
static void resolve_tile(void){
    W tm=tex1_mode();
    if(!need_tile&&tm==tile_mode_active)return;
    tile_mode_active=tm;
    TextureLoad t=loads[tile_base[tm==1?1:0]];
    if(scene_gbi==F3D||!t.valid){alpha_mask=0;resolve_source();return;}
    W addr=image,w=image_width,size=image_size,fmt=format,tf=tile_flags,tw0=tw,th0=th;
    W wx=window_x,wy=window_y,win=windowed;
    image=t.addr;image_width=t.width;image_size=t.size;
    window_x=t.x;window_y=t.y;windowed=t.window;
    if(tm==1){
        format=tile_fmt[1];tile_flags=tile_fl[1];tw=tile_tw[1];th=tile_th[1];
        alpha_mask=0;
    }else{
        TextureLoad m1=loads[tile_base[1]];
        alpha_mask=(tm==2&&!windowed&&format==2&&tile_fmt[1]==16&&m1.valid&&
                    tile_base[1]!=tile_base[0]&&tile_tw[1]==tw&&tile_th[1]==th)?m1.addr:0;
    }
    need_tile=1;
    resolve_source();
    alpha_mask=0;
    image=addr;image_width=w;image_size=size;format=fmt;tile_flags=tf;tw=tw0;th=th0;
    window_x=wx;window_y=wy;windowed=win;
}
static void remember_load(W y){
    if(scene_gbi!=F3D)
        loads[tile_base[y>>24&7]]=(TextureLoad){image,image_width,image_size,window_x,window_y,windowed,1};
}
static void mul(float *out,const float *a,const float *b){
    float tmp[16];
    for(int r=0;r<4;r++)for(int c=0;c<4;c++)
        tmp[4*r+c]=a[4*r]*b[c]+a[4*r+1]*b[4+c]+a[4*r+2]*b[8+c]+a[4*r+3]*b[12+c];
    memcpy(out,tmp,sizeof tmp);
}
static void transform(W addr,W params){
    float mat[16];
    for(int i=0;i<16;i++)
        mat[i]=(int16_t)scene16(addr+2*i)+scene16(addr+32+2*i)*(1.f/65536);
    float *dst=params&1?proj:view;
    if(cart!=FORCE&&(params&5)==4&&stack_top<32)
        memcpy(model_stack[stack_top++],view,sizeof view);
    if(params&2){
        memcpy(dst,mat,sizeof mat);
        if(params&1)proj_wide=0;
    }else mul(dst,mat,dst);
    if((params&1)&&!proj_wide&&frame_wide<0.999f&&
       fabsf(proj[3])+fabsf(proj[7])+fabsf(proj[11])>1.e-4f){
        for(int i=0;i<16;i+=4)proj[i]*=frame_wide;
        proj_wide=1;
    }
    mul(matrix,view,proj);
}
static float uv(float u,W n,W offset){
    if(!n)return 0.5f/SIDE;
    u=u<0?0:u>n-1?n-1:u;
    return (offset+0.5f+u)/SIDE;
}
static void vertex(Vertex *v,W addr){
    float x=(int16_t)scene16(addr),y=(int16_t)scene16(addr+2),z=(int16_t)scene16(addr+4);
    for(int i=0;i<4;i++)v->xyzw[i]=x*matrix[i]+y*matrix[4+i]+z*matrix[8+i]+matrix[12+i];
    /* This cartridge supplies signed scales for both axes. Apply the
     * viewport in clip space. Screen-space rectangles bypass it. */
    for(int i=0;i<2;i++)v->xyzw[i]=v->xyzw[i]*scale[i]+v->xyzw[3]*offset[i];
    v->uv[0]=(int16_t)scene16(addr+8)*ss;
    v->uv[1]=(int16_t)scene16(addr+10)*st;
    memcpy(v->rgba,scene+addr+12,4);
    if(geo&0x20000){
        float n[3],len=0;
        for(int i=0;i<3;i++){
            n[i]=view[i]*(int8_t)scene8(addr+12)+view[4+i]*(int8_t)scene8(addr+13)+view[8+i]*(int8_t)scene8(addr+14);
            len+=n[i]*n[i];
        }
        float inv=1/sqrtf(fmaxf(len,1.e-12f));
        for(int i=0;i<3;i++)n[i]*=inv;
        if(geo&0x40000){
            for(int i=0;i<2;i++){
                float dot=n[0]*look[i][0]+n[1]*look[i][1]+n[2]*look[i][2];
                dot=fminf(1,fmaxf(-1,dot));
                float u=(geo&0x80000)?acosf(dot)*(1.f/3.14159265f):0.5f*(1+dot);
                v->uv[i]=u*32768*(i?st:ss);
            }
        }
        float c[3]={ambient>>24,ambient>>16&255,ambient>>8&255};
        for(W j=0;j<light_count;j++){
            float *d=direction[j];
            float k=n[0]*d[0]+n[1]*d[1]+n[2]*d[2];
            if(k>0)for(int i=0;i<3;i++)c[i]+=k*((light[j]>>(24-i*8))&255);
        }
        for(int i=0;i<3;i++)v->rgba[i]=c[i]>255?255:(B)c[i];
    }
}
/* Keep the unmodified output of VTX, before ModifyVtx and strip joins.
 * Avoid copying a full batch until its matrix has actually repeated. */
typedef struct {
    W addr,n,mode,lights,base;
    float m[16],v[16],tex[2],viewport[4],dirs[7][3],axes[2][3];
    W colors[7];
    B source[32*16];
    Vertex out[32];
} VertexBatch;
static VertexBatch transformed[512];
#ifdef __ARM_NEON
static inline float fast_rsqrt(float x){
    float32x2_t v=vdup_n_f32(x);
    float32x2_t e=vrsqrte_f32(v);
    e=vmul_f32(e,vrsqrts_f32(vmul_f32(v,e),e));
    e=vmul_f32(e,vrsqrts_f32(vmul_f32(v,e),e));
    return vget_lane_f32(e,0);
}
static void load_vertices_neon(W addr,W n,W start){
    float32x4_t m0=vld1q_f32(matrix),m1=vld1q_f32(matrix+4),
                m2=vld1q_f32(matrix+8),m3=vld1q_f32(matrix+12);
    float32x4_t vscale={scale[0],scale[1],1.f,1.f};
    float32x4_t voff={offset[0],offset[1],0.f,0.f};
    int lit=(geo&0x20000)!=0;
    if(lit&&(geo&0x40000)){
        for(W i=0;i<n;i++)vertex(cache+start+i,addr+16*i);
        return;
    }
    float32x4_t v0,v1,v2,amb,lcol[7];
    float ldx[7],ldy[7],ldz[7];
    W lc=light_count;
    if(lit){
        v0=(float32x4_t){view[0],view[1],view[2],0.f};
        v1=(float32x4_t){view[4],view[5],view[6],0.f};
        v2=(float32x4_t){view[8],view[9],view[10],0.f};
        amb=(float32x4_t){(float)(ambient>>24),(float)(ambient>>16&255),(float)(ambient>>8&255),0.f};
        for(W j=0;j<lc;j++){
            ldx[j]=direction[j][0];ldy[j]=direction[j][1];ldz[j]=direction[j][2];
            lcol[j]=(float32x4_t){(float)(light[j]>>24),(float)(light[j]>>16&255),(float)(light[j]>>8&255),0.f};
        }
    }
    for(W i=0;i<n;i++){
        W a=addr+16*i;
        Vertex *v=cache+start+i;
        float x=(int16_t)scene16(a),y=(int16_t)scene16(a+2),z=(int16_t)scene16(a+4);
        float32x4_t p=vmlaq_n_f32(vmlaq_n_f32(vmlaq_n_f32(m3,m0,x),m1,y),m2,z);
        float32x4_t wv=vdupq_lane_f32(vget_high_f32(p),1);
        p=vmlaq_f32(vmulq_f32(p,vscale),wv,voff);
        vst1q_f32(v->xyzw,p);
        v->uv[0]=(int16_t)scene16(a+8)*ss;
        v->uv[1]=(int16_t)scene16(a+10)*st;
        memcpy(v->rgba,scene+a+12,4);
        if(lit){
            float nx=(int8_t)v->rgba[0],ny=(int8_t)v->rgba[1],nz=(int8_t)v->rgba[2];
            float32x4_t nv=vmlaq_n_f32(vmlaq_n_f32(vmulq_n_f32(v0,nx),v1,ny),v2,nz);
            float n0=vgetq_lane_f32(nv,0),n1=vgetq_lane_f32(nv,1),n2=vgetq_lane_f32(nv,2);
            float len=n0*n0+n1*n1+n2*n2;
            float inv=len>1.e-12f?fast_rsqrt(len):1.e6f;
            n0*=inv;n1*=inv;n2*=inv;
            float32x4_t col=amb;
            for(W j=0;j<lc;j++){
                float k=n0*ldx[j]+n1*ldy[j]+n2*ldz[j];
                if(k>0.f)col=vmlaq_n_f32(col,lcol[j],k);
            }
            float r=vgetq_lane_f32(col,0),g=vgetq_lane_f32(col,1),b=vgetq_lane_f32(col,2);
            v->rgba[0]=r>255.f?255:(B)r;
            v->rgba[1]=g>255.f?255:(B)g;
            v->rgba[2]=b>255.f?255:(B)b;
        }
    }
}
#endif
static void load_vertices(W addr,W n,W start){
    loaded_vertices+=n;
    if(hardware&&(!(geo&0x20000)||(gpu_palette&&light_count<=2)||
                  (gpu_light&&!(geo&0x40000)&&light_count==1))){
        Transform t=capture_transform();
        static Transform prev;
        static W span;
        if(!next_id||memcmp(&t,&prev,sizeof t)){next_id++;prev=t;span=0;}
        // Avoid a draw and uniform update for each small articulated part.
        // Use the accelerator for the long runs sharing a world transform.
        span+=n;
        if(!gpu_palette&&span<=32)goto cpu_load;
        // A camera or light change does not invalidate decoded object data.
        // Never reuse a previous transform or a modified working vertex.
        for(W i=start;i<start+n;i++)if(ids[i]!=next_id){ids[i]=next_id;state[i]=t;}
        static struct RawBatch {
            W addr,n;
            float ss,st;
            B source[32*16];
            Vertex out[32];
        } raw[256];
        struct RawBatch *r=&raw[((addr>>4)*2654435761u)>>24];
        if(n&&n<=32&&r->addr==addr&&r->n==n&&r->ss==ss&&r->st==st&&
           !memcmp(r->source,scene+addr,n*16)){
            memcpy(cache+start,r->out,n*sizeof(Vertex));
            cached_vertices+=n;
            return;
        }
        for(W i=0;i<n;i++){
            W p=addr+16*i;
            Vertex *v=cache+start+i;
            for(W j=0;j<3;j++)v->xyzw[j]=(int16_t)scene16(p+2*j);
            v->xyzw[3]=1;
            v->uv[0]=(int16_t)scene16(p+8)*ss;v->uv[1]=(int16_t)scene16(p+10)*st;
            memcpy(v->rgba,scene+p+12,4);
        }
        if(n&&n<=32){
            r->addr=addr;r->n=n;r->ss=ss;r->st=st;
            memcpy(r->source,scene+addr,n*16);
            memcpy(r->out,cache+start,n*sizeof(Vertex));
        }
        return;
    }
cpu_load:
    memset(ids+start,0,n*sizeof *ids);
#ifndef CHECK_LISTS
    if(!reuse_vertices){
#ifdef __ARM_NEON
        load_vertices_neon(addr,n,start);
#else
        for(W i=0;i<n;i++)vertex(cache+start+i,addr+16*i);
#endif
        return;
    }
#endif
    VertexBatch *b=&transformed[((addr>>4)*2654435761u)>>23];
    W mode=geo&0xe0000;
    float tex[2]={ss,st},vp[4]={scale[0],scale[1],offset[0],offset[1]};
    int stable=n&&n<=32&&b->addr==addr&&!memcmp(b->m,matrix,sizeof matrix);
    if(stable&&b->n==n&&b->mode==mode&&!memcmp(b->tex,tex,sizeof tex)&&
       !memcmp(b->viewport,vp,sizeof vp)&&!memcmp(b->source,scene+addr,n*16)&&
       (!(mode&0x20000)||(b->lights==light_count&&b->base==ambient&&
        !memcmp(b->v,view,sizeof view)&&!memcmp(b->colors,light,sizeof light)&&
        !memcmp(b->dirs,direction,sizeof direction)&&!memcmp(b->axes,look,sizeof look)))){
        memcpy(cache+start,b->out,n*sizeof(Vertex));
        cached_vertices+=n;
#ifdef CHECK_LISTS
        for(W i=0;i<n;i++){
            Vertex expected;vertex(&expected,addr+16*i);
            if(memcmp(&expected,cache+start+i,sizeof expected))abort();
        }
#endif
        return;
    }
    for(W i=0;i<n;i++)vertex(cache+start+i,addr+16*i);
    if(!n||n>32)return;
    if(!stable){
        b->addr=addr;b->n=0;memcpy(b->m,matrix,sizeof matrix);
        return;
    }
    b->n=n;b->mode=mode;
    memcpy(b->tex,tex,sizeof tex);memcpy(b->viewport,vp,sizeof vp);
    if(mode&0x20000){
        b->lights=light_count;b->base=ambient;
        memcpy(b->v,view,sizeof view);memcpy(b->colors,light,sizeof light);
        memcpy(b->dirs,direction,sizeof direction);memcpy(b->axes,look,sizeof look);
    }
    memcpy(b->source,scene+addr,n*16);memcpy(b->out,cache+start,n*sizeof(Vertex));
}
#ifdef CHECK_LISTS
static void measure_vertices(W addr,W n,W start);
#endif
/* The translucent title strips use inclusive model coordinates. A strip
 * ending one model unit short of its neighbour leaves a visible crack at
 * higher resolutions. Share the projected edge only for adjacent strips
 * of the same flat, half-alpha CI8 sprite. */
static void join_strip(W addr,W n,W start){
    W last=preceding;
    preceding=0;
    if(n!=4||start||tile.format!=9||tile.w!=16||tile.h!=80||
       scene32(addr+12)!=0xffffff80||scene16(addr+8)!=960||scene16(addr+24))return;
    preceding=addr;
    if(!last||last+64!=addr||scene16(last)!=scene16(addr+16)+1||
       scene32(last+2)!=scene32(addr+18)||scene32(last+50)!=scene32(addr+34))return;
    for(int i=0;i<4;i++){
        cache[1].xyzw[i]+=matrix[i]*(i<2?scale[i]:1.f)+(i<2?matrix[3]*offset[i]:0.f);
        cache[2].xyzw[i]+=matrix[i]*(i<2?scale[i]:1.f)+(i<2?matrix[3]*offset[i]:0.f);
    }
}
/* Only pass signed normals when the combiner preserves SHADE RGB or
 * multiplies it by a known constant. Other muxes need finished colors. */
static int palette_shade(W kind,int primitive_shade,W *tint){
    if(tex1_mode())return 0;
    if(comb==0xff2fffff||comb==0xfffdf6fb||comb==0xfffff7fb||
       comb==0xff37ffff||comb==0xfffcf279||kind==TINT_ADD)return 0;
    if(primitive_shade){*tint=primitive;return 1;}
    if(kind==DIRECT||kind==OPAQUE||kind==SHADE_ALPHA)return 1;
    if(cycle_type==1&&combine_hi==0xfc121603&&comb==0xff5bfff8){
        *tint=primitive;return 1;
    }
    if(cycle_type==1&&(combine_hi==0xfc127ea0||combine_hi==0xfc127e60||
       combine_hi==0xfc127e03||combine_hi==0xfc127e05)&&
       (comb==0xfffffdf8||comb==0xfffff3f8||comb==0xff17f3ff||comb==0xfffffbf8)){
        *tint=(combine_hi==0xfc127ea0||combine_hi==0xfc127e05)?environment:primitive;
        return 1;
    }
    switch(comb){
    case 0x44664924:return kind==HIGHLIGHT;
    case 0x44fe7b3d:return kind==DECAL;
    case 0x552eff7f:case 0xfffcfa7d:case 0xfffcf87c:case 0xff327f3f:
    case 0xfffdf2f9:return 0;
    default:return 1;
    }
}
static void triangle(W cmd){
    if(enabled)resolve_tile();
    unsigned f=(mode&16?1:0)|(mode&32?2:0);
    W ia=cmd>>17&127,ib=cmd>>9&127,ic=cmd>>1&127;
    W raw=ids[ia]==ids[ib]&&ids[ia]==ids[ic]?ids[ia]:0;
    W cull=!!(geo&(scene_gbi==F3DEX2?0x400:0x2000));
    int primitive_shade=combine_hi==0xfc327e64&&comb==0xfffff9fc;
    int texture=enabled&&!primitive_shade&&comb!=0xfffe793c&&comb!=0xfffe7b3d&&comb!=0xfffdf6fb;
    unsigned kind=COMBINE;
    /* SHADE with the source-alpha / memory-color blender uses vertex
     * alpha even when a texture is bound. The opaque surface blender
     * instead ignores alpha (including zero on solid health bars).
     * No cutout threshold on a smooth non-depth-writing gradient. */
    if(comb==0xfffe793c&&(mode&0xffff4020u)==0x00504000u)kind=SHADE_ALPHA;
    else if(cart==FORCE){
        kind=DIRECT;
        if(texture&&tile.opaque&&(comb==0xff33ffff||comb==0x1ffc93f9)&&
           (cache[(cmd>>17)&127].rgba[3]&cache[(cmd>>9)&127].rgba[3]&
            cache[(cmd>>1)&127].rgba[3])==255)kind=OPAQUE;
    }
    else if(!texture){
        // No discard is legal for fully opaque shading, including Z writes.
        if(primitive_shade||comb==0xfffe793c||(comb==0xfffe7b3d&&(environment&255)==255))kind=OPAQUE;
        else if(!(f&WRITE_Z))kind=DIRECT;
    }else if(combine_hi==0xfc147e28&&comb==0x44fe7b3d){
        // (TEXEL0 - SHADE) * TEXEL0_ALPHA + SHADE, alpha from ENV.
        kind=DECAL;
        if((environment&255)==255)f|=NO_BLEND;
    }else if(combine_hi==0xfc60b2c1&&comb==0x5565feff){
        // (1 - ENV) * TEXEL0 + PRIMITIVE, including saturated highlights.
        kind=TINT_ADD;
    }else if((mode&0x7020)==0x3020&&!tile.opaque&&
             ((tile.format==2&&(comb==0xfffcf279||comb==0xff33ffff||comb==0xff2fffff))||
              (cycle_type==1&&comb==0xfffff3f8&&!tex1_mode()))){
        // Approximate coverage with an alpha test on non-MSAA targets.
        // A faint filtered texel must not write Z over later geometry.
        kind=CUTOUT;f|=NO_BLEND;
    }else if(comb==0x44664924&&primitive==~0u&&tile.edges==3&&(mode&32)){
        // The highlight combiner forces alpha to one at both endpoints.
        kind=HIGHLIGHT;
    }else if(comb==0xff37ffff&&tile.format==12&&!f){
        // IA4 panorama quads end exactly on tile boundaries.
        kind=DIRECT;
    }else if(tile.w&&tile.h&&
             (((mode&0x5c01)==0&&(mode&32))||(mode&0xffff5c01u)==0x0f0a4000u)&&
             (comb==0xfffff9fc||(comb==0xff33ffff&&tile.opaque))){
        if(!(tile_flags&0x40100))kind=tile.edges==3?REPEAT:MIXED;
        else kind=COMBINE_OPAQUE;
    }else if(cycle_type==1&&tile.w&&tile.h&&!tex1_mode()&&
             comb!=0xfffffbf8&&comb!=0xff17f3ff&&comb!=0xff5bfff8&&
             (((mode&0x5c01)==0&&(mode&32)&&tile.opaque)||
              (comb==0xfffffdf8&&(mode&0x4c01)==0&&(mode&32)))){
        // Unified opaque 2-cycle HSR shader (NO_BLEND, no discard, single batch).
        kind=COMBINE_OPAQUE;
    }
    if(cart!=FORCE&&text_filt==0&&texture&&!(f&WRITE_Z)&&tile.w&&tile.h&&!(tile_flags&0x3c0f0)&&
       (kind==DIRECT||(kind==COMBINE&&(comb==0xff2fffff||comb==0xff37ffff||comb==0xfffcf279)))){
        kind=COPY_RECT;raw=0;
    }
    if(kind==OPAQUE||kind==REPEAT||kind==MIXED||kind==HIGHLIGHT||kind==COMBINE_OPAQUE)f|=NO_BLEND;
    if(cart!=FORCE&&!gpu_palette&&(f&(DEPTH|WRITE_Z|NO_BLEND))==(DEPTH|WRITE_Z|NO_BLEND)&&
       (kind==OPAQUE||kind==REPEAT||kind==MIXED))
        kind=COMBINE_OPAQUE;
    W refs[3]={ia,ib,ic},slots[3]={0};
    W fog=scene_gbi==F3DEX2&&cycle_type==1&&(geo&0x10000)&&
          (mode&0xcccc0000u)==0xc8000000u&&has_endpoints(kind);
    PaletteKey pk={.tint=~0u};
    W tf_use=tex1_mode()==1?tile_fl[1]:tile_flags;
    const float *to_use=tex1_mode()==1?tile_orig[1]:tile_origin;
    if(gpu_palette){
        raw=ids[ia]&&ids[ib]&&ids[ic]&&kind!=COPY_RECT;
        if(raw&&(state[ia].lit||state[ib].lit||state[ic].lit)&&
           !palette_shade(kind,primitive_shade,&pk.tint))raw=0;
        if(raw&&(state[ia].texgen||state[ib].texgen||state[ic].texgen)){
            if(kind==DIRECT||kind==OPAQUE||kind==SHADE_ALPHA)raw=0;
            else if(texture)for(int j=0;j<2;j++){
                W size=j?tile.h:tile.w,axis=(tf_use>>(j?10:0))&1023;
                W shift=axis&15,mask=(axis>>4)&15;
                float sc=shift>10?(float)(1u<<(16-shift)):1.f/(1u<<shift);
                if(size)pk.uv[j]=sc/((!(axis&512)&&mask)?
                    (float)(1u<<(mask+!!(axis&256))):(size>1?size-1:1));
            }
        }
        if(fog){pk.fog=fog_color;pk.params=fog_params;}
    }else if(raw&&state[ia].lit&&(primitive_shade||has_endpoints(kind)||
       comb==0xff2fffff||comb==0xfffdf6fb||comb==0xfffff7fb||comb==0xff37ffff))raw=0;
    Vertex local[3];
    if(!raw&&hardware){
        W ix[3]={ia,ib,ic};
        for(W j=0;j<3;j++){
            local[j]=cache[ix[j]];
            if(ids[ix[j]])finish_vertex(local+j,state+ix[j],1);
        }
        if(cull){
            const float *a=local[0].xyzw,*b=local[1].xyzw,*c=local[2].xyzw;
            float det=a[0]*(b[1]*c[3]-b[3]*c[1])+a[1]*(b[3]*c[0]-b[0]*c[3])+a[3]*(b[0]*c[1]-b[1]*c[0]);
            if(det<=0)return;
        }
    }else if(!raw&&cull){
        const float *a=cache[ia].xyzw,*b=cache[ib].xyzw,*c=cache[ic].xyzw;
        float det=a[0]*(b[1]*c[3]-b[3]*c[1])+a[1]*(b[3]*c[0]-b[0]*c[3])+a[3]*(b[0]*c[1]-b[1]*c[0]);
        if(det<=0)return;
    }
    int boxed=has_box(kind);
    float uv_mul[2]={0.f,0.f},uv_off[2]={0.f,0.f},uv_reg[4]={0.5f/SIDE,0.5f/SIDE,0.f,0.f};
    if(boxed&&texture){
        static const float inv_p2[17]={
            1.f,0.5f,0.25f,0.125f,0.0625f,0.03125f,0.015625f,0.0078125f,
            0.00390625f,0.001953125f,0.0009765625f,0.00048828125f,
            0.000244140625f,0.0001220703125f,6.103515625e-5f,3.0517578125e-5f,1.52587890625e-5f
        };
        for(int j=0;j<2;j++){
            W size=j?tile.h:tile.w,start=j?tile.y:tile.x;
            W axis=(tf_use>>(j?10:0))&1023;
            if(!size){uv_reg[j]=0.5f/SIDE;uv_reg[j+2]=0;continue;}
            W shift=axis&15;
            float sc=shift>10?(float)(1u<<(16-shift)):inv_p2[shift];
            W mask=(axis>>4)&15;
            int repeat=!(axis&512)&&mask;
            int mirror=repeat&&(axis&256);
            float inv=repeat?inv_p2[mask+(W)mirror]:1.f/(size>1?size-1:1);
            uv_mul[j]=sc*inv;
            uv_off[j]=(repeat?(0.5f-to_use[j]):-to_use[j])*inv;
            if(repeat&&!mirror){
                uv_reg[j]=(float)start*(1.f/SIDE);
                uv_reg[j+2]=(float)size*(1.f/SIDE);
            }else{
                uv_reg[j]=(mirror?-1.f:1.f)*(start+0.5f)*(1.f/SIDE);
                uv_reg[j+2]=(repeat?1.f:-1.f)*(size-1.f)*(1.f/SIDE);
            }
        }
        /* Clamped opaque triangles whose UVs stay inside [0,1] (e.g. SM64 skybox)
         * need no fragment UV math and get free SGX540 TSP texture prefetch. */
        if(!raw&&tile.edges==0&&!(tf_use&0x40100)&&kind==MIXED){
            int in01=1;
            for(int j=0;j<3;j++){
                const Vertex *cv=hardware?&local[j]:&cache[refs[j]];
                float uu=cv->uv[0]*uv_mul[0]+uv_off[0],vv=cv->uv[1]*uv_mul[1]+uv_off[1];
                if(uu<0.f||uu>1.f||vv<0.f||vv>1.f){in01=0;break;}
            }
            if(in01){kind=OPAQUE;boxed=0;}
        }
    }
    select_state(raw,ia,raw&&cull,raw&&(mode&0xc30)==0xc10);
    batch(f|(kind<<PROGRAM_SHIFT));
    if(gpu_palette&&raw){
        for(int j=0;j<3;j++){
            pk.id=ids[refs[j]];
            if(j&&pk.id==ids[ia]){slots[j]=slots[0];continue;}
            int slot=palette_slot(palettes+nranges,pk,state+refs[j]);
            if(slot<0){
                close_range();
                batch(f|(kind<<PROGRAM_SHIFT));
                j=-1;continue;
            }
            slots[j]=slot;
        }
    }
    for(int i=16;i>=0;i-=8){
        unsigned ix=(cmd>>i&255)>>1;
        if(gpu_palette&&raw&&packed_at[ix]==pack_epoch){
            indices[used++]=previous[ix];
            continue;
        }
        Vertex v=(raw||!hardware)?cache[ix]:local[2-i/8];
        if(gpu_palette&&raw){
            v.xyzw[3]=slots[2-i/8];
            if(state[ix].texgen)v.uv[0]=v.uv[1]=0;
        }
        // Decals may sit exactly on the receiver. A small clip-space
        // bias avoids alternate missing triangles on the 16-bit depth path.
        if(!raw&&cart!=FORCE&&(mode&0xc30)==0xc10)
            v.xyzw[2]-=v.xyzw[3]*(1.f/2048.f);
        if(primitive_shade)for(int j=0;j<3;j++)
            v.rgba[j]=(v.rgba[j]*(primitive>>(24-8*j)&255)+127)/255;
        if(!texture){
            v.uv[0]=v.uv[1]=0.5f/SIDE;
            if(kind!=SHADE_ALPHA)v.rgba[3]=255;
        }
        if(comb==0xff2fffff||comb==0xfffdf6fb||comb==0xfffff7fb)put(v.rgba,primitive);
        if(kind==DIRECT||kind==OPAQUE||kind==SHADE_ALPHA||kind==COPY_RECT){
            if(cart!=FORCE){
                if(comb==0xfffcf279)memset(v.rgba,255,4);
                if(comb==0xff37ffff)put(v.rgba,environment);
                if(comb==0xfffe7b3d)v.rgba[3]=environment;
            }
            if(texture){
                if(kind==COPY_RECT){
                    for(int j=0;j<2;j++){
                        W size=j?tile.h:tile.w,start=j?tile.y:tile.x;
                        W shift=(tf_use>>(j?10:0))&15;
                        float sc=shift>10?(float)(1u<<(16-shift)):1.f/(1u<<shift);
                        float t=v.uv[j]*sc-to_use[j];
                        if(t<0)t=0;else if(t>size-0.001f)t=size-0.001f;
                        v.uv[j]=start+t;
                    }
                }else if(uv_mul[0]||uv_mul[1]){
                    float uu=v.uv[0]*uv_mul[0]+uv_off[0],vv=v.uv[1]*uv_mul[1]+uv_off[1];
                    v.uv[0]=fabsf(uv_reg[0])+uu*fabsf(uv_reg[2]);
                    v.uv[1]=fabsf(uv_reg[1])+vv*fabsf(uv_reg[3]);
                }else{
                    v.uv[0]=uv(v.uv[0]-to_use[0],tile.w,tile.x);
                    v.uv[1]=uv(v.uv[1]-to_use[1],tile.h,tile.y);
                }
            }
        }else{
            // The final combiner cycle is affine in TEXEL0 for these
            // materials. Store both endpoints for interpolation by GLES.
            B *lo=bias[packed];
            memset(lo,0,4);
            /* First cycle TEXEL0 * SHADE, then COMBINED times
             * PRIMITIVE or ENVIRONMENT. Alpha has its own mux. */
            if(tex1_mode()==1){
                W sa=v.rgba[3];
                for(int j=0;j<3;j++)v.rgba[j]=(v.rgba[j]*(environment>>(24-8*j)&255)+127)/255;
                v.rgba[3]=(B)(((environment&255)*(comb==0xff13fe3f?sa:255)+127)/255);
                memcpy(lo,v.rgba,3);lo[3]=0;
            }else if(tex1_mode()==2){
                lo[3]=0;v.rgba[3]=(B)environment;
            }else if(cycle_type==1&&combine_hi==0xfc121603&&comb==0xff5bfff8){
                /* RGB = TEXEL0 * SHADE * PRIMITIVE, A = TEXEL0_A * PRIM_A. */
                for(int j=0;j<3;j++)v.rgba[j]=(v.rgba[j]*(primitive>>(24-8*j)&255)+127)/255;
                v.rgba[3]=(B)primitive;
            }else if(cycle_type==1&&(combine_hi==0xfc127ea0||combine_hi==0xfc127e60||
               combine_hi==0xfc127e03||combine_hi==0xfc127e05)&&
               (comb==0xfffffdf8||comb==0xfffff3f8||comb==0xff17f3ff||comb==0xfffffbf8)){
                W tint=(combine_hi==0xfc127ea0||combine_hi==0xfc127e05)?environment:primitive;
                for(int j=0;j<3;j++)v.rgba[j]=(v.rgba[j]*(tint>>(24-8*j)&255)+127)/255;
                if(comb==0xfffffdf8)lo[3]=v.rgba[3]=255;
                else if(comb==0xfffffbf8)lo[3]=v.rgba[3]=environment;
                else v.rgba[3]=comb==0xff17f3ff?(B)environment:255;
            }else switch(comb){
            case 0x44664924:
                if(kind!=HIGHLIGHT){memcpy(lo,v.rgba,4);put(v.rgba,primitive);}
                break;
            case 0x552eff7f:
                put(lo,environment);lo[3]=0;put(v.rgba,primitive);break;
            case 0xfffcf279:memset(v.rgba,255,4);break;
            case 0xfffcfa7d:
                // TEXEL0 RGB and ENV alpha. Reflected motion trails keep
                // their texture even with zero lighting in the shade input.
                memset(v.rgba,255,3);lo[3]=v.rgba[3]=environment;break;
            case 0xfffcf87c:memset(v.rgba,255,3);lo[3]=v.rgba[3];break;
            case 0xff327f3f:memcpy(lo,v.rgba,3);break;
            case 0xfffdf2f9:put(v.rgba,primitive|255);memcpy(lo,v.rgba,3);break;
            case 0xff37ffff:put(v.rgba,environment);break;
            case 0xfffe7b3d:
            case 0xfffffbfd:
                // Both SHADE and TEXEL0 * SHADE use ENV_ALPHA directly.
                // Neither the texture's alpha nor Z updates override it.
                lo[3]=v.rgba[3]=environment;
                break;
            case 0xfffff9fc:lo[3]=v.rgba[3];break;
            case 0xfffff3f9:v.rgba[3]=255;break;
            case 0x44fe7b3d:
                if(kind!=DECAL){memcpy(lo,v.rgba,3);memset(v.rgba,255,3);}
                lo[3]=v.rgba[3]=environment;break;
            case 0x5565feff:
                if(kind==TINT_ADD){put(lo,~environment);put(v.rgba,primitive);}
                else if(mode&32)v.rgba[3]=255;
                break;
            default:if(mode&32)v.rgba[3]=255;break;
            }
            if(comb==0x44664924)lo[3]=v.rgba[3]=255;
            /* G_FOG and G_RM_FOG_SHADE_A. Blend RGB after the combiner,
             * preserving the independent coverage/texture alpha. */
            if(fog&&!(gpu_palette&&raw))
                fog_endpoints(lo,v.rgba,v.xyzw,raw?state[ix].m:NULL);
            if(boxed){
                memcpy(region[packed],uv_reg,sizeof uv_reg);
                v.uv[0]=texture?v.uv[0]*uv_mul[0]+uv_off[0]:0.f;
                v.uv[1]=texture?v.uv[1]*uv_mul[1]+uv_off[1]:0.f;
            }else if(texture){
                float uu=v.uv[0]*uv_mul[0]+uv_off[0],vv=v.uv[1]*uv_mul[1]+uv_off[1];
                v.uv[0]=fabsf(uv_reg[0])+uu*fabsf(uv_reg[2]);
                v.uv[1]=fabsf(uv_reg[1])+vv*fabsf(uv_reg[3]);
            }
        }
        if(gpu_palette&&raw&&state[ix].lit)memcpy(v.rgba,cache[ix].rgba,3);
        unsigned prev=previous[ix];
        if(prev<range_start||prev>=packed||verts[prev].xyzw[0]!=v.xyzw[0]||
           memcmp(&v,verts+prev,sizeof v)||
           (boxed&&memcmp(region[prev],region[packed],sizeof region[0]))||
           ((boxed||has_endpoints(kind))&&memcmp(bias[prev],bias[packed],sizeof bias[0]))){
            prev=previous[ix]=packed;
            if(motion_enabled)model_addr[packed]=source_addr[ix];
            verts[packed++]=v;
        }
        indices[used++]=prev;
        if(gpu_palette&&raw)packed_at[ix]=pack_epoch;
    }
#ifdef CHECK_MOTION
    measure_triangle(ia,ib,ic,raw,f);
#endif
}
static float edge(W q){return ((int)(q&4095)-((q&2048)?4096:0))*.25f;}
static void rect(W x,W y,W a,W b,int solid){
    float left=edge(y>>12),top=edge(y);
    int copy=cart!=FORCE&&!solid&&cycle_type==2;
    int primitive_rect=solid&&cart!=FORCE&&cycle_type<2&&comb==0xfffdf6fb;
    int inclusive=(solid&&!primitive_rect)||(copy&&!windowed);
    float right=edge(x>>12)+inclusive,bottom=edge(x)+inclusive;
    if(right<=left||bottom<=top||right<=0||bottom<=0||left>=320||top>=240)return;
    W color=comb==0xfffcf279?~0u:primitive;
    if(solid&&!primitive_rect){
        W red=fill>>11&31,green=fill>>6&31,blue=fill>>1&31;
        color=(red*255/31<<24)|(green*255/31<<16)|(blue*255/31<<8)|255;
    }
    float u=(int16_t)(a>>16)/32.f,v=(int16_t)a/32.f;
    if(windowed){u-=tile_origin[0];v-=tile_origin[1];}
    float du=(int16_t)(b>>16)/1024.f,dv=(int16_t)b/1024.f;
    if(copy)du*=0.25f;
    unsigned order[6]={0,1,2,2,1,3};
    // RDP copy bypasses tint and filters. Interpolate the texel edges,
    // not the centers of the first and last texels. Keep scaled, flipped
    // or out-of-range rectangles on the bounded path.
    int exact=du==1&&dv==1&&u>=0&&v>=0&&
              u+(right-left)<=tile.w&&v+(bottom-top)<=tile.h;
    int point_tf=cart!=FORCE&&!solid&&text_filt==0&&enabled&&du>0&&dv>0&&u>=0&&v>=0&&
                 u+(right-left)*du<=tile.w+0.01f&&v+(bottom-top)*dv<=tile.h+0.01f;
    int point=((copy||(!solid&&(windowed||(cart==FORCE&&enabled))))&&exact)||point_tf;
    unsigned rect_flags=(point?COPY_RECT:DIRECT)<<PROGRAM_SHIFT;
    if((solid||(tile.opaque&&(point||cart!=FORCE)))&&(color&255)==255)rect_flags|=NO_BLEND;
    select_state(0,0,0,0);
    batch(rect_flags);
    for(int i=0;i<6;i++)indices[used++]=packed+order[i];
    for(W k=0;k<4;k++){
        if(motion_enabled)model_addr[packed]=0;
        Vertex *p=&verts[packed++];
        float px=k&1?right:left,py=k&2?bottom:top;
        p->xyzw[0]=px/160-1;p->xyzw[1]=1-py/120;p->xyzw[2]=0;p->xyzw[3]=1;
        if(point){
            if(du==1&&dv==1){
                p->uv[0]=tile.x+u+(px-left);p->uv[1]=tile.y+v+(py-top);
            }else{
                float su=u+(px-left)*du,sv=v+(py-top)*dv;
                if(su>tile.w-0.001f)su=tile.w-0.001f;
                if(sv>tile.h-0.001f)sv=tile.h-0.001f;
                p->uv[0]=tile.x+su;p->uv[1]=tile.y+sv;
            }
        }else{
            p->uv[0]=!solid&&(enabled||cart!=FORCE)?uv(u+(px-left)*du,tile.w,tile.x):0.5f/SIDE;
            p->uv[1]=!solid&&(enabled||cart!=FORCE)?uv(v+(py-top)*dv,tile.h,tile.y):0.5f/SIDE;
        }
        put(p->rgba,color);
        if(cart!=FORCE){
            memset(bias[packed-1],0,4);
            float *box=region[packed-1];
            box[0]=p->uv[0];box[1]=p->uv[1];box[2]=box[3]=0;
        }
    }
}
static void commands(W addr,int depth){
    if(depth>16)return;
    while(addr<=RAM-8&&gen<100000){
        gen++;
        W x=scene32(addr),y=scene32(addr+4),p=cart==FORCE?y&0x7fffff:resolve(y);
        addr+=8;
        W op=x>>24;
        if(gpu_palette&&(scene_gbi==F3DEX2?(op<5||op>7):
                         (op!=0xb1&&op!=0xb5&&op!=0xbf)))invalidate_packing();
        // F3DEX2 reuses the old vertex and display-list opcodes for
        // different operations. Convert to the common decoder before
        // dispatch, leaving the shared RDP commands intact.
        if(scene_gbi==F3DEX2&&op<0xe4){
            switch(op){
            case 0x01:op=0x04;break;
            case 0x02:op=0xb2;break;
            case 0x05:triangle(x);continue;
            case 0x06:case 0x07:op=0xb1;break;
            case 0xd7:x=(x>>1)&1;op=0xbb;break;
            case 0xd8:{
                W n=y>>6;
                if(n&&n<=stack_top){
                    stack_top-=n;memcpy(view,model_stack[stack_top],sizeof view);
                    mul(matrix,view,proj);
                }
                continue;
            }
            case 0xd9:geo=(geo&x&0xffffff)|y;continue;
            case 0xda:transform(p,((x>>2)&1)|(x&2)|((~x&1)<<2));continue;
            case 0xdb:
                if((x>>16&255)==8)fog_params=y;
                if((x>>16&255)==6)segments[x>>2&15]=y&0x7fffff;
                if((x>>16&255)==2&&y<=7*24)light_count=y/24;
                continue;
            case 0xdc:
                if((x&255)==8)x=0x00800000;
                else if((x&255)==10){
                    W index=(x>>8&255)/3;
                    if(index>9)continue;
                    x=(index<2?0x84-index*2:0x82+index*2)<<16;
                }else continue;
                op=0x03;break;
            case 0xde:op=0x06;break;
            case 0xdf:return;
            case 0xe2:if((x&65535)==0x001c)mode=y;continue;
            case 0xe3:
                if((x&65535)==0x0a01)cycle_type=y>>20&3;
                else if((x&65535)==0x1201)text_filt=y>>12&3;
                continue;
            default:continue;
            }
        }
        switch(op){
        case 0x01:transform(p,x>>16);break;
        case 0x03:
            if((x>>16&255)==0x80){
                scale[0]=(int16_t)scene16(p)/640.f;scale[1]=(int16_t)scene16(p+2)/480.f;
                offset[0]=(int16_t)scene16(p+8)/640.f-1;offset[1]=1-(int16_t)scene16(p+10)/480.f;
            }else if((x>>16&255)>=0x86&&(x>>16&255)<=0x94){
                W j=((x>>16&255)-0x86)/2;
                if(j==light_count)ambient=scene32(p);
                else if(j<light_count){
                    light[j]=scene32(p);
                    float *d=direction[j],len=0;
                    for(int i=0;i<3;i++){d[i]=(int8_t)scene8(p+8+i);len+=d[i]*d[i];}
                    if(len>0)for(int i=0;i<3;i++)d[i]/=sqrtf(len);
                }
            }
            else if((x>>16&255)==0x84||(x>>16&255)==0x82){
                int axis=(x>>16&255)==0x82;
                for(int j=0;j<3;j++)look[axis][j]=(int8_t)scene8(p+8+j)/127.f;
            }
            break;
        case 0x04:{
            W n=(x>>10)&63,start=x>>17&127;
            if(scene_gbi==F3D){n=((x>>20)&15)+1;start=(x>>16)&15;}
            if(scene_gbi==F3DEX2){
                n=(x>>12)&255;
                if(n>(x>>1&127))break;
                start=(x>>1&127)-n;
            }
            if(enabled)resolve_tile();
            if(p+n*16>RAM||start+n>128)break;
            if(motion_enabled)for(W j=0;j<n;j++)source_addr[start+j]=p+j*16+1;
            load_vertices(p,n,start);
#ifdef CHECK_LISTS
            measure_vertices(p,n,start);
#endif
            if(cart==FORCE)join_strip(p,n,start);
            break;
        }
        case 0x06:if(x&0x10000)addr=p;else commands(p,depth+1);break;
        case 0xb1:triangle(x);triangle(y);break;
        case 0xb2:{
            Vertex *v=&cache[(x>>1)&127];
            W ix=x>>1&127;
            if(ids[ix]){finish_vertex(v,state+ix,1);ids[ix]=0;}
            if((x>>16&255)==0x18){
                v->xyzw[0]=(int16_t)(y>>16)/640.f-1;
                v->xyzw[1]=1-(int16_t)y/480.f;v->xyzw[2]=0;v->xyzw[3]=1;
            }else if((x>>16&255)==16)put(v->rgba,y);
            break;
        }
        case 0xb5:{
            // G_QUAD stores four indices in the second word. Preserve
            // winding on both halves, including nonzero first indices.
            if(scene_gbi==F3D)y=(((y>>24)/10)<<25)|(((y>>16&255)/10)<<17)|
                              (((y>>8&255)/10)<<9)|((y&255)/10<<1);
            triangle(y>>8);
            triangle(((y>>8)&0xff0000)|(y&0xffff));
            break;
        }
        case 0xb6:geo&=~y;break;
        case 0xb7:geo|=y;break;
        case 0xb8:return;
        case 0xb9:if((x&65535)==0x031d)mode=y;break;
        case 0xbb:enabled=x&1;ss=(y>>16)/2097152.f;st=(y&65535)/2097152.f;break;
        case 0xba:
            if((x&65535)==0x1402)cycle_type=y>>20&3;
            else if((x&65535)==0x0c02)text_filt=y>>12&3;
            break;
        case 0xbc:
            if((x&255)==6)segments[x>>10&15]=y&0x7fffff;
            if((x&255)==2&&(y&0x7fffffff)>=32&&(y&0x7fffffff)<=256)
                light_count=((y&0x7fffffff)>>5)-1;
            break;
        case 0xbd:
            if(stack_top){memcpy(view,model_stack[--stack_top],sizeof view);mul(matrix,view,proj);}
            break;
        case 0xbf:
            if(scene_gbi==F3D)y=(((y>>16&255)/10)<<17)|(((y>>8&255)/10)<<9)|((y&255)/10<<1);
            triangle(y);break;
        case 0xe4:if(addr<=RAM-16){resolve_tile();rect(x,y,scene32(addr+4),scene32(addr+12),0);addr+=16;}break;
        case 0xef:
            if(scene_gbi==F3DEX2){cycle_type=x>>20&3;text_filt=x>>12&3;mode=y;}
            break;
        case 0xf0:palette=image;break;
        case 0xf2:{
            W k=y>>24&7;
            tile_orig[k][0]=((x>>12)&4095)*0.25f;tile_orig[k][1]=(x&4095)*0.25f;
            tile_tw[k]=(((y>>12)-(x>>12))&4095)/4+1;tile_th[k]=((y-x)&4095)/4+1;
            if(!k){
                tile_origin[0]=tile_orig[0][0];tile_origin[1]=tile_orig[0][1];
                if(cart==FORCE)load_tile(((y>>14)&1023)+1,((y>>2)&1023)+1);
                else {tw=tile_tw[0];th=tile_th[0];need_tile=1;}
            }else if(cart!=FORCE&&k==1)need_tile=1;
            break;
        }
        case 0xf3:windowed=0;remember_load(y);if(cart!=FORCE)need_tile=1;break;
        case 0xf4:
            if(cart!=FORCE){
                windowed=need_tile=1;
                window_x=(x>>14)&1023;window_y=(x>>2)&1023;
                remember_load(y);
            }
            break;
        case 0xf5:{
            W k=y>>24&7;
            tile_base[k]=x&511;tile_fmt[k]=(x>>19)&31;tile_fl[k]=y;
            if(!k){format=tile_fmt[0];tile_flags=y;}
            else if(cart!=FORCE&&k==1)need_tile=1;
            break;
        }
        case 0xf6:
            if(scene_gbi==F3DEX2&&target!=depth_target&&x==0xf64fc3bc&&!y&&
               cycle_type==0&&comb==0xfffdf6fb&&(primitive&255)==255&&!(mode&0x30)){
                if(!discard_colour_only())flush();
                clear_fill=((primitive>>27)<<11)|(((primitive>>19)&31)<<6)|(((primitive>>11)&31)<<1)|1;
                clear_bits|=GL_COLOR_BUFFER_BIT;
                break;
            }
            if(target!=depth_target&&(y!=0||x!=0xf64fc3bc||
               (cart!=FORCE&&cycle_type<2&&comb==0xfffdf6fb))){
                rect(x,y,0,0,1);break;
            }
            if(target==depth_target||!discard_colour_only())flush();
            if(target==depth_target)clear_bits|=GL_DEPTH_BUFFER_BIT;
            else {clear_fill=fill;clear_bits|=GL_COLOR_BUFFER_BIT;}
            break;
        case 0xf7:fill=y;break;
        case 0xf8:fog_color=y;break;
        case 0xfa:primitive=y;break;
        case 0xfb:environment=y;break;
        case 0xfc:combine_hi=x;comb=y;break;
        case 0xfd:image=p;image_width=(x&4095)+1;image_size=(x>>19)&3;windowed=0;break;
        case 0xfe:if(cart!=FORCE)depth_target=p;break;
        case 0xff:target=p;break;
        }
    }
}
void gfx_begin(W fbo){
    extern W width,height;
    current_program=PROGRAMS; // The frontend also owns the context between frames.
    if(!direct_ccw){
        glBindFramebuffer(GL_FRAMEBUFFER,fbo);glViewport(0,0,width,height);
        glDisable(GL_SCISSOR_TEST);
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);glDepthFunc(GL_LEQUAL);
    glDisable(GL_CULL_FACE);
    tex_slot=(tex_slot+1)%ATLAS_RING;
    tex_used_in_frame=0;
    glActiveTexture(GL_TEXTURE0);glBindTexture(GL_TEXTURE_2D,tex[tex_slot]);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,0);
    for(int i=0;i<3;i++)glEnableVertexAttribArray(i);
    if(gpu_palette)glEnableVertexAttribArray(5);
    if(cart!=FORCE){
        glEnableVertexAttribArray(4);
        glEnableVertexAttribArray(3);
    }
}
void gfx_prepare(W task){
    int want=gpu_palette?0:motion_want;
    if(want!=motion_enabled){motion_enabled=want;motion_reset();}
    fog_color=fog_params=0;
    if(scene_gbi!=F3D){
        memset(loads,0,sizeof loads);memset(tile_base,0,sizeof tile_base);
        memset(tile_fmt,0,sizeof tile_fmt);memset(tile_tw,0,sizeof tile_tw);
        memset(tile_th,0,sizeof tile_th);memset(tile_fl,0,sizeof tile_fl);
        memset(tile_orig,0,sizeof tile_orig);
    }
    tile_mode_active=alpha_mask=0;
    if(motion_enabled)memset(source_addr,0,sizeof source_addr);
    memset(ids,0,sizeof ids);next_id=active_id=active_cull=active_bias=0;
    invalidate_packing();
    palettes[0].count=0;
    serial++;preceding=0;gen=0;used=first=nranges=packed=range_start=clear_bits=0;geo=mode=0;primitive=~0u;
    memset(segments,0,sizeof segments);depth_target=0x3d8000;
    stack_top=need_tile=tw=th=cycle_type=tile_flags=windowed=image_width=combine_hi=0;
    text_filt=2;
    frame_wide=wide_scale;proj_wide=0;
    tile_origin[0]=tile_origin[1]=0;
    ambient=environment=~0u;light_count=1;memset(light,0,sizeof light);
    memset(look,0,sizeof look);look[0][0]=look[1][1]=1;
    scale[0]=scale[1]=1;offset[0]=offset[1]=0;
    commands(task,0);
}
void gfx_end(void){
    glBindBuffer(GL_ARRAY_BUFFER,0);
    if(cart!=FORCE){glDisableVertexAttribArray(3);glDisableVertexAttribArray(4);}
    for(int i=0;i<3;i++)glDisableVertexAttribArray(i);
    if(gpu_palette)glDisableVertexAttribArray(5);
    glDisable(GL_CULL_FACE);glDisable(GL_BLEND);glDisable(GL_DEPTH_TEST);glDepthMask(GL_TRUE);
    glPixelStorei(GL_UNPACK_ALIGNMENT,4);
}
void mesh_report(void){
    if(motion_enabled)motion_report();
    fprintf(stderr,"MESH gpu=%u reused=%u uploaded=%u\n",gpu_vertices,mesh_hits,mesh_uploads);
    gpu_vertices=mesh_hits=mesh_uploads=0;
}
