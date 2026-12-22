// x86-64 -> C lifter. Port of RA3-Native's x86-32 lifter (tools/lift.cpp): same structure (Capstone decode of the
// reachable code, backward flag liveness, one C statement block per instruction, registers in C locals), widened to
// the 16 64-bit registers, RIP-relative addressing, 32-bit writes that zero the upper half, Win64 calls and the
// RVA jump tables of MSVC x64.
#include "lift64.h"

#include <capstone/capstone.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>

namespace lift64
{
namespace
{
csh cs;

enum { CF, PF, AF, ZF, SF, OF };
constexpr unsigned ALL6 = 0x3f;
const char* flagName[] = {"cf", "pf", "af", "zf", "sf", "of"};
const char* regName[] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};

struct Ins
{
	uint64_t va = 0, next = 0;
	unsigned id = 0;
	std::string mn, ops;
	cs_x86 x{};
	uint8_t size = 0;
	bool terminal = false;       // no fallthrough
	std::vector<uint64_t> succ;  // local successors besides fallthrough
	unsigned rd = 0, wr = 0;     // flag read / write masks
	unsigned liveOut = 0;
	unsigned tailNeed = 0;       // flags a tail-call target reads before writing (handed over through CPU)
	bool tableJump = false;      // indirect jump whose cases were recovered
	uint16_t ru = 0, rk = 0;     // general registers read (a partial write counts as a read) / fully written
	uint16_t liveAfter = 0xffff; // calls: general registers read afterwards before being written
	bool rbpFrame = false;       // before this instruction rbp surely holds an address in this function's stack frame
};

constexpr uint16_t ALLR = 0xffff;
constexpr uint16_t RSPB = 1u << 4;
// rax rcx rdx r8 r9 r10 r11
constexpr uint16_t VOLATILE = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11);

std::string fmt(const char* f, ...)
{
	char buf[2048];
	va_list ap;
	va_start(ap, f);
	vsnprintf(buf, sizeof buf, f, ap);
	va_end(ap);
	return buf;
}

std::string hex(uint64_t v) { return fmt("0x%llxull", (unsigned long long)v); }
std::string fn(uint64_t v) { return fmt("f_%llx", (unsigned long long)v); }
std::string lab(uint64_t v) { return fmt("L_%llx", (unsigned long long)v); }

const char* ty(int size) { return size == 1 ? "uint8_t" : size == 2 ? "uint16_t" : size == 4 ? "uint32_t" : "uint64_t"; }
const char* sty(int size) { return size == 1 ? "int8_t" : size == 2 ? "int16_t" : size == 4 ? "int32_t" : "int64_t"; }

struct RegInfo { int idx; int size; bool high; };

bool regInfo(unsigned r, RegInfo& o)
{
	static const unsigned r64[16] = {X86_REG_RAX, X86_REG_RCX, X86_REG_RDX, X86_REG_RBX, X86_REG_RSP, X86_REG_RBP, X86_REG_RSI, X86_REG_RDI,
		X86_REG_R8, X86_REG_R9, X86_REG_R10, X86_REG_R11, X86_REG_R12, X86_REG_R13, X86_REG_R14, X86_REG_R15};
	static const unsigned r32[16] = {X86_REG_EAX, X86_REG_ECX, X86_REG_EDX, X86_REG_EBX, X86_REG_ESP, X86_REG_EBP, X86_REG_ESI, X86_REG_EDI,
		X86_REG_R8D, X86_REG_R9D, X86_REG_R10D, X86_REG_R11D, X86_REG_R12D, X86_REG_R13D, X86_REG_R14D, X86_REG_R15D};
	static const unsigned r16[16] = {X86_REG_AX, X86_REG_CX, X86_REG_DX, X86_REG_BX, X86_REG_SP, X86_REG_BP, X86_REG_SI, X86_REG_DI,
		X86_REG_R8W, X86_REG_R9W, X86_REG_R10W, X86_REG_R11W, X86_REG_R12W, X86_REG_R13W, X86_REG_R14W, X86_REG_R15W};
	static const unsigned r8[16] = {X86_REG_AL, X86_REG_CL, X86_REG_DL, X86_REG_BL, X86_REG_SPL, X86_REG_BPL, X86_REG_SIL, X86_REG_DIL,
		X86_REG_R8B, X86_REG_R9B, X86_REG_R10B, X86_REG_R11B, X86_REG_R12B, X86_REG_R13B, X86_REG_R14B, X86_REG_R15B};
	for (int k = 0; k < 16; k++)
	{
		if (r == r64[k]) { o = {k, 8, false}; return true; }
		if (r == r32[k]) { o = {k, 4, false}; return true; }
		if (r == r16[k]) { o = {k, 2, false}; return true; }
		if (r == r8[k]) { o = {k, 1, false}; return true; }
	}
	switch (r)
	{
	case X86_REG_AH: o = {0, 1, true}; return true;
	case X86_REG_CH: o = {1, 1, true}; return true;
	case X86_REG_DH: o = {2, 1, true}; return true;
	case X86_REG_BH: o = {3, 1, true}; return true;
	}
	return false;
}

// ---- general registers an instruction reads / writes (for the liveness at calls) ------------------
void regAccess(const cs_insn* insn, Ins& in)
{
	cs_regs rr, ww;
	uint8_t nr = 0, nw = 0;
	if (cs_regs_access(cs, insn, rr, &nr, ww, &nw) != CS_ERR_OK) { in.ru = ALLR; in.rk = 0; return; }
	auto addR = [&](unsigned r) { RegInfo ri; if (regInfo(r, ri)) in.ru |= (uint16_t)(1u << ri.idx); };
	auto addW = [&](unsigned r) {
		RegInfo ri;
		if (!regInfo(r, ri)) return;
		if (ri.size >= 4) in.rk |= (uint16_t)(1u << ri.idx);
		else in.ru |= (uint16_t)(1u << ri.idx);   // 8/16-bit writes keep the rest of the register
	};
	for (int i = 0; i < nr; i++) addR(rr[i]);
	for (int i = 0; i < nw; i++) addW(ww[i]);
	const cs_x86& x = insn->detail->x86;
	for (int i = 0; i < x.op_count; i++)
	{
		const cs_x86_op& o = x.operands[i];
		if (o.type == X86_OP_REG) { if ((o.access & CS_AC_READ) || !o.access) addR(o.reg); if (o.access & CS_AC_WRITE) addW(o.reg); }
		else if (o.type == X86_OP_MEM) { addR(o.mem.base); addR(o.mem.index); }
	}
	// conditional writes keep the old value on one path
	bool cmov = x.op_count && insn->mnemonic[0] == 'c' && !strncmp(insn->mnemonic, "cmov", 4);
	if (cmov || insn->id == X86_INS_CMPXCHG || insn->id == X86_INS_BSF || insn->id == X86_INS_BSR || insn->id == X86_INS_CMPXCHG16B) in.ru |= in.rk;
	// implicit operands Capstone may not list
	switch (insn->id)
	{
	case X86_INS_CPUID: in.ru |= 0x3; in.rk |= 0xf; break;
	case X86_INS_RDTSC: in.rk |= 0x5; break;
	case X86_INS_XGETBV: in.ru |= 0x2; in.rk |= 0x5; break;
	case X86_INS_LAHF: case X86_INS_SAHF: in.ru |= 0x1; break;
	case X86_INS_LEAVE: in.ru |= (1u << 5) | RSPB; in.rk |= (1u << 5) | RSPB; break;
	default: break;
	}
	// "xor eax, eax" and friends do not depend on the register
	if ((insn->id == X86_INS_XOR || insn->id == X86_INS_SUB) && x.op_count == 2 && x.operands[0].type == X86_OP_REG && x.operands[1].type == X86_OP_REG &&
		x.operands[0].reg == x.operands[1].reg)
	{
		RegInfo ri;
		if (regInfo(x.operands[0].reg, ri) && ri.size >= 4) in.ru &= (uint16_t)~(1u << ri.idx);
	}
}

// ---- flag read/write tables ----------------------------------------------------------------

unsigned condMask(unsigned id)
{
	switch (id)
	{
	case X86_INS_JE: case X86_INS_JNE: case X86_INS_SETE: case X86_INS_SETNE: case X86_INS_CMOVE: case X86_INS_CMOVNE: return 1u << ZF;
	case X86_INS_JB: case X86_INS_JAE: case X86_INS_SETB: case X86_INS_SETAE: case X86_INS_CMOVB: case X86_INS_CMOVAE: return 1u << CF;
	case X86_INS_JBE: case X86_INS_JA: case X86_INS_SETBE: case X86_INS_SETA: case X86_INS_CMOVBE: case X86_INS_CMOVA: return (1u << CF) | (1u << ZF);
	case X86_INS_JS: case X86_INS_JNS: case X86_INS_SETS: case X86_INS_SETNS: case X86_INS_CMOVS: case X86_INS_CMOVNS: return 1u << SF;
	case X86_INS_JP: case X86_INS_JNP: case X86_INS_SETP: case X86_INS_SETNP: case X86_INS_CMOVP: case X86_INS_CMOVNP: return 1u << PF;
	case X86_INS_JO: case X86_INS_JNO: case X86_INS_SETO: case X86_INS_SETNO: case X86_INS_CMOVO: case X86_INS_CMOVNO: return 1u << OF;
	case X86_INS_JL: case X86_INS_JGE: case X86_INS_SETL: case X86_INS_SETGE: case X86_INS_CMOVL: case X86_INS_CMOVGE: return (1u << SF) | (1u << OF);
	case X86_INS_JLE: case X86_INS_JG: case X86_INS_SETLE: case X86_INS_SETG: case X86_INS_CMOVLE: case X86_INS_CMOVG: return (1u << ZF) | (1u << SF) | (1u << OF);
	}
	return 0;
}

std::string condExpr(unsigned id)
{
	switch (id)
	{
	case X86_INS_JE: case X86_INS_SETE: case X86_INS_CMOVE: return "zf";
	case X86_INS_JNE: case X86_INS_SETNE: case X86_INS_CMOVNE: return "!zf";
	case X86_INS_JB: case X86_INS_SETB: case X86_INS_CMOVB: return "cf";
	case X86_INS_JAE: case X86_INS_SETAE: case X86_INS_CMOVAE: return "!cf";
	case X86_INS_JBE: case X86_INS_SETBE: case X86_INS_CMOVBE: return "(cf|zf)";
	case X86_INS_JA: case X86_INS_SETA: case X86_INS_CMOVA: return "!(cf|zf)";
	case X86_INS_JS: case X86_INS_SETS: case X86_INS_CMOVS: return "sf";
	case X86_INS_JNS: case X86_INS_SETNS: case X86_INS_CMOVNS: return "!sf";
	case X86_INS_JP: case X86_INS_SETP: case X86_INS_CMOVP: return "pf";
	case X86_INS_JNP: case X86_INS_SETNP: case X86_INS_CMOVNP: return "!pf";
	case X86_INS_JO: case X86_INS_SETO: case X86_INS_CMOVO: return "of";
	case X86_INS_JNO: case X86_INS_SETNO: case X86_INS_CMOVNO: return "!of";
	case X86_INS_JL: case X86_INS_SETL: case X86_INS_CMOVL: return "(sf!=of)";
	case X86_INS_JGE: case X86_INS_SETGE: case X86_INS_CMOVGE: return "(sf==of)";
	case X86_INS_JLE: case X86_INS_SETLE: case X86_INS_CMOVLE: return "(zf|(sf!=of))";
	case X86_INS_JG: case X86_INS_SETG: case X86_INS_CMOVG: return "(!zf&&(sf==of))";
	}
	return "";
}

bool isJcc(unsigned id) { return condMask(id) && !condExpr(id).empty() && (id == X86_INS_JE || id == X86_INS_JNE || id == X86_INS_JB || id == X86_INS_JAE ||
	id == X86_INS_JBE || id == X86_INS_JA || id == X86_INS_JS || id == X86_INS_JNS || id == X86_INS_JP || id == X86_INS_JNP || id == X86_INS_JO ||
	id == X86_INS_JNO || id == X86_INS_JL || id == X86_INS_JGE || id == X86_INS_JLE || id == X86_INS_JG); }
bool isLoopy(unsigned id) { return id == X86_INS_LOOP || id == X86_INS_LOOPE || id == X86_INS_LOOPNE || id == X86_INS_JRCXZ || id == X86_INS_JECXZ; }
bool isTrap(unsigned id) { return id == X86_INS_INT3 || id == X86_INS_UD2 || id == X86_INS_HLT || id == X86_INS_INT || id == X86_INS_INT1 || id == X86_INS_INTO; }

// SSE compare predicates have mnemonics of their own (cmpltps, cmpeqss...), some sharing ids with string compares
bool isSseCmp(const std::string& m, int opCount)
{
	size_t n = m.size();
	bool tail = n >= 2 && (m.compare(n - 2, 2, "ps") == 0 || m.compare(n - 2, 2, "ss") == 0 || m.compare(n - 2, 2, "pd") == 0 || m.compare(n - 2, 2, "sd") == 0);
	return m.compare(0, 3, "cmp") == 0 && tail && (n >= 7 || opCount == 3);
}

void flagRW(Ins& i)
{
	i.rd = condMask(i.id);
	i.wr = 0;
	bool variableCount = i.x.op_count >= 2 && i.x.operands[i.x.op_count - 1].type == X86_OP_REG;
	if (isSseCmp(i.mn, i.x.op_count)) return;
	switch (i.id)
	{
	case X86_INS_ADD: case X86_INS_SUB: case X86_INS_CMP: case X86_INS_NEG: case X86_INS_AND: case X86_INS_OR: case X86_INS_XOR:
	case X86_INS_TEST: case X86_INS_XADD: case X86_INS_DIV: case X86_INS_IDIV: case X86_INS_CMPXCHG:
		i.wr = ALL6; break;
	case X86_INS_SAHF: i.wr = ALL6 & ~(1u << OF); break;
	case X86_INS_ADC: case X86_INS_SBB: i.rd = 1u << CF; i.wr = ALL6; break;
	case X86_INS_INC: case X86_INS_DEC: i.wr = ALL6 & ~(1u << CF); break;
	case X86_INS_MUL: case X86_INS_IMUL: i.wr = ALL6; break;
	case X86_INS_SHL: case X86_INS_SAL: case X86_INS_SHR: case X86_INS_SAR: case X86_INS_SHLD: case X86_INS_SHRD:
		if (variableCount) i.rd = ALL6;   // count may be 0: flags untouched
		i.wr = ALL6; break;
	case X86_INS_ROL: case X86_INS_ROR:
		if (variableCount) i.rd = (1u << CF) | (1u << OF);
		i.wr = (1u << CF) | (1u << OF); break;
	case X86_INS_RCL: case X86_INS_RCR: i.rd = 1u << CF; i.wr = (1u << CF) | (1u << OF); break;
	case X86_INS_BT: case X86_INS_BTS: case X86_INS_BTR: case X86_INS_BTC: i.wr = ALL6; break;
	case X86_INS_BSF: case X86_INS_BSR: case X86_INS_POPCNT: case X86_INS_LZCNT: case X86_INS_TZCNT: i.wr = ALL6; break;
	case X86_INS_STC: case X86_INS_CLC: i.wr = 1u << CF; break;
	case X86_INS_CMC: i.rd = 1u << CF; i.wr = 1u << CF; break;
	case X86_INS_LAHF: i.rd = ALL6 & ~(1u << OF); break;
	case X86_INS_PUSHFQ: i.rd = ALL6; break;
	case X86_INS_POPFQ: i.wr = ALL6; break;
	case X86_INS_SCASB: case X86_INS_SCASW: case X86_INS_SCASD: case X86_INS_SCASQ: case X86_INS_CMPSB: case X86_INS_CMPSW: case X86_INS_CMPSD: case X86_INS_CMPSQ:
		i.wr = ALL6; break;
	case X86_INS_COMISS: case X86_INS_UCOMISS: case X86_INS_COMISD: case X86_INS_UCOMISD: case X86_INS_FCOMI: case X86_INS_FCOMPI: case X86_INS_FUCOMI: case X86_INS_FUCOMPI:
		i.wr = ALL6; break;
	case X86_INS_CALL: i.wr = ALL6; break;   // flags are dead across calls
	}
}

// ---- operand text ------------------------------------------------------------------------------

// Functions whose memory is the calling thread's own (the audio thread's Vorbis decoder in Wwise: codebooks, bit
// reader, residue, inverse MDCT; no imports, no locked instructions, data handed over by the stream manager under its
// locks): their accesses are plain, without the x86 ordering (35% of the audio thread's core before).
static bool privateFn = false;
static bool isPrivateFn(uint64_t e)
{
	static const std::set<uint64_t> fns = {
		0x141252850, 0x14124fba0, 0x14124ef40, 0x141252b40, 0x14124ee50, 0x1412517c0, 0x141252cf0, 0x14124f6f0,
		0x1412505c0, 0x1412511f0, 0x1412514e0, 0x14124ee30, 0x14124f690, 0x14124fa00, 0x14124eef0, 0x141252840,
	};
	return fns.count(e) != 0;
}

