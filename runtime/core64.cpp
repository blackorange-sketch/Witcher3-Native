#include <cstring>
#include <set>
#include <string>
#include <sys/resource.h>
#include <sched.h>
#include <dlfcn.h>
// Logging, strings, paths, handles, threads and TEBs.
#include <dirent.h>
#include <sys/syscall.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <map>
#include <unordered_map>
#include <mutex>
#include <thread>

#include "rt64.h"

#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace rt
{
Config config;
FILE* logFile = nullptr;

static std::mutex logMu;
void log(const char* fmt, ...)
{
	char buf[4096];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	std::lock_guard<std::mutex> l(logMu);
	fprintf(stderr, "[w3 %u] %s\n", thisThread().tid, buf);
	if (logFile) { fprintf(logFile, "[%u] %s\n", thisThread().tid, buf); fflush(logFile); }
#ifdef __ANDROID__
	__android_log_print(ANDROID_LOG_INFO, "w3", "[%u] %s", thisThread().tid, buf);
#endif
}

void dumpRecentImports(ThreadCtx& t)
{
	log("last import calls of thread %u (oldest first):", t.tid);
	for (unsigned i = 0; i < 256; i++)
	{
		const ThreadCtx::Recent& r = t.recent[(t.recentPos + i) % 256];
		if (!r.name) continue;
		log("  %s(%llx, %llx) -> %llx  from %llx", r.name, (unsigned long long)r.a0, (unsigned long long)r.a1, (unsigned long long)r.ret, (unsigned long long)r.caller);
	}
}

void fatal(const char* fmt, ...)
{
	char buf[4096];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	fprintf(stderr, "[w3] FATAL: %s\n", buf);
	fflush(stderr);
	if (logFile) { fprintf(logFile, "FATAL: %s\n", buf); fflush(logFile); }
#ifdef __ANDROID__
	__android_log_print(ANDROID_LOG_ERROR, "w3", "FATAL: %s", buf);
#endif
	{ static std::atomic<bool> once{false}; if (!once.exchange(true)) dumpRecentImports(thisThread()); }
	_exit(70);
}

std::atomic<uint64_t> framesPresented{0};

// ---- strings
size_t wlen(const char16_t* s) { size_t n = 0; if (s) while (s[n]) n++; return n; }

std::string narrowN(const char16_t* s, size_t n)
{
	std::string o;
	o.reserve(n);
	for (size_t i = 0; i < n; i++)
	{
		uint32_t cp = s[i];
		if (cp >= 0xd800 && cp < 0xdc00 && i + 1 < n && s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000) { cp = 0x10000 + ((cp - 0xd800) << 10) + (s[i + 1] - 0xdc00); i++; }
		if (cp < 0x80) o += (char)cp;
		else if (cp < 0x800) { o += (char)(0xc0 | cp >> 6); o += (char)(0x80 | (cp & 0x3f)); }
		else if (cp < 0x10000) { o += (char)(0xe0 | cp >> 12); o += (char)(0x80 | ((cp >> 6) & 0x3f)); o += (char)(0x80 | (cp & 0x3f)); }
		else { o += (char)(0xf0 | cp >> 18); o += (char)(0x80 | ((cp >> 12) & 0x3f)); o += (char)(0x80 | ((cp >> 6) & 0x3f)); o += (char)(0x80 | (cp & 0x3f)); }
	}
	return o;
}
std::string narrow(const char16_t* s) { return s ? narrowN(s, wlen(s)) : std::string(); }

std::u16string widen(const std::string& s)
{
	std::u16string o;
	for (size_t i = 0; i < s.size();)
	{
		unsigned char ch = (unsigned char)s[i];
		uint32_t cp; int n;
		if (ch < 0x80) { cp = ch; n = 1; }
		else if ((ch >> 5) == 6) { cp = ch & 0x1f; n = 2; }
		else if ((ch >> 4) == 14) { cp = ch & 0x0f; n = 3; }
		else { cp = ch & 0x07; n = 4; }
		for (int k = 1; k < n && i + k < s.size(); k++) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3f);
		i += n;
		if (cp >= 0x10000) { cp -= 0x10000; o += (char16_t)(0xd800 + (cp >> 10)); o += (char16_t)(0xdc00 + (cp & 0x3ff)); }
		else o += (char16_t)cp;
	}
	return o;
}

