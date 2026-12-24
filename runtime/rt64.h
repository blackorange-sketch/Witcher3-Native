// Shared pieces of the x64 runtime: logging, import arguments, guest calls, UTF-16 strings, handles, threads.
#pragma once
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <memory>
#include <vector>

#include "cpu64.h"

namespace rt
{
// ---- configuration
struct Config
{
	std::string gameRoot = ".";             // host folder of the game (what the guest sees as C:\Witcher3)
	std::string dataRoot = "/tmp/w3-data";   // writable: Documents, AppData, temp
	std::string fastRoot;                    // the app's internal storage (empty: none): files the game rewrites while it runs
	std::string exePath;                    // host path of witcher3.exe
	bool traceImports = false;              // log every import call
	std::string nativeLibDir;               // Android: the app's native library folder (adrenotools hooks)
	std::string vkDriver;                   // Android: a Vulkan driver to load instead of the system one (Turnip), full path
	std::string locale;                     // the device language (ISO 639-1, e.g. "ru"): picks the game's text/speech language
	bool skipVideos = true;                 // .usm videos (CRI Sofdec) are reported missing: their decoder crashes for now (W3_VIDEOS=1 plays them)
	std::string gameLang = "en";
	std::string textLang, speechLang;       // chosen in the launcher ("" = automatic)
	int fpsLimit = 0;
	bool framePacing = true;                // frames ask for their time on the screen (with a frame limit)
	bool bigCores = true;                   // game threads on the fast CPU cores only                       // frames a second at most (0: no limit)
	int quality = 0;                        // the launcher's graphics preset: 0 as in the game, 1 minimum, 2 low, 3 medium, 4 mobile
	int renderScale = 100;                  // the game's resolution, percent of the screen's
	int worldScale = 100;                   // the 3D view's size, % of the game's resolution (gpustage64.cpp)
	int worldW = 0, worldH = 0;             // from it, 0: the same
	int renderLevel = 0;                    // 1, 2: stages of the frame left out (gpustage64.cpp)
	bool lightGround = true;                // the ground's cheaper shaders (terrain64.cpp)
	bool noTessellation = false;            // TESSELLATION OFF
	bool stageTest = false;                 // measure what each stage of a frame costs the GPU
	int renderW = 0, renderH = 0;           // or exactly (from the launcher's list); 0: the screen's

