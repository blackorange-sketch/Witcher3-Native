#!/usr/bin/env python3
"""Differential test of the x64 lifter against the real CPU (the host must be x86-64).

Each snippet is assembled with nasm, run natively in-process (native64.S) and lifted to C (lift_tests64), from the same
registers, xmm registers and scratch memory, for many inputs; registers, xmm registers, memory and flags are compared.
Port of RA3-Native's tests/run_tests.py, widened to 64 bits."""
import os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = sys.argv[1] if len(sys.argv) > 1 else "/tmp/w3-tests"
CAP = os.environ.get("CAPSTONE", "")          # capstone source dir (with b/libcapstone.a)
os.makedirs(OUT, exist_ok=True)

tests = []   # (name, body, mask_low, mask_of)
def T(name, body, low=0xd5, of=1):
    tests.append((name, body, low, of))

MEM = "mov rsi, 0x20000100\n"
SC = 0x20000000
ARITH = ["add", "adc", "sub", "sbb", "and", "or", "xor", "cmp", "test"]
for op in ARITH:
    low = 0xc5 if op in ("and", "or", "xor", "test") else 0xd5   # AF is undefined for logic ops
    pre = "cmp rcx, rdx\n" if op in ("adc", "sbb") else ""
    for form in ["rax, rbx", "eax, ebx", "al, bl", "ax, bx", "ah, cl", "r8, r9", "r10d, r11d", "r12b, sil", "r13w, r14w", "dil, spl" if False else "dil, bpl",
                 "rcx, 0x12345678", "rcx, -0x12345678", "ecx, 0x80000000", "cl, 0x80", "cx, 0x8000", "rdx, -1", "r15, 7", "al, 0x7f"]:
        T(f"{op} {form}", f"{pre}{op} {form}", low)
    for form in ["[rsi+8], rax", "[rsi+8], eax", "rax, [rsi+8]", "r9d, [rsi+12]", "[rsi+4], bl", "dx, [rsi+2]", "qword [rsi+16], 0x7fffffff",
                 "dword [rsi+4], -2", "byte [rsi+3], 0x81", "[rsi+rcx*0+24], r11" if False else "[rsi+24], r11"]:
        T(f"{op} {form}", f"{pre}{MEM}{op} {form}", low)

for op in ["inc", "dec", "neg", "not"]:
    for r in ["rax", "eax", "al", "ax", "ch", "r9", "r10d", "r11b"]:
        T(f"{op} {r}", f"cmp rcx, rdx\n{op} {r}")
    T(f"{op} qword [mem]", f"{MEM}{op} qword [rsi+8]")
    T(f"{op} dword [mem]", f"{MEM}{op} dword [rsi+4]")
    T(f"{op} byte [mem]", f"{MEM}{op} byte [rsi+5]")

for op in ["shl", "shr", "sar"]:
    for cnt in ["1", "3", "7", "31", "8", "16", "33", "63"]:
        for r in ["rax", "eax", "bl", "cx", "r9"]:
            if r in ("bl", "cx", "eax") and int(cnt) > 31: continue
            T(f"{op} {r}, {cnt}", f"{op} {r}, {cnt}", 0xc5, 1 if cnt == "1" else 0)
    for r in ["rax", "eax", "bl", "cx"]:
        T(f"{op} {r}, cl", f"cmp rdx, rbx\n{op} {r}, cl", 0xc5, 0)
    T(f"{op} [mem], 2", f"{MEM}{op} qword [rsi+8], 2", 0xc5, 0)
for op in ["rol", "ror"]:
    for cnt in ["1", "3", "7", "31", "40"]:
        for r in ["rax", "eax", "bl", "cx"]:
            if r != "rax" and int(cnt) > 31: continue
            T(f"{op} {r}, {cnt}", f"cmp rcx, rdx\n{op} {r}, {cnt}", 0x01, 1 if cnt == "1" else 0)
