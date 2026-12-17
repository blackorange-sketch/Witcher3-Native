#include <cerrno>
#include <ctime>
// KERNEL32: process and thread information, time, memory, synchronisation, TLS, strings and code pages, modules.
// Files are in files64.cpp.
#include <malloc.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>

#include <condition_variable>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <thread>

#include "imports64.h"
#include "rt64.h"

using namespace rt;

// ---------------------------------------------------------------------------------------------------------------
// process / thread information
IMPORT(KERNEL32, GetCurrentProcessId) { ret(c, (uint32_t)getpid()); }
IMPORT(KERNEL32, GetCurrentThreadId) { ret(c, thisThread().tid); }
IMPORT(KERNEL32, GetCurrentProcess) { ret(c, ~0ull); }
IMPORT(KERNEL32, GetCurrentThread) { ret(c, ~1ull); }
IMPORT(KERNEL32, GetThreadId) { ret(c, arg(c, 0) == ~1ull ? thisThread().tid : 0); }
IMPORT(KERNEL32, GetLastError) { ret(c, getLastError()); }
IMPORT(KERNEL32, SetLastError) { setLastError((uint32_t)arg(c, 0)); }
IMPORT(KERNEL32, IsDebuggerPresent) { ret(c, 0); }
IMPORT(KERNEL32, DebugBreak) { log("DebugBreak (return address %llx)", (unsigned long long)guest::load<uint64_t>(c->r[RSP])); }
IMPORT(KERNEL32, OutputDebugStringA) { log("debug: %s", ptr<const char>(arg(c, 0))); }
IMPORT(KERNEL32, OutputDebugStringW) { log("debug: %s", narrow(wstr(arg(c, 0))).c_str()); }
IMPORT(KERNEL32, EncodePointer) { ret(c, arg(c, 0)); }
IMPORT(KERNEL32, DecodePointer) { ret(c, arg(c, 0)); }
IMPORT(KERNEL32, SetErrorMode) { ret(c, 0); }
IMPORT(KERNEL32, SetUnhandledExceptionFilter) { ret(c, 0); }
IMPORT(KERNEL32, UnhandledExceptionFilter) { ret(c, 1); }
IMPORT(KERNEL32, SetProcessWorkingSetSize) { ret(c, 1); }
IMPORT(KERNEL32, GetProcessAffinityMask)
{
	unsigned n = std::min(64u, std::max(1u, std::thread::hardware_concurrency()));
	uint64_t m = n >= 64 ? ~0ull : (1ull << n) - 1;
	if (arg(c, 1)) guest::store<uint64_t>(arg(c, 1), m);
	if (arg(c, 2)) guest::store<uint64_t>(arg(c, 2), m);
	ret(c, 1);
}
IMPORT(KERNEL32, SetThreadAffinityMask) { ret(c, 1); }
IMPORT(KERNEL32, SetThreadPriority) { ret(c, 1); }
IMPORT(KERNEL32, GetThreadPriority) { ret(c, 0); }
IMPORT(KERNEL32, ExitProcess) { log("ExitProcess(%u)", (unsigned)arg(c, 0)); dumpRecentImports(thisThread()); fflush(stderr); _exit((int)arg(c, 0)); }
IMPORT(KERNEL32, TerminateProcess) { log("TerminateProcess(%u)", (unsigned)arg(c, 1)); fflush(stderr); _exit((int)arg(c, 1)); }
IMPORT(KERNEL32, IsProcessorFeaturePresent)
{
	// PF_XMMI_INSTRUCTIONS_AVAILABLE 6, PF_XMMI64 10, PF_SSE3 13, PF_COMPARE_EXCHANGE128 14, PF_FASTFAIL 23
	uint32_t f = (uint32_t)arg(c, 0);
	ret(c, f == 6 || f == 10 || f == 13 || f == 14 || f == 3 || f == 7 || f == 8 || f == 17);
}

IMPORT(KERNEL32, GetSystemInfo)
{
	uint8_t* s = ptr<uint8_t>(arg(c, 0));
	memset(s, 0, 48);
	*(uint16_t*)(s + 0) = 9;                          // PROCESSOR_ARCHITECTURE_AMD64
	*(uint32_t*)(s + 4) = 4096;                       // page size
	*(uint64_t*)(s + 8) = 0x10000;                    // lowest application address
	*(uint64_t*)(s + 16) = 0x7ffffffeffffull;
	unsigned n = std::min(32u, std::max(1u, std::thread::hardware_concurrency()));
	*(uint64_t*)(s + 24) = (1ull << n) - 1;
	*(uint32_t*)(s + 32) = n;
	*(uint32_t*)(s + 36) = 8664;                      // PROCESSOR_AMD_X8664
	*(uint32_t*)(s + 40) = 0x10000;                   // allocation granularity
	*(uint16_t*)(s + 44) = 6;
	*(uint16_t*)(s + 46) = 0x3a09;
}
static void memStatus(uint64_t& total, uint64_t& avail)
{
	struct sysinfo si;
	sysinfo(&si);
	total = (uint64_t)si.totalram * si.mem_unit;
	avail = (uint64_t)(si.freeram + si.bufferram) * si.mem_unit;
}
IMPORT(KERNEL32, GlobalMemoryStatusEx)
{
	uint8_t* s = ptr<uint8_t>(arg(c, 0));
	uint64_t total, avail;
	memStatus(total, avail);
	*(uint32_t*)(s + 4) = (uint32_t)(100 - avail * 100 / std::max<uint64_t>(total, 1));
	*(uint64_t*)(s + 8) = total;
	*(uint64_t*)(s + 16) = avail;
	*(uint64_t*)(s + 24) = total * 2;
	*(uint64_t*)(s + 32) = avail * 2;
	*(uint64_t*)(s + 40) = 0x7ffffffe0000ull;
	*(uint64_t*)(s + 48) = 0x7ff000000000ull;
	*(uint64_t*)(s + 56) = 0;
	ret(c, 1);
}
IMPORT(KERNEL32, GlobalMemoryStatus)
{
	uint8_t* s = ptr<uint8_t>(arg(c, 0));
	uint64_t total, avail;
	memStatus(total, avail);
	*(uint32_t*)(s + 4) = (uint32_t)(100 - avail * 100 / std::max<uint64_t>(total, 1));
	*(uint64_t*)(s + 8) = total; *(uint64_t*)(s + 16) = avail; *(uint64_t*)(s + 24) = total * 2; *(uint64_t*)(s + 32) = avail * 2;
	*(uint64_t*)(s + 40) = 0x7ffffffe0000ull; *(uint64_t*)(s + 48) = 0x7ff000000000ull;
}

