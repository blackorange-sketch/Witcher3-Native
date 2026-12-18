// Indirect calls of lifted code: lifted functions by address, import stubs, and calls from the host into guest code.
#include <algorithm>
#include <csignal>

#include "hostcall64.h"
#include "imports64.h"
#include "rt64.h"

namespace rt
{
// address tables of the lifted modules (registered by their generated lifted_table.cpp before main)
struct ModuleTable { std::string name; uint64_t base, size; const LiftedEntry* t; unsigned long n; };
static std::vector<ModuleTable>& tables() { static std::vector<ModuleTable> v; return v; }

bool liftedModule(const std::string& name) { for (auto& m : tables()) if (m.name == name) return true; return false; }

// a direct-mapped cache in front of the binary search: polymorphic call sites miss their own cache all the time
// (the main thread spent an eighth of its work in the search). The entries are immutable, so one atomic pointer
// per slot is enough; a slot holds whatever target hashed there last.
static std::atomic<const LiftedEntry*> hot[1 << 18];   // megamorphic call sites: fewer collisions
static const LiftedEntry* searchEntry(uint64_t addr);
const LiftedEntry* liftedEntryAt(uint64_t addr)
{
	auto& slot = hot[((addr >> 4) ^ (addr >> 22)) & 0x3ffff];
	const LiftedEntry* e = slot.load(std::memory_order_acquire);
	if (e && e->addr == addr) return e;
	e = searchEntry(addr);
	if (e) slot.store(e, std::memory_order_release);
	return e;
}
static const LiftedEntry* searchEntry(uint64_t addr)
{
	for (auto& m : tables())
	{
		if (addr < m.base || addr >= m.base + m.size) continue;
		const LiftedEntry* e = m.t + m.n;
		const LiftedEntry* it = std::lower_bound(m.t, e, addr, [](const LiftedEntry& x, uint64_t a) { return x.addr < a; });
		return it != e && it->addr == addr ? it : nullptr;
	}
	return nullptr;
}
LiftedFnPtr liftedAt(uint64_t addr) { const LiftedEntry* e = liftedEntryAt(addr); return e ? e->fn : nullptr; }
}

void w3_register_table(const char* module, uint64_t base, uint64_t size, const LiftedEntry* t, unsigned long n)
{
	rt::tables().push_back({module, base, size, t, n});
}

namespace rt
{
// A host function was reached through `call`: [rsp] holds the return address. Run it and pop that address,
// as the `ret` of a real function would.
// Every import call passes here (critical sections, events, the counter: millions a second): one TLS lookup, no
// atomic read-modify-write on shared counters.
static void callImport(CPU* c, imports::Entry* en)
{
	ThreadCtx& t = thisThread();
	uint64_t caller = guest::load<uint64_t>(c->r[RSP]);
	t.lastImport = en->name.c_str();
	t.lastCaller = caller;
	t.importCalls.store(t.importCalls.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);   // own thread only
	// the ring skips the very frequent calls that say nothing about what the game is doing
	static thread_local ThreadCtx::Recent scratch;
	ThreadCtx::Recent& rec = en->noisy ? scratch : t.recent[t.recentPos++ % 256];
	rec = {en->name.c_str(), caller, c->r[RCX], c->r[RDX], 0};
	imports::Entry* prev = imports::current;
	imports::current = en;
	bool traceThis = false;
	if (t.traceLeft > 0) { t.traceLeft--; traceThis = true; }
	if (config.traceImports || traceThis) log("[imp] %s!%s(%llx, %llx, %llx, %llx)", en->dll.c_str(), en->name.c_str(),
		(unsigned long long)c->r[RCX], (unsigned long long)c->r[RDX], (unsigned long long)c->r[R8], (unsigned long long)c->r[R9]);
	if (en->fn) en->fn(c);
	else
	{
		if (++en->calls <= 3) log("MISSING import %s!%s(%llx, %llx, %llx, %llx) -> 0", en->dll.c_str(), en->name.c_str(),
			(unsigned long long)c->r[RCX], (unsigned long long)c->r[RDX], (unsigned long long)c->r[R8], (unsigned long long)c->r[R9]);
		c->r[RAX] = 0;
	}
	rec.ret = c->r[RAX];
	if (traceThis) log("[imp]   -> %llx (from %llx)", (unsigned long long)c->r[RAX], (unsigned long long)rec.caller);
	imports::current = prev;
	c->r[RSP] += 8;
}
}