for op in ["shld", "shrd"]:
    for cnt in ["1", "5", "31"]:
        T(f"{op} eax, ebx, {cnt}", f"{op} eax, ebx, {cnt}", 0xc5, 1 if cnt == "1" else 0)
        T(f"{op} rax, rbx, {cnt}", f"{op} rax, rbx, {cnt}", 0xc5, 1 if cnt == "1" else 0)
    T(f"{op} rax, rbx, 50", f"{op} rax, rbx, 50", 0xc5, 0)

T("mov forms", f"mov rax, rbx\nmov ecx, edx\nmov cl, dh\nmov ax, di\nmov r8, r15\nmov r9d, eax\nmov qword [{SC+0x200:#x}], rcx\nmov byte [{SC+0x208:#x}], ah\nmov rsi, [{SC+0x200:#x}]\nmov edx, 0x1234\nmov r10, -5")
T("movabs", "mov rax, 0x123456789abcdef0\nmov r11, 0x8000000000000000")
T("mov rip", "mov rax, [rel 0x20000300]\nmov dword [rel 0x20000308], ebx\nlea rcx, [rel 0x20000400]\nmov r9w, [rel 0x20000310]")
T("movzx", f"movzx eax, bl\nmovzx rdx, cx\nmovzx esi, byte [{SC+0x300:#x}]\nmovzx ax, bh\nmovzx r8d, word [{SC+0x302:#x}]\nmovzx r9, r10b")
T("movsx", f"movsx eax, bl\nmovsx rdx, cx\nmovsx rsi, byte [{SC+0x300:#x}]\nmovsx ax, bh\nmovsx edi, word [{SC+0x302:#x}]\nmovsx r11, r12w")
T("movsxd", f"movsxd rax, ebx\nmovsxd rcx, dword [{SC+0x300:#x}]\nmovsxd r8, r9d")
T("lea", "lea rax, [rbx+rcx*4+0x10]\nlea edx, [rsi+rdi]\nlea rcx, [rcx*8+5]\nlea si, [rbx+2]\nlea r8, [r9+r10*2-7]\nlea r11d, [r12+0x7fffffff]", 0xd5)
T("lea addr32", "mov rcx, 0x1234567fffffff00\nmov rdx, 0x9abcdef000000200\nlea eax, [ecx+edx]\nlea r8d, [ecx+edx*4-8]\nlea r9, [ecx+0x7fffffff]\nlea r10d, [edx]", 0xd5)
T("xchg", f"xchg rax, rbx\nxchg ecx, edx\nxchg cl, dl\nxchg [{SC+0x400:#x}], rsi\nxchg dx, di\nxchg r8d, r9d")
T("push pop", "push rax\npush rbx\npush 0x7fffffff\npush -3\npop rcx\npop rdx\npop rsi\npush qword [0x20000100]\npop rdi\npop r8\npush r15\npop r14")
T("leave", "push rbp\nmov rbp, rsp\nsub rsp, 32\nmov rax, 99\nleave")
T("bswap", "bswap eax\nbswap rdx\nbswap r9")
T("cdq cwde cbw cwd cdqe cqo", "cdq\ncwde\ncbw\ncwd\ncdqe\ncqo")
T("cdqe signs", "mov eax, ebx\ncdqe\nmov rdx, rcx\ncqo")
for form in ["rbx", "ebx", "cl", "cx", "qword [0x20000100]", "dword [0x20000100]", "byte [0x20000100]"]:
    T(f"mul {form}", f"mul {form}", 0x01, 1)
    T(f"imul {form}", f"imul {form}", 0x01, 1)
