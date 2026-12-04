import pefile, sys, struct, collections, capstone
from capstone import x86
pe = pefile.PE(sys.argv[1]); img=pe.get_memory_mapped_image(); base=pe.OPTIONAL_HEADER.ImageBase
d=pe.OPTIONAL_HEADER.DATA_DIRECTORY[3]; data=pe.get_data(d.VirtualAddress,d.Size)
ranges=sorted(set(struct.unpack_from("<II",data,i) for i in range(0,len(data),12)))
md=capstone.Cs(capstone.CS_ARCH_X86,capstone.CS_MODE_64); md.detail=True
shape=collections.Counter(); mn=collections.Counter(); rip=0; gs=0; fs=0; icall=collections.Counter(); ijmp=collections.Counter()
lockc=collections.Counter(); rep=collections.Counter(); total=0; prefix66=0
def oshape(i):
    s=[]
    for o in i.operands:
        if o.type==x86.X86_OP_REG:
            n=i.reg_name(o.reg); s.append('x' if n.startswith('xmm') else 'y' if n.startswith('ymm') else 'r%d'%(o.size*8))
        elif o.type==x86.X86_OP_IMM: s.append('i')
        else: s.append('m%d'%(o.size*8))
    return ','.join(s)
for b,e in ranges:
    for i in md.disasm(img[b:e], base+b):
        total+=1; m=i.mnemonic; mn[m]+=1; shape[m+' '+oshape(i)]+=1
        for o in i.operands:
            if o.type==x86.X86_OP_MEM:
                if o.mem.base==x86.X86_REG_RIP: rip+=1
                if o.mem.segment==x86.X86_REG_GS: gs+=1
                if o.mem.segment==x86.X86_REG_FS: fs+=1
        if m.startswith('lock'): lockc[m]+=1
        if m.startswith('rep'): rep[m]+=1
        if m=='call' and i.operands[0].type!=x86.X86_OP_IMM:
            o=i.operands[0]; icall['reg' if o.type==x86.X86_OP_REG else ('rip-mem(IAT)' if o.mem.base==x86.X86_REG_RIP else 'mem(vtable)')]+=1
        if m=='jmp' and i.operands[0].type!=x86.X86_OP_IMM:
            o=i.operands[0]; ijmp['reg' if o.type==x86.X86_OP_REG else ('rip-mem' if o.mem.base==x86.X86_REG_RIP else 'mem')]+=1
print("functions(unique ranges)",len(ranges),"instructions",total,"distinct mnemonics",len(mn),"distinct shapes",len(shape))
print("rip-relative mem",rip,"gs:",gs,"fs:",fs)
print("indirect call",dict(icall)); print("indirect jmp",dict(ijmp))
print("lock",dict(lockc)); print("rep",dict(rep))
# coverage curve
acc=0; tot=sum(mn.values())
for k,(m,c) in enumerate(mn.most_common()):
    acc+=c
    if k+1 in (20,50,100,150,200,300): print(f"top{k+1} mnemonics cover {100*acc/tot:.3f}%")
print("all mnemonics:", ' '.join(f"{m}:{c}" for m,c in mn.most_common()))
