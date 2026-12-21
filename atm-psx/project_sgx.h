/* Render-thread storage. Geometry is independent of the transform, UV,
 * colour and layer. A hash only selects a slot, never authorizes reuse. */
enum { VBO_SLOTS=64, VBO_LIMIT=1024 };
typedef struct { GLuint id; W size,uses; B *shadow; } StaticSlot;
static StaticSlot immutable[VBO_SLOTS];
static int reuse_vbo;
static W cache_hits,cache_miss,cache_saved,projected,submitted;
static const Stream *render_stream;

static int static_bind(const void *src,W n,W stride){
    if(!reuse_vbo||n<32||n>VBO_LIMIT)return 0;
    W len=n*stride,first,mid,last;
    const B *data=src;
    memcpy(&first,data,4);memcpy(&mid,data+(n/2)*stride,4);
    memcpy(&last,data+len-stride,4);
    W hash=((first*31u+mid)*31u+last)*31u+n;
    StaticSlot *s=immutable+((hash*2654435761u)>>26);
    if(s->size!=len||memcmp(s->shadow,data,len)){
        cache_miss++;
        if(!s->shadow)s->shadow=malloc(VBO_LIMIT*sizeof(Vertex));
        if(!s->shadow)return 0;
        memcpy(s->shadow,data,len);s->size=len;s->uses=1;
        return 0;
    }
    /* Never upload on a miss. SGX retains buffer revisions until swap. */
    if(s->uses>=3){
        glBindBuffer(GL_ARRAY_BUFFER,s->id);
        cache_hits++;cache_saved+=len;
        return 1;
    }
    cache_miss++;
    if(++s->uses<3)return 0;
    if(!s->id)glGenBuffers(1,&s->id);
    if(!s->id){s->size=0;return 0;}
    glBindBuffer(GL_ARRAY_BUFFER,s->id);
    glBufferData(GL_ARRAY_BUFFER,len,data,GL_STATIC_DRAW);
    if(glGetError()!=GL_NO_ERROR){
        s->size=0;glBindBuffer(GL_ARRAY_BUFFER,0);return 0;
    }
    return 1;
}
static void static_stop(void){
    for(W i=0;i<VBO_SLOTS;i++){
        StaticSlot *s=immutable+i;
        if(s->id)glDeleteBuffers(1,&s->id);
        free(s->shadow);*s=(StaticSlot){0};
    }
}

/* Screen positions are still guest-visible. Reproject only current-stream
 * PGXP matches. The exact fixed point result guards float rounding,
 * saturated inputs and ambiguous matches at an eighth-pixel boundary. */
static GLint lamp_location[5];
static W lamp_set,lit,cued;
/* Light vectors and translation rows are shared by all eligible vertices
 * of this stream. No readback or per-polygon program switches. */