T("imul 2op", "imul rax, rbx\nimul ecx, [0x20000100]\nimul r8w, r9w", 0x01, 1)
T("imul 3op", "imul rax, rbx, 12345\nimul ecx, edx, -7\nimul r9, [0x20000100], 3", 0x01, 1)
T("div 64", "or rbx, 1\nxor edx, edx\ndiv rbx", 0x00, 0)
T("div 64 big", "mov r8, 0x100000000\nor rbx, r8\nmov rdx, 0xff\ndiv rbx", 0x00, 0)
T("idiv 64", "mov r8, 0x7fffffff\nand rbx, r8\nor rbx, 0x100\nmov rdx, rax\nsar rdx, 63\nidiv rbx\nneg rbx", 0x00, 0)
T("div 32", "or ebx, 1\nxor edx, edx\ndiv ebx", 0x00, 0)
T("idiv 32", "and ebx, 0x7fff\nor ebx, 0x100\nmov edx, eax\nsar edx, 31\nidiv ebx", 0x00, 0)
T("div 8", "or bl, 1\nand eax, 0xff\ndiv bl", 0x00, 0)
T("div 16", "or bx, 0x100\nand edx, 0\ndiv bx", 0x00, 0)
for cc in ["e", "ne", "b", "ae", "be", "a", "s", "ns", "p", "np", "o", "no", "l", "ge", "le", "g"]:
    T(f"set{cc}", f"cmp rbx, rdx\nset{cc} al\nset{cc} ch\nset{cc} r9b")
    T(f"cmov{cc}", f"cmp rbx, rdx\ncmov{cc} rax, rcx\ncmov{cc} esi, [0x20000100]\ncmov{cc} r8d, r9d\ncmov{cc} r10w, r11w")
    T(f"j{cc}", f"cmp ebx, edx\nj{cc} .t\nmov eax, 1\njmp .e\n.t: mov eax, 2\n.e:")
T("loop jcc", "mov ecx, 5\nxor eax, eax\n.l: add eax, ecx\ndec ecx\njnz .l")
T("loop", "mov ecx, 7\nxor eax, eax\n.l: add rax, rcx\nloop .l")
T("jrcxz", "and ecx, 1\njrcxz .z\nmov eax, 5\n.z:")
T("bsf bsr", "bsf rax, rbx\nbsr rdx, rcx\nbsf esi, [0x20000100]\nbsr r8d, r9d\nbsf r10w, r11w", 0x40, 0)
T("bt", "bt rax, 5\nbt rbx, rcx\nbt ebx, 40\nbt dword [0x20000100], 7", 0x01, 0)
T("bts btr btc", "bts rax, 3\nbtr rbx, 60\nbtc ecx, edx\nbts qword [0x20000108], 33\nbtr dword [0x20000110], 2", 0x01, 0)
T("popcnt", "popcnt rax, rbx\npopcnt ecx, edx", 0x41, 1)
T("stc clc cmc", "stc\nadc rax, 0\nclc\nadc rbx, 0\ncmc\nadc rcx, 0")
T("sahf lahf", "cmp rax, rbx\nlahf\nmov bh, ah\nsahf", 0xd5, 0)
T("pushfq popfq", "cmp rax, rbx\npushfq\npop rdx\nand rdx, 0xcd5\npush rdx\npopfq", 0xd5, 1)
T("rep movsq", "mov rsi, 0x20000100\nmov rdi, 0x20000600\nand ecx, 15\ncld\nrep movsq")
T("rep movsb", "mov rsi, 0x20000100\nmov rdi, 0x20000700\nand ecx, 31\ncld\nrep movsb")
T("rep stosd", "mov rdi, 0x20000800\nand ecx, 15\ncld\nrep stosd")
T("rep stosb", "mov rdi, 0x20000900\nand ecx, 31\ncld\nrep stosb")
T("rep stosq", "mov rdi, 0x20000a00\nand ecx, 7\ncld\nrep stosq")
T("rep stosw", "mov rdi, 0x20000a40\nand ecx, 15\ncld\nrep stosw")
T("rep movsq overlap", "mov rsi, 0x20000100\nmov rdi, 0x20000108\nand ecx, 7\ncld\nrep movsq")
T("rep movsd back", "mov rsi, 0x20000140\nmov rdi, 0x20000120\nand ecx, 15\ncld\nrep movsd")
T("std movsb", "mov rsi, 0x20000200\nmov rdi, 0x20000b00\nand ecx, 15\nstd\nrep movsb\ncld")
T("lods stos", "mov rsi, 0x20000100\nmov rdi, 0x20000c00\nlodsq\nlodsd\nlodsb\nstosw\nstosb\nstosq")
T("repne scasb", "mov rdi, 0x20000100\nmov al, [0x20000103]\nmov ecx, 100\ncld\nrepne scasb")
T("repne scasw", "mov rdi, 0x20000100\nmov ax, [0x20000106]\nmov ecx, 100\ncld\nrepne scasw")
T("repe cmpsb", "mov rsi, 0x20000100\nmov rdi, 0x20000100\nmov byte [rdi+7], 5\nmov byte [rsi+7], 6\nmov ecx, 50\ncld\nrepe cmpsb")

