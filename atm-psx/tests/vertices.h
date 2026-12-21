/* Headless host profiling only. Compare full inputs, never a hash alone.
 * A coordinate match is not proof of object identity or a reusable result. */
typedef struct {W x,yz,mode,control[13];} Projection;
static struct {Projection key;W tick;} seen[1<<20];
static struct {W xy,z,used;} point[1<<20];
static W vertices,repeated,same_tick,other_tick,opcount[64];
static void vertex_report(void){
    fprintf(stderr,"VERTICES total=%u repeated_xyz=%u exact_same_tick=%u exact_other_tick=%u\n",
            vertices,repeated,same_tick,other_tick);
    for(W i=0;i<64;i++)if(opcount[i])fprintf(stderr,"GTE fn=%u n=%u\n",i,opcount[i]);
}
static void observe(W i,int shift,S lo){
    W xy=D[i*2],z=(H)D[i*2+1],h=xy*2654435761u+z*16807;
    h^=h>>16;
    W k=h&0xfffff;
    if(point[k].used&&point[k].xy==xy&&point[k].z==z)repeated++;
    point[k].used=1;point[k].xy=xy;point[k].z=z;
    Projection p={xy,z,shift|(lo==0)};
    memcpy(p.control,C,32);
    memcpy(p.control+8,C+24,20);
    for(W j=0;j<13;j++)h=(h^p.control[j])*16777619u;
    k=(h^(h>>16))&0xfffff;
    vertices++;
    if(seen[k].tick&&!memcmp(&p,&seen[k].key,sizeof p)){
        if(seen[k].tick==m.frame+1)same_tick++;
        else other_tick++;
    }
    seen[k].tick=m.frame+1;seen[k].key=p;
}
