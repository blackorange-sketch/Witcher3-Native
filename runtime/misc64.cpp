// The smaller system DLLs: ADVAPI32, SHELL32, OLE32, WINMM, VCOMP110 (OpenMP), XINPUT, DINPUT8, WS2_32, USER32/GDI32
// basics. Graphics (d3d11/dxgi) come later through DXVK.
#include <mutex>
#include <memory>
#include <map>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <vector>

#include "imports64.h"
#include "rt64.h"
#include "wsi64.h"

using namespace rt;

// ---- ADVAPI32: no registry (every key is missing), no crypto provider
IMPORT(ADVAPI32, RegOpenKeyExW) { log("RegOpenKeyEx(%s)", arg(c, 1) ? narrow(wstr(arg(c, 1))).c_str() : ""); ret(c, 2); }
IMPORT(ADVAPI32, RegCreateKeyExW) { ret(c, 5); }
IMPORT(ADVAPI32, RegQueryValueExW) { ret(c, 2); }
IMPORT(ADVAPI32, RegSetValueExW) { ret(c, 5); }
IMPORT(ADVAPI32, RegSetValueExA) { ret(c, 5); }
IMPORT(ADVAPI32, RegCloseKey) { ret(c, 0); }
IMPORT(ADVAPI32, GetUserNameW) { uint32_t cap = guest::load<uint32_t>(arg(c, 1)); uint32_t n = putW(arg(c, 0), cap, u"Geralt"); guest::store<uint32_t>(arg(c, 1), n + 1); ret(c, n < cap); }
IMPORT(ADVAPI32, CryptAcquireContextW) { setLastError(0x80090016); ret(c, 0); }

