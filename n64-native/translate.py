"""Compile frequently executed, immutable cartridge blocks to specialized C."""
from pathlib import Path
import hashlib
import os
import struct
import sys
from lower import FP_OPS, RAM_OPS, local_body, memory_run

rom = Path(sys.argv[1]).read_bytes()
if rom[:4]==bytes.fromhex("40123780"):
    rom=b"".join(rom[i:i+4][::-1] for i in range(0,len(rom),4))
elif rom[:4]==bytes.fromhex("37804012"):
    rom=bytearray(rom)
    rom[::2],rom[1::2]=rom[1::2],rom[::2]
profiles = {
    "951b6e3ae20fa5eed054f55e9c345b7eaa913930b330cd87e0ade373233bc417":"native",
    "17ce077343c6133f8c9f2d6d6d9a4ab62c8cd2aa57c40aea1f490b4c8bb21d91":"mario",
    "d6b8538dd63f0132ecb2856e7d32816ed3c30e3e479aecd23cf83fb6ba17a5da":"kart",
}
digest=hashlib.sha256(rom).hexdigest()
generic="--snapshot" in sys.argv
profile=sys.argv[sys.argv.index("--snapshot")+1] if generic else profiles[digest]
if generic:
    assert profile.isidentifier() and profile.isascii() and profile not in profiles.values()
force=profile=="native"
prefix="" if force else profile+"_"
base=struct.unpack_from(">I",rom,8)[0]-0x80000000
directory=Path("." if force else profile)
intro="--intro" in sys.argv
if intro:
    assert profile=="mario"
    directory=Path("intro")
hits={}
for row in (directory/"hits").read_text().splitlines():
    p, count, entry = row.split()
    hits[int(p,16)] = int(count), int(entry)
span=0x100000
source=4096
overlay=intro or "--overlay" in sys.argv
if generic:
    assert not overlay
    rom=(directory/"frame.bin").read_bytes()
    base=source=0
    span=len(rom)
    assert span==0x800000
if overlay:
    # Locate a loaded code region from the training snapshot. Only full
    # consecutive pages that agree with the cartridge become candidates.
    ram=(directory/"frame.bin").read_bytes()
    outside=sorted((p for p in hits if not base<=p<base+span),key=lambda p:-hits[p][0])
    for pc in outside[:64]:
        anchor=pc&~255
        source=rom.find(ram[anchor:anchor+256])
        if source>=0 and len(set(ram[anchor:anchor+256]))>8:
            break
    else:
        raise ValueError("No matching loaded code region")
    def matches(page):
        offset=source+page-anchor
        return (0<=page<len(ram) and not base<=page<base+span and offset>=0
                and ram[page:page+256]==rom[offset:offset+256])
    lo=anchor
    hi=anchor+256
    while matches(lo-256):lo-=256
    while matches(hi):hi+=256
    source+=lo-anchor
    base,span=lo,hi-lo
    profile+="_intro" if intro else "_overlay"
    prefix=profile+"_"
    print("mapped",hex(source),hex(base),hex(span))
rom_offset=source-base
hits={a:v for a,v in hits.items() if base<=a<base+span}
budget=27000 if force else 12000 if overlay else 22000
top=set(sorted(hits,key=lambda a:-hits[a][0])[:budget])
kernels = {0x313d0:"texture_row()",0x82488:"stereo_ramp()",0x81a30:"pcm_convert()",
           0x82224:"mix_voice(1)",0x823a0:"mix_voice(0)",
           0x75308:"model_xyz()",0x755d8:"model_quads()"}
if not force:kernels={}
out = Path("gen")
out.mkdir(exist_ok=True)
parts = [open(out/f"{prefix}part{n:02}.c","w") for n in range(16)]
for part in parts:
    part.write('#include "cpu.h"\n#include "loops.h"\n')
head = open(out/("blocks.h" if force else profile+".h"),"w")
compact=os.getenv("N64_COMPACT_AOT")=="1"
table = []
slots = []
def add_entry(ix,name,size):
    if compact:
        slots.append(f"[{ix}]={len(table)+1},")
        ix=len(table)+1
    table.append(f"[{ix}]={{ {name}, {size} }},")
blocks = {}
indirect = {}
covered = set()