struct Emit
{
	Ins* in;
	std::string o;
	unsigned live;       // flags live after this instruction
	bool failed = false;

	std::string regRd(const RegInfo& r)
	{
		std::string n = regName[r.idx];
		if (r.size == 8) return n;
		if (r.size == 4) return "(uint32_t)" + n;
		if (r.size == 2) return "(uint16_t)" + n;
		return r.high ? "(uint8_t)(" + n + " >> 8)" : "(uint8_t)" + n;
	}

	// 32-bit writes zero the upper half; 8- and 16-bit writes keep the rest
	std::string regWr(const RegInfo& r, const std::string& v)
	{
		std::string n = regName[r.idx];
		if (r.size == 8) return n + " = (uint64_t)(" + v + ");";
		if (r.size == 4) return n + " = (uint32_t)(" + v + ");";
		if (r.size == 2) return n + " = (" + n + " & ~0xffffull) | (uint16_t)(" + v + ");";
		if (r.high) return n + " = (" + n + " & ~0xff00ull) | ((uint64_t)(uint8_t)(" + v + ") << 8);";
		return n + " = (" + n + " & ~0xffull) | (uint8_t)(" + v + ");";
	}

	std::string ea(const cs_x86_op& op, bool withSeg = true)
	{
		std::string s;
		auto add = [&](const std::string& t) { s += (s.empty() ? "" : " + ") + t; };
		if (op.mem.base == X86_REG_RIP)
		{
			s = hex(in->next + (uint64_t)op.mem.disp);
			if (op.mem.index != X86_REG_INVALID) failed = true;
		}
		else
		{
			// address size: 64-bit registers, or 32-bit ones with the 0x67 prefix (the sum wraps at 4 GB)
			int asz = 0;
			auto reg = [&](x86_reg rg, RegInfo& r) {
				if (!regInfo(rg, r) || (r.size != 8 && r.size != 4) || r.high || (asz && asz != r.size)) { failed = true; return false; }
				asz = r.size;
				return true;
			};
			if (op.mem.base != X86_REG_INVALID)
			{
				RegInfo r;
				if (reg(op.mem.base, r)) add(regName[r.idx]);
			}
			if (op.mem.index != X86_REG_INVALID)
			{
				RegInfo r;
				if (reg(op.mem.index, r)) add(op.mem.scale == 1 ? std::string(regName[r.idx]) : fmt("%s * %d", regName[r.idx], op.mem.scale));
			}
			if (op.mem.disp || s.empty()) add(hex((uint64_t)op.mem.disp));
			if (asz == 4) s = "(uint32_t)(" + s + ")";
		}
		if (withSeg && op.mem.segment == X86_REG_GS) add("c->gsbase");
		else if (withSeg && op.mem.segment == X86_REG_FS) failed = true;   // no fs segment on Win64
		return "(uint64_t)(" + s + ")";
	}

	// stack-local accesses (base rsp, or rbp while it is this function's frame pointer) skip the memory-model barriers
	bool local(const cs_x86_op& op) const
	{
		return op.type == X86_OP_MEM && (privateFn || op.mem.base == X86_REG_RSP || (op.mem.base == X86_REG_RBP && in && in->rbpFrame));
	}

	std::string rd(const cs_x86_op& op, const char* eaVar = nullptr, int forceSize = 0)
	{
		int size = forceSize ? forceSize : op.size;
		switch (op.type)
		{
		case X86_OP_REG: { RegInfo r; if (!regInfo(op.reg, r)) { failed = true; return "0"; } return regRd(r); }
		case X86_OP_IMM: return fmt("((%s)%s)", ty(size), hex((uint64_t)op.imm).c_str());
		case X86_OP_MEM: return fmt("G%s%d(%s)", local(op) ? "L" : "", size * 8, eaVar ? eaVar : ea(op).c_str());
		default: failed = true; return "0";
		}
	}

	std::string wr(const cs_x86_op& op, const std::string& v, const char* eaVar = nullptr)
	{
		switch (op.type)
		{
		case X86_OP_REG: { RegInfo r; if (!regInfo(op.reg, r)) { failed = true; return ""; } return regWr(r, v); }
		case X86_OP_MEM: return fmt("S%s%d(%s, %s);", local(op) ? "L" : "", op.size * 8, eaVar ? eaVar : ea(op).c_str(), v.c_str());
		default: failed = true; return "";
		}
	}

	void line(const std::string& s) { o += "\t" + s + "\n"; }
	void flag(unsigned f, const std::string& expr) { if (live & (1u << f)) line(std::string(flagName[f]) + " = " + expr + ";"); }
	void zsp(const std::string& r, int bits)
	{
		flag(ZF, "(" + r + " == 0)");
		flag(SF, fmt("(%s >> %d) & 1", r.c_str(), bits - 1));
		flag(PF, "par8(" + r + ")");
	}
};

// ---- flags handed over by tail jumps ------------------------------------------------------------
Reader* gReader = nullptr;

bool decodeAt(cs_insn* insn, uint64_t pc)
{
	uint8_t buf[16] = {};
	size_t avail = 0;
	for (; avail < 15 && gReader->read(pc + avail, buf + avail, 1); avail++) {}
	const uint8_t* p = buf;
	size_t left = avail;
	uint64_t a = pc;
	return cs_disasm_iter(cs, &p, &left, &a, insn);
}

unsigned entryFlagNeed(uint64_t t)
{
	static std::map<uint64_t, unsigned> cache;
	if (auto it = cache.find(t); it != cache.end()) return it->second;
	unsigned need = 0;
	if (gReader)
	{
		std::set<std::pair<uint64_t, unsigned>> seen;
		std::vector<std::pair<uint64_t, unsigned>> work{{t, 0u}};
		cs_insn* insn = cs_malloc(cs);
		int budget = 400;
		while (!work.empty() && budget > 0)
		{
			auto [pc, written] = work.back();
			work.pop_back();
			for (int n = 0; n < 48 && budget > 0 && gReader->isCode(pc) && seen.insert({pc, written}).second; n++, budget--)
			{
				if (!decodeAt(insn, pc)) break;
				Ins in;
				in.id = insn->id; in.mn = insn->mnemonic; in.x = insn->detail->x86; in.next = pc + insn->size;
				flagRW(in);
				need |= in.rd & ~written;
				written |= in.wr;
				if (in.id == X86_INS_CALL || in.id == X86_INS_RET || isTrap(in.id)) break;
				if ((isJcc(in.id) || isLoopy(in.id)) && in.x.op_count == 1 && in.x.operands[0].type == X86_OP_IMM) work.push_back({(uint64_t)in.x.operands[0].imm, written});
				if (in.id == X86_INS_JMP)
				{
					if (in.x.op_count == 1 && in.x.operands[0].type == X86_OP_IMM) { pc = (uint64_t)in.x.operands[0].imm; continue; }
					break;
				}
				pc = in.next;
			}
		}
		cs_free(insn, 1);
	}
	cache[t] = need;
	return need;
}

// ---- code generation of a single instruction -------------------------------------------------

struct Gen
{
	const std::set<uint64_t>* funcs;
	uint64_t entry;
	std::map<uint64_t, Ins>* code;
	std::vector<std::string> unsup;
	bool abi = true;
	uint16_t xused = 0;   // xmm registers the function touches: kept in C locals x0..x15

	// the hand-over at calls: SAVE all / LOAD all, or under the ABI the volatile registers and rsp out and back only
	// the volatile registers read after the call
	std::string saveCall() const { return abi ? "SAVEV();" : "SAVE();"; }
	std::string loadCall(const Ins& in) const
	{
		if (!abi) return "LOAD();";
		std::string o = "rsp = c->r[4];";
		for (int k = 0; k < 16; k++) if ((VOLATILE & in.liveAfter) >> k & 1) o += fmt(" %s = c->r[%d];", regName[k], k);
		return o + " XLV;";
	}

	bool isLocal(uint64_t t) { return code->count(t) && !(t != entry && funcs && funcs->count(t)); }

	std::string jumpTo(uint64_t t)
	{
		if (isLocal(t)) return "goto " + lab(t) + ";";
		if (funcs && !funcs->count(t)) return fmt("{ SAVE(); call_target(c, %s); return; }", hex(t).c_str());
		if (entryFlagNeed(t)) return "{ SAVE(); SAVEFL(); " + fn(t) + "(c); return; }";
		return "{ SAVE(); " + fn(t) + "(c); return; }";
	}

