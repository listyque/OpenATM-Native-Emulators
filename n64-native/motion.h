/* Two generations of immutable model positions and corresponding clip
 * coordinates. Geometry only; atlas, uniforms and draw order stay owned by
 * the current packet. Nothing in this table points back into guest RAM. */
enum { MOTION_SLOTS=8192 };
struct Position { W address,xy,z,stamp; float clip[4]; };
static struct Position history_pos[2][MOTION_SLOTS];
static float halfway[MAXVERT][4],later[MAXVERT][4];
static int next_pass;
/* Material and UV seams duplicate positions under distinct model addresses.
 * Bind exact clip-space copies to one displacement for this packet only.
 * One-based indices leave zero for the end of each collision chain. */
enum { JOINT_BUCKETS=4096, CONFLICT=0xffff };
static uint16_t joint_head[JOINT_BUCKETS],joint_next[MAXVERT],joint_root[MAXVERT],from_slot[MAXVERT];
static int join_point(W j){
    W bits[4];memcpy(bits,halfway[j],sizeof bits);
    W hash=((bits[0]*2654435761u)^(bits[1]*2246822519u)^(bits[2]*3266489917u)^bits[3])>>20;
    W depth=0;
    for(W i=joint_head[hash];i;i=joint_next[i-1]){
        if(!memcmp(halfway[j],halfway[i-1],sizeof bits)){
            joint_root[j]=i-1;return 1;
        }
        if(++depth==12)return 0;
    }
    joint_next[j]=joint_head[hash];joint_head[hash]=j+1;
    joint_root[j]=j;from_slot[j]=0;return 1;
}
static W source_addr[128],model_addr[MAXVERT],generation,previous_task;
static volatile int motion_want=0;
static int motion_enabled,middle_pass;
static W eligible,moved_total,matched_total,vertices_total,cut_total;
void gfx_motion(int on){motion_want=on!=0;}
void gfx_motion_cancel(void){if(eligible)eligible--;}
static void motion_reset(void){
    if(generation)memset(history_pos,0,sizeof history_pos);
    generation=previous_task=eligible=moved_total=matched_total=vertices_total=cut_total=0;
    middle_pass=0;
}
static void motion_report(void){
    fprintf(stderr,"GEOMETRY eligible=%u corners=%u matched=%u moving=%u cuts=%u\n",
            eligible,vertices_total,matched_total,moved_total,cut_total);
    eligible=moved_total=matched_total=vertices_total=cut_total=0;
}
static void project_point(float *q,const float *p,const float *u){
    if(!u){memcpy(q,p,4*sizeof(float));return;}
    for(W k=0;k<4;k++)q[k]=p[0]*u[k]+p[1]*u[4+k]+p[2]*u[8+k]+p[3]*u[12+k];
}
static struct Position *position_slot(W stamp,W addr){
    W base=((addr>>3)*2654435761u)>>19;
    for(W i=0;i<4;i++){
        struct Position *slot=&history_pos[stamp&1][(base+i)&(MOTION_SLOTS-1)];
        if(slot->stamp!=stamp||slot->address==addr)return slot;
    }
    return NULL;
}
/* One context owner, builder parked at COMPLETE. Never regenerate a
 * partial frame: its atlas may already have been replaced. */
int gfx_half(W task,int max_insert){
    W gap=task-previous_task;
    previous_task=task;
    if(!motion_enabled||!task||!used||gpu_light||streams[0]){
        previous_task=0;return 0;
    }
    if(++generation==0){motion_reset();return 0;}
    close_range();
    W total=0,matched=0,moved=0,large=0;
    for(W i=0;i<nranges;i++){
        struct Range r=ranges[i];
        struct DrawState *s=&states[i];
        const float *matrix_now=s->raw?s->transform.m:NULL;
        for(W j=s->start;j<s->start+s->count;j++){
            float *p=halfway[j];
            project_point(p,verts[j].xyzw,matrix_now);
            W addr=model_addr[j];
            if(!(r.mode&DEPTH)||!addr||addr>RAM-5)continue;
            total++;
            W xy=word(scene+addr-1),z=scene16(addr+3);
            struct Position *now=position_slot(generation,addr);
            if(!now)continue;
            if(now->stamp==generation){
                /* Retain the key so another instance cannot reclaim this address. */
                if(memcmp(now->clip,p,sizeof now->clip))now->z=~0u;
            }else{
                now->stamp=generation;now->xy=xy;now->z=z;now->address=addr;
                memcpy(now->clip,p,sizeof now->clip);
            }
        }
    }
    if(max_insert<=0||(gap!=2&&gap!=3)||generation<2||!total)return 0;
    W want=gap-1;
    if(want>(W)max_insert)want=(W)max_insert;
    eligible++;vertices_total+=total;
    memset(joint_head,0,sizeof joint_head);
    struct Position *prior=history_pos[(generation-1)&1];
    for(W i=0;i<nranges;i++){
        if(!(ranges[i].mode&DEPTH))continue;
        struct DrawState *s=&states[i];
        for(W j=s->start;j<s->start+s->count;j++){
            if(!join_point(j)){cut_total++;return 0;}
            W addr=model_addr[j];
            if(!addr)continue;
            struct Position *a=position_slot(generation-1,addr),*b=position_slot(generation,addr);
            if(!a||!b||a->z==~0u||a->stamp!=generation-1||a->address!=addr||b->stamp!=generation||
               b->address!=addr||a->xy!=b->xy||a->z!=b->z)continue;
            matched++;
            float *p=halfway[j],*q=a->clip;
            uint16_t *src=&from_slot[joint_root[j]];
            if(p[3]<=0.0001f||q[3]<=0.0001f)continue;
            float w=p[3]*q[3],dx=fabsf(p[0]*q[3]-q[0]*p[3]),dy=fabsf(p[1]*q[3]-q[1]*p[3]);
            if(!(dx<=w*.24f&&dy<=w*.32f)){large++;*src=CONFLICT;continue;}
            if(!*src)*src=(a-prior)+1;
            else if(*src!=CONFLICT&&memcmp(prior[*src-1].clip,q,sizeof a->clip))*src=CONFLICT;
        }
    }
    if(want==2)memcpy(later,halfway,packed*sizeof(*later));
    matched_total+=matched;
    if(matched*5<total*3||large*12>matched){cut_total++;return 0;}
    for(W i=0;i<nranges;i++){
        if(!(ranges[i].mode&DEPTH))continue;
        struct DrawState *s=&states[i];
        for(W j=s->start;j<s->start+s->count;j++){
            W id=from_slot[joint_root[j]];
            if(!id||id==CONFLICT)continue;
            float *p=halfway[j],*q=prior[id-1].clip;
            float w=p[3]*q[3];
            if(fabsf(p[0]*q[3]-q[0]*p[3])*320>w||fabsf(p[1]*q[3]-q[1]*p[3])*240>w)moved++;
            if(want==2){
                for(W k=0;k<4;k++){
                    float step=(p[k]-q[k])*(1.f/3.f);
                    later[j][k]=p[k]-step;
                    p[k]=q[k]+step;
                }
            }else for(W k=0;k<4;k++)p[k]=(p[k]+q[k])*.5f;
        }
    }
    moved_total+=moved;
    if(moved<3){cut_total++;return 0;}
    /* Count eligible presentation slots, including the second third. */
    eligible+=want-1;
    next_pass=1;
    return (int)want;
}