for p in sorted(top):
    if p in covered and not hits[p][1]:
        continue
    body = []
    exits = []
    has_branch = False
    a = p
    while a in top and a < p+128:
        if a!=p and hits[a][1] > hits[a][0]//3:
            break
        op, = struct.unpack_from(">I",rom,a+rom_offset)
        major = op>>26
        branch = major in (1,2,3,4,5,6,7,20,21,22,23) or (major==0 and op&63 in (8,9)) or (major==17 and (op>>21)&31==8)
        fpu = major in FP_OPS
        # A likely branch annuls the delay slot on the untaken path. It
        # can be entirely absent from the profile. Validate it as part of
        # the block even then, but never read outside the mapped image.
        if (force and a in (0x24e9c,0x21520)) or (branch and a+4>=base+span):
            break
        covered.add(a)
        # A plain RAM access cannot reschedule a device. Side-exit before
        # MMIO, retaining the exact PC for a single interpreter step.
        ram = major in RAM_OPS
        if ram:
            if fpu:
                body.append("if(!(m.cp[12]&(1<<29)))return;")
            body.extend(memory_run([op],0,"return;")[1])
            body.append(f"m.pc=0x80{a+4:06x}u;m.count++;")
        else:
            body.append(f"m.pc=0x80{a+4:06x}u;m.count++;step(0x80{a:06x}u,0x{op:08x}u);")
        if fpu and not ram:
            body.append("if(m.pc==0x80000180)return;")
        a += 4
        if branch:
            has_branch = True
            if major in (2,3):
                exits = [(op&0x3ffffff)*4]
            elif major==0:
                indirect[p]=(a-4,op)
            elif major != 0:
                exits = [a + 4*((op&32767)-(op&32768)),a+4]
            delay, = struct.unpack_from(">I",rom,a+rom_offset)
            if not delay and a-4 in exits:
                # Preserve the interpreter's wait-for-interrupt shortcut.
                body.append("if(m.delay==0x%08xu)skip_wait();" % (0x80000000+a-4))
            body.append("if(m.delay){m.pc=m.delay;m.delay=0;m.count++;")
            if delay:
                body.append(f"step(0x80{a:06x}u,0x{delay:08x}u);")
            body.append("}")
            covered.add(a)
            a+=4
            break
        if major==16:
            break
        if not ram and major in (42,44,45,46):
            body.append("if(due(m.event))return;")
    if a==p:
        continue
    # Pair adjacent pages so the compiler can allocate registers across
    # more edges. Keep the original 256-byte mutation checks on each edge.
    name = f"{prefix}page_{p>>9:04x}"
    # Match the entire CACHE/SLTU/BNE/ADDIU loop, including the slot.
    # The normal block guard validates these bytes for every cartridge.
    if a-p==16 and struct.unpack_from(">4I",rom,p+rom_offset)==(
            0xbd010000,0x0109082b,0x1420fffd,0x25080010):
        kernels[p]=f"cache_lines(0x80{p:06x}u)"
    ops=list(struct.unpack_from(f">{(a-p)//4}I",rom,p+rom_offset))
    if ops[:2] in ([0x3c013f80,0x00801825],[0x3c014780,0x44810000],
                   [0x27bdffe8,0x00803825],[0x27bdfff0,0x00803825],
                   [0x27bdff78,0xafbf0034],[0x27bdfff8,0x3825],
                   [0x27bdfff8,0xafa00004],[0x27bdfff8,0x47602]):
        kernels[p]=f"matrix_fold(0x80{p:06x}u)"
    local=local_body(p,ops,has_branch)
    if local is None:
        local=[f"m.pc=0x80{p:06x}u;m.count=cycles;",*body,"pc=m.pc;cycles=m.count;"]
    blocks[p] = (name,a,local,exits or [a])
def path_edges(filename):
    from collections import Counter, defaultdict
    counts=defaultdict(Counter)
    for row in Path(filename).read_text().splitlines():
        weight,*words=row.split()
        path=[tuple(int(x,16) for x in word.split(':')) for word in words]
        for (pc,op),(slot,_),(target,_) in zip(path,path[1:],path[2:]):
            dest=target-0x80000000
            if slot==pc+4 and dest in blocks:
                counts[pc-0x80000000,op][dest]+=int(weight)
    predictions=0
    for p,key in indirect.items():
        name,end,body,_=blocks[p]
        targets=[d for d,n in counts[key].most_common(2) if n>=2]
        if targets:
            blocks[p]=(name,end,body,targets)
            predictions+=1
    print("predicted indirect blocks",predictions)
    return counts