	void gen(Ins& in, std::string& out)
	{
		Emit e{&in, "", in.liveOut};
		auto& x = in.x;
		auto op = [&](int i) -> cs_x86_op& { return x.operands[i]; };
		unsigned id = in.id;
		if (isSseCmp(in.mn, x.op_count)) id = X86_INS_CMPPS;
		int sz = x.op_count ? op(0).size : 8;
		bool ok = true;
		bool lk = x.prefix[0] == X86_PREFIX_LOCK;
		auto memOp = [&](int i) { return op(i).type == X86_OP_MEM; };
		auto eaLine = [&](int i) { if (memOp(i)) e.line("uint64_t ea = " + e.ea(op(i)) + ";"); };
		auto one = [&](int bits) { return fmt("((%s)1 << %d)", ty(bits / 8), bits - 1); };

		auto alu = [&](const std::string& k) {
			bool mem = memOp(0);
			std::string t = ty(sz);
			int bits = sz * 8;
			eaLine(0);
			bool atom = lk && mem && (k == "add" || k == "sub" || k == "and" || k == "or" || k == "xor");
			if (atom)
				e.line("{ " + t + " b = " + e.rd(op(1), nullptr, sz) + "; " + t + " a = __atomic_fetch_" + k + "((" + t + "*)guest::host(ea), b, __ATOMIC_SEQ_CST);");
			else
				e.line("{ " + t + " a = " + e.rd(op(0), mem ? "ea" : nullptr) + ", b = " + e.rd(op(1), nullptr, sz) + ";");
			if (k == "add" || k == "adc")
			{
				e.line(t + " r = (" + t + ")(a + b" + (k == "adc" ? " + cf" : "") + ");");
				e.flag(CF, k == "adc" ? "cf ? (r <= a) : (r < a)" : "r < a");
				e.flag(OF, fmt("((a ^ r) & (b ^ r)) >> %d", bits - 1));
				e.flag(AF, "((a ^ b ^ r) >> 4) & 1");
				e.zsp("r", bits);
				if (!atom) e.line(e.wr(op(0), "r", mem ? "ea" : nullptr));
			}
			else if (k == "sub" || k == "sbb" || k == "cmp")
			{
				e.line(t + " r = (" + t + ")(a - b" + (k == "sbb" ? " - cf" : "") + ");");
				e.flag(CF, k == "sbb" ? "cf ? (a <= b) : (a < b)" : "a < b");
				e.flag(OF, fmt("((a ^ b) & (a ^ r)) >> %d", bits - 1));
				e.flag(AF, "((a ^ b ^ r) >> 4) & 1");
				e.zsp("r", bits);
				if (k != "cmp" && !atom) e.line(e.wr(op(0), "r", mem ? "ea" : nullptr));
			}
			else
			{
				const char* o = k == "and" || k == "test" ? "&" : k == "or" ? "|" : "^";
				e.line(t + " r = (" + t + ")(a " + o + " b);");
				e.flag(CF, "0"); e.flag(OF, "0"); e.flag(AF, "0");
				e.zsp("r", bits);
				// "xor eax, eax" and friends: the write still has to happen (zero extension included)
				if (k != "test" && !atom) e.line(e.wr(op(0), "r", mem ? "ea" : nullptr));
			}
			e.line("}");
		};

		auto shift = [&]() {
			bool mem = memOp(0);
			std::string t = ty(sz);
			int bits = sz * 8;
			eaLine(0);
			std::string cnt = x.op_count == 1 ? "1" : e.rd(op(1), nullptr, 1);
			e.line("{ " + t + " a = " + e.rd(op(0), mem ? "ea" : nullptr) + "; unsigned n = (" + cnt + ") & " + (bits == 64 ? "63" : "31") + "; if (n) {");
			e.line(t + " r;");
			switch (id)
			{
			case X86_INS_SHL:
				e.line("r = (" + t + ")(n >= " + std::to_string(bits) + " ? 0 : (a << n));");
				e.flag(CF, fmt("n > %d ? 0 : (a >> (%d - n)) & 1", bits, bits));
				e.flag(OF, fmt("((r >> %d) & 1) ^ (n > %d ? 0 : (a >> (%d - n)) & 1)", bits - 1, bits, bits));
				break;
			case X86_INS_SHR:
				e.line("r = (" + t + ")(n >= " + std::to_string(bits) + " ? 0 : (a >> n));");
				e.flag(CF, fmt("n > %d ? 0 : (a >> (n - 1)) & 1", bits));
				e.flag(OF, fmt("(a >> %d) & 1", bits - 1));
				break;
			default:   // SAR
				e.line(std::string("r = (") + t + ")((" + sty(sz) + ")a >> (n >= " + std::to_string(bits) + " ? " + std::to_string(bits - 1) + " : n));");
				e.flag(CF, fmt("((%s)a >> (n > %d ? %d : n - 1)) & 1", sty(sz), bits, bits - 1));
				e.flag(OF, "0");
				break;
			}
			e.flag(AF, "0");
			e.zsp("r", bits);
			e.line(e.wr(op(0), "r", mem ? "ea" : nullptr));
			// a 32-bit register shifted by 0 still has its upper half cleared
			e.line(sz == 4 && op(0).type == X86_OP_REG ? "} else { " + e.wr(op(0), "a") + " } }" : "} }");
		};

		auto rotate = [&]() {
			bool mem = memOp(0);
			std::string t = ty(sz);
			int bits = sz * 8;
			eaLine(0);
			std::string cnt = x.op_count == 1 ? "1" : e.rd(op(1), nullptr, 1);
			e.line("{ " + t + " a = " + e.rd(op(0), mem ? "ea" : nullptr) + "; unsigned n = (" + cnt + ") & " + (bits == 64 ? "63" : "31") + "; if (n) { unsigned m = n % " + std::to_string(bits) + ";");
			if (id == X86_INS_ROL)
			{
				e.line(t + " r = (" + t + ")(m ? (a << m) | (a >> (" + std::to_string(bits) + " - m)) : a);");
				e.flag(CF, "r & 1");
				e.flag(OF, fmt("((r >> %d) & 1) ^ (r & 1)", bits - 1));
			}
			else
			{
				e.line(t + " r = (" + t + ")(m ? (a >> m) | (a << (" + std::to_string(bits) + " - m)) : a);");
				e.flag(CF, fmt("(r >> %d) & 1", bits - 1));
				e.flag(OF, fmt("((r >> %d) ^ (r >> %d)) & 1", bits - 1, bits - 2));
			}
			e.line(e.wr(op(0), "r", mem ? "ea" : nullptr));
			e.line(sz == 4 && op(0).type == X86_OP_REG ? "} else { " + e.wr(op(0), "a") + " } }" : "} }");
		};

		auto isX = [&](const cs_x86_op& o) { return o.type == X86_OP_REG && o.reg >= X86_REG_XMM0 && o.reg <= X86_REG_XMM15; };
		auto isMM = [&](const cs_x86_op& o) { return o.type == X86_OP_REG && o.reg >= X86_REG_MM0 && o.reg <= X86_REG_MM7; };
		auto xi = [&](const cs_x86_op& o) { return (int)(o.reg - X86_REG_XMM0); };
		auto X = [&](const cs_x86_op& o) { xused |= (uint16_t)(1u << xi(o)); return fmt("x%d", xi(o)); };
		auto src128 = [&](const cs_x86_op& o) { return isX(o) ? X(o) : "ld128(" + e.ea(o) + ")"; };
		auto srcF = [&](const cs_x86_op& o) { return isX(o) ? X(o) + ".f[0]" : "ldf32(" + e.ea(o) + ")"; };
		auto srcD = [&](const cs_x86_op& o) { return isX(o) ? X(o) + ".d[0]" : "ldf64(" + e.ea(o) + ")"; };
		auto src64 = [&](const cs_x86_op& o) { return isX(o) ? X(o) + ".q[0]" : "guest::load<uint64_t>(" + e.ea(o) + ")"; };
		auto isST = [&](const cs_x86_op& o) { return o.type == X86_OP_REG && o.reg >= X86_REG_ST0 && o.reg <= X86_REG_ST7; };
		auto sti = [&](const cs_x86_op& o) { return (int)(o.reg - X86_REG_ST0); };

		bool anyMM = false;
		for (int k = 0; k < x.op_count; k++) if (isMM(op(k))) anyMM = true;

		// ---- SSE2 integer forms with xmm operands: lane-wise ops run the 64-bit helper on each half
		bool handled = false;
		if (!anyMM && x.op_count == 2 && isX(op(0)) && (isX(op(1)) || memOp(1) || op(1).type == X86_OP_IMM))
		{
			const char* lane = nullptr; const char* full = nullptr; bool shiftByte = false;
			switch (id)
			{
#define XLANE(ID, F) case X86_INS_##ID: lane = #F; break;
#define XFULL(ID, F) case X86_INS_##ID: full = #F; break;
			XLANE(PADDB, mm_paddb) XLANE(PADDW, mm_paddw) XLANE(PADDD, mm_paddd) XLANE(PADDQ, mm_paddq) XLANE(PSUBB, mm_psubb) XLANE(PSUBW, mm_psubw)
			XLANE(PSUBD, mm_psubd) XLANE(PSUBQ, mm_psubq)
			XLANE(PADDSB, mm_paddsb) XLANE(PADDSW, mm_paddsw) XLANE(PSUBSB, mm_psubsb) XLANE(PSUBSW, mm_psubsw)
			XLANE(PADDUSB, mm_paddusb) XLANE(PADDUSW, mm_paddusw) XLANE(PSUBUSB, mm_psubusb) XLANE(PSUBUSW, mm_psubusw)
			XLANE(PMULLW, mm_pmullw) XLANE(PMULHW, mm_pmulhw) XLANE(PMULHUW, mm_pmulhuw) XLANE(PMADDWD, mm_pmaddwd) XLANE(PMULUDQ, mm_pmuludq)
			XLANE(PCMPEQB, mm_pcmpeqb) XLANE(PCMPEQW, mm_pcmpeqw) XLANE(PCMPEQD, mm_pcmpeqd)
			XLANE(PCMPGTB, mm_pcmpgtb) XLANE(PCMPGTW, mm_pcmpgtw) XLANE(PCMPGTD, mm_pcmpgtd)
			XLANE(PSLLW, mm_psllw) XLANE(PSLLD, mm_pslld) XLANE(PSLLQ, mm_psllq) XLANE(PSRLW, mm_psrlw) XLANE(PSRLD, mm_psrld) XLANE(PSRLQ, mm_psrlq)
			XLANE(PSRAW, mm_psraw) XLANE(PSRAD, mm_psrad)
			XLANE(PMAXSW, mm_pmaxsw) XLANE(PMINSW, mm_pminsw) XLANE(PMAXUB, mm_pmaxub) XLANE(PMINUB, mm_pminub) XLANE(PAVGB, mm_pavgb) XLANE(PAVGW, mm_pavgw) XLANE(PSADBW, mm_psadbw)
			XFULL(PUNPCKLBW, xmm_punpcklbw) XFULL(PUNPCKHBW, xmm_punpckhbw) XFULL(PUNPCKLWD, xmm_punpcklwd) XFULL(PUNPCKHWD, xmm_punpckhwd)
			XFULL(PUNPCKLDQ, xmm_punpckldq) XFULL(PUNPCKHDQ, xmm_punpckhdq) XFULL(PUNPCKLQDQ, xmm_punpcklqdq) XFULL(PUNPCKHQDQ, xmm_punpckhqdq)
			XFULL(PACKSSWB, xmm_packsswb) XFULL(PACKUSWB, xmm_packuswb) XFULL(PACKSSDW, xmm_packssdw)
#undef XLANE
#undef XFULL
			case X86_INS_PSLLDQ: full = "xmm_pslldq"; shiftByte = true; break;
			case X86_INS_PSRLDQ: full = "xmm_psrldq"; shiftByte = true; break;
			default: break;
			}
			bool sh = lane && (id == X86_INS_PSLLW || id == X86_INS_PSLLD || id == X86_INS_PSLLQ || id == X86_INS_PSRLW || id == X86_INS_PSRLD || id == X86_INS_PSRLQ || id == X86_INS_PSRAW || id == X86_INS_PSRAD);
			std::string d = X(op(0));
			const char* vec = nullptr;   // a plain vector expression of a (dest) and b (source)
			switch (id)
			{
			case X86_INS_PADDB: vec = "a.vb + b.vb"; break; case X86_INS_PADDW: vec = "a.vw + b.vw"; break;
			case X86_INS_PADDD: vec = "a.vu + b.vu"; break; case X86_INS_PADDQ: vec = "a.vq + b.vq"; break;
			case X86_INS_PSUBB: vec = "a.vb - b.vb"; break; case X86_INS_PSUBW: vec = "a.vw - b.vw"; break;
			case X86_INS_PSUBD: vec = "a.vu - b.vu"; break; case X86_INS_PSUBQ: vec = "a.vq - b.vq"; break;
			case X86_INS_PMULLW: vec = "a.vw * b.vw"; break;
			case X86_INS_PCMPEQB: vec = "(v16u)(a.vb == b.vb)"; break; case X86_INS_PCMPEQW: vec = "(v8u)(a.vw == b.vw)"; break;
			case X86_INS_PCMPEQD: vec = "(v4u)(a.vu == b.vu)"; break;
			case X86_INS_PCMPGTB: vec = "(v16u)(a.vsb > b.vsb)"; break; case X86_INS_PCMPGTW: vec = "(v8u)(a.vsw > b.vsw)"; break;
			case X86_INS_PCMPGTD: vec = "(v4u)(a.vi > b.vi)"; break;
			default: break;
			}
			if (vec && op(1).type != X86_OP_IMM)
			{
				e.line("{ X128 a = " + d + ", b = " + src128(op(1)) + ", r; r.vq = (v2u)(" + vec + "); " + d + " = r; }");
				handled = true;
			}
			else if (lane && sh && op(1).type == X86_OP_IMM && (id == X86_INS_PSLLD || id == X86_INS_PSRLD || id == X86_INS_PSRAD || id == X86_INS_PSLLQ || id == X86_INS_PSRLQ ||
				id == X86_INS_PSLLW || id == X86_INS_PSRLW || id == X86_INS_PSRAW))
			{
				unsigned n = (unsigned)op(1).imm & 0xffu;
				bool w16 = id == X86_INS_PSLLW || id == X86_INS_PSRLW || id == X86_INS_PSRAW, q64 = id == X86_INS_PSLLQ || id == X86_INS_PSRLQ;
				unsigned bits = w16 ? 16 : q64 ? 64 : 32;
				bool sra = id == X86_INS_PSRAD || id == X86_INS_PSRAW, left = id == X86_INS_PSLLD || id == X86_INS_PSLLQ || id == X86_INS_PSLLW;
				const char* v = w16 ? (sra ? "vsw" : "vw") : q64 ? "vq" : (sra ? "vi" : "vu");
				if (n >= bits && !sra) e.line(d + ".vq = (v2u){0, 0};");
				else e.line(fmt("%s.%s = %s.%s %s %u;", d.c_str(), v, d.c_str(), v, left ? "<<" : ">>", n >= bits ? bits - 1 : n));
				handled = true;
			}
			else if (lane)
			{
				if (sh && op(1).type == X86_OP_IMM) e.line(fmt("{ uint64_t n = %uu; %s.q[0] = %s(%s.q[0], n); %s.q[1] = %s(%s.q[1], n); }", (unsigned)op(1).imm & 0xffu, d.c_str(), lane, d.c_str(), d.c_str(), lane, d.c_str()));
				else if (sh) e.line("{ uint64_t n = " + src128(op(1)) + ".q[0]; " + d + ".q[0] = " + lane + "(" + d + ".q[0], n); " + d + ".q[1] = " + lane + "(" + d + ".q[1], n); }");
				else e.line("{ X128 b = " + src128(op(1)) + "; " + d + ".q[0] = " + lane + "(" + d + ".q[0], b.q[0]); " + d + ".q[1] = " + lane + "(" + d + ".q[1], b.q[1]); }");
				handled = true;
			}
			else if (full && shiftByte && op(1).type == X86_OP_IMM) { e.line(d + " = " + full + "(" + d + fmt(", %uu);", (unsigned)op(1).imm & 0xffu)); handled = true; }
			else if (full && !shiftByte) { e.line("{ X128 b = " + src128(op(1)) + "; " + d + " = " + full + "(" + d + ", b); }"); handled = true; }
		}
		if (!handled && anyMM) { ok = false; handled = true; }   // MMX registers: not used by this game

		if (!handled) switch (id)
		{
		case X86_INS_PAUSE: case X86_INS_LFENCE:
			// a spin-wait loop: what it waits for is read after it (the fast build's relaxed loads need the order back)
			e.line("#ifdef W3_TSO_RELAXED_LOADS\n\t__atomic_thread_fence(__ATOMIC_ACQUIRE);\n#endif");
			break;
		case X86_INS_NOP: case X86_INS_FNOP: case X86_INS_PREFETCHT0: case X86_INS_PREFETCHT1: case X86_INS_PREFETCHT2:
		case X86_INS_PREFETCHNTA: case X86_INS_PREFETCHW: case X86_INS_PREFETCH: case X86_INS_SFENCE: case X86_INS_WAIT: case X86_INS_FNCLEX:
		case X86_INS_VZEROUPPER: case X86_INS_EMMS:
			break;
		case X86_INS_MFENCE: e.line("__atomic_thread_fence(__ATOMIC_SEQ_CST);"); break;

		case X86_INS_MOV: case X86_INS_MOVABS: case X86_INS_MOVNTI:
			e.line(e.wr(op(0), e.rd(op(1), nullptr, sz)));
			break;
		case X86_INS_MOVZX:
			e.line(e.wr(op(0), "(uint64_t)" + e.rd(op(1))));
			break;
		case X86_INS_MOVSX: case X86_INS_MOVSXD:
			e.line(e.wr(op(0), fmt("(%s)(%s)%s", ty(sz), sty(op(1).size), e.rd(op(1)).c_str())));
			break;
		case X86_INS_LEA:
			e.line(e.wr(op(0), e.ea(op(1), false)));
			break;
		case X86_INS_XCHG:
			if (memOp(0) || memOp(1))
			{
				int mi = memOp(0) ? 0 : 1;
				e.line("{ uint64_t ea = " + e.ea(op(mi)) + ";");
				e.line(std::string(ty(sz)) + " t = __atomic_exchange_n((" + ty(sz) + "*)guest::host(ea), " + e.rd(op(1 - mi)) + ", __ATOMIC_SEQ_CST);");   // xchg with memory is always locked
				e.line(e.wr(op(1 - mi), "t"));
				e.line("}");
			}
			else
			{
				e.line("{ " + std::string(ty(sz)) + " t = " + e.rd(op(0)) + ", u = " + e.rd(op(1)) + ";");
				e.line(e.wr(op(0), "u"));
				e.line(e.wr(op(1), "t"));
				e.line("}");
			}
			break;
		case X86_INS_XADD:
		{
			std::string t = ty(sz);
			int bits = sz * 8;
			if (memOp(0))
				e.line("{ uint64_t ea = " + e.ea(op(0)) + "; " + t + " b = " + e.rd(op(1)) + "; " + t + " a = " + (lk ? "__atomic_fetch_add((" + t + "*)guest::host(ea), b, __ATOMIC_SEQ_CST);" : e.rd(op(0), "ea") + "; " + e.wr(op(0), "a + b", "ea")) + " " + t + " r = (" + t + ")(a + b);");
			else
				e.line("{ " + t + " a = " + e.rd(op(0)) + ", b = " + e.rd(op(1)) + "; " + t + " r = (" + t + ")(a + b); " + e.wr(op(0), "r"));
			e.flag(CF, "r < a");
			e.flag(OF, fmt("((a ^ r) & (b ^ r)) >> %d", bits - 1));
			e.flag(AF, "((a ^ b ^ r) >> 4) & 1");
			e.zsp("r", bits);
			e.line(e.wr(op(1), "a"));
			e.line("}");
			break;
		}
		case X86_INS_CMPXCHG:
		{
			if (!memOp(0)) { ok = false; break; }
			std::string t = ty(sz);
			int bits = sz * 8;
			std::string acc = sz == 8 ? "rax" : fmt("(%s)rax", t.c_str());
			e.line("{ uint64_t ea = " + e.ea(op(0)) + "; " + t + " a = " + acc + ", exp = a, nv = " + e.rd(op(1)) + ";");
			e.line("bool hit = __atomic_compare_exchange_n((" + t + "*)guest::host(ea), &exp, nv, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);");
			e.line(t + " b = exp, r = (" + t + ")(a - b);");   // on a hit exp == a
			e.flag(CF, "a < b");
			e.flag(OF, fmt("((a ^ b) & (a ^ r)) >> %d", bits - 1));
			e.flag(AF, "((a ^ b ^ r) >> 4) & 1");
			e.zsp("r", bits);
			RegInfo ra{0, sz, false};
			e.line("if (!hit) " + e.regWr(ra, "exp"));
			e.line("}");
			break;
		}
		case X86_INS_CMPXCHG16B:
		{
			e.line("{ uint64_t ea = " + e.ea(op(0)) + "; unsigned __int128 exp = ((unsigned __int128)rdx << 64) | rax, nv = ((unsigned __int128)rcx << 64) | rbx;");
			e.line("bool hit = __atomic_compare_exchange_n((unsigned __int128*)guest::host(ea), &exp, nv, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);");
			e.flag(ZF, "hit");
			e.line("if (!hit) { rax = (uint64_t)exp; rdx = (uint64_t)(exp >> 64); } }");
			break;
		}

		case X86_INS_PUSH:
			if (sz == 2) { ok = false; break; }
			e.line("{ uint64_t v = " + e.rd(op(0), nullptr, 8) + "; rsp -= 8; SL64(rsp, v); }");
			break;
		case X86_INS_POP:
			if (sz == 2) { ok = false; break; }
			if (op(0).type == X86_OP_REG && op(0).reg == X86_REG_RSP) { e.line("rsp = GL64(rsp);"); break; }
			e.line("{ uint64_t v = GL64(rsp); rsp += 8; " + e.wr(op(0), "v") + " }");
			break;
		case X86_INS_LEAVE: e.line("rsp = rbp; rbp = GL64(rsp); rsp += 8;"); break;
		case X86_INS_PUSHFQ:
			e.line("rsp -= 8; SL64(rsp, (uint64_t)(cf | pf << 2 | af << 4 | zf << 6 | sf << 7 | df << 10 | of << 11) | 0x202u);");
			break;
		case X86_INS_POPFQ:
			e.line("{ uint64_t fl = GL64(rsp); rsp += 8; df = (fl >> 10) & 1;");
			e.flag(CF, "fl & 1"); e.flag(PF, "(fl >> 2) & 1"); e.flag(AF, "(fl >> 4) & 1");
			e.flag(ZF, "(fl >> 6) & 1"); e.flag(SF, "(fl >> 7) & 1"); e.flag(OF, "(fl >> 11) & 1");
			e.line("}");
			break;

		case X86_INS_ADD: alu("add"); break;
		case X86_INS_ADC: alu("adc"); break;
		case X86_INS_SUB: alu("sub"); break;
		case X86_INS_SBB: alu("sbb"); break;
		case X86_INS_CMP: alu("cmp"); break;
		case X86_INS_AND: alu("and"); break;
		case X86_INS_OR: alu("or"); break;
		case X86_INS_XOR: alu("xor"); break;
		case X86_INS_TEST: alu("test"); break;

		case X86_INS_INC: case X86_INS_DEC:
		{
			bool mem = memOp(0);
			std::string t = ty(sz);
			int bits = sz * 8;
			bool inc = id == X86_INS_INC;
			eaLine(0);
			bool atom = lk && mem;
			if (atom) e.line("{ " + t + " a = __atomic_fetch_" + (inc ? "add" : "sub") + "((" + t + "*)guest::host(ea), 1, __ATOMIC_SEQ_CST); " + t + " r = (" + t + ")(a " + (inc ? "+" : "-") + " 1);");
			else e.line("{ " + t + " a = " + e.rd(op(0), mem ? "ea" : nullptr) + "; " + t + " r = (" + t + ")(a " + (inc ? "+" : "-") + " 1);");
			e.flag(OF, (inc ? "r == " : "a == ") + one(bits));
			e.flag(AF, "((a ^ 1 ^ r) >> 4) & 1");
			e.zsp("r", bits);
			if (!atom) e.line(e.wr(op(0), "r", mem ? "ea" : nullptr));
			e.line("}");
			break;
		}
		case X86_INS_NEG:
		{
			bool mem = memOp(0);
			std::string t = ty(sz);
			eaLine(0);
			e.line("{ " + t + " a = " + e.rd(op(0), mem ? "ea" : nullptr) + "; " + t + " r = (" + t + ")(0 - a);");
			e.flag(CF, "a != 0");
			e.flag(OF, "a == " + one(sz * 8));
			e.flag(AF, "((a ^ r) >> 4) & 1");
			e.zsp("r", sz * 8);
			e.line(e.wr(op(0), "r", mem ? "ea" : nullptr));
			e.line("}");
			break;
		}
		case X86_INS_NOT:
		{
			bool mem = memOp(0);
			eaLine(0);
			e.line(e.wr(op(0), "~" + e.rd(op(0), mem ? "ea" : nullptr), mem ? "ea" : nullptr));
			break;
		}
		case X86_INS_SHL: case X86_INS_SHR: case X86_INS_SAR: shift(); break;
		case X86_INS_SAL: id = X86_INS_SHL; shift(); break;
		case X86_INS_ROL: case X86_INS_ROR: rotate(); break;
		case X86_INS_SHLD: case X86_INS_SHRD:
		{
			if (op(0).type != X86_OP_REG || (sz != 4 && sz != 8)) { ok = false; break; }
			bool l = id == X86_INS_SHLD;
			int bits = sz * 8;
			std::string t = ty(sz);
			e.line("{ " + t + " a = " + e.rd(op(0)) + ", b = " + e.rd(op(1)) + "; unsigned n = (" + e.rd(op(2), nullptr, 1) + ") & " + (bits == 64 ? "63" : "31") + "; if (n) {");
			e.line(t + (l ? fmt(" r = (a << n) | (b >> (%d - n));", bits) : fmt(" r = (a >> n) | (b << (%d - n));", bits)));
			e.flag(CF, l ? fmt("(a >> (%d - n)) & 1", bits) : "(a >> (n - 1)) & 1");
			e.flag(OF, fmt("((r ^ a) >> %d) & 1", bits - 1));
			e.flag(AF, "0");
			e.zsp("r", bits);
			e.line(e.wr(op(0), "r"));
			e.line(sz == 4 ? "} else { " + e.wr(op(0), "a") + " } }" : "} }");
			break;
		}

		case X86_INS_BSWAP:
			if (sz == 8) e.line(e.wr(op(0), "__builtin_bswap64(" + e.rd(op(0)) + ")"));
			else e.line(e.wr(op(0), "__builtin_bswap32(" + e.rd(op(0)) + ")"));
			break;
		case X86_INS_CDQE: e.line("rax = (uint64_t)(int64_t)(int32_t)rax;"); break;
		case X86_INS_CQO: e.line("rdx = (uint64_t)((int64_t)rax >> 63);"); break;
		case X86_INS_CDQ: e.line("rdx = (uint32_t)((int32_t)rax >> 31);"); break;
		case X86_INS_CWDE: e.line("rax = (uint32_t)(int32_t)(int16_t)rax;"); break;
		case X86_INS_CBW: e.line("rax = (rax & ~0xffffull) | (uint16_t)(int16_t)(int8_t)rax;"); break;
		case X86_INS_CWD: e.line("rdx = (rdx & ~0xffffull) | (uint16_t)((int16_t)rax >> 15);"); break;

		case X86_INS_MUL: case X86_INS_IMUL:
		{
			bool sg = id == X86_INS_IMUL;
			if (x.op_count == 1)
			{
				if (sz == 8)
				{
					e.line(std::string("{ ") + (sg ? "__int128 p = (__int128)(int64_t)rax * (int64_t)" : "unsigned __int128 p = (unsigned __int128)rax * (uint64_t)") + e.rd(op(0)) + ";");
					e.line("rax = (uint64_t)p; rdx = (uint64_t)((unsigned __int128)p >> 64);");
					e.flag(CF, sg ? "p != (__int128)(int64_t)p" : "rdx != 0"); e.flag(OF, sg ? "p != (__int128)(int64_t)p" : "rdx != 0");
					e.line("}");
				}
				else if (sz == 4)
				{
					e.line(std::string("{ ") + (sg ? "int64_t p = (int64_t)(int32_t)rax * (int32_t)" : "uint64_t p = (uint64_t)(uint32_t)rax * (uint32_t)") + e.rd(op(0)) + ";");
					e.line("rax = (uint32_t)p; rdx = (uint32_t)((uint64_t)p >> 32);");
					e.flag(CF, sg ? "p != (int64_t)(int32_t)p" : "rdx != 0"); e.flag(OF, sg ? "p != (int64_t)(int32_t)p" : "rdx != 0");
					e.line("}");
				}
				else if (sz == 1)
				{
					e.line(std::string("{ ") + (sg ? "int32_t p = (int8_t)rax * (int8_t)" : "uint32_t p = (uint8_t)rax * (uint8_t)") + e.rd(op(0)) + ";");
					e.line("rax = (rax & ~0xffffull) | (uint16_t)p;");
					e.flag(CF, sg ? "p != (int8_t)p" : "(p >> 8) != 0"); e.flag(OF, sg ? "p != (int8_t)p" : "(p >> 8) != 0");
					e.line("}");
				}
				else
				{
					e.line(std::string("{ ") + (sg ? "int32_t p = (int16_t)rax * (int16_t)" : "uint32_t p = (uint16_t)rax * (uint16_t)") + e.rd(op(0)) + ";");
					e.line("rax = (rax & ~0xffffull) | (uint16_t)p; rdx = (rdx & ~0xffffull) | (uint16_t)((uint32_t)p >> 16);");
					e.flag(CF, sg ? "p != (int16_t)p" : "(p >> 16) != 0"); e.flag(OF, sg ? "p != (int16_t)p" : "(p >> 16) != 0");
					e.line("}");
				}
			}
			else
			{
				// imul r, r/m   or   imul r, r/m, imm
				std::string a = x.op_count == 2 ? e.rd(op(0)) : e.rd(op(1));
				std::string b = x.op_count == 2 ? e.rd(op(1)) : e.rd(op(2), nullptr, sz);
				const char* wide = sz == 8 ? "__int128" : "int64_t";
				e.line(fmt("{ %s p = (%s)(%s)%s * (%s)%s;", wide, wide, sty(sz), a.c_str(), sty(sz), b.c_str()));
				e.flag(CF, fmt("p != (%s)(%s)p", wide, sty(sz))); e.flag(OF, fmt("p != (%s)(%s)p", wide, sty(sz)));
				e.line(e.wr(op(0), fmt("(%s)p", ty(sz))));
				e.line("}");
			}
			break;
		}
		case X86_INS_DIV: case X86_INS_IDIV:
		{
			bool sg = id == X86_INS_IDIV;
			std::string dz = "unsupported(c, " + hex(in.va) + ", \"divide by zero\");";
			if (sz == 8)
			{
				e.line("{ " + std::string(sg ? "int64_t" : "uint64_t") + " d = " + e.rd(op(0)) + "; if (!d) " + dz);
				if (sg) e.line("__int128 n = (__int128)(((unsigned __int128)rdx << 64) | rax); rax = (uint64_t)(int64_t)(n / d); rdx = (uint64_t)(int64_t)(n % d); }");
				else e.line("unsigned __int128 n = ((unsigned __int128)rdx << 64) | rax; rax = (uint64_t)(n / d); rdx = (uint64_t)(n % d); }");
			}
			else if (sz == 4)
			{
				e.line("{ " + std::string(sg ? "int32_t" : "uint32_t") + " d = " + e.rd(op(0)) + "; if (!d) " + dz);
				if (sg) e.line("int64_t n = (int64_t)(((uint64_t)(uint32_t)rdx << 32) | (uint32_t)rax); rax = (uint32_t)(int32_t)(n / d); rdx = (uint32_t)(int32_t)(n % d); }");
				else e.line("uint64_t n = ((uint64_t)(uint32_t)rdx << 32) | (uint32_t)rax; rax = (uint32_t)(n / d); rdx = (uint32_t)(n % d); }");
			}
			else if (sz == 1)
			{
				e.line("{ " + std::string(sg ? "int32_t" : "uint32_t") + " d = " + (sg ? "(int8_t)" : "(uint8_t)") + e.rd(op(0)) + "; if (!d) " + dz);
				e.line(std::string(sg ? "int32_t n = (int16_t)rax;" : "uint32_t n = (uint16_t)rax;") + " uint32_t q = (uint32_t)(n / d), r = (uint32_t)(n % d);");
				e.line("rax = (rax & ~0xffffull) | ((r & 0xff) << 8) | (q & 0xff); }");
			}
			else
			{
				e.line("{ " + std::string(sg ? "int32_t" : "uint32_t") + " d = " + (sg ? "(int16_t)" : "(uint16_t)") + e.rd(op(0)) + "; if (!d) " + dz);
				e.line(std::string(sg ? "int32_t n = (int32_t)(((uint32_t)(uint16_t)rdx << 16) | (uint16_t)rax);" : "uint32_t n = ((uint32_t)(uint16_t)rdx << 16) | (uint16_t)rax;") + " uint32_t q = (uint32_t)(n / d), r = (uint32_t)(n % d);");
				e.line("rax = (rax & ~0xffffull) | (q & 0xffff); rdx = (rdx & ~0xffffull) | (r & 0xffff); }");
			}
			break;
		}

		case X86_INS_CLC: e.flag(CF, "0"); break;
		case X86_INS_STC: e.flag(CF, "1"); break;
		case X86_INS_CMC: e.flag(CF, "!cf"); break;
		case X86_INS_CLD: e.line("df = 0;"); break;
		case X86_INS_STD: e.line("df = 1;"); break;
		case X86_INS_SAHF:
			e.flag(CF, "(rax >> 8) & 1"); e.flag(PF, "(rax >> 10) & 1"); e.flag(AF, "(rax >> 12) & 1");
			e.flag(ZF, "(rax >> 14) & 1"); e.flag(SF, "(rax >> 15) & 1");
			break;
		case X86_INS_LAHF:
			e.line("rax = (rax & ~0xff00ull) | ((uint64_t)(sf << 7 | zf << 6 | af << 4 | pf << 2 | 2 | cf) << 8);");
			break;

		case X86_INS_BSF: case X86_INS_BSR: case X86_INS_TZCNT: case X86_INS_LZCNT: case X86_INS_POPCNT:
		{
			std::string t = ty(sz);
			bool w = sz == 8;
			e.line("{ " + t + " v = " + e.rd(op(1)) + ";");
			if (id == X86_INS_BSF || id == X86_INS_BSR)
			{
				e.flag(ZF, "v == 0");
				std::string r = id == X86_INS_BSF ? (w ? "__builtin_ctzll(v)" : "__builtin_ctz(v)") : (w ? "63 - __builtin_clzll(v)" : fmt("%d - __builtin_clz(v)", sz == 4 ? 31 : 31));
				if (sz == 2 && id == X86_INS_BSR) r = "31 - __builtin_clz(v)";
				e.line("if (v) " + e.wr(op(0), "(" + t + ")(" + r + ")"));
				// a zero source leaves the destination unchanged (all 64 bits, also for 32-bit forms, on real CPUs)
			}
			else if (id == X86_INS_POPCNT)
			{
				e.line(t + " r = (" + t + ")__builtin_popcountll(v); " + e.wr(op(0), "r"));
				e.flag(ZF, "v == 0"); e.flag(CF, "0"); e.flag(OF, "0"); e.flag(SF, "0"); e.flag(AF, "0"); e.flag(PF, "0");
			}
			else
			{
				int bits = sz * 8;
				std::string r = id == X86_INS_TZCNT ? fmt("v ? __builtin_ctzll(v) : %d", bits) : fmt("v ? __builtin_clzll(v) - %d : %d", 64 - bits, bits);
				e.line(t + " r = (" + t + ")(" + r + "); " + e.wr(op(0), "r"));
				e.flag(CF, "v == 0"); e.flag(ZF, "r == 0");
			}
			e.line("}");
			break;
		}
		case X86_INS_BT: case X86_INS_BTS: case X86_INS_BTR: case X86_INS_BTC:
		{
			int bits = sz * 8;
			std::string t = ty(sz);
			bool mem = memOp(0);
			if (mem && op(1).type != X86_OP_IMM) { ok = false; break; }   // bit strings in memory: not used
			eaLine(0);
			std::string n = "unsigned n = (unsigned)" + e.rd(op(1), nullptr, sz) + fmt(" & %d; ", bits - 1);
			std::string m = "((" + t + ")1 << n)";
			if (lk && mem && id != X86_INS_BT)
			{
				const char* k = id == X86_INS_BTS ? "or" : id == X86_INS_BTR ? "and" : "xor";
				e.line("{ " + n + t + " a = __atomic_fetch_" + k + "((" + t + "*)guest::host(ea), " + (id == X86_INS_BTR ? "(" + t + ")~" + m : m) + ", __ATOMIC_SEQ_CST);");
				e.flag(CF, "(a >> n) & 1");
			}
			else
			{
				e.line("{ " + n + t + " a = " + e.rd(op(0), mem ? "ea" : nullptr) + ";");
				e.flag(CF, "(a >> n) & 1");
				if (id == X86_INS_BTS) e.line(e.wr(op(0), "a | " + m, mem ? "ea" : nullptr));
				if (id == X86_INS_BTR) e.line(e.wr(op(0), "a & ~" + m, mem ? "ea" : nullptr));
				if (id == X86_INS_BTC) e.line(e.wr(op(0), "a ^ " + m, mem ? "ea" : nullptr));
			}
			e.line("}");
			break;
		}

		case X86_INS_SETE: case X86_INS_SETNE: case X86_INS_SETB: case X86_INS_SETAE: case X86_INS_SETBE: case X86_INS_SETA:
		case X86_INS_SETS: case X86_INS_SETNS: case X86_INS_SETP: case X86_INS_SETNP: case X86_INS_SETO: case X86_INS_SETNO:
		case X86_INS_SETL: case X86_INS_SETGE: case X86_INS_SETLE: case X86_INS_SETG:
			e.line(e.wr(op(0), "(" + condExpr(id) + ") ? 1 : 0"));
			break;
		case X86_INS_CMOVE: case X86_INS_CMOVNE: case X86_INS_CMOVB: case X86_INS_CMOVAE: case X86_INS_CMOVBE: case X86_INS_CMOVA:
		case X86_INS_CMOVS: case X86_INS_CMOVNS: case X86_INS_CMOVP: case X86_INS_CMOVNP: case X86_INS_CMOVO: case X86_INS_CMOVNO:
		case X86_INS_CMOVL: case X86_INS_CMOVGE: case X86_INS_CMOVLE: case X86_INS_CMOVG:
			// a 32-bit cmov zero-extends its destination whether or not it moves
			e.line("{ " + std::string(ty(sz)) + " v = " + e.rd(op(1)) + "; " + e.wr(op(0), "(" + condExpr(id) + ") ? v : " + e.rd(op(0))) + " }");
			break;

		// ---- string instructions
		case X86_INS_MOVSB: case X86_INS_MOVSW: case X86_INS_MOVSD: case X86_INS_MOVSQ: case X86_INS_STOSB: case X86_INS_STOSW: case X86_INS_STOSD: case X86_INS_STOSQ:
		case X86_INS_LODSB: case X86_INS_LODSW: case X86_INS_LODSD: case X86_INS_LODSQ: case X86_INS_SCASB: case X86_INS_SCASW: case X86_INS_SCASD: case X86_INS_SCASQ:
		case X86_INS_CMPSB: case X86_INS_CMPSW: case X86_INS_CMPSD: case X86_INS_CMPSQ:
		{
			if (x.op_count && isX(op(0)))
			{
				// SSE2 movsd (capstone shares the id with the string instruction)
				if (id != X86_INS_MOVSD) { ok = false; break; }
				if (isX(op(1))) e.line(X(op(0)) + ".q[0] = " + X(op(1)) + ".q[0];");
				else e.line("{ uint64_t v = guest::load<uint64_t>(" + e.ea(op(1)) + "); " + X(op(0)) + ".q[0] = v; " + X(op(0)) + ".q[1] = 0; }");
				break;
			}
			if (x.op_count == 2 && memOp(0) && isX(op(1)) && id == X86_INS_MOVSD) { e.line("guest::store<uint64_t>(" + e.ea(op(0)) + ", " + X(op(1)) + ".q[0]);"); break; }
			auto in4 = [&](unsigned a, unsigned b, unsigned c2, unsigned d) { return id == a || id == b || id == c2 || id == d; };
			int w = in4(X86_INS_MOVSB, X86_INS_STOSB, X86_INS_LODSB, X86_INS_SCASB) || id == X86_INS_CMPSB ? 1
				: in4(X86_INS_MOVSW, X86_INS_STOSW, X86_INS_LODSW, X86_INS_SCASW) || id == X86_INS_CMPSW ? 2
				: in4(X86_INS_MOVSD, X86_INS_STOSD, X86_INS_LODSD, X86_INS_SCASD) || id == X86_INS_CMPSD ? 4 : 8;
			bool rep = x.prefix[0] == X86_PREFIX_REP, repne = x.prefix[0] == X86_PREFIX_REPNE;
			std::string t = ty(w);
			std::string step = "(df ? -" + std::to_string(w) + "ll : " + std::to_string(w) + "ll)";
			std::string acc = w == 8 ? "rax" : fmt("(%s)rax", t.c_str());
			RegInfo ra{0, w, false};
			std::string body;
			bool cmp = false;
			if (in4(X86_INS_MOVSB, X86_INS_MOVSW, X86_INS_MOVSD, X86_INS_MOVSQ)) body = fmt("S%d(rdi, G%d(rsi)); rsi += %s; rdi += %s;", w * 8, w * 8, step.c_str(), step.c_str());
			else if (in4(X86_INS_STOSB, X86_INS_STOSW, X86_INS_STOSD, X86_INS_STOSQ)) body = fmt("S%d(rdi, %s); rdi += %s;", w * 8, acc.c_str(), step.c_str());
			else if (in4(X86_INS_LODSB, X86_INS_LODSW, X86_INS_LODSD, X86_INS_LODSQ)) body = e.regWr(ra, fmt("G%d(rsi)", w * 8)) + " rsi += " + step + ";";
			else if (in4(X86_INS_SCASB, X86_INS_SCASW, X86_INS_SCASD, X86_INS_SCASQ)) { cmp = true; body = fmt("a = %s; b = G%d(rdi); rdi += %s;", acc.c_str(), w * 8, step.c_str()); }
			else { cmp = true; body = fmt("a = G%d(rsi); b = G%d(rdi); rsi += %s; rdi += %s;", w * 8, w * 8, step.c_str(), step.c_str()); }
			std::string flagCode;
			if (cmp)
			{
				e.live = ALL6;   // loop-carried: keep flags simple and always correct
				Emit f{&in, "", ALL6};
				f.line(t + " r = (" + t + ")(a - b);");
				f.flag(CF, "a < b"); f.flag(OF, fmt("((a ^ b) & (a ^ r)) >> %d", w * 8 - 1)); f.flag(AF, "((a ^ b ^ r) >> 4) & 1"); f.zsp("r", w * 8);
				flagCode = f.o;
			}
			e.line("{");
			if (cmp) e.line(t + " a, b;");
			if (rep || repne)
			{
				// rep stos/movs with df = 0: a block operation
				if (!cmp && id == X86_INS_STOSB)
					e.line("if (!df) { memset((void*)(uintptr_t)rdi, (int)(uint8_t)rax, (size_t)rcx); rdi += rcx; rcx = 0; }");
				else if (!cmp && id == X86_INS_MOVSB)
					e.line("if (!df) { memmove((void*)(uintptr_t)rdi, (const void*)(uintptr_t)rsi, (size_t)rcx); rdi += rcx; rsi += rcx; rcx = 0; }");
				// the wider ones: a plain fill (vectorised) / a block copy when the areas do not overlap forward, then one
				// release fence for the memory model instead of an ordered store per element
				else if (!cmp && (id == X86_INS_STOSW || id == X86_INS_STOSD || id == X86_INS_STOSQ))
				{
					const char* t = w == 2 ? "uint16_t" : w == 4 ? "uint32_t" : "uint64_t";
					e.line(fmt("if (!df) { %s v_ = (%s)rax; for (uint64_t i_ = 0; i_ < rcx; i_++) ::guest::store<%s>(rdi + i_ * %d, v_); rdi += rcx * %d; rcx = 0; "
						"__atomic_thread_fence(__ATOMIC_RELEASE); }", t, t, t, w, w));
				}
				else if (!cmp && (id == X86_INS_MOVSW || id == X86_INS_MOVSD || id == X86_INS_MOVSQ))
					e.line(fmt("if (!df && (rdi <= rsi || rdi >= rsi + rcx * %d)) { memmove((void*)(uintptr_t)rdi, (const void*)(uintptr_t)rsi, (size_t)(rcx * %d)); "
						"rdi += rcx * %d; rsi += rcx * %d; rcx = 0; __atomic_thread_fence(__ATOMIC_SEQ_CST); }", w, w, w, w));
				e.line("while (rcx) {");
				e.line(body);
				if (cmp) e.o += flagCode;
				e.line("rcx--;");
				if (cmp) e.line(std::string("if (") + (repne ? "zf" : "!zf") + ") break;");
				e.line("}");
			}
			else
			{
				e.line(body);
				if (cmp) e.o += flagCode;
			}
			e.line("}");
			break;
		}

		case X86_INS_LOOP: case X86_INS_LOOPE: case X86_INS_LOOPNE:
		{
			std::string c = id == X86_INS_LOOP ? "rcx != 0" : id == X86_INS_LOOPE ? "rcx != 0 && zf" : "rcx != 0 && !zf";
			e.line("rcx--;");
			e.line("if (" + c + ") " + jumpTo((uint64_t)op(0).imm));
			break;
		}
		case X86_INS_JRCXZ: e.line("if (rcx == 0) " + jumpTo((uint64_t)op(0).imm)); break;
		case X86_INS_JECXZ: e.line("if ((uint32_t)rcx == 0) " + jumpTo((uint64_t)op(0).imm)); break;
		case X86_INS_RDTSC: e.line("{ uint64_t t = rdtsc_host(); rax = (uint32_t)t; rdx = (uint32_t)(t >> 32); }"); break;
		case X86_INS_CPUID: e.line("cpuid_impl(rax, rbx, rcx, rdx);"); break;
		case X86_INS_XGETBV: e.line("rax = 3; rdx = 0;"); break;   // x87 + SSE state, no AVX

		// ---- SSE: moves
		case X86_INS_MOVSS:
			if (isX(op(0)) && isX(op(1))) e.line(X(op(0)) + ".f[0] = " + X(op(1)) + ".f[0];");
			else if (isX(op(0))) e.line("{ float v = " + srcF(op(1)) + "; " + X(op(0)) + ".f[0] = v; " + X(op(0)) + ".u[1] = 0; " + X(op(0)) + ".q[1] = 0; }");
			else if (isX(op(1))) e.line("stf32(" + e.ea(op(0)) + ", " + X(op(1)) + ".f[0]);");
			else ok = false;
			break;
		case X86_INS_MOVAPS: case X86_INS_MOVUPS: case X86_INS_MOVDQA: case X86_INS_MOVDQU: case X86_INS_MOVAPD: case X86_INS_MOVUPD:
		case X86_INS_MOVNTPS: case X86_INS_MOVNTDQ: case X86_INS_MOVNTPD: case X86_INS_LDDQU:
			if (isX(op(0))) e.line("{ X128 v = " + src128(op(1)) + "; " + X(op(0)) + " = v; }");
			else if (isX(op(1))) e.line("st128(" + e.ea(op(0)) + ", " + X(op(1)) + ");");
			else ok = false;
			break;
		case X86_INS_MOVLPS: case X86_INS_MOVHPS: case X86_INS_MOVLPD: case X86_INS_MOVHPD:
		{
			int ln = (id == X86_INS_MOVLPS || id == X86_INS_MOVLPD) ? 0 : 1;
			if (isX(op(0)) && memOp(1)) e.line(fmt("%s.q[%d] = guest::load<uint64_t>(%s);", X(op(0)).c_str(), ln, e.ea(op(1)).c_str()));
			else if (isX(op(1)) && memOp(0)) e.line(fmt("guest::store<uint64_t>(%s, %s.q[%d]);", e.ea(op(0)).c_str(), X(op(1)).c_str(), ln));
			else ok = false;
			break;
		}
		case X86_INS_MOVLHPS: e.line(X(op(0)) + ".q[1] = " + X(op(1)) + ".q[0];"); break;
		case X86_INS_MOVHLPS: e.line(X(op(0)) + ".q[0] = " + X(op(1)) + ".q[1];"); break;
		case X86_INS_MOVD: case X86_INS_MOVQ:
		{
			int w = id == X86_INS_MOVD ? 4 : 8;
			if (isX(op(0)) && isX(op(1))) e.line("{ uint64_t v = " + X(op(1)) + ".q[0]; " + X(op(0)) + ".q[0] = v; " + X(op(0)) + ".q[1] = 0; }");
			else if (isX(op(0)))
			{
				if (op(1).type == X86_OP_REG) w = op(1).size;
				e.line(fmt("{ uint64_t v = (uint64_t)%s; %s.q[0] = v; %s.q[1] = 0; }", e.rd(op(1), nullptr, w).c_str(), X(op(0)).c_str(), X(op(0)).c_str()));
			}
			else if (isX(op(1)))
			{
				if (op(0).type == X86_OP_REG) w = op(0).size;
				if (memOp(0)) e.line(fmt("guest::store<%s>(%s, (%s)%s.q[0]);", ty(w), e.ea(op(0)).c_str(), ty(w), X(op(1)).c_str()));
				else e.line(e.wr(op(0), fmt("(%s)%s.q[0]", ty(w), X(op(1)).c_str())));
			}
			else ok = false;
			break;
		}

		// ---- SSE: single precision arithmetic
		case X86_INS_ADDSS: case X86_INS_SUBSS: case X86_INS_MULSS: case X86_INS_DIVSS: case X86_INS_MINSS: case X86_INS_MAXSS: case X86_INS_SQRTSS:
		case X86_INS_RSQRTSS: case X86_INS_RCPSS:
		{
			std::string d = X(op(0)) + ".f[0]";
			std::string r = id == X86_INS_ADDSS ? d + " + b" : id == X86_INS_SUBSS ? d + " - b" : id == X86_INS_MULSS ? d + " * b" : id == X86_INS_DIVSS ? d + " / b"
				: id == X86_INS_MINSS ? "sse_min(" + d + ", b)" : id == X86_INS_MAXSS ? "sse_max(" + d + ", b)" : id == X86_INS_SQRTSS ? "sqrtf(b)"
				: id == X86_INS_RCPSS ? "1.0f / b" : "1.0f / sqrtf(b)";
			e.line("{ float b = " + srcF(op(1)) + "; " + d + " = " + r + "; }");
			break;
		}
		case X86_INS_ADDPS: case X86_INS_SUBPS: case X86_INS_MULPS: case X86_INS_DIVPS: case X86_INS_MINPS: case X86_INS_MAXPS:
		case X86_INS_SQRTPS: case X86_INS_RCPPS: case X86_INS_RSQRTPS:
		{
			if (id == X86_INS_ADDPS || id == X86_INS_SUBPS || id == X86_INS_MULPS || id == X86_INS_DIVPS || id == X86_INS_MINPS || id == X86_INS_MAXPS)
			{
				std::string a = X(op(0)) + ".vf";
				std::string r = id == X86_INS_ADDPS ? a + " + b.vf" : id == X86_INS_SUBPS ? a + " - b.vf" : id == X86_INS_MULPS ? a + " * b.vf" : id == X86_INS_DIVPS ? a + " / b.vf"
					: id == X86_INS_MINPS ? "vsel(" + a + " < b.vf, " + a + ", b.vf)" : "vsel(" + a + " > b.vf, " + a + ", b.vf)";
				e.line("{ X128 b = " + src128(op(1)) + "; " + a + " = " + r + "; }");
				break;
			}
			if (id == X86_INS_SQRTPS)   // one NEON fsqrt (vsqrt4 in lifted64.h)
			{
				e.line("{ X128 b = " + src128(op(1)) + "; " + X(op(0)) + ".vf = vsqrt4(b.vf); }");
				break;
			}
			std::string d = X(op(0)) + ".f[k]";
			std::string r = id == X86_INS_ADDPS ? d + " + b.f[k]" : id == X86_INS_SUBPS ? d + " - b.f[k]" : id == X86_INS_MULPS ? d + " * b.f[k]" : id == X86_INS_DIVPS ? d + " / b.f[k]"
				: id == X86_INS_MINPS ? "sse_min(" + d + ", b.f[k])" : id == X86_INS_MAXPS ? "sse_max(" + d + ", b.f[k])" : id == X86_INS_SQRTPS ? "sqrtf(b.f[k])"
				: id == X86_INS_RCPPS ? "1.0f / b.f[k]" : "1.0f / sqrtf(b.f[k])";
			e.line("{ X128 b = " + src128(op(1)) + "; for (int k = 0; k < 4; k++) " + d + " = " + r + "; }");
			break;
		}
		case X86_INS_HADDPS:
			// pairwise adds: even lanes + odd lanes of a:b (NEON faddp)
			e.line("{ X128 a = " + X(op(0)) + ", b = " + src128(op(1)) + "; " + X(op(0)) + ".vf = __builtin_shufflevector(a.vf, b.vf, 0, 2, 4, 6) + __builtin_shufflevector(a.vf, b.vf, 1, 3, 5, 7); }");
			break;
		// ---- SSE2: double precision arithmetic
		case X86_INS_ADDSD: case X86_INS_SUBSD: case X86_INS_MULSD: case X86_INS_DIVSD: case X86_INS_MINSD: case X86_INS_MAXSD: case X86_INS_SQRTSD:
		{
			std::string d = X(op(0)) + ".d[0]";
			std::string r = id == X86_INS_ADDSD ? d + " + b" : id == X86_INS_SUBSD ? d + " - b" : id == X86_INS_MULSD ? d + " * b" : id == X86_INS_DIVSD ? d + " / b"
				: id == X86_INS_MINSD ? "sse_mind(" + d + ", b)" : id == X86_INS_MAXSD ? "sse_maxd(" + d + ", b)" : "sqrt(b)";
			e.line("{ double b = " + srcD(op(1)) + "; " + d + " = " + r + "; }");
			break;
		}
		case X86_INS_ADDPD: case X86_INS_SUBPD: case X86_INS_MULPD: case X86_INS_DIVPD: case X86_INS_MINPD: case X86_INS_MAXPD: case X86_INS_SQRTPD:
		{
			if (id == X86_INS_ADDPD || id == X86_INS_SUBPD || id == X86_INS_MULPD || id == X86_INS_DIVPD)
			{
				std::string a = X(op(0)) + ".vd";
				const char* o = id == X86_INS_ADDPD ? " + " : id == X86_INS_SUBPD ? " - " : id == X86_INS_MULPD ? " * " : " / ";
				e.line("{ X128 b = " + src128(op(1)) + "; " + a + " = " + a + o + "b.vd; }");
				break;
			}
			std::string d = X(op(0)) + ".d[k]";
			std::string r = id == X86_INS_ADDPD ? d + " + b.d[k]" : id == X86_INS_SUBPD ? d + " - b.d[k]" : id == X86_INS_MULPD ? d + " * b.d[k]" : id == X86_INS_DIVPD ? d + " / b.d[k]"
				: id == X86_INS_MINPD ? "sse_mind(" + d + ", b.d[k])" : id == X86_INS_MAXPD ? "sse_maxd(" + d + ", b.d[k])" : "sqrt(b.d[k])";
			e.line("{ X128 b = " + src128(op(1)) + "; for (int k = 0; k < 2; k++) " + d + " = " + r + "; }");
			break;
		}
		case X86_INS_ANDPS: case X86_INS_ORPS: case X86_INS_XORPS: case X86_INS_ANDNPS: case X86_INS_ANDPD: case X86_INS_ORPD: case X86_INS_XORPD: case X86_INS_ANDNPD:
		case X86_INS_PXOR: case X86_INS_PAND: case X86_INS_POR: case X86_INS_PANDN:
		{
			if (!isX(op(0))) { ok = false; break; }
			bool andn = id == X86_INS_ANDNPS || id == X86_INS_ANDNPD || id == X86_INS_PANDN;
			const char* o = (id == X86_INS_ANDPS || id == X86_INS_ANDPD || id == X86_INS_PAND) ? "a.vq & b.vq" : (id == X86_INS_ORPS || id == X86_INS_ORPD || id == X86_INS_POR) ? "a.vq | b.vq"
				: andn ? "~a.vq & b.vq" : "a.vq ^ b.vq";
			e.line("{ X128 a = " + X(op(0)) + ", b = " + src128(op(1)) + "; " + X(op(0)) + ".vq = " + o + "; }");
			break;
		}
		case X86_INS_COMISS: case X86_INS_UCOMISS: case X86_INS_COMISD: case X86_INS_UCOMISD:
		{
			bool dbl = id == X86_INS_COMISD || id == X86_INS_UCOMISD;
			e.line("{ unsigned fl = fcmpflags(" + (dbl ? srcD(op(0)) : srcF(op(0))) + ", " + (dbl ? srcD(op(1)) : srcF(op(1))) + ");");
			e.flag(CF, "fl & 1"); e.flag(PF, "(fl >> 2) & 1"); e.flag(ZF, "(fl >> 6) & 1"); e.flag(OF, "0"); e.flag(SF, "0"); e.flag(AF, "0");
			e.line("}");
			break;
		}
		// ---- conversions
		case X86_INS_CVTSI2SS: case X86_INS_CVTSI2SD:
		{
			int w = op(1).size == 8 ? 8 : 4;
			bool dbl = id == X86_INS_CVTSI2SD;
			e.line(fmt("%s.%s[0] = (%s)(%s)%s;", X(op(0)).c_str(), dbl ? "d" : "f", dbl ? "double" : "float", sty(w), e.rd(op(1), nullptr, w).c_str()));
			break;
		}
		case X86_INS_CVTTSS2SI: case X86_INS_CVTSS2SI: case X86_INS_CVTTSD2SI: case X86_INS_CVTSD2SI:
		{
			bool dbl = id == X86_INS_CVTTSD2SI || id == X86_INS_CVTSD2SI, tr = id == X86_INS_CVTTSS2SI || id == X86_INS_CVTTSD2SI;
			std::string s = dbl ? srcD(op(1)) : srcF(op(1));
			e.line(e.wr(op(0), fmt("(%s)%s(%s)", ty(sz), sz == 8 ? (tr ? "CVTT64" : "CVT64") : (tr ? "CVTT32" : "CVT32"), s.c_str())));
			break;
		}
		case X86_INS_CVTSS2SD: e.line("{ float v = " + srcF(op(1)) + "; " + X(op(0)) + ".d[0] = (double)v; }"); break;
		case X86_INS_CVTSD2SS: e.line("{ double v = " + srcD(op(1)) + "; " + X(op(0)) + ".f[0] = (float)v; }"); break;
		case X86_INS_CVTPS2PD: e.line("{ X128 s; s.q[0] = " + src64(op(1)) + "; " + X(op(0)) + ".d[0] = (double)s.f[0]; " + X(op(0)) + ".d[1] = (double)s.f[1]; }"); break;
		case X86_INS_CVTDQ2PD: e.line("{ X128 s; s.q[0] = " + src64(op(1)) + "; " + X(op(0)) + ".d[0] = (double)s.i[0]; " + X(op(0)) + ".d[1] = (double)s.i[1]; }"); break;
		case X86_INS_CVTPD2PS: e.line("{ X128 s = " + src128(op(1)) + "; " + X(op(0)) + ".f[0] = (float)s.d[0]; " + X(op(0)) + ".f[1] = (float)s.d[1]; " + X(op(0)) + ".q[1] = 0; }"); break;
		case X86_INS_CVTDQ2PS: e.line("{ X128 s = " + src128(op(1)) + "; " + X(op(0)) + ".vf = __builtin_convertvector(s.vi, v4f); }"); break;
		case X86_INS_CVTTPS2DQ: case X86_INS_CVTPS2DQ:
			e.line("{ X128 s = " + src128(op(1)) + "; for (int k = 0; k < 4; k++) " + X(op(0)) + ".i[k] = " + (id == X86_INS_CVTTPS2DQ ? "CVTT32" : "CVT32") + "(s.f[k]); }");
			break;
		case X86_INS_CVTTPD2DQ: case X86_INS_CVTPD2DQ:
			e.line("{ X128 s = " + src128(op(1)) + "; " + X(op(0)) + ".i[0] = " + (id == X86_INS_CVTTPD2DQ ? "CVTT32" : "CVT32") + "(s.d[0]); " + X(op(0)) + ".i[1] = " +
				(id == X86_INS_CVTTPD2DQ ? "CVTT32" : "CVT32") + "(s.d[1]); " + X(op(0)) + ".q[1] = 0; }");
			break;
		// ---- shuffles
		case X86_INS_SHUFPS:
		{
			unsigned im = (unsigned)op(2).imm & 0xff;
			e.line("{ X128 d = " + X(op(0)) + ", s = " + src128(op(1)) + "; " + X(op(0)) + fmt(".vu = __builtin_shufflevector(d.vu, s.vu, %u, %u, %u, %u); }",
				im & 3, (im >> 2) & 3, 4 + ((im >> 4) & 3), 4 + ((im >> 6) & 3)));
			break;
		}
		case X86_INS_SHUFPD:
		{
			unsigned im = (unsigned)op(2).imm & 3;
			e.line("{ X128 d = " + X(op(0)) + ", s = " + src128(op(1)) + fmt("; %s.q[0] = d.q[%u]; %s.q[1] = s.q[%u]; }", X(op(0)).c_str(), im & 1, X(op(0)).c_str(), im >> 1));
			break;
		}
		case X86_INS_UNPCKLPS: case X86_INS_UNPCKHPS:
		{
			int b0 = id == X86_INS_UNPCKLPS ? 0 : 2;
			e.line("{ X128 d = " + X(op(0)) + ", s = " + src128(op(1)) + "; " + X(op(0)) + fmt(".vu = __builtin_shufflevector(d.vu, s.vu, %d, %d, %d, %d); }", b0, 4 + b0, b0 + 1, 5 + b0));
			break;
		}
		case X86_INS_UNPCKLPD: case X86_INS_UNPCKHPD:
		{
			int k = id == X86_INS_UNPCKLPD ? 0 : 1;
			e.line("{ X128 d = " + X(op(0)) + ", s = " + src128(op(1)) + fmt("; %s.q[0] = d.q[%d]; %s.q[1] = s.q[%d]; }", X(op(0)).c_str(), k, X(op(0)).c_str(), k));
			break;
		}
		case X86_INS_PSHUFD:
		{
			unsigned im = (unsigned)op(2).imm & 0xff;
			e.line("{ X128 s = " + src128(op(1)) + "; " + X(op(0)) + fmt(".vu = __builtin_shufflevector(s.vu, s.vu, %u, %u, %u, %u); }", im & 3, (im >> 2) & 3, (im >> 4) & 3, (im >> 6) & 3));
			break;
		}
		case X86_INS_PSHUFLW: e.line("{ X128 s = " + src128(op(1)) + "; " + X(op(0)) + fmt(" = xmm_pshuflw(s, %uu); }", (unsigned)op(2).imm & 0xff)); break;
		case X86_INS_PSHUFHW: e.line("{ X128 s = " + src128(op(1)) + "; " + X(op(0)) + fmt(" = xmm_pshufhw(s, %uu); }", (unsigned)op(2).imm & 0xff)); break;
		case X86_INS_PEXTRW:
			if (!isX(op(1))) { ok = false; break; }
			e.line(e.wr(op(0), fmt("(uint32_t)%s.w[%u]", X(op(1)).c_str(), (unsigned)op(2).imm & 7)));
			break;
		case X86_INS_PINSRW: e.line(fmt("%s.w[%u] = (uint16_t)%s;", X(op(0)).c_str(), (unsigned)op(2).imm & 7, e.rd(op(1), nullptr, memOp(1) ? 2 : 4).c_str())); break;
		case X86_INS_PINSRB: e.line(fmt("%s.b[%u] = (uint8_t)%s;", X(op(0)).c_str(), (unsigned)op(2).imm & 15, e.rd(op(1), nullptr, memOp(1) ? 1 : 4).c_str())); break;
		case X86_INS_PMOVMSKB: e.line(e.wr(op(0), "xmm_pmovmskb(" + X(op(1)) + ")")); break;
		case X86_INS_CMPPS:
		{
			// capstone names the predicate in the mnemonic: cmpeqps, cmpltss, cmpnlepd...
			static const char* preds[] = {"eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord"};
			std::string m = in.mn, name = m.substr(3, m.size() - 5);
			int pr = -1;
			for (int k = 0; k < 8; k++) if (name == preds[k]) pr = k;
			if (pr < 0 && x.op_count == 3) pr = (int)op(2).imm & 7;
			if (pr < 0) { ok = false; break; }
			char a = m[m.size() - 2], b = m.back();
			if (a == 's' && b == 's') e.line("{ float b = " + srcF(op(1)) + "; " + X(op(0)) + fmt(".u[0] = sse_cmp(%d, ", pr) + X(op(0)) + ".f[0], b); }");
			else if (a == 'p' && b == 's')
			{
				static const char* vc[] = {"x == y", "x < y", "x <= y", "(x != x) | (y != y)", "x != y", "~(x < y)", "~(x <= y)", "(x == x) & (y == y)"};
				e.line("{ v4f x = " + X(op(0)) + ".vf, y = " + src128(op(1)) + ".vf; " + X(op(0)) + ".vi = " + vc[pr] + "; }");
			}
			else if (a == 's' && b == 'd') e.line("{ double b = " + srcD(op(1)) + "; " + X(op(0)) + fmt(".q[0] = sse_cmpd(%d, ", pr) + X(op(0)) + ".d[0], b); }");
			else e.line("{ X128 b = " + src128(op(1)) + "; for (int k = 0; k < 2; k++) " + X(op(0)) + fmt(".q[k] = sse_cmpd(%d, ", pr) + X(op(0)) + ".d[k], b.d[k]); }");
			break;
		}
		case X86_INS_MOVMSKPS:
			e.line(e.wr(op(0), "(" + X(op(1)) + ".u[0] >> 31) | ((" + X(op(1)) + ".u[1] >> 31) << 1) | ((" + X(op(1)) + ".u[2] >> 31) << 2) | ((" + X(op(1)) + ".u[3] >> 31) << 3)"));
			break;
		case X86_INS_MOVMSKPD:
			e.line(e.wr(op(0), "(uint32_t)((" + X(op(1)) + ".q[0] >> 63) | ((" + X(op(1)) + ".q[1] >> 63) << 1))"));
			break;
		case X86_INS_ROUNDPS: case X86_INS_ROUNDPD: case X86_INS_ROUNDSS: case X86_INS_ROUNDSD:
		{
			// SSE4.1: imm bit 2 = MXCSR rounding, else bits 1:0 (nearest, down, up, toward zero)
			unsigned im = (unsigned)op(2).imm & 0xf;
			std::string mode = (im & 4) ? "(int)((c->mxcsr >> 13) & 3)" : std::to_string(im & 3);
			bool dbl = id == X86_INS_ROUNDPD || id == X86_INS_ROUNDSD, packed = id == X86_INS_ROUNDPS || id == X86_INS_ROUNDPD;
			const char* lane = dbl ? "d" : "f";
			std::string conv = std::string("{ int m = ") + mode + "; auto rnd = [m](double v) { return m == 0 ? nearbyint(v) : m == 1 ? floor(v) : m == 2 ? ceil(v) : trunc(v); };";
			if (packed) e.line(conv + " X128 s = " + src128(op(1)) + fmt("; for (int k = 0; k < %d; k++) ", dbl ? 2 : 4) + X(op(0)) + "." + lane + "[k] = (" + (dbl ? "double" : "float") + ")rnd(s." + lane + "[k]); }");
			else e.line(conv + " " + X(op(0)) + "." + lane + "[0] = (" + (dbl ? "double" : "float") + ")rnd(" + (dbl ? srcD(op(1)) : srcF(op(1))) + "); }");
			break;
		}
		case X86_INS_PCMPISTRI:
		{
			// SSE4.2 string compare (the CRT's strstr/strncmp paths): an out-of-line runtime helper, declared here so
			// the generated code needs no new header
			e.line("uint32_t w3_pcmpistri(const X128*, const X128*, unsigned, uint8_t*);");
			e.line("{ X128 b = " + src128(op(1)) + "; uint8_t fl[4]; rcx = w3_pcmpistri(&" + X(op(0)) + fmt(", &b, %uu, fl);", (unsigned)op(2).imm & 0xff));
			e.flag(CF, "fl[0]"); e.flag(ZF, "fl[1]"); e.flag(SF, "fl[2]"); e.flag(OF, "fl[3]"); e.flag(AF, "0"); e.flag(PF, "0");
			e.line("}");
			break;
		}
		case X86_INS_LDMXCSR: e.line("c->mxcsr = G32(" + e.ea(op(0)) + ");"); break;
		case X86_INS_STMXCSR: e.line("S32(" + e.ea(op(0)) + ", c->mxcsr);"); break;

		// ---- x87 (a few dozen instructions in the whole game)
		case X86_INS_FLD:
			if (isST(op(0))) e.line(fmt("{ double v = ST(c, %d); fpush(c, v); }", sti(op(0))));
			else if (op(0).size == 4) e.line("fpush(c, (double)ldf32(" + e.ea(op(0)) + "));");
			else if (op(0).size == 8) e.line("fpush(c, ldf64(" + e.ea(op(0)) + "));");
			else ok = false;
			break;
		case X86_INS_FILD:
			if (op(0).size == 2) e.line("fpush(c, (double)(int16_t)G16(" + e.ea(op(0)) + "));");
			else if (op(0).size == 4) e.line("fpush(c, (double)(int32_t)G32(" + e.ea(op(0)) + "));");
			else e.line("fpush(c, (double)(int64_t)G64(" + e.ea(op(0)) + "));");
			break;
		case X86_INS_FLD1: e.line("fpush(c, 1.0);"); break;
		case X86_INS_FLDZ: e.line("fpush(c, 0.0);"); break;
		case X86_INS_FST: case X86_INS_FSTP:
		{
			if (isST(op(0))) e.line(fmt("ST(c, %d) = ST(c, 0);", sti(op(0))));
			else if (op(0).size == 4) e.line("stf32(" + e.ea(op(0)) + ", (float)ST(c, 0));");
			else if (op(0).size == 8) e.line("stf64(" + e.ea(op(0)) + ", ST(c, 0));");
			else { ok = false; break; }
			if (id == X86_INS_FSTP) e.line("fpop(c);");
			break;
		}
		case X86_INS_FIST: case X86_INS_FISTP: case X86_INS_FISTTP:
		{
			int bits = op(0).size * 8;
			std::string conv = id == X86_INS_FISTTP ? fmt("fcvt_mode(ST(c, 0), %d, 3)", bits) : fmt("fcvt(c, ST(c, 0), %d)", bits);
			e.line(fmt("S%d(%s, (uint64_t)%s);", bits, e.ea(op(0)).c_str(), conv.c_str()));
			if (id != X86_INS_FIST) e.line("fpop(c);");
			break;
		}
		case X86_INS_FNSTCW: e.line("S16(" + e.ea(op(0)) + ", c->fcw);"); break;
		case X86_INS_FLDCW: e.line("c->fcw = G16(" + e.ea(op(0)) + ");"); break;
		case X86_INS_FNSTSW:
			if (op(0).type == X86_OP_REG) e.line("rax = (rax & ~0xffffull) | fstatus(c);");
			else e.line("S16(" + e.ea(op(0)) + ", fstatus(c));");
			break;
		case X86_INS_FCHS: e.line("ST(c, 0) = -ST(c, 0);"); break;
		case X86_INS_FABS: e.line("ST(c, 0) = fabs(ST(c, 0));"); break;
		case X86_INS_FXCH: e.line(fmt("{ double t = ST(c, 0); ST(c, 0) = ST(c, %d); ST(c, %d) = t; }", x.op_count ? sti(op(x.op_count - 1)) : 1, x.op_count ? sti(op(x.op_count - 1)) : 1)); break;

		// ---- control flow
		case X86_INS_JMP:
		{
			auto& t = op(0);
			if (t.type == X86_OP_IMM) { e.line(jumpTo((uint64_t)t.imm)); break; }
			// indirect: switch over the recovered table targets, else dispatch as a tail call
			e.line("{ uint64_t t = " + e.rd(t, nullptr, 8) + ";");
			if (!in.succ.empty())
			{
				e.line("switch (t) {");
				std::set<uint64_t> seen;
				for (uint64_t s : in.succ)
					if (isLocal(s) && seen.insert(s).second) e.line("case " + hex(s) + ": goto " + lab(s) + ";");
				e.line("default: break; }");
			}
			e.line("SAVE(); ICALL(t); return; }");
			break;
		}
		case X86_INS_CALL:
		{
			auto& t = op(0);
			std::string push = "rsp -= 8; SL64(rsp, " + hex(in.next) + ");";
			if (t.type == X86_OP_IMM)
			{
				uint64_t target = (uint64_t)t.imm;
				if (funcs && !funcs->count(target)) e.line(push + " " + saveCall() + " call_target(c, " + hex(target) + "); " + loadCall(in));
				else e.line(push + " " + saveCall() + " " + fn(target) + "(c); " + loadCall(in));
			}
			else
				e.line("{ uint64_t t = " + e.rd(t, nullptr, 8) + "; " + push + " " + saveCall() + " ICALL(t); " + loadCall(in) + " }");
			break;
		}
		case X86_INS_RET:
		{
			uint64_t pop = x.op_count ? (uint64_t)op(0).imm : 0;
			e.line("rsp += " + std::to_string(8 + pop) + "; " + saveCall() + " return;");
			break;
		}
		case X86_INS_INT3: case X86_INS_UD2: case X86_INS_HLT:
			e.line("unsupported(c, " + hex(in.va) + ", \"" + in.mn + "\");");
			break;

		default:
			if (isJcc(id) && x.op_count == 1 && op(0).type == X86_OP_IMM) { e.line("if (" + condExpr(id) + ") " + jumpTo((uint64_t)op(0).imm)); break; }
			ok = false;
		}

		if (!ok || e.failed)
		{
			unsup.push_back(fmt("%llx %s %s", (unsigned long long)in.va, in.mn.c_str(), in.ops.c_str()));
			e.o = "\tunsupported(c, " + hex(in.va) + ", \"" + in.mn + " " + in.ops + "\");\n";
		}
		if (!e.o.empty()) out += "\t{\n" + e.o + "\t}\n";
	}
};

