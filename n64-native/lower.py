"""Lower verified MIPS blocks to C with local PC and cycle count."""
RAM_OPS = (32,33,35,36,37,39,40,41,43,49,53,55,57,61,63)
FP_OPS = (17,49,53,57,61)
WIDTH = {32:1,33:2,36:1,37:2,40:1,41:2,53:8,55:8,61:8,63:8}

def transfer(op):
    """Emit an already checked, naturally aligned KSEG transfer at q."""
    major, t = op >> 26, op >> 16 & 31
    size = WIDTH.get(major,4)
    fp = major in FP_OPS
    lines = []
    if major in (61,63):
        source=f"pair({t})" if fp else f"m.r[{t}]"
        lines.append(f"U v={source};dirty[q/PAGE]=1;put(m.ram+q,v>>32);put(m.ram+q+4,v);")
    elif major==53:
        lines.append(f"setpair({t},((U)word(m.ram+q)<<32)|word(m.ram+q+4));")
    elif major in (40,41,43,57):
        lines.append("dirty[q/PAGE]=1;")
        val=f"m.f[{t}]" if fp else f"(W)m.r[{t}]"
        lines.append({1:f"m.ram[q]={val};",
                      2:f"uint16_t h=__builtin_bswap16({val});memcpy(m.ram+q,&h,2);",
                      4:f"put(m.ram+q,{val});"}[size])
    elif t or fp:
        if size==2:
            lines.append("uint16_t h;memcpy(&h,m.ram+q,2);h=__builtin_bswap16(h);")
        expr={32:"(int8_t)m.ram[q]",33:"(int16_t)h",35:"sx(word(m.ram+q))",
              36:"m.ram[q]",37:"h",39:"word(m.ram+q)",49:"word(m.ram+q)",
              55:"((U)word(m.ram+q)<<32)|word(m.ram+q+4)"}[major]
        lines.append(f"m.{'f' if fp else 'r'}[{t}]={expr};")
    return "".join(lines)


def displacement(op):
    return (op&32767)-(op&32768)


def memory_run(ops,i,fail):
    """Share one check across adjacent RAM operations with a stable base.
    An unsuitable address exits before the first transfer, even if only
    a later offset hit the edge of RDRAM. The dispatcher can single-step."""
    reg=ops[i]>>21&31
    lo=displacement(ops[i])
    hi=lo
    alignment=1
    j=i
    while j<len(ops):
        op=ops[j]
        major=op>>26
        if major not in RAM_OPS or (op>>21&31)!=reg:
            break
        size=WIDTH.get(major,4)
        offset=displacement(op)
        # A single alignment check at the lowest address must imply
        # natural alignment for every member, including descending loads.
        if (offset-lo)%(max(size,alignment) if offset<lo else size):
            break
        hi=max(hi,offset+size)
        lo=min(lo,offset)
        alignment=max(alignment,size)
        j+=1
        if reg and (op>>16&31)==reg and major in (32,33,35,36,37,39,55):
            break
    # Rotate any misalignment into the unsigned high bits. A single
    # compare then validates alignment as well as both ends of the run.
    shift=alignment.bit_length()-1
    test=f"((base>>{shift})|(base<<{32-shift}))" if shift else "base"
    lines=[f"{{W base=(((W)m.r[{reg}]+({lo}))&~0x20000000u)-BASE;",
           f"if({test}>((RAM-{hi-lo})>>{shift})){{{fail}}}"]
    for op in ops[i:j]:
        lines.append(f"{{W q=base+{displacement(op)-lo};{transfer(op)}}}")
    lines.append("}")
    return j,lines


def poll_registers(ops):
    """Only direct RAM reads and pure integer operations in a self loop.
    No stores, CP0, HI/LO, traps, linked branches or external reads."""
    if len(ops)<3 or len(ops)>6:
        return []
    branch=ops[-2]
    if branch>>26 not in (4,5,6,7,20,21,22,23) or displacement(branch)!=1-len(ops):
        return []
    writes=set()
    reads_ram=False
    for op in ops[:-2]+ops[-1:]:
        k=op>>26
        if k==0 and (op&63) in (0,2,3,4,6,7,32,33,34,35,36,37,38,39,42,43):
            writes.add(op>>11&31)
        elif k in (32,33,35,36,37,39,55):
            reads_ram=True
            writes.add(op>>16&31)
        elif 8<=k<=15:
            writes.add(op>>16&31)
        else:
            return []
    writes.discard(0)
    return sorted(writes) if reads_ram and len(writes)<=2 else []