# ---- lock-prefixed / atomic forms (sequential semantics; atomicity itself is not testable here)
for op in ["add", "sub", "and", "or", "xor"]:
    low = 0xc5 if op in ("and", "or", "xor") else 0xd5
    T(f"lock {op} qword", MEM + f"lock {op} qword [rsi+8], rax", low)
    T(f"lock {op} dword", MEM + f"lock {op} dword [rsi+4], eax", low)
    T(f"lock {op} byte", MEM + f"lock {op} byte [rsi+5], bl", low)
T("lock inc dec", MEM + "lock inc dword [rsi+4]\nlock dec qword [rsi+8]\nlock inc byte [rsi+12]")
T("lock xadd", MEM + "lock xadd [rsi+8], rax\nlock xadd [rsi+4], ebx\nlock xadd [rsi+16], cl\nxadd [rsi+20], dx")
T("lock cmpxchg hit", MEM + "mov rax, [rsi+8]\nlock cmpxchg [rsi+8], rbx")
T("lock cmpxchg miss", MEM + "lock cmpxchg [rsi+8], rbx")
T("lock cmpxchg dword", MEM + "mov eax, [rsi+4]\nlock cmpxchg [rsi+4], ecx\nlock cmpxchg [rsi+12], edx")
T("lock bts", MEM + "lock bts qword [rsi+8], 9\nlock btr dword [rsi+16], 3", 0x01, 0)
T("xchg mem", MEM + "xchg [rsi+8], rax\nxchg bl, [rsi+17]\nxchg [rsi+20], ecx")
T("cmpxchg16b", "mov rsi, 0x20000100\nmov rax, [rsi]\nmov rdx, [rsi+8]\nlock cmpxchg16b [rsi]\nlock cmpxchg16b [rsi+16]", 0x40, 0)

# ---- SSE: values come from the float-friendly half of scratch (0x20001000..)
F = 0x20001000
LD = f"movups xmm0, [{F:#x}]\nmovups xmm1, [{F+16:#x}]\nmovups xmm9, [{F+32:#x}]\n"
ST = f"\nmovups [{F+0x100:#x}], xmm0\nmovups [{F+0x110:#x}], xmm1"
for op in ["addps", "subps", "mulps", "divps", "minps", "maxps", "sqrtps", "andps", "orps", "xorps", "andnps", "unpcklps", "unpckhps", "movlhps", "movhlps",
           "addpd", "subpd", "mulpd", "divpd", "minpd", "maxpd", "sqrtpd", "andpd", "xorpd", "orpd", "andnpd", "unpcklpd", "unpckhpd", "haddps",
           "paddd", "paddq", "psubd", "psubq", "paddw", "pmullw", "pand", "por", "pxor", "pandn", "pcmpeqd", "pcmpgtd", "pcmpeqb", "pmaddwd", "pmuludq",
           "punpcklbw", "punpckhwd", "punpckldq", "punpcklqdq", "punpckhqdq", "packuswb", "packssdw", "pavgb", "pmaxsw", "pminub", "psadbw"]:
    T(f"sse {op}", LD + f"{op} xmm0, xmm1" + ST)
    if op not in ("movlhps", "movhlps"):
        T(f"sse {op} mem", LD + f"{op} xmm9, [{F+0x40:#x}]\nmovaps xmm0, xmm9" + ST)
