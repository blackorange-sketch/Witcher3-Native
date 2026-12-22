// Included at the top of generated C files (x86-64 lifter). The MMX/SSE2 integer helpers come from RA3-Native.
#pragma once
#define W3_LIFTED_TU 1
#include <cmath>
#include "cpu64.h"

// the xmm hand-over of the function being compiled: each lifted function defines these over its used xmm locals
#define XSA
#define XLA
#define XSV
#define XLV
#define SAVE() do { c->r[0] = rax; c->r[1] = rcx; c->r[2] = rdx; c->r[3] = rbx; c->r[4] = rsp; c->r[5] = rbp; c->r[6] = rsi; c->r[7] = rdi; \
	c->r[8] = r8; c->r[9] = r9; c->r[10] = r10; c->r[11] = r11; c->r[12] = r12; c->r[13] = r13; c->r[14] = r14; c->r[15] = r15; c->df = df; XSA; } while (0)
#define LOAD() do { rax = c->r[0]; rcx = c->r[1]; rdx = c->r[2]; rbx = c->r[3]; rsp = c->r[4]; rbp = c->r[5]; rsi = c->r[6]; rdi = c->r[7]; \
	r8 = c->r[8]; r9 = c->r[9]; r10 = c->r[10]; r11 = c->r[11]; r12 = c->r[12]; r13 = c->r[13]; r14 = c->r[14]; r15 = c->r[15]; df = (uint8_t)c->df; XLA; } while (0)
// Win64 ABI hand-over (calls and returns): the volatile registers and rsp; callees keep the others themselves
#define SAVEV() do { c->r[0] = rax; c->r[1] = rcx; c->r[2] = rdx; c->r[4] = rsp; c->r[8] = r8; c->r[9] = r9; c->r[10] = r10; c->r[11] = r11; c->df = df; XSV; } while (0)
#define SAVEFL() do { c->t_cf = cf; c->t_pf = pf; c->t_af = af; c->t_zf = zf; c->t_sf = sf; c->t_of = of; } while (0)
#define LOADFL() do { cf = c->t_cf; pf = c->t_pf; af = c->t_af; zf = c->t_zf; sf = c->t_sf; of = c->t_of; } while (0)

// SSE min/max select per lane: m ? a : b (m all-ones or zero per lane)
static inline v4f vsel(v4i m, v4f a, v4f b) { return (v4f)((m & (v4i)a) | (~m & (v4i)b)); }
#if defined(__aarch64__) && defined(__clang__)
#include <arm_neon.h>
#endif
// SQRTPS: one vector square root (NEON fsqrt .4s); the per-lane loop where the compiler has no such builtin
// the lifter's guards: an object whose vtable is not in the image (destroyed, its memory reused) is skipped
// (the object pointer itself may be stale too, into memory no longer mapped: read through the kernel, no fault)
bool w3_object_ok(uint64_t obj, uint64_t at);
void w3_root_hook(uint64_t obj, uint64_t rsp);       // dispatch64.cpp: an object enters the root set
void w3_unregister_hook(CPU* c, uint64_t obj);       // ... is destroyed
void w3_frame_hook(uint64_t frame);   // gpustage64.cpp
bool w3_skip(int id, uint64_t arg);   // ... is this call of the lighting left out now?
void w3_overlay_hook(CPU* c, uint64_t renderer, uint64_t frame, uint64_t info, uint64_t overlay);
static inline v4f vsqrt4(v4f v)
{
#if defined(__aarch64__) && defined(__clang__)
	return (v4f)vsqrtq_f32((float32x4_t)v);
#else
	for (int k = 0; k < 4; k++) v[k] = __builtin_sqrtf(v[k]);
	return v;
#endif
}

// ---- memory helpers for SSE / x87
static inline float ldf32(uint64_t a) { return guest::load<float>(a); }
static inline double ldf64(uint64_t a) { return guest::load<double>(a); }
static inline void stf32(uint64_t a, float v) { guest::store<float>(a, v); }
static inline void stf64(uint64_t a, double v) { guest::store<double>(a, v); }
static inline X128 ld128(uint64_t a) { return guest::load<X128>(a); }
static inline void st128(uint64_t a, const X128& v) { guest::store<X128>(a, v); }

