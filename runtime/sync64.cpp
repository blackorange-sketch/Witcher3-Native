// Kernel waitable objects (events, mutexes, semaphores, threads) and guest threads.
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

#include <chrono>
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "imports64.h"
#include "rt64.h"

using namespace rt;

namespace
{
// One lock for the state of all waitable objects (simple and correct for WaitForMultipleObjects), but every waiting
// thread sleeps on its own condition variable, listed in the objects it waits for: a signal wakes only the threads
// waiting for that object. (One shared condition variable woke all ~25 waiting threads on every SetEvent and
// ReleaseSemaphore: the job system's wake-ups were slow and the render thread spun waiting for its jobs.)
std::mutex waitMu;
std::condition_variable waitCv;   // CREATE_SUSPENDED threads only

struct Waitable : Object
{
	using Object::Object;
	std::vector<std::condition_variable*> waiters;   // under waitMu
	uint32_t setBy = 0; uint64_t setFrom = 0;          // the last thread that signalled it, and from where (profiler)
	virtual bool ready(uint32_t tid) const = 0;
	virtual void acquire(uint32_t tid) = 0;   // after a successful wait
};
struct Event : Waitable
{
	bool manual, signaled;
	Event(bool m, bool s) : Waitable(KEvent), manual(m), signaled(s) {}
	bool ready(uint32_t) const override { return signaled; }
	void acquire(uint32_t) override { if (!manual) signaled = false; }
};
struct Mutex : Waitable
{
	uint32_t owner = 0, count = 0;
	Mutex() : Waitable(KMutex) {}
	bool ready(uint32_t tid) const override { return !owner || owner == tid; }
	void acquire(uint32_t tid) override { owner = tid; count++; }
};
struct Semaphore : Waitable
{
	int32_t count, max;
	Semaphore(int32_t c, int32_t m) : Waitable(KSemaphore), count(c), max(m) {}
	bool ready(uint32_t) const override { return count > 0; }
	void acquire(uint32_t) override { count--; }
};
struct Thread : Waitable
{
	bool done = false;
	uint32_t exitCode = 259;   // STILL_ACTIVE
	uint32_t tid = 0;
	uint64_t start = 0, param = 0;
	uint32_t suspend = 0;   // CREATE_SUSPENDED: the thread waits for ResumeThread before running guest code
	Thread() : Waitable(KThread) {}
	bool ready(uint32_t) const override { return done; }
	void acquire(uint32_t) override {}
};

struct AlwaysReady : Waitable
{
	AlwaysReady() : Waitable(KEvent) {}
	bool ready(uint32_t) const override { return true; }
	void acquire(uint32_t) override {}
};
// a file handle is signalled when its (here always synchronous) I/O is done
Waitable* waitable(uint64_t h)
{
	static AlwaysReady fileDone;
	Object* o = getHandle(h);
	if (!o || o->kind == KFind || o->kind == KMapping) return nullptr;
	if (o->kind == KFile) return &fileDone;
	return dynamic_cast<Waitable*>(o);
}

// WAIT_OBJECT_0 + i, WAIT_TIMEOUT 0x102, WAIT_FAILED
uint32_t waitFor(const uint64_t* hs, uint32_t n, bool all, uint32_t ms)
{
	std::vector<Waitable*> ws(n);
	for (uint32_t i = 0; i < n; i++)
	{
		if (hs[i] == ~1ull) { ws[i] = nullptr; continue; }   // the current thread: never signalled
		ws[i] = waitable(hs[i]);
		if (!ws[i]) { setLastError(6); return 0xffffffffu; }
	}
	uint32_t tid = thisThread().tid;
	static thread_local std::condition_variable cv;
	std::unique_lock<std::mutex> l(waitMu);
	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
	bool listed = false;
	auto unlist = [&] {
		if (!listed) return;
		for (auto* w : ws) if (w) { auto& v = w->waiters; v.erase(std::remove(v.begin(), v.end(), &cv), v.end()); }
		listed = false;
	};
	for (;;)
	{
		if (all)
		{
			bool ok = true;
			for (auto* w : ws) if (!w || !w->ready(tid)) ok = false;
			if (ok) { unlist(); for (auto* w : ws) w->acquire(tid); return 0; }
		}
		else
			for (uint32_t i = 0; i < n; i++) if (ws[i] && ws[i]->ready(tid)) { unlist(); ws[i]->acquire(tid); return i; }
		if (ms == 0) return 0x102;
		if (!listed) { for (auto* w : ws) if (w) w->waiters.push_back(&cv); listed = true; }
		if (ms == 0xffffffffu) cv.wait(l);
		else if (cv.wait_until(l, deadline) == std::cv_status::timeout)
		{
			// one last look (a signal may have come with the timeout)
			for (uint32_t i = 0; !all && i < n; i++) if (ws[i] && ws[i]->ready(tid)) { unlist(); ws[i]->acquire(tid); return i; }
			unlist();
			return 0x102;
		}
	}
}
// wake the threads waiting for w (waitMu held)
void wake(Waitable* w) { for (auto* cv : w->waiters) cv->notify_one(); }

uint64_t createEvent(bool manual, bool initial) { return newHandle(new Event(manual, initial)); }
}