trained={}
if "--paths" in sys.argv:
    trained=path_edges(sys.argv[sys.argv.index("--paths")+1])

# Pack the hottest connected guest regions into bounded native functions.
# Code adjacency alone splits loops at arbitrary 512-byte boundaries. Weight
# by the lesser hit count (an upper bound, since the profile has no edges).
# The guard on each destination is still checked, even inside a region.
def cluster(blocks):
    owner={p:p for p in blocks}
    groups={p:[p] for p in blocks}
    sizes={p:end-p for p,(_,end,_,_) in blocks.items()}
    edges=[]
    for p,(_,end,_,exits) in blocks.items():
        for dest in set(exits):
            if dest not in blocks or p==dest:continue
            weight=min(hits[p][0],hits[dest][0])
            observed=0
            if trained and end-p>=8:
                op,=struct.unpack_from(">I",rom,end-8+rom_offset)
                observed=trained.get((end-8,op),{}).get(dest,0)
            if not observed and (weight<256 or abs(dest-p)>4096):continue
            edges.append((-observed,-weight,abs(dest-p),p,dest))
    for _,_,_,p,dest in sorted(edges):
        a,b=owner[p],owner[dest]
        if a==b or sizes[a]+sizes[b]>512 or len(groups[a])+len(groups[b])>32:continue
        for member in groups[b]:owner[member]=a
        groups[a].extend(groups.pop(b))
        sizes[a]+=sizes.pop(b)
    def region(p):
        key=owner[p]
        if len(groups[key])==1:return blocks[p][0]
        return f"{prefix}region_{key:06x}"
    return {p:(region(p),end,body,exits) for p,(_,end,body,exits) in blocks.items()}

if "--regions" in sys.argv or trained:
    blocks=cluster(blocks)