// ---- x87 (doubles; only a few dozen instructions in the game)
static inline double& ST(CPU* c, int i) { return c->st[(c->top + i) & 7]; }
static inline void fpush(CPU* c, double v) { c->top = (c->top - 1) & 7; c->st[c->top] = v; }
static inline double fpop(CPU* c) { double v = c->st[c->top]; c->top = (c->top + 1) & 7; return v; }
static inline double fround(CPU* c, double x) { return ((c->fcw >> 8) & 3) == 0 ? (double)(float)x : x; }
static inline double fapply(int op, double a, double b) { switch (op) { case 0: return a + b; case 1: return a - b; case 2: return a * b; default: return a / b; } }
static inline void farith(CPU* c, int op, int dst, double other, bool rev, bool pop)
{
	double a = ST(c, dst);
	ST(c, dst) = fround(c, rev ? fapply(op, other, a) : fapply(op, a, other));
	if (pop) fpop(c);
}
static inline int64_t fcvt_mode(double x, int bits, int mode)
{
	double r = mode == 0 ? std::nearbyint(x) : mode == 1 ? std::floor(x) : mode == 2 ? std::ceil(x) : std::trunc(x);
	double lim = std::ldexp(1.0, bits - 1);
	if (!(r >= -lim && r < lim)) return bits == 64 ? INT64_MIN : bits == 32 ? (int64_t)INT32_MIN : (int64_t)INT16_MIN;
	return (int64_t)r;
}
static inline int64_t fcvt(CPU* c, double x, int bits) { return fcvt_mode(x, bits, (c->fcw >> 10) & 3); }
static inline void fsetcc(CPU* c, double a, double b)
{
	if (std::isnan(a) || std::isnan(b)) c->fcc = 0x4500; else if (a > b) c->fcc = 0; else if (a < b) c->fcc = 0x0100; else c->fcc = 0x4000;
}
// comiss/comisd/fcomi: CF/ZF/PF as bits 0/6/2 (lahf layout)
static inline unsigned fcmpflags(double a, double b)
{
	if (std::isnan(a) || std::isnan(b)) return 1 | 4 | 0x40;
	return a > b ? 0 : a < b ? 1 : 0x40;
}
static inline uint16_t fstatus(CPU* c) { return (uint16_t)(c->fcc | (c->top << 11)); }

// ---- SSE: x86 semantics where they differ from C (NaN operands of min/max, out-of-range conversions)
static inline float sse_min(float a, float b) { return a < b ? a : b; }
static inline float sse_max(float a, float b) { return a > b ? a : b; }
static inline double sse_mind(double a, double b) { return a < b ? a : b; }
static inline double sse_maxd(double a, double b) { return a > b ? a : b; }
template <class I, class F> static inline I sse_conv(F r)
{
	const F lim = (F)((double)((uint64_t)1 << (sizeof(I) * 8 - 1)));
	return (r >= -lim && r < lim) ? (I)r : (I)((uint64_t)1 << (sizeof(I) * 8 - 1));
}
// rounding by MXCSR.RC
static inline double sse_round(uint32_t mxcsr, double x)
{
	switch ((mxcsr >> 13) & 3) { case 0: return std::nearbyint(x); case 1: return std::floor(x); case 2: return std::ceil(x); default: return std::trunc(x); }
}
#define CVTT32(x) sse_conv<int32_t>(std::trunc(x))
#define CVTT64(x) sse_conv<int64_t>(std::trunc(x))
#define CVT32(x) sse_conv<int32_t>(sse_round(c->mxcsr, (double)(x)))
#define CVT64(x) sse_conv<int64_t>(sse_round(c->mxcsr, (double)(x)))
template <class F> static inline uint64_t sse_cmpT(int pred, F a, F b)
{
	bool un = std::isnan(a) || std::isnan(b), r;
	switch (pred & 7)
	{
	case 0: r = a == b; break; case 1: r = a < b; break; case 2: r = a <= b; break; case 3: r = un; break;
	case 4: r = !(a == b); break; case 5: r = !(a < b); break; case 6: r = !(a <= b); break; default: r = !un; break;
	}
	return r ? ~(uint64_t)0 : 0;
}
#define sse_cmp(p, a, b) ((uint32_t)sse_cmpT<float>((p), (a), (b)))
#define sse_cmpd(p, a, b) (sse_cmpT<double>((p), (a), (b)))

