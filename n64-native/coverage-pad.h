/* Host diagnostic for the Start, A and stick replay used by the two
 * new-file routes. A VI can be polled repeatedly, so index by VI. */
static int replay_coverage_pad(W i){
    static FILE *file;
    static int checked;
    if(!checked){
        const char *path=getenv("CHECK_PAD");
        if(path&&!(file=fopen(path,"rb")))abort();
        checked=1;
    }
    if(!file)return 0;
    B p[6];
    if(fseek(file,i*6,SEEK_SET)||fread(p,1,sizeof p,file)!=sizeof p)abort();
    if((p[0]&~9)||p[1])abort();
    m.buttons=((p[0]&1)?0x8000:0)|((p[0]&8)?0x1000:0);
    m.stick_x=(int16_t)(p[2]|(p[3]<<8))*80/32768;
    m.stick_y=-(int16_t)(p[4]|(p[5]<<8))*80/32768;
    return 1;
}
