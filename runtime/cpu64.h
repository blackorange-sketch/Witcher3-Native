// CPU state and helpers used by lifted x86-64 code. Lifted functions keep the 16 general registers in C locals and
// spill them into CPU around calls. Guest addresses are host addresses (the image is mapped at its own base, heaps
// and stacks come from the host), so a guest memory access is a plain unaligned load/store through a pointer.
#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>

typedef float v4f __attribute__((vector_size(16)));
typedef double v2d __attribute__((vector_size(16)));
typedef int32_t v4i __attribute__((vector_size(16)));
typedef uint32_t v4u __attribute__((vector_size(16)));
typedef int64_t v2i __attribute__((vector_size(16)));
typedef uint64_t v2u __attribute__((vector_size(16)));
typedef int16_t v8i __attribute__((vector_size(16)));
typedef uint16_t v8u __attribute__((vector_size(16)));
typedef int8_t v16i __attribute__((vector_size(16)));
typedef uint8_t v16u __attribute__((vector_size(16)));
struct X128
{
	union
	{
		// whole-register views: the lifter writes packed SSE operations as vector expressions (NEON on ARM64)
		v4f vf; v2d vd; v4i vi; v4u vu; v2i vsq; v2u vq; v8i vsw; v8u vw; v16i vsb; v16u vb;
		float f[4];
		uint32_t u[4];
		int32_t i[4];
		uint64_t q[2];
		int64_t sq[2];
		double d[2];
		uint16_t w[8];
		uint8_t b[16];
	};
};

struct CPU
{
	uint64_t r[16];     // rax rcx rdx rbx rsp rbp rsi rdi r8..r15
	uint64_t gsbase;    // TEB of the guest thread (gs:0x30 points back to it)
	uint32_t df;        // direction flag, kept across calls
	uint32_t mxcsr = 0x1f80;
	X128 xmm[16];
	uint64_t mm[8] = {};
	double st[8];       // x87 stack as doubles (barely used by this game)
	uint32_t top = 0;
	uint16_t fcw = 0x27f;   // x64 default: 53-bit precision
	uint16_t fcc = 0;
	uint8_t t_cf = 0, t_pf = 0, t_af = 0, t_zf = 0, t_sf = 0, t_of = 0;   // flags handed over by tail jumps
	CPU() : r{}, gsbase(0), df(0), xmm{}, st{} {}
};

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };

using LiftedFn = void (*)(CPU*);

// Indirect call/jump target resolution: lifted functions and import stubs.
void call_target(CPU* c, uint64_t guestAddr);
struct LiftedEntry { uint64_t addr; LiftedFn fn; };
// per call site inline cache: the last target address and its function
// The per-site cache of an indirect call holds ONE pointer to an immutable {address, function} entry of the lifted
// table: an address and a function stored separately could be torn by two threads caching different targets
// (a virtual call site), and a target would run another function.
// Two entries per site: a virtual call site that alternates between two classes hits both (each slot on its own
// is one atomic pointer, so the tear-free property holds).
struct ICache { std::atomic<const LiftedEntry*> e{nullptr}, e2{nullptr}; std::atomic<uint64_t> host{0}; };
void call_target_ic(CPU* c, uint64_t guestAddr, ICache* ic);
#define ICALL(t_) do { static ICache ic_; uint64_t ta_ = (t_); const LiftedEntry* e_ = ic_.e.load(std::memory_order_acquire); \
	if (e_ && e_->addr == ta_) e_->fn(c); \
	else { e_ = ic_.e2.load(std::memory_order_acquire); if (e_ && e_->addr == ta_) e_->fn(c); else call_target_ic(c, ta_, &ic_); } } while (0)
[[noreturn]] void unsupported(CPU* c, uint64_t va, const char* what);

namespace guest
{
template <class T> inline T load(uint64_t a) { T v; __builtin_memcpy(&v, (const void*)(uintptr_t)a, sizeof v); return v; }
template <class T> inline void store(uint64_t a, T v) { __builtin_memcpy((void*)(uintptr_t)a, &v, sizeof v); }
inline void* host(uint64_t a) { return (void*)(uintptr_t)a; }
}

// Memory model (docs/PLAN.md): accesses through rsp are the thread's own stack (GL/SL); the rest (G/S) may be shared
// between threads. Both are plain for now; the TSO mode turns G/S into acquire loads / release stores (LDAPR/STLR).
#ifdef W3_TSO
// misaligned (packed structures): a plain access with a fence on the ordering side
template <class T> inline T g_ld(uint64_t a)
{
#ifdef W3_TSO_RELAXED_LOADS
	return guest::load<T>(a);   // the fast build: loads plain (stores below keep their order)
#endif
	if (a & (sizeof(T) - 1)) { T v = guest::load<T>(a); __atomic_thread_fence(__ATOMIC_ACQUIRE); return v; }
	return __atomic_load_n((T*)(uintptr_t)a, __ATOMIC_ACQUIRE);
}
template <class T> inline void g_st(uint64_t a, T v)
{
	if (a & (sizeof(T) - 1)) { __atomic_thread_fence(__ATOMIC_RELEASE); guest::store<T>(a, v); }
	else __atomic_store_n((T*)(uintptr_t)a, v, __ATOMIC_RELEASE);
}
#else
template <class T> inline T g_ld(uint64_t a) { return guest::load<T>(a); }
template <class T> inline void g_st(uint64_t a, T v) { guest::store<T>(a, v); }
#endif
#define G8(a)  (g_ld<uint8_t>(a))
#define G16(a) (g_ld<uint16_t>(a))
#define G32(a) (g_ld<uint32_t>(a))
#define G64(a) (g_ld<uint64_t>(a))
#define S8(a, v)  (g_st<uint8_t>((a), (uint8_t)(v)))
#define S16(a, v) (g_st<uint16_t>((a), (uint16_t)(v)))
#define S32(a, v) (g_st<uint32_t>((a), (uint32_t)(v)))
#define S64(a, v) (g_st<uint64_t>((a), (uint64_t)(v)))
#define GL8(a)  (::guest::load<uint8_t>(a))
#define GL16(a) (::guest::load<uint16_t>(a))
#define GL32(a) (::guest::load<uint32_t>(a))
#define GL64(a) (::guest::load<uint64_t>(a))
#define SL8(a, v)  (::guest::store<uint8_t>((a), (uint8_t)(v)))
#define SL16(a, v) (::guest::store<uint16_t>((a), (uint16_t)(v)))
#define SL32(a, v) (::guest::store<uint32_t>((a), (uint32_t)(v)))
#define SL64(a, v) (::guest::store<uint64_t>((a), (uint64_t)(v)))

static inline uint8_t par8(uint64_t v) { return (uint8_t)(!__builtin_parity((unsigned)(v & 0xff))); }

#include <time.h>
static inline uint64_t rdtsc_host() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