bool rt::setEventHandle(uint64_t h)
{
	auto* e = dynamic_cast<Event*>(waitable(h));
	if (!e) return false;
	{ std::lock_guard<std::mutex> l(waitMu); e->signaled = true; wake(e); }
	return true;
}

IMPORT(KERNEL32, CreateEventW) { ret(c, createEvent(arg(c, 1) != 0, arg(c, 2) != 0)); }
IMPORT(KERNEL32, CreateEventA) { ret(c, createEvent(arg(c, 1) != 0, arg(c, 2) != 0)); }
IMPORT(KERNEL32, SetEvent)
{
	auto* e = dynamic_cast<Event*>(waitable(arg(c, 0)));
	if (!e) { ret(c, 0); return; }
	{ std::lock_guard<std::mutex> l(waitMu); e->signaled = true; e->setBy = thisThread().tid; e->setFrom = guest::load<uint64_t>(c->r[4]); wake(e); }
	ret(c, 1);
}
IMPORT(KERNEL32, ResetEvent)
{
	auto* e = dynamic_cast<Event*>(waitable(arg(c, 0)));
	if (!e) { ret(c, 0); return; }
	std::lock_guard<std::mutex> l(waitMu);
	e->signaled = false;
	ret(c, 1);
}
static void createMutex(CPU* c, bool owned)
{
	auto* m = new Mutex();
	if (owned) { m->owner = thisThread().tid; m->count = 1; }
	ret(c, newHandle(m));
}
IMPORT(KERNEL32, CreateMutexW) { createMutex(c, arg(c, 1) != 0); }
IMPORT(KERNEL32, CreateMutexA) { createMutex(c, arg(c, 1) != 0); }
IMPORT(KERNEL32, ReleaseMutex)
{
	auto* m = dynamic_cast<Mutex*>(waitable(arg(c, 0)));
	if (!m) { ret(c, 0); return; }
	{
		std::lock_guard<std::mutex> l(waitMu);
		if (m->owner != thisThread().tid) { setLastError(288); ret(c, 0); return; }
		if (--m->count == 0) m->owner = 0;
		wake(m);
	}
	ret(c, 1);
}
IMPORT(KERNEL32, CreateSemaphoreW) { ret(c, newHandle(new Semaphore((int32_t)arg(c, 1), (int32_t)arg(c, 2)))); }
IMPORT(KERNEL32, CreateSemaphoreA) { ret(c, newHandle(new Semaphore((int32_t)arg(c, 1), (int32_t)arg(c, 2)))); }
IMPORT(KERNEL32, ReleaseSemaphore)
{
	auto* s = dynamic_cast<Semaphore*>(waitable(arg(c, 0)));
	if (!s) { ret(c, 0); return; }
	{
		std::lock_guard<std::mutex> l(waitMu);
		if (arg(c, 2)) guest::store<int32_t>(arg(c, 2), s->count);
		s->count = std::min(s->max, s->count + (int32_t)arg(c, 1));
		s->setBy = thisThread().tid; s->setFrom = guest::load<uint64_t>(c->r[4]);
		wake(s);
	}
	ret(c, 1);
}
IMPORT(KERNEL32, WaitForSingleObject)
{
	uint64_t h = arg(c, 0);
	// with the profiler: a long wait of the main thread (the frame waits with it) and who ended it
	bool watch = config.profile && thisThread().tid == 4100;
	auto t0 = watch ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
	uint32_t r = waitFor(&h, 1, false, (uint32_t)arg(c, 1));
	if (watch)
	{
		double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		static std::atomic<int> told{0};
		if (ms >= 40 && told.fetch_add(1) < 300)
		{
			Waitable* w = waitable(h);
			uint32_t by = 0; uint64_t from = 0;
			if (w) { std::lock_guard<std::mutex> l(waitMu); by = w->setBy; from = w->setFrom; }
			log("long wait: main thread %.0f ms at %llx for handle %llx (%s), signalled by thread %u from %llx", ms,
				(unsigned long long)guest::load<uint64_t>(c->r[4]), (unsigned long long)h, r == 0x102 ? "timed out" : "done", by, (unsigned long long)from);
		}
	}
	ret(c, r);
}
IMPORT(KERNEL32, WaitForMultipleObjectsEx)
{
	uint32_t n = (uint32_t)arg(c, 0);
	std::vector<uint64_t> hs(n);
	for (uint32_t i = 0; i < n; i++) hs[i] = guest::load<uint64_t>(arg(c, 1) + 8 * i);
	ret(c, waitFor(hs.data(), n, arg(c, 2) != 0, (uint32_t)arg(c, 3)));
}
IMPORT(KERNEL32, CloseHandle) { ret(c, closeHandle(arg(c, 0)) ? 1 : 1); }