// ---- SHELL32: the user folders live under the writable data root (drive_c)
IMPORT(SHELL32, SHGetFolderPathW)
{
	uint32_t csidl = (uint32_t)arg(c, 1) & 0xff;
	std::u16string p;
	switch (csidl)
	{
	case 0x05: p = u"C:\\Users\\Geralt\\Documents"; break;           // CSIDL_PERSONAL
	case 0x1a: p = u"C:\\Users\\Geralt\\AppData\\Roaming"; break;    // CSIDL_APPDATA
	case 0x1c: p = u"C:\\Users\\Geralt\\AppData\\Local"; break;      // CSIDL_LOCAL_APPDATA
	case 0x23: p = u"C:\\ProgramData"; break;                        // CSIDL_COMMON_APPDATA
	case 0x28: p = u"C:\\Users\\Geralt"; break;                      // CSIDL_PROFILE
	default: p = u"C:\\Users\\Geralt"; break;
	}
	std::string hp = hostPath(narrow(p.c_str()));
	for (size_t i = 1; i <= hp.size(); i++) if (i == hp.size() || hp[i] == '/') mkdir(hp.substr(0, i).c_str(), 0755);
	putW(arg(c, 4), 260, p);
	ret(c, 0);
}
IMPORT(SHELL32, SHCreateDirectoryExW)
{
	std::string hp = hostPath(narrow(wstr(arg(c, 1))));
	struct stat st;
	if (stat(hp.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) { ret(c, 0); return; }   // already there: one stat
	for (size_t i = 1; i <= hp.size(); i++) if (i == hp.size() || hp[i] == '/') mkdir(hp.substr(0, i).c_str(), 0755);
	ret(c, 0);
}

// ---- OLE32: COM is up, but no class is registered yet (XAudio2, WIC... come with their implementations)
IMPORT(OLE32, CoInitialize) { ret(c, 0); }
IMPORT(OLE32, CoInitializeEx) { ret(c, 0); }
IMPORT(OLE32, CoUninitialize) {}
IMPORT(OLE32, CoCreateInstance)
{
	const uint32_t* g = ptr<const uint32_t>(arg(c, 0));
	if (uint64_t o = g ? createDirectSound(g[0]) : 0)
	{
		log("CoCreateInstance({%08x-...}) -> DirectSound", g[0]);
		guest::store<uint64_t>(arg(c, 4), o);
		ret(c, 0);
		return;
	}
	log("CoCreateInstance({%08x-...}) -> class not registered", g ? g[0] : 0);
	if (arg(c, 4)) guest::store<uint64_t>(arg(c, 4), 0);
	ret(c, 0x80040154u);
}
IMPORT(OLE32, StringFromGUID2)
{
	const uint8_t* g = ptr<const uint8_t>(arg(c, 0));
	char b[64];
	snprintf(b, sizeof b, "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", *(const uint32_t*)g, *(const uint16_t*)(g + 4), *(const uint16_t*)(g + 6),
		g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
	uint32_t n = putW(arg(c, 1), (uint32_t)arg(c, 2), widen(b));
	ret(c, n == strlen(b) ? n + 1 : 0);
}

// ---- WINMM
IMPORT(WINMM, timeGetTime) { ret(c, (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
IMPORT(WINMM, timeBeginPeriod) { ret(c, 0); }
IMPORT(WINMM, timeEndPeriod) { ret(c, 0); }
// timeSetEvent(delay, resolution, callback or event, user, flags): the video's sound thread runs on a periodic timer
// that sets an event (TIME_CALLBACK_EVENT_SET / _PULSE); a host thread does that. Function callbacks are not supported.
namespace
{
std::mutex timerMu;
std::map<uint32_t, std::shared_ptr<std::atomic<bool>>> timers;
uint32_t nextTimer = 1;
}
IMPORT(WINMM, timeSetEvent)
{
	uint32_t delay = (uint32_t)arg(c, 0), flags = (uint32_t)arg(c, 4);
	uint64_t cb = arg(c, 2);
	if (!(flags & 0x30)) { log("timeSetEvent: function callbacks not supported (flags %x)", flags); ret(c, 0); return; }
	auto stop = std::make_shared<std::atomic<bool>>(false);
	uint32_t id;
	{ std::lock_guard<std::mutex> l(timerMu); id = nextTimer++; timers[id] = stop; }
	bool periodic = flags & 1;
	std::thread([=] {
		auto next = std::chrono::steady_clock::now();
		do
		{
			next += std::chrono::milliseconds(delay ? delay : 1);
			std::this_thread::sleep_until(next);
			if (*stop) break;
			setEventHandle(cb);
		} while (periodic);
	}).detach();
	ret(c, id);
}
IMPORT(WINMM, timeKillEvent)
{
	std::lock_guard<std::mutex> l(timerMu);
	auto it = timers.find((uint32_t)arg(c, 0));
	if (it == timers.end()) { ret(c, 97); return; }   // MMSYSERR_INVALPARAM
	*it->second = true;
	timers.erase(it);
	ret(c, 0);
}

// ---- VCOMP110 (OpenMP runtime): parallel regions run on the calling thread as a team of one
// void _vcomp_fork(BOOL if, int nargs, void (*wrapper)(...), ...)
IMPORT(VCOMP110, _vcomp_fork)
{
	int n = (int)arg(c, 1);
	uint64_t fn = arg(c, 2);
	uint64_t a[8] = {};
	for (int i = 0; i < n && i < 8; i++) a[i] = arg(c, 3 + i);
	if (n > 8) fatal("_vcomp_fork with %d arguments", n);
	guestCall(c, fn, {a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]});
}
// void _vcomp_for_static_simple_init(unsigned first, unsigned last, int step, BOOL increment, unsigned* begin, unsigned* end)
IMPORT(VCOMP110, _vcomp_for_static_simple_init)
{
	guest::store<uint32_t>(arg(c, 4), (uint32_t)arg(c, 0));
	guest::store<uint32_t>(arg(c, 5), (uint32_t)arg(c, 1));
}
IMPORT(VCOMP110, _vcomp_for_static_end) {}

// ---- XINPUT1_3 (by ordinal): no pad connected yet
// user 0 is the on-screen pad (Android) when it is shown
PadState rt::pad;
IMPORT_AS(XINPUT1_3, XInputGetState, "#2")
{
	if (arg(c, 0) != 0 || !pad.connected) { ret(c, 1167); return; }   // ERROR_DEVICE_NOT_CONNECTED
	uint8_t* st = ptr<uint8_t>(arg(c, 1));
	*(uint32_t*)st = pad.packet.load();
	*(uint16_t*)(st + 4) = (uint16_t)pad.buttons.load();
	st[6] = pad.lt; st[7] = pad.rt;
	*(int16_t*)(st + 8) = pad.lx; *(int16_t*)(st + 10) = pad.ly;
	*(int16_t*)(st + 12) = pad.rx; *(int16_t*)(st + 14) = pad.ry;
	ret(c, 0);
}
IMPORT_AS(XINPUT1_3, XInputSetState, "#3") { ret(c, arg(c, 0) == 0 && pad.connected ? 0 : 1167); }   // vibration: ignored

// ---- DINPUT8
// A DirectInput with no game controllers: keyboard and mouse devices exist but report nothing (input on
// Android comes through the window messages). Objects are guest memory whose vtables point at host stubs.
namespace dinput
{
uint64_t vtable(const char* iface, const std::vector<imports::HostFn>& fns)
{
	uint64_t* t = (uint64_t*)calloc(fns.size(), 8);
	for (size_t i = 0; i < fns.size(); i++) t[i] = imports::addDynamic("dinput8", std::string(iface) + "#" + std::to_string(i), fns[i], 0);
	return (uint64_t)(uintptr_t)t;
}
uint64_t object(uint64_t vt) { uint64_t* o = (uint64_t*)calloc(2, 8); o[0] = vt; return (uint64_t)(uintptr_t)o; }
void ok(CPU* c) { ret(c, 0); }
void one(CPU* c) { ret(c, 1); }
void notImpl(CPU* c) { ret(c, 0x80004001u); }   // E_NOTIMPL
uint64_t deviceVtbl()
{
	static uint64_t vt = vtable("IDirectInputDevice8W", {
		notImpl, one, one,                                                    // QueryInterface, AddRef, Release
		[](CPU* c) {                                                          // GetCapabilities(DIDEVCAPS*)
			uint8_t* caps = ptr<uint8_t>(arg(c, 1));
			uint32_t size = *(uint32_t*)caps;
			memset(caps + 4, 0, size > 4 ? size - 4 : 0);
			*(uint32_t*)(caps + 4) = 1;                                       // DIDC_ATTACHED
			ret(c, 0);
		},
		ok,                                                                   // EnumObjects
		[](CPU* c) {                                                          // GetProperty(guid, DIPROPHEADER*)
			uint8_t* h = ptr<uint8_t>(arg(c, 2));
			uint32_t size = *(uint32_t*)h, hdr = *(uint32_t*)(h + 4);
			if (size > hdr) memset(h + hdr, 0, size - hdr);
			ret(c, 0);
		},
		ok, ok, ok,                                                           // SetProperty, Acquire, Unacquire
		[](CPU* c) { memset(ptr<void>(arg(c, 2)), 0, (size_t)(uint32_t)arg(c, 1)); ret(c, 0); },   // GetDeviceState
		[](CPU* c) { if (arg(c, 3)) guest::store<uint32_t>(arg(c, 3), 0); ret(c, 0); },          // GetDeviceData
		ok, ok, ok,                                                           // SetDataFormat, SetEventNotification, SetCooperativeLevel
		notImpl,                                                              // GetObjectInfo
		[](CPU* c) {                                                          // GetDeviceInfo(DIDEVICEINSTANCEW*)
			uint8_t* d = ptr<uint8_t>(arg(c, 1));
			uint32_t size = *(uint32_t*)d;
			memset(d + 4, 0, size > 4 ? size - 4 : 0);
			ret(c, 0);
		},
		ok, ok,                                                               // RunControlPanel, Initialize
		notImpl, ok, notImpl, notImpl, notImpl, ok, notImpl,                  // CreateEffect .. Escape
		ok, notImpl, ok, notImpl, notImpl, notImpl, notImpl,                  // Poll .. GetImageInfo
	});
	return vt;
}
uint64_t inputVtbl()
{
	static uint64_t vt = vtable("IDirectInput8W", {
		notImpl, one, one,                                                    // QueryInterface, AddRef, Release
		[](CPU* c) {                                                          // CreateDevice(guid, out, outer)
			guest::store<uint64_t>(arg(c, 2), object(deviceVtbl()));
			ret(c, 0);
		},
		ok,                                                                   // EnumDevices: no devices beyond keyboard/mouse
		[](CPU* c) { ret(c, 1); },                                            // GetDeviceStatus: S_FALSE (not attached)
		ok, ok,                                                               // RunControlPanel, Initialize
		[](CPU* c) { ret(c, 0x80040154u); },                                  // FindDevice: not found
		ok, ok,                                                               // EnumDevicesBySemantics, ConfigureDevices
	});
	return vt;
}
}
IMPORT(DINPUT8, DirectInput8Create)
{
	log("DirectInput8Create: keyboard/mouse only, no game controllers");
	guest::store<uint64_t>(arg(c, 3), dinput::object(dinput::inputVtbl()));
	ret(c, 0);
}

// ---- WS2_32
IMPORT(WS2_32, WSAStartup)
{
	uint8_t* d = ptr<uint8_t>(arg(c, 1));
	memset(d, 0, 408);
	*(uint16_t*)d = 0x0202; *(uint16_t*)(d + 2) = 0x0202;
	ret(c, 0);
}
IMPORT(WS2_32, WSACleanup) { ret(c, 0); }
// No network: sockets fail with WSAENETDOWN, byte-order helpers work.
static thread_local uint32_t wsaError = 0;
static void sockFail(CPU* c) { wsaError = 10050; ret(c, ~0ull); }   // SOCKET_ERROR / INVALID_SOCKET
IMPORT_AS(WS2_32, ws_htonl, "#8") { ret(c, __builtin_bswap32((uint32_t)arg(c, 0))); }
IMPORT_AS(WS2_32, ws_htons, "#9") { ret(c, __builtin_bswap16((uint16_t)arg(c, 0))); }
IMPORT_AS(WS2_32, ws_ntohl, "#14") { ret(c, __builtin_bswap32((uint32_t)arg(c, 0))); }
IMPORT_AS(WS2_32, ws_ntohs, "#15") { ret(c, __builtin_bswap16((uint16_t)arg(c, 0))); }
IMPORT_AS(WS2_32, ws_socket, "#23") { sockFail(c); }
IMPORT_AS(WS2_32, ws_setsockopt, "#21") { sockFail(c); }
IMPORT_AS(WS2_32, ws_getsockopt, "#7") { sockFail(c); }
IMPORT_AS(WS2_32, ws_select, "#18") { sockFail(c); }
IMPORT_AS(WS2_32, ws_sendto, "#20") { sockFail(c); }
IMPORT_AS(WS2_32, ws_send, "#19") { sockFail(c); }
IMPORT_AS(WS2_32, ws_recvfrom, "#17") { sockFail(c); }
IMPORT_AS(WS2_32, ws_recv, "#16") { sockFail(c); }
IMPORT_AS(WS2_32, ws_listen, "#13") { sockFail(c); }
IMPORT_AS(WS2_32, ws_getpeername, "#5") { sockFail(c); }
IMPORT_AS(WS2_32, ws_getsockname, "#6") { sockFail(c); }
IMPORT_AS(WS2_32, ws_ioctlsocket, "#10") { sockFail(c); }
IMPORT_AS(WS2_32, ws_connect, "#4") { sockFail(c); }
IMPORT_AS(WS2_32, ws_closesocket, "#3") { ret(c, 0); }
IMPORT_AS(WS2_32, ws_bind, "#2") { sockFail(c); }
IMPORT_AS(WS2_32, ws_accept, "#1") { sockFail(c); }
IMPORT_AS(WS2_32, ws_inet_addr, "#11") { ret(c, 0xffffffffu); }   // INADDR_NONE
IMPORT_AS(WS2_32, ws_WSAGetLastError, "#111") { ret(c, wsaError); }
IMPORT_AS(WS2_32, ws_WSASetLastError, "#112") { wsaError = (uint32_t)arg(c, 0); ret(c, 0); }
IMPORT_AS(WS2_32, ws_gethostbyname, "#52") { wsaError = 11001; ret(c, 0); }   // WSAHOST_NOT_FOUND
IMPORT_AS(WS2_32, ws_WSAFDIsSet, "#151") { ret(c, 0); }
IMPORT_AS(WS2_32, ws_WSAStartup, "#115")
{
	uint8_t* d = ptr<uint8_t>(arg(c, 1));
	memset(d, 0, 408);
	*(uint16_t*)d = 0x0202; *(uint16_t*)(d + 2) = 0x0202;
	ret(c, 0);
}
IMPORT_AS(WS2_32, ws_WSACleanup, "#116") { ret(c, 0); }
IMPORT_AS(WS2_32, ws_gethostname, "#57") { ret(c, putA(arg(c, 0), (uint32_t)arg(c, 1), "kaer-morhen") < arg(c, 1) ? 0 : ~0ull); }
IMPORT(WS2_32, getaddrinfo) { ret(c, 11001); }
IMPORT(WS2_32, freeaddrinfo) { ret(c, 0); }
IMPORT(WS2_32, WSAIoctl) { sockFail(c); }
IMPORT(WS2_32, gethostname) { ret(c, putA(arg(c, 0), (uint32_t)arg(c, 1), "kaer-morhen") < arg(c, 1) ? 0 : ~0ull); }

// ---- D3DCOMPILER_47: blobs (the game ships compiled shaders; run-time HLSL compilation is not available)
namespace blob
{
struct Blob { uint64_t vtbl; uint32_t refs; uint32_t pad; uint64_t size; uint64_t data; };
uint64_t vtbl()
{
	static uint64_t vt = dinput::vtable("ID3DBlob", {
		[](CPU* c) { ret(c, 0x80004002u); },                                             // QueryInterface: E_NOINTERFACE
		[](CPU* c) { Blob* b = ptr<Blob>(arg(c, 0)); ret(c, ++b->refs); },               // AddRef
		[](CPU* c) {                                                                     // Release
			Blob* b = ptr<Blob>(arg(c, 0));
			uint32_t r = --b->refs;
			if (!r) { free((void*)(uintptr_t)b->data); free(b); }
			ret(c, r);
		},
		[](CPU* c) { ret(c, ptr<Blob>(arg(c, 0))->data); },                              // GetBufferPointer
		[](CPU* c) { ret(c, ptr<Blob>(arg(c, 0))->size); },                              // GetBufferSize
	});
	return vt;
}
uint64_t make(const void* src, uint64_t size)
{
	Blob* b = (Blob*)calloc(1, sizeof(Blob));
	b->vtbl = vtbl(); b->refs = 1; b->size = size;
	b->data = (uint64_t)(uintptr_t)calloc(1, size ? size : 1);
	if (src) memcpy((void*)(uintptr_t)b->data, src, size);
	return (uint64_t)(uintptr_t)b;
}
}
IMPORT(D3DCOMPILER_47, D3DCreateBlob) { guest::store<uint64_t>(arg(c, 1), blob::make(nullptr, arg(c, 0))); ret(c, 0); }
IMPORT(D3DCOMPILER_47, D3DStripShader) { guest::store<uint64_t>(arg(c, 3), blob::make(ptr<void>(arg(c, 0)), arg(c, 1))); ret(c, 0); }   // left unstripped
IMPORT(D3DCOMPILER_47, D3DCompile)
{
	log("D3DCompile(%s, %s): run-time shader compilation is not available", arg(c, 5) ? ptr<const char>(arg(c, 5)) : "?", arg(c, 6) ? ptr<const char>(arg(c, 6)) : "?");
	if (arg(c, 9)) guest::store<uint64_t>(arg(c, 9), 0);
	if (arg(c, 10)) guest::store<uint64_t>(arg(c, 10), 0);
	ret(c, 0x80004005u);
}


// ---- NVIDIA HBAO+ (GFSDK_SSAO): not available, the game falls back to its own SSAO
IMPORT_IN(GFSDK_SSAO, "GFSDK_SSAO.win64.dll", CreateContext, "GFSDK_SSAO_CreateContext_D3D11")
{
	if (arg(c, 1)) guest::store<uint64_t>(arg(c, 1), 0);
	ret(c, 1);   // not GFSDK_SSAO_OK
}

// ---- GDI32: only what window setup touches
IMPORT(GDI32, GetStockObject) { ret(c, 0x30000 + (uint32_t)arg(c, 0)); }
IMPORT(GDI32, CreateDCA) { ret(c, 0x31000); }
IMPORT(GDI32, DeleteDC) { ret(c, 1); }
IMPORT(GDI32, ExtEscape) { ret(c, 0); }   // no driver escapes
IMPORT(GDI32, SetTextColor) { ret(c, 0); }
IMPORT(GDI32, SetBkMode) { ret(c, 1); }

// ---- HID / SETUPAPI: no HID devices (the game looks for controllers)
IMPORT(HID, HidD_GetHidGuid)
{
	static const uint8_t guid[16] = {0xb2, 0x55, 0x1e, 0x4d, 0x6f, 0xf1, 0xcf, 0x11, 0x88, 0xcb, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30};
	memcpy(ptr<void>(arg(c, 0)), guid, 16);
}
IMPORT(SETUPAPI, SetupDiGetClassDevsW) { ret(c, 0x32000); }   // an empty device list
IMPORT(SETUPAPI, SetupDiEnumDeviceInterfaces) { setLastError(259); ret(c, 0); }   // ERROR_NO_MORE_ITEMS
IMPORT(SETUPAPI, SetupDiGetDeviceInterfaceDetailW) { setLastError(259); ret(c, 0); }
IMPORT(SETUPAPI, SetupDiDestroyDeviceInfoList) { ret(c, 1); }

// ---- USER32 / GDI32 basics (windowing comes with the Android surface)
IMPORT(USER32, GetSystemMetrics)
{
	int i = (int)arg(c, 0), w, h;
	wsi::displaySize(w, h);
	ret(c, i == 0 || i == 16 || i == 78 ? w : i == 1 || i == 17 || i == 79 ? h : i == 80 ? 1 : 0);   // SM_CXSCREEN/CYSCREEN, full-screen and virtual sizes, SM_CMONITORS
}
IMPORT(USER32, MessageBoxW)
{
	log("MessageBox [%s]: %s", arg(c, 2) ? narrow(wstr(arg(c, 2))).c_str() : "", arg(c, 1) ? narrow(wstr(arg(c, 1))).c_str() : "");
	ret(c, 1);
}
IMPORT(USER32, DisableProcessWindowsGhosting) {}
// the display counter: games loop "while (ShowCursor(FALSE) >= 0)" until the cursor is hidden
IMPORT(USER32, ShowCursor)
{
	static std::atomic<int> count{0};
	int n = arg(c, 0) & 0xffffffff ? ++count : --count;
	ret(c, (uint64_t)(int64_t)n);
}
IMPORT(USER32, GetDesktopWindow) { ret(c, 0x10010); }
IMPORT(USER32, GetForegroundWindow) { ret(c, 0x10020); }
IMPORT(USER32, LoadCursorW) { ret(c, 0x10030); }
IMPORT(USER32, LoadIconW) { ret(c, 0x10040); }
IMPORT(USER32, LoadImageW) { ret(c, 0x10050); }
IMPORT(USER32, GetKeyboardLayoutNameW) { ret(c, putW(arg(c, 0), 9, u"00000409") == 8); }
IMPORT(USER32, EnumDisplayDevicesW)
{
	// one display adapter with one monitor
	uint32_t i = (uint32_t)arg(c, 1);
	if (i > 0) { ret(c, 0); return; }
	uint64_t d = arg(c, 2);
	putW(d + 4, 32, arg(c, 0) ? u"\\\\.\\DISPLAY1\\Monitor0" : u"\\\\.\\DISPLAY1");
	putW(d + 68, 128, arg(c, 0) ? u"Generic Monitor" : u"Adreno (TM) 740");
	guest::store<uint32_t>(d + 324, 0x5);   // attached to desktop, primary
	ret(c, 1);
}

