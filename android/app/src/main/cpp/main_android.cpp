// Android entry point: SDLActivity (GameActivity) calls SDL_main on its own thread with the game folder as argument.
#include <SDL2/SDL_main.h>
#include <cstring>
#include <functional>
#include <dirent.h>
#include <sched.h>
#include <jni.h>
#include <dlfcn.h>
#include <signal.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>
#include <unwind.h>

#include "rt64.h"

namespace
{
struct BtState { void** cur; void** end; };
_Unwind_Reason_Code unwindCb(_Unwind_Context* ctx, void* arg)
{
	auto* s = (BtState*)arg;
	uintptr_t pc = _Unwind_GetIP(ctx);
	if (pc) { if (s->cur == s->end) return _URC_END_OF_STACK; *s->cur++ = (void*)pc; }
	return _URC_NO_REASON;
}

// a fault: the address, the faulting pc and the host frames as library+offset (lifted functions are f_<address>)
void onFault(int sig, siginfo_t* si, void* uc)
{
	uintptr_t pc = ((ucontext_t*)uc)->uc_mcontext.pc;
	rt::log("FATAL: signal %d at address %p, pc %p (thread %u)", sig, si->si_addr, (void*)pc, rt::thisThread().tid);
	{
		auto& m = ((ucontext_t*)uc)->uc_mcontext;   // the lifted code keeps guest registers in host registers: they help to tell what the pointer was
		for (int i = 0; i < 30; i += 3)
			rt::log("  x%-2d %016llx  x%-2d %016llx  x%-2d %016llx", i, (unsigned long long)m.regs[i], i + 1, (unsigned long long)m.regs[i + 1],
				i + 2, (unsigned long long)m.regs[i + 2]);
		rt::log("  sp  %016llx", (unsigned long long)m.sp);
	}
	rt::dumpRecentImports(rt::thisThread());
	void* frames[40];
	BtState st{frames, frames + 40};
	frames[0] = (void*)pc;
	st.cur = frames + 1;
	_Unwind_Backtrace(unwindCb, &st);
	for (void** f = frames; f < st.cur; f++)
	{
		Dl_info info{};
		if (dladdr(*f, &info) && info.dli_fname)
			rt::log("  #%d %s+%lx %s", (int)(f - frames), strrchr(info.dli_fname, '/') ? strrchr(info.dli_fname, '/') + 1 : info.dli_fname,
				(unsigned long)((uintptr_t)*f - (uintptr_t)info.dli_fbase), info.dli_sname ? info.dli_sname : "");
		else rt::log("  #%d %p", (int)(f - frames), *f);
	}
	_exit(71);
}
}

// frames shown so far: the loading screen stays until the game draws
extern "C" JNIEXPORT jlong JNICALL Java_org_w3native_GameActivity_nativeFrames(JNIEnv*, jclass) { return (jlong)rt::framesPresented.load(); }
// the screen's refresh rate as Android runs it now (it may refuse the 120 Hz mode the game asks for)
extern "C" JNIEXPORT void JNICALL Java_org_w3native_GameActivity_nativeRefresh(JNIEnv*, jclass, jfloat hz, jfloat best)
{
	rt::log("display: %.1f Hz now (fastest mode %.1f Hz), frame limit %d", hz, best, rt::config.fpsLimit);
	if (hz > 1) rt::refreshNs.store((uint64_t)(1e9 / hz));
}
// Choreographer: the time of the last vsync (CLOCK_MONOTONIC), for the frame limiter's phase
extern "C" JNIEXPORT void JNICALL Java_org_w3native_GameActivity_nativeVsync(JNIEnv*, jclass, jlong t) { rt::lastVsyncNs.store((uint64_t)t); }

// the on-screen pad (GameActivity's GamepadView): XInput user 0
extern "C" JNIEXPORT void JNICALL Java_org_w3native_GameActivity_nativePad(JNIEnv*, jclass, jint buttons, jfloat lx, jfloat ly,
	jfloat rx, jfloat ry, jfloat lt, jfloat rt)
{
	auto axis = [](float v) { v = v < -1 ? -1 : v > 1 ? 1 : v; return (int16_t)(v * 32767); };
	rt::pad.buttons = (uint32_t)buttons;
	rt::pad.lx = axis(lx); rt::pad.ly = axis(ly); rt::pad.rx = axis(rx); rt::pad.ry = axis(ry);
	rt::pad.lt = (uint8_t)(lt * 255); rt::pad.rt = (uint8_t)(rt * 255);
	rt::pad.packet++;
}

