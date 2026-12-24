#include <cmath>
#include <ctime>
#include <cerrno>
// DXGI and D3D11 through DXVK (libdxvk_dxgi.so, libdxvk_d3d11.so). The entry points are imports; everything after
// that is COM calls on the DXVK objects themselves (hostcall64.cpp). The swap chain creation is translated so the
// game's window handle becomes the host window that DXVK's WSI draws into.
#include <dlfcn.h>

#include <mutex>
#include <map>
#include <thread>
#include <chrono>
#include <vector>
#include <algorithm>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstring>

#ifdef W3_ADRENOTOOLS
#include <adrenotools/driver.h>
#endif

#include "hostcall64.h"
#include "imports64.h"
#include "rt64.h"
#include "wsi64.h"
#include "pacelevel.h"
#include "shaderdump64.h"
#include "terrain64.h"

using namespace rt;

namespace
{
void* dxgiLib = nullptr;
void* d3d11Lib = nullptr;

// ---- Turnip's GPU trace (Mesa u_trace, MESA_GPU_TRACES=print): every render pass, blit and dispatch with its GPU
// start and end, stamped inside the driver where the work really runs (DXVK's own timestamps around a pass fire
// before a tiler renders it). Written into a pipe; this thread pairs start_X / end_X, sums the time per kind and
// logs the costliest every 20 s.
static void gpuTraceThread(std::string path)
{
	int fd = open(path.c_str(), O_RDONLY);   // waits for the driver to open it
	if (fd < 0) { log("gpu trace: %s: %s", path.c_str(), strerror(errno)); return; }
	FILE* f = fdopen(fd, "r");
	log("gpu trace: the driver writes it");
	struct Stat { double ns = 0; uint64_t n = 0; };
	std::map<std::string, Stat> stats;
	std::map<std::string, std::pair<uint64_t, std::string>> open_;   // X -> (start, start's details)
	std::map<std::string, int> seen;
	auto last = std::chrono::steady_clock::now();
	int raw = 0;
	char* line = nullptr; size_t cap = 0;
	while (getline(&line, &cap, f) > 0)
	{
		(void)raw;
		// "<timestamp>   +<delta>: <event> key=value, key=value" (the print format)
		char* p = line;
		while (*p == ' ' || *p == '\t') p++;
		char* end;
		unsigned long long ts = strtoull(p, &end, 10);
		if (end == p) continue;
		char* colon = strchr(end, ':');
		if (!colon) continue;
		char* ev = colon + 1;
		while (*ev == ' ') ev++;
		char* evEnd = ev;
		while (*evEnd && *evEnd != ' ' && *evEnd != '\n') evEnd++;
		std::string name(ev, evEnd);
		std::string full(evEnd);
		while (!full.empty() && (full.back() == '\n' || full.back() == ' ' || full.back() == '\r')) full.pop_back();
		// the first few of every event as the driver wrote them (what its fields are)
		if (seen[name]++ < 2) log("gpu trace raw: %s%s", name.c_str(), full.c_str());
		// details that tell kinds apart: without handles, counts and addresses
		std::string details;
		{
			size_t i = 0;
			while (i < full.size())
			{
				size_t j = full.find(',', i);
				if (j == std::string::npos) j = full.size();
				std::string kv = full.substr(i, j - i);
				while (!kv.empty() && kv[0] == ' ') kv.erase(0, 1);
				bool drop = kv.find("handle") != std::string::npos || kv.find("Count") != std::string::npos || kv.find("count") != std::string::npos ||
					kv.find("Flags") != std::string::npos || kv.find("appName") != std::string::npos || kv.find("engineName") != std::string::npos ||
					kv.find("hash") != std::string::npos || kv.find("Bandwidth") != std::string::npos || kv.find("_at_draw") != std::string::npos;
				if (!drop && !kv.empty()) { if (!details.empty()) details += ", "; details += kv; }
				i = j + 1;
			}
			if (details.size() > 110) details.resize(110);
		}
		if (name.compare(0, 6, "start_") == 0) open_[name.substr(6)] = {ts, details};
		else if (name.compare(0, 4, "end_") == 0)
		{
			auto it = open_.find(name.substr(4));
			if (it != open_.end() && ts >= it->second.first)
			{
				// the pass's kind: its start's details and its end's (the end tells why it ran as it did)
				std::string both = it->second.second;
				if (!details.empty()) both += (both.empty() ? "" : " | ") + details;
				std::string key = name.substr(4) + (both.empty() ? "" : ": " + both);
				auto& st = stats[key];
				st.ns += (double)(ts - it->second.first); st.n++;
				open_.erase(it);
			}
		}
		auto now = std::chrono::steady_clock::now();
		if (now - last > std::chrono::seconds(20))
		{
			double secs = std::chrono::duration<double>(now - last).count();
			last = now;
			std::vector<std::pair<double, std::string>> order;
			std::map<std::string, double> byKind;
			for (auto& kv : stats)
			{
				order.push_back({kv.second.ns, kv.first});
				byKind[kv.first.substr(0, kv.first.find(':'))] += kv.second.ns;
			}
			std::sort(order.rbegin(), order.rend());
			std::string kinds;
			for (auto& k : byKind) if (k.second / 1e6 / secs >= 1.0) { char b[80]; snprintf(b, sizeof b, " %s %.0f ms/s", k.first.c_str(), k.second / 1e6 / secs); kinds += b; }
			log("gpu trace: per second of GPU time:%s", kinds.c_str());
			for (size_t i = 0; i < order.size() && i < 15; i++)
			{
				auto& st = stats[order[i].second];
				log("gpu trace:   %6.1f ms/s %6.1f x/s %6.2f ms each  %s", st.ns / 1e6 / secs, st.n / secs, st.n ? st.ns / 1e6 / st.n : 0.0, order[i].second.c_str());
			}
			stats.clear();
		}
	}
	log("gpu trace: the driver closed it");
	fclose(f);
}

static void startGpuTrace()
{
	std::string dir = config.fastRoot.empty() ? config.dataRoot : config.fastRoot;
	std::string path = dir + "/gputrace.fifo";
	unlink(path.c_str());
	if (mkfifo(path.c_str(), 0600) != 0) { log("gpu trace: mkfifo %s: %s", path.c_str(), strerror(errno)); return; }
	setenv("MESA_GPU_TRACES", "print", 1);
	setenv("MESA_GPU_TRACEFILE", path.c_str(), 1);
	std::thread(gpuTraceThread, path).detach();
}

namespace pace { void done(uint64_t); int64_t take(uint64_t); void presented(uint64_t, int64_t, int64_t); void refreshCycle(int64_t); void hostLog(const char*); }

void loadDxvk()
{
	static std::once_flag once;
	std::call_once(once, [] {
		wsi::init();
#ifdef W3_ADRENOTOOLS
		// a driver of our own (Turnip): the Qualcomm driver lacks shaderInt64, which DXVK requires
		if (!config.vkDriver.empty())
		{
			size_t k = config.vkDriver.find_last_of('/');
			std::string dir = config.vkDriver.substr(0, k + 1), name = config.vkDriver.substr(k + 1);
			void* vk = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM, nullptr, (config.nativeLibDir + "/").c_str(), dir.c_str(), name.c_str(), nullptr, nullptr);
			void* gipa = vk ? dlsym(vk, "vkGetInstanceProcAddr") : nullptr;
			log("Vulkan driver %s: %s", name.c_str(), gipa ? "loaded" : (vk ? "no vkGetInstanceProcAddr" : dlerror()));
			if (gipa) { char b[32]; snprintf(b, sizeof b, "%llx", (unsigned long long)(uintptr_t)gipa); setenv("DXVK_ANDROID_GIPA", b, 1); }
		}
		else log("Vulkan: the system driver");
#endif
		// frame pacing: DXVK calls these (util_android_pace.h in the DXVK patch)
		{
			char b[160];
			snprintf(b, sizeof b, "%llx,%llx,%llx,%llx,%llx", (unsigned long long)(uintptr_t)&pace::done, (unsigned long long)(uintptr_t)&pace::take,
				(unsigned long long)(uintptr_t)&pace::presented, (unsigned long long)(uintptr_t)&pace::refreshCycle, (unsigned long long)(uintptr_t)&pace::hostLog);
			setenv("DXVK_ANDROID_PACE", b, 1);
			// with the profiler: DXVK times every render pass on the GPU (a frame capture's breakdown, in the log)
			// with the profiler: Turnip's own GPU timing of its render passes (u_trace), read from a pipe
			if (config.profile) startGpuTrace();
		}
		std::string dir = getenv("W3_DXVK_DIR") ? getenv("W3_DXVK_DIR") : ".";
		dxgiLib = dlopen((dir + "/libdxvk_dxgi.so").c_str(), RTLD_NOW | RTLD_GLOBAL);
		if (!dxgiLib) dxgiLib = dlopen("libdxvk_dxgi.so", RTLD_NOW | RTLD_GLOBAL);
		d3d11Lib = dlopen((dir + "/libdxvk_d3d11.so").c_str(), RTLD_NOW | RTLD_GLOBAL);
		if (!d3d11Lib) d3d11Lib = dlopen("libdxvk_d3d11.so", RTLD_NOW | RTLD_GLOBAL);
		log("DXVK: dxgi %s, d3d11 %s", dxgiLib ? "loaded" : dlerror(), d3d11Lib ? "loaded" : dlerror());
	});
}