// ---- MSVC x64 jump tables -------------------------------------------------------------------------
//   lea   rB, [rip + __ImageBase]          (rB = image base)
//   [movzx eI, byte [rB + rJ + bytes]]     (two-level: byte index table)
//   mov   eT, [rB + rI*4 + table]          (32-bit RVAs)
//   add   rT, rB
//   jmp   rT
// The case count comes from the "cmp idx, n; ja default" in front of it.
struct TableInfo { std::vector<uint64_t> targets; bool found = false; };

TableInfo findTable(Reader& r, const std::vector<Ins>& run, unsigned jmpReg)
{
	TableInfo ti;
	const uint64_t base = r.imageBase();
	RegInfo jr;
	if (!regInfo(jmpReg, jr)) return ti;
	int n = (int)run.size();
	int addAt = -1, loadAt = -1;
	int idxReg = -1, baseReg = -1, loadBase = -1;
	uint64_t tableRva = 0;
	for (int k = n - 1; k >= 0 && k >= n - 12; k--)
	{
		const Ins& i = run[k];
		const cs_x86& x = i.x;
		if (addAt < 0 && i.id == X86_INS_ADD && x.op_count == 2 && x.operands[0].type == X86_OP_REG && x.operands[1].type == X86_OP_REG)
		{
			RegInfo a, b;
			if (regInfo(x.operands[0].reg, a) && a.idx == jr.idx && regInfo(x.operands[1].reg, b)) { addAt = k; baseReg = b.idx; }
			continue;
		}
		if (addAt >= 0 && loadAt < 0 && (i.id == X86_INS_MOV || i.id == X86_INS_MOVSXD) && x.op_count == 2 && x.operands[0].type == X86_OP_REG && x.operands[1].type == X86_OP_MEM)
		{
			RegInfo a, mb, mi;
			const auto& m = x.operands[1].mem;
			if (regInfo(x.operands[0].reg, a) && a.idx == jr.idx && m.scale == 4 && regInfo(m.base, mb) && regInfo(m.index, mi))
			{
				loadAt = k; idxReg = mi.idx; tableRva = (uint64_t)m.disp; loadBase = mb.idx;
			}
			continue;
		}
	}
	if (loadAt < 0) return ti;
	// the table may be read through another copy of the image base than the one added
	// ("lea rcx, [rip - X]; ...; mov ecx, [rcx + rax*4 + table]; lea rax, [rip - Y]; add rcx, rax; jmp rcx")
	if (loadBase != baseReg)
	{
		bool addBaseOk = false;
		for (int k = addAt - 1; k > loadAt; k--)
		{
			const cs_x86& x = run[k].x;
			RegInfo a;
			if (run[k].id == X86_INS_LEA && x.operands[0].type == X86_OP_REG && x.operands[1].mem.base == X86_REG_RIP && regInfo(x.operands[0].reg, a) &&
				a.idx == baseReg && run[k].next + (uint64_t)x.operands[1].mem.disp == base) { addBaseOk = true; break; }
		}
		if (!addBaseOk) return ti;
		baseReg = loadBase;   // from here on: the register the table is read through
	}
	// base register really holds the image base; the bound comes from "cmp idx, n; ja", where the compared register
	// may be a copy of the index (cmp edx, 0x13; ja ...; movsxd rax, edx)
	bool baseOk = false;
	int bound = -1;
	int byteIdxReg = -1; uint64_t byteRva = 0;
	uint32_t want = 1u << idxReg;   // registers holding the (final) index
	for (int k = loadAt - 1; k >= 0 && k >= loadAt - 32; k--)
	{
		const Ins& i = run[k];
		const cs_x86& x = i.x;
		if (!baseOk && i.id == X86_INS_LEA && x.operands[0].type == X86_OP_REG && x.operands[1].mem.base == X86_REG_RIP)
		{
			RegInfo a;
			if (regInfo(x.operands[0].reg, a) && a.idx == baseReg && i.next + (uint64_t)x.operands[1].mem.disp == base) baseOk = true;
		}
		if (byteIdxReg < 0 && i.id == X86_INS_MOVZX && x.operands[0].type == X86_OP_REG && x.operands[1].type == X86_OP_MEM && x.operands[1].size == 1)
		{
			RegInfo a, mb, mi;
			const auto& m = x.operands[1].mem;
			if (regInfo(x.operands[0].reg, a) && (want >> a.idx & 1) && regInfo(m.base, mb) && mb.idx == baseReg && regInfo(m.index, mi) && m.scale == 1)
			{
				byteIdxReg = mi.idx; byteRva = (uint64_t)m.disp; want = 1u << mi.idx;
				continue;
			}
		}
		if ((i.id == X86_INS_MOVSXD || i.id == X86_INS_MOV || i.id == X86_INS_MOVZX) && x.op_count == 2 && x.operands[0].type == X86_OP_REG && x.operands[1].type == X86_OP_REG)
		{
			RegInfo a, b;
			if (regInfo(x.operands[0].reg, a) && regInfo(x.operands[1].reg, b) && (want >> a.idx & 1)) want |= 1u << b.idx;
		}
		if (i.id == X86_INS_CDQE && (want & 1)) want |= 1;
		if (bound < 0 && i.id == X86_INS_CMP && x.operands[0].type == X86_OP_REG && x.operands[1].type == X86_OP_IMM)
		{
			RegInfo a;
			if (regInfo(x.operands[0].reg, a) && (want >> a.idx & 1) && k + 1 < n && (run[k + 1].id == X86_INS_JA || run[k + 1].id == X86_INS_JAE))
				bound = (int)x.operands[1].imm + (run[k + 1].id == X86_INS_JA ? 1 : 0);
		}
	}
	// the copy may sit above the compare ("mov ebp, r8d; ...; cmp r8d, 0x44; ja; ...; movzx eax, byte [rcx + rbp + ...]"):
	// a second look with every register known to hold the index
	for (int k = loadAt - 1; bound < 0 && k >= 0 && k >= loadAt - 32; k--)
	{
		const Ins& i = run[k];
		const cs_x86& x = i.x;
		RegInfo a;
		if (i.id == X86_INS_CMP && x.operands[0].type == X86_OP_REG && x.operands[1].type == X86_OP_IMM && regInfo(x.operands[0].reg, a) &&
			(want >> a.idx & 1) && k + 1 < n && (run[k + 1].id == X86_INS_JA || run[k + 1].id == X86_INS_JAE))
			bound = (int)x.operands[1].imm + (run[k + 1].id == X86_INS_JA ? 1 : 0);
	}
	int count = 0;
	if (byteIdxReg >= 0)
	{
		if (bound <= 0 || bound > 4096) return ti;
		for (int k = 0; k < bound; k++) { uint8_t v; if (!r.read(base + byteRva + k, &v, 1)) return ti; count = std::max(count, v + 1); }
	}
	else count = bound > 0 && bound <= 4096 ? bound : 0;
	bool unbounded = false;
	if (!count)
	{
		// the bound check is in another block (memcpy: "cmp r8, 0x10; jbe small" far above): with a proven image base,
		// take entries while they are code close to the jump
		if (!baseOk) return ti;
		count = 256;
		unbounded = true;
	}
	// the base register loaded further up (outside this run): accept the table when every case lands in code near
	// the jump, as the cases of a switch do
	const uint64_t jmpVa = run.back().va;
	for (int k = 0; k < count; k++)
	{
		uint32_t rva;
		if (!r.read(base + tableRva + 4ull * k, (uint8_t*)&rva, 4)) return ti;
		uint64_t t = base + rva;
		if (unbounded && (!r.isCode(t) || t + 0x10000 < jmpVa || t > jmpVa + 0x10000)) break;
		if (!r.isCode(t)) return ti;
		if (!baseOk && (t + 0x100000 < jmpVa || t > jmpVa + 0x100000)) return ti;
		ti.targets.push_back(t);
	}
	ti.found = !ti.targets.empty();
	return ti;
}

