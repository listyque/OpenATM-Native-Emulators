/* Per-load transform state. A triangle may reference vertices loaded with
 * different matrices. In that case recover clip positions before packing. */
typedef struct {
    float m[16],normal[9],dir[3];
    W lit,base,color,texgen;
    float axes[2][3],uvscale[2],second_dir[3];
    W second_color;
} Transform;
static Transform state[128],active;
static W next_id,ids[128],active_id,active_cull,active_bias;
static int hardware,gpu_light,gpu_palette;
static W gpu_vertices,mesh_hits,mesh_uploads;
static Transform capture_transform(void){
    Transform t={0};
    for(W i=0;i<16;i+=4){
        for(W j=0;j<2;j++)t.m[i+j]=matrix[i+j]*scale[j]+matrix[i+3]*offset[j];
        t.m[i+2]=matrix[i+2];t.m[i+3]=matrix[i+3];
    }
    t.lit=!!(geo&0x20000);
    if(t.lit){
        for(W j=0;j<9;j++)t.normal[j]=view[j/3*4+j%3];
        t.base=ambient;
        if(light_count){
            memcpy(t.dir,direction[0],sizeof t.dir);
            t.color=light[0];
        }
        if(light_count==2){
            memcpy(t.second_dir,direction[1],sizeof t.second_dir);
            t.second_color=light[1];
        }
        if(geo&0x40000){
            t.texgen=1+!!(geo&0x80000);
            memcpy(t.axes,look,sizeof look);
            t.uvscale[0]=32768*ss;t.uvscale[1]=32768*st;
        }
    }
    return t;
}
static void finish_vertex(Vertex *v,const Transform *t,int project){
    if(project){
        float x=v->xyzw[0],y=v->xyzw[1],z=v->xyzw[2];
        for(W i=0;i<4;i++)v->xyzw[i]=x*t->m[i]+y*t->m[i+4]+z*t->m[i+8]+t->m[i+12];
    }
    if(t->lit){
        float len=0,dot=0,dot2=0,n[3];
        for(W i=0;i<3;i++){
            float a=0;
            for(W j=0;j<3;j++)a+=t->normal[i+3*j]*(int8_t)v->rgba[j];
            n[i]=a;len+=a*a;dot+=a*t->dir[i];dot2+=a*t->second_dir[i];
        }
        dot=fmaxf(0,dot/sqrtf(fmaxf(len,1.e-12f)));
        dot2=fmaxf(0,dot2/sqrtf(fmaxf(len,1.e-12f)));
        if(t->texgen)for(int j=0;j<2;j++){
            float d=0;
            for(int i=0;i<3;i++)d+=n[i]*t->axes[j][i];
            d=fminf(1,fmaxf(-1,d/sqrtf(fmaxf(len,1.e-12f))));
            v->uv[j]=(t->texgen==2?acosf(d)/3.14159265f:0.5f*(1+d))*t->uvscale[j];
        }
        for(W i=0;i<3;i++){
            W shift=24-i*8;
            v->rgba[i]=(B)fminf(255,((t->base>>shift)&255)+dot*((t->color>>shift)&255)+
                                dot2*((t->second_color>>shift)&255));
        }
    }
}
static const float unit[16]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
static struct Uniforms { GLint matrix,normal,dir,base,color; } uniforms[PROGRAMS];
static struct Uploaded {
    Transform value;
    int valid;
} uploaded[PROGRAMS];
static void locate(GLuint id,W i){
    uploaded[i].valid=0;
    uniforms[i]=(struct Uniforms){glGetUniformLocation(id,"mvp"),glGetUniformLocation(id,"normal"),
        glGetUniformLocation(id,"sun"),glGetUniformLocation(id,"ambient"),glGetUniformLocation(id,"light")};
}
static void apply_uniforms(W kind,const Transform *t){
    struct Uniforms u=uniforms[kind];
    struct Uploaded *last=&uploaded[kind];
    const float *mat=t?t->m:unit;
    int valid=last->valid;
    if(u.matrix>=0&&(!valid||memcmp(last->value.m,mat,sizeof unit))){
        glUniformMatrix4fv(u.matrix,1,GL_FALSE,mat);
        memcpy(last->value.m,mat,sizeof unit);
    }
    last->valid=1;
    if(!gpu_light||u.base<0)return;
    if(t&&t->lit){
        if(valid&&last->value.lit&&last->value.base==t->base&&last->value.color==t->color&&
           !memcmp(last->value.normal,t->normal,sizeof t->normal)&&
           !memcmp(last->value.dir,t->dir,sizeof t->dir))return;
        last->value=*t;
        glUniformMatrix3fv(u.normal,1,GL_FALSE,t->normal);
        glUniform3fv(u.dir,1,t->dir);
        glUniform3f(u.base,t->base>>24,t->base>>16&255,t->base>>8&255);
        glUniform3f(u.color,t->color>>24,t->color>>16&255,t->color>>8&255);
    }else if(!valid||last->value.lit){
        glUniform3f(u.base,-1,0,0);
        last->value.lit=0;
    }
}
/* Cache complete contiguous ranges with local indices. Recheck all bytes,
 * including material and UV data. Matrix and light changes use uniforms.
 * Bound CPU shadow + GPU storage to 2 x 64 x 24 KiB. */