def local_body(start,ops,branch):
    """Keep the MIPS PC and cycle count local on linked edges.
    CP0, unaligned accesses and unusual delay slots retain the full path."""
    end=start+4*len(ops)
    majors=[op>>26 for op in ops]
    if any(k>=16 and k not in (17,20,21,22,23,24,25,47,*RAM_OPS) for k in majors):
        return None
    polling=poll_registers(ops) if branch else []
    lines=[f"U old{reg}=m.r[{reg}];" for reg in polling]
    if any(k in FP_OPS for k in majors):
        lines.append(f"if(!(m.cp[12]&(1<<29))){{pc=0x80{start:06x}u;goto leave;}}")
    if branch:
        op,slot=ops[-2:]
        k=op>>26
        sk=slot>>26
        if (sk in (1,2,3,4,5,6,7,20,21,22,23) or
            sk==0 and (slot&63) in (8,9) or sk==17 and (slot>>21&31)==8):
            return None
        ops=ops[:-2]
    i=0
    while i<len(ops):
        addr=start+i*4
        if majors[i] in RAM_OPS:
            fail=f"pc=0x80{addr:06x}u;cycles+={i};goto leave;"
            i,group=memory_run(ops,i,fail)
            lines.extend(group)
        elif majors[i]==17 and (ops[i]>>21&31)>=16:
            # CU1 has already been checked and no CP0 write can intervene.
            lines.append(f"fp_op(0x80{addr:06x}u,0x{ops[i]:08x}u);")
            i+=1
        else:
            lines.append(f"step(0x80{addr:06x}u,0x{ops[i]:08x}u);")
            i+=1
    if not branch:
        return lines+[f"cycles+={i};pc=0x80{end:06x}u;"]
    addr=end-8
    s,t=op>>21&31,op>>16&31
    src=f"m.r[{s}]" if s else "0"
    rt=f"m.r[{t}]" if t else "0"
    likely=False
    link=0
    if k==0:
        lines.append(f"pc=(W){src};")
        if (op&63)==9:
            link=op>>11&31
    elif k in (2,3):
        lines.append(f"pc=0x{0x80000000|((op&0x3ffffff)*4):08x}u;")
        if k==3:
            link=31
    else:
        dest=0x80000000+addr+4+4*displacement(op)
        if dest==0x80000000+addr and not slot:
            return None  # skip_wait
        if k==1:
            test=f"((S){src}<0)^{t&1}"
            if t&16:
                link=31
        elif k==17:
            test=f"((m.fcsr>>23)&1)=={t&1}"
        else:
            test={4:f"{src}=={rt}",5:f"{src}!={rt}",
                  6:f"(S){src}<=0",7:f"(S){src}>0"}[k&15]
        likely=bool(t&2) if k in (1,17) else k>=20
        lines.append(f"int take={test};pc=take?0x{dest:08x}u:0x80{end:06x}u;")
    if link:
        lines.append(f"m.r[{link}]=sx(0x80{end:06x}u);")
    lines.append(f"cycles+={i+1};")
    if k==0:
        lines.append(f"if(!pc){{pc=0x80{end-4:06x}u;goto leave;}}")
    if likely:
        lines.append("if(take){")
    if sk in RAM_OPS:
        # Preserve the pending branch for a mapped or I/O delay slot.
        fail=f"m.delay=pc;pc=0x80{end-4:06x}u;goto leave;"
        lines.extend(memory_run([slot],0,fail)[1])
    elif slot:
        lines.append(f"step(0x80{end-4:06x}u,0x{slot:08x}u);")
    lines.append("cycles++;")
    if likely:
        lines.append("}")
    if polling:
        # The taken iteration executed the delay slot and touched only
        # ordinary RAM. An identical register file repeats until an event.
        same="&&".join(f"m.r[{r}]==old{r}" for r in polling)
        n=i+2
        lines.extend([f"if(pc==0x80{start:06x}u&&{same}&&(I)(m.event-cycles)>{n}){{",
                      f"W skip=(m.event-cycles-1)/{n}*{n};",
                      "cycles+=skip;idle_cycles+=skip;}"])
    return lines
