// Differential test of the x64 lifter: each snippet runs natively (run_native) and lifted, from the same registers,
// xmm registers and scratch memory; registers, xmm, memory and flags (stored by the snippet suffix) are compared.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>

#include "lifted64.h"

void call_target(CPU*, uint64_t a) { fprintf(stderr, "call_target 0x%llx\n", (unsigned long long)a); exit(3); }
void call_target_ic(CPU* c, uint64_t a, ICache*) { call_target(c, a); }
void unsupported(CPU*, uint64_t va, const char* w) { fprintf(stderr, "unsupported at %llx: %s\n", (unsigned long long)va, w); exit(2); }
extern "C" void run_native(uint64_t* regs, void* xmm, uint64_t target);

#include "tests_gen.inc"

static const uint64_t SNIP = 0x10000000, SCRATCH = 0x20000000, STACK = 0x30000000;
static const size_t SCRATCH_SIZE = 0x2000, STRIDE = 512;
static uint64_t seed = 0x2545F4914F6CDD1Dull;
static uint64_t rnd() { uint64_t x = seed; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return seed = x; }
static uint64_t biased()
{
	uint64_t v = rnd();
	switch (v & 15)
	{
	case 0: return 0; case 1: return 1; case 2: return ~0ull; case 3: return 0x8000000000000000ull; case 4: return 0x7fffffffffffffffull;
	case 5: return v & 0xff; case 6: return 0x80000000u; case 7: return 0xffffffffu; case 8: return 0x7fffffffu; case 9: return (uint32_t)v;
	case 10: return (uint64_t)(int64_t)(int32_t)v; default: return v;
	}
}
static uint32_t randFloatBits()
{
	uint64_t v = rnd();
	switch (v & 7)
	{
	case 0: return 0x3f800000u; case 1: return 0x7fc00000u; case 2: return 0x80000000u; case 3: return 0x7f800000u;
	default: { float f = (float)((int64_t)(v >> 20) % 200000) / 37.0f; uint32_t u; memcpy(&u, &f, 4); return u; }
	}
}

int main(int argc, char** argv)
{
	FILE* sf = fopen(argv[1], "rb");
	if (!sf) return 1;
	void* snip = mmap((void*)SNIP, 0x400000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	void* scr = mmap((void*)SCRATCH, SCRATCH_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	void* stk = mmap((void*)STACK, 0x2000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	if (snip == MAP_FAILED || scr == MAP_FAILED || stk == MAP_FAILED) { perror("mmap"); return 1; }
	size_t n = fread(snip, 1, 0x400000, sf);
	fclose(sf);
	(void)n;
	static const char* rn[] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
	int failed = 0;
	static uint8_t mem0[SCRATCH_SIZE], memN[SCRATCH_SIZE];
	for (int t = 0; t < NT; t++)
	{
		bool bad = false;
		for (int it = 0; it < 64 && !bad; it++)
		{
			for (size_t i = 0; i < SCRATCH_SIZE / 8; i++) { uint64_t v = rnd(); memcpy(mem0 + 8 * i, &v, 8); }
			// float-friendly patterns in the second half (SSE tests load from there)
			for (size_t i = SCRATCH_SIZE / 2; i < SCRATCH_SIZE - 0x100; i += 4) { uint32_t u = randFloatBits(); memcpy(mem0 + i, &u, 4); }
			uint64_t regs[16], xr[32];
			for (int i = 0; i < 16; i++) regs[i] = biased();
			for (int i = 0; i < 32; i++) xr[i] = (uint64_t)randFloatBits() | ((uint64_t)randFloatBits() << 32);
			if (rnd() & 1) for (int i = 0; i < 32; i++) xr[i] = rnd();
			regs[4] = STACK + 0x1000;
			// native
			uint64_t nr[16], nx[32];
			memcpy(nr, regs, sizeof nr); memcpy(nx, xr, sizeof nx);
			memcpy(scr, mem0, SCRATCH_SIZE);
			run_native(nr, nx, SNIP + (uint64_t)t * STRIDE);
			memcpy(memN, scr, SCRATCH_SIZE);
			// lifted
			memcpy(scr, mem0, SCRATCH_SIZE);
			CPU c{};
			memcpy(c.r, regs, sizeof c.r);
			memcpy(c.xmm, xr, sizeof xr);
			c.r[4] = STACK + 0x1000 - 8;
			guest::store<uint64_t>(c.r[4], 0);
			TESTFN[t](&c);
			for (int i = 0; i < 16; i++)
				if (c.r[i] != nr[i]) { if (!bad) printf("FAIL %d %s iter %d:", t, TESTNAME[t], it); bad = true; printf(" %s nat %016llx lift %016llx;", rn[i], (unsigned long long)nr[i], (unsigned long long)c.r[i]); }
			for (int i = 0; i < 16; i++)
				if (memcmp(&c.xmm[i], &nx[2 * i], 16)) { if (!bad) printf("FAIL %d %s iter %d:", t, TESTNAME[t], it); bad = true;
					printf(" xmm%d nat %016llx:%016llx lift %016llx:%016llx;", i, (unsigned long long)nx[2 * i + 1], (unsigned long long)nx[2 * i], (unsigned long long)c.xmm[i].q[1], (unsigned long long)c.xmm[i].q[0]); }
			if (memcmp(scr, memN, SCRATCH_SIZE))
			{
				if (!bad) printf("FAIL %d %s iter %d:", t, TESTNAME[t], it);
				bad = true;
				for (size_t i = 0; i < SCRATCH_SIZE; i++) if (((uint8_t*)scr)[i] != memN[i]) { printf(" mem[+%zx] nat %02x lift %02x%s;", i, memN[i], ((uint8_t*)scr)[i], i >= 0x1ff0 ? " (flags)" : ""); break; }
			}
			if (bad) printf("\n");
		}
		failed += bad;
	}
	printf("passed %d/%d\n", NT - failed, NT);
	return failed ? 1 : 0;
}