// Tables of absolute 64-bit case addresses (MSVC's memcpy/memset small-size dispatch):
//   lea rB, [rip + table]   ...   jmp qword ptr [rB + rI*8]
TableInfo findTableMem(Reader& r, const std::vector<Ins>& run, const cs_x86_op& o)
{
	TableInfo ti;
	RegInfo b, ix;
	if (o.mem.scale != 8 || !regInfo(o.mem.base, b) || !regInfo(o.mem.index, ix)) return ti;
	int n = (int)run.size();
	uint64_t table = 0;
	int bound = -1;
	uint32_t want = 1u << ix.idx;
	for (int k = n - 1; k >= 0 && k >= n - 40; k--)
	{
		const Ins& i = run[k];
		const cs_x86& x = i.x;
		if (!table && i.id == X86_INS_LEA && x.operands[0].type == X86_OP_REG && x.operands[1].mem.base == X86_REG_RIP && x.operands[1].mem.index == X86_REG_INVALID)
		{
			RegInfo a;
			if (regInfo(x.operands[0].reg, a) && a.idx == b.idx) table = i.next + (uint64_t)x.operands[1].mem.disp + (uint64_t)o.mem.disp;
		}
		if ((i.id == X86_INS_MOVSXD || i.id == X86_INS_MOV || i.id == X86_INS_MOVZX) && x.op_count == 2 && x.operands[0].type == X86_OP_REG && x.operands[1].type == X86_OP_REG)
		{
			RegInfo a, c2;
			if (regInfo(x.operands[0].reg, a) && regInfo(x.operands[1].reg, c2) && (want >> a.idx & 1)) want |= 1u << c2.idx;
		}
		if (bound < 0 && i.id == X86_INS_CMP && x.operands[0].type == X86_OP_REG && x.operands[1].type == X86_OP_IMM)
		{
			RegInfo a;
			if (regInfo(x.operands[0].reg, a) && (want >> a.idx & 1) && k + 1 < n && (run[k + 1].id == X86_INS_JA || run[k + 1].id == X86_INS_JAE))
				bound = (int)x.operands[1].imm + (run[k + 1].id == X86_INS_JA ? 1 : 0);
		}
	}
	if (!table) return ti;
	const uint64_t jmpVa = run.empty() ? 0 : run.back().va;
	int count = bound > 0 && bound <= 4096 ? bound : 256;   // without a bound: as long as entries are code near the jump
	for (int k = 0; k < count; k++)
	{
		uint64_t t;
		if (!r.read(table + 8ull * k, (uint8_t*)&t, 8)) break;
		if (!r.isCode(t) || t + 0x10000 < jmpVa || t > jmpVa + 0x10000) { if (bound > 0) return TableInfo{}; break; }
		ti.targets.push_back(t);
	}
	ti.found = !ti.targets.empty();
	return ti;
}

}  // namespace

