// Levers inside the game's renderer, found in the exe (docs: the project's exe notes).
//
// f_140c1cab0 draws one view (rdx + 0x10: the frame's description). In it, from 0xb30a on, is one byte per engine show
// flag (SHOW_Terrain, SHOW_Particles, ... - the editor's switches, still tested by the retail renderer), copied fresh
// for every frame. The lifter calls w3_frame_hook at its first instruction:
//  - WORLD RESOLUTION: the engine's own Rendering/ForcedRendererResolution: the 3D view is drawn at a smaller size and
//    scaled up, the interface stays at the game's resolution. The variable is marked as not read from the settings
//    files, so it is set in memory.
//  - RENDER LOAD: some stages are left out for good.
//  - RENDER LOAD also slows down the environment probes (w3_skip).
//  - GPU STAGE TEST: each stage is switched off for a few seconds while the player stands still and the GPU's work per
//    frame is compared with the frames before and after: what each stage of this scene costs, on this phone.
#include "rt64.h"
#include "shaderdump64.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace rt
{
namespace
{
constexpr uint64_t kFlags = 0xb30a, kWidth = 0x818, kHeight = 0x81c;
using Clock = std::chrono::steady_clock;

// name, show flag (or -1), a call left out (w3_skip's id, or 0). The whole frame was measured on 22.12 (Lighting 33%,
// Foliage 14, Refraction 10, Terrain 8.5, Shadows 8, ...: the project's notes); now the parts of the lighting.
struct Stage { const char* name; int flag; int skip; uint8_t value; };
const Stage stages[] = {
	{"Lighting (all)", 36, 0, 0}, {"environment probes", -1, 1, 0}, {"sun shadow mask", -1, 2, 0},
	{"half size shadow pass", -1, 3, 0}, {"half size pass scaled up", -1, 4, 0}, {"tile classification", -1, 5, 0},
	{"lighting compute", -1, 6, 0}, {"lamp volumes", -1, 7, 0}, {"one compute for all lamps", 225, 0, 0},
	{"tessellated surfaces", -1, 9, 0}, {"Shadows (all)", 7, 0, 0}, {"Refraction", 38, 0, 0},
};
constexpr int kPasses = 2;
constexpr int kStages = sizeof stages / sizeof stages[0];

// RENDER LOAD in the launcher: what the test of 22.12 found costly and hard to miss (% of the GPU's work in a village
// outdoors; the noise is ~3%)
struct Light { int level, flag; };
const Light lights[] = {
	{1, 38},    // Refraction 10%: the world bent behind water and hot air (a copy of the picture and more)
	{1, 189},   // LocalReflections 5%
	{1, 81},    // HiResEntityShadows 4%: a second, finer shadow map for the characters
	{2, 222},   // CameraLights 5%: the soft extra light on the characters near the camera
	{2, 147},   // GenericGrass 4.5%
	{2, 70},    // SpeedTreeShadows 3.5%: the trees' shadows
};

struct Phase { int stage; double busy = 0, mhz = 0, fps = 0, work = 0; };   // stage -1: nothing switched off
std::atomic<int> active{-1};          // the stage switched off now
std::atomic<bool> testing{false};
std::atomic<uint64_t> worldFrames{0};
std::atomic<int> applied{-1};                     // the stage switched off in this frame (render thread)

bool readNum(const char* p, long& v)
{
	FILE* f = fopen(p, "r");
	if (!f) return false;
	bool ok = fscanf(f, "%ld", &v) == 1;
	fclose(f);
	return ok;
}
bool gpuNow(long& busy, long& mhz)
{
	if (!readNum("/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", busy)) return false;
	if (readNum("/sys/class/kgsl/kgsl-3d0/clock_mhz", mhz) && mhz > 0) return true;
	if (readNum("/sys/class/kgsl/kgsl-3d0/gpuclk", mhz) && mhz > 0) { mhz /= 1000000; return true; }
	return false;
}

void measure(Phase& p, int settleMs, int ms)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(settleMs));
	uint64_t f0 = framesPresented.load();
	auto t0 = Clock::now();
	double work = 0, b = 0, m = 0;
	int n = 0;
	while (Clock::now() - t0 < std::chrono::milliseconds(ms))
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		long busy, mhz;
		if (gpuNow(busy, mhz)) { work += busy / 100.0 * mhz; b += busy; m += mhz; n++; }
	}
	double s = std::chrono::duration<double>(Clock::now() - t0).count();
	p.fps = (framesPresented.load() - f0) / s;
	if (n) { p.busy = b / n; p.mhz = m / n; p.work = p.fps > 1 ? work / n / p.fps : 0; }   // million GPU cycles per frame
}

