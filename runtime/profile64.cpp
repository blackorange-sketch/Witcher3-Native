// A sampling profiler for the phone: a host thread signals the game threads in turn (SIGPROF through tgkill, about
// 2000 samples a second in all); the handler stores the interrupted pc. Every 20 s the samples are resolved with
// dladdr (lifted functions are exported as f_<guest address>) and the busiest functions are logged, per game thread
// and overall, with the frame rate (IDXGISwapChain::Present calls) of the interval.
#include <dirent.h>
#include <dlfcn.h>
#include <signal.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cxxabi.h>
#include <map>
#include <mutex>
#include <ctime>
#include <string>
#include <thread>
#include <vector>
#include "rt64.h"

namespace
{
struct Sample { uint64_t pc; int tid; bool wait, focus; const char* imp; uint64_t caller, host, t; };
// a sample the focus sampler asked for (the main and presenting threads, 500 a second each: hitches need detail);
// the 20 s report leaves them out so its shares stay even
std::atomic<int> focusPending[2];
constexpr size_t RING = 1 << 16;
Sample ring[RING];
std::atomic<size_t> head{0};
std::atomic<long> gpuBusySum{0}, gpuN{0}, gpuMhzSum{0}, gpuMhzN{0}, gpuTempSum{0}, gpuTempN{0}, maxMhz{0};

void onProf(int, siginfo_t*, void* uc)
{
#if defined(__aarch64__)
	uint64_t pc = ((ucontext_t*)uc)->uc_mcontext.pc;
#elif defined(__x86_64__)
	uint64_t pc = ((ucontext_t*)uc)->uc_mcontext.gregs[REG_RIP];
#else
	uint64_t pc = 0;
#endif
	// stopped in a system call (futex, ioctl, poll...): the instruction before the pc is the call itself
	bool wait = false;
#if defined(__aarch64__)
	// (a blocking call the signal interrupts is restarted: the kernel puts the pc back on the svc itself)
	if (pc >= 4 && (pc & 3) == 0) wait = *(const uint32_t*)(uintptr_t)(pc - 4) == 0xd4000001u || *(const uint32_t*)(uintptr_t)pc == 0xd4000001u;   // svc #0
#elif defined(__x86_64__)
	if (pc >= 2) wait = *(const uint16_t*)(uintptr_t)(pc - 2) == 0x050f || *(const uint16_t*)(uintptr_t)pc == 0x050f;   // syscall
#endif
	int tid = (int)syscall(SYS_gettid);
	// a game thread: what it was in (the import or D3D method running, and the guest code that called it)
	const char* imp = nullptr;
	uint64_t caller = 0, host = 0;
	if (rt::ThreadCtx* t = rt::threadByHostTid(tid))
	{
		host = t->inHost;
		if (host) caller = t->hostCaller;
		else { imp = t->lastImport; caller = t->lastCaller; }
	}
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	bool focus = false;
	for (auto& f : focusPending) { int e = tid; if (f.compare_exchange_strong(e, 0)) focus = true; }
	size_t i = head.fetch_add(1, std::memory_order_relaxed);
	ring[i % RING] = {pc, tid, wait, focus, imp, caller, host, (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec};
}

std::string name(uint64_t pc);

// Hitches: a frame far over its time (from the Present hook) is explained from the samples of that moment: per
// thread, how much of it was work, at what, and where it waited.
std::mutex hitchMu;
std::vector<std::pair<uint64_t, uint64_t>> hitches;
int hitchBudget = 4;   // explained hitches left until the next profile report (hitchMu)
void explainHitches()
{
	std::vector<std::pair<uint64_t, uint64_t>> hs;
	{ std::lock_guard<std::mutex> l(hitchMu); hs.swap(hitches); }
	for (auto& h : hs)
	{
		uint64_t from = h.first, to = h.second;
		size_t end = head.load();
		struct Th { unsigned total = 0, busy = 0; std::map<std::string, unsigned> what; };
		std::map<int, Th> th;
		for (size_t k = 0; k < RING && k < end; k++)
		{
			const Sample& s = ring[(end - 1 - k) % RING];
			if (s.t > to) continue;
			if (s.t < from) break;
			Th& t = th[s.tid];
			t.total++;
			char b[200];
			if (s.wait)
			{
				if (s.host) snprintf(b, sizeof b, "wait in %s@%llx", rt::hostMethodName(s.host).c_str(), (unsigned long long)s.caller);
				else if (s.imp) snprintf(b, sizeof b, "wait in %s@%llx", s.imp, (unsigned long long)s.caller);
				else snprintf(b, sizeof b, "wait");
			}
			else
			{
				t.busy++;
				snprintf(b, sizeof b, "%s", name(s.pc).c_str());
			}
			t.what[b]++;
		}
		std::map<int, unsigned> guestTid;
		for (auto& t : rt::threadIds()) guestTid[t.first] = t.second;
		std::vector<std::pair<double, int>> order;
		// the main and presenting threads first, then the busiest of all others (DXVK's and the driver's too)
		for (auto& e : th)
			if (e.second.total >= 3)
				order.push_back({(double)e.second.busy / e.second.total + (e.first == rt::focusTids[0].load() || e.first == rt::focusTids[1].load() ? 2.0 : 0.0), e.first});
		std::sort(order.rbegin(), order.rend());
		rt::log("hitch: a frame of %.0f ms", (to - from) / 1e6);
		// exact spots (symbol + offset) in the two frame threads: where inside a function the time goes
		{
			std::map<std::string, unsigned> spots;
			unsigned all = 0;
			for (size_t k = 0; k < RING && k < end; k++)
			{
				const Sample& s = ring[(end - 1 - k) % RING];
				if (s.t > to) continue;
				if (s.t < from) break;
				if (s.wait || (s.tid != rt::focusTids[0].load() && s.tid != rt::focusTids[1].load())) continue;
				Dl_info di{};
				char b[160];
				if (dladdr((void*)(uintptr_t)s.pc, &di) && di.dli_sname) snprintf(b, sizeof b, "%s+%llx", di.dli_sname, (unsigned long long)(s.pc - (uint64_t)(uintptr_t)di.dli_saddr));
				else continue;
				spots[b]++;
				all++;
			}
			std::vector<std::pair<unsigned, std::string>> v;
			for (auto& e : spots) v.push_back({e.second, e.first});
			std::sort(v.rbegin(), v.rend());
			std::string line;
			for (size_t q = 0; q < v.size() && q < 6; q++) { char b[200]; snprintf(b, sizeof b, " %s %u;", v[q].second.c_str(), v[q].first); line += b; }
			if (all) rt::log("hitch:   hot spots (of %u samples):%s", all, line.c_str());
		}
		for (size_t j = 0; j < order.size() && j < 7; j++)
		{
			if (order[j].first < 0.05) break;
			int tid = order[j].second;
			Th& t = th[tid];
			char comm[32] = "?", path[64];
			snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
			if (FILE* f = fopen(path, "r")) { if (fgets(comm, sizeof comm, f)) comm[strcspn(comm, "\n")] = 0; fclose(f); }
			std::vector<std::pair<unsigned, std::string>> v;
			for (auto& w : t.what) v.push_back({w.second, w.first});
			std::sort(v.rbegin(), v.rend());
			std::string line;
			for (size_t q = 0; q < v.size() && q < 4; q++) { char b[260]; snprintf(b, sizeof b, " %s %.0f%%;", v[q].second.c_str(), 100.0 * v[q].first / t.total); line += b; }
			rt::log("hitch:   %s/%d (game thread %u) busy %.0f%% —%s", comm, tid, guestTid.count(tid) ? guestTid[tid] : 0, 100.0 * t.busy / t.total, line.c_str());
		}
	}
}

std::string name(uint64_t pc)
{
	Dl_info info{};
	if (!dladdr((void*)(uintptr_t)pc, &info)) return "?";
	if (info.dli_sname)
	{
		const char* s = info.dli_sname;
		if (!strncmp(s, "_Z11f_", 6) || !strncmp(s, "_Z12f_", 6)) { const char* e = strchr(s + 4, 'P'); return std::string(s + 4, e ? e - s - 4 : strlen(s + 4)); }
		int st = 0;
		char* d = abi::__cxa_demangle(s, nullptr, nullptr, &st);
		std::string r = st == 0 && d ? d : s;
		free(d);
		if (r.size() > 60) r = r.substr(0, 60);
		return r;
	}
	const char* f = info.dli_fname ? strrchr(info.dli_fname, '/') : nullptr;
	// no symbol (local functions of the system libraries, memcpy variants...): the library and a 4 KB bucket
	char b[32];
	snprintf(b, sizeof b, "+%llx", (unsigned long long)((pc - (uint64_t)(uintptr_t)info.dli_fbase) & ~0xfffull));
	return std::string(f ? f + 1 : "?") + b;
}
}

namespace rt
{
std::atomic<int> focusTids[2];
void noteHitch(uint64_t from, uint64_t to)
{
	// the long ones explained, a few per report (the profile line counts them all)
	std::lock_guard<std::mutex> l(hitchMu);
	if (to - from >= 120000000ull && hitchBudget > 0 && hitches.size() < 4) { hitches.push_back({from, to}); hitchBudget--; }
}
void startProfiler()
{
	struct sigaction sa{};
	sa.sa_sigaction = onProf;
	sa.sa_flags = SA_SIGINFO | SA_RESTART;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGPROF, &sa, nullptr);
	log("profiler: on");
	// the sampler: one game thread every 0.5 ms
	std::thread([] {
		size_t k = 0;
		for (;;)
		{
			std::this_thread::sleep_for(std::chrono::microseconds(500));
			// every thread of the process: DXVK's (dxvk-cs, dxvk-submit...) and the driver's too, not only the game's
			static std::vector<int> tids;
			if (k % 2000 == 0 || tids.empty())
			{
				tids.clear();
				if (DIR* d = opendir("/proc/self/task"))
				{
					while (dirent* e = readdir(d)) if (e->d_name[0] != '.') tids.push_back(atoi(e->d_name));
					closedir(d);
				}
			}
			if (tids.empty()) continue;
			int tid = tids[k++ % tids.size()];
			if (tid != (int)syscall(SYS_gettid)) syscall(SYS_tgkill, getpid(), tid, SIGPROF);
		}
	}).detach();
	// the focus sampler: the main thread and the presenting thread every 2 ms
	std::thread([] {
		for (;;)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			int ids[2] = {focusTids[0].load(), focusTids[1].load()};
			for (int j = 0; j < 2; j++)
				if (ids[j] > 0) { focusPending[j].store(ids[j]); syscall(SYS_tgkill, getpid(), ids[j], SIGPROF); }
		}
	}).detach();
	// the GPU's load (Adreno: kgsl sysfs, when the app may read it), sampled every 0.25 s: is the frame rate the GPU's?
	std::thread([] {
		for (;;)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(250));
			int busy = -1;
			long mhz = -1;
			auto num = [](const char* path, long& v) { FILE* f = fopen(path, "r"); if (!f) return false; bool ok = fscanf(f, "%ld", &v) == 1; fclose(f); return ok; };
			if (FILE* f = fopen("/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", "r")) { if (fscanf(f, "%d", &busy) != 1) busy = -1; fclose(f); }
			long v;
			if (num("/sys/class/kgsl/kgsl-3d0/clock_mhz", v) && v > 0) mhz = v;
			else if (num("/sys/class/kgsl/kgsl-3d0/devfreq/cur_freq", v) && v > 0) mhz = v / 1000000;
			else if (num("/sys/class/kgsl/kgsl-3d0/gpuclk", v) && v > 0) mhz = v / 1000000;
			if (num("/sys/class/kgsl/kgsl-3d0/temp", v) && v > 0) { gpuTempSum += v > 1000 ? v / 1000 : v; gpuTempN++; }
			static bool told = false;
			if (!told && maxMhz.load() == 0)
			{
				if (num("/sys/class/kgsl/kgsl-3d0/max_clock_mhz", v) && v > 0) maxMhz = v;
				else if (num("/sys/class/kgsl/kgsl-3d0/devfreq/max_freq", v) && v > 0) maxMhz = v / 1000000;
				else maxMhz = -1;
				told = true;
			}
			if (busy >= 0) { gpuBusySum += busy; gpuN++; }
			if (mhz > 0) { gpuMhzSum += mhz; gpuMhzN++; }
		}
	}).detach();
	// the report
	std::thread([] {
		size_t done = 0;
		uint64_t frames0 = framesPresented.load();
		auto t0 = std::chrono::steady_clock::now();
		for (;;)
		{
			for (int k = 0; k < 20; k++) { std::this_thread::sleep_for(std::chrono::seconds(1)); explainHitches(); }
			size_t end = head.load(), n = end - done;
			if (n > RING) { done = end - RING; n = RING; }
			auto t1 = std::chrono::steady_clock::now();
			uint64_t frames1 = framesPresented.load();
			double secs = std::chrono::duration<double>(t1 - t0).count();
			std::map<int, unsigned> guestTid;
			for (auto& t : threadIds()) guestTid[t.first] = t.second;
			std::map<uint64_t, std::string> names;
			std::map<std::string, unsigned> overall;
			std::map<int, std::map<std::string, unsigned>> perThread;
			std::map<int, unsigned> threadTotal;
			std::map<int, std::map<std::string, unsigned>> waitsOf, d3dOf;   // per game thread: where it waits; D3D methods at work
			std::map<uint64_t, std::string> hostNames;
			auto hostName = [&](uint64_t a) { auto it = hostNames.find(a); if (it == hostNames.end()) it = hostNames.emplace(a, hostMethodName(a)).first; return it->second; };
			std::map<std::string, std::map<uint64_t, unsigned>> exact;   // per library bucket: the exact offsets
			for (size_t i = done; i < end; i++)
			{
				const Sample& s = ring[i % RING];
				if (s.focus) continue;
				std::string nm;
				if (s.wait) nm = "syscall";
				else
				{
					auto it = names.find(s.pc);
					if (it == names.end()) it = names.emplace(s.pc, name(s.pc)).first;
					nm = it->second;
				}
				if (s.host || s.imp)
				{
					char b[160];
					if (s.host) snprintf(b, sizeof b, "%s@%llx", hostName(s.host).c_str(), (unsigned long long)s.caller);
					else snprintf(b, sizeof b, "%s@%llx", s.imp, (unsigned long long)s.caller);
					if (s.wait) waitsOf[s.tid][b]++;
					else if (s.host) d3dOf[s.tid][hostName(s.host)]++;
				}
				overall[nm]++;
				if (!s.wait && nm.find(".so+") != std::string::npos)
				{
					Dl_info di{};
					if (dladdr((void*)(uintptr_t)s.pc, &di)) exact[nm][s.pc - (uint64_t)(uintptr_t)di.dli_fbase]++;
				}
				perThread[s.tid][nm]++;
				threadTotal[s.tid]++;
			}
			done = end;
			// waiting (futex, sleep, poll) is not work: per thread the share of samples at work and what it was
			auto idle = [](const std::string& f) {
				return f == "syscall" || f == "nanosleep" || f == "clock_nanosleep" || f == "epoll_pwait" || f == "__epoll_pwait" || f == "poll" ||
					f == "ppoll" || f == "read" || f == "__futex_wait" || f == "sched_yield" || f == "pthread_cond_wait" || f == "pthread_cond_timedwait";
			};
			{
				long gb = gpuBusySum.exchange(0), gn = gpuN.exchange(0), gm = gpuMhzSum.exchange(0), gmn = gpuMhzN.exchange(0), gt = gpuTempSum.exchange(0), gtn = gpuTempN.exchange(0);
				char g[120] = "GPU load unknown";
				if (gn) snprintf(g, sizeof g, "GPU busy %ld%%, clock %ld of %ld MHz, %ld C", gb / gn, gmn ? gm / gmn : -1, maxMhz.load(), gtn ? gt / gtn : -1);
				log("profile: %.1f fps, %zu samples, %s; frames late %llu (very late %llu), longest %.0f ms", (frames1 - frames0) / secs, n, g,
					(unsigned long long)framesLate.exchange(0), (unsigned long long)framesVeryLate.exchange(0), frameMaxNs.exchange(0) / 1e6);
				// the game's file reads (all threads; the main thread's share is what a frame waits for)
				uint64_t rc = readCount.exchange(0), rb = readBytes.exchange(0), rn = readNs.exchange(0), rm = readMaxNs.exchange(0), rmain = readMainNs.exchange(0);
				log("profile: file reads %llu, %.1f MB, %.0f ms in all (%.1f MB/s while reading), longest %.1f ms; on the main thread %.0f ms",
					(unsigned long long)rc, rb / 1048576.0, rn / 1e6, rn ? rb / 1048576.0 / (rn / 1e9) : 0.0, rm / 1e6, rmain / 1e6);
			}
			auto top = [&](const std::map<std::string, unsigned>& m, size_t k) {
				std::vector<std::pair<unsigned, std::string>> v;
				for (auto& e : m) if (!idle(e.first)) v.push_back({e.second, e.first});
				std::sort(v.rbegin(), v.rend());
				if (v.size() > k) v.resize(k);
				return v;
			};
			unsigned busyAll = 0;
			for (auto& e : overall) if (!idle(e.first)) busyAll += e.second;
			{ std::lock_guard<std::mutex> l(hitchMu); hitchBudget = 4; }
			int lib = 0;
			for (auto& e : top(overall, 10))
			{
				log("profile:   %5.1f%% of the work  %s", 100.0 * e.first / std::max(busyAll, 1u), e.second.c_str());
				// a library bucket (no symbol): its hottest exact offsets, to resolve against the unstripped library
				auto x = exact.find(e.second);
				if (x != exact.end() && e.first * 50 >= busyAll && lib++ < 3)
				{
					std::vector<std::pair<unsigned, uint64_t>> v;
					for (auto& o : x->second) v.push_back({o.second, o.first});
					std::sort(v.rbegin(), v.rend());
					std::string line;
					for (size_t q = 0; q < v.size() && q < 8; q++) { char b[48]; snprintf(b, sizeof b, " %llx:%u", (unsigned long long)v[q].second, v[q].first); line += b; }
					log("profile:            at%s", line.c_str());
				}
			}
			std::vector<std::pair<double, int>> order;
			for (auto& pt : perThread)
			{
				unsigned busy = 0;
				for (auto& e : pt.second) if (!idle(e.first)) busy += e.second;
				order.push_back({(double)busy / threadTotal[pt.first], pt.first});
			}
			std::sort(order.rbegin(), order.rend());
			int shown = 0;
			auto tid0 = [](int t) { return t == rt::focusTids[0].load() || t == rt::focusTids[1].load(); };
			for (auto& o : order)
			{
				// the frame's threads always, the others when they work (10%+), at most 8 lines
				bool focusT = tid0(o.second);
				if (!focusT && (o.first < 0.10 || shown >= 8)) continue;
				shown++;
				int tid = o.second;
				char comm[32] = "?";
				char path[64];
				snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
				if (FILE* f = fopen(path, "r")) { if (fgets(comm, sizeof comm, f)) comm[strcspn(comm, "\n")] = 0; fclose(f); }
				std::string line;
				unsigned busy = 0;
				for (auto& e : perThread[tid]) if (!idle(e.first)) busy += e.second;
				for (auto& e : top(perThread[tid], 6)) { char b[128]; snprintf(b, sizeof b, " %s %.0f%%;", e.second.c_str(), 100.0 * e.first / std::max(busy, 1u)); line += b; }
				log("profile: %s/%d (game thread %u): busy %.0f%% —%s", comm, tid, guestTid.count(tid) ? guestTid[tid] : 0, 100 * o.first, line.c_str());
				// where its waiting time goes, and its time inside D3D methods (shares of all its samples)
				auto list = [&](std::map<std::string, unsigned>& m, size_t k) {
					std::vector<std::pair<unsigned, std::string>> v;
					for (auto& e : m) v.push_back({e.second, e.first});
					std::sort(v.rbegin(), v.rend());
					std::string r;
					for (size_t j = 0; j < v.size() && j < k; j++) { char b[200]; snprintf(b, sizeof b, " %s %.0f%%;", v[j].second.c_str(), 100.0 * v[j].first / threadTotal[tid]); r += b; }
					return r;
				};
				if (focusT && waitsOf.count(tid)) log("profile:     waits:%s", list(waitsOf[tid], 4).c_str());
				if (focusT && d3dOf.count(tid)) log("profile:     in d3d:%s", list(d3dOf[tid], 5).c_str());
			}
			frames0 = frames1;
			t0 = t1;
		}
	}).detach();
}
}
