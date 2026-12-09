// USER32 windows and messages: one real window (the game's), window procedures called through guestCall, a message
// queue per thread. The Android surface and input are attached to this later.
#include <unistd.h>

#include <deque>
#include <map>
#include <mutex>

#include "imports64.h"
#include "rt64.h"
#include "wsi64.h"

using namespace rt;

namespace
{
struct WndClass { uint64_t proc = 0; std::u16string name; uint32_t style = 0; uint64_t instance = 0; };
struct Window { uint64_t proc = 0; std::u16string title, cls; uint64_t userData = 0; int x = 0, y = 0, w = 1920, h = 1080; uint32_t style = 0, exStyle = 0; bool visible = false; uint64_t parent = 0; };
struct Msg { uint64_t hwnd; uint32_t msg; uint64_t wp, lp; };

std::mutex mu;
std::map<std::u16string, WndClass> classes;
std::map<uint64_t, Window> windows;
uint64_t nextHwnd = 0x20000;
std::map<uint32_t, std::deque<Msg>> queues;   // per thread id
uint16_t nextAtom = 0xc000;
bool quitPosted = false;

std::u16string lowerW(const char16_t* s) { std::u16string o; for (; s && *s; s++) o += (*s >= 'A' && *s <= 'Z') ? (char16_t)(*s + 32) : *s; return o; }
std::u16string className(uint64_t p)
{
	if (p < 0x10000) { char b[16]; snprintf(b, sizeof b, "#%u", (unsigned)p); return widen(b); }
	return lowerW(wstr(p));
}
uint64_t sendMsg(CPU* c, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp)
{
	uint64_t proc;
	{
		std::lock_guard<std::mutex> l(mu);
		auto it = windows.find(hwnd);
		if (it == windows.end()) return 0;
		proc = it->second.proc;
	}
	return proc ? guestCall(c, proc, {hwnd, msg, wp, lp}) : 0;
}
void registerClass(CPU* c, uint64_t wc, bool ex)
{
	// WNDCLASSEXW: cbSize, style, lpfnWndProc +8, ..., hInstance +24, lpszClassName +64 ; WNDCLASSW: style, proc +8, hInstance +24, name +64-16
	WndClass k;
	if (ex) { k.style = guest::load<uint32_t>(wc + 4); k.proc = guest::load<uint64_t>(wc + 8); k.instance = guest::load<uint64_t>(wc + 24); k.name = className(guest::load<uint64_t>(wc + 64)); }
	else { k.style = guest::load<uint32_t>(wc); k.proc = guest::load<uint64_t>(wc + 8); k.instance = guest::load<uint64_t>(wc + 24); k.name = className(guest::load<uint64_t>(wc + 64)); }
	std::lock_guard<std::mutex> l(mu);
	classes[k.name] = k;
	log("RegisterClass(%s) proc %llx", narrow(k.name.c_str()).c_str(), (unsigned long long)k.proc);
	ret(c, nextAtom++);
}
}

IMPORT(USER32, RegisterClassExW) { registerClass(c, arg(c, 0), true); }
IMPORT(USER32, RegisterClassW) { registerClass(c, arg(c, 0), false); }
IMPORT(USER32, UnregisterClassW) { std::lock_guard<std::mutex> l(mu); classes.erase(className(arg(c, 0))); ret(c, 1); }