for op in ["addss", "subss", "mulss", "divss", "minss", "maxss", "sqrtss", "addsd", "subsd", "mulsd", "divsd", "minsd", "maxsd", "sqrtsd"]:
    T(f"sse {op}", LD + f"{op} xmm0, xmm1" + ST)
    T(f"sse {op} mem", LD + f"{op} xmm0, [{F+0x48:#x}]" + ST)
for imm in [0x00, 0x1b, 0xe4, 0x55, 0xaa, 0xc6]:
    T(f"shufps {imm:#x}", LD + f"shufps xmm0, xmm1, {imm}" + ST)
    T(f"pshufd {imm:#x}", LD + f"pshufd xmm0, xmm1, {imm}\npshuflw xmm1, xmm9, {imm}" + ST)
T("shufpd", LD + "shufpd xmm0, xmm1, 1\nshufpd xmm1, xmm9, 2" + ST)
for p in ["eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord"]:
    T(f"cmp{p}ps", LD + f"cmp{p}ps xmm0, xmm1" + ST)
    T(f"cmp{p}ss", LD + f"cmp{p}ss xmm0, xmm1" + ST)
    T(f"cmp{p}pd", LD + f"cmp{p}pd xmm0, xmm1" + ST)
    T(f"cmp{p}sd", LD + f"cmp{p}sd xmm0, xmm1" + ST)
T("comiss", LD + "comiss xmm0, xmm1")
T("ucomiss", LD + "ucomiss xmm1, xmm0")
T("comisd", LD + "comisd xmm0, xmm1")
T("ucomisd mem", LD + f"ucomisd xmm0, [{F+0x50:#x}]")
T("movss forms", LD + f"movss xmm0, xmm1\nmovss xmm2, [{F+8:#x}]\nmovss [{F+0x180:#x}], xmm1\nmovups [{F+0x190:#x}], xmm2" + ST)
T("movsd forms", LD + f"movsd xmm0, xmm1\nmovsd xmm2, [{F+8:#x}]\nmovsd [{F+0x180:#x}], xmm1\nmovups [{F+0x190:#x}], xmm2" + ST)
T("movaps forms", LD + f"movaps xmm2, xmm1\nmovaps [{F+0x1a0:#x}], xmm0\nmovaps xmm13, [{F+0x1a0:#x}]\nmovdqu [{F+0x190:#x}], xmm13" + ST)
T("movlps movhps", LD + f"movlps xmm0, [{F+0x50:#x}]\nmovhps xmm1, [{F+0x40:#x}]\nmovlps [{F+0x180:#x}], xmm1\nmovhps [{F+0x188:#x}], xmm0" + ST)
T("movd movq", f"movd xmm0, eax\nmovd xmm1, [{F:#x}]\nmovd ecx, xmm0\nmovd [{F+0x10:#x}], xmm1\nmovq xmm2, xmm1\nmovq [{F+0x20:#x}], xmm2\nmovq xmm3, [{F+0x20:#x}]\nmovq xmm4, rbx\nmovq r9, xmm4\nmovups [{F+0x100:#x}], xmm0\nmovups [{F+0x110:#x}], xmm3")
T("cvtsi2ss/sd", "cvtsi2ss xmm0, eax\ncvtsi2ss xmm1, rbx\ncvtsi2sd xmm2, ecx\ncvtsi2sd xmm3, rdx\ncvtsi2ss xmm4, dword [0x20001000]")
T("cvttss2si", LD + "cvttss2si eax, xmm0\ncvttss2si rdx, xmm1\ncvtss2si r8d, xmm9\ncvtss2si r9, xmm0" + ST)
T("cvttsd2si", LD + "cvttsd2si eax, xmm0\ncvttsd2si rdx, xmm1\ncvtsd2si r8d, xmm9\ncvtsd2si r9, xmm0" + ST)
T("cvt ps pd", LD + "cvtps2pd xmm2, xmm0\ncvtpd2ps xmm3, xmm1\ncvtss2sd xmm4, xmm9\ncvtsd2ss xmm5, xmm1\ncvtdq2ps xmm6, xmm0\ncvtdq2pd xmm7, xmm1\ncvttps2dq xmm8, xmm9\ncvtps2dq xmm10, xmm0\ncvttpd2dq xmm11, xmm1" + ST)
T("movmskps pd pmovmskb", LD + "movmskps eax, xmm0\nmovmskpd edx, xmm1\npmovmskb ecx, xmm9" + ST)
T("pextrw pinsrw", LD + "pextrw eax, xmm0, 3\npinsrw xmm1, ebx, 5\npinsrw xmm9, word [0x20001000], 1" + ST)
T("psrldq pslldq", LD + "psrldq xmm0, 3\npslldq xmm1, 7" + ST)
for op in ["psllw", "pslld", "psllq", "psrlw", "psrld", "psrlq", "psraw", "psrad"]:
    T(f"{op} imm", LD + f"{op} xmm0, 5\n{op} xmm1, 13" + ST)
    T(f"{op} imm wide", LD + f"{op} xmm0, 40\n{op} xmm1, 70" + ST)