// CPUID: SSE..SSE4.2 and POPCNT, no AVX/FMA (the game then takes its SSE paths); XGETBV reports x87+SSE state only
static inline void cpuid_impl(uint64_t& a, uint64_t& b, uint64_t& c, uint64_t& d)
{
	uint32_t leaf = (uint32_t)a, ra = 0, rb = 0, rc = 0, rd = 0;
	if (leaf == 0) { ra = 1; rb = 0x756e6547; rd = 0x49656e69; rc = 0x6c65746e; }   // "GenuineIntel"
	else if (leaf == 1)
	{
		ra = 0x000306a9;   // family 6 (Ivy Bridge)
		rb = 0x00080800;   // 8 logical processors
		rd = 1u | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 19) | (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26);   // FPU TSC CX8 CMOV CLFSH MMX FXSR SSE SSE2
		rc = 1u | (1u << 9) | (1u << 13) | (1u << 19) | (1u << 20) | (1u << 23);   // SSE3 SSSE3 CX16 SSE4.1 SSE4.2 POPCNT (no OSXSAVE/AVX)
	}
	else if (leaf == 0x80000000u) ra = 0x80000001u;
	else if (leaf == 0x80000001u) { rc = 1; rd = (1u << 29) | (1u << 20) | (1u << 11); }   // LAHF64, NX, LM, SYSCALL
	a = ra; b = rb; c = rc; d = rd;
}