void testThread()
{
	long busy = 0, mhz = 0;
	if (!gpuNow(busy, mhz)) { log("stage test: the GPU's counters can not be read on this phone"); return; }
	log("stage test: waits for the game world (the GPU busy for 40 s)");
	int good = 0;
	while (good < 40)
	{
		uint64_t f = worldFrames.load();
		std::this_thread::sleep_for(std::chrono::seconds(1));
		good = gpuNow(busy, mhz) && busy >= 35 && worldFrames.load() > f + 5 ? good + 1 : 0;
	}
	shaderdump::capture();   // one whole frame and its shaders, before anything is switched off
	std::this_thread::sleep_for(std::chrono::seconds(3));
	testing = true;
	for (int pass = 1; pass <= kPasses; pass++)
	{
		log("stage test: pass %d of %d begins (%d stages, ~1.5 minutes): stand still, do not turn the camera", pass, kPasses, kStages);
		std::vector<Phase> ph;
		for (int i = 0; i < kStages; i++)
		{
			if (i % 2 == 0) { active = -1; Phase b{-1}; measure(b, 1500, 3500); ph.push_back(b); }
			log("stage test: off: %s", stages[i].name);   // first, so a crash names its stage
			active = i;
			Phase t{i};
			measure(t, 1500, 3500);
			ph.push_back(t);
		}
		active = -1;
		Phase last{-1};
		measure(last, 1500, 3500);
		ph.push_back(last);
		std::vector<std::pair<double, std::string>> rows;
		double base = 0; int nb = 0;
		for (auto& p : ph) if (p.stage < 0) { base += p.work; nb++; }
		base /= nb;
		for (size_t i = 0; i < ph.size(); i++)
		{
			if (ph[i].stage < 0) continue;
			// against the baselines right before and after it: the clock and the scene drift
			size_t a = i, z = i;
			while (ph[a].stage >= 0) a--;
			while (ph[z].stage >= 0) z++;
			double ref = (ph[a].work + ph[z].work) / 2, off = ref > 0 ? 100.0 * (ref - ph[i].work) / ref : 0;
			char b[200];
			snprintf(b, sizeof b, "%6.1f%%  %-28s %5.2f -> %5.2f Mcycles a frame (%.1f fps, busy %.0f%% at %.0f MHz)", off, stages[ph[i].stage].name, ref, ph[i].work, ph[i].fps, ph[i].busy, ph[i].mhz);
			rows.push_back({off, b});
		}
		std::sort(rows.rbegin(), rows.rend());
		double lo = 1e9, hi = 0;
		for (auto& p : ph) if (p.stage < 0) { lo = std::min(lo, p.work); hi = std::max(hi, p.work); }
		log("stage test: pass %d: a frame costs the GPU %.2f million cycles (baselines %.2f to %.2f: the noise). Saved with a stage off:", pass, base, lo, hi);
		for (auto& r : rows) log("stage test:  %s", r.second.c_str());
	}
	testing = false;
	log("stage test: done, everything is on again");
}
}

bool gpuStageSkips(int id)
{
	int a = applied.load(std::memory_order_relaxed);
	return testing.load(std::memory_order_relaxed) && a >= 0 && stages[a].skip == id;
}

void startGpuStages()
{
	if (config.stageTest) std::thread(testThread).detach();
}
}

