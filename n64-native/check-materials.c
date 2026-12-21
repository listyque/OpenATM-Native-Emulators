/* Check the CPU-side RDP state and vertex packing without a GL context. */
#include <assert.h>
#include "render.c"

enum Cart cart;
enum Gbi scene_gbi;
static B test_scene[RAM];
B *scene=test_scene;
static U test_version[RAM/TRACK_BYTES];
U scene_epoch,*scene_version=test_version;
void submit_partial(void){abort();}

static void emit(W addr,W x,W y){
    put(scene+addr,x);
    put(scene+addr+4,y);
}

int main(void){
    clear_bits=GL_DEPTH_BUFFER_BIT;
    used=6;packed=4;flags=WRITE_Z;
    assert(!discard_colour_only()&&used==6);
    close_range();
    flags=0;used+=3;
    assert(!discard_colour_only()&&nranges==1);
    ranges[0].mode=0;
    assert(discard_colour_only()&&clear_bits==GL_DEPTH_BUFFER_BIT);
    assert(!(used|first|packed|range_start|nranges));
    clear_bits=0;
    cart=MARIO;
    reset_atlas();
    image=0x200;
    format=12;
    scene[image]=0xf0;
    load_tile(2,1);
    assert(rgba[tile.y*SIDE+tile.x]==~0u&&rgba[tile.y*SIDE+tile.x+1]==0);
    format=13;
    scene[image]=0xb5;
    load_tile(1,1);
    assert(rgba[tile.y*SIDE+tile.x]==0x55bbbbbb);
    format=14;
    scene[image+1]=0x82;
    load_tile(1,1);
    assert(rgba[tile.y*SIDE+tile.x]==0x82b5b5b5);
    format=16;
    load_tile(2,1);
    assert(rgba[tile.y*SIDE+tile.x]==0xbbbbbbbb);
    assert(rgba[tile.y*SIDE+tile.x+1]==0x55555555);
    emit(0,0xbc000002,0x80000060);
    emit(8,0x03860010,0x100);
    emit(16,0x03880010,0x110);
    emit(24,0x038a0010,0x120);
    emit(32,0xb8000000,0);
    put(scene+0x100,0x50000000);scene[0x108]=127;
    put(scene+0x110,0x00400000);scene[0x11a]=127;
    put(scene+0x120,0x20100800);
    commands(0,0);
    assert(light_count==2&&ambient==0x20100800);
    view[0]=view[5]=view[10]=view[15]=1;
    geo=0x60000;comb=0x44664924;
    enabled=1;primitive=~0u;
    put(scene+0x14c,0x00007fff);
    vertex(cache,0x140);
    assert(word(cache[0].rgba)==0x205008ff);
    tile=(Tile){.w=32,.h=32,.x=20,.y=30};
    tile_flags=0x14050;
    cache[0].uv[0]=63.5f;cache[0].uv[1]=-16.5f;
    triangle(0);
    assert(word(bias[indices[0]])==0x205008ff&&word(verts[indices[0]].rgba)==~0u);
    assert(verts[indices[0]].uv[0]==2&&verts[indices[0]].uv[1]==-0.5f);
    tile_flags=0x98270;tile.w=128;tile.h=64;
    triangle(0);
    assert(verts[indices[3]].uv[0]==0.5f&&region[indices[3]][2]<0&&region[indices[3]][3]<0);
    tile_flags=0x54150;
    triangle(0);
    assert(verts[indices[6]].uv[0]==1&&region[indices[6]][0]<0&&region[indices[6]][1]<0);
    cart=FORCE;comb=0xff2fffff;primitive=0xffffff6f;
    triangle(0);
    assert(verts[indices[9]].rgba[3]==111);
    cart=MARIO;
    format=17;image=0x300;
    put(scene+image,0x11223344);
    tile_flags=0x14050;
    load_tile(2,2);
    W *p=rgba+tile.y*SIDE+tile.x;
    assert(tile.edges==3&&p[-1]==p[1]&&p[2]==p[0]&&p[-SIDE-1]==p[SIDE+1]);
    assert(p[2*SIDE+2]==p[0]);
    mode=0x552078;comb=0xfffff9fc;
    triangle(0);
    assert((flags>>PROGRAM_SHIFT)==REPEAT&&(flags&NO_BLEND));
    tile_flags=0x80200;
    load_tile(2,2);
    W *q=rgba+tile.y*SIDE+tile.x;
    assert(p!=q&&tile.edges==0&&q[-1]==q[0]&&q[2]==q[1]&&q[-SIDE-1]==q[0]);
    triangle(0);
    assert((flags>>PROGRAM_SHIFT)==MIXED);
    comb=0xff33ffff;
    triangle(0);
    assert((flags>>PROGRAM_SHIFT)==COMBINE&&!(flags&NO_BLEND));
    comb=0xfffe793c;
    triangle(0);
    assert((flags>>PROGRAM_SHIFT)==OPAQUE&&(flags&NO_BLEND));
    comb=0x44664924;
    triangle(0);
    assert((flags>>PROGRAM_SHIFT)==COMBINE&&!(flags&NO_BLEND));
    tile_flags=0x14050;primitive=~0u;
    load_tile(2,2);
    W at=used;
    triangle(0);
    assert((flags>>PROGRAM_SHIFT)==HIGHLIGHT&&(flags&NO_BLEND));
    assert(word(verts[indices[at]].rgba)==0x205008ff);
    primitive=0xff0000ff;
    triangle(0);
    assert((flags>>PROGRAM_SHIFT)==COMBINE&&word(verts[indices[at+3]].rgba)==primitive);
    // Copy an 8x16 digit from the middle and then the end of a 104x16 strip.
    tile=(Tile){.w=104,.h=16,.x=400,.y=300};
    cycle_type=2;
    for(unsigned u=80;u<=96;u+=16){
        at=used;
        rect((28u<<12)|60,0,u<<21,0x10000400,0);
        assert((flags>>PROGRAM_SHIFT)==COPY_RECT&&used==at+6);
        assert(verts[indices[at]].uv[0]==400+u&&verts[indices[at+5]].uv[0]==408+u);
        assert(verts[indices[at]].uv[1]==300&&verts[indices[at+5]].uv[1]==316);
    }
    rect((28u<<12)|60,0,100u<<21,0x10000400,0);
    assert((flags>>PROGRAM_SHIFT)==DIRECT);
    // Two triangles sharing an edge, followed by changed vertex opacity.
    cart=FORCE;serial++;reset_atlas();
    format=2;image=0x500;mode=0x552078;comb=0xff33ffff;
    used=first=nranges=packed=range_start=0;
    put(scene+image,0xffff1235);
    load_tile(2,1);
    assert(tile.opaque);
    for(int i=0;i<4;i++){cache[i].xyzw[0]=i;put(cache[i].rgba,~0u);}
    triangle(0x000204);triangle(0x020604);
    assert((flags&NO_BLEND)&&packed==4&&used==6);
    assert(indices[3]==indices[1]&&indices[5]==indices[2]);
    cache[1].rgba[3]=128;
    triangle(0x000204);
    assert(!(flags&NO_BLEND)&&verts[indices[7]].rgba[3]==128);
    cache[1].rgba[3]=255;
    triangle(0x000204);
    assert((flags&NO_BLEND)&&verts[indices[10]].rgba[3]==255);
    serial++;put(scene+image,0xffff1234);
    load_tile(2,1);triangle(0x000204);
    assert(!tile.opaque&&!(flags&NO_BLEND));
    close_range();
    assert(nranges==1&&ranges[0].size==15&&ranges[0].first==0);
    assert(ranges[0].mode==((DIRECT<<PROGRAM_SHIFT)|DEPTH|WRITE_Z));
    at=used;
    rect((8<<12)|4,0,0,0x04000400,0);
    assert((flags>>PROGRAM_SHIFT)==COPY_RECT&&used==at+6);
    assert(indices[at+2]==indices[at+3]&&indices[at+1]==indices[at+4]);
    assert(verts[indices[at+5]].uv[0]==tile.x+2);
    close_range();
    assert(nranges==2&&ranges[1].size==6&&ranges[1].first==15);
    // Both the image and the palette can straddle version boundaries.
    serial++;scene_epoch=1;image=2047;palette=4095;format=9;
    scene[image]=0;scene[image+1]=1;
    put(scene+palette,0x1235abcd);
    load_tile(2,1);
    serial++;scene_version[6]=++scene_epoch;
    W before=reused_bytes;
    load_tile(2,1);
    assert(reused_bytes==before+514&&tile.opaque);
    // SHADE can fade to transparent even if the RSP left texturing on.
    comb=0xfffe793c;mode=0x005041c8;enabled=1;
    put(cache[0].rgba,0xff0000af);put(cache[1].rgba,0xff000000);
    at=used;triangle(0x000204);
    assert((flags>>PROGRAM_SHIFT)==SHADE_ALPHA&&!(flags&NO_BLEND));
    assert(word(verts[indices[at]].rgba)==0xff0000af);
    assert(word(verts[indices[at+1]].rgba)==0xff000000);
    mode=0x0f0a4000;enabled=0;
    at=used;triangle(0x000204);
    assert((flags>>PROGRAM_SHIFT)==DIRECT&&verts[indices[at+1]].rgba[3]==255);
    enabled=1;primitive=~0u;
    rect((8<<12)|4,0,0,0x04000400,0);
    assert((flags&NO_BLEND)&&(flags>>PROGRAM_SHIFT)==COPY_RECT);
    primitive=0xffffff80;
    rect((8<<12)|4,0,0,0x04000400,0);
    assert(!(flags&NO_BLEND));
    serial++;scene_version[4]=++scene_epoch;
    scene[palette+3]=0;
    load_tile(2,1);
    assert(reused_bytes==before+514&&!tile.opaque);
    serial++;scene_version[2]=++scene_epoch;
    scene[image+1]=0;
    load_tile(2,1);
    assert(reused_bytes==before+514&&tile.opaque);
    // LoadTile starts at (1,1) of a five-wide intensity image. The
    // rectangle's S/T are also relative to the original image.
    cart=KART;reset_atlas();serial++;
    used=first=nranges=packed=range_start=0;geo=0;
    for(int i=0;i<20;i++)scene[0x800+i]=i;
    emit(0,0xfd880004,0x80000800);
    emit(8,0xf4004004,0x0700c008);
    emit(16,0xf5880000,0x00080200);
    emit(24,0xf2004004,0x0000c008);
    emit(32,0xfcffffff,0xfffcf279);
    emit(40,0xe400c008,0);
    emit(48,0xb3000000,0x00200020);
    emit(56,0xb2000000,0x04000400);
    emit(64,0xb8000000,0);
    cycle_type=0;commands(0,0);
    assert(tile.w==3&&tile.h==2&&tile.stride==5);
    p=rgba+tile.y*SIDE+tile.x;
    assert(p[0]==0x06060606&&p[SIDE+2]==0x0d0d0d0d);
    assert(used==6&&(flags>>PROGRAM_SHIFT)==COPY_RECT);
    assert(verts[indices[0]].uv[0]==tile.x&&verts[indices[0]].uv[1]==tile.y);
    assert(verts[indices[5]].uv[0]==tile.x+3&&verts[indices[5]].uv[1]==tile.y+2);
    image=0x806;load_rows(3,2,4,0);
    assert(rgba[(tile.y+1)*SIDE+tile.x]==0x0a0a0a0a);
    format=16;scene[0x900]=0x4e;image=0x900;
    load_rows(1,1,1,1);
    assert(rgba[tile.y*SIDE+tile.x]==0xeeeeeeee);
    // A letter loaded as thirteen bytes per row is drawn as 26 I4 pixels.
    emit(0,0xfd88000c,0x80000a00);
    emit(8,0xf4000000,0x07034040);
    emit(16,0xf5800400,0);
    emit(24,0xf2000000,0x00068040);
    emit(32,0xfcff99ff,0xff327f3f);
    emit(40,0xb8000000,0);
    scene[0xa00+13]=0xd2;
    commands(0,0);resolve_tile();
    assert(tile.w==26&&tile.stride==26);
    p=rgba+tile.y*SIDE+tile.x;
    assert(p[SIDE]==0xdddddddd&&p[SIDE+1]==0x22222222);
    put(cache[0].rgba,0x7700aaff);
    mode=0x504240;at=used;triangle(0);
    assert(word(bias[indices[at]])==0x7700aa00&&word(verts[indices[at]].rgba)==0x7700aaff);
    // Both combine words matter, even with texturing still enabled.
    combine_hi=0xfc327e64;comb=0xfffff9fc;mode=0x552078;
    primitive=0xff8000ff;put(cache[0].rgba,0x4080ffff);
    at=used;triangle(0);
    assert((flags>>PROGRAM_SHIFT)==OPAQUE&&word(verts[indices[at]].rgba)==0x404000ff);
    combine_hi=0xfc60b2c1;comb=0x5565feff;mode=0x505978;
    primitive=0x005970e6;environment=0x000000ff;
    at=used;triangle(0);
    assert((flags>>PROGRAM_SHIFT)==TINT_ADD&&word(bias[indices[at]])==0xffffff00);
    assert(word(verts[indices[at]].rgba)==primitive&&!(flags&NO_BLEND));
    cart=MARIO;combine_hi=0xfc147e28;comb=0x44fe7b3d;mode=0x552078;
    at=used;triangle(0);
    assert((flags>>PROGRAM_SHIFT)==DECAL&&word(verts[indices[at]].rgba)==0x4080ffff);
    tile.format=2;tile.opaque=0;combine_hi=0xfc121824;comb=0xff33ffff;
    mode=0x553078;triangle(0);
    assert((flags>>PROGRAM_SHIFT)==CUTOUT&&(flags&NO_BLEND));
    mode=0x504dd8;tile.format=13;put(cache[0].rgba,0xffffffb4);
    cache[0].xyzw[2]=1;cache[0].xyzw[3]=2;
    at=used;triangle(0);
    assert((flags>>PROGRAM_SHIFT)==COMBINE&&(flags&7)==DEPTH);
    assert(verts[indices[at]].rgba[3]==180&&verts[indices[at]].xyzw[2]<1&&cache[0].xyzw[2]==1);
    // Both halves of a fading model must use the same environment alpha
    // even if the RDP leaves depth writes enabled on the translucent pass.
    mode=0x004049f8;
    for(unsigned a=0;a<255;a+=79){
        environment=0xffffff00|a;
        for(int textured=0;textured<2;textured++){
            enabled=textured;
            combine_hi=textured?0xfc127e24:0xfcffffff;
            comb=textured?0xfffffbfd:0xfffe7b3d;
            at=used;triangle(0);
            assert((flags>>PROGRAM_SHIFT)==COMBINE&&!(flags&NO_BLEND));
            assert(verts[indices[at]].rgba[3]==a&&bias[indices[at]][3]==a);
        }
    }
    // The F3DEX quad's first byte is a vertex, not padding.
    cart=KART;enabled=0;geo=0;comb=0xfffe793c;mode=0;
    for(int i=0;i<4;i++)cache[i].xyzw[0]=i;
    emit(0,0xb5000000,0x06000204);emit(8,0xb8000000,0);
    at=used;commands(0,0);
    assert(used==at+6);
    const unsigned order[]={3,0,1,3,1,2};
    for(int i=0;i<6;i++)assert(verts[indices[at+i]].xyzw[0]==order[i]);
    emit(0,0xba001402,0);emit(8,0xfcffffff,0xfffdf6fb);
    emit(16,0xfa000000,0x00000043);emit(24,0xf65003c0,0);
    emit(32,0xb8000000,0);
    target=1;depth_target=2;fill=1;
    at=used;commands(0,0);
    assert(used==at+6&&word(verts[indices[at]].rgba)==0x43);
    assert(verts[indices[at+5]].xyzw[0]==1&&verts[indices[at+5]].xyzw[1]==-1);
    mode=0x005049d8;enabled=1;comb=0xfffcfa7d;
    for(unsigned a=0;a<=192;a+=16){
        environment=a;put(cache[0].rgba,0x102030ff);
        at=used;triangle(0);
        assert(word(bias[indices[at]])==a&&word(verts[indices[at]].rgba)==(0xffffff00|a));
        assert((flags&7)==DEPTH);
    }
    // On F3DEX2 0x06 is a pair of triangles, not a nested list.
    scene_gbi=F3DEX2;cart=OTHER;
    emit(0,0xdb060010,0x80000b00);emit(8,0xde010000,0x04000000);
    emit(0xb00,0xe3000a01,0x00200000);
    emit(0xb08,0xe200001c,0x00552078);
    emit(0xb10,0x06060002,0x00060204);emit(0xb18,0xdf000000,0);
    at=used;commands(0,0);
    assert(used==at+6&&cycle_type==2&&mode==0x552078);
    for(int i=0;i<6;i++)assert(verts[indices[at+i]].xyzw[0]==order[i]);
    hardware=1;geo=0;ss=st=1;next_id=0;cached_vertices=0;
    put(scene+0x2008,0x00030004);
    load_vertices(0x2000,32,0);load_vertices(0x2000,32,0);
    cache[0].uv[0]=999;
    load_vertices(0x2000,32,1);
    assert(cached_vertices==32&&cache[1].uv[0]==3);
    ss=2;load_vertices(0x2000,32,0);
    assert(cached_vertices==32&&cache[0].uv[0]==6);
    scene[0x2009]=7;load_vertices(0x2000,32,0);
    assert(cached_vertices==32&&cache[0].uv[0]==14);
    puts("RAW_VERTEX_REUSE_OK");
    // G_TF_POINT (0xba000c02) selects crisp COPY_RECT for IA4/RGBA point-filtered quads.
    cart=MARIO;scene_gbi=F3D;hardware=0;geo=0;enabled=1;mode=0;tile_flags=0;
    tile=(Tile){.w=8,.h=16,.x=40,.y=60,.format=12};
    tile_origin[0]=tile_origin[1]=0;
    comb=0xff37ffff;environment=0x112233ff;
    emit(0,0xba000c02,0x00000000);emit(8,0xb8000000,0);
    commands(0,0);
    assert(text_filt==0);
    for(int i=0;i<3;i++){
        cache[i].uv[0]=i==0?0.f:8.f;cache[i].uv[1]=i==2?16.f:0.f;
    }
    at=used;triangle(0x00000204);
    assert((flags>>PROGRAM_SHIFT)==COPY_RECT&&used==at+3);
    assert(word(verts[indices[at]].rgba)==0x112233ff);
    assert(verts[indices[at]].uv[0]==40.f&&verts[indices[at+1]].uv[0]==40.f+(8.f-0.001f)&&verts[indices[at+2]].uv[1]==60.f+(16.f-0.001f));
    emit(0,0xba000c02,0x00002000);emit(8,0xb8000000,0);
    commands(0,0);
    assert(text_filt==2);
    at=used;triangle(0x00020400);
    assert((flags>>PROGRAM_SHIFT)==DIRECT);
    // Universal perspective widescreen scaling in transform().
    {
        B buf[64]={0};
        #define SETM(i,v) do{int32_t _q=(int32_t)lroundf((v)*65536.f); \
            buf[2*(i)]=_q>>24;buf[2*(i)+1]=(_q>>16)&255; \
            buf[32+2*(i)]=(_q>>8)&255;buf[32+2*(i)+1]=_q&255;}while(0)
        // 1) Perspective PROJECTION|LOAD: scales col 0 once.
        memset(buf,0,sizeof buf);
        SETM(0,2.f);SETM(5,2.f);SETM(10,-1.f);SETM(11,-1.f);SETM(14,-1.f);
        memcpy(scene+0x3000,buf,64);
        gfx_widescreen(0.8f);frame_wide=wide_scale;proj_wide=0;
        transform(0x3000,3);
        assert(proj_wide==1&&fabsf(proj[0]-1.6f)<1e-4f&&fabsf(proj[5]-2.f)<1e-4f);
        // 2) PROJECTION|MUL (guLookAt) must not double-scale.
        memset(buf,0,sizeof buf);
        SETM(0,1.f);SETM(5,1.f);SETM(10,1.f);SETM(12,3.f);SETM(15,1.f);
        memcpy(scene+0x3040,buf,64);
        transform(0x3040,1);
        assert(proj_wide==1&&fabsf(proj[0]-1.6f)<1e-4f&&fabsf(proj[12]-4.8f)<1e-4f);
        // 3) Pre-multiplied LookAt * Perspective (proj[3]!=0, proj[15]!=0) scaled once.
        memset(buf,0,sizeof buf);
        SETM(0,2.f);SETM(3,1.f);SETM(5,2.f);SETM(10,-1.f);SETM(15,5.f);
        memcpy(scene+0x3080,buf,64);
        transform(0x3080,3);
        assert(proj_wide==1&&fabsf(proj[0]-1.6f)<1e-4f&&fabsf(proj[3]-1.f)<1e-4f&&fabsf(proj[15]-5.f)<1e-4f);
        // 4) Orthographic guOrtho (proj[3]=proj[7]=proj[11]=0) untouched.
        memset(buf,0,sizeof buf);
        SETM(0,1.f);SETM(5,1.f);SETM(10,1.f);SETM(15,1.f);
        memcpy(scene+0x30c0,buf,64);
        transform(0x30c0,3);
        assert(proj_wide==0&&fabsf(proj[0]-1.f)<1e-4f);
        // 5) Widescreen Off leaves perspective unscaled.
        gfx_widescreen(1.f);frame_wide=wide_scale;proj_wide=0;
        transform(0x3000,3);
        assert(proj_wide==0&&fabsf(proj[0]-2.f)<1e-4f);
        #undef SETM
    }
    scene_gbi=F3DEX2;tile_base[7]=0;image=0x2000;
    remember_load(7u<<24);
    tile_base[7]=256;image=0x3000;
    remember_load(7u<<24);
    assert(loads[0].addr==0x2000&&loads[256].addr==0x3000);
    B dark[4]={0,0,0,45},bright[4]={255,255,255,180};
    fog_params=0x5355adab;fog_color=0xc8c89600;
    fog_endpoints(dark,bright,(float[]){0,0,0,1},NULL);
    assert(!dark[0]&&bright[2]==255);
    fog_endpoints(dark,bright,(float[]){0,0,1,1},NULL);
    assert(dark[0]==200&&bright[2]==150&&dark[3]==45&&bright[3]==180);
    puts("MATERIAL_STATE_OK");
}