// OSVERSIONINFOEXW: Windows 7 SP1 (the game's era)
IMPORT(KERNEL32, GetVersionExW)
{
	uint8_t* v = ptr<uint8_t>(arg(c, 0));
	uint32_t sz = *(uint32_t*)v;
	*(uint32_t*)(v + 4) = 6; *(uint32_t*)(v + 8) = 1; *(uint32_t*)(v + 12) = 7601; *(uint32_t*)(v + 16) = 2;
	putW(arg(c, 0) + 20, 128, u"Service Pack 1");
	if (sz >= 284) { *(uint16_t*)(v + 276) = 1; *(uint16_t*)(v + 278) = 0; *(uint16_t*)(v + 280) = 0x100; v[282] = 1; }
	ret(c, 1);
}
IMPORT(KERNEL32, GetVersionExA)
{
	uint8_t* v = ptr<uint8_t>(arg(c, 0));
	uint32_t sz = *(uint32_t*)v;
	*(uint32_t*)(v + 4) = 6; *(uint32_t*)(v + 8) = 1; *(uint32_t*)(v + 12) = 7601; *(uint32_t*)(v + 16) = 2;
	putA(arg(c, 0) + 20, 128, "Service Pack 1");
	if (sz >= 156) { *(uint16_t*)(v + 148) = 1; v[154] = 1; }
	ret(c, 1);
}
IMPORT(KERNEL32, GetVersion) { ret(c, (7601u << 16) | (1u << 8) | 6u); }
IMPORT(KERNEL32, HeapSetInformation) { ret(c, 1); }
IMPORT(KERNEL32, SetHandleCount) { ret(c, arg(c, 0)); }
IMPORT(KERNEL32, VerSetConditionMask) { ret(c, arg(c, 0)); }
IMPORT(KERNEL32, VerifyVersionInfoW) { ret(c, 1); }