uint32_t putW(uint64_t dst, uint32_t cap, const std::u16string& s)
{
	if (!dst || cap <= s.size()) return (uint32_t)s.size() + 1;
	memcpy((void*)(uintptr_t)dst, s.data(), s.size() * 2);
	((char16_t*)(uintptr_t)dst)[s.size()] = 0;
	return (uint32_t)s.size();
}
uint32_t putA(uint64_t dst, uint32_t cap, const std::string& s)
{
	if (!dst || cap <= s.size()) return (uint32_t)s.size() + 1;
	memcpy((void*)(uintptr_t)dst, s.data(), s.size());
	((char*)(uintptr_t)dst)[s.size()] = 0;
	return (uint32_t)s.size();
}

// ---- paths
std::string winGameDir() { return "C:\\Witcher3\\bin\\x64"; }

static std::string lower(std::string s) { for (auto& ch : s) ch = (char)tolower((unsigned char)ch); return s; }

// one path component looked up case-insensitively in a host directory
// Listings of directories in the game folder, cached: the game only reads there, and on Android's shared
// storage every stat/opendir is slow (the depot probes ~13000 directories that do not exist at start-up).
static std::mutex dirMu;
static std::unordered_map<std::string, std::shared_ptr<const DirList>> dirCache;
static bool inGameFolder(const std::string& host)
{
	const std::string& g = config.gameRoot;
	return !g.empty() && host.compare(0, g.size(), g) == 0 && (host.size() == g.size() || host[g.size()] == '/');
}
std::shared_ptr<const DirList> listDir(const std::string& host)
{
	bool cacheable = inGameFolder(host);
	if (cacheable)
	{
		std::lock_guard<std::mutex> l(dirMu);
		auto it = dirCache.find(host);
		if (it != dirCache.end()) return it->second;
	}
	auto d = std::make_shared<DirList>();
	if (DIR* h = opendir(host.c_str()))
	{
		d->exists = true;
		while (dirent* e = readdir(h))
		{
			d->names.push_back(e->d_name);
			d->byLower.emplace(lower(e->d_name), e->d_name);
		}
		closedir(h);
		// NTFS lists a folder sorted (by the upper-cased names), and the game depends on it: with readdir's order
		// "rupc.w3speech" came before "enpc.w3speech" and the game threw away the chosen language
		auto upperName = [](const std::string& x) { std::string u = x; for (auto& ch : u) ch = (char)toupper((unsigned char)ch); return u; };
		std::sort(d->names.begin(), d->names.end(), [&](const std::string& a, const std::string& b) {
			std::string ua = upperName(a), ub = upperName(b);
			return ua != ub ? ua < ub : a < b;
		});
	}
	if (cacheable)
	{
		std::lock_guard<std::mutex> l(dirMu);
		dirCache[host] = d;
	}
	return d;
}
void invalidateDirCache(const std::string& host)
{
	if (!inGameFolder(host)) return;
	std::lock_guard<std::mutex> l(dirMu);
	dirCache.clear();
}

// the entry of `dir` named `name` in any case; `found` = false when there is none
static std::string matchEntry(const std::string& dir, const std::string& name, bool& found)
{
	if (inGameFolder(dir))
	{
		auto d = listDir(dir);
		auto it = d->byLower.find(lower(name));
		found = it != d->byLower.end();
		return found ? it->second : name;
	}
	struct stat st;
	found = true;
	if (stat((dir + "/" + name).c_str(), &st) == 0) return name;
	std::string ln = lower(name);
	if (DIR* d = opendir(dir.c_str()))
	{
		while (dirent* e = readdir(d)) if (lower(e->d_name) == ln) { std::string r = e->d_name; closedir(d); return r; }
		closedir(d);
	}
	found = false;
	return name;
}

std::u16string& currentDir() { static std::u16string d = u"C:\\Witcher3\\bin\\x64"; return d; }