static uint64_t nowNs() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }

// ---- frame pacing (launcher: FRAME PACING, with a FRAME LIMIT), as in RA3 Native
// The limiter hands frames over on a steady cadence; the GPU then takes a varying time for each, and a frame that is
// ready late misses its refresh (one frame shown twice, the next one skipped: a jerk). With VK_GOOGLE_display_timing
// (DXVK, util_android_pace.h) every frame asks for its time on the screen, a fixed delay after it was handed over,
// half a refresh before a refresh: the screen then shows frames exactly one period apart whatever the GPU did.
// The delay adapts (pacelevel.h): the late frames are counted at each delay and the best one kept.
std::atomic<int64_t> pacePeriod{0};   // the limiter's period (0: no frame limit)
std::atomic<bool> paceOn{false};      // FRAME PACING: frames ask for their time (off: measured only)
namespace pace
{
std::atomic<int64_t> refreshReal{0};   // the screen's refresh as display timing reports it
std::mutex mu;
struct Pending { uint64_t id; int64_t done, want; };
Pending pend[32];
int64_t doneAt[32];
uint64_t doneId[32];
int64_t lastIdeal = 0;   // the time wanted before it was moved to a refresh
int64_t lastWant = 0, refresh = 0, phase = 0, lastActual = 0, lastActualWant = 0;
PaceLevel level;
uint64_t presents = 0, shown = 0, missed = 0, stalls = 0, gaps = 0, evenGaps = 0, asked = 0, taken = 0;
int64_t sumGap = 0, worstGap = 0, sumDelay = 0, sumShown = 0, shownN = 0;
// the late frames: was the frame ready by the time it asked for (earliest <= want: the screen's side missed it,
// a compositor late on the GPU) or not (the game's GPU work was not done)
uint64_t lateReady = 0, lateNotReady = 0, lateUnknown = 0;
int64_t lateBehind = 0;   // sum of (earliest - want) over the late frames that were not ready

void done(uint64_t id)
{
	std::lock_guard<std::mutex> l(mu);
	doneAt[id % 32] = (int64_t)nowNs(); doneId[id % 32] = id;
}
int64_t take(uint64_t id)
{
	int64_t P = pacePeriod.load(std::memory_order_relaxed);
	std::lock_guard<std::mutex> l(mu);
	static bool told = false;
	if (!told) { told = true; log("pacing: %s", paceOn.load() ? "the screen takes each frame's time (VK_GOOGLE_display_timing)" : "off, the screen's times only measured"); }
	if (!P || doneId[id % 32] != id) { lastWant = 0; return 0; }
	presents++;
	if (!paceOn.load(std::memory_order_relaxed))
	{
		// measured only: the frame shows as soon as it is ready; "want" is when it was handed over
		pend[(uint32_t)id % 32] = {(uint32_t)id, doneAt[id % 32], doneAt[id % 32]};
		lastWant = 0;
		return 0;
	}
	int64_t R = refresh ? refresh : (int64_t)refreshNs.load(std::memory_order_relaxed);
	int64_t t = doneAt[id % 32], want = t + P * level.level / 4;
	if (lastWant)
	{
		// keep the cadence while it stays near done + delay; a period of 1 1/3 refreshes counts on from the exact time
		// (from the refresh it was moved to, each frame would be moved up again: 30 fps instead of 45)
		int64_t nom = (R > 0 && std::llabs(P - (P + R / 2) / R * R) > R / 20 ? lastIdeal : lastWant) + P;
		if (want > nom - P / 2 && want < nom + P / 4) want = nom;
	}
	lastIdeal = want;
	int64_t ph = phase ? phase : (int64_t)lastVsyncNs.load(std::memory_order_relaxed);
	if (R > 0 && ph)
	{
		int64_t d = want - ph, k = d / R + (d % R > 0 ? 1 : 0);   // the first refresh at or after want
		want = ph + k * R - R / 2;
	}
	lastWant = want;
	pend[(uint32_t)id % 32] = {(uint32_t)id, t, want};
	sumDelay += want - t; taken++;
	if (want > (int64_t)nowNs() + 1000000) { asked++; return want; }
	return 0;
}
void presented(uint64_t id, int64_t actual, int64_t earliest)
{
	int64_t P = pacePeriod.load(std::memory_order_relaxed);
	std::lock_guard<std::mutex> l(mu);
	if (actual <= 0 || !P) return;
	phase = actual;   // refreshes happen at actual + k * refresh
	Pending p = pend[id % 32];
	if (p.id != id) return;
	int64_t R = refresh ? refresh : (int64_t)refreshNs.load(std::memory_order_relaxed);
	if (R <= 0) R = 8333333;
	shown++;
	if (p.done) { sumShown += actual - p.done; shownN++; }
	bool late = false;
	if (lastActual)
	{
		int64_t g = actual - lastActual;
		if (g > 3 * P) stalls++;   // the game itself stalled (loading, a hitch): no delay hides that
		else
		{
			gaps++; sumGap += g; worstGap = std::max(worstGap, g);
			if (std::llabs(g - P) < 2000000) evenGaps++;
		}
		int64_t a = p.want - lastActualWant;
		if (!paceOn.load(std::memory_order_relaxed)) a = P;   // measured only: every gap over a period and a half is late
		if (std::llabs(a - P) < R / 2 && g > P + R / 2 && g <= P + 2 * R)
		{
			missed++; late = true;
			if (earliest <= 0) lateUnknown++;
			else if (earliest <= p.want + R / 2 + 1000000) lateReady++;   // earliest is a refresh: the one after want
			else { lateNotReady++; lateBehind += earliest - p.want; }
		}
	}
	lastActual = actual; lastActualWant = p.want;
	if (level.frame(late)) lastWant = 0;   // another delay: a new cadence
	if (shown % 900 == 0)
	{
		std::string lv;
		for (int i = PaceLevel::kMin; i <= PaceLevel::kMax; i++)
			if (level.seen[i]) { char b[40]; snprintf(b, sizeof b, " %.0f ms %.1f%%", P * i / 4e6, 100.0 * level.rate[i]); lv += b; }
		log("pacing: %llu frames presented, 900 shown (%lld dropped by the system)", (unsigned long long)presents, (long long)presents - 900);
		presents = 0;
		log("pacing: %llu of 900 frames late, %llu stalls of the game; %.0f%% of the gaps within 2 ms of %.1f ms (average %.2f, longest %.1f); asked %.1f ms after handing over (%llu of %llu in time), on the screen after %.1f ms; delay now %.0f ms, late by delay:%s",
			(unsigned long long)missed, (unsigned long long)stalls, gaps ? 100.0 * evenGaps / gaps : 0.0, P / 1e6, gaps ? sumGap / 1e6 / gaps : 0.0, worstGap / 1e6,
			taken ? sumDelay / 1e6 / taken : 0.0, (unsigned long long)asked, (unsigned long long)taken, shownN ? sumShown / 1e6 / shownN : 0.0, P * level.level / 4e6, lv.c_str());
		log("pacing: of the late frames %llu were ready in time (the screen side missed them), %llu were not (GPU, %.1f ms behind on average), %llu unknown",
			(unsigned long long)lateReady, (unsigned long long)lateNotReady, lateNotReady ? lateBehind / 1e6 / lateNotReady : 0.0, (unsigned long long)lateUnknown);
		lateReady = lateNotReady = lateUnknown = 0; lateBehind = 0;
		missed = stalls = gaps = evenGaps = asked = taken = 0; sumGap = worstGap = sumDelay = sumShown = shownN = 0;
	}
}
void hostLog(const char* line) { log("%s", line); }
void refreshCycle(int64_t ns)
{
	std::lock_guard<std::mutex> l(mu);
	if (ns > 0) refreshReal.store(ns, std::memory_order_relaxed);
	if (ns > 0 && std::llabs(ns - refresh) > 100000) { refresh = ns; log("pacing: screen refresh %.1f Hz (display timing)", 1e9 / ns); }
}
}

