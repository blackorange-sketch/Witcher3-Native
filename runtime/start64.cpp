// Starting the game: imports, the image and its DLLs, the main thread (CPU, guest stack, TEB), TLS callbacks and the
// entry point. Shared by the development runner and the Android app.
#include "imports64.h"
#include "rt64.h"

namespace rt
{
int runGame()
{
	config.exePath = config.gameRoot + "/bin/x64/witcher3.exe";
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
	log("main thread: stack %llx-%llx, TEB %llx; entry %llx", (unsigned long long)t.stackLow, (unsigned long long)t.stackHigh,
		(unsigned long long)t.teb, (unsigned long long)image.entry);
	initModules(c);
	runTlsCallbacks(c, 1);   // DLL_PROCESS_ATTACH
	uint64_t r = guestCall(c, image.entry, {});
	log("entry point returned %llu", (unsigned long long)r);
	return (int)r;
}
}