// ---- MMX (mm registers live in CPU::mm; the x87 aliasing is not modelled, EMMS is a no-op)
union MMU { uint64_t q; uint8_t b[8]; int8_t sb[8]; uint16_t w[4]; int16_t sw[4]; uint32_t d[2]; int32_t sd[2]; };
static inline int16_t mm_s16(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v; }
static inline int8_t mm_s8(int v) { return v > 127 ? 127 : v < -128 ? -128 : (int8_t)v; }
static inline uint8_t mm_u8(int v) { return v > 255 ? 255 : v < 0 ? 0 : (uint8_t)v; }
static inline uint16_t mm_u16(int v) { return v > 65535 ? 65535 : v < 0 ? 0 : (uint16_t)v; }
#define MMF(name, body) static inline uint64_t name(uint64_t a_, uint64_t b_) { MMU a, b, r; a.q = a_; b.q = b_; r.q = 0; body; return r.q; }
MMF(mm_paddb, for (int i = 0; i < 8; i++) r.b[i] = a.b[i] + b.b[i];)
MMF(mm_paddw, for (int i = 0; i < 4; i++) r.w[i] = a.w[i] + b.w[i];)
MMF(mm_paddd, for (int i = 0; i < 2; i++) r.d[i] = a.d[i] + b.d[i];)
MMF(mm_psubb, for (int i = 0; i < 8; i++) r.b[i] = a.b[i] - b.b[i];)
MMF(mm_psubw, for (int i = 0; i < 4; i++) r.w[i] = a.w[i] - b.w[i];)
MMF(mm_psubd, for (int i = 0; i < 2; i++) r.d[i] = a.d[i] - b.d[i];)
MMF(mm_paddsb, for (int i = 0; i < 8; i++) r.sb[i] = mm_s8(a.sb[i] + b.sb[i]);)
MMF(mm_paddsw, for (int i = 0; i < 4; i++) r.sw[i] = mm_s16(a.sw[i] + b.sw[i]);)
MMF(mm_psubsb, for (int i = 0; i < 8; i++) r.sb[i] = mm_s8(a.sb[i] - b.sb[i]);)
MMF(mm_psubsw, for (int i = 0; i < 4; i++) r.sw[i] = mm_s16(a.sw[i] - b.sw[i]);)
MMF(mm_paddusb, for (int i = 0; i < 8; i++) r.b[i] = mm_u8(a.b[i] + b.b[i]);)
MMF(mm_paddusw, for (int i = 0; i < 4; i++) r.w[i] = mm_u16(a.w[i] + b.w[i]);)
MMF(mm_psubusb, for (int i = 0; i < 8; i++) r.b[i] = mm_u8(a.b[i] - b.b[i]);)
MMF(mm_psubusw, for (int i = 0; i < 4; i++) r.w[i] = mm_u16(a.w[i] - b.w[i]);)
MMF(mm_pmullw, for (int i = 0; i < 4; i++) r.w[i] = (uint16_t)(a.sw[i] * b.sw[i]);)
MMF(mm_pmulhw, for (int i = 0; i < 4; i++) r.sw[i] = (int16_t)((a.sw[i] * b.sw[i]) >> 16);)
MMF(mm_pmulhuw, for (int i = 0; i < 4; i++) r.w[i] = (uint16_t)(((uint32_t)a.w[i] * b.w[i]) >> 16);)
MMF(mm_pmaddwd, for (int i = 0; i < 2; i++) r.sd[i] = a.sw[2 * i] * b.sw[2 * i] + a.sw[2 * i + 1] * b.sw[2 * i + 1];)
MMF(mm_pcmpeqb, for (int i = 0; i < 8; i++) r.b[i] = a.b[i] == b.b[i] ? 0xff : 0;)
MMF(mm_pcmpeqw, for (int i = 0; i < 4; i++) r.w[i] = a.w[i] == b.w[i] ? 0xffff : 0;)
MMF(mm_pcmpeqd, for (int i = 0; i < 2; i++) r.d[i] = a.d[i] == b.d[i] ? 0xffffffffu : 0;)
MMF(mm_pcmpgtb, for (int i = 0; i < 8; i++) r.b[i] = a.sb[i] > b.sb[i] ? 0xff : 0;)
MMF(mm_pcmpgtw, for (int i = 0; i < 4; i++) r.w[i] = a.sw[i] > b.sw[i] ? 0xffff : 0;)
MMF(mm_pcmpgtd, for (int i = 0; i < 2; i++) r.d[i] = a.sd[i] > b.sd[i] ? 0xffffffffu : 0;)
MMF(mm_punpcklbw, for (int i = 0; i < 4; i++) { r.b[2 * i] = a.b[i]; r.b[2 * i + 1] = b.b[i]; })
MMF(mm_punpckhbw, for (int i = 0; i < 4; i++) { r.b[2 * i] = a.b[4 + i]; r.b[2 * i + 1] = b.b[4 + i]; })
MMF(mm_punpcklwd, for (int i = 0; i < 2; i++) { r.w[2 * i] = a.w[i]; r.w[2 * i + 1] = b.w[i]; })
MMF(mm_punpckhwd, for (int i = 0; i < 2; i++) { r.w[2 * i] = a.w[2 + i]; r.w[2 * i + 1] = b.w[2 + i]; })
MMF(mm_punpckldq, r.d[0] = a.d[0]; r.d[1] = b.d[0];)
MMF(mm_punpckhdq, r.d[0] = a.d[1]; r.d[1] = b.d[1];)
MMF(mm_packsswb, for (int i = 0; i < 4; i++) { r.sb[i] = mm_s8(a.sw[i]); r.sb[4 + i] = mm_s8(b.sw[i]); })
MMF(mm_packuswb, for (int i = 0; i < 4; i++) { r.b[i] = mm_u8(a.sw[i]); r.b[4 + i] = mm_u8(b.sw[i]); })
MMF(mm_packssdw, for (int i = 0; i < 2; i++) { r.sw[i] = mm_s16(a.sd[i]); r.sw[2 + i] = mm_s16(b.sd[i]); })
MMF(mm_psllw, if (b_ < 16) for (int i = 0; i < 4; i++) r.w[i] = a.w[i] << b_;)
MMF(mm_pslld, if (b_ < 32) for (int i = 0; i < 2; i++) r.d[i] = a.d[i] << b_;)
MMF(mm_psllq, if (b_ < 64) r.q = a.q << b_;)
MMF(mm_psrlw, if (b_ < 16) for (int i = 0; i < 4; i++) r.w[i] = a.w[i] >> b_;)
MMF(mm_psrld, if (b_ < 32) for (int i = 0; i < 2; i++) r.d[i] = a.d[i] >> b_;)
MMF(mm_psrlq, if (b_ < 64) r.q = a.q >> b_;)
MMF(mm_psraw, int n = b_ > 15 ? 15 : (int)b_; for (int i = 0; i < 4; i++) r.sw[i] = a.sw[i] >> n;)
MMF(mm_psrad, int n = b_ > 31 ? 31 : (int)b_; for (int i = 0; i < 2; i++) r.sd[i] = a.sd[i] >> n;)
MMF(mm_pmaxsw, for (int i = 0; i < 4; i++) r.sw[i] = a.sw[i] > b.sw[i] ? a.sw[i] : b.sw[i];)
MMF(mm_pminsw, for (int i = 0; i < 4; i++) r.sw[i] = a.sw[i] < b.sw[i] ? a.sw[i] : b.sw[i];)
MMF(mm_pmaxub, for (int i = 0; i < 8; i++) r.b[i] = a.b[i] > b.b[i] ? a.b[i] : b.b[i];)
MMF(mm_pminub, for (int i = 0; i < 8; i++) r.b[i] = a.b[i] < b.b[i] ? a.b[i] : b.b[i];)
MMF(mm_pavgb, for (int i = 0; i < 8; i++) r.b[i] = (a.b[i] + b.b[i] + 1) >> 1;)
MMF(mm_pavgw, for (int i = 0; i < 4; i++) r.w[i] = (a.w[i] + b.w[i] + 1) >> 1;)
MMF(mm_psadbw, int s = 0; for (int i = 0; i < 8; i++) s += a.b[i] > b.b[i] ? a.b[i] - b.b[i] : b.b[i] - a.b[i]; r.q = (uint32_t)s;)
MMF(mm_paddq, r.q = a.q + b.q;)
MMF(mm_psubq, r.q = a.q - b.q;)
MMF(mm_pmuludq, r.q = (uint64_t)a.d[0] * b.d[0];)