IMPORT(USER32, CreateWindowExW)
{
	uint32_t exStyle = (uint32_t)arg(c, 0);
	std::u16string cls = className(arg(c, 1));
	std::u16string title = arg(c, 2) ? std::u16string(wstr(arg(c, 2))) : u"";
	uint32_t style = (uint32_t)arg(c, 3);
	int x = (int)arg(c, 4), y = (int)arg(c, 5), w = (int)arg(c, 6), h = (int)arg(c, 7);
	uint64_t parent = arg(c, 8), param = arg(c, 11);
	uint64_t hwnd;
	{
		std::lock_guard<std::mutex> l(mu);
		auto k = classes.find(cls);
		if (k == classes.end()) { log("CreateWindowEx: class %s not registered", narrow(cls.c_str()).c_str()); setLastError(1407); ret(c, 0); return; }
		hwnd = nextHwnd += 0x10;
		Window win;
		win.proc = k->second.proc; win.title = title; win.cls = cls; win.style = style; win.exStyle = exStyle; win.parent = parent;
		if (w > 0 && w < 0x10000) win.w = w;
		if (h > 0 && h < 0x10000) win.h = h;
		win.x = x == (int)0x80000000 ? 0 : x; win.y = y == (int)0x80000000 ? 0 : y;
		win.visible = style & 0x10000000;
		windows[hwnd] = win;
	}
	wsi::windowCreated(hwnd, w > 0 && w < 0x10000 ? w : 1920, h > 0 && h < 0x10000 ? h : 1080);
	log("CreateWindowEx(%s, \"%s\", %dx%d) -> %llx", narrow(cls.c_str()).c_str(), narrow(title.c_str()).c_str(), w, h, (unsigned long long)hwnd);
	// CREATESTRUCTW on the guest side for WM_NCCREATE / WM_CREATE
	std::vector<uint8_t> csBuf(80, 0);
	uint64_t cs = (uint64_t)(uintptr_t)csBuf.data();
	guest::store<uint64_t>(cs + 0, param);
	guest::store<uint64_t>(cs + 8, image.base);
	guest::store<uint64_t>(cs + 24, parent);
	guest::store<int32_t>(cs + 32, h); guest::store<int32_t>(cs + 36, w); guest::store<int32_t>(cs + 40, y); guest::store<int32_t>(cs + 44, x);
	guest::store<int32_t>(cs + 48, (int32_t)style);
	guest::store<uint64_t>(cs + 56, arg(c, 2));
	guest::store<uint64_t>(cs + 64, arg(c, 1));
	guest::store<uint32_t>(cs + 72, exStyle);
	if (!sendMsg(c, hwnd, 0x0081, 0, cs)) log("WM_NCCREATE returned 0 (the window is kept anyway)");   // WM_NCCREATE
	sendMsg(c, hwnd, 0x0001, 0, cs);                                                                     // WM_CREATE
	{
		int cw, ch;
		{ std::lock_guard<std::mutex> l(mu); auto it = windows.find(hwnd); cw = it != windows.end() ? it->second.w : 1920; ch = it != windows.end() ? it->second.h : 1080; }
		sendMsg(c, hwnd, 0x0005, 0, (uint64_t)(((uint32_t)ch << 16) | (uint32_t)cw));                    // WM_SIZE
	}
	ret(c, hwnd);
}
IMPORT(USER32, DestroyWindow) { sendMsg(c, arg(c, 0), 0x0002, 0, 0); std::lock_guard<std::mutex> l(mu); windows.erase(arg(c, 0)); ret(c, 1); }
IMPORT(USER32, DefWindowProcW) { uint32_t m = (uint32_t)arg(c, 1); ret(c, m == 0x0081 ? 1 : 0); }
IMPORT(USER32, CallWindowProcW) { ret(c, guestCall(c, arg(c, 0), {arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 4)})); }
IMPORT(USER32, SendMessageW) { ret(c, sendMsg(c, arg(c, 0), (uint32_t)arg(c, 1), arg(c, 2), arg(c, 3))); }
IMPORT(USER32, PostMessageW)
{
	std::lock_guard<std::mutex> l(mu);
	queues[thisThread().tid].push_back({arg(c, 0), (uint32_t)arg(c, 1), arg(c, 2), arg(c, 3)});
	ret(c, 1);
}
IMPORT(USER32, PostQuitMessage) { log("PostQuitMessage(%d) from %llx", (int)arg(c, 0), (unsigned long long)guest::load<uint64_t>(c->r[RSP])); std::lock_guard<std::mutex> l(mu); quitPosted = true; queues[thisThread().tid].push_back({0, 0x0012, arg(c, 0), 0}); }
static bool popMsg(uint64_t out, bool remove)
{
	std::lock_guard<std::mutex> l(mu);
	auto& q = queues[thisThread().tid];
	if (q.empty()) return false;
	Msg m = q.front();
	if (remove) q.pop_front();
	// MSG: hwnd, message +8, wParam +16, lParam +24, time +32, pt +36
	guest::store<uint64_t>(out, m.hwnd);
	guest::store<uint32_t>(out + 8, m.msg);
	guest::store<uint64_t>(out + 16, m.wp);
	guest::store<uint64_t>(out + 24, m.lp);
	guest::store<uint32_t>(out + 32, 0);
	guest::store<uint64_t>(out + 36, 0);
	return true;
}
IMPORT(USER32, PeekMessageW) { wsi::pump(); ret(c, popMsg(arg(c, 0), arg(c, 4) & 1)); }
IMPORT(USER32, GetMessageW)
{
	while (!popMsg(arg(c, 0), true)) usleep(5000);
	ret(c, guest::load<uint32_t>(arg(c, 0) + 8) != 0x0012);
}
IMPORT(USER32, TranslateMessage) { ret(c, 0); }
IMPORT(USER32, DispatchMessageW)
{
	uint64_t m = arg(c, 0);
	ret(c, sendMsg(c, guest::load<uint64_t>(m), guest::load<uint32_t>(m + 8), guest::load<uint64_t>(m + 16), guest::load<uint64_t>(m + 24)));
}