std::string hostPath(const std::string& winPath)
{
	std::string p = winPath;
	for (auto& ch : p) if (ch == '\\') ch = '/';
	if (p.compare(0, 4, "//?/") == 0) p = p.substr(4);
	std::string lp = lower(p);
	std::string root, rest;
	bool game = lp.compare(0, 11, "c:/witcher3") == 0 && (lp.size() == 11 || lp[11] == '/');
	// the game folder is read-only for the game: its case-insensitive lookups are cached (each one costs a
	// stat per path component, slow on Android's shared storage)
	static std::mutex cacheMu;
	static std::unordered_map<std::string, std::string> cache;
	if (game)
	{
		std::lock_guard<std::mutex> l(cacheMu);
		auto it = cache.find(lp);
		if (it != cache.end()) return it->second;
	}
	if (game) { root = config.gameRoot; rest = p.substr(11); }
	else if (lp.size() >= 2 && lp[1] == ':') { root = config.dataRoot + "/drive_" + lp.substr(0, 1); rest = p.size() > 3 ? p.substr(3) : ""; }
	else
	{
		// relative to the current directory (the game sets it to C:\Witcher3\bin)
		std::string cd = narrow(currentDir().c_str());
		if (cd.size() < 2 || cd[1] != ':') cd = "C:\\Witcher3\\bin\\x64";
		if (lp.size() >= 1 && lp[0] == '/') cd = cd.substr(0, 2);   // "\x" = root of the current drive
		return hostPath(cd + "\\" + winPath);
	}
	std::string out = root;
	bool missing = false;
	size_t i = 0;
	while (i <= rest.size())
	{
		size_t j = rest.find('/', i);
		if (j == std::string::npos) j = rest.size();
		std::string comp = rest.substr(i, j - i);
		if (comp == "..") { size_t k = out.rfind('/'); if (k != std::string::npos && k > 0) out = out.substr(0, k); }
		else if (!comp.empty() && comp != ".")
		{
			// below a missing component nothing exists: no more lookups
			bool found = false;
			out += "/" + (missing ? comp : matchEntry(out, comp, found));
			if (!found) missing = true;
		}
		i = j + 1;
	}
	if (game)
	{
		std::lock_guard<std::mutex> l(cacheMu);
		cache[lp] = out;
	}
	else if (!config.fastRoot.empty())
	{
		// the settings files the game rewrites every 10-20 s while it runs (delete, back up, write): on Android's
		// shared storage that is 30-60 ms on the main thread each time (a hitch). They live in the app's internal
		// storage instead (prepareUserSettings brings in a newer copy from Documents at start).
		static const char* names[] = {"/user.settings", "/user.settings.bak", "/input.settings", "/input.settings.bak"};
		std::string lo = lower(out);
		for (const char* n : names)
		{
			size_t k = strlen(n);
			if (lo.size() > k && lo.compare(lo.size() - k, k, n) == 0 && lo.find("/documents/the witcher 3/") != std::string::npos)
				return config.fastRoot + "/settings" + n;
		}
	}
	return out;
}

// ---- handles
static std::mutex hMu;
static std::map<uint64_t, Object*> handles;
static uint64_t nextHandle = 0x100;
uint64_t newHandle(Object* o) { std::lock_guard<std::mutex> l(hMu); uint64_t h = nextHandle; nextHandle += 4; handles[h] = o; return h; }
Object* getHandle(uint64_t h, Kind k)
{
	std::lock_guard<std::mutex> l(hMu);
	auto it = handles.find(h);
	if (it == handles.end() || (k != KNone && it->second->kind != k)) return nullptr;
	return it->second;
}
bool closeHandle(uint64_t h)
{
	std::lock_guard<std::mutex> l(hMu);
	auto it = handles.find(h);
	if (it == handles.end()) return false;
	handles.erase(it);   // objects are kept alive (threads may still wait on them)
	return true;
}

// ---- threads
static thread_local ThreadCtx tctx;
thread_local ThreadCtx* tctxPtr = nullptr;
ThreadCtx& thisThreadSlow() { tctxPtr = &tctx; return tctx; }