for op in ["paddb", "psubb", "psubw", "pcmpeqw", "pcmpgtb", "pcmpgtw"]:
    T(f"sse {op}", LD + f"{op} xmm0, xmm1\n{op} xmm1, xmm9" + ST)
T("cmpps unordered", f"pcmpeqd xmm2, xmm2\npsrld xmm2, 1\n" + LD + "orps xmm1, xmm2\nmovaps xmm3, xmm0\ncmpunordps xmm0, xmm1\ncmpnltps xmm3, xmm1\nmovaps xmm1, xmm3" + ST)
for imm in [0x0c, 0x0d, 0x00, 0x01, 0x04, 0x08, 0x18, 0x38, 0x4c, 0x44]:
    T(f"pcmpistri {imm:#x}", "mov rsi, 0x20001000\nmovdqu xmm0, [rsi]\nmovdqu xmm1, [rsi+0x10]\npcmpistri xmm0, xmm1, " + str(imm), 0xc5 & ~0x04 & ~0x10, 1)
    T(f"pcmpistri strings {imm:#x}", "mov rax, 0x0000006f6c6c6568\nmovq xmm0, rax\nmov rax, 0x6c6c656820796568\nmov rdx, 0x000000006f6c6c6f\nmovq xmm1, rax\nmovq xmm2, rdx\npunpcklqdq xmm1, xmm2\npcmpistri xmm0, xmm1, " + str(imm), 0xc1, 1)
for imm in [0, 1, 2, 3, 4, 8, 9, 10, 11]:
    T(f"roundps/pd/ss/sd {imm}", LD + f"roundps xmm2, xmm0, {imm}\nroundpd xmm3, xmm1, {imm}\nroundss xmm0, xmm9, {imm}\nroundsd xmm1, [{F+0x48:#x}], {imm}" + ST)
T("ldmxcsr stmxcsr", "mov dword [0x20000100], 0x1f80\nldmxcsr [0x20000100]\nstmxcsr [0x20000104]")