// IDXGISwapChain::Present (vtable 8) counted: the loading screen of the Android app goes when frames come
void present(CPU* c, uint64_t addr)
{
	static thread_local bool raised = false;
	if (!raised) { raised = true; raisePriority("presenting"); }
	// the launcher's frame limit: even frame times (40 on a 120 Hz screen: every third refresh) instead of a rate
	// that wanders between refreshes and stutters
	if (config.fpsLimit > 0)
	{
		static uint64_t next = 0;
		uint64_t now = nowNs(), period = 1000000000ull / (uint64_t)config.fpsLimit;
		uint64_t refresh = refreshNs.load(std::memory_order_relaxed), vsync = lastVsyncNs.load(std::memory_order_relaxed);
		// the screen's real refresh from display timing when known: Android reports 60.0 Hz for a screen that runs at
		// 60.2, and 33.33 ms frames on a 33.22 ms pair of refreshes drift off it (one frame shown late every few seconds)
		{
			int64_t real = pace::refreshReal.load(std::memory_order_relaxed);
			if (real > 0 && refresh && std::llabs(real - (int64_t)refresh) < (int64_t)refresh / 50) refresh = (uint64_t)real;
		}
		// A limit the screen's rate does not divide (45, or 40 while Android keeps 60 Hz): the rate asked for is kept,
		// frames stay on the screen for 1, 1, 2 refreshes in turn (45 on 60 Hz). Less even than 30 or 60, but it is
		// what was chosen; it used to fall to the nearest even rate below (30).
		if (refresh)
		{
			uint64_t k = (period + refresh / 2) / refresh;
			if (k * refresh < period - refresh / 50) k++;
			if (k < 1) k = 1;
			bool even = k * refresh < period + period / 20;
			if (even) period = k * refresh;
			static uint64_t told = 0;
			if (told == 0 || std::llabs((int64_t)told - (int64_t)period) > 200000)
			{
				told = period;
				if (even) log("frame limit: %.1f fps (every %llu refreshes of %.1f Hz)", 1e9 / period, (unsigned long long)k, 1e9 / refresh);
				else log("frame limit: %.1f fps on a %.1f Hz screen: frames last %llu or %llu refreshes in turn", 1e9 / period, 1e9 / refresh, (unsigned long long)(k - 1), (unsigned long long)k);
			}
		}
		// with the screen's vsync known and the limit dividing its rate (40 on 120 Hz): frames every N refreshes,
		// handed over half a refresh after a vsync, so a little lateness never moves one to another refresh
		bool locked = false;
		if (refresh && vsync)
		{
			double n = (double)period / (double)refresh;
			uint64_t ni = (uint64_t)(n + 0.5);
			if (ni >= 1 && std::fabs(n - (double)ni) < 0.02) { period = ni * refresh; locked = true; }
		}
		if (next <= now || next - now > period * 2) next = now + period;   // late (or the first frame): start over
		if (locked)
		{
			int64_t phase = (int64_t)((next - vsync) % refresh) - (int64_t)(refresh / 2);
			if (next > vsync) next -= phase;
			if (next <= now) next += refresh;
		}
		pacePeriod.store((int64_t)period, std::memory_order_relaxed);
		paceOn.store(config.framePacing, std::memory_order_relaxed);
		timespec ts{(time_t)(next / 1000000000ull), (long)(next % 1000000000ull)};
		while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {}
		next += period;
	}
	using F = int32_t (*)(uint64_t, uint64_t, uint64_t);
	c->r[RAX] = (uint32_t)((F)(uintptr_t)addr)(arg(c, 0), (uint32_t)arg(c, 1), (uint32_t)arg(c, 2));
	framesPresented.fetch_add(1, std::memory_order_relaxed);
	// frame times for the profiler: the longest, and how many took over 1.5x / 3x the target (or 25 ms)
	{
		static uint64_t last = 0;
		uint64_t t = nowNs();
		if (last)
		{
			uint64_t dt = t - last, target = config.fpsLimit > 0 ? 1000000000ull / (uint64_t)config.fpsLimit : 25000000ull;
			if (dt > frameMaxNs.load(std::memory_order_relaxed)) frameMaxNs.store(dt, std::memory_order_relaxed);
			if (dt > target * 3 / 2) framesLate.fetch_add(1, std::memory_order_relaxed);
			if (dt > target * 3) framesVeryLate.fetch_add(1, std::memory_order_relaxed);
			if (config.profile && dt > target * 5 / 2 && dt > 70000000ull) noteHitch(last, t);
		}
		last = t;
	}
}
void hookPresent(uint64_t swapChain)
{
	if (!swapChain) return;
	uint64_t vt = guest::load<uint64_t>(swapChain);
	hostcall::addSpecial(guest::load<uint64_t>(vt + 8 * 8), present);
}