void init()
{
	cs_open(CS_ARCH_X86, CS_MODE_64, &cs);
	cs_option(cs, CS_OPT_DETAIL, CS_OPT_ON);
}

static void decodeFn(Reader& r, uint64_t entry, const Options& opt, std::map<uint64_t, Ins>& code, size_t* unresolved, std::vector<uint64_t>* unresAt = nullptr)
{
	gReader = &r;
	std::vector<uint64_t> work{entry};
	cs_insn* insn = cs_malloc(cs);
	auto isEntryOther = [&](uint64_t t) { return t != entry && opt.funcEntries && opt.funcEntries->count(t); };
	while (!work.empty())
	{
		uint64_t pc = work.back();
		work.pop_back();
		std::vector<Ins> run;   // the straight run decoded so far (jump-table patterns)
		while (r.isCode(pc) && !code.count(pc))
		{
			Ins in;
			in.va = pc;
			if (!decodeAt(insn, pc))
			{
				in.id = 0; in.mn = "(bad)"; in.size = 1; in.next = pc + 1; in.terminal = true;
				code[pc] = in;
				break;
			}
			in.id = insn->id; in.mn = insn->mnemonic; in.ops = insn->op_str; in.size = insn->size; in.next = pc + insn->size;
			in.x = insn->detail->x86;
			bool jcc = isJcc(in.id) || isLoopy(in.id);
			if (in.id == X86_INS_RET || isTrap(in.id)) in.terminal = true;
			if (in.id == X86_INS_JMP)
			{
				in.terminal = true;
				auto& o = in.x.operands[0];
				if (o.type == X86_OP_IMM)
				{
					uint64_t t = (uint64_t)o.imm;
					if (!isEntryOther(t)) { in.succ.push_back(t); work.push_back(t); }
					else in.tailNeed = entryFlagNeed(t);
				}
				else if (o.type == X86_OP_REG)
				{
					TableInfo ti = findTable(r, run, o.reg);
					if (ti.found)
					{
						in.tableJump = true;
						for (uint64_t t : ti.targets) { if (isEntryOther(t)) continue; in.succ.push_back(t); work.push_back(t); }
					}
					else { if (unresolved) (*unresolved)++; if (unresAt) unresAt->push_back(pc); }
				}
				else if (o.type == X86_OP_MEM && o.mem.index != X86_REG_INVALID && o.mem.base != X86_REG_RIP)
				{
					TableInfo ti = findTableMem(r, run, o);
					if (ti.found)
					{
						in.tableJump = true;
						for (uint64_t t : ti.targets) { if (isEntryOther(t)) continue; in.succ.push_back(t); work.push_back(t); }
					}
					else { if (unresolved) (*unresolved)++; if (unresAt) unresAt->push_back(pc); }
				}
			}
			if (jcc && in.x.op_count == 1 && in.x.operands[0].type == X86_OP_IMM)
			{
				uint64_t t = (uint64_t)in.x.operands[0].imm;
				if (!isEntryOther(t)) { in.succ.push_back(t); work.push_back(t); }
				else in.tailNeed = entryFlagNeed(t);
			}
			flagRW(in);
			regAccess(insn, in);
			code[pc] = in;
			run.push_back(in);
			if (in.terminal) break;
			pc = in.next;
		}
	}
	cs_free(insn, 1);
}