#ifdef W3_BUILD
#define W3_BUILD_STR W3_BUILD
#else
#define W3_BUILD_STR "?"
#endif

extern "C" int SDL_main(int argc, char** argv)
{
	struct sigaction sa{};
	sa.sa_sigaction = onFault;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
	static char altstack[1 << 16];
	stack_t ss{altstack, 0, sizeof altstack};
	sigaltstack(&ss, nullptr);
	for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) sigaction(s, &sa, nullptr);

	rt::config.gameRoot = argc > 1 ? argv[1] : "/sdcard/Witcher3";
	rt::config.dataRoot = argc > 2 ? argv[2] : rt::config.gameRoot + "/w3native";
	rt::config.nativeLibDir = argc > 3 ? argv[3] : "";
	rt::config.vkDriver = argc > 4 ? argv[4] : "";
	rt::config.locale = argc > 5 ? argv[5] : "";
	rt::pad.connected = argc > 6 && argv[6][0] == '1';   // the on-screen pad
	rt::config.skipVideos = !(argc > 7 && argv[7][0] == '1');   // the launcher's "videos" box
	if (argc > 8) rt::config.textLang = argv[8];                  // the launcher's language choices ("" = automatic)
	if (argc > 9) rt::config.speechLang = argv[9];
	if (argc > 10)                                                // "WxH" from the launcher's list, or a percent of the screen
	{
		int w = 0, h = 0;
		if (sscanf(argv[10], "%dx%d", &w, &h) == 2) { rt::config.renderW = w; rt::config.renderH = h; }
		else rt::config.renderScale = atoi(argv[10]);
	}
	rt::config.framePacing = !(argc > 20 && argv[20][0] == '0');   // the launcher's FRAME PACING box
	rt::config.profile = argc > 12 && argv[12][0] == '1';         // the launcher's profiler box
	if (argc > 11 && argv[11][0] == '1')
	{
		// diagnosis: every thread on one big core (threads made later inherit it). On one core a reordering of memory
		// accesses between threads cannot show; if the random crashes stop, the cause is the memory model
		cpu_set_t set;
		CPU_ZERO(&set);
		CPU_SET(7, &set);
		int r = sched_setaffinity(0, sizeof set, &set);
		rt::log("one CPU core: %s", r == 0 ? "on" : "failed");
	}
	mkdir(rt::config.dataRoot.c_str(), 0755);
	if (const char* fd = getenv("W3_FAST_DIR")) rt::config.fastRoot = fd;   // the app's internal storage
	rt::logFile = fopen((rt::config.dataRoot + "/w3.log").c_str(), "w");
	// DXVK: its log and caches next to ours
	setenv("DXVK_LOG_PATH", rt::config.dataRoot.c_str(), 1);
	setenv("DXVK_STATE_CACHE_PATH", rt::config.dataRoot.c_str(), 1);
	setenv("DXVK_SHADER_CACHE_PATH", rt::config.dataRoot.c_str(), 1);   // compiled pipelines survive restarts
	setenv("DXVK_LOG_LEVEL", "info", 0);
	// the launcher's DXVK choices: the HUD (frame times, GPU load, draw calls), barriers between draws relaxed
	// (argv[13], the FPS counter, is drawn by the Java side: DXVK's HUD never showed on this surface and only cost GPU time)
	// DXVK: relaxed barriers when chosen. (Its shader compiler threads stay as many and where DXVK puts them: fewer of
	// them, or on the slow cores, made the frames that wait for a new shader 0.5-3 s long.)
	// TEXTURE DETAIL (argv[21]): every sampler reads smaller mip levels (LOD bias) and filters without anisotropy:
	// less memory traffic for a GPU that is the limit (Adreno: bandwidth), a slightly softer picture
	{
		std::string cfg;
		if (argc > 14 && argv[14][0] == '1') cfg += "d3d11.relaxedBarriers = True;";
		int tex = argc > 21 ? atoi(argv[21]) : 0;
		if (tex == 1) cfg += "d3d11.samplerLodBias = 0.5;d3d11.clampNegativeLodBias = True;d3d11.samplerAnisotropy = 0;";
		if (tex >= 2) cfg += "d3d11.samplerLodBias = 1.0;d3d11.clampNegativeLodBias = True;d3d11.samplerAnisotropy = 0;";
		// TESSELLATION (argv[22]): a cap on the factor the game's hull shaders ask for (DXVK clamps it in the shader).
		// OFF is a factor of 1; the ground then goes without the tessellation stages (terrain64.cpp), water keeps them.
		int tess = argc > 22 ? atoi(argv[22]) : 0;
		if (tess >= 1) cfg += tess == 1 ? "d3d11.maxTessFactor = 8;" : tess == 2 ? "d3d11.maxTessFactor = 4;" : "d3d11.maxTessFactor = 1;";
		rt::log("tessellation: %s", tess <= 0 ? "as in the game" : tess == 1 ? "factor at most 8" : tess == 2 ? "factor at most 4" : "off (factor 1)");
		rt::config.noTessellation = tess > 2;
		rt::config.lightGround = !(argc > 26 && argv[26][0] == '0');   // the launcher's LIGHT SHADERS box
		if (!rt::config.lightGround) rt::log("light shaders: off (the game's own)");
		if (!cfg.empty()) setenv("DXVK_CONFIG", cfg.c_str(), 1);
		rt::log("texture detail: %s", tex == 0 ? "high (as the game sets it)" : tex == 1 ? "medium (LOD bias 0.5, no anisotropy)" : "low (LOD bias 1.0, no anisotropy)");
	}
	if (argc > 23) rt::config.worldScale = atoi(argv[23]);
	if (argc > 25) rt::config.renderLevel = atoi(argv[25]);
	rt::config.stageTest = argc > 24 && argv[24][0] == '1';
	if (argc > 15) rt::config.quality = atoi(argv[15]);
	if (argc > 18) rt::config.fpsLimit = atoi(argv[18]);
	if (argc > 19) rt::config.bigCores = argv[19][0] != '0';
	if (argc > 11 && argv[11][0] == '1') rt::config.bigCores = false;   // the one-core test keeps its CPU
	// Turnip's rendering mode (it draws a render pass in the on-chip tile memory, GMEM, or straight to memory, sysmem)
	// and its diagnostics: perf warnings (why a pass fell back to sysmem, slow paths) into w3native/mesa.log
	{
		std::string tu;
		int mode = argc > 16 ? atoi(argv[16]) : 0;
		if (mode == 1) tu = "gmem";
		else if (mode == 2) tu = "sysmem";
		else if (mode == 3)
		{
			// MEASURED: the driver tries both ways for each kind of pass and keeps the faster (its build defaults to
			// prefer_sysmem, which the GPU trace showed on every pass it could have tiled)
			setenv("TU_AUTOTUNE_ALGO", "profiled", 1);
			rt::log("Turnip: TU_AUTOTUNE_ALGO=profiled");
		}
		if (argc > 17 && argv[17][0] == '1')
		{
			tu += tu.empty() ? "perf" : ",perf";
			setenv("MESA_LOG", "file", 1);
			setenv("MESA_LOG_FILE", (rt::config.dataRoot + "/mesa.log").c_str(), 1);
		}
		if (!tu.empty()) setenv("TU_DEBUG", tu.c_str(), 1);
		rt::log("Turnip: TU_DEBUG=%s", tu.empty() ? "(none)" : tu.c_str());
		// the pipeline cache kept between sessions (path set by the Java side): how much it already holds
		if (const char* pc = getenv("DXVK_PIPELINE_CACHE_FILE"))
		{
			struct stat st;
			rt::log("pipeline cache %s: %.1f MB", pc, stat(pc, &st) == 0 ? st.st_size / 1048576.0 : 0.0);
		}
	}
	rt::log("frame limit: %d", rt::config.fpsLimit);
	rt::log("DXVK: HUD %s, relaxed barriers %s", getenv("DXVK_HUD") ? "on" : "off", strstr(getenv("DXVK_CONFIG") ? getenv("DXVK_CONFIG") : "", "relaxed") ? "on" : "off");
	rt::log("Witcher 3 Native " W3_BUILD_STR ": game %s, data %s, driver %s", rt::config.gameRoot.c_str(), rt::config.dataRoot.c_str(),
		rt::config.vkDriver.empty() ? "system" : rt::config.vkDriver.c_str());
	return rt::runGame();
}