// every 10 s: each guest thread's import calls and the last import it called (hangs and slow loading show up here)
static std::mutex thrMu;
static std::vector<ThreadCtx*> threads;
std::string (*watchExtra)() = nullptr;
std::atomic<uint64_t> refreshNs{0}, lastVsyncNs{0};
std::atomic<uint64_t> frameMaxNs{0}, framesLate{0}, framesVeryLate{0};
std::atomic<uint64_t> readCount{0}, readBytes{0}, readNs{0}, readMaxNs{0}, readMainNs{0};
static std::mutex vtMu;
static std::map<uint64_t, std::string> methodNames;   // host method address -> "ctx.Map"
void nameVtable(uint64_t obj, const char* prefix, const char* const* names, size_t n)
{
	uint64_t vt = guest::load<uint64_t>(obj);
	std::lock_guard<std::mutex> l(vtMu);
	for (size_t i = 0; i < n; i++) methodNames.emplace(guest::load<uint64_t>(vt + 8 * i), std::string(prefix) + names[i]);
}
std::string hostMethodName(uint64_t addr)
{
	{
		std::lock_guard<std::mutex> l(vtMu);
		auto it = methodNames.find(addr);
		if (it != methodNames.end()) return it->second;
	}
	Dl_info info{};
	char b[64];
	if (dladdr((void*)(uintptr_t)addr, &info) && info.dli_fname)
		snprintf(b, sizeof b, "%s+%llx", strrchr(info.dli_fname, '/') ? strrchr(info.dli_fname, '/') + 1 : info.dli_fname, (unsigned long long)(addr - (uint64_t)(uintptr_t)info.dli_fbase));
	else snprintf(b, sizeof b, "host %llx", (unsigned long long)addr);
	return b;
}
static std::atomic<ThreadCtx*> byTid[1 << 15];
ThreadCtx* threadByHostTid(int tid) { ThreadCtx* t = byTid[tid & 0x7fff].load(std::memory_order_relaxed); return t && t->hostTid == tid ? t : nullptr; }
// The fast cores: every CPU but the slowest cluster (Snapdragon 8 Gen 2: cpu0-2 are the A510s). A game thread moved
// onto a little core for a moment makes a frame late, and the frame limiter shows it as a stutter.
static bool bigCoreMask(cpu_set_t& set, cpu_set_t* prime = nullptr)
{
	long mx[64];
	int n = 0;
	long lo = -1, hi = -1;
	for (; n < 64; n++)
	{
		char path[96];
		snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", n);
		FILE* f = fopen(path, "r");
		if (!f) break;
		if (fscanf(f, "%ld", &mx[n]) != 1) mx[n] = 0;
		fclose(f);
		if (lo < 0 || mx[n] < lo) lo = mx[n];
		if (mx[n] > hi) hi = mx[n];
	}
	if (n < 2 || lo == hi) return false;
	CPU_ZERO(&set);
	int k = 0;
	for (int i = 0; i < n; i++) if (mx[i] > lo) { CPU_SET(i, &set); k++; }
	if (prime)
	{
		// the fastest cluster (8 Gen 2: cpu7, the X3): only when the other fast cores stay enough for the rest
		CPU_ZERO(prime);
		int p = 0;
		for (int i = 0; i < n; i++) if (mx[i] == hi) { CPU_SET(i, prime); p++; }
		if (p == 0 || k - p < 3) CPU_ZERO(prime);
	}
	return k > 0;
}
// DXVK's shader compiler threads (dxvk-shader-*) on the slow cores: compiling a new shader then no longer takes a
// fast core from the game's frame. A watcher places new ones every 2 s.
[[maybe_unused]] static void placeShaderThreads(const cpu_set_t& big)
{
	cpu_set_t little;
	CPU_ZERO(&little);
	int n = 0;
	for (int i = 0; i < 64; i++)
	{
		char path[96];
		snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d", i);
		if (access(path, F_OK) != 0) break;
		if (!CPU_ISSET(i, &big)) { CPU_SET(i, &little); n++; }
	}
	if (!n) return;
	std::thread([little] {
		std::set<int> done;
		for (;;)
		{
			if (DIR* d = opendir("/proc/self/task"))
			{
				while (dirent* e = readdir(d))
				{
					if (e->d_name[0] == '.') continue;
					int tid = atoi(e->d_name);
					if (done.count(tid)) continue;
					char path[64], comm[32] = "";
					snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
					if (FILE* f = fopen(path, "r")) { if (fgets(comm, sizeof comm, f)) comm[strcspn(comm, "\n")] = 0; fclose(f); }
					if (strncmp(comm, "dxvk-shader", 11) == 0)
					{
						sched_setaffinity(tid, sizeof little, &little);
						done.insert(tid);
					}
				}
				closedir(d);
			}
			std::this_thread::sleep_for(std::chrono::seconds(2));
		}
	}).detach();
	log("DXVK shader compiler threads go to the slow cores");
}
// The game's main thread runs its frame alone (the logic, the world's streaming): the long frames are its. It gets
// the fastest core to itself (8 Gen 2: the X3, ~15% faster than the A715s); every other game thread stays off it.
static cpu_set_t coreSet, primeSet, restSet;
static int coresOk = -1;
static bool primeOk = false;
static void initCores()
{
	static std::once_flag once;
	std::call_once(once, [] {
		coresOk = bigCoreMask(coreSet, &primeSet) ? 1 : 0;
		primeOk = coresOk == 1 && CPU_COUNT(&primeSet) > 0;
		restSet = coreSet;
		if (primeOk) for (int i = 0; i < CPU_SETSIZE; i++) if (CPU_ISSET(i, &primeSet)) CPU_CLR(i, &restSet);
		std::string cores, prime;
		for (int i = 0; i < 64; i++) if (coresOk == 1 && CPU_ISSET(i, &restSet)) cores += " " + std::to_string(i);
		for (int i = 0; i < 64; i++) if (primeOk && CPU_ISSET(i, &primeSet)) prime += " " + std::to_string(i);
		log("game threads on the fast cores:%s%s%s", coresOk == 1 ? cores.c_str() : " (no clusters found)",
			primeOk ? "; the main thread alone on the fastest:" : "", prime.c_str());
	});
}
void placeThread()
{
	if (!config.bigCores) return;
	initCores();
	if (coresOk == 1) sched_setaffinity(0, sizeof restSet, &restSet);
}
// the threads a frame waits for (the game's main thread, the one that presents): ahead of the rest
void raisePriority(const char* what)
{
	focusTids[what[0] == 'm' ? 0 : 1].store((int)syscall(SYS_gettid));
	int r = setpriority(PRIO_PROCESS, 0, -10);
	if (what[0] == 'm' && config.bigCores)
	{
		initCores();
		if (primeOk) sched_setaffinity(0, sizeof primeSet, &primeSet);
	}
	log("priority of the %s thread: %s", what, r == 0 ? "raised (-10)" : "unchanged");
}
void registerThread(ThreadCtx* t)
{
	t->hostTid = (int)syscall(SYS_gettid);
	placeThread();
	byTid[t->hostTid & 0x7fff].store(t, std::memory_order_relaxed);
	std::lock_guard<std::mutex> l(thrMu);
	threads.push_back(t);
}
std::vector<std::pair<int, unsigned>> threadIds()
{
	std::lock_guard<std::mutex> l(thrMu);
	std::vector<std::pair<int, unsigned>> v;
	for (ThreadCtx* t : threads) v.push_back({t->hostTid, t->tid});
	return v;
}
void unregisterThread(ThreadCtx* t) { ThreadCtx* e = t; byTid[t->hostTid & 0x7fff].compare_exchange_strong(e, nullptr); std::lock_guard<std::mutex> l(thrMu); threads.erase(std::remove(threads.begin(), threads.end(), t), threads.end()); }
void startWatchdog()
{
	std::thread([] {
		std::map<ThreadCtx*, uint64_t> prev;
		for (;;)
		{
			std::this_thread::sleep_for(std::chrono::seconds(10));   // (sleep() returned at every SIGPROF of the profiler: 25 lines a second)
			std::string line;
			std::lock_guard<std::mutex> l(thrMu);
			for (ThreadCtx* t : threads)
			{
				uint64_t n = t->importCalls.load(std::memory_order_relaxed);
				char b[160];
				snprintf(b, sizeof b, " t%u:%llu(+%llu) %s@%llx;", t->tid, (unsigned long long)n, (unsigned long long)(n - prev[t]), t->lastImport, (unsigned long long)t->lastCaller);
				line += b;
				prev[t] = n;
			}
			if (watchExtra) line += " " + watchExtra();
			log("[watch]%s", line.c_str());
		}
	}).detach();
}
static std::atomic<uint32_t> tidCounter{0x1000};
uint32_t newTid() { return tidCounter += 4; }


