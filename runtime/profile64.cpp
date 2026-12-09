// A sampling profiler for the phone: a host thread signals the game threads in turn (SIGPROF through tgkill, about
// 2000 samples a second in all); the handler stores the interrupted pc. Every 20 s the samples are resolved with
// dladdr (lifted functions are exported as f_<guest address>) and the busiest functions are logged, per game thread
// and overall, with the frame rate (IDXGISwapChain::Present calls) of the interval.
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
#include <string>
#include <thread>
#include <vector>
#include "rt64.h"

namespace
{
struct Sample { uint64_t pc; int tid; };
constexpr size_t RING = 1 << 16;
Sample ring[RING];
std::atomic<size_t> head{0};

void onProf(int, siginfo_t*, void* uc)
{
#if defined(__aarch64__)
	uint64_t pc = ((ucontext_t*)uc)->uc_mcontext.pc;
#elif defined(__x86_64__)
	uint64_t pc = ((ucontext_t*)uc)->uc_mcontext.gregs[REG_RIP];
#else
	uint64_t pc = 0;
#endif
	size_t i = head.fetch_add(1, std::memory_order_relaxed);
	ring[i % RING] = {pc, (int)syscall(SYS_gettid)};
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
	return std::string(f ? f + 1 : "?") + "+?";
}
}

namespace rt
{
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
			auto ids = threadIds();
			if (ids.empty()) continue;
			auto& t = ids[k++ % ids.size()];
			if (t.first) syscall(SYS_tgkill, getpid(), t.first, SIGPROF);
		}
	}).detach();
	// the report
	std::thread([] {
		size_t done = 0;
		uint64_t frames0 = framesPresented.load();
		auto t0 = std::chrono::steady_clock::now();
		for (;;)
		{
			std::this_thread::sleep_for(std::chrono::seconds(20));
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
			for (size_t i = done; i < end; i++)
			{
				const Sample& s = ring[i % RING];
				auto it = names.find(s.pc);
				if (it == names.end()) it = names.emplace(s.pc, name(s.pc)).first;
				overall[it->second]++;
				perThread[s.tid][it->second]++;
				threadTotal[s.tid]++;
			}
			done = end;
			log("profile: %.1f fps, %zu samples", (frames1 - frames0) / secs, n);
			auto top = [](const std::map<std::string, unsigned>& m, size_t k) {
				std::vector<std::pair<unsigned, std::string>> v;
				for (auto& e : m) v.push_back({e.second, e.first});
				std::sort(v.rbegin(), v.rend());
				if (v.size() > k) v.resize(k);
				return v;
			};
			for (auto& e : top(overall, 30)) log("profile:   %5.1f%%  %s", 100.0 * e.first / std::max<size_t>(n, 1), e.second.c_str());
			for (auto& pt : perThread)
			{
				std::string line;
				for (auto& e : top(pt.second, 6)) { char b[128]; snprintf(b, sizeof b, " %s %.0f%%;", e.second.c_str(), 100.0 * e.first / threadTotal[pt.first]); line += b; }
				log("profile: thread %u (%u samples):%s", guestTid.count(pt.first) ? guestTid[pt.first] : 0, threadTotal[pt.first], line.c_str());
			}
			frames0 = frames1;
			t0 = t1;
		}
	}).detach();
}
}