std::vector<uint64_t> directCalls(Reader& r, uint64_t entry, const Options& opt)
{
	std::map<uint64_t, Ins> code;
	decodeFn(r, entry, opt, code, nullptr);
	std::vector<uint64_t> out;
	for (auto& [va, i] : code)
		if (i.id == X86_INS_CALL && i.x.op_count == 1 && i.x.operands[0].type == X86_OP_IMM) out.push_back((uint64_t)i.x.operands[0].imm);
	return out;
}

std::vector<uint64_t> codeAddressRefs(Reader& r, uint64_t entry, const Options& opt)
{
	std::map<uint64_t, Ins> code;
	decodeFn(r, entry, opt, code, nullptr);
	std::vector<uint64_t> out;
	for (auto& [va, i] : code)
		if (i.id == X86_INS_LEA && i.x.op_count == 2 && i.x.operands[1].type == X86_OP_MEM && i.x.operands[1].mem.base == X86_REG_RIP)
		{
			uint64_t t = i.next + (uint64_t)i.x.operands[1].mem.disp;
			if (r.isCode(t) && !code.count(t)) out.push_back(t);
		}
	return out;
}

Result liftFunction(Reader& r, uint64_t entry, const Options& opt)
{
	Result res;
	std::map<uint64_t, Ins> code;
	decodeFn(r, entry, opt, code, &res.unresolvedJumps, &res.unresolvedAt);

	// ---- flag liveness (backward dataflow over instructions)
	auto liveIn = [&](uint64_t va) -> unsigned {
		auto it = code.find(va);
		if (it == code.end()) return 0;
		Ins& i = it->second;
		return i.rd | (i.liveOut & ~i.wr);
	};
	for (bool changed = true; changed;)
	{
		changed = false;
		for (auto it = code.rbegin(); it != code.rend(); ++it)
		{
			Ins& i = it->second;
			unsigned out = 0;
			if (!i.terminal) out |= liveIn(i.next);
			for (uint64_t s : i.succ) if (code.count(s)) out |= liveIn(s);
			out |= i.tailNeed;
			if (i.id == X86_INS_CALL) out = 0;
			if (out != i.liveOut) { i.liveOut = out; changed = true; }
		}
	}

	// ---- general-register liveness (ABI mode): which volatile registers a call has to take back
	if (opt.abi)
	{
		auto isEntryOther = [&](uint64_t t) { return t != entry && opt.funcEntries && opt.funcEntries->count(t); };
		std::map<uint64_t, uint16_t> live;   // live-in per instruction
		auto liveAt = [&](uint64_t va) -> uint16_t { auto it = live.find(va); return it == live.end() ? 0 : it->second; };
		for (bool changed = true; changed;)
		{
			changed = false;
			for (auto it = code.rbegin(); it != code.rend(); ++it)
			{
				Ins& i = it->second;
				uint16_t out = 0;
				if (!i.terminal) out |= code.count(i.next) ? liveAt(i.next) : ALLR;
				for (uint64_t s2 : i.succ) out |= code.count(s2) && !isEntryOther(s2) ? liveAt(s2) : ALLR;
				uint16_t use = i.ru, kill = i.rk;
				const cs_x86& x = i.x;
				bool jcc = isJcc(i.id) || isLoopy(i.id);
				if (i.id == 0 || isTrap(i.id)) { use = 0; kill = 0; out = 0; }
				// a callee may read rcx rdx r8 r9 (arguments) and rax (__chkstk takes the frame size there)
				else if (i.id == X86_INS_CALL) { i.liveAfter = out; use |= (uint16_t)((VOLATILE & ~((1u << 10) | (1u << 11))) | RSPB); kill = VOLATILE; }
				else if (i.id == X86_INS_RET) { use = VOLATILE | RSPB; kill = 0; out = 0; }
				else if (i.id == X86_INS_JMP)
				{
					bool local = x.op_count == 1 && x.operands[0].type == X86_OP_IMM && code.count((uint64_t)x.operands[0].imm) && !isEntryOther((uint64_t)x.operands[0].imm);
					if (!local) { use = ALLR; kill = 0; }   // tail call or dispatch: everything handed over
				}
				else if (jcc && x.op_count == 1 && x.operands[0].type == X86_OP_IMM)
				{
					uint64_t t = (uint64_t)x.operands[0].imm;
					if (!code.count(t) || isEntryOther(t)) out = ALLR;
				}
				uint16_t v = (uint16_t)(use | (out & ~kill));
				auto f = live.find(it->first);
				if (f == live.end() || f->second != v) { live[it->first] = v; changed = true; }
			}
		}
	}

	// rbp as a frame pointer: set from rsp (mov rbp, rsp / lea rbp, [rsp+d]) on every path to an instruction, with no
	// other write of rbp in between (calls keep it: callee-saved). Points reachable from the entry, or from any other
	// write of rbp (pop rbp, mov rbp, x...), without passing a frame set are not frames; the rest are.
	{
		auto setsFrame = [](const Ins& i) {
			if (i.x.op_count != 2 || i.x.operands[0].type != X86_OP_REG || i.x.operands[0].reg != X86_REG_RBP) return false;
			const cs_x86_op& b = i.x.operands[1];
			if (i.id == X86_INS_MOV) return b.type == X86_OP_REG && b.reg == X86_REG_RSP;
			if (i.id == X86_INS_LEA) return b.type == X86_OP_MEM && b.mem.base == X86_REG_RSP && b.mem.index == X86_REG_INVALID && b.mem.segment == X86_REG_INVALID;
			return false;
		};
		auto writesRbp = [](const Ins& i) {
			if (i.id == X86_INS_CALL || i.id == X86_INS_PUSH) return false;
			if (i.rk >> 5 & 1) return true;   // fully written
			for (int k = 0; k < i.x.op_count; k++)   // a partial register (ebp, bp, bpl) anywhere: assume written
				if (i.x.operands[k].type == X86_OP_REG && (i.x.operands[k].reg == X86_REG_EBP || i.x.operands[k].reg == X86_REG_BP || i.x.operands[k].reg == X86_REG_BPL)) return true;
			return i.id == X86_INS_LEAVE;
		};
		std::set<uint64_t> nf;
		std::vector<uint64_t> work;
		auto succs = [&](const Ins& i, std::vector<uint64_t>& out) { out = i.succ; if (!i.terminal) out.push_back(i.next); };
		if (code.count(entry)) { nf.insert(entry); work.push_back(entry); }
		bool anyFrame = false;
		for (auto& [va, i] : code)
		{
			if (setsFrame(i)) { anyFrame = true; continue; }
			if (writesRbp(i)) { std::vector<uint64_t> n; succs(i, n); for (uint64_t t : n) if (code.count(t) && nf.insert(t).second) work.push_back(t); }
		}
		if (anyFrame)
		{
			while (!work.empty())
			{
				uint64_t va = work.back(); work.pop_back();
				const Ins& i = code[va];
				if (setsFrame(i)) continue;
				std::vector<uint64_t> n; succs(i, n);
				for (uint64_t t : n) if (code.count(t) && nf.insert(t).second) work.push_back(t);
			}
			for (auto& [va, i] : code) i.rbpFrame = !nf.count(va);
		}
	}

	std::set<uint64_t> labels;
	for (auto& [va, i] : code) for (uint64_t s : i.succ) labels.insert(s);
	// calls of the renderer's lighting that can be left out (runtime/gpustage64.cpp: w3_skip)
	static const struct { uint64_t at, to; int id; const char* arg; } skips[] = {
		{0x140c1fd9bull, 0x140c1fda0ull, 1, "rcx"},   // the environment probes' step
		{0x140c3ad40ull, 0x140c3ad45ull, 2, "0"},     // the sun's shadow mask, full size
		{0x140c3af81ull, 0x140c3af84ull, 3, "0"},     // a compute pass at half size (shadow and SSAO)
		{0x140c3b16aull, 0x140c3b16full, 4, "0"},     // ... scaled up
		{0x140c3b231ull, 0x140c3b234ull, 5, "0"},     // the tiles' classification
		{0x140c3b497ull, 0x140c3b49aull, 6, "0"},     // the lighting itself
		{0x140c3b535ull, 0x140c3bba4ull, 7, "0"},     // the lamps' volumes
	};
	for (auto& sk : skips) if (code.count(sk.at) && code.count(sk.to)) labels.insert(sk.to);
	for (auto& [va, i] : code)
		if (i.id == X86_INS_CALL && i.x.op_count == 1 && i.x.operands[0].type == X86_OP_IMM) res.calls.push_back((uint64_t)i.x.operands[0].imm);

	Gen g{opt.funcEntries, entry, &code, {}};
	privateFn = isPrivateFn(entry);
	g.abi = opt.abi;
	std::string body;
	if (!code.empty() && code.begin()->first != entry)
	{
		labels.insert(entry);
		body += "\tgoto " + lab(entry) + ";\n";
	}
	for (auto& [va, i] : code)
	{
		res.instructions++;
		std::string one;
		if (labels.count(va)) one += lab(va) + ":;\n";
		if (opt.emit) one += fmt("\t/* %llx %s %s */\n", (unsigned long long)va, i.mn.c_str(), i.ops.c_str());
		// guards for the game's own bugs that Windows forgives by luck (checked before the instruction)
		{
			// 1400a0ed0: a queue of objects processed after a save is loaded (reloading after a death) holds one already
			// destroyed: its vtable is gone (0, or the memory reused). Such an entry is skipped, as a null one is.
			static const struct { uint64_t at, to; const char* reg; } guards[] = {
				{0x1400a0f05ull, 0x1400a0f49ull, "rdi"},
			};
			for (auto& gd : guards)
				if (va == gd.at && labels.count(gd.to) && opt.emit)
					one += fmt("\tif (!w3_object_ok(%s, 0x%llxull)) goto %s;\n", gd.reg, (unsigned long long)va, lab(gd.to).c_str());
			for (auto& sk : skips)
				if (va == sk.at && code.count(sk.to) && opt.emit) one += fmt("\tif (w3_skip(%d, %s)) goto %s;\n", sk.id, sk.arg, lab(sk.to).c_str());
			// the renderer's "draw one view" (runtime/gpustage64.cpp)
			if (va == 0x140c1cab0ull && entry == va && opt.emit) one += "\tw3_frame_hook(rdx);\n";
			// what is drawn over the finished 3D picture: the interface (runtime/gpustage64.cpp)
			if (va == 0x140c23040ull && entry == va && opt.emit) one += "\tw3_overlay_hook(c, rcx, rdx, r8, r9);\n";
			// the collector's root set: an object must not be destroyed while in it (runtime/dispatch64.cpp)
			if (va == 0x1400785c0ull && entry == va && opt.emit) one += "\tw3_root_hook(rdx, rsp);\n";
			if (va == 0x1400781c0ull && entry == va && opt.emit) one += "\tw3_unregister_hook(c, rdx);\n";
		}
		if (i.id == 0) { g.unsup.push_back(fmt("%llx (bad)", (unsigned long long)va)); one += "\tunsupported(c, " + hex(va) + ", \"undecodable\");\n"; }
		else g.gen(i, one);
		if (!i.terminal && !code.count(i.next)) one += "\tunsupported(c, " + hex(va) + ", \"falls off the decoded function\");\n";
		if (opt.emit) body += one;
	}
	res.unsupported = g.unsup;
	if (!opt.emit) return res;

	// xmm registers live in C locals (so guest memory accesses need not reload them: guest pointers may alias CPU),
	// handed over through CPU at calls and exits like the general registers. Win64 ABI: xmm0-5 are volatile, the
	// callee keeps xmm6-15 itself, so a call takes out and back only xmm0-5 (all of them without the ABI).
	std::string xdecl, xsa, xla, xsv, xlv;
	for (int k = 0; k < 16; k++) if (g.xused >> k & 1)
	{
		xdecl += fmt(" x%d = c->xmm[%d],", k, k);
		xsa += fmt(" c->xmm[%d] = x%d;", k, k);
		xla += fmt(" x%d = c->xmm[%d];", k, k);
		if (k < 6) { xsv += fmt(" c->xmm[%d] = x%d;", k, k); xlv += fmt(" x%d = c->xmm[%d];", k, k); }
	}
	if (!opt.abi) { xsv = xsa; xlv = xla; }
	std::string pre = "#undef XSA\n#undef XLA\n#undef XSV\n#undef XLV\n#define XSA" + xsa + "\n#define XLA" + xla + "\n#define XSV" + xsv + "\n#define XLV" + xlv + "\n";

	std::string head = "void " + fn(entry) + "(CPU* c)\n{\n";
	head += "\tuint64_t rax = c->r[0], rcx = c->r[1], rdx = c->r[2], rbx = c->r[3], rsp = c->r[4], rbp = c->r[5], rsi = c->r[6], rdi = c->r[7];\n";
	head += "\tuint64_t r8 = c->r[8], r9 = c->r[9], r10 = c->r[10], r11 = c->r[11], r12 = c->r[12], r13 = c->r[13], r14 = c->r[14], r15 = c->r[15];\n";
	if (!xdecl.empty()) { xdecl.pop_back(); head += "\tX128" + xdecl + ";\n"; }
	head += "\tuint8_t cf = 0, pf = 0, af = 0, zf = 0, sf = 0, of = 0, df = (uint8_t)c->df;\n";
	head += "\t(void)cf; (void)pf; (void)af; (void)zf; (void)sf; (void)of; (void)df;\n";
	if (entryFlagNeed(entry)) head += "\tLOADFL();\n";
	res.code = pre + head + body + "}\n";
	// The game's own CRT memmove/memcpy and memset (MSVC, SSE/ERMS paths: 8700 call sites) run as the host's
	// optimized versions (NEON): the same result, a fraction of the time. Only the witcher3.exe addresses, checked
	// against their first instructions.
	{
		auto bytesAt = [&](uint64_t a, size_t n) { std::string b(n, '\0'); if (!r.read(a, (uint8_t*)&b[0], n)) b.clear(); return b; };
		static const struct { uint64_t addr; const char* sig; size_t len; const char* body; } crt[] = {
			{0x140e7b9f0ull, "\x4c\x8b\xd9\x4c\x8b\xd2\x49\x83\xf8\x10", 10,   // mov r11,rcx; mov r10,rdx; cmp r8,16: memmove
			 "\tuint64_t d = c->r[1];\n\tmemmove((void*)(uintptr_t)d, (const void*)(uintptr_t)c->r[2], (size_t)c->r[8]);\n\tc->r[0] = d; c->r[4] += 8;\n"},
			{0x140e7b770ull, "\x4c\x8b\xd9\x49\x83\xf8\x08", 7,                      // mov r11,rcx; cmp r8,8: memset
			 "\tuint64_t d = c->r[1];\n\tmemset((void*)(uintptr_t)d, (int)(uint8_t)c->r[2], (size_t)c->r[8]);\n\tc->r[0] = d; c->r[4] += 8;\n"},
			// memcmp / strcmp (MSVC returns -1, 0 or 1) and strlen
			{0x140e7fa20ull, "\x48\x2b\xd1\x49\x83\xf8\x08", 7,                      // sub rdx,rcx; cmp r8,8
			 "\tint r_ = memcmp((const void*)(uintptr_t)c->r[1], (const void*)(uintptr_t)c->r[2], (size_t)c->r[8]);\n\tc->r[0] = (uint64_t)(int64_t)(r_ < 0 ? -1 : r_ > 0);\n\tc->r[4] += 8;\n"},
			{0x140e80a70ull, "\x48\x2b\xd1\xf6\xc1\x07", 6,                              // sub rdx,rcx; test cl,7
			 "\tint r_ = strcmp((const char*)(uintptr_t)c->r[1], (const char*)(uintptr_t)c->r[2]);\n\tc->r[0] = (uint64_t)(uint32_t)(r_ < 0 ? -1 : r_ > 0);\n\tc->r[4] += 8;\n"},
			{0x140e86490ull, "\x48\x8b\xc1\x48\xf7\xd9\x48\xa9\x07\x00\x00\x00", 12,  // mov rax,rcx; neg rcx; test rax,7
			 "\tc->r[0] = (uint64_t)strlen((const char*)(uintptr_t)c->r[1]);\n\tc->r[4] += 8;\n"},
			// the game's chunked array (64-byte items, chunks in a list): item i, walking the chunks by recursion, one
			// call per chunk. The loops over all items (each one found from the first chunk) made it the main thread's
			// top function in the long frames; here the walk is a loop.
			{0x141485ba0ull, "\x48\x83\xec\x28\x48\x85\xd2\x78\x22\x4c\x8b\x09\x49\x3b\xd1\x72\x1a\x48\x8b\x41\x10", 21,
			 // A loop over all items (UI tree, on the render thread in the long frames) finds each from the first chunk:
			 // the chunk found last is remembered per thread and used again while it still holds (same head, same
			 // chunk and predecessor with the same bases and links, the item between their bases).
			 "\tuint64_t head = c->r[1], i = c->r[2], ch = head;\n"
			 "\tstruct Memo { uint64_t head, headBase, headNext, chunk, chunkBase, chunkNext, prev, prevBase; };\n"
			 "\tstatic thread_local Memo m = {};\n"
			 "\t#define W3LD(a) (*(const uint64_t*)(uintptr_t)(a))\n"
			 "\tif ((int64_t)i >= 0 && m.head == head && head && W3LD(head) == m.headBase && W3LD(head + 8) == m.headNext &&\n"
			 "\t\tW3LD(m.chunk) == m.chunkBase && W3LD(m.chunk + 8) == m.chunkNext && i >= m.chunkBase &&\n"
			 "\t\t(m.prev == 0 ? m.chunk == head : (W3LD(m.prev) == m.prevBase && W3LD(m.prev + 8) == m.chunk && i < m.prevBase)))\n"
			 "\t{\n"
			 "\t\tuint64_t k = (uint64_t)(uint32_t)i - m.chunkBase;\n"
			 "\t\tc->r[9] = m.chunkBase; c->r[8] = k << 6; c->r[1] = m.chunk;\n"
			 "\t\tc->r[0] = W3LD(m.chunk + 16) + 16 + (k << 6);\n"
			 "\t\tc->r[4] += 8;\n\t\treturn;\n"
			 "\t}\n"
			 "\tuint64_t prev = 0;\n"
			 "\tfor (;;)\n\t{\n"
			 "\t\tif ((int64_t)i >= 0)\n\t\t{\n"
			 "\t\t\tuint64_t base = W3LD(ch);\n"
			 "\t\t\tc->r[9] = base;\n"
			 "\t\t\tif (i >= base)\n\t\t\t{\n"
			 "\t\t\t\tuint64_t k = (uint64_t)(uint32_t)i - base;\n"
			 "\t\t\t\tc->r[8] = k << 6; c->r[1] = ch;\n"
			 "\t\t\t\tc->r[0] = W3LD(ch + 16) + 16 + (k << 6);\n"
			 "\t\t\t\tm = {head, W3LD(head), W3LD(head + 8), ch, base, W3LD(ch + 8), prev, prev ? W3LD(prev) : 0};\n"
			 "\t\t\t\tbreak;\n\t\t\t}\n\t\t}\n"
			 "\t\tprev = ch;\n"
			 "\t\tch = W3LD(ch + 8);\n"
			 "\t}\n\t#undef W3LD\n\tc->r[4] += 8;\n"},
		};
		for (auto& f : crt)
			if (entry == f.addr && bytesAt(entry, f.len) == std::string(f.sig, f.len))
				res.code = pre + "void " + fn(entry) + "(CPU* c)\n{\n" + f.body + "}\n";
	}
	return res;
}
}
