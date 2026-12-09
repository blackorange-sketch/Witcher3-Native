#include "imports64.h"

#include <sys/mman.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <mutex>

namespace imports
{
namespace
{
constexpr size_t MaxEntries = 1 << 16, Stride = 16;
std::map<std::string, HostFn>& registry() { static std::map<std::string, HostFn> r; return r; }
std::vector<Entry>& entries() { static std::vector<Entry> e = [] { std::vector<Entry> v; v.reserve(MaxEntries); return v; }(); return e; }   // never reallocates
std::atomic<size_t> published{0};
std::mutex mu;
std::map<std::string, uint64_t> bound;   // key -> stub (one stub per import, shared by IAT and GetProcAddress)
uint64_t stubBase = 0;

std::string key(std::string dll, const std::string& name)
{
	std::transform(dll.begin(), dll.end(), dll.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	if (dll.size() < 4 || dll.compare(dll.size() - 4, 4, ".dll") != 0) dll += ".dll";
	return dll + "!" + name;
}

uint64_t add(const std::string& dll, const std::string& name, HostFn fn, uint64_t user)
{
	if (entries().size() >= MaxEntries) { fprintf(stderr, "too many import stubs\n"); abort(); }
	uint64_t stub = stubBase + entries().size() * Stride;
	static const std::set<std::string> noisy = {"EnterCriticalSection", "LeaveCriticalSection", "TryEnterCriticalSection",
		"EncodePointer", "DecodePointer", "TlsGetValue", "TlsSetValue", "FlsGetValue", "FlsSetValue", "GetLastError",
		"SetLastError", "HeapAlloc", "HeapFree", "HeapReAlloc", "HeapSize", "QueryPerformanceCounter", "GetCurrentThreadId",
		"AcquireSRWLockExclusive", "ReleaseSRWLockExclusive", "AcquireSRWLockShared", "ReleaseSRWLockShared",
		"InterlockedFlushSList", "InterlockedPushEntrySList", "InterlockedPopEntrySList", "GetTickCount", "timeGetTime",
		"Sleep", "SwitchToThread", "WaitForSingleObject", "SetEvent", "ResetEvent", "DeleteCriticalSection",
		"InitializeCriticalSectionAndSpinCount", "InitializeCriticalSection", "InitializeCriticalSectionEx",
		"WakeConditionVariable", "WakeAllConditionVariable", "SleepConditionVariableCS", "SleepConditionVariableSRW"};
	entries().push_back({dll, name, stub, fn, 0, user, noisy.count(name) > 0});
	published = entries().size();
	return stub;
}
}

thread_local Entry* current = nullptr;

void init()
{
	// a block no guest code or data can occupy: its addresses only ever identify import stubs
	void* p = mmap(nullptr, MaxEntries * Stride, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (p == MAP_FAILED) { perror("stub block"); abort(); }
	stubBase = (uint64_t)(uintptr_t)p;
}

void registerFn(const char* dll, const char* name, HostFn fn) { registry()[key(dll, name)] = fn; }

uint64_t bind(const std::string& dll, const std::string& name)
{
	std::lock_guard<std::mutex> l(mu);
	std::string k = key(dll, name);
	if (auto it = bound.find(k); it != bound.end()) return it->second;
	auto r = registry().find(k);
	uint64_t s = add(dll, name, r == registry().end() ? nullptr : r->second, 0);
	bound[k] = s;
	return s;
}

uint64_t addDynamic(const std::string& dll, const std::string& name, HostFn fn, uint64_t user)
{
	std::lock_guard<std::mutex> l(mu);
	return add(dll, name, fn, user);
}

uint64_t procAddress(const std::string& dll, const std::string& name)
{
	if (registry().find(key(dll, name)) == registry().end()) return 0;
	return bind(dll, name);
}

Entry* lookup(uint64_t a)
{
	if (a < stubBase || (a - stubBase) % Stride) return nullptr;
	size_t i = (a - stubBase) / Stride;
	return i < published ? &entries()[i] : nullptr;
}

const std::vector<Entry>& all() { return entries(); }
}