void call_target(CPU* c, uint64_t a)
{
	if (auto en = imports::lookup(a)) { rt::callImport(c, en); return; }   // (a range check: before the search)
	if (auto f = rt::liftedAt(a)) { f(c); return; }
	if (hostcall::tryCall(c, a)) return;
	rt::fatal("call to %llx: neither a lifted function nor an import (return address %llx)", (unsigned long long)a, (unsigned long long)guest::load<uint64_t>(c->r[RSP]));
}

void call_target_ic(CPU* c, uint64_t a, ICache* ic)
{
	// a host function (a DXVK method) seen at this call site before: straight there, past the import and lifted
	// lookups (the render thread's D3D11 calls)
	if (a == ic->host.load(std::memory_order_relaxed) && hostcall::tryCall(c, a)) return;
	if (auto en = imports::lookup(a)) { rt::callImport(c, en); return; }
	if (const LiftedEntry* e = rt::liftedEntryAt(a))
	{
		// the newest target in the first slot, the one before in the second
		const LiftedEntry* prev = ic->e.load(std::memory_order_relaxed);
		if (prev && prev != e) ic->e2.store(prev, std::memory_order_release);
		ic->e.store(e, std::memory_order_release);
		e->fn(c);
		return;
	}
	if (hostcall::tryCall(c, a)) { ic->host.store(a, std::memory_order_relaxed); return; }
	rt::fatal("indirect call to %llx: neither a lifted function nor an import (return address %llx)", (unsigned long long)a, (unsigned long long)guest::load<uint64_t>(c->r[RSP]));
}

void unsupported(CPU* c, uint64_t va, const char* what)
{
	rt::fatal("unsupported instruction at %llx: %s (rsp %llx)", (unsigned long long)va, what, (unsigned long long)c->r[RSP]);
}

namespace rt
{
// Calls guest function fn with Win64 arguments on the current guest stack (below rsp), as a call from the host.
// The guest registers are restored afterwards (only rax carries the result).
uint64_t guestCall(CPU* c, uint64_t fn, std::initializer_list<uint64_t> args)
{
	uint64_t saved[16];
	memcpy(saved, c->r, sizeof saved);
	X128 savedX[16];
	memcpy(savedX, c->xmm, sizeof savedX);
	size_t n = args.size();
	uint64_t sp = (c->r[RSP] - 256) & ~15ull;          // leave the caller's red zone alone; 16-byte aligned
	size_t slots = std::max<size_t>(4, n);
	sp -= 8 * slots + (slots & 1 ? 8 : 0);               // arguments area (shadow space for the first four)
	size_t i = 0;
	for (uint64_t v : args)
	{
		if (i < 4) { static const int regs[4] = {RCX, RDX, R8, R9}; c->r[regs[i]] = v; c->xmm[i].q[0] = v; }
		guest::store<uint64_t>(sp + 8 * i, v);
		i++;
	}
	sp -= 8;
	guest::store<uint64_t>(sp, 0);                        // return address: lifted code returns through C
	c->r[RSP] = sp;
	call_target(c, fn);
	uint64_t r = c->r[RAX];
	X128 x0 = c->xmm[0];
	memcpy(c->r, saved, sizeof saved);
	memcpy(c->xmm, savedX, sizeof savedX);
	c->xmm[0] = x0;                                       // float results come back in xmm0
	return r;
}
}

// the lifter's guards (lifted64.h): the game met one of its destroyed objects; skipped, logged the first times
#include <sys/uio.h>
#include <unistd.h>
bool w3_object_ok(uint64_t obj, uint64_t at)
{
	if (!obj) return true;
	uint64_t vt = 0;
	iovec local{&vt, 8}, remote{(void*)(uintptr_t)obj, 8};
	bool readable = (obj & 7) == 0 && process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == 8;
	if (readable && vt >= 0x140000000ull && vt < 0x150000000ull) return true;
	static std::atomic<int> n{0};
	if (n.fetch_add(1) < 20)
		rt::log("guard at %llx: object %llx %s (%llx): destroyed, skipped", (unsigned long long)at, (unsigned long long)obj,
			readable ? "has no vtable" : "is not readable", (unsigned long long)vt);
	return false;
}
