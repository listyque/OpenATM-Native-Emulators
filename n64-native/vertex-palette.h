/* Only consecutive triangles with compatible raster state share a palette.
 * The position W lane is the slot number only inside a palette draw. */
enum { PAL_COUNT=6, PAL_ROWS=15 };
typedef struct {W id,tint,fog,params;float uv[2];} PaletteKey;
typedef struct {
    W count;
    PaletteKey keys[PAL_COUNT];
    float data[PAL_COUNT][PAL_ROWS][4];
} Palette;
static Palette palettes[512];
static GLint pal_active[PROGRAMS],pal_rows[PROGRAMS];
static void rgb(float *v,W color){
    for(int i=0;i<3;i++)v[i]=(color>>(24-8*i))&255;
}
static void palette_write(float p[PAL_ROWS][4],const Transform *t,PaletteKey k){
    memcpy(p,t->m,sizeof t->m);
    if(active_bias)for(int j=0;j<4;j++)p[j][2]-=p[j][3]/2048.f;
    for(int i=0;i<3;i++){
        memcpy(p[4+i],t->normal+3*i,3*sizeof(float));
        p[4+i][3]=(t->base>>(24-8*i))&255;
    }
    memcpy(p[7],t->dir,sizeof t->dir);p[7][3]=t->texgen;
    rgb(p[8],t->color);p[8][3]=t->lit;
    for(int i=0;i<2;i++){
        memcpy(p[9+i],t->axes[i],3*sizeof(float));
        p[9+i][3]=k.uv[i]*t->uvscale[i];
    }
    rgb(p[11],k.fog);p[11][3]=(int16_t)(k.params>>16);
    rgb(p[12],k.tint);p[12][3]=(int16_t)k.params;
    memcpy(p[13],t->second_dir,sizeof t->second_dir);
    rgb(p[14],t->second_color);
}
static int palette_slot(Palette *p,PaletteKey k,const Transform *t){
    for(W i=0;i<p->count;i++)
        if(!memcmp(&k,&p->keys[i],sizeof k))return i;
    if(p->count==PAL_COUNT)return -1;
    p->keys[p->count]=k;
    palette_write(p->data[p->count],t,k);
    return p->count++;
}
static void palette_bind(W kind,W range,int raw){
    if(pal_active[kind]<0)return;
    glUniform1f(pal_active[kind],raw?1.f:0.f);
    if(raw){
        Palette *p=palettes+range;
        glUniform4fv(pal_rows[kind],p->count*PAL_ROWS,&p->data[0][0][0]);
    }
}
#define PALETTE_VS \
    "attribute highp vec3 objectNormal;uniform highp vec4 rows[90];uniform highp float packedDraw;" \
    "void main(){tc=uv;c=tint;gl_Position=pos;highp float fogA=0.0;highp vec3 fogC=vec3(0.0);" \
    "if(packedDraw>0.5){int i=int(pos.w)*15;" \
    "gl_Position=mat4(rows[i],rows[i+1],rows[i+2],rows[i+3])*vec4(pos.xyz,1.0);" \
    "highp vec4 modulate=rows[i+12];" \
    "if(rows[i+8].w>0.5){" \
    "highp vec4 x=rows[i+4],y=rows[i+5],z=rows[i+6];" \
    "highp vec3 n=mat3(x.xyz,y.xyz,z.xyz)*objectNormal;" \
    "n*=inversesqrt(max(dot(n,n),1.0e-12));highp vec4 d=rows[i+7];" \
    "highp vec3 lit=floor(min(vec3(255.0),vec3(x.w,y.w,z.w)+max(dot(n,d.xyz),0.0)*rows[i+8].xyz+" \
    "max(dot(n,rows[i+13].xyz),0.0)*rows[i+14].xyz));" \
    "c.rgb=floor((lit*modulate.rgb+127.0)/255.0)/255.0;" \
    "if(d.w>0.5){highp vec4 s=rows[i+9],t=rows[i+10];" \
    "highp vec2 a=clamp(vec2(dot(n,s.xyz),dot(n,t.xyz)),-1.0,1.0);" \
    "tc=uv+vec2(s.w,t.w)*(d.w>1.5?acos(a)/3.14159265:0.5*(1.0+a));}}" \
    "highp vec4 f=rows[i+11];fogC=f.rgb/255.0;" \
    "if(gl_Position.w>0.0)fogA=floor(clamp(gl_Position.z/gl_Position.w*f.w+modulate.w,0.0,255.0))/255.0;" \
    "c.rgb=mix(c.rgb,fogC,fogA);} LCD_TURN "