// DXGI_SWAP_CHAIN_DESC.OutputWindow (+48) / CreateSwapChainForHwnd(hwnd): the guest HWND -> host window
void createSwapChain(CPU* c, uint64_t addr)
{
	uint64_t desc = arg(c, 2);
	std::vector<uint8_t> copy(desc ? 72 : 0);
	if (desc) { memcpy(copy.data(), ptr<void>(desc), 72); guest::store<uint64_t>((uint64_t)(uintptr_t)copy.data() + 48, (uint64_t)(uintptr_t)wsi::hostWindow(guest::load<uint64_t>(desc + 48))); }
	using F = int32_t (*)(uint64_t, uint64_t, uint64_t, uint64_t);
	int32_t hr = ((F)(uintptr_t)addr)(arg(c, 0), arg(c, 1), desc ? (uint64_t)(uintptr_t)copy.data() : 0, arg(c, 3));
	log("IDXGIFactory::CreateSwapChain -> %08x", (unsigned)hr);
	if (hr >= 0 && arg(c, 3)) hookPresent(guest::load<uint64_t>(arg(c, 3)));
	c->r[RAX] = (uint32_t)hr;
}
void createSwapChainForHwnd(CPU* c, uint64_t addr)
{
	using F = int32_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
	int32_t hr = ((F)(uintptr_t)addr)(arg(c, 0), arg(c, 1), (uint64_t)(uintptr_t)wsi::hostWindow(arg(c, 2)), arg(c, 3), arg(c, 4), arg(c, 5), arg(c, 6));
	log("IDXGIFactory2::CreateSwapChainForHwnd -> %08x", (unsigned)hr);
	if (hr >= 0 && arg(c, 6)) hookPresent(guest::load<uint64_t>(arg(c, 6)));
	c->r[RAX] = (uint32_t)hr;
}
// DXVK native's WCHAR is wchar_t (4 bytes); the game's is 2 bytes. Structures with WCHAR arrays are fetched into a
// host buffer and converted: DXGI_ADAPTER_DESC(1/2) (Description[128]) and DXGI_OUTPUT_DESC (DeviceName[32]).
void wcharsToGuest(uint8_t* dst, const uint8_t* src, size_t n)
{
	for (size_t i = 0; i < n; i++) { uint32_t ch; memcpy(&ch, src + 4 * i, 4); uint16_t w = ch > 0xffff ? '?' : (uint16_t)ch; memcpy(dst + 2 * i, &w, 2); }
}
template <int Extra> void adapterDesc(CPU* c, uint64_t addr)
{
	// host: 512 bytes of name, then the same fields as Windows after its 256 bytes
	uint8_t host[512 + 64] = {};
	using F = int32_t (*)(uint64_t, void*);
	int32_t hr = ((F)(uintptr_t)addr)(arg(c, 0), host);
	if (hr >= 0 && arg(c, 1))
	{
		uint8_t* g = ptr<uint8_t>(arg(c, 1));
		wcharsToGuest(g, host, 128);
		memcpy(g + 256, host + 512, 16 + 24 + 8 + Extra);   // ids, memory sizes, LUID (+ flags...)
		log("IDXGIAdapter::GetDesc: %s, %llu MB video memory", narrowN((const char16_t*)g, 64).c_str(), (unsigned long long)(guest::load<uint64_t>(arg(c, 1) + 272) >> 20));
	}
	c->r[RAX] = (uint32_t)hr;
}
void outputDesc(CPU* c, uint64_t addr)
{
	uint8_t host[128 + 64] = {};
	using F = int32_t (*)(uint64_t, void*);
	int32_t hr = ((F)(uintptr_t)addr)(arg(c, 0), host);
	if (hr >= 0 && arg(c, 1))
	{
		uint8_t* g = ptr<uint8_t>(arg(c, 1));
		wcharsToGuest(g, host, 32);
		memcpy(g + 64, host + 128, 32);   // RECT, AttachedToDesktop, Rotation, HMONITOR
	}
	c->r[RAX] = (uint32_t)hr;
}
void registerFactory(uint64_t f)
{
	if (!f) return;
	uint64_t vt = guest::load<uint64_t>(f);
	hostcall::addSpecial(guest::load<uint64_t>(vt + 8 * 10), createSwapChain);
	hostcall::addSpecial(guest::load<uint64_t>(vt + 8 * 15), createSwapChainForHwnd);
	// an adapter and an output of this factory, for their GetDesc methods
	static bool once = false;
	if (once) return;
	using Enum = int32_t (*)(uint64_t, uint32_t, uint64_t*);
	using Release = uint32_t (*)(uint64_t);
	uint64_t adapter = 0;
	if (((Enum)(uintptr_t)guest::load<uint64_t>(vt + 8 * 7))(f, 0, &adapter) < 0 || !adapter) return;
	once = true;
	uint64_t avt = guest::load<uint64_t>(adapter);
	hostcall::addSpecial(guest::load<uint64_t>(avt + 8 * 8), adapterDesc<0>);
	hostcall::addSpecial(guest::load<uint64_t>(avt + 8 * 10), adapterDesc<4>);
	hostcall::addSpecial(guest::load<uint64_t>(avt + 8 * 11), adapterDesc<12>);
	uint64_t output = 0;
	if (((Enum)(uintptr_t)guest::load<uint64_t>(avt + 8 * 7))(adapter, 0, &output) >= 0 && output)
	{
		hostcall::addSpecial(guest::load<uint64_t>(guest::load<uint64_t>(output) + 8 * 7), outputDesc);
		((Release)(uintptr_t)guest::load<uint64_t>(guest::load<uint64_t>(output) + 8 * 2))(output);
	}
	((Release)(uintptr_t)guest::load<uint64_t>(avt + 8 * 2))(adapter);
}
// method names for the profiler (vtable order of ID3D11DeviceContext and ID3D11Device)
static const char* const ctxNames[] = {"QueryInterface", "AddRef", "Release", "GetDevice", "GetPrivateData", "SetPrivateData", "SetPrivateDataInterface", "VSSetConstantBuffers", "PSSetShaderResources", "PSSetShader", "PSSetSamplers", "VSSetShader", "DrawIndexed", "Draw", "Map", "Unmap", "PSSetConstantBuffers", "IASetInputLayout", "IASetVertexBuffers", "IASetIndexBuffer", "DrawIndexedInstanced", "DrawInstanced", "GSSetConstantBuffers", "GSSetShader", "IASetPrimitiveTopology", "VSSetShaderResources", "VSSetSamplers", "Begin", "End", "GetData", "SetPredication", "GSSetShaderResources", "GSSetSamplers", "OMSetRenderTargets", "OMSetRenderTargetsAndUnorderedAccessViews", "OMSetBlendState", "OMSetDepthStencilState", "SOSetTargets", "DrawAuto", "DrawIndexedInstancedIndirect", "DrawInstancedIndirect", "Dispatch", "DispatchIndirect", "RSSetState", "RSSetViewports", "RSSetScissorRects", "CopySubresourceRegion", "CopyResource", "UpdateSubresource", "CopyStructureCount", "ClearRenderTargetView", "ClearUnorderedAccessViewUint", "ClearUnorderedAccessViewFloat", "ClearDepthStencilView", "GenerateMips", "SetResourceMinLOD", "GetResourceMinLOD", "ResolveSubresource", "ExecuteCommandList", "HSSetShaderResources", "HSSetShader", "HSSetSamplers", "HSSetConstantBuffers", "DSSetShaderResources", "DSSetShader", "DSSetSamplers", "DSSetConstantBuffers", "CSSetShaderResources", "CSSetUnorderedAccessViews", "CSSetShader", "CSSetSamplers", "CSSetConstantBuffers", "VSGetConstantBuffers", "PSGetShaderResources", "PSGetShader", "PSGetSamplers", "VSGetShader", "PSGetConstantBuffers", "IAGetInputLayout", "IAGetVertexBuffers", "IAGetIndexBuffer", "GSGetConstantBuffers", "GSGetShader", "IAGetPrimitiveTopology", "VSGetShaderResources", "VSGetSamplers", "GetPredication", "GSGetShaderResources", "GSGetSamplers", "OMGetRenderTargets", "OMGetRenderTargetsAndUnorderedAccessViews", "OMGetBlendState", "OMGetDepthStencilState", "SOGetTargets", "RSGetState", "RSGetViewports", "RSGetScissorRects", "HSGetShaderResources", "HSGetShader", "HSGetSamplers", "HSGetConstantBuffers", "DSGetShaderResources", "DSGetShader", "DSGetSamplers", "DSGetConstantBuffers", "CSGetShaderResources", "CSGetUnorderedAccessViews", "CSGetShader", "CSGetSamplers", "CSGetConstantBuffers", "ClearState", "Flush", "GetType", "GetContextFlags", "FinishCommandList"};
static const char* const devNames[] = {"QueryInterface", "AddRef", "Release", "CreateBuffer", "CreateTexture1D", "CreateTexture2D", "CreateTexture3D", "CreateShaderResourceView", "CreateUnorderedAccessView", "CreateRenderTargetView", "CreateDepthStencilView", "CreateInputLayout", "CreateVertexShader", "CreateGeometryShader", "CreateGeometryShaderWithStreamOutput", "CreatePixelShader", "CreateHullShader", "CreateDomainShader", "CreateComputeShader", "CreateClassLinkage", "CreateBlendState", "CreateDepthStencilState", "CreateRasterizerState", "CreateSamplerState", "CreateQuery", "CreatePredicate", "CreateCounter", "CreateDeferredContext", "OpenSharedResource", "CheckFormatSupport", "CheckMultisampleQualityLevels", "CheckCounterInfo", "CheckCounter", "CheckFeatureSupport", "GetPrivateData", "SetPrivateData", "SetPrivateDataInterface", "GetFeatureLevel", "GetCreationFlags", "GetDeviceRemovedReason", "GetImmediateContext", "SetExceptionMode", "GetExceptionMode"};