	std::string gameArgs;
	bool profile = false;                   // sample where the game threads spend their time, log the top functions                   // added to the game's command line (-lang RU -speech RU)            // the text language chosen for the game (lower case): what Windows locale calls report
};
void prepareUserSettings();
void startProfiler();                        // profile64.cpp (config.profile)
extern std::atomic<uint64_t> framesPresented;   // IDXGISwapChain::Present calls (the launcher's loading screen waits for them)                  // user.settings: language from the installed files, resolution = the screen

// The game pad (XInput user 0): the Android on-screen controls write it, XInputGetState reads it
struct PadState
{
	std::atomic<bool> connected{false};
	std::atomic<uint32_t> buttons{0}, packet{0};
	std::atomic<int16_t> lx{0}, ly{0}, rx{0}, ry{0};
	std::atomic<uint8_t> lt{0}, rt{0};
};
extern PadState pad;
extern Config config;
extern FILE* logFile;                    // log copy (Android: w3.log in the data folder)

void log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
[[noreturn]] void fatal(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// ---- import arguments (Win64: rcx rdx r8 r9, then the stack above the 32-byte shadow space; [rsp] is the return
// address while a host function runs)
inline uint64_t arg(CPU* c, int i)
{
	switch (i)
	{
	case 0: return c->r[RCX];
	case 1: return c->r[RDX];
	case 2: return c->r[R8];
	case 3: return c->r[R9];
	default: return guest::load<uint64_t>(c->r[RSP] + 8 + 8ull * i);
	}
}
inline float argf(CPU* c, int i) { return i < 4 ? c->xmm[i].f[0] : guest::load<float>(c->r[RSP] + 8 + 8ull * i); }
inline void ret(CPU* c, uint64_t v) { c->r[RAX] = v; }
template <class T> inline T* ptr(uint64_t a) { return (T*)(uintptr_t)a; }

// ---- calls into guest code from the host (callbacks, thread entries, TLS callbacks)
using LiftedFnPtr = void (*)(CPU*);
LiftedFnPtr liftedAt(uint64_t addr);
const LiftedEntry* liftedEntryAt(uint64_t addr);   // the table entry (stable address), nullptr when none    // nullptr when the address is no lifted function
uint64_t guestCall(CPU* c, uint64_t fn, std::initializer_list<uint64_t> args);

// ---- strings
std::u16string& currentDir();
struct DirList { bool exists = false; std::vector<std::string> names; std::unordered_map<std::string, std::string> byLower; };
std::shared_ptr<const DirList> listDir(const std::string& hostDir);   // cached inside the game folder
void invalidateDirCache(const std::string& hostPath);    // after creating/removing something there                             // the guest's current directory (SetCurrentDirectory)
std::string narrow(const char16_t* s);                   // UTF-16 -> UTF-8
std::string narrowN(const char16_t* s, size_t n);
std::u16string widen(const std::string& s);              // UTF-8 -> UTF-16
inline const char16_t* wstr(uint64_t a) { return (const char16_t*)(uintptr_t)a; }
size_t wlen(const char16_t* s);
// copies with a terminating zero into a guest buffer of `cap` characters; returns the length (or the needed size + 1
// when it does not fit, as most Win32 string functions do)
uint32_t putW(uint64_t dst, uint32_t cap, const std::u16string& s);
uint32_t putA(uint64_t dst, uint32_t cap, const std::string& s);

// ---- paths: Windows paths of the guest <-> host paths
std::string hostPath(const std::string& winPath);       // C:\Witcher3\content\x.bundle -> <gameRoot>/content/x.bundle (case-insensitive lookup)
std::string winGameDir();                                // the guest's view of the game folder

// ---- threads: per-thread guest state
struct ThreadCtx
{
	CPU* cpu = nullptr;
	uint64_t teb = 0;
	uint32_t tid = 0;
	uint64_t stackLow = 0, stackHigh = 0;
	const char* lastImport = "";
	uint64_t lastCaller = 0;
	struct Recent { const char* name; uint64_t caller, a0, a1, ret; };
	Recent recent[256] = {};                  // the last import calls (dumped on exit and on fatal errors)
	unsigned recentPos = 0;                // guest return address of that import call            // for the watchdog: what the thread last called, and how often
	std::atomic<uint64_t> importCalls{0};
	int traceLeft = 0;
	int hostTid = 0;
	uint64_t inHost = 0, hostCaller = 0;   // the D3D (COM) method running now and its guest caller (for the profiler)                       // the Linux thread id (the profiler signals it)                     // log this many next import calls of the thread (set when a file of interest opens)
};
// The thread's context. The thread_local object has a constructor, so every use went through the TLS wrapper and
// its init guard (a call); a plain pointer next to it is one TLS read, inline.
extern thread_local ThreadCtx* tctxPtr;
ThreadCtx& thisThreadSlow();
inline ThreadCtx& thisThread() { ThreadCtx* p = tctxPtr; return __builtin_expect(p != nullptr, 1) ? *p : thisThreadSlow(); }
std::vector<std::pair<int, unsigned>> threadIds();
ThreadCtx* threadByHostTid(int tid);
void raisePriority(const char* what);
void noteHitch(uint64_t from, uint64_t to);
extern std::atomic<int> focusTids[2];                    // host tids of the main and presenting threads (profiler)              // a frame far over its time: the profiler explains it
extern std::atomic<uint64_t> frameMaxNs, framesLate, framesVeryLate;   // since the last profile report
extern std::atomic<uint64_t> readCount, readBytes, readNs, readMaxNs, readMainNs;   // the game's file reads since the last report
extern std::atomic<uint64_t> refreshNs, lastVsyncNs;      // the screen's refresh period and last vsync (Android), 0 unknown                     // lock-free (the profiler's signal handler)
void nameVtable(uint64_t obj, const char* prefix, const char* const* names, size_t n);   // D3D method names for the profiler
std::string hostMethodName(uint64_t addr);   // (Linux tid, guest tid) of the game threads
void registerThread(ThreadCtx* t);                       // shown by the watchdog
void unregisterThread(ThreadCtx* t);
void startWatchdog();
void dumpRecentImports(ThreadCtx& t);               // logs the thread's last import calls
extern std::string (*watchExtra)();                      // extra text for each watchdog line (file I/O stats)
bool setEventHandle(uint64_t h);
uint64_t createDirectSound(uint32_t clsidData1);               // audio64.cpp: the DirectSound object for CLSID_DirectSound(8), else 0                          // SetEvent for host code (overlapped I/O completion)
inline void setLastError(uint32_t e) { uint64_t teb = thisThread().teb; if (teb) __builtin_memcpy((void*)(uintptr_t)(teb + 0x68), &e, 4); }
inline uint32_t getLastError() { uint64_t teb = thisThread().teb; uint32_t e = 0; if (teb) __builtin_memcpy(&e, (const void*)(uintptr_t)(teb + 0x68), 4); return e; }
uint64_t makeTeb(uint64_t stackLow, uint64_t stackHigh, uint32_t tid);
uint64_t newStack(size_t size, uint64_t& low);
uint32_t newTid();

// ---- process image (loader64.cpp)
struct Image
{
	uint64_t base = 0, size = 0, entry = 0;
	uint64_t tlsIndexAddr = 0, tlsStart = 0, tlsEnd = 0, tlsZeroFill = 0, tlsCallbacks = 0;
	uint64_t peb = 0, processParams = 0;
	uint32_t stackReserve = 0;
};
extern Image image;
bool loadImage(const std::string& path);
int runGame();                                          // start64.cpp: load and run witcher3.exe from config.gameRoot
void initModules(CPU* c);                                // DllMain of the lifted DLLs
uint64_t moduleBase(const std::string& name);            // lifted DLL by file name, 0 if none
uint64_t moduleExport(uint64_t base, const std::string& name);
uint64_t newTlsBlock();                                  // per-thread copy of the static TLS template
void runTlsCallbacks(CPU* c, uint32_t reason);

// ---- kernel objects
enum Kind { KNone, KFile, KEvent, KMutex, KSemaphore, KThread, KMapping, KFind, KProcess, KModule, KOther };
struct Object { Kind kind; virtual ~Object() = default; explicit Object(Kind k) : kind(k) {} };
uint64_t newHandle(Object* o);
Object* getHandle(uint64_t h, Kind k = KNone);
bool closeHandle(uint64_t h);
}

// Registers a host implementation of an import: IMPORT(KERNEL32, GetTickCount) { rt::ret(c, ...); }
namespace imports { using HostFn = void (*)(CPU*); void registerFn(const char* dll, const char* name, HostFn fn); }
#define IMPORT(dll, name) \
	static void imp_##dll##_##name(CPU* c); \
	static const bool reg_##dll##_##name = (imports::registerFn(#dll ".dll", #name, imp_##dll##_##name), true); \
	static void imp_##dll##_##name(CPU* c)
// for DLL names that are not C identifiers: IMPORT_IN(GFSDK_SSAO, "GFSDK_SSAO.win64.dll", CreateContext, "GFSDK_SSAO_CreateContext_D3D11")
#define IMPORT_IN(tag, dllstr, cname, str) \
	static void imp_##tag##_##cname(CPU* c); \
	static const bool reg_##tag##_##cname = (imports::registerFn(dllstr, str, imp_##tag##_##cname), true); \
	static void imp_##tag##_##cname(CPU* c)
// for import names that are not C identifiers (ordinals): IMPORT_AS(XINPUT1_3, XInputGetState, "#2")
#define IMPORT_AS(dll, cname, str) \
	static void imp_##dll##_##cname(CPU* c); \
	static const bool reg_##dll##_##cname = (imports::registerFn(#dll ".dll", str, imp_##dll##_##cname), true); \
	static void imp_##dll##_##cname(CPU* c)