// ---------------------------------------------------------------------------------------------------------------
// threads: each guest thread is a host thread with its own CPU, guest stack and TEB
static void threadMain(Thread* t, size_t stackSize)
{
	CPU* cpu = new CPU();
	uint64_t low;
	uint64_t high = newStack(stackSize, low);
	ThreadCtx& ctx = thisThread();
	ctx.cpu = cpu; ctx.tid = t->tid; ctx.stackLow = low; ctx.stackHigh = high;
	ctx.teb = makeTeb(low, high, t->tid);
	registerThread(&ctx);
	cpu->gsbase = ctx.teb;
	cpu->r[RSP] = high - 0x100;
	runTlsCallbacks(cpu, 2);   // DLL_THREAD_ATTACH
	uint64_t code = guestCall(cpu, t->start, {t->param});
	{
		std::lock_guard<std::mutex> l(waitMu);
		t->exitCode = (uint32_t)code;
		t->done = true;
		wake(t);
	}
}
struct ThreadExit { uint32_t code; };
static void threadEntry(Thread* t, size_t stackSize)
{
	{
		std::unique_lock<std::mutex> l(waitMu);
		while (t->suspend) waitCv.wait(l);
	}
	try { threadMain(t, stackSize); }
	catch (ThreadExit& e)
	{
		{ std::lock_guard<std::mutex> l(waitMu); t->exitCode = e.code; t->done = true; wake(t); }
	}
	unregisterThread(&thisThread());
}
IMPORT(KERNEL32, CreateThread)
{
	auto* t = new Thread();
	t->tid = newTid();
	t->start = arg(c, 2);
	t->param = arg(c, 3);
	size_t stack = std::max<uint64_t>(arg(c, 1), 1u << 20);
	stack = std::max<size_t>(stack, 2u << 20);
	uint32_t flags = (uint32_t)arg(c, 4);
	if (arg(c, 5)) guest::store<uint32_t>(arg(c, 5), t->tid);
	uint64_t h = newHandle(t);
	if (flags & 4) t->suspend = 1;   // CREATE_SUSPENDED
	// the host stack holds the lifted functions' C frames (large at -O2): far more than the default (1 MB on Android)
	struct Start { Thread* t; size_t stack; };
	auto* st = new Start{t, stack};
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 64u << 20);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	pthread_t th;
	pthread_create(&th, &attr, [](void* p) -> void* { auto* s = (Start*)p; threadEntry(s->t, s->stack); delete s; return nullptr; }, st);
	pthread_attr_destroy(&attr);
	ret(c, h);
}
IMPORT(KERNEL32, ExitThread) { throw ThreadExit{(uint32_t)arg(c, 0)}; }
IMPORT(KERNEL32, TerminateThread) { ret(c, 0); }
IMPORT(KERNEL32, GetExitCodeThread)
{
	auto* t = dynamic_cast<Thread*>(waitable(arg(c, 0)));
	if (!t) { ret(c, 0); return; }
	std::lock_guard<std::mutex> l(waitMu);
	guest::store<uint32_t>(arg(c, 1), t->exitCode);
	ret(c, 1);
}
IMPORT(KERNEL32, ResumeThread)
{
	auto* t = dynamic_cast<Thread*>(waitable(arg(c, 0)));
	if (!t) { ret(c, ~0u); return; }
	uint32_t prev;
	{ std::lock_guard<std::mutex> l(waitMu); prev = t->suspend; if (t->suspend) t->suspend--; }
	waitCv.notify_all();
	ret(c, prev);
}
IMPORT(KERNEL32, SuspendThread) { ret(c, 0); }
IMPORT(KERNEL32, OpenThread) { ret(c, 0); }
IMPORT(KERNEL32, GetThreadContext) { ret(c, 0); }
