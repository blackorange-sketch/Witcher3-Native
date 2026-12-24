#include "dxbcfix64.h"

#include <cstring>
#include <utility>
#include <vector>

namespace dxbcfix
{
namespace
{
using Tokens = std::vector<uint32_t>;
uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

// ---- the container ----
struct Chunk { uint32_t tag; std::string data; };
constexpr uint32_t tag(const char (&s)[5]) { return (uint32_t)(uint8_t)s[0] | (uint32_t)(uint8_t)s[1] << 8 | (uint32_t)(uint8_t)s[2] << 16 | (uint32_t)(uint8_t)s[3] << 24; }
uint32_t u32(const std::string& s, size_t at) { uint32_t v = 0; if (at + 4 <= s.size()) memcpy(&v, s.data() + at, 4); return v; }

bool split(const std::string& in, std::vector<Chunk>& out)
{
	if (in.size() < 32 || memcmp(in.data(), "DXBC", 4) || u32(in, 24) != in.size()) return false;
	uint32_t n = u32(in, 28);
	if (n > 32) return false;
	for (uint32_t i = 0; i < n; i++)
	{
		uint32_t at = u32(in, 32 + 4 * i);
		if (at + 8ull > in.size() || at + 8ull + u32(in, at + 4) > in.size()) return false;
		out.push_back({u32(in, at), in.substr(at + 8, u32(in, at + 4))});
	}
	return true;
}

// MD5 with the container's own way of ending (the bit count first, 2n|1 last)
struct Md5
{
	uint32_t s[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
	void block(const uint8_t* p)
	{
		static const uint32_t k[64] = {0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
			0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8, 0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
			0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
			0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
		static const uint8_t r[16] = {7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};
		uint32_t w[16], a = s[0], b = s[1], c = s[2], d = s[3];
		memcpy(w, p, 64);
		for (int i = 0; i < 64; i++)
		{
			uint32_t f, g;
			if (i < 16) { f = (b & c) | (~b & d); g = i; }
			else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
			else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
			else { f = c ^ (b | ~d); g = (7 * i) & 15; }
			uint32_t t = a + f + k[i] + w[g];
			int n = r[(i / 16) * 4 + (i & 3)];
			a = d; d = c; c = b; b += t << n | t >> (32 - n);
		}
		s[0] += a; s[1] += b; s[2] += c; s[3] += d;
	}
};
void sign(std::string& file)
{
	const uint8_t* p = (const uint8_t*)file.data() + 20;
	size_t n = file.size() - 20, whole = n / 64 * 64, rest = n - whole;
	Md5 m;
	for (size_t i = 0; i < whole; i += 64) m.block(p + i);
	uint32_t a = (uint32_t)n * 8, b = (uint32_t)n * 2 | 1;
	uint8_t last[128] = {};
	if (rest >= 56)
	{
		memcpy(last, p + whole, rest);
		last[rest] = 0x80;
		m.block(last);
		memset(last, 0, 64);
		memcpy(last, &a, 4);
	}
	else
	{
		memcpy(last, &a, 4);
		memcpy(last + 4, p + whole, rest);
		last[4 + rest] = 0x80;
	}
	memcpy(last + 60, &b, 4);
	m.block(last);
	memcpy(&file[4], m.s, 16);
}
std::string join(const std::vector<Chunk>& chunks)
{
	std::string f("DXBC");
	auto put = [&](uint32_t v) { f.append((const char*)&v, 4); };
	for (int i = 0; i < 4; i++) put(0);
	put(1);
	uint32_t at = 32 + 4 * (uint32_t)chunks.size(), size = at;
	for (auto& c : chunks) size += 8 + (uint32_t)c.data.size();
	put(size);
	put((uint32_t)chunks.size());
	for (auto& c : chunks) { put(at); at += 8 + (uint32_t)c.data.size(); }
	for (auto& c : chunks) { put(c.tag); put((uint32_t)c.data.size()); f += c.data; }
	sign(f);
	return f;
}

// ---- the program ----
enum Op : uint32_t
{
	ADD = 0, AND = 1, DIV = 14, DP4 = 17, ELSE = 18, ENDIF = 21, FRC = 26, FTOI = 27, IF = 31, IEQ = 32, ILT = 34, LD = 45, LT = 49, MAD = 50, CUSTOMDATA = 53, MOV = 54, MOVC = 55, MUL = 56,
	RESINFO = 61, RET = 62, ROUND_Z = 67, SAMPLE = 69, SAMPLE_C_LZ = 71, SAMPLE_L = 72, MAX = 52, SAMPLE_D = 73, DCL_RESOURCE = 88, DCL_CB = 89, DCL_SAMPLER = 90, DCL_INPUT = 95, DCL_INPUT_PS = 98, DCL_OUTPUT = 101, DCL_OUTPUT_SIV = 103, DCL_TEMPS = 104,
	DCL_GLOBAL_FLAGS = 106, EQ = 24, DCL_CP_COUNT = 147, DCL_TESS_DOMAIN = 149, IADD = 30, IMAD = 35, ISHL = 41, SINCOS = 77, USHR = 85, UTOF = 86, BFREV = 141,
	DCL_THREAD_GROUP = 155, DCL_UAV_TYPED = 156, DCL_TGSM_STRUCTURED = 160, STORE_UAV_TYPED = 164, LD_STRUCTURED = 167, STORE_STRUCTURED = 168, SYNC = 190,
};
enum : uint32_t { T_TEMP = 0, T_INPUT = 1, T_IMM = 4, T_RESOURCE = 7, T_CONTROL_POINT = 25, T_PATCH_CONSTANT = 27, T_DOMAIN = 28 };

struct Ins { uint32_t op; Tokens t; };
bool parse(const std::string& chunk, uint32_t& version, std::vector<Ins>& out)
{
	Tokens t(chunk.size() / 4);
	memcpy(t.data(), chunk.data(), t.size() * 4);
	if (t.size() < 2 || t[1] > t.size()) return false;
	version = t[0];
	for (size_t i = 2, end = t[1]; i < end;)
	{
		uint32_t op = t[i] & 0x7ff, n = op == CUSTOMDATA ? (i + 1 < end ? t[i + 1] : 0) : t[i] >> 24 & 0x7f;
		if (!n || i + n > end) return false;
		out.push_back({op, Tokens(t.begin() + i, t.begin() + i + n)});
		i += n;
	}
	return true;
}
std::string assemble(uint32_t version, const std::vector<Ins>& code)
{
	Tokens t{version, 0};
	for (auto& i : code) t.insert(t.end(), i.t.begin(), i.t.end());
	t[1] = (uint32_t)t.size();
	return std::string((const char*)t.data(), t.size() * 4);
}

// An operand: where it is in the instruction, its kind, registers and components
struct Operand { size_t at = 0, len = 0; uint32_t token = 0, type = 0, dim = 0, index[3] = {}; bool plain = true; };
bool operand(const Tokens& t, size_t at, Operand& o)
{
	if (at >= t.size()) return false;
	o = {};
	o.at = at;
	uint32_t k = o.token = t[at++];
	o.type = k >> 12 & 0xff;
	for (bool more = k >> 31; more;) { if (at >= t.size()) return false; more = t[at++] >> 31; }
	if (o.type == T_IMM || o.type == 5) at += ((k & 3) == 2 ? 4 : 1) * (o.type == 5 ? 2 : 1);
	o.dim = k >> 20 & 3;
	for (uint32_t d = 0; d < o.dim; d++)
	{
		uint32_t rep = k >> (22 + 3 * d) & 7;
		if (rep == 0 || rep == 3) { if (at >= t.size()) return false; o.index[d] = t[at++]; }
		if (rep == 1 || rep == 4) return false;
		if (rep == 2 || rep == 3)
		{
			o.plain = false;
			Operand rel;
			if (!operand(t, at, rel)) return false;
			at = rel.at + rel.len;
		}
	}
	if (at > t.size()) return false;
	o.len = at - o.at;
	return true;
}
size_t firstOperand(const Tokens& t)
{
	size_t i = 0;
	for (bool more = t[i++] >> 31; more && i < t.size();) more = t[i++] >> 31;
	return i;
}
bool operands(const Ins& i, std::vector<Operand>& out)
{
	out.clear();
	for (size_t at = firstOperand(i.t); at < i.t.size();)
	{
		Operand o;
		if (!operand(i.t, at, o)) return false;
		out.push_back(o);
		at = o.at + o.len;
	}
	return true;
}
uint32_t maskOf(const Operand& o) { return o.token >> 4 & 15; }

// writing: a register and some of its components
struct Reg { uint32_t type, index; };
void dst(Tokens& t, Reg r, uint32_t mask) { t.push_back(2 | mask << 4 | r.type << 12 | 1 << 20); t.push_back(r.index); }
void src(Tokens& t, Reg r, const char* sw, bool neg = false)
{
	uint32_t s = 0;
	for (int i = 0; i < 4; i++) s |= (uint32_t)(strchr("xyzw", sw[i]) - "xyzw") << (2 * i);
	t.push_back(2 | 1 << 2 | s << 4 | r.type << 12 | 1 << 20 | (neg ? 1u << 31 : 0));
	if (neg) t.push_back(0x41);
	t.push_back(r.index);
}
void imm(Tokens& t, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { t.push_back(2 | 1 << 2 | 0xe4 << 4 | T_IMM << 12); t.insert(t.end(), {a, b, c, d}); }
void immf(Tokens& t, float a, float b, float c, float d) { imm(t, bits(a), bits(b), bits(c), bits(d)); }
template <class F> Ins ins(uint32_t op, F fill, uint32_t flags = 0)
{
	Tokens t{op | flags};
	fill(t);
	t[0] |= (uint32_t)t.size() << 24;
	return {op, t};
}
Ins simple(uint32_t op) { return {op, {op | 1u << 24}}; }
constexpr uint32_t kNonZero = 1u << 18;
Reg temp(uint32_t i) { return {T_TEMP, i}; }
const char* const splat[] = {"xxxx", "yyyy", "zzzz", "wwww"};
}

uint64_t hash(const void* p, size_t n)
{
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t*)p)[i]) * 1099511628211ull;
	return h;
}

bool mergeTerrainCells(const std::string& in, std::string& out, float least)
{
	std::vector<Chunk> chunks;
	if (!split(in, chunks)) return false;
	for (Chunk& ch : chunks)
	{
		if (ch.tag != tag("SHEX") && ch.tag != tag("SHDR")) continue;
		uint32_t version;
		std::vector<Ins> code;
		if (!parse(ch.data, version, code) || version >> 16 != 0) return false;

		// the shape: 4 loads of one cell each into x, y, z, w of a register; then the bilinear weights
		// (frc, 1 - f, and three multiplications); then 32 samples: 2 a cell, then 6 a cell
		std::vector<size_t> samples;
		size_t temps = 0, lastLoad = 0, weights = 0;
		uint32_t cells = ~0u, loads = 0;
		struct { Reg r; int c; } w[4] = {};
		std::vector<Operand> o, p, q, r;
		for (size_t i = 0; i < code.size(); i++)
		{
			if (code[i].op == DCL_TEMPS) temps = i;
			if (code[i].op == SAMPLE_D) samples.push_back(i);
			if (code[i].op == LD && loads < 4)
			{
				if (!operands(code[i], o) || o.size() != 3 || o[0].type != T_TEMP || o[2].index[0] != 5 || maskOf(o[0]) != 1u << loads) return false;
				if (loads && o[0].index[0] != cells) return false;
				cells = o[0].index[0];
				loads++;
				lastLoad = i;
			}
			if (code[i].op == FRC && loads == 4 && !weights)
			{
				if (i + 4 >= code.size() || code[i + 1].op != ADD || code[i + 2].op != MUL || code[i + 3].op != MUL || code[i + 4].op != MUL) return false;
				if (!operands(code[i], o) || !operands(code[i + 2], p) || !operands(code[i + 3], q) || !operands(code[i + 4], r)) return false;
				uint32_t f = o[0].index[0];
				auto one = [](const Operand& d) { uint32_t m = maskOf(d); return m == 1 ? 0 : m == 2 ? 1 : m == 4 ? 2 : m == 8 ? 3 : -1; };
				if (maskOf(o[0]) != 3 || q[0].index[0] != f || maskOf(q[0]) != 12 || one(p[0]) < 0 || one(r[0]) < 0) return false;
				w[0] = {temp(p[0].index[0]), one(p[0])};
				w[1] = {temp(f), 2};
				w[2] = {temp(f), 3};
				w[3] = {temp(r[0].index[0]), one(r[0])};
				weights = i + 4;
			}
		}
		if (loads != 4 || !weights || samples.size() != 32 || samples[0] < weights || !temps) return false;

		uint32_t n = code[temps].t[1];
		code[temps].t[1] = n + 4;
		Reg cell = temp(n), W = temp(n + 1), same = temp(n + 2), on = temp(n + 3);
		std::vector<Ins> res;
		size_t s = 0;
		for (size_t i = 0; i < code.size(); i++)
		{
			if (code[i].op == SAMPLE_D)
			{
				int c = s < 8 ? (int)s / 2 : (int)(s - 8) / 6;
				s++;
				operands(code[i], o);
				res.push_back(ins(IF, [&](Tokens& t) { src(t, on, splat[c]); }, kNonZero));
				res.push_back(code[i]);
				res.push_back(simple(ELSE));
				res.push_back(ins(MOV, [&](Tokens& t) { dst(t, {o[0].type, o[0].index[0]}, maskOf(o[0])); imm(t, 0, 0, 0, 0); }));
				res.push_back(simple(ENDIF));
				continue;
			}
			res.push_back(code[i]);
			if (i == lastLoad) res.push_back(ins(MOV, [&](Tokens& t) { dst(t, cell, 15); src(t, temp(cells), "xyzw"); }));
			if (i != weights) continue;
			for (int c = 0; c < 4; c++) res.push_back(ins(MOV, [&](Tokens& t) { dst(t, W, 1u << c); src(t, w[c].r, splat[w[c].c]); }));
			// cell c takes over the weights of the later cells equal to it
			for (int c = 0; c < 3; c++)
			{
				uint32_t later = 15u & ~((2u << c) - 1);
				res.push_back(ins(IEQ, [&](Tokens& t) { dst(t, same, 15); src(t, cell, "xyzw"); src(t, cell, splat[c]); }));
				// same & W of the later cells, summed up
				res.push_back(ins(AND, [&](Tokens& t) { dst(t, on, 15); src(t, same, "xyzw"); src(t, W, "xyzw"); }));
				res.push_back(ins(DP4, [&](Tokens& t) { dst(t, on, 1); src(t, on, "xyzw"); immf(t, later & 1, later >> 1 & 1, later >> 2 & 1, later >> 3 & 1); }));
				res.push_back(ins(ADD, [&](Tokens& t) { dst(t, W, 1u << c); src(t, W, splat[c]); src(t, on, "xxxx"); }));
				res.push_back(ins(MOVC, [&](Tokens& t) { dst(t, W, later); src(t, same, "xyzw"); imm(t, 0, 0, 0, 0); src(t, W, "xyzw"); }));
			}
			// next to nothing is nothing; the rest sums up to 1 again
			res.push_back(ins(LT, [&](Tokens& t) { dst(t, on, 15); immf(t, least, least, least, least); src(t, W, "xyzw"); }));
			res.push_back(ins(AND, [&](Tokens& t) { dst(t, W, 15); src(t, on, "xyzw"); src(t, W, "xyzw"); }));
			res.push_back(ins(DP4, [&](Tokens& t) { dst(t, same, 1); src(t, W, "xyzw"); immf(t, 1, 1, 1, 1); }));
			res.push_back(ins(DIV, [&](Tokens& t) { dst(t, W, 15); src(t, W, "xyzw"); src(t, same, "xxxx"); }));
			for (int c = 0; c < 4; c++) res.push_back(ins(MOV, [&](Tokens& t) { dst(t, w[c].r, 1u << w[c].c); src(t, W, splat[c]); }));
		}
		ch.data = assemble(version, res);
		out = join(chunks);
		return true;
	}
	return false;
}

bool earlyShadowFilter(const std::string& in, std::string& out)
{
	std::vector<Chunk> chunks;
	if (!split(in, chunks)) return false;
	for (Chunk& ch : chunks)
	{
		if (ch.tag != tag("SHEX")) continue;
		uint32_t version;
		std::vector<Ins> code;
		if (!parse(ch.data, version, code) || version >> 16 != 0) return false;
		size_t temps = 0;
		for (size_t i = 0; i < code.size(); i++) if (code[i].op == DCL_TEMPS) temps = i;
		if (!temps) return false;
		uint32_t n = code[temps].t[1], found = 0;
		code[temps].t[1] = n + 1;
		Reg test = temp(n);

		std::vector<Ins> res(code.begin(), code.begin() + temps + 1);
		std::vector<Operand> o, q;
		for (size_t i = temps + 1; i < code.size();)
		{
			if (code[i].op != SAMPLE_C_LZ) { res.push_back(code[i++]); continue; }
			// the middle sample into the sum; then for each of the others: the depth (mad), the place (mad: register,
			// radius * offset + middle), once its layer (mov), the sample, the addition
			if (!operands(code[i], o) || o[0].type != T_TEMP) return false;
			uint32_t sum = o[0].index[0], sumMask = maskOf(o[0]);
			struct Tap { size_t at, len; float x, y; };
			std::vector<Tap> taps;
			std::vector<Ins> layer;
			size_t at = i + 1;
			while (at + 4 < code.size() && code[at].op == MAD && code[at + 1].op == MAD)
			{
				size_t s = at + 2;
				if (code[s].op == MOV && taps.empty()) { layer.push_back(code[s]); s++; }
				if (code[s].op != SAMPLE_C_LZ || code[s + 1].op != ADD || !operands(code[at + 1], q) || q.size() != 4 || q[2].type != T_IMM || q[2].len != 5) return false;
				Tap t{at, s + 2 - at, 0, 0};
				memcpy(&t.x, &code[at + 1].t[q[2].at + 1], 4);
				memcpy(&t.y, &code[at + 1].t[q[2].at + 2], 4);
				taps.push_back(t);
				at = s + 2;
			}
			if ((taps.size() != 12 && taps.size() != 26) || layer.size() != 1) return false;
			auto emit = [&](const Tap& t) { for (size_t k = t.at; k < t.at + t.len; k++) if (code[k].op != MOV) res.push_back(code[k]); };
			// the last one stays last: it reuses registers and leaves the sum where the code after it looks
			Tap last = taps.back();
			taps.pop_back();
			size_t firsts = taps.size() > 20 ? 7 : 5;
			std::vector<Tap> chosen;
			while (chosen.size() < firsts)
			{
				size_t best = 0;
				float far = -1;
				for (size_t k = 0; k < taps.size(); k++)
				{
					float d = chosen.empty() ? taps[k].x * taps[k].x + taps[k].y * taps[k].y : 100;
					for (const Tap& c : chosen) { float dx = taps[k].x - c.x, dy = taps[k].y - c.y; d = dx * dx + dy * dy < d ? dx * dx + dy * dy : d; }
					if (d > far) { far = d; best = k; }
				}
				chosen.push_back(taps[best]);
				taps.erase(taps.begin() + best);
			}
			// each adds to the same sum
			for (const auto* v : {&chosen, &taps})
				for (const Tap& t : *v) { if (!operands(code[t.at + t.len - 1], q) || q[0].index[0] != sum || maskOf(q[0]) != sumMask) return false; }
			if (!operands(code[last.at + last.len - 1], q) || q[0].type != T_TEMP) return false;
			Reg end = temp(q[0].index[0]);
			uint32_t endMask = maskOf(q[0]);
			int c = 0;
			while (!(sumMask >> c & 1)) c++;

			res.push_back(code[i]);
			for (auto& l : layer) res.push_back(l);
			for (const Tap& t : chosen) emit(t);
			float k = (float)(firsts + 1), all = (float)(taps.size() + firsts + 2);
			// 0 < sum < k: they do not agree
			res.push_back(ins(LT, [&](Tokens& t) { dst(t, test, 1); immf(t, .001f, .001f, .001f, .001f); src(t, temp(sum), splat[c]); }));
			res.push_back(ins(LT, [&](Tokens& t) { dst(t, test, 2); src(t, temp(sum), splat[c]); immf(t, k - .001f, k - .001f, k - .001f, k - .001f); }));
			res.push_back(ins(AND, [&](Tokens& t) { dst(t, test, 1); src(t, test, "xxxx"); src(t, test, "yyyy"); }));
			res.push_back(ins(IF, [&](Tokens& t) { src(t, test, "xxxx"); }, kNonZero));
			for (const Tap& t : taps) emit(t);
			emit(last);
			res.push_back(simple(ELSE));
			res.push_back(ins(MUL, [&](Tokens& t) { dst(t, end, endMask); src(t, temp(sum), splat[c]); immf(t, all / k, all / k, all / k, all / k); }));
			res.push_back(simple(ENDIF));
			found++;
			i = at;
		}
		if (found != 2) return false;
		ch.data = assemble(version, res);
		out = join(chunks);
		return true;
	}
	return false;
}

bool terrainVertexShader(const std::string& ds, bool holes, std::string& out)
{
	std::vector<Chunk> chunks, made;
	if (!split(ds, chunks)) return false;
	uint32_t version = 0;
	std::vector<Ins> code;
	std::string osgn;
	for (Chunk& c : chunks)
	{
		if (c.tag == tag("SHEX") && !parse(c.data, version, code)) return false;
		if (c.tag == tag("OSGN")) osgn = c.data;
	}
	if (code.empty() || osgn.empty() || version >> 16 != 4) return false;

	std::vector<Ins> decl, body;
	uint32_t temps = 0;
	std::vector<Operand> o;
	std::vector<Reg> outputs;   // the declared components (as type) and the register
	bool t2 = false;
	for (Ins& i : code)
	{
		switch (i.op)
		{
		case DCL_CP_COUNT: if ((i.t[0] >> 11 & 63) != 1) return false; continue;
		case DCL_TESS_DOMAIN: if ((i.t[0] >> 11 & 3) != 3) return false; continue;   // quads
		case DCL_INPUT: continue;
		case DCL_TEMPS: temps = i.t[1]; continue;
		case DCL_OUTPUT: case DCL_OUTPUT_SIV: outputs.push_back({i.t[1] >> 4 & 15, i.t[2]}); decl.push_back(i); continue;
		case DCL_RESOURCE: if (i.t[2] == 2) t2 = true; decl.push_back(i); continue;
		case DCL_GLOBAL_FLAGS: case DCL_CB: case DCL_SAMPLER: decl.push_back(i); continue;
		}
		body.push_back(i);
	}
	if (!temps || t2 || outputs.empty()) return false;
	Reg patch = temp(temps), a = temp(temps + 1), b = temp(temps + 2), d = temp(temps + 3);
	Reg pos{T_INPUT, 0}, size{T_INPUT, 1}, bias{T_INPUT, 2}, domain{T_INPUT, 3};

	auto input = [&](uint32_t reg, uint32_t mask) { decl.push_back(ins(DCL_INPUT, [&](Tokens& t) { dst(t, {T_INPUT, reg}, mask); })); };
	// texture2darray(float x4), as the hull shader's t2
	decl.push_back(ins(DCL_RESOURCE, [&](Tokens& t) { t.push_back(T_RESOURCE << 12 | 1 << 20); t.push_back(2); t.push_back(0x5555); }, 8u << 11));
	input(0, 3); input(1, 1); input(2, 7); input(3, 3);
	decl.push_back({DCL_TEMPS, {DCL_TEMPS | 2u << 24, temps + 4}});

	std::vector<Ins> res = decl;
	auto put = [&](Ins i) { res.push_back(std::move(i)); };
	auto res_ = [&](Tokens& t, uint32_t slot) { t.push_back(2 | 1 << 2 | 0xe4 << 4 | T_RESOURCE << 12 | 1 << 20); t.push_back(slot); };
	// the vertex shader: the corner, half the block's size, the clipmap level (whole, as the hull shader passes it on)
	put(ins(MAD, [&](Tokens& t) { dst(t, patch, 3); src(t, pos, "xyxx"); src(t, size, "xxxx"); src(t, bias, "xyxx"); }));
	put(ins(MUL, [&](Tokens& t) { dst(t, patch, 4); src(t, size, "xxxx"); immf(t, .5f, .5f, .5f, .5f); }));
	put(ins(ROUND_Z, [&](Tokens& t) { dst(t, patch, 8); src(t, bias, "zzzz"); }));
	// the hull shader's choice of patches, for the levels below 5: w of its map t2 at the patch's centre tells holes
	put(ins(FTOI, [&](Tokens& t) { dst(t, a, 4); src(t, bias, "zzzz"); }));
	put(ins(ILT, [&](Tokens& t) { dst(t, b, 1); src(t, a, "zzzz"); imm(t, 5, 5, 5, 5); }));
	put(ins(IF, [&](Tokens& t) { src(t, b, "xxxx"); }, kNonZero));
	put(ins(MOV, [&](Tokens& t) { dst(t, d, 14); imm(t, 0, 0, 0, 0); }));
	put(ins(MOV, [&](Tokens& t) { dst(t, d, 1); src(t, a, "zzzz"); }));
	put(ins(LD, [&](Tokens& t) { dst(t, b, 15); src(t, d, "xyzw"); res_(t, 3); }));                       // the level's rectangle
	put(ins(ADD, [&](Tokens& t) { dst(t, b, 12); src(t, b, "xxxy", true); src(t, b, "zzzw"); }));
	put(ins(MAD, [&](Tokens& t) { dst(t, d, 3); src(t, patch, "zzzz"); immf(t, .5f, .5f, 0, 0); src(t, patch, "xyxx"); }));
	put(ins(ADD, [&](Tokens& t) { dst(t, d, 3); src(t, d, "xyxx"); src(t, b, "xyxx", true); }));
	put(ins(DIV, [&](Tokens& t) { dst(t, d, 3); src(t, d, "xyxx"); src(t, b, "zwzz"); }));
	put(ins(RESINFO, [&](Tokens& t) { dst(t, b, 3); imm(t, 0, 0, 0, 0); t[t.size() - 5] = 1 | T_IMM << 12; t.resize(t.size() - 3); res_(t, 2); }));
	put(ins(MUL, [&](Tokens& t) { dst(t, d, 3); src(t, b, "xyxx"); t.push_back(2 | 1 << 2 | 0x04 << 4 | T_TEMP << 12 | 1 << 20 | 1u << 31); t.push_back(0x81); t.push_back(d.index); }));   // |d.xyxx|
	put(ins(FTOI, [&](Tokens& t) { dst(t, a, 3); src(t, d, "xyxx"); }));
	put(ins(MOV, [&](Tokens& t) { dst(t, a, 8); imm(t, 0, 0, 0, 0); }));
	put(ins(LD, [&](Tokens& t) { dst(t, b, 15); src(t, a, "xyzw"); res_(t, 2); }));
	if (holes) put(ins(EQ, [&](Tokens& t) { dst(t, b, 1); src(t, b, "wwww"); immf(t, 0, 0, 0, 0); }));
	else put(ins(LT, [&](Tokens& t) { dst(t, b, 1); immf(t, 0, 0, 0, 0); src(t, b, "wwww"); }));
	put(ins(IF, [&](Tokens& t) { src(t, b, "xxxx"); }, kNonZero));
	for (Reg r : outputs) put(ins(MOV, [&](Tokens& t) { dst(t, {2, r.index}, r.type); imm(t, 0, 0, 0, 0); }));   // no area: not drawn
	put(simple(RET));
	put(simple(ENDIF));
	put(simple(ENDIF));

	// the domain shader, with its inputs from here
	for (Ins& i : body)
	{
		if (i.op == CUSTOMDATA) { res.push_back(i); continue; }
		if (!operands(i, o)) return false;
		size_t head = firstOperand(i.t);
		Tokens t(i.t.begin(), i.t.begin() + head);
		size_t at = head;
		for (Operand& x : o)
		{
			if (x.type == T_DOMAIN || x.type == T_PATCH_CONSTANT || x.type == T_CONTROL_POINT)
			{
				if (!x.plain || (x.token & 3) != 2) return false;
				uint32_t type = T_TEMP, reg = patch.index, keep = x.token & 0x80000ffcu;
				if (x.type == T_DOMAIN) { type = T_INPUT; reg = domain.index; }
				else if (x.type == T_PATCH_CONSTANT)
				{
					// only the level (y of register 0): w of ours
					if (x.dim != 1 || x.index[0] != 0 || (x.token >> 2 & 3) == 0) return false;
					uint32_t mode = x.token >> 2 & 3;
					if (mode == 1 && (x.token >> 4 & 0xff) != 0x55) return false;
					if (mode == 2 && (x.token >> 4 & 3) != 1) return false;
					keep = (x.token & 0x80000000u) | mode << 2 | (mode == 1 ? 0xffu : 3u) << 4;
				}
				else if (x.dim != 2 || x.index[0] != 0 || x.index[1] != 0) return false;
				t.push_back(2 | keep | type << 12 | 1 << 20);
				if (x.token >> 31) t.push_back(i.t[x.at + 1]);
				t.push_back(reg);
			}
			else t.insert(t.end(), i.t.begin() + x.at, i.t.begin() + x.at + x.len);
			at = x.at + x.len;
		}
		if (at != i.t.size() || t.size() > 127) return false;
		t[0] = (t[0] & ~(0x7fu << 24)) | (uint32_t)t.size() << 24;
		res.push_back({i.op, t});
	}

	// the inputs' signature: name, index, system value, type (3: float), register, mask, used mask
	std::string isgn;
	{
		const struct { const char* name; uint32_t mask; } e[] = {{"POSITION", 3}, {"TESS_PATCH_SIZE", 1}, {"TESS_PATCH_BIAS", 7}, {"TESS_DOMAIN", 3}};
		auto put32 = [&](uint32_t v) { isgn.append((const char*)&v, 4); };
		put32(4); put32(8);
		uint32_t at = 8 + 4 * 24;
		for (uint32_t i = 0; i < 4; i++) { put32(at); put32(0); put32(0); put32(3); put32(i); put32(e[i].mask | e[i].mask << 8); at += (uint32_t)strlen(e[i].name) + 1; }
		for (auto& x : e) isgn.append(x.name, strlen(x.name) + 1);
		while (isgn.size() & 3) isgn.push_back((char)0xab);
	}
	made.push_back({tag("ISGN"), isgn});
	made.push_back({tag("OSGN"), osgn});
	made.push_back({tag("SHEX"), assemble(1u << 16 | (version & 0xffff), res)});
	out = join(made);
	return true;
}

void terrainGrid(const float corners[8], std::vector<float>& v, std::vector<uint16_t>& ix)
{
	v.clear(); ix.clear();
	for (int p = 0; p < 4; p++)
	{
		for (int i = 0; i < 9; i++) v.insert(v.end(), {corners[2 * p], corners[2 * p + 1], (i % 3) * .5f, (i / 3) * .5f});
		static const uint8_t ring[8] = {0, 1, 2, 5, 8, 7, 6, 3};
		for (int i = 0; i < 8; i++) for (int k : {4, (int)ring[(i + 1) & 7], (int)ring[i]}) ix.push_back((uint16_t)(9 * p + k));
	}
}

std::string waveTransform(bool columns)
{
	std::vector<Ins> code;
	auto put = [&](Ins i) { code.push_back(std::move(i)); };
	auto op = [&](uint32_t o, Reg d, uint32_t mask, auto... rest) { put(ins(o, [&](Tokens& t) { dst(t, d, mask); (rest(t), ...); })); };
	auto r = [](Reg x, const char* sw, bool neg = false) { return [=](Tokens& t) { src(t, x, sw, neg); }; };
	auto i4 = [](uint32_t a) { return [=](Tokens& t) { imm(t, a, a, a, a); }; };
	auto f4 = [](float a, float b, float c, float d) { return [=](Tokens& t) { immf(t, a, b, c, d); }; };
	auto shared = [](Tokens& t, bool write) { t.push_back(write ? 0x0011f032u : 0x0011fe46u); t.push_back(0); };

	const Reg ids = temp(0), tmp = temp(1), w1 = temp(2), w2 = temp(3), w4 = temp(4), at = temp(5), mul = temp(6);   // v0..v7: 8..15
	auto v = [](int i) { return temp(8 + i); };
	put({DCL_GLOBAL_FLAGS, {DCL_GLOBAL_FLAGS | 1u << 24 | 1u << 11}});
	put({DCL_RESOURCE, {0x04001858u, 0x00107000u, 0, 0x5555}});
	put({DCL_UAV_TYPED, {0x0400189cu, 0x0011e000u, 4, 0x5555}});
	put({DCL_INPUT, {0x0200005fu, 0x00021022u}});      // vThreadGroupID.y
	put({DCL_INPUT, {0x0200005fu, 0x00022032u}});      // vThreadIDInGroup.xy
	put({DCL_TEMPS, {DCL_TEMPS | 2u << 24, 16}});
	put({DCL_TGSM_STRUCTURED, {0x050000a0u, 0x0011f000u, 0, 8, 1024}});
	put({DCL_THREAD_GROUP, {0x0400009bu, 64, 2, 1}});
	auto sync = [&] { put({SYNC, {0x010018beu}}); };

	// ids: x the butterfly, y the row on the screen, z the row's place in shared memory
	op(MOV, ids, 1, [](Tokens& t) { t.push_back(0x0002200au); });
	op(IMAD, ids, 2, [](Tokens& t) { t.push_back(0x0002101au); }, i4(2), [](Tokens& t) { t.push_back(0x0002201au); });
	op(ISHL, ids, 4, [](Tokens& t) { t.push_back(0x0002201au); }, i4(9));

	for (int round = 0; round < 3; round++)
	{
		const uint32_t stride = 1u << (3 * round);
		// at.x: the first of the 8 elements; at.y: its place r among the round's stride
		if (round == 0) { op(ISHL, at, 1, r(ids, "xxxx"), i4(3)); }
		else if (round == 1)
		{
			op(AND, at, 2, r(ids, "xxxx"), i4(7));
			op(USHR, at, 1, r(ids, "xxxx"), i4(3));
			op(IMAD, at, 1, r(at, "xxxx"), i4(64), r(at, "yyyy"));
		}
		else op(MOV, at, 3, r(ids, "xxxx"));
		if (round) op(IADD, at, 4, r(at, "xxxx"), r(ids, "zzzz"));   // in shared memory
		for (uint32_t j = 0; j < 8; j++)
		{
			if (round == 0)
			{
				op(IADD, tmp, 1, r(at, "xxxx"), i4(j));
				op(BFREV, tmp, 1, r(tmp, "xxxx"));
				op(USHR, tmp, 1, r(tmp, "xxxx"), i4(23));
				if (columns) { op(MOV, tmp, 2, r(tmp, "xxxx")); op(MOV, tmp, 1, r(ids, "yyyy")); }
				else op(MOV, tmp, 2, r(ids, "yyyy"));
				op(MOV, tmp, 12, i4(0));
				op(LD, v(j), 3, r(tmp, "xyzw"), [](Tokens& t) { t.push_back(0x00107e46u); t.push_back(0); });
			}
			else
			{
				op(IADD, tmp, 1, r(at, "zzzz"), i4(j * stride));
				op(LD_STRUCTURED, v(j), 3, r(tmp, "xxxx"), i4(0), [&](Tokens& t) { shared(t, false); });
			}
		}
		if (round)
		{
			// exp(-i pi r / (4 stride)): the last level's twiddle; its square and fourth power are the others'
			op(UTOF, tmp, 1, r(at, "yyyy"));
			op(MUL, tmp, 1, r(tmp, "xxxx"), f4(-3.14159265358979f / (4 * stride), 0, 0, 0));
			put(ins(SINCOS, [&](Tokens& t) { dst(t, w4, 2); dst(t, w4, 1); src(t, tmp, "xxxx"); }));
			for (auto [a, b] : {std::pair{w4, w2}, std::pair{w2, w1}})
			{
				op(MUL, tmp, 3, r(a, "xxxx"), r(a, "xyxx"));
				op(MAD, b, 1, r(a, "yyyy", true), r(a, "yyyy"), r(tmp, "xxxx"));
				op(ADD, b, 2, r(tmp, "yyyy"), r(tmp, "yyyy"));
			}
		}
		for (int level = 0; level < 3; level++)
		{
			const Reg w = level == 0 ? w1 : level == 1 ? w2 : w4;
			for (int j = 0; j < 8; j++)
			{
				if (j >> level & 1) continue;
				Reg a = v(j), b = v(j + (1 << level));
				// b times the level's twiddle, then times exp(-i pi k / 2^level)
				Reg x = b;
				if (round)
				{
					op(MUL, mul, 3, r(b, "yyyy"), r(w, "yxyy"));
					op(MAD, mul, 1, r(b, "xxxx"), r(w, "xxxx"), r(mul, "xxxx", true));
					op(MAD, mul, 2, r(b, "xxxx"), r(w, "yyyy"), r(mul, "yyyy"));
					x = mul;
				}
				int eighth = (j & ((1 << level) - 1)) * (4 >> level);   // of half a turn / 4
				if (eighth == 2) { op(MOV, tmp, 1, r(x, "yyyy")); op(MOV, tmp, 2, r(x, "xxxx", true)); x = tmp; }              // -i
				else if (eighth == 1 || eighth == 3)
				{
					const float h = .707106781f, re = eighth == 1 ? h : -h, im = -h;
					op(MUL, tmp, 12, r(x, "yyyy"), f4(0, 0, -im, re));
					op(MAD, tmp, 3, r(x, "xxxx"), f4(re, im, 0, 0), r(tmp, "zwzz"));
					x = tmp;
				}
				if (x.index == b.index) { op(MOV, tmp, 3, r(b, "xyxx")); x = tmp; }
				op(ADD, b, 3, r(a, "xyxx"), r(x, "xyxx", true));
				op(ADD, a, 3, r(a, "xyxx"), r(x, "xyxx"));
			}
		}
		for (uint32_t j = 0; j < 8; j++)
		{
			if (round < 2)
			{
				op(IADD, tmp, 1, r(at, round ? "zzzz" : "xxxx"), i4(j * stride));
				if (!round) op(IADD, tmp, 1, r(tmp, "xxxx"), r(ids, "zzzz"));
				put(ins(STORE_STRUCTURED, [&](Tokens& t) { shared(t, true); src(t, tmp, "xxxx"); imm(t, 0, 0, 0, 0); src(t, v(j), "xyxx"); }));
			}
			else
			{
				op(IADD, tmp, 1, r(at, "xxxx"), i4(j * stride));
				op(MOV, tmp, 14, r(ids, "yyyy"));
				put(ins(STORE_UAV_TYPED, [&](Tokens& t) { t.push_back(0x0011e0f2u); t.push_back(4); src(t, tmp, "xyyy"); src(t, v(j), "xyxx"); }));
			}
		}
		if (round < 2) sync();
	}
	put(simple(RET));
	const std::string none("\0\0\0\0\x08\0\0\0", 8);
	return join({{tag("ISGN"), none}, {tag("OSGN"), none}, {tag("SHEX"), assemble(5u << 16 | 0x50, code)}});
}

std::string fusePasses(const std::vector<std::string>& shaders, uint32_t width, uint32_t height)
{
	if (shaders.empty() || shaders.size() > 4) return {};
	std::vector<Ins> decl, body;
	uint32_t temps = 0, version = 0;
	std::string osgn;
	// what the shaders pass on: temp 0; the place on the screen, -1..1: temp 1.xy; an input made of it: temp 2
	const Reg picture = temp(0), place = temp(1), coords = temp(2);
	const uint32_t kFirst = 3;
	enum : uint32_t { T_OUTPUT = 2, T_SAMPLER = 6, T_CB = 8 };
	for (uint32_t k = 0; k < shaders.size(); k++)
	{
		std::vector<Chunk> chunks;
		std::vector<Ins> code;
		if (!split(shaders[k], chunks)) return {};
		for (Chunk& c : chunks)
		{
			if (c.tag == tag("SHEX") && !parse(c.data, version, code)) return {};
			if (c.tag == tag("OSGN")) osgn = c.data;
		}
		if (code.empty() || version >> 16 != 0) return {};
		bool usesCoords = false;
		std::vector<Ins> part;
		std::vector<Operand> o;
		for (size_t n = 0; n < code.size(); n++)
		{
			Ins& i = code[n];
			switch (i.op)
			{
			case DCL_GLOBAL_FLAGS: continue;
			case DCL_TEMPS: temps = i.t[1] > temps ? i.t[1] : temps; continue;
			case DCL_CB: if (i.t.size() != 4 || i.t[2] != 3) return {}; i.t[2] = k; decl.push_back(i); continue;
			case DCL_RESOURCE: if (i.t[2] > 1) return {}; if (k && i.t[2] == 0) continue; i.t[2] += 2 * k; decl.push_back(i); continue;
			case DCL_SAMPLER: if (i.t[2] > 1) return {}; i.t[2] += 2 * k; decl.push_back(i); continue;
			case DCL_OUTPUT: if (i.t[2] != 0) return {}; continue;
			case DCL_INPUT_PS: if (i.t[2] != 1) return {}; usesCoords = true; continue;
			case DCL_INPUT_PS + 2: if (i.t[2] != 0) return {}; continue;                  // SV_Position
			case CUSTOMDATA: return {};
			case RET: if (n + 1 != code.size()) return {}; continue;
			}
			if (i.op >= 88 && i.op <= 106) return {};   // another declaration
			if (!operands(i, o)) return {};
			// the picture of the shader before: at hand
			size_t from = 0;
			bool own = false;
			for (const Operand& x : o) if (x.type == T_RESOURCE && x.index[0] == 0 && k) own = true;
			Tokens t;
			if (own)
			{
				if ((i.op != SAMPLE && i.op != SAMPLE_L) || o.size() < 4 || o[2].type != T_RESOURCE) return {};
				t.push_back(MOV);
				o = {o[0], o[2]};
			}
			else
			{
				from = firstOperand(i.t);
				t.assign(i.t.begin(), i.t.begin() + from);
			}
			for (Operand& x : o)
			{
				if (!x.plain) return {};
				Tokens w(i.t.begin() + x.at, i.t.begin() + x.at + x.len);
				size_t reg = x.len - x.dim;   // the first index
				if (x.type == T_TEMP) w[reg] += kFirst;
				else if (x.type == T_OUTPUT) { w[0] = (w[0] & ~(0xffu << 12)) | T_TEMP << 12; w[reg] = picture.index; }
				else if (x.type == T_INPUT && x.index[0] == 1) { w[0] = (w[0] & ~(0xffu << 12)) | T_TEMP << 12; w[reg] = coords.index; }
				else if (x.type == T_RESOURCE && own) { w[0] = (w[0] & ~(0xffu << 12)) | T_TEMP << 12; w[reg] = picture.index; }
				else if (x.type == T_RESOURCE || x.type == T_SAMPLER) w[reg] += 2 * k;
				else if (x.type == T_CB) { if (w[reg] != 3) return {}; w[reg] = k; }
				t.insert(t.end(), w.begin(), w.end());
			}
			if (t.size() > 127) return {};
			t[0] = (t[0] & ~(0x7fu << 24)) | (uint32_t)t.size() << 24;
			part.push_back({t[0] & 0x7ff, t});
			// the first picture could be one of a format without a sign: nothing below 0
			if (!k && i.op == LD) part.push_back(ins(MAX, [&](Tokens& u) { Reg r = temp(o[0].index[0] + kFirst); dst(u, r, maskOf(o[0])); src(u, r, "xyzw"); immf(u, 0, 0, 0, 0); }));
		}
		if (usesCoords)
		{
			decl.push_back({DCL_CB, {0x04000059u, 0x00208e46u, 4 + k, 2}});
			auto cb = [&](Tokens& u, uint32_t row, uint32_t sw) { u.push_back(2 | 1 << 2 | sw << 4 | T_CB << 12 | 2 << 20); u.push_back(4 + k); u.push_back(row); };
			for (uint32_t row = 0; row < 2; row++)
				body.push_back(ins(MAD, [&](Tokens& u) { dst(u, coords, row ? 12 : 3); src(u, place, row ? "xxxy" : "xyxx"); cb(u, row, row ? 0x40 : 0x04); cb(u, row, row ? 0xe0 : 0x0e); }));
		}
		for (Ins& i : part) body.push_back(std::move(i));
		if (k + 1 < shaders.size())
		{
			// what a target without a sign and alpha would keep
			body.push_back(ins(MAX, [&](Tokens& u) { dst(u, picture, 7); src(u, picture, "xyzz"); immf(u, 0, 0, 0, 0); }));
			body.push_back(ins(MOV, [&](Tokens& u) { dst(u, picture, 8); immf(u, 1, 1, 1, 1); }));
		}
	}
	std::vector<Ins> all;
	all.push_back({DCL_GLOBAL_FLAGS, {DCL_GLOBAL_FLAGS | 1u << 24 | 1u << 11}});
	for (auto& i : decl) all.push_back(i);
	all.push_back({100, {0x04002064u, 0x00101032u, 0, 1}});   // SV_Position, linear, noperspective
	all.push_back({DCL_OUTPUT, {0x03000065u, 0x001020f2u, 0}});
	all.push_back({DCL_TEMPS, {DCL_TEMPS | 2u << 24, temps + kFirst}});
	all.push_back(ins(MAD, [&](Tokens& t) { dst(t, place, 3); src(t, {T_INPUT, 0}, "xyxx"); immf(t, 2.f / width, -2.f / height, 0, 0); immf(t, -1, 1, 0, 0); }));
	for (auto& i : body) all.push_back(i);
	all.push_back(ins(MOV, [&](Tokens& t) { dst(t, {T_OUTPUT, 0}, 15); src(t, picture, "xyzw"); }));
	all.push_back(simple(RET));
	std::string isgn;
	for (uint32_t v : {1u, 8u, 32u, 0u, 1u, 3u, 0u, 0x030fu}) isgn.append((const char*)&v, 4);
	isgn.append("SV_Position\0", 12);
	return join({{tag("ISGN"), isgn}, {tag("OSGN"), osgn}, {tag("SHEX"), assemble(0x50, all)}});
}
}
