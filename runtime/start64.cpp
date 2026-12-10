// Starting the game: imports, the image and its DLLs, the main thread (CPU, guest stack, TEB), TLS callbacks and the
// entry point. Shared by the development runner and the Android app.
#include "imports64.h"
#include "rt64.h"

#include <pthread.h>

namespace rt
{
static int runGameOnThisThread();

// The game's main thread runs on a host thread with a large stack: the lifted functions' C frames are big, and the
// calling thread (SDL's on Android) has a small one.
int runGame()
{
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 256u << 20);
	pthread_t th;
	static int result = 0;
	pthread_create(&th, &attr, [](void*) -> void* { result = runGameOnThisThread(); return nullptr; }, nullptr);
	pthread_attr_destroy(&attr);
	pthread_join(th, nullptr);
	return result;
}

static int runGameOnThisThread()
{
	config.exePath = hostPath("C:\\Witcher3\\bin\\x64\\witcher3.exe");   // case-insensitive
	if (const char* v = getenv("W3_SCALE")) config.renderScale = atoi(v);
	if (const char* v = getenv("W3_VIDEOS")) config.skipVideos = v[0] != '1';
	prepareUserSettings();
	imports::init();
	if (!loadImage(config.exePath)) return 1;

	CPU* c = new CPU();
	ThreadCtx& t = thisThread();
	t.cpu = c;
	t.tid = newTid();
	size_t stack = std::max<size_t>(image.stackReserve, 16u << 20);
	t.stackHigh = newStack(stack, t.stackLow);
	t.teb = makeTeb(t.stackLow, t.stackHigh, t.tid);
	c->gsbase = t.teb;
	c->r[RSP] = t.stackHigh - 0x100;
	registerThread(&t);
	raisePriority("main");
	startWatchdog();
	if (getenv("W3_PROFILE")) config.profile = true;
	if (config.profile) startProfiler();
	log("main thread: stack %llx-%llx, TEB %llx; entry %llx", (unsigned long long)t.stackLow, (unsigned long long)t.stackHigh,
		(unsigned long long)t.teb, (unsigned long long)image.entry);
	initModules(c);
	runTlsCallbacks(c, 1);   // DLL_PROCESS_ATTACH
	uint64_t r = guestCall(c, image.entry, {});
	log("entry point returned %llu", (unsigned long long)r);
	return (int)r;
}
}