// ---------------------------------------------------------------------------------------------------------------
// time
static uint64_t nowNs() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
static uint64_t fileTimeNow() { timespec t; clock_gettime(CLOCK_REALTIME, &t); return ((uint64_t)t.tv_sec + 11644473600ull) * 10000000ull + t.tv_nsec / 100; }
static void toSystemTime(uint64_t st, uint64_t ft)
{
	time_t secs = (time_t)(ft / 10000000ull - 11644473600ull);
	struct tm tm;
	gmtime_r(&secs, &tm);
	uint16_t* s = ptr<uint16_t>(st);
	s[0] = (uint16_t)(tm.tm_year + 1900); s[1] = (uint16_t)(tm.tm_mon + 1); s[2] = (uint16_t)tm.tm_wday; s[3] = (uint16_t)tm.tm_mday;
	s[4] = (uint16_t)tm.tm_hour; s[5] = (uint16_t)tm.tm_min; s[6] = (uint16_t)tm.tm_sec; s[7] = (uint16_t)(ft / 10000 % 1000);
}
IMPORT(KERNEL32, GetTickCount) { ret(c, (uint32_t)(nowNs() / 1000000)); }
// The performance counter: on ARM64 the generic timer itself (cntvct_el0, 19.2 MHz on Snapdragon), read in one
// instruction; the render thread asks for it in its wait loops (clock_gettime through the vDSO was 13% of its time).
#if defined(__aarch64__)
static inline uint64_t perfCounter() { uint64_t v; asm volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }
static inline uint64_t perfFrequency() { uint64_t f; asm volatile("mrs %0, cntfrq_el0" : "=r"(f)); return f ? f : 19200000ull; }
#else
static inline uint64_t perfCounter() { return nowNs() / 100; }
static inline uint64_t perfFrequency() { return 10000000ull; }
#endif
// The render thread idles by spinning (f_140c66460: with its task queue empty it reads the counter again and again
// until a 5 ms slice is over): a fast core at full power doing nothing, heat the GPU then lacks. Asked from that
// spot, the counter first sleeps a moment (a task that arrives waits at most 0.3 ms).
IMPORT(KERNEL32, QueryPerformanceCounter)
{
	if (guest::load<uint64_t>(c->r[RSP]) == 0x140c665b8ull)
	{
		timespec ts{0, 300000};
		nanosleep(&ts, nullptr);
	}
	guest::store<uint64_t>(arg(c, 0), perfCounter());
	ret(c, 1);
}
IMPORT(KERNEL32, QueryPerformanceFrequency) { guest::store<uint64_t>(arg(c, 0), perfFrequency()); ret(c, 1); }
IMPORT(KERNEL32, GetSystemTimeAsFileTime) { guest::store<uint64_t>(arg(c, 0), fileTimeNow()); }
IMPORT(KERNEL32, GetSystemTime) { toSystemTime(arg(c, 0), fileTimeNow()); }
IMPORT(KERNEL32, GetLocalTime)
{
	time_t now = time(nullptr);
	struct tm tm;
	localtime_r(&now, &tm);
	toSystemTime(arg(c, 0), ((uint64_t)(now + tm.tm_gmtoff) + 11644473600ull) * 10000000ull);
}
IMPORT(KERNEL32, FileTimeToSystemTime) { toSystemTime(arg(c, 1), guest::load<uint64_t>(arg(c, 0))); ret(c, 1); }
IMPORT(KERNEL32, FileTimeToLocalFileTime) { guest::store<uint64_t>(arg(c, 1), guest::load<uint64_t>(arg(c, 0))); ret(c, 1); }
IMPORT(KERNEL32, SystemTimeToFileTime)
{
	const uint16_t* s = ptr<const uint16_t>(arg(c, 0));
	struct tm tm{};
	tm.tm_year = s[0] - 1900; tm.tm_mon = s[1] - 1; tm.tm_mday = s[3]; tm.tm_hour = s[4]; tm.tm_min = s[5]; tm.tm_sec = s[6];
	time_t t = timegm(&tm);
	guest::store<uint64_t>(arg(c, 1), ((uint64_t)t + 11644473600ull) * 10000000ull + s[7] * 10000ull);
	ret(c, 1);
}
IMPORT(KERNEL32, CompareFileTime)
{
	uint64_t a = guest::load<uint64_t>(arg(c, 0)), b = guest::load<uint64_t>(arg(c, 1));
	ret(c, a < b ? (uint64_t)-1 : a > b ? 1 : 0);
}
IMPORT(KERNEL32, GetTimeZoneInformation) { memset(ptr<void>(arg(c, 0)), 0, 172); ret(c, 0); }
// the whole time even when a signal (the profiler's SIGPROF) cuts the sleep short: usleep would return early
static void sleepMs(uint32_t ms)
{
	if (ms == 0) { sched_yield(); return; }
	timespec ts{(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
	while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
}
IMPORT(KERNEL32, Sleep) { sleepMs((uint32_t)arg(c, 0)); }
IMPORT(KERNEL32, SleepEx) { sleepMs((uint32_t)arg(c, 0)); ret(c, 0); }
IMPORT(KERNEL32, SwitchToThread) { sched_yield(); ret(c, 1); }

// ---------------------------------------------------------------------------------------------------------------
// heaps: every heap is the host allocator; a 16-byte header keeps the requested size (HeapSize must be exact)
static constexpr uint64_t ProcessHeap = 0x50000;
static uint64_t heapAlloc(uint64_t size, bool zero)
{
	uint8_t* p = (uint8_t*)malloc(size + 16);
	if (!p) return 0;
	*(uint64_t*)p = size;
	*(uint64_t*)(p + 8) = 0x4845415048454150ull;   // "HEAPHEAP": header check
	if (zero) memset(p + 16, 0, size);
	return (uint64_t)(uintptr_t)(p + 16);
}
static bool heapOwned(uint64_t p) { return p && guest::load<uint64_t>(p - 8) == 0x4845415048454150ull; }
// Freed blocks are kept a while before the host allocator gets them back (the newest 8192 blocks, up to 64 MB): the
// game reads some objects after freeing them (after a death, reloading the save called through a freed object
// whose memory the host allocator had already handed out again: a vtable of text). Windows' heap reuses a block
// later; this gives the game the same grace.
static void heapFree(uint64_t p)
{
	if (!heapOwned(p)) return;
	guest::store<uint64_t>(p - 8, 0);
	void* blk = (void*)(uintptr_t)(p - 16);
	uint64_t size = guest::load<uint64_t>(p - 16) + 16;
	if (size > (1u << 20)) { free(blk); return; }   // big blocks straight back
	static std::mutex mu;
	static void* ring[8192];
	static uint64_t sizes[8192];
	static uint32_t head = 0;
	static uint64_t held = 0;
	void* out[64]; int nout = 0;
	{
		std::lock_guard<std::mutex> l(mu);
		uint32_t i = head++ & 8191;
		if (ring[i]) { out[nout++] = ring[i]; held -= sizes[i]; }
		ring[i] = blk; sizes[i] = size; held += size;
		// over 64 MB held: the oldest go back
		while (held > (64ull << 20) && nout < 64)
		{
			uint32_t j = head & 8191;
			for (uint32_t k = 0; k < 8192; k++) { j = (head + k) & 8191; if (ring[j]) break; }
			if (!ring[j]) break;
			out[nout++] = ring[j]; held -= sizes[j]; ring[j] = nullptr;
		}
	}
	for (int k = 0; k < nout; k++) free(out[k]);
}
static uint64_t heapSize(uint64_t p) { return heapOwned(p) ? guest::load<uint64_t>(p - 16) : ~0ull; }
static uint64_t heapRealloc(uint64_t p, uint64_t size, bool zero)
{
	if (!p) return heapAlloc(size, zero);
	uint64_t old = heapSize(p);
	uint8_t* n = (uint8_t*)realloc((void*)(uintptr_t)(p - 16), size + 16);
	if (!n) return 0;
	*(uint64_t*)n = size;
	if (zero && size > old) memset(n + 16 + old, 0, size - old);
	return (uint64_t)(uintptr_t)(n + 16);
}
IMPORT(KERNEL32, GetProcessHeap) { ret(c, ProcessHeap); }
IMPORT(KERNEL32, HeapCreate) { static std::atomic<uint64_t> next{0x60000}; ret(c, next += 0x1000); }
IMPORT(KERNEL32, HeapDestroy) { ret(c, 1); }
IMPORT(KERNEL32, HeapValidate) { ret(c, 1); }
IMPORT(KERNEL32, HeapAlloc) { ret(c, heapAlloc(arg(c, 2), arg(c, 1) & 8)); }
IMPORT(KERNEL32, HeapFree) { heapFree(arg(c, 2)); ret(c, 1); }
IMPORT(KERNEL32, HeapSize) { ret(c, heapSize(arg(c, 2))); }
IMPORT(KERNEL32, HeapReAlloc) { ret(c, (arg(c, 1) & 0x10) ? 0 : heapRealloc(arg(c, 2), arg(c, 3), arg(c, 1) & 8)); }   // 0x10: in place only
IMPORT(KERNEL32, LocalAlloc) { ret(c, heapAlloc(arg(c, 1), arg(c, 0) & 0x40)); }
IMPORT(KERNEL32, LocalFree) { heapFree(arg(c, 0)); ret(c, 0); }
IMPORT(KERNEL32, GlobalAlloc) { ret(c, heapAlloc(arg(c, 1), arg(c, 0) & 0x40)); }
IMPORT(KERNEL32, GlobalFree) { heapFree(arg(c, 0)); ret(c, 0); }
IMPORT(KERNEL32, GlobalLock) { ret(c, arg(c, 0)); }
IMPORT(KERNEL32, GlobalUnlock) { ret(c, 1); }

// ---------------------------------------------------------------------------------------------------------------
// virtual memory: regions are tracked so MEM_RELEASE and VirtualQuery know their extent
struct Region { uint64_t size; uint32_t protect; bool committed; };
static std::mutex vmMu;
static std::map<uint64_t, Region> regions;
static int hostProt(uint32_t p)
{
	if (p & 0x01) return PROT_NONE;                       // PAGE_NOACCESS
	if (p & (0x04 | 0x08 | 0x40 | 0x80)) return PROT_READ | PROT_WRITE;
	return PROT_READ | PROT_WRITE;                        // read-only pages stay writable: the game never relies on faults
}
IMPORT(KERNEL32, VirtualAlloc)
{
	uint64_t addr = arg(c, 0), size = (arg(c, 1) + 0xfff) & ~0xfffull;
	uint32_t type = (uint32_t)arg(c, 2), prot = (uint32_t)arg(c, 3);
	std::lock_guard<std::mutex> l(vmMu);
	if (addr && !(type & 0x2000))
	{
		// commit inside a reservation
		uint64_t a = addr & ~0xfffull;
		mprotect((void*)(uintptr_t)a, size, hostProt(prot));
		ret(c, a);
		return;
	}
	void* p = mmap(addr ? (void*)(uintptr_t)addr : nullptr, size, (type & 0x1000) ? hostProt(prot) : PROT_NONE,
		MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | (addr ? MAP_FIXED_NOREPLACE : 0), -1, 0);
	if (p == MAP_FAILED) { setLastError(8); ret(c, 0); return; }
	regions[(uint64_t)(uintptr_t)p] = {size, prot, (type & 0x1000) != 0};
	ret(c, (uint64_t)(uintptr_t)p);
}
IMPORT(KERNEL32, VirtualFree)
{
	uint64_t addr = arg(c, 0), size = arg(c, 1);
	uint32_t type = (uint32_t)arg(c, 2);
	std::lock_guard<std::mutex> l(vmMu);
	if (type & 0x8000)   // MEM_RELEASE
	{
		auto it = regions.find(addr);
		if (it == regions.end()) { setLastError(87); ret(c, 0); return; }
		munmap((void*)(uintptr_t)addr, it->second.size);
		regions.erase(it);
	}
	else if (size) madvise((void*)(uintptr_t)(addr & ~0xfffull), (size + 0xfff) & ~0xfffull, MADV_DONTNEED);   // MEM_DECOMMIT
	ret(c, 1);
}
IMPORT(KERNEL32, VirtualProtect) { if (arg(c, 3)) guest::store<uint32_t>(arg(c, 3), 0x04); ret(c, 1); }
IMPORT(KERNEL32, VirtualLock) { ret(c, 1); }
IMPORT(KERNEL32, VirtualUnlock) { ret(c, 1); }
IMPORT(KERNEL32, VirtualQuery)
{
	// MEMORY_BASIC_INFORMATION (48 bytes)
	uint64_t a = arg(c, 0), out = arg(c, 1);
	uint8_t* m = ptr<uint8_t>(out);
	memset(m, 0, 48);
	std::lock_guard<std::mutex> l(vmMu);
	auto it = regions.upper_bound(a);
	uint64_t base = a & ~0xfffull, rbase = base, size = 0x1000;
	uint32_t prot = 0x04, state = 0x1000;
	if (it != regions.begin())
	{
		--it;
		if (a < it->first + it->second.size) { rbase = it->first; base = it->first; size = it->second.size; prot = it->second.protect; state = it->second.committed ? 0x1000 : 0x2000; }
	}
	if (a >= image.base && a < image.base + image.size) { rbase = image.base; base = a & ~0xfffull; size = image.base + image.size - base; }
	*(uint64_t*)(m + 0) = base; *(uint64_t*)(m + 8) = rbase; *(uint32_t*)(m + 16) = prot; *(uint64_t*)(m + 24) = size;
	*(uint32_t*)(m + 32) = state; *(uint32_t*)(m + 36) = prot; *(uint32_t*)(m + 40) = 0x20000;
	ret(c, 48);
}

// ---------------------------------------------------------------------------------------------------------------
// critical sections, SRW locks, condition variables: the guest structure keeps a pointer to a host object in its
// first field (CRITICAL_SECTION.DebugInfo, SRWLOCK.Ptr, CONDITION_VARIABLE.Ptr), created on first use
template <class T> static T* hostObj(uint64_t a)
{
	// The game has critical sections at 4-byte aligned addresses (packed structures): an 8-byte atomic there faults
	// on ARM64 (SIGBUS). Those are kept in a host-side table instead of in the guest structure.
	if (a & 7)
	{
		static std::mutex mu;
		static std::map<uint64_t, void*> objs;
		std::lock_guard<std::mutex> l(mu);
		void*& o = objs[a];
		if (!o) o = new T();
		return (T*)o;
	}
	std::atomic<uint64_t>* slot = (std::atomic<uint64_t>*)(uintptr_t)a;
	uint64_t v = slot->load(std::memory_order_acquire);
	if (v && v != ~0ull) return (T*)(uintptr_t)v;
	T* n = new T();
	uint64_t exp = v;
	if (slot->compare_exchange_strong(exp, (uint64_t)(uintptr_t)n)) return n;
	delete n;
	return (T*)(uintptr_t)exp;
}
struct CsObj { std::recursive_mutex m; };
IMPORT(KERNEL32, InitializeCriticalSection) { memset(ptr<void>(arg(c, 0)), 0, 40); hostObj<CsObj>(arg(c, 0)); }
IMPORT(KERNEL32, InitializeCriticalSectionAndSpinCount) { memset(ptr<void>(arg(c, 0)), 0, 40); hostObj<CsObj>(arg(c, 0)); ret(c, 1); }
IMPORT(KERNEL32, SetCriticalSectionSpinCount) { ret(c, 0); }
IMPORT(KERNEL32, DeleteCriticalSection) {}
IMPORT(KERNEL32, EnterCriticalSection) { CsObj* o = hostObj<CsObj>(arg(c, 0)); o->m.lock(); guest::store<int32_t>(arg(c, 0) + 8, guest::load<int32_t>(arg(c, 0) + 8) + 1); guest::store<uint64_t>(arg(c, 0) + 16, thisThread().tid); }
IMPORT(KERNEL32, LeaveCriticalSection) { CsObj* o = hostObj<CsObj>(arg(c, 0)); int32_t n = guest::load<int32_t>(arg(c, 0) + 8) - 1; guest::store<int32_t>(arg(c, 0) + 8, n); if (!n) guest::store<uint64_t>(arg(c, 0) + 16, 0); o->m.unlock(); }
IMPORT(KERNEL32, TryEnterCriticalSection)
{
	CsObj* o = hostObj<CsObj>(arg(c, 0));
	bool ok = o->m.try_lock();
	if (ok) { guest::store<int32_t>(arg(c, 0) + 8, guest::load<int32_t>(arg(c, 0) + 8) + 1); guest::store<uint64_t>(arg(c, 0) + 16, thisThread().tid); }
	ret(c, ok);
}
IMPORT(KERNEL32, InitializeSRWLock) { guest::store<uint64_t>(arg(c, 0), 0); }
IMPORT(KERNEL32, AcquireSRWLockExclusive) { hostObj<std::shared_mutex>(arg(c, 0))->lock(); }
IMPORT(KERNEL32, ReleaseSRWLockExclusive) { hostObj<std::shared_mutex>(arg(c, 0))->unlock(); }
IMPORT(KERNEL32, AcquireSRWLockShared) { hostObj<std::shared_mutex>(arg(c, 0))->lock_shared(); }
IMPORT(KERNEL32, ReleaseSRWLockShared) { hostObj<std::shared_mutex>(arg(c, 0))->unlock_shared(); }
IMPORT(KERNEL32, InitializeConditionVariable) { guest::store<uint64_t>(arg(c, 0), 0); }
IMPORT(KERNEL32, WakeConditionVariable) { hostObj<std::condition_variable_any>(arg(c, 0))->notify_one(); }
IMPORT(KERNEL32, WakeAllConditionVariable) { hostObj<std::condition_variable_any>(arg(c, 0))->notify_all(); }
IMPORT(KERNEL32, SleepConditionVariableCS)
{
	auto* cv = hostObj<std::condition_variable_any>(arg(c, 0));
	CsObj* o = hostObj<CsObj>(arg(c, 1));
	uint32_t ms = (uint32_t)arg(c, 2);
	uint64_t cs = arg(c, 1);
	int32_t depth = guest::load<int32_t>(cs + 8);
	// a recursive mutex held once: wait on it directly
	std::unique_lock<std::recursive_mutex> l(o->m, std::adopt_lock);
	guest::store<int32_t>(cs + 8, 0);
	bool ok = true;
	if (ms == 0xffffffffu) cv->wait(l);
	else ok = cv->wait_for(l, std::chrono::milliseconds(ms)) == std::cv_status::no_timeout;
	guest::store<int32_t>(cs + 8, depth);
	guest::store<uint64_t>(cs + 16, thisThread().tid);
	l.release();
	if (!ok) setLastError(1460);   // ERROR_TIMEOUT
	ret(c, ok);
}

// interlocked singly linked lists (SLIST_HEADER: 16 bytes; the first entry pointer is kept in the first 8)
static std::mutex slistMu;
IMPORT(KERNEL32, InitializeSListHead) { memset(ptr<void>(arg(c, 0)), 0, 16); }
IMPORT(KERNEL32, InterlockedPushEntrySList)
{
	std::lock_guard<std::mutex> l(slistMu);
	uint64_t h = arg(c, 0), e = arg(c, 1), first = guest::load<uint64_t>(h);
	guest::store<uint64_t>(e, first);
	guest::store<uint64_t>(h, e);
	guest::store<uint64_t>(h + 8, guest::load<uint64_t>(h + 8) + 1);
	ret(c, first);
}
IMPORT(KERNEL32, InterlockedPopEntrySList)
{
	std::lock_guard<std::mutex> l(slistMu);
	uint64_t h = arg(c, 0), first = guest::load<uint64_t>(h);
	if (first) { guest::store<uint64_t>(h, guest::load<uint64_t>(first)); guest::store<uint64_t>(h + 8, guest::load<uint64_t>(h + 8) - 1); }
	ret(c, first);
}
IMPORT(KERNEL32, InterlockedFlushSList)
{
	std::lock_guard<std::mutex> l(slistMu);
	uint64_t h = arg(c, 0), first = guest::load<uint64_t>(h);
	guest::store<uint64_t>(h, 0);
	guest::store<uint64_t>(h + 8, 0);
	ret(c, first);
}

// ---------------------------------------------------------------------------------------------------------------
// TLS / FLS slots (TEB TlsSlots, 64 of them; FLS shares the same storage without callbacks)
static std::mutex tlsMu;
static uint64_t tlsUsed = 1;   // slot 0 reserved
static uint32_t tlsAlloc()
{
	std::lock_guard<std::mutex> l(tlsMu);
	for (uint32_t i = 1; i < 64; i++) if (!(tlsUsed >> i & 1)) { tlsUsed |= 1ull << i; return i; }
	return 0xffffffffu;
}
IMPORT(KERNEL32, TlsAlloc) { ret(c, tlsAlloc()); }
IMPORT(KERNEL32, TlsFree) { std::lock_guard<std::mutex> l(tlsMu); tlsUsed &= ~(1ull << (arg(c, 0) & 63)); ret(c, 1); }
IMPORT(KERNEL32, TlsGetValue) { setLastError(0); ret(c, guest::load<uint64_t>(thisThread().teb + 0x1480 + 8 * (arg(c, 0) & 63))); }
IMPORT(KERNEL32, TlsSetValue) { guest::store<uint64_t>(thisThread().teb + 0x1480 + 8 * (arg(c, 0) & 63), arg(c, 1)); ret(c, 1); }
IMPORT(KERNEL32, FlsAlloc) { ret(c, tlsAlloc()); }
IMPORT(KERNEL32, FlsFree) { std::lock_guard<std::mutex> l(tlsMu); tlsUsed &= ~(1ull << (arg(c, 0) & 63)); ret(c, 1); }
IMPORT(KERNEL32, FlsGetValue) { ret(c, guest::load<uint64_t>(thisThread().teb + 0x1480 + 8 * (arg(c, 0) & 63))); }
IMPORT(KERNEL32, InitializeCriticalSectionEx) { memset(ptr<void>(arg(c, 0)), 0, 40); hostObj<CsObj>(arg(c, 0)); ret(c, 1); }
IMPORT(KERNEL32, GetCurrentProcessorNumber) { ret(c, (uint32_t)std::max(0, sched_getcpu())); }
IMPORT(KERNEL32, FlushProcessWriteBuffers) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
IMPORT(KERNEL32, FlsSetValue) { guest::store<uint64_t>(thisThread().teb + 0x1480 + 8 * (arg(c, 0) & 63), arg(c, 1)); ret(c, 1); }

// ---------------------------------------------------------------------------------------------------------------
// strings and code pages (the ANSI code page is taken as 1252; UTF-8 for CP_UTF8)
IMPORT(KERNEL32, GetACP) { ret(c, 1252); }
IMPORT(KERNEL32, GetOEMCP) { ret(c, 437); }
IMPORT(KERNEL32, IsValidCodePage) { ret(c, 1); }
IMPORT(KERNEL32, AreFileApisANSI) { ret(c, 1); }
IMPORT(KERNEL32, GetCPInfo)
{
	uint8_t* p = ptr<uint8_t>(arg(c, 1));
	memset(p, 0, 20);
	bool utf8 = arg(c, 0) == 65001;
	*(uint32_t*)p = utf8 ? 4 : 1;
	p[4] = '?';
	ret(c, 1);
}
IMPORT(KERNEL32, MultiByteToWideChar)
{
	uint32_t cp = (uint32_t)arg(c, 0);
	const char* s = ptr<const char>(arg(c, 2));
	int n = (int)arg(c, 3);
	uint64_t out = arg(c, 4);
	int cap = (int)arg(c, 5);
	std::string in = n < 0 ? std::string(s) + '\0' : std::string(s, (size_t)n);
	std::u16string w;
	if (cp == 65001) w = widen(in);
	else for (unsigned char ch : in) w += (char16_t)ch;   // 1252 ~ Latin-1 for the characters the game passes
	if (!cap) { ret(c, w.size()); return; }
	if ((int)w.size() > cap) { setLastError(122); ret(c, 0); return; }
	memcpy(ptr<void>(out), w.data(), w.size() * 2);
	ret(c, w.size());
}
IMPORT(KERNEL32, WideCharToMultiByte)
{
	uint32_t cp = (uint32_t)arg(c, 0);
	const char16_t* s = wstr(arg(c, 2));
	int n = (int)arg(c, 3);
	uint64_t out = arg(c, 4);
	int cap = (int)arg(c, 5);
	size_t len = n < 0 ? wlen(s) + 1 : (size_t)n;
	std::string a;
	if (cp == 65001) a = narrowN(s, len);
	else for (size_t i = 0; i < len; i++) a += s[i] < 256 ? (char)s[i] : '?';
	if (!cap) { ret(c, a.size()); return; }
	if ((int)a.size() > cap) { setLastError(122); ret(c, 0); return; }
	memcpy(ptr<void>(out), a.data(), a.size());
	ret(c, a.size());
}
IMPORT(KERNEL32, GetStringTypeW)
{
	// CT_CTYPE1 classes for each character
	uint32_t type = (uint32_t)arg(c, 0);
	const char16_t* s = wstr(arg(c, 1));
	int n = (int)arg(c, 2);
	uint16_t* o = ptr<uint16_t>(arg(c, 3));
	size_t len = n < 0 ? wlen(s) + 1 : (size_t)n;
	for (size_t i = 0; i < len; i++)
	{
		char16_t ch = s[i];
		uint16_t f = 0;
		if (type == 1)
		{
			if (ch >= 'A' && ch <= 'Z') f |= 0x1 | 0x100;
			if (ch >= 'a' && ch <= 'z') f |= 0x2 | 0x100;
			if (ch >= '0' && ch <= '9') f |= 0x4;
			if (ch == ' ' || (ch >= 9 && ch <= 13)) f |= 0x8;
			if (ch == ' ' || ch == '\t') f |= 0x40;
			if (ch < 32 || ch == 127) f |= 0x20;
			if ((ch >= '!' && ch <= '/') || (ch >= ':' && ch <= '@') || (ch >= '[' && ch <= '`') || (ch >= '{' && ch <= '~')) f |= 0x10;
			if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')) f |= 0x80;
			if (ch >= 0xc0 && ch < 0x250) f |= 0x100 | (ch < 0xe0 ? 0x1 : 0x2);
			if (ch >= 0x400 && ch < 0x460) f |= 0x100 | (ch < 0x430 ? 0x1 : 0x2);
			if (ch) f |= 0x200;   // C1_DEFINED
		}
		o[i] = f;
	}
	ret(c, 1);
}
static char16_t wlower(char16_t ch)
{
	if ((ch >= 'A' && ch <= 'Z') || (ch >= 0xc0 && ch <= 0xde && ch != 0xd7)) return ch + 32;
	if (ch >= 0x410 && ch <= 0x42f) return ch + 32;
	if (ch >= 0x400 && ch <= 0x40f) return ch + 80;
	return ch;
}
static char16_t wupper(char16_t ch)
{
	if ((ch >= 'a' && ch <= 'z') || (ch >= 0xe0 && ch <= 0xfe && ch != 0xf7)) return ch - 32;
	if (ch >= 0x430 && ch <= 0x44f) return ch - 32;
	if (ch >= 0x450 && ch <= 0x45f) return ch - 80;
	return ch;
}
IMPORT(KERNEL32, LCMapStringW)
{
	uint32_t flags = (uint32_t)arg(c, 1);
	const char16_t* s = wstr(arg(c, 2));
	int n = (int)arg(c, 3);
	uint64_t out = arg(c, 4);
	int cap = (int)arg(c, 5);
	size_t len = n < 0 ? wlen(s) + 1 : (size_t)n;
	if (!cap) { ret(c, len); return; }
	if ((int)len > cap) { setLastError(122); ret(c, 0); return; }
	char16_t* o = ptr<char16_t>(out);
	for (size_t i = 0; i < len; i++) o[i] = (flags & 0x100) ? wlower(s[i]) : (flags & 0x200) ? wupper(s[i]) : s[i];
	ret(c, len);
}
static int wcmp(const char16_t* a, size_t na, const char16_t* b, size_t nb, bool icase)
{
	for (size_t i = 0;; i++)
	{
		if (i == na || i == nb) return na == nb ? 0 : i == na ? -1 : 1;
		char16_t x = icase ? wlower(a[i]) : a[i], y = icase ? wlower(b[i]) : b[i];
		if (x != y) return x < y ? -1 : 1;
	}
}
IMPORT(KERNEL32, CompareStringW)
{
	const char16_t* a = wstr(arg(c, 2));
	int na = (int)arg(c, 3);
	const char16_t* b = wstr(arg(c, 4));
	int nb = (int)arg(c, 5);
	int r = wcmp(a, na < 0 ? wlen(a) : (size_t)na, b, nb < 0 ? wlen(b) : (size_t)nb, arg(c, 1) & 1);
	ret(c, (uint64_t)(r + 2));
}
IMPORT(KERNEL32, lstrcmpW) { const char16_t* a = wstr(arg(c, 0)); const char16_t* b = wstr(arg(c, 1)); ret(c, (uint64_t)(int64_t)wcmp(a, wlen(a), b, wlen(b), false)); }
IMPORT(KERNEL32, lstrcmpA) { ret(c, (uint64_t)(int64_t)strcmp(ptr<const char>(arg(c, 0)), ptr<const char>(arg(c, 1)))); }
// The Windows locale follows the game's text language (the game may derive its language from it)
namespace
{
struct Loc { const char* code; uint32_t lcid; const char16_t *name, *lang, *country, *iso, *ctry; };
const Loc locs[] = {
	{"en", 0x0409, u"en-US", u"English", u"United States", u"en", u"US"}, {"ru", 0x0419, u"ru-RU", u"Russian", u"Russia", u"ru", u"RU"},
	{"pl", 0x0415, u"pl-PL", u"Polish", u"Poland", u"pl", u"PL"}, {"de", 0x0407, u"de-DE", u"German", u"Germany", u"de", u"DE"},
	{"fr", 0x040c, u"fr-FR", u"French", u"France", u"fr", u"FR"}, {"it", 0x0410, u"it-IT", u"Italian", u"Italy", u"it", u"IT"},
	{"es", 0x0c0a, u"es-ES", u"Spanish", u"Spain", u"es", u"ES"}, {"esmx", 0x080a, u"es-MX", u"Spanish", u"Mexico", u"es", u"MX"},
	{"cz", 0x0405, u"cs-CZ", u"Czech", u"Czech Republic", u"cs", u"CZ"}, {"hu", 0x040e, u"hu-HU", u"Hungarian", u"Hungary", u"hu", u"HU"},
	{"jp", 0x0411, u"ja-JP", u"Japanese", u"Japan", u"ja", u"JP"}, {"kr", 0x0412, u"ko-KR", u"Korean", u"Korea", u"ko", u"KR"},
	{"zh", 0x0804, u"zh-CN", u"Chinese", u"China", u"zh", u"CN"}, {"tr", 0x041f, u"tr-TR", u"Turkish", u"Turkey", u"tr", u"TR"},
	{"br", 0x0416, u"pt-BR", u"Portuguese", u"Brazil", u"pt", u"BR"}, {"ar", 0x0401, u"ar-SA", u"Arabic", u"Saudi Arabia", u"ar", u"SA"},
};
const Loc& curLoc()
{
	for (auto& l : locs) if (config.gameLang == l.code) return l;
	return locs[0];
}
}
IMPORT(KERNEL32, GetUserDefaultLCID) { ret(c, curLoc().lcid); }
IMPORT(KERNEL32, GetUserDefaultLocaleName)
{
	static std::atomic<int> n{0};
	if (n++ < 3) log("GetUserDefaultLocaleName -> %s", narrow(curLoc().name).c_str());
	ret(c, putW(arg(c, 0), (uint32_t)arg(c, 1), curLoc().name) + 1);
}
IMPORT(KERNEL32, IsValidLocale) { ret(c, 1); }
IMPORT(KERNEL32, EnumSystemLocalesW) { ret(c, 1); }
IMPORT(KERNEL32, GetLocaleInfoW)
{
	uint32_t type = (uint32_t)arg(c, 1) & 0xffff;
	const Loc& l = curLoc();
	std::u16string v;
	switch (type)
	{
	case 0x1001: v = l.lang; break;               // LOCALE_SENGLANGUAGE
	case 0x1002: v = l.country; break;            // LOCALE_SENGCOUNTRY
	case 0x59: v = l.iso; break;                  // LOCALE_SISO639LANGNAME
	case 0x5a: v = l.ctry; break;                 // LOCALE_SISO3166CTRYNAME
	case 0x5c: v = l.name; break;                 // LOCALE_SNAME
	case 0x01: { char b[8]; snprintf(b, sizeof b, "%04x", l.lcid); for (char* p = b; *p; p++) v += (char16_t)*p; break; }   // LOCALE_ILANGUAGE
	case 0x0e: v = u"."; break;                   // decimal separator
	case 0x0f: v = u","; break;                   // thousands
	case 0x1004: v = l.lcid == 0x0419 ? u"1251" : u"1252"; break;   // ANSI code page
	case 0x0b: v = l.lcid == 0x0419 ? u"866" : u"437"; break;
	default: v = u""; break;
	}
	static std::atomic<int> logged{0};
	if (logged++ < 20) log("GetLocaleInfo(%x, %x) -> %s", (unsigned)arg(c, 0), type, narrow(v.c_str()).c_str());
	if (!arg(c, 3)) { ret(c, v.size() + 1); return; }
	ret(c, putW(arg(c, 2), (uint32_t)arg(c, 3), v) + 1);
}

// ---------------------------------------------------------------------------------------------------------------
// startup information, command line, environment
IMPORT(KERNEL32, GetStartupInfoW) { uint8_t* s = ptr<uint8_t>(arg(c, 0)); memset(s, 0, 104); *(uint32_t*)s = 104; }
static const std::string& cmdLineA()
{
	static std::string s = "\"C:\\Witcher3\\bin\\x64\\witcher3.exe\"" + (config.gameArgs.empty() ? std::string() : " " + config.gameArgs);
	return s;
}
static std::u16string& cmdLine()
{
	static std::u16string s = [] { std::u16string w; for (char ch : cmdLineA()) w += (char16_t)(unsigned char)ch; return w; }();
	return s;
}
IMPORT(KERNEL32, GetCommandLineW) { ret(c, (uint64_t)(uintptr_t)cmdLine().c_str()); }
IMPORT(KERNEL32, GetCommandLineA) { ret(c, (uint64_t)(uintptr_t)cmdLineA().c_str()); }
IMPORT(KERNEL32, GetEnvironmentStringsW)
{
	static std::u16string env = std::u16string(u"USERNAME=Geralt") + u'\0' + u"USERPROFILE=C:\\Users\\Geralt" + u'\0' + u"TEMP=C:\\Temp" + u'\0' +
		u"TMP=C:\\Temp" + u'\0' + u"windir=C:\\Windows" + u'\0' + u"NUMBER_OF_PROCESSORS=8" + u'\0' + u'\0';
	ret(c, (uint64_t)(uintptr_t)env.data());
}
IMPORT(KERNEL32, FreeEnvironmentStringsW) { ret(c, 1); }
IMPORT(KERNEL32, SetEnvironmentVariableA) { ret(c, 1); }
IMPORT(KERNEL32, ExpandEnvironmentStringsA) { std::string s = ptr<const char>(arg(c, 0)); ret(c, putA(arg(c, 1), (uint32_t)arg(c, 2), s) + 1); }
IMPORT(KERNEL32, GetComputerNameW) { uint32_t cap = guest::load<uint32_t>(arg(c, 1)); uint32_t n = putW(arg(c, 0), cap, u"KAER-MORHEN"); guest::store<uint32_t>(arg(c, 1), n); ret(c, n < cap); }

// ---------------------------------------------------------------------------------------------------------------
// modules: the exe itself and fake handles for the system DLLs (GetProcAddress gives stubs of implemented functions)
static std::mutex modMu;
static std::map<uint64_t, std::string> modules;   // fake handle -> lower-case dll name
static std::string lowerName(std::string s)
{
	for (auto& ch : s) ch = (char)tolower((unsigned char)ch);
	size_t k = s.find_last_of("\\/");
	if (k != std::string::npos) s = s.substr(k + 1);
	if (s.find('.') == std::string::npos) s += ".dll";
	return s;
}
// DLLs that are not there in the port: the game checks for them and goes on without (HairWorks, NVIDIA, Galaxy...)
static bool absentDll(const std::string& n)
{
	static const char* absent[] = {"gfsdk_hairworks.win64.dll", "nvapi64.dll", "nvpowerapi.dll", "physx3gpu_x64.dll", "physxupdateloader64.dll", "galaxy64.dll",
		"galaxy.dll", "atiadlxx.dll", "atiadlxy.dll", "nvcamerasdk64.dll", "xinput1_4.dll", "mscoree.dll", "apex_clothinggpu_x64.dll", "cudart64_50_35.dll"};
	for (auto* a : absent) if (n == a) return true;
	return false;
}
static uint64_t moduleHandle(const std::string& name)
{
	std::string n = lowerName(name);
	if (n == "witcher3.exe") return image.base;
	if (uint64_t b = moduleBase(n)) return b;
	if (absentDll(n)) return 0;
	std::lock_guard<std::mutex> l(modMu);
	for (auto& [h, m] : modules) if (m == n) return h;
	uint64_t h = 0x7ff800000000ull + modules.size() * 0x1000000ull;
	modules[h] = n;
	return h;
}
IMPORT(KERNEL32, GetModuleHandleW) { ret(c, arg(c, 0) ? moduleHandle(narrow(wstr(arg(c, 0)))) : image.base); }
IMPORT(KERNEL32, GetModuleHandleA) { ret(c, arg(c, 0) ? moduleHandle(ptr<const char>(arg(c, 0))) : image.base); }
IMPORT(KERNEL32, GetModuleHandleExW)
{
	uint32_t flags = (uint32_t)arg(c, 0);
	uint64_t h = (flags & 4) ? image.base : arg(c, 1) ? moduleHandle(narrow(wstr(arg(c, 1)))) : image.base;   // 4: FROM_ADDRESS
	if (arg(c, 2)) guest::store<uint64_t>(arg(c, 2), h);
	ret(c, h != 0);
}
static void loadLib(CPU* c, const std::string& name)
{
	uint64_t h = moduleHandle(name);
	log("LoadLibrary(%s) -> %llx", name.c_str(), (unsigned long long)h);
	if (!h) setLastError(126);
	ret(c, h);
}
IMPORT(KERNEL32, LoadLibraryW) { loadLib(c, narrow(wstr(arg(c, 0)))); }
IMPORT(KERNEL32, LoadLibraryA) { loadLib(c, ptr<const char>(arg(c, 0))); }
IMPORT(KERNEL32, LoadLibraryExW) { loadLib(c, narrow(wstr(arg(c, 0)))); }
IMPORT(KERNEL32, FreeLibrary) { ret(c, 1); }
IMPORT(KERNEL32, GetProcAddress)
{
	uint64_t h = arg(c, 0), np = arg(c, 1);
	if (h != image.base && h < 0x7ff800000000ull)
	{
		// a lifted DLL: its own export table
		std::string nm = np < 0x10000 ? "#" + std::to_string(np) : std::string(ptr<const char>(np));
		uint64_t a = moduleExport(h, nm);
		if (!a) setLastError(127);
		ret(c, a);
		return;
	}
	std::string dll;
	{
		std::lock_guard<std::mutex> l(modMu);
		auto it = modules.find(h);
		dll = it != modules.end() ? it->second : h == image.base ? "witcher3.exe" : "?";
	}
	std::string name = np < 0x10000 ? "#" + std::to_string(np) : std::string(ptr<const char>(np));
	uint64_t a = imports::procAddress(dll, name);
	log("GetProcAddress(%s, %s) -> %llx", dll.c_str(), name.c_str(), (unsigned long long)a);
	if (!a) setLastError(127);
	ret(c, a);
}
IMPORT(KERNEL32, GetModuleFileNameW)
{
	uint64_t h = arg(c, 0);
	std::u16string p = (h == 0 || h == image.base) ? u"C:\\Witcher3\\bin\\x64\\witcher3.exe" : u"C:\\Windows\\System32\\" + widen(modules.count(h) ? modules[h] : "unknown.dll");
	uint32_t cap = (uint32_t)arg(c, 2);
	if (cap <= p.size()) { putW(arg(c, 1), cap, p.substr(0, cap ? cap - 1 : 0)); setLastError(122); ret(c, cap); return; }
	ret(c, putW(arg(c, 1), cap, p));
}
IMPORT(KERNEL32, GetModuleFileNameA)
{
	uint64_t h = arg(c, 0);
	std::string p = (h == 0 || h == image.base) ? "C:\\Witcher3\\bin\\x64\\witcher3.exe" : h == moduleBase("physx3common_x64.dll") ? "C:\\Witcher3\\bin\\x64\\PhysX3Common_x64.dll" : "C:\\Windows\\System32\\unknown.dll";
	ret(c, putA(arg(c, 1), (uint32_t)arg(c, 2), p));
}
IMPORT(KERNEL32, GetSystemDirectoryW) { ret(c, putW(arg(c, 0), (uint32_t)arg(c, 1), u"C:\\Windows\\System32")); }
IMPORT(KERNEL32, RtlPcToFileHeader)
{
	uint64_t pc = arg(c, 0), b = (pc >= image.base && pc < image.base + image.size) ? image.base : 0;
	guest::store<uint64_t>(arg(c, 1), b);
	ret(c, b);
}
IMPORT(KERNEL32, RtlLookupFunctionEntry)
{
	// binary search in the image's .pdata
	uint64_t pc = arg(c, 0);
	if (arg(c, 1)) guest::store<uint64_t>(arg(c, 1), image.base);
	if (pc < image.base || pc >= image.base + image.size) { ret(c, 0); return; }
	uint32_t pe = guest::load<uint32_t>(image.base + 0x3c);
	uint32_t rva = guest::load<uint32_t>(image.base + pe + 24 + 112 + 8 * 3), size = guest::load<uint32_t>(image.base + pe + 24 + 112 + 8 * 3 + 4);
	uint32_t off = (uint32_t)(pc - image.base);
	int lo = 0, hi = (int)(size / 12) - 1;
	while (lo <= hi)
	{
		int mid = (lo + hi) / 2;
		uint64_t e = image.base + rva + 12ull * mid;
		uint32_t b = guest::load<uint32_t>(e), en = guest::load<uint32_t>(e + 4);
		if (off < b) hi = mid - 1; else if (off >= en) lo = mid + 1; else { ret(c, e); return; }
	}
	ret(c, 0);
}
IMPORT(KERNEL32, RtlCaptureContext) { memset(ptr<void>(arg(c, 0)), 0, 1232); }
IMPORT(KERNEL32, RtlVirtualUnwind) { ret(c, 0); }
IMPORT(KERNEL32, RtlCaptureStackBackTrace) { ret(c, 0); }
IMPORT(KERNEL32, RaiseException)
{
	uint32_t code = (uint32_t)arg(c, 0);
	if (code == 0x406d1388) { ret(c, 0); return; }   // SetThreadName for the debugger
	if (code == 0xe06d7363)
	{
		// a C++ throw: no unwinding yet
		fatal("C++ exception thrown (RaiseException 0xe06d7363) from %llx", (unsigned long long)guest::load<uint64_t>(c->r[RSP]));
	}
	fatal("RaiseException(%x) from %llx", code, (unsigned long long)guest::load<uint64_t>(c->r[RSP]));
}
IMPORT(KERNEL32, RtlUnwindEx) { fatal("RtlUnwindEx: exception unwinding not implemented"); }