uint64_t newStack(size_t size, uint64_t& low)
{
	void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (p == MAP_FAILED) fatal("guest stack of %zu bytes", size);
	low = (uint64_t)(uintptr_t)p;
	return low + size;
}

// TEB (x64): NtTib.StackBase +8, StackLimit +0x10, Self +0x30, ClientId +0x40/+0x48, ThreadLocalStoragePointer +0x58,
// PEB +0x60, LastErrorValue +0x68, TlsSlots +0x1480, TlsExpansionSlots +0x1780
uint64_t makeTeb(uint64_t stackLow, uint64_t stackHigh, uint32_t tid)
{
	void* p = mmap(nullptr, 0x2000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	uint64_t t = (uint64_t)(uintptr_t)p;
	guest::store<uint64_t>(t + 0x08, stackHigh);
	guest::store<uint64_t>(t + 0x10, stackLow);
	guest::store<uint64_t>(t + 0x30, t);
	guest::store<uint64_t>(t + 0x40, (uint64_t)getpid());
	guest::store<uint64_t>(t + 0x48, tid);
	guest::store<uint64_t>(t + 0x60, image.peb);
	// static TLS: slot array with the block of the image (index 0)
	void* arr = calloc(64, 8);
	((uint64_t*)arr)[0] = newTlsBlock();
	guest::store<uint64_t>(t + 0x58, (uint64_t)(uintptr_t)arr);
	return t;
}
}
