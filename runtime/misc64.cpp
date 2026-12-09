// The smaller system DLLs: ADVAPI32, SHELL32, OLE32, WINMM, VCOMP110 (OpenMP), XINPUT, DINPUT8, WS2_32, USER32/GDI32
// basics. Graphics (d3d11/dxgi) come later through DXVK.
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>

#include "imports64.h"
#include "rt64.h"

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
IMPORT_AS(XINPUT1_3, XInputGetState, "#2") { ret(c, 1167); }   // XInputGetState: ERROR_DEVICE_NOT_CONNECTED
IMPORT_AS(XINPUT1_3, XInputSetState, "#3") { ret(c, 1167); }   // XInputSetState

// ---- DINPUT8
IMPORT(DINPUT8, DirectInput8Create) { if (arg(c, 3)) guest::store<uint64_t>(arg(c, 3), 0); ret(c, 0x80004005u); }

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

// ---- USER32 / GDI32 basics (windowing comes with the Android surface)
IMPORT(USER32, GetSystemMetrics)
{
	int i = (int)arg(c, 0);
	ret(c, i == 0 ? 1920 : i == 1 ? 1080 : i == 80 ? 1 : i == 16 ? 1920 : i == 17 ? 1080 : 0);   // SM_CXSCREEN, SM_CYSCREEN, SM_CMONITORS, full screen sizes
}
IMPORT(USER32, MessageBoxW)
{
	log("MessageBox [%s]: %s", arg(c, 2) ? narrow(wstr(arg(c, 2))).c_str() : "", arg(c, 1) ? narrow(wstr(arg(c, 1))).c_str() : "");
	ret(c, 1);
}
IMPORT(USER32, DisableProcessWindowsGhosting) {}
IMPORT(USER32, ShowCursor) { ret(c, 0); }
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