// ---- SSE2 integer helpers that cross the two 64-bit halves (the lane-wise ones reuse the MMX functions per half)
#define XF(name, body) static inline X128 name(X128 a, X128 b) { X128 r; r.q[0] = r.q[1] = 0; body; return r; }
XF(xmm_punpcklbw, for (int i = 0; i < 8; i++) { r.b[2 * i] = a.b[i]; r.b[2 * i + 1] = b.b[i]; })
XF(xmm_punpckhbw, for (int i = 0; i < 8; i++) { r.b[2 * i] = a.b[8 + i]; r.b[2 * i + 1] = b.b[8 + i]; })
XF(xmm_punpcklwd, for (int i = 0; i < 4; i++) { r.w[2 * i] = a.w[i]; r.w[2 * i + 1] = b.w[i]; })
XF(xmm_punpckhwd, for (int i = 0; i < 4; i++) { r.w[2 * i] = a.w[4 + i]; r.w[2 * i + 1] = b.w[4 + i]; })
XF(xmm_punpckldq, for (int i = 0; i < 2; i++) { r.u[2 * i] = a.u[i]; r.u[2 * i + 1] = b.u[i]; })
XF(xmm_punpckhdq, for (int i = 0; i < 2; i++) { r.u[2 * i] = a.u[2 + i]; r.u[2 * i + 1] = b.u[2 + i]; })
XF(xmm_punpcklqdq, r.q[0] = a.q[0]; r.q[1] = b.q[0];)
XF(xmm_punpckhqdq, r.q[0] = a.q[1]; r.q[1] = b.q[1];)
XF(xmm_packsswb, for (int i = 0; i < 8; i++) { r.b[i] = (uint8_t)mm_s8((int16_t)a.w[i]); r.b[8 + i] = (uint8_t)mm_s8((int16_t)b.w[i]); })
XF(xmm_packuswb, for (int i = 0; i < 8; i++) { r.b[i] = mm_u8((int16_t)a.w[i]); r.b[8 + i] = mm_u8((int16_t)b.w[i]); })
XF(xmm_packssdw, for (int i = 0; i < 4; i++) { r.w[i] = (uint16_t)mm_s16((int32_t)a.u[i]); r.w[4 + i] = (uint16_t)mm_s16((int32_t)b.u[i]); })
static inline X128 xmm_pslldq(X128 a, unsigned n) { X128 r; r.q[0] = r.q[1] = 0; if (n > 15) n = 16; for (unsigned i = n; i < 16; i++) r.b[i] = a.b[i - n]; return r; }
static inline X128 xmm_psrldq(X128 a, unsigned n) { X128 r; r.q[0] = r.q[1] = 0; if (n > 15) n = 16; for (unsigned i = 0; i + n < 16; i++) r.b[i] = a.b[i + n]; return r; }

static inline X128 xmm_pshufd(X128 s, unsigned im) { X128 r; for (int k = 0; k < 4; k++) r.u[k] = s.u[(im >> (2 * k)) & 3]; return r; }
static inline X128 xmm_pshuflw(X128 s, unsigned im) { X128 r = s; for (int k = 0; k < 4; k++) r.w[k] = s.w[(im >> (2 * k)) & 3]; return r; }
static inline X128 xmm_pshufhw(X128 s, unsigned im) { X128 r = s; for (int k = 0; k < 4; k++) r.w[4 + k] = s.w[4 + ((im >> (2 * k)) & 3)]; return r; }
static inline uint32_t xmm_pmovmskb(X128 s) { uint32_t m = 0; for (int k = 0; k < 16; k++) m |= (uint32_t)(s.b[k] >> 7) << k; return m; }