// Asked before some calls of the lighting (the lifter's list of skips), on the render thread: leave this one out?
//
// The environment probes (id 1, f_140c680c0; arg: their manager) give the ambient light and the reflections. The engine
// relights all of them round and round, a step in every frame, for a sun that moves a little: for RENDER LOAD LIGHT and
// MINIMUM the step runs in every 3rd or 6th frame. Its clock is its own (the time since the last step), so nothing but
// the pace changes. A probe not ready yet (a new place) gets every frame, as before. Slots: 7 of 0x1b0 bytes at
// [manager + 0x5c]; +4: in use, +5: ready.
bool w3_skip(int id, uint64_t arg)
{
	using namespace rt;
	if (config.stageTest && id >= 2) shaderdump::section(id);
	if (testing.load(std::memory_order_relaxed)) return gpuStageSkips(id);
	if (id != 1 || config.stageTest || config.renderLevel <= 0) return false;
	static uint32_t frame = 0, left = 0, steps = 0;
	bool urgent = !guest::load<uint8_t>(arg + 0xb51c) || guest::load<uint8_t>(arg + 0xb51d) || guest::load<uint8_t>(arg + 0xb51e) || guest::load<uint8_t>(arg + 0xb51f);
	uint64_t slots = guest::load<uint64_t>(arg + 0x5c);
	if (!slots) return false;
	for (int i = 0; i < 7 && !urgent; i++)
		urgent = guest::load<uint8_t>(slots + 0x1b0ull * i + 4) && !guest::load<uint8_t>(slots + 0x1b0ull * i + 5);
	frame++;
	bool skip = !urgent && frame % (config.renderLevel == 1 ? 3 : 6) != 0;
	(skip ? left : steps)++;
	if (left + steps == 1800 || (left + steps) % 18000 == 0) log("environment probes: a step in %u frames, left out in %u", steps, left);
	return skip;
}

// WORLD RESOLUTION, the second half. At the entry of f_140c23040 (the interface drawn over the finished picture): the
// 3D picture is in the top left worldW x worldH corner of render surface 0x13, which has the game's full size, and the
// engine would draw the interface into that corner as well, then stretch the corner over the screen. Flash lays itself
// out for the full size, so it came out too big and shifted. Here the picture is stretched over the whole surface
// first and the frame's size becomes the full one: the interface lands where it belongs, sharp.
void w3_overlay_hook(CPU* c, uint64_t renderer, uint64_t frame, uint64_t info, uint64_t overlay)
{
	using namespace rt;
	if (config.worldW <= 0 || config.worldH <= 0) return;
	constexpr uint64_t kSurfaces = 0x268, kSurface = 0x140c72fd0ull, kStretch = 0x140bc3fe0ull, kGetDesc = 0x140008910ull, kCreate = 0x140007e90ull;
	constexpr uint64_t kOverlayForced = 0x142aa3280ull;   // Rendering/ForcedRendererOverlayResolution
	// the same early exits as the function's own
	if (guest::load<uint32_t>(info + 0x810) == 1 || guest::load<uint8_t>(info + 0xb308) != 0) return;
	if (!(uint8_t)overlay && (!guest::load<uint64_t>(info) || !guest::load<uint8_t>(info + 0x814))) return;
	uint32_t w = guest::load<uint32_t>(info + kWidth), h = guest::load<uint32_t>(info + kHeight);
	uint32_t W = guest::load<uint32_t>(frame + 0xb420), H = guest::load<uint32_t>(frame + 0xb424);
	if (w != (uint32_t)config.worldW || h != (uint32_t)config.worldH || W <= w || H <= h) return;
	static bool failed = false, told = false;
	static uint32_t tex = 0, texW = 0, texH = 0;
	alignas(16) static uint32_t surface[4], desc[32], made[4];
	alignas(16) static int32_t from[4], to[4];
	auto at = [](void* p) { return (uint64_t)(uintptr_t)p; };
	if (failed) return;
	uint64_t surfaces = guestCall(c, guest::load<uint64_t>(guest::load<uint64_t>(renderer) + kSurfaces), {renderer});
	guestCall(c, kSurface, {surfaces, at(surface), 0x13});
	if (!surface[0]) return;
	guestCall(c, kGetDesc, {at(surface), at(desc)});       // [1] width, [2] height, [4] usage flags
	bool fits = desc[1] >= W && desc[2] >= H;
	if (fits && (!tex || texW != desc[1] || texH != desc[2]))   // (a changed size happens once or twice a run: the old one is kept)
	{
		texW = desc[1]; texH = desc[2];
		desc[4] = 1;                                         // render target and shader resource
		guestCall(c, kCreate, {at(made), at(desc), 1, 0});
		tex = made[0];
	}
	if (!fits || !tex)
	{
		failed = true;
		guest::store<uint8_t>(kOverlayForced, 1);            // the interface at the world's size: soft, but in its place
		log("world resolution: the picture can not be stretched before the interface (surface %ux%u for %ux%u, texture %u): the interface goes to the world's size", desc[1], desc[2], W, H, tex);
		return;
	}
	made[0] = tex;
	from[0] = from[1] = 0; from[2] = (int32_t)w; from[3] = (int32_t)h;
	to[0] = to[1] = 0; to[2] = (int32_t)W; to[3] = (int32_t)H;
	guestCall(c, kStretch, {renderer, at(surface), at(from), at(made), at(to)});
	guestCall(c, kStretch, {renderer, at(made), at(to), at(surface), at(to)});   // equal rectangles: a plain copy
	guest::store<uint32_t>(info + kWidth, W);
	guest::store<uint32_t>(info + kHeight, H);
	if (!told) { told = true; log("world resolution: the picture %ux%u is stretched to %ux%u before the interface is drawn", w, h, W, H); }
}