// the ground's cheaper shaders (terrain64.cpp) and the stage test's frame capture (shaderdump64.cpp): handlers for the
// methods they ask for (none without their options), one going through the other where both want a method
using Want = hostcall::Handler (*)(const char*);
void captureMethods(uint64_t obj, const char* const* names, int n, Want ground, Want dump)
{
	uint64_t vt = guest::load<uint64_t>(obj);
	for (int i = 0; i < n; i++)
	{
		uint64_t addr = guest::load<uint64_t>(vt + 8 * i);
		hostcall::Handler g = ground(names[i]), d = dump(names[i]);
		if (g && d) terrain::chain(addr, d);
		if (g || d) hostcall::addSpecial(addr, g ? g : d);
	}
}

// ID3D11Device::CreateDeferredContext (27): deferred contexts are another class, with their own float methods
void createDeferredContext(CPU* c, uint64_t addr)
{
	using F = int32_t (*)(uint64_t, uint32_t, uint64_t);
	int32_t hr = ((F)(uintptr_t)addr)(arg(c, 0), (uint32_t)arg(c, 1), arg(c, 2));
	if (hr >= 0 && arg(c, 2)) { hostcall::registerContext(guest::load<uint64_t>(arg(c, 2))); nameVtable(guest::load<uint64_t>(arg(c, 2)), "dctx.", ctxNames, 115); captureMethods(guest::load<uint64_t>(arg(c, 2)), ctxNames, 115, terrain::contextMethod, shaderdump::contextMethod); }
	c->r[RAX] = (uint32_t)hr;
}
void registerDevice(uint64_t dev, uint64_t ctx)
{
	if (dev) hostcall::addSpecial(guest::load<uint64_t>(guest::load<uint64_t>(dev) + 8 * 27), createDeferredContext);
	hostcall::registerContext(ctx);
	if (dev) nameVtable(dev, "dev.", devNames, 43);
	if (ctx) nameVtable(ctx, "ctx.", ctxNames, 115);
	if (dev) captureMethods(dev, devNames, 43, terrain::deviceMethod, shaderdump::deviceMethod);
	if (ctx) captureMethods(ctx, ctxNames, 115, terrain::contextMethod, shaderdump::contextMethod);
}