enum { MESH_LIMIT=24576, MESH_SLOTS=64 };
static struct Mesh {
    GLuint vbo,ibo;
    W bytes,verts,boxed;
    B data[MESH_LIMIT];
} meshes[MESH_SLOTS];
static void free_meshes(void){
    for(W i=0;i<MESH_SLOTS;i++){
        struct Mesh *s=meshes+i;
        if(s->vbo)glDeleteBuffers(1,&s->vbo);
        if(s->ibo)glDeleteBuffers(1,&s->ibo);
    }
    memset(meshes,0,sizeof meshes);
}
static int mesh_draw(W start,W count,W first_index,W size,int boxed){
    W bytes=count*(sizeof(Vertex)+(boxed?20:0)),total=bytes+size*2;
    if(size<72||total>MESH_LIMIT)return 0;
    W h=(count*31u+size)*31u+word((B*)verts[start].xyzw);
    h^=word((B*)verts[start+count/2].xyzw+4);
    struct Mesh *s=meshes+((h*2654435761u)>>26);
    W v=count*sizeof(Vertex),a=count*16;
    uint16_t *idx=(uint16_t*)(s->data+bytes);
    int match=s->bytes==total&&s->verts==count&&s->boxed==(W)boxed&&
        !memcmp(s->data,verts+start,v)&&
        (!boxed||(!memcmp(s->data+v,region+start,a)&&!memcmp(s->data+v+a,bias+start,4*count)));
    if(match)for(W i=0;i<size;i++)if(idx[i]!=sorted_idx[first_index+i]-start){match=0;break;}
    if(!match){
        // A changed range needs a second sighting before allocating SGX buffers.
        memcpy(s->data,verts+start,v);
        if(boxed){memcpy(s->data+v,region+start,a);memcpy(s->data+v+a,bias+start,4*count);}
        for(W i=0;i<size;i++)idx[i]=sorted_idx[first_index+i]-start;
        s->bytes=total;s->verts=count;s->boxed=boxed;
        if(s->vbo){glDeleteBuffers(1,&s->vbo);glDeleteBuffers(1,&s->ibo);s->vbo=s->ibo=0;}
        return 0;
    }
    if(!s->vbo){
        glGenBuffers(1,&s->vbo);glGenBuffers(1,&s->ibo);
        glBindBuffer(GL_ARRAY_BUFFER,s->vbo);
        glBufferData(GL_ARRAY_BUFFER,bytes,s->data,GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,s->ibo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER,size*2,idx,GL_STATIC_DRAW);
        if(glGetError()!=GL_NO_ERROR){
            glDeleteBuffers(1,&s->vbo);glDeleteBuffers(1,&s->ibo);s->vbo=s->ibo=0;
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,0);glBindBuffer(GL_ARRAY_BUFFER,0);return -1;
        }
        mesh_uploads++;
    }else{
        glBindBuffer(GL_ARRAY_BUFFER,s->vbo);glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,s->ibo);
        mesh_hits+=count;
    }
    glVertexAttribPointer(0,4,GL_FLOAT,GL_FALSE,sizeof(Vertex),0);
    glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,sizeof(Vertex),(void*)offsetof(Vertex,uv));
    glVertexAttribPointer(2,4,GL_UNSIGNED_BYTE,GL_TRUE,sizeof(Vertex),(void*)offsetof(Vertex,rgba));
    if(gpu_palette)glVertexAttribPointer(5,3,GL_BYTE,GL_FALSE,sizeof(Vertex),(void*)offsetof(Vertex,rgba));
    if(boxed){
        glVertexAttribPointer(3,4,GL_FLOAT,GL_FALSE,0,(void*)(uintptr_t)v);
        glVertexAttribPointer(4,4,GL_UNSIGNED_BYTE,GL_TRUE,0,(void*)(uintptr_t)(v+a));
    }
    glDrawElements(GL_TRIANGLES,size,GL_UNSIGNED_SHORT,NULL);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,0);
    return 1;
}
