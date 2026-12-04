// SSE4.2 PCMPISTRI (implicit-length strings, index result), as specified in the Intel SDM.
#include "cpu64.h"

uint32_t w3_pcmpistri(const X128* a, const X128* b, unsigned imm, uint8_t* fl)
{
	const bool words = imm & 1, sgn = imm & 2;
	const int n = words ? 8 : 16;
	auto el = [&](const X128* v, int i) -> int32_t {
		if (words) return sgn ? (int32_t)(int16_t)v->w[i] : (int32_t)v->w[i];
		return sgn ? (int32_t)(int8_t)v->b[i] : (int32_t)v->b[i];
	};
	int la = n, lb = n;
	for (int i = 0; i < n; i++) if (el(a, i) == 0) { la = i; break; }
	for (int i = 0; i < n; i++) if (el(b, i) == 0) { lb = i; break; }
	const int agg = (imm >> 2) & 3;
	uint32_t r1 = 0;
	for (int j = 0; j < n; j++)
	{
		bool v = false;
		bool bv = j < lb;
		switch (agg)
		{
		case 0:   // equal any
			for (int i = 0; i < la && bv && !v; i++) v = el(a, i) == el(b, j);
			break;
		case 1:   // ranges: pairs (a[i], a[i+1])
			for (int i = 0; i + 1 < n && bv && !v; i += 2)
			{
				if (i >= la) break;
				bool lo = el(a, i) <= el(b, j);
				bool hi = i + 1 < la ? el(a, i + 1) >= el(b, j) : false;
				v = lo && hi;
			}
			break;
		case 2:   // equal each
		{
			bool av = j < la;
			v = (!av && !bv) ? true : (av != bv) ? false : el(a, j) == el(b, j);
			break;
		}
		default:   // equal ordered (substring)
			v = true;
			for (int i = 0; i < n - j && v; i++)
			{
				int k = j + i;
				bool av = i < la, kv = k < lb;
				if (!av) break;              // the needle ended: match so far
				if (!kv) { v = false; break; }
				v = el(a, i) == el(b, k);
			}
			break;
		}
		if (v) r1 |= 1u << j;
	}
	uint32_t mask = (1u << n) - 1, r2 = r1;
	switch ((imm >> 4) & 3)
	{
	case 1: r2 = ~r1 & mask; break;
	case 3: r2 = (r1 ^ ((1u << lb) - 1)) & mask; break;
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