static void set_lamp(W shader){
    if(!sgx_light||(lamp_set&(1u<<shader)))return;
    lamp_set|=1u<<shader;
    const LightFrame *l=&render_stream->light;
    float rows[7][4];
    for(W i=0;i<3;i++){
        for(W j=0;j<3;j++){
            W k=i*3+j;
            rows[i][j]=(I)(l->c[k/2]>>((k&1)*16));
            rows[i+3][j]=(I)(l->c[8+k/2]>>((k&1)*16));
        }
        rows[i][3]=(S)l->c[13+i];
        rows[i+3][3]=(S)l->c[5+i];
        rows[6][i]=(B)(l->material>>(i*8));
    }
    rows[6][3]=0;
    glUniform4fv(lamp_location[shader],7,rows[0]);
}
static const char project_vs[]=
    "attribute vec4 xyuv,base,rgb,point,rx,ry,params;"
    "\n#if LIGHT\nattribute vec4 shade;uniform vec4 lamp[7];"
    "vec3 illuminate(vec3 fallback){"
    "if(shade.w==0.0)return fallback;"
    "vec3 a=shade.xyz;vec3 c=a*16.0;float w=-1.0-shade.w;"
    "if(shade.w>0.0){"
    "vec3 n=clamp(floor(vec3(dot(lamp[0].xyz,a),dot(lamp[1].xyz,a),"
    "dot(lamp[2].xyz,a))/4096.0),0.0,32767.0);"
    "vec3 b=floor(vec3(dot(lamp[3].xyz,n),dot(lamp[4].xyz,n),dot(lamp[5].xyz,n))"
    "/4096.0)+vec3(lamp[3].w,lamp[4].w,lamp[5].w);"
    "c=shade.w==1.0?b:clamp(b,0.0,32767.0)*lamp[6].xyz/256.0;w=shade.w-3.0;}"
    "vec3 fc=vec3(lamp[0].w,lamp[1].w,lamp[2].w);"
    "if(w>=0.0)c+=w*clamp(floor(fc-c),-32768.0,32767.0)/4096.0;"
    "vec3 result=clamp(floor(c/16.0),0.0,255.0);"
    "if(any(greaterThan(abs(result-fallback*255.0),vec3(0.25))))return fallback;"
    "return result*(1.0/255.0);}\n#endif\n"
    "uniform vec2 scale;varying highp vec2 uv;varying highp vec4 bounds;"
    "varying lowp vec4 col;void main(){vec2 pos=xyuv.xy;"
    "if(point.w>0.0){"
    "vec2 ir=clamp(floor(vec2(dot(rx.xyz,point.xyz),dot(ry.xyz,point.xyz))"
    "/4096.0)+vec2(rx.w,ry.w),-32768.0,32767.0);"
    "vec2 p=(ir*params.x+params.yz)*8.0;"
    "vec2 error=p-pos;"
    "if(all(greaterThan(error,vec2(0.01)))&&all(lessThan(error,vec2(0.99))))pos=floor(p);}"
    "gl_Position=vec4(pos*scale+vec2(-1.,1.),params.w,1.);"
    "uv=xyuv.zw/vec2(4096.,2048.);bounds=base/vec4(4096.,2048.,4096.,2048.);"
    "vec3 tint=rgb.rgb;\n#if LIGHT\ntint=illuminate(tint);\n#endif\ncol=vec4(tint,rgb.a);"
    "}";
typedef struct { float x[4],y[4],p[4]; } Rows;
static void project_bind(const Vertex *v,W n,W textured){
    static I xyz[BANK_VERTS][4];
    static Rows rows[BANK_VERTS];
    static LightVertex shades[BANK_VERTS];
    submitted+=n;
    for(W i=0;i<n;i++){
        if(sgx_light&&textured){
            W key=v[i].color&0xffffff;
            const LightVertex *p=render_stream->light.slot+light_hash(key);
            if(p->key==key&&p->kind){
                shades[i]=*p;
                if(p->kind>0)lit++;else cued++;
            }else shades[i].kind=0;
        }
        W ref=v[i].packed>>12;
        Rows *r=rows+i;
        r->p[3]=((v[i].packed&4095)+1)*(2.f/CAP)-1.f;
        if(!ref){memset(xyz[i],0,sizeof xyz[i]);continue;}
        W key=render_stream->pgxp[ref-1].key;
        const ProjectInput *s=render_stream->input+ref-1;
        projected++;
        memcpy(xyz[i],s->xyz,sizeof s->xyz);
        for(int j=0;j<3;j++){r->x[j]=s->rot[j];r->y[j]=s->rot[j+3];}
        r->x[3]=s->tx;r->y[3]=s->ty;
        r->p[0]=s->q*(1.f/65536);
        r->p[1]=s->ox*(1.f/65536)+(v[i].x>>3)-(I)key;
        r->p[2]=s->oy*(1.f/65536)+(v[i].y>>3)-(I)(key>>16);
    }
    glBindBuffer(GL_ARRAY_BUFFER,0);
    glVertexAttribPointer(3,4,GL_FLOAT,GL_FALSE,sizeof(Rows),rows[0].p);
    glVertexAttribPointer(4,4,GL_FLOAT,GL_FALSE,sizeof(Rows),rows[0].x);
    glVertexAttribPointer(5,4,GL_FLOAT,GL_FALSE,sizeof(Rows),rows[0].y);
    if(sgx_light){
        if(!textured)memset(shades,0,n*sizeof *shades);
        glVertexAttribPointer(7,4,GL_SHORT,GL_FALSE,sizeof(LightVertex),&shades[0].x);
    }
    int resident=static_bind(xyz,n,sizeof xyz[0]);
    glVertexAttribPointer(6,4,GL_SHORT,GL_FALSE,0,resident?NULL:xyz);
    glBindBuffer(GL_ARRAY_BUFFER,0);
}