if not generic:
    if compact:
        pages_used=sorted({(p-base)//256 for p in blocks})
        page_ids={q:i+1 for i,q in enumerate(pages_used)}
        print(f"static const uint16_t {prefix}slot_page[{(span+255)//256}]={{",file=head)
        for q,i in page_ids.items():
            print(f"[{q}]={i},",file=head)
        print("};",file=head)
    for p,(name,a,*_) in blocks.items():
        ix=(p-base)//4
        if compact:
            ix=page_ids[ix//64]*64+ix%64
        add_entry(ix,name,a-p)
if force:assert blocks[0x82488][1]==0x824b4, "stereo_ramp requires full block validation"
# Keep nearby exits in the same function so a loop can carry ARM registers
# across basic blocks. Entry still goes through the exact block guard, even
# when the last instruction and its delay slot span two guest pages.
# Return candidate Count polling backedges to the shared guarded folder.
poll_heads=set()
for start in blocks:
    at=start+rom_offset
    if 0<=at<=len(rom)-32:
        call,slot,x,y,sub,cmp,back,delay=struct.unpack_from(">8I",rom,at)
        if (call>>26==3 and not slot and x>>26==y>>26==35 and
                sub&63==35 and cmp&63==43 and back&0xfc1fffff==0x1400fff9 and delay>>26==15):
            poll_heads.add(start)
pages = {}
for p,(name,*_) in blocks.items():
    pages.setdefault(name,[]).append(p)
for i,(name,starts) in enumerate(pages.items()):
    part = parts[i*len(parts)//len(pages)]
    print(f"void {name}(W,W);",file=head)
    print(f"void {name}(W pc,W cycles){{switch(pc){{",file=part)
    for p in starts:
        print(f"case 0x80{p:06x}u:goto at_{p:x};",file=part)
    print("default:m.pc=pc;m.count=cycles;return;}",file=part)
    for p in starts:
        _,end,body,exits=blocks[p]
        print(f"at_{p:x}:{{",file=part)
        if p in kernels:
            print(f"m.pc=0x80{p:06x}u;m.count=cycles;if({kernels[p]})return;",file=part)
        print(*body,sep="\n",file=part)
        for dest in dict.fromkeys(exits):
            if dest not in blocks or dest in poll_heads:
                continue
            fn,last,_,_ = blocks[dest]
            print(f"if(pc==0x80{dest:06x}u && (I)(m.event-cycles)>{(last-dest)//4}"
                  f" && !(dirty[{dest//256}]|dirty[{(last-1)//256}])){{",file=part)
            if fn==name:
                print(f"goto at_{dest:x};}}",file=part)
                continue
            print(f"extern void {fn}(W,W);",file=part)
            print("#ifdef __clang__\n__attribute__((musttail))\n#endif",file=part)
            print(f"return {fn}(pc,cycles);}}",file=part)
        print("goto leave;}",file=part)
    print("leave:m.pc=pc;m.count=cycles;}",file=part)
if generic:
    # Only retain pages that back generated code. A second page can contain
    # a delay slot without a separate entry point. Index zero means absent.
    used=sorted({q for p,(_,end,_,_) in blocks.items() for q in (p//256,(end-1)//256)})
    indices={q:i+1 for i,q in enumerate(used)}
    print(f'static const char {prefix}hash[]="{digest}";',file=head)
    print(f"static const uint16_t {prefix}index[RAM/PAGE]={{",file=head)
    for q,i in indices.items():print(f"[{q}]={i},",file=head)
    print("};",file=head)
    print(f"static const B {prefix}code[][PAGE]={{",file=head)
    for q,i in indices.items():
        print(f"[{i}]={{"+",".join(map(str,rom[q*256:q*256+256]))+"},",file=head)
    print("};",file=head)
    for p,(name,end,_,_) in blocks.items():
        add_entry(indices[p//256]*64+(p%256)//4,name,end-p)
    span=(len(used)+1)*256
    print(f"""static int {prefix}validate(W addr,W size){{
        for(W q=addr/PAGE;q<=(addr+size-1)/PAGE;q++){{
            if(!dirty[q])continue;
            W i={prefix}index[q];
            if(!i||memcmp(m.ram+q*PAGE,{prefix}code[i],PAGE))return 0;
            // Bit zero still owes the renderer a snapshot copy.
            dirty[q]&=1;
        }}
        return 1;
    }}""",file=head)
entries=span//4
if compact:
    assert len(table)<65536
    slot_count=entries if generic else (len(page_ids)+1)*64
    print(f"static const uint16_t {prefix}slot[{slot_count}]={{",*slots,"};",sep="\n",file=head)
    entries=len(table)+1
    page_bytes=0 if generic else 2*((span+255)//256)
    print("dispatch bytes ARM32",span*2,"->",page_bytes+slot_count*2+entries*8)
print("static const struct {void (*run)(W,W); W size;} "+prefix+"blocks["+str(entries)+"]={",*table,"};",sep="\n",file=head)
runner="""
static inline int run_native(W pc){
    W addr=pc-BASE,ix=(addr-START)>>2;
    if(ix>=SPAN/4)return 0;
    W size=blocks[ix].size;
    if(!size||m.event-m.count<=size/4)return 0;
    if((dirty[addr/PAGE]|dirty[(addr+size-1)/PAGE]) &&
       !code_matches(addr,size,START,SOURCE))return 0;
    W before=m.count;
    blocks[ix].run(pc,before);
    return before!=m.count;
}
"""
if generic:
    runner=runner.replace("    W addr=pc-BASE,ix=(addr-START)>>2;",
        f"    W addr=pc-BASE;if(addr>=RAM)return 0;W ix={prefix}index[addr/PAGE]*64+(addr%PAGE)/4;")
    runner=runner.replace("code_matches(addr,size,START,SOURCE)",prefix+"validate(addr,size)")
if compact:
    page_lookup="" if generic else f"ix={prefix}slot_page[ix/64]*64+ix%64;"
    runner=runner.replace("    W size=blocks[ix].size;",
        f"    {page_lookup}ix={prefix}slot[ix];if(!ix)return 0;\n    W size=blocks[ix].size;")
print(runner.replace("blocks[",prefix+"blocks[").replace("START",str(base)).replace("SPAN",str(span)).replace("SOURCE",str(source)).replace("run_native","run_"+profile),file=head)
print(profile,digest,hex(base))
print(len(table),"blocks",len(covered),"instructions",sum(hits[a][0] for a in covered if a in hits)/sum(h[0] for h in hits.values()))

if overlay:
    print(f"enum {{ {profile}_base={base}, {profile}_end={base+span} }};",file=head)
    print(f"static void init_{profile}(void){{memset(dirty+{base//256},2,{span//256});}}",file=head)