# ---- Win64 calls between lifted functions (ABI mode): the callee keeps rbx/rbp/rsi/rdi/r12-r15 and clobbers the volatile
# registers; the caller only reads rax and the nonvolatile ones after the call (volatile ones are zeroed before the end, as
# their values after a call are undefined)
CALLEE = len(tests)
T("abi:callee", "push rbx\npush r12\nmov rbx, rcx\nlea r12, [rdx+r8*2]\nmov rax, rbx\nadd rax, r12\nsub rax, r9\nmov rcx, -1\nmov rdx, 7\nmov r8, 3\nmov r9, 5\nmov r10, 11\nmov r11, 13\npop r12\npop rbx")
ZV = "\nxor ecx, ecx\nxor edx, edx\nxor r8d, r8d\nxor r9d, r9d\nxor r10d, r10d\nxor r11d, r11d"
T("abi:call direct", f"push rbx\npush rsi\nsub rsp, 40\nmov rbx, rax\nmov rsi, rdi\ncall t{CALLEE}\nadd rax, rbx\nxor rax, rsi\nmov [0x20000100], rax\nadd rsp, 40\npop rsi\npop rbx" + ZV)
T("abi:call twice", f"push r13\nsub rsp, 32\nmov r13, rcx\ncall t{CALLEE}\nmov rcx, rax\nmov rdx, r13\ncall t{CALLEE}\nadd rax, r13\nadd rsp, 32\npop r13" + ZV)
T("abi:call in loop", f"push rbx\npush rdi\nsub rsp, 40\nmov ebx, 4\nxor edi, edi\n.l: mov rcx, rbx\nmov rdx, rdi\nxor r8d, r8d\nxor r9d, r9d\ncall t{CALLEE}\nadd rdi, rax\ndec ebx\njnz .l\nmov rax, rdi\nadd rsp, 40\npop rdi\npop rbx" + ZV)

SUFFIX = """
push rax
seto al
lahf
and al, {of}
and ah, {low}
mov [0x20001ff1], al
mov [0x20001ff0], ah
pop rax
ret
"""
with open(f"{OUT}/snips.asm", "w") as f:
    f.write("bits 64\norg 0x10000000\n")
    for i, (name, body, low, of) in enumerate(tests):
        f.write(f"; {i}: {name}\nalign 512, db 0xcc\nt{i}:\n{body}\n{SUFFIX.format(low=hex(low), of=hex(of))}\n")
    f.write("align 512, db 0xcc\n")
with open(f"{OUT}/names.txt", "w") as f:
    for name, *_ in tests: f.write(name + "\n")
def run(*a, **k):
    r = subprocess.run(a, capture_output=True, text=True, **k)
    if r.returncode:
        print(r.stdout, r.stderr); sys.exit(1)
    return r
run("nasm", "-f", "bin", f"{OUT}/snips.asm", "-o", f"{OUT}/snips.bin")
data = open(f"{OUT}/snips.bin", "rb").read()[: len(tests) * 512]
open(f"{OUT}/snips.bin", "wb").write(data)

inc, lib = f"{CAP}/include", f"{CAP}/b/libcapstone.a"
run("g++", "-O1", "-std=c++17", "-I", inc, f"{HERE}/lift_tests64.cpp", f"{HERE}/../tools/lift64.cpp", lib, "-o", f"{OUT}/lift_tests")
lr = subprocess.run([f"{OUT}/lift_tests", f"{OUT}/snips.bin", f"{OUT}/tests_gen.inc", f"{OUT}/names.txt"], capture_output=True, text=True)
print(lr.stderr, end="")
run("g++", "-O1", "-std=c++17", "-w", "-no-pie", "-I", OUT, "-I", f"{HERE}/../runtime", f"{HERE}/harness64.cpp", f"{HERE}/native64.S", f"{HERE}/../runtime/sse42.cpp", "-latomic", "-o", f"{OUT}/harness")
h = subprocess.run([f"{OUT}/harness", f"{OUT}/snips.bin"], capture_output=True, text=True)
print(h.stdout[-20000:], h.stderr, end="")
print(f"tests {len(tests)}")
sys.exit(h.returncode or (4 if lr.returncode else 0))
