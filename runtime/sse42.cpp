// SSE4.2 PCMPISTRI (implicit-length strings, index result), as specified in the Intel SDM.
// The game's CRT uses it for its string searches (wcsstr, strstr, strrchr...): hot in menus and while loading. The
// elements are read once, and the comparisons become one bit mask per needle element: mask[i] bit k set when
// b[k] == a[i] (k within b's length); "equal any" ORs them, "equal ordered" ANDs them shifted by i.
#include "cpu64.h"

// one needle element against all of b: bit k set where b[k] == x (fixed trip count: the compiler vectorizes it)
template <int N> static inline uint32_t eqMask(const int32_t* eb, int32_t x)
{
	uint32_t m = 0;
	for (int k = 0; k < N; k++) m |= (uint32_t)(eb[k] == x) << k;
	return m;
}

template <int N, bool Sgn>
static uint32_t run(const X128* a, const X128* b, unsigned imm, uint8_t* fl)
{
	constexpr int n = N;
	int32_t ea[16], eb[16];
	for (int i = 0; i < N; i++)
	{
		if (N == 8) { ea[i] = Sgn ? (int32_t)(int16_t)a->w[i] : (int32_t)a->w[i]; eb[i] = Sgn ? (int32_t)(int16_t)b->w[i] : (int32_t)b->w[i]; }
		else { ea[i] = Sgn ? (int32_t)(int8_t)a->b[i] : (int32_t)a->b[i]; eb[i] = Sgn ? (int32_t)(int8_t)b->b[i] : (int32_t)b->b[i]; }
	}
	int la = n, lb = n;
	for (int i = 0; i < n; i++) if (ea[i] == 0) { la = i; break; }
	for (int i = 0; i < n; i++) if (eb[i] == 0) { lb = i; break; }
	const uint32_t all = (1u << n) - 1, validB = (1u << lb) - 1;
	const int agg = (imm >> 2) & 3;
	uint32_t r1 = 0;
	switch (agg)
	{
	case 0:   // equal any
		for (int i = 0; i < la; i++) r1 |= eqMask<N>(eb, ea[i]);
		r1 &= validB;
		break;
	case 1:   // ranges: pairs (a[i], a[i+1])
		for (int j = 0; j < lb; j++)
		{
			bool v = false;
			for (int i = 0; i + 1 < n && !v; i += 2)
			{
				if (i >= la) break;
				v = ea[i] <= eb[j] && (i + 1 < la ? ea[i + 1] >= eb[j] : false);
			}
			if (v) r1 |= 1u << j;
		}
		break;
	case 2:   // equal each
		for (int j = 0; j < n; j++)
		{
			bool av = j < la, bv = j < lb;
			bool v = (!av && !bv) ? true : (av != bv) ? false : ea[j] == eb[j];
			if (v) r1 |= 1u << j;
		}
		break;
	default:   // equal ordered (substring): position j matches when b[j + i] == a[i] for every i of the needle that fits
		r1 = all;
		for (int i = 0; i < la && r1; i++)
		{
			uint32_t m = eqMask<N>(eb, ea[i]) & validB;
			uint32_t past = all & ~((1u << (n - i)) - 1);   // j + i beyond the register: the needle ran out, a match
			r1 &= (m >> i) | past;
		}
		break;
	}
	uint32_t r2 = r1;
	switch ((imm >> 4) & 3)
	{
	case 1: r2 = ~r1 & all; break;
	case 3: r2 = (r1 ^ validB) & all; break;
	default: break;
	}
	uint32_t idx = n;
	if (r2) idx = (imm & 0x40) ? 31 - __builtin_clz(r2) : __builtin_ctz(r2);
	fl[0] = r2 != 0;
	fl[1] = lb < n;
	fl[2] = la < n;
	fl[3] = r2 & 1;
	return idx;
}

uint32_t w3_pcmpistri(const X128* a, const X128* b, unsigned imm, uint8_t* fl)
{
	switch (imm & 3)
	{
	case 0: return run<16, false>(a, b, imm, fl);
	case 1: return run<8, false>(a, b, imm, fl);
	case 2: return run<16, true>(a, b, imm, fl);
	default: return run<8, true>(a, b, imm, fl);
	}
}
