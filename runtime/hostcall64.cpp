// Calls from lifted code into host code: COM methods of the DXVK objects.
//
// The game gets the real DXVK objects (guest addresses are host addresses), so its `call [vtbl + n]` reaches a host
// function. Such a call is translated from the Win64 convention (rcx rdx r8 r9 + stack) into the host's: all
// arguments are passed as integers, which is right for every D3D11/DXGI method except the few with float arguments
// or results; those have handlers of their own, registered by address when their objects appear.
#include <dlfcn.h>

#include <atomic>
#include <map>
#include <mutex>
#include <shared_mutex>

#include "hostcall64.h"
#include "rt64.h"

namespace hostcall
{
namespace
{
std::shared_mutex mu;
std::map<uint64_t, Handler> specials;
std::atomic<uint32_t> generation{1};   // bumped by addSpecial: the per-thread caches start over
std::map<uint64_t, bool> known;   // address -> inside an allowed host library

bool allowed(uint64_t addr)
{
	{
		std::shared_lock<std::shared_mutex> l(mu);
		auto it = known.find(addr);
		if (it != known.end()) return it->second;
	}
	Dl_info info{};
	bool ok = dladdr((void*)(uintptr_t)addr, &info) && info.dli_fname && strstr(info.dli_fname, "dxvk");
	std::unique_lock<std::shared_mutex> l(mu);
	known[addr] = ok;
	return ok;
}
}

uint64_t argOf(CPU* c, int i) { return rt::arg(c, i); }

void addSpecial(uint64_t addr, Handler h)
{
	std::unique_lock<std::shared_mutex> l(mu);
	specials[addr] = h;
	generation.fetch_add(1, std::memory_order_release);
}

// per thread, a direct-mapped cache of what each host address is: thousands of D3D11 calls a frame came through
// two map lookups under a shared lock each (the lock's cache line bounced between the threads)
struct Known { uint64_t addr; Handler h; uint32_t gen; bool ok; };
static thread_local Known cache[512];

bool tryCall(CPU* c, uint64_t addr)
{
	Known& k = cache[(addr >> 3) & 511];
	uint32_t gen = generation.load(std::memory_order_acquire);
	if (k.addr != addr || k.gen != gen)
	{
		bool ok = allowed(addr);
		Handler hh = nullptr;
		if (ok)
		{
			std::shared_lock<std::shared_mutex> l(mu);
			auto it = specials.find(addr);
			if (it != specials.end()) hh = it->second;
		}
		k = {addr, hh, gen, ok};
	}
	if (!k.ok) return false;
	Handler h = k.h;
	static const bool trace = getenv("W3_TRACE_HOST") != nullptr;
	if (trace)
	{
		Dl_info info{};
		dladdr((void*)(uintptr_t)addr, &info);
		rt::log("[host] %s+%llx(%llx, %llx, %llx, %llx) from %llx", info.dli_fname ? strrchr(info.dli_fname, '/') + 1 : "?",
			(unsigned long long)(addr - (uint64_t)(uintptr_t)info.dli_fbase), (unsigned long long)rt::arg(c, 0), (unsigned long long)rt::arg(c, 1),
			(unsigned long long)rt::arg(c, 2), (unsigned long long)rt::arg(c, 3), (unsigned long long)guest::load<uint64_t>(c->r[RSP]));
	}
	rt::ThreadCtx& tc = rt::thisThread();
	tc.hostCaller = guest::load<uint64_t>(c->r[RSP]);
	tc.inHost = addr;
	if (h) h(c, addr);
	else
	{
		uint64_t a[12];
		for (int i = 0; i < 12; i++) a[i] = rt::arg(c, i);
		using F = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
		c->r[RAX] = ((F)(uintptr_t)addr)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
	}
	tc.inHost = 0;
	if (trace) rt::log("[host]   -> %llx", (unsigned long long)c->r[RAX]);
	c->r[RSP] += 8;   // the guest's call pushed a return address
	return true;
}

// methods with float arguments/results (ID3D11DeviceContext)
static void clearDepthStencilView(CPU* c, uint64_t addr)
{
	using F = void (*)(uint64_t, uint64_t, uint32_t, float, uint8_t);
	((F)(uintptr_t)addr)(rt::arg(c, 0), rt::arg(c, 1), (uint32_t)rt::arg(c, 2), rt::argf(c, 3), (uint8_t)rt::arg(c, 4));
}
static void setResourceMinLod(CPU* c, uint64_t addr)
{
	using F = void (*)(uint64_t, uint64_t, float);
	((F)(uintptr_t)addr)(rt::arg(c, 0), rt::arg(c, 1), rt::argf(c, 2));
}
static void getResourceMinLod(CPU* c, uint64_t addr)
{
	using F = float (*)(uint64_t, uint64_t);
	c->xmm[0].f[0] = ((F)(uintptr_t)addr)(rt::arg(c, 0), rt::arg(c, 1));
}

void registerContext(uint64_t ctx)
{
	if (!ctx) return;
	uint64_t vt = guest::load<uint64_t>(ctx);
	addSpecial(guest::load<uint64_t>(vt + 8 * 53), clearDepthStencilView);
	addSpecial(guest::load<uint64_t>(vt + 8 * 55), setResourceMinLod);
	addSpecial(guest::load<uint64_t>(vt + 8 * 56), getResourceMinLod);
}
}