static Window* win(uint64_t h) { auto it = windows.find(h); return it == windows.end() ? nullptr : &it->second; }
IMPORT(USER32, ShowWindow) { std::lock_guard<std::mutex> l(mu); Window* w = win(arg(c, 0)); bool was = w && w->visible; if (w) w->visible = arg(c, 1) != 0; ret(c, was); }
IMPORT(USER32, UpdateWindow) { ret(c, 1); }
IMPORT(USER32, SetWindowPos)
{
	std::lock_guard<std::mutex> l(mu);
	if (Window* w = win(arg(c, 0)))
	{
		uint32_t flags = (uint32_t)arg(c, 6);
		if (!(flags & 0x2)) { w->x = (int)arg(c, 2); w->y = (int)arg(c, 3); }
		if (!(flags & 0x1)) { w->w = (int)arg(c, 4); w->h = (int)arg(c, 5); }
	}
	ret(c, 1);
}
static void putRect(uint64_t r, int l, int t, int rr, int b) { guest::store<int32_t>(r, l); guest::store<int32_t>(r + 4, t); guest::store<int32_t>(r + 8, rr); guest::store<int32_t>(r + 12, b); }
IMPORT(USER32, GetClientRect) { std::lock_guard<std::mutex> l(mu); Window* w = win(arg(c, 0)); int dw, dh; wsi::displaySize(dw, dh); putRect(arg(c, 1), 0, 0, w ? w->w : dw, w ? w->h : dh); ret(c, 1); }
IMPORT(USER32, GetWindowRect) { std::lock_guard<std::mutex> l(mu); Window* w = win(arg(c, 0)); if (w) putRect(arg(c, 1), w->x, w->y, w->x + w->w, w->y + w->h); else { int dw, dh; wsi::displaySize(dw, dh); putRect(arg(c, 1), 0, 0, dw, dh); } ret(c, 1); }
IMPORT(USER32, AdjustWindowRect) { ret(c, 1); }
IMPORT(USER32, GetWindowLongPtrW)
{
	std::lock_guard<std::mutex> l(mu);
	Window* w = win(arg(c, 0));
	int i = (int)arg(c, 1);
	ret(c, !w ? 0 : i == -21 ? w->userData : i == -4 ? w->proc : i == -16 ? w->style : i == -20 ? w->exStyle : 0);
}
IMPORT(USER32, SetWindowLongPtrW)
{
	std::lock_guard<std::mutex> l(mu);
	Window* w = win(arg(c, 0));
	int i = (int)arg(c, 1);
	uint64_t v = arg(c, 2), old = 0;
	if (w)
	{
		if (i == -21) { old = w->userData; w->userData = v; }
		else if (i == -4) { old = w->proc; w->proc = v; }
		else if (i == -16) { old = w->style; w->style = (uint32_t)v; }
		else if (i == -20) { old = w->exStyle; w->exStyle = (uint32_t)v; }
	}
	ret(c, old);
}
IMPORT(USER32, SetWindowTextW) { std::lock_guard<std::mutex> l(mu); if (Window* w = win(arg(c, 0))) w->title = wstr(arg(c, 1)); ret(c, 1); }
IMPORT(USER32, GetWindowTextW) { std::lock_guard<std::mutex> l(mu); Window* w = win(arg(c, 0)); ret(c, w ? putW(arg(c, 1), (uint32_t)arg(c, 2), w->title) : 0); }
IMPORT(USER32, GetWindowTextLengthW) { std::lock_guard<std::mutex> l(mu); Window* w = win(arg(c, 0)); ret(c, w ? w->title.size() : 0); }
IMPORT(USER32, GetClassNameW) { std::lock_guard<std::mutex> l(mu); Window* w = win(arg(c, 0)); ret(c, w ? putW(arg(c, 1), (uint32_t)arg(c, 2), w->cls) : 0); }
IMPORT(USER32, GetWindowThreadProcessId) { if (arg(c, 1)) guest::store<uint32_t>(arg(c, 1), (uint32_t)getpid()); ret(c, thisThread().tid); }
IMPORT(USER32, SetFocus) { ret(c, 0); }
IMPORT(USER32, SetForegroundWindow) { ret(c, 1); }
IMPORT(USER32, EnableWindow) { ret(c, 0); }
IMPORT(USER32, InvalidateRect) { ret(c, 1); }
IMPORT(USER32, ValidateRect) { ret(c, 1); }
IMPORT(USER32, BeginPaint) { memset(ptr<void>(arg(c, 1)), 0, 72); ret(c, 0x30000); }
IMPORT(USER32, EndPaint) { ret(c, 1); }
IMPORT(USER32, FillRect) { ret(c, 1); }
IMPORT(USER32, GetCursorPos) { guest::store<int32_t>(arg(c, 0), 960); guest::store<int32_t>(arg(c, 0) + 4, 540); ret(c, 1); }
IMPORT(USER32, SetCursorPos) { ret(c, 1); }
IMPORT(USER32, ScreenToClient) { ret(c, 1); }
IMPORT(USER32, ClientToScreen) { ret(c, 1); }
IMPORT(USER32, SetCursor) { ret(c, 0); }
IMPORT(USER32, SetCapture) { ret(c, 0); }
IMPORT(USER32, ReleaseCapture) { ret(c, 1); }
IMPORT(USER32, ClipCursor) { ret(c, 1); }
IMPORT(USER32, TrackMouseEvent) { ret(c, 1); }
IMPORT(USER32, RegisterRawInputDevices) { ret(c, 1); }
IMPORT(USER32, GetAsyncKeyState) { ret(c, 0); }
IMPORT(USER32, MapVirtualKeyW) { ret(c, 0); }
IMPORT(USER32, RegisterDeviceNotificationW) { ret(c, 0x40000); }
IMPORT(USER32, UnregisterDeviceNotification) { ret(c, 1); }
IMPORT(USER32, GetTopWindow) { ret(c, 0); }
IMPORT(USER32, GetWindow) { ret(c, 0); }
IMPORT(USER32, RegisterClipboardFormatW) { ret(c, 0xc100); }
IMPORT(USER32, OpenClipboard) { ret(c, 0); }
IMPORT(USER32, IsClipboardFormatAvailable) { ret(c, 0); }