// on the game's render thread, before each view is drawn; frame: its description
void w3_frame_hook(uint64_t rdx)
{
	using namespace rt;
	uint64_t frame = rdx + 0x10;
	static bool first = true;
	if (first)
	{
		first = false;
		startGpuStages();
		if (config.renderLevel > 0) log("render load: %s", config.stageTest ? "everything, for the stage test" : config.renderLevel == 1 ? "light" : "minimum");
		if (config.worldW > 0 && config.worldH > 0)
		{
			guest::store<uint32_t>(0x142aa32f0ull, (uint32_t)config.worldW);
			guest::store<uint32_t>(0x142aa3328ull, (uint32_t)config.worldH);
			guest::store<uint8_t>(0x142aa3248ull, 1);
			log("world resolution: %dx%d (the interface at the game's resolution)", config.worldW, config.worldH);
		}
	}
	uint32_t w = guest::load<uint32_t>(frame + kWidth), h = guest::load<uint32_t>(frame + kHeight);
	static uint32_t lw = 0, lh = 0;
	static int told = 0;
	if ((w != lw || h != lh) && told < 12) { told++; lw = w; lh = h; log("a view is drawn at %ux%u", w, h); }
	if (w <= h || w > 8192) return;   // not the player's view (environment probes are square)
	worldFrames.fetch_add(1, std::memory_order_relaxed);
	if (config.stageTest) shaderdump::frameStart();
	if (config.renderLevel > 0 && !config.stageTest)
	{
		for (const Light& l : lights) if (config.renderLevel >= l.level) guest::store<uint8_t>(frame + kFlags + l.flag, 0);
	}
	if (!testing.load(std::memory_order_relaxed)) { applied = -1; return; }
	int a = active.load(std::memory_order_relaxed);
	if (a != applied)
	{
		if (a >= 0 && stages[a].flag >= 0 && guest::load<uint8_t>(frame + kFlags + stages[a].flag) == 0)
			log("stage test: %s was off already", stages[a].name);
		// a frame description used again would keep the stage before switched off: seen as 0 here
		if (applied >= 0 && stages[applied].flag >= 0 && guest::load<uint8_t>(frame + kFlags + stages[applied].flag) == 0)
			log("stage test: %s stays off", stages[applied].name);
		applied = a;
	}
	if (a >= 0 && stages[a].flag >= 0) guest::store<uint8_t>(frame + kFlags + stages[a].flag, stages[a].value);
}
