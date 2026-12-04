// Development entry point (Linux x86-64 or arm64 host): runs the lifted witcher3.exe from a game folder.
//   w3run <game folder> [--data DIR] [--trace-imports]
// The lifted code must have been generated from the same witcher3.exe (bin/x64/witcher3.exe in the game folder).
#include <execinfo.h>
#include <signal.h>
#include <unistd.h>

#include "imports64.h"
#include "rt64.h"

// a fault in lifted code: where, and the host backtrace (lifted functions are named f_<guest address>)
static void onFault(int sig, siginfo_t* si, void*)
{
	fprintf(stderr, "[w3] FATAL: signal %d at address %p (thread %u)\n", sig, si->si_addr, rt::thisThread().tid);
	void* bt[48];
	int n = backtrace(bt, 48);
	backtrace_symbols_fd(bt, n, 2);
	_exit(71);
}

int main(int argc, char** argv)
{
	struct sigaction sa{};
	sa.sa_sigaction = onFault;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
	static char altstack[1 << 16];
	stack_t ss{altstack, 0, sizeof altstack};
	sigaltstack(&ss, nullptr);
	sigaction(SIGSEGV, &sa, nullptr);
	sigaction(SIGBUS, &sa, nullptr);
	sigaction(SIGILL, &sa, nullptr);
	sigaction(SIGFPE, &sa, nullptr);
	if (argc < 2) { fprintf(stderr, "usage: w3run <game folder> [--data DIR] [--trace-imports]\n"); return 1; }
	rt::config.gameRoot = argv[1];
	for (int i = 2; i < argc; i++)
	{
		if (!strcmp(argv[i], "--data") && i + 1 < argc) rt::config.dataRoot = argv[++i];
		else if (!strcmp(argv[i], "--trace-imports")) rt::config.traceImports = true;
	}
	rt::config.exePath = rt::config.gameRoot + "/bin/x64/witcher3.exe";
	imports::init();
	if (!rt::loadImage(rt::config.exePath)) return 1;

	// the main thread: its CPU, guest stack and TEB
	CPU* c = new CPU();
	rt::ThreadCtx& t = rt::thisThread();
	t.cpu = c;
	t.tid = rt::newTid();
	size_t stack = std::max<size_t>(rt::image.stackReserve, 16u << 20);
	t.stackHigh = rt::newStack(stack, t.stackLow);
	t.teb = rt::makeTeb(t.stackLow, t.stackHigh, t.tid);
	c->gsbase = t.teb;
	c->r[RSP] = t.stackHigh - 0x100;
	rt::log("main thread: stack %llx-%llx, TEB %llx; entry %llx", (unsigned long long)t.stackLow, (unsigned long long)t.stackHigh,
		(unsigned long long)t.teb, (unsigned long long)rt::image.entry);
	rt::initModules(c);
	rt::runTlsCallbacks(c, 1);   // DLL_PROCESS_ATTACH
	uint64_t r = rt::guestCall(c, rt::image.entry, {});
	rt::log("entry point returned %llu", (unsigned long long)r);
	return (int)r;
}