void createFactory(CPU* c, const char* name)
{
	loadDxvk();
	using F = int32_t (*)(uint64_t, uint64_t);
	F f = dxgiLib ? (F)dlsym(dxgiLib, name) : nullptr;
	if (!f) { log("%s: DXVK not available", name); if (arg(c, 1)) guest::store<uint64_t>(arg(c, 1), 0); ret(c, 0x887a0004u); return; }
	int32_t hr = f(arg(c, 0), arg(c, 1));
	if (hr >= 0) registerFactory(guest::load<uint64_t>(arg(c, 1)));
	log("%s -> %08x", name, (unsigned)hr);
	ret(c, (uint32_t)hr);
}
}

IMPORT(DXGI, CreateDXGIFactory) { createFactory(c, "CreateDXGIFactory"); }
IMPORT(DXGI, CreateDXGIFactory1) { createFactory(c, "CreateDXGIFactory1"); }

// D3D11CreateDevice(adapter, driverType, software, flags, featureLevels, nLevels, sdkVersion, ppDevice, pLevel, ppContext)
IMPORT(D3D11, D3D11CreateDevice)
{
	loadDxvk();
	using F = int32_t (*)(uint64_t, uint32_t, uint64_t, uint32_t, uint64_t, uint32_t, uint32_t, uint64_t, uint64_t, uint64_t);
	F f = d3d11Lib ? (F)dlsym(d3d11Lib, "D3D11CreateDevice") : nullptr;
	if (!f) { log("D3D11CreateDevice: DXVK not available"); ret(c, 0x887a0004u); return; }
	uint32_t flags = (uint32_t)arg(c, 3) & ~0x2u;   // no D3D11_CREATE_DEVICE_DEBUG
	{
		std::string lv;
		for (uint32_t i = 0; i < (uint32_t)arg(c, 5) && arg(c, 4); i++) { char b[16]; snprintf(b, sizeof b, " %x", guest::load<uint32_t>(arg(c, 4) + 4 * i)); lv += b; }
		log("D3D11CreateDevice(adapter %llx, driver %u, flags %x, levels%s, sdk %u, ppDevice %llx, ppContext %llx)", (unsigned long long)arg(c, 0), (unsigned)arg(c, 1),
			(unsigned)arg(c, 3), lv.c_str(), (unsigned)arg(c, 6), (unsigned long long)arg(c, 7), (unsigned long long)arg(c, 9));
	}
	int32_t hr = f(arg(c, 0), (uint32_t)arg(c, 1), arg(c, 2), flags, arg(c, 4), (uint32_t)arg(c, 5), (uint32_t)arg(c, 6), arg(c, 7), arg(c, 8), arg(c, 9));
	uint64_t dev = arg(c, 7) && hr >= 0 ? guest::load<uint64_t>(arg(c, 7)) : 0, ctx = arg(c, 9) && hr >= 0 ? guest::load<uint64_t>(arg(c, 9)) : 0;
	if (hr >= 0) registerDevice(dev, ctx);
	log("D3D11CreateDevice(driver %u, flags %x) -> %08x, feature level %x", (unsigned)arg(c, 1), flags, (unsigned)hr, arg(c, 8) ? guest::load<uint32_t>(arg(c, 8)) : 0);
	ret(c, (uint32_t)hr);
}
