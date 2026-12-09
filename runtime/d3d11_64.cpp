// DXGI and D3D11 through DXVK (libdxvk_dxgi.so, libdxvk_d3d11.so). The entry points are imports; everything after
// that is COM calls on the DXVK objects themselves (hostcall64.cpp). The swap chain creation is translated so the
// game's window handle becomes the host window that DXVK's WSI draws into.
#include <dlfcn.h>

#include <mutex>

#include "hostcall64.h"
#include "imports64.h"
#include "rt64.h"
#include "wsi64.h"

using namespace rt;

namespace
{
void* dxgiLib = nullptr;
void* d3d11Lib = nullptr;

void loadDxvk()
{
	static std::once_flag once;
	std::call_once(once, [] {
		wsi::init();
		std::string dir = getenv("W3_DXVK_DIR") ? getenv("W3_DXVK_DIR") : ".";
		dxgiLib = dlopen((dir + "/libdxvk_dxgi.so").c_str(), RTLD_NOW | RTLD_GLOBAL);
		if (!dxgiLib) dxgiLib = dlopen("libdxvk_dxgi.so", RTLD_NOW | RTLD_GLOBAL);
		d3d11Lib = dlopen((dir + "/libdxvk_d3d11.so").c_str(), RTLD_NOW | RTLD_GLOBAL);
		if (!d3d11Lib) d3d11Lib = dlopen("libdxvk_d3d11.so", RTLD_NOW | RTLD_GLOBAL);
		log("DXVK: dxgi %s, d3d11 %s", dxgiLib ? "loaded" : dlerror(), d3d11Lib ? "loaded" : dlerror());
	});
}

// DXGI_SWAP_CHAIN_DESC.OutputWindow (+48) / CreateSwapChainForHwnd(hwnd): the guest HWND -> host window
void createSwapChain(CPU* c, uint64_t addr)
{
	uint64_t desc = arg(c, 2);
	std::vector<uint8_t> copy(desc ? 72 : 0);
	if (desc) { memcpy(copy.data(), ptr<void>(desc), 72); guest::store<uint64_t>((uint64_t)(uintptr_t)copy.data() + 48, (uint64_t)(uintptr_t)wsi::hostWindow(guest::load<uint64_t>(desc + 48))); }
	using F = int32_t (*)(uint64_t, uint64_t, uint64_t, uint64_t);
	int32_t hr = ((F)(uintptr_t)addr)(arg(c, 0), arg(c, 1), desc ? (uint64_t)(uintptr_t)copy.data() : 0, arg(c, 3));
	log("IDXGIFactory::CreateSwapChain -> %08x", (unsigned)hr);
	c->r[RAX] = (uint32_t)hr;
}
void createSwapChainForHwnd(CPU* c, uint64_t addr)
{
	using F = int32_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
	int32_t hr = ((F)(uintptr_t)addr)(arg(c, 0), arg(c, 1), (uint64_t)(uintptr_t)wsi::hostWindow(arg(c, 2)), arg(c, 3), arg(c, 4), arg(c, 5), arg(c, 6));
	log("IDXGIFactory2::CreateSwapChainForHwnd -> %08x", (unsigned)hr);
	c->r[RAX] = (uint32_t)hr;
}
void registerFactory(uint64_t f)
{
	if (!f) return;
	uint64_t vt = guest::load<uint64_t>(f);
	hostcall::addSpecial(guest::load<uint64_t>(vt + 8 * 10), createSwapChain);
	hostcall::addSpecial(guest::load<uint64_t>(vt + 8 * 15), createSwapChainForHwnd);
}
// ID3D11Device::CreateDeferredContext (27): deferred contexts are another class, with their own float methods
void createDeferredContext(CPU* c, uint64_t addr)
{
	using F = int32_t (*)(uint64_t, uint32_t, uint64_t);
	int32_t hr = ((F)(uintptr_t)addr)(arg(c, 0), (uint32_t)arg(c, 1), arg(c, 2));
	if (hr >= 0 && arg(c, 2)) hostcall::registerContext(guest::load<uint64_t>(arg(c, 2)));
	c->r[RAX] = (uint32_t)hr;
}
void registerDevice(uint64_t dev, uint64_t ctx)
{
	if (dev) hostcall::addSpecial(guest::load<uint64_t>(guest::load<uint64_t>(dev) + 8 * 27), createDeferredContext);
	hostcall::registerContext(ctx);
}

void createFactory(CPU* c, const char* name)
{
	loadDxvk();
	using F = int32_t (*)(uint64_t, uint64_t);
	F f = dxgiLib ? (F)dlsym(dxgiLib, name) : nullptr;
	if (!f) { log("%s: DXVK not available", name); if (arg(c, 1)) guest::store<uint64_t>(arg(c, 1), 0); ret(c, 0x887a0004u); return; }
	int32_t hr = f(arg(c, 0), arg(c, 1));
	if (hr >= 0) registerFactory(guest::load<uint64_t>(arg(c, 1)));
	log("%s -> %08x", name, (unsigned)hr);
	ret(c, (uint32_t)hr);
}
}

IMPORT(DXGI, CreateDXGIFactory) { createFactory(c, "CreateDXGIFactory"); }
IMPORT(DXGI, CreateDXGIFactory1) { createFactory(c, "CreateDXGIFactory1"); }

// D3D11CreateDevice(adapter, driverType, software, flags, featureLevels, nLevels, sdkVersion, ppDevice, pLevel, ppContext)
IMPORT(D3D11, D3D11CreateDevice)
{
	loadDxvk();
	using F = int32_t (*)(uint64_t, uint32_t, uint64_t, uint32_t, uint64_t, uint32_t, uint32_t, uint64_t, uint64_t, uint64_t);
	F f = d3d11Lib ? (F)dlsym(d3d11Lib, "D3D11CreateDevice") : nullptr;
	if (!f) { log("D3D11CreateDevice: DXVK not available"); ret(c, 0x887a0004u); return; }
	uint32_t flags = (uint32_t)arg(c, 3) & ~0x2u;   // no D3D11_CREATE_DEVICE_DEBUG
	int32_t hr = f(arg(c, 0), (uint32_t)arg(c, 1), arg(c, 2), flags, arg(c, 4), (uint32_t)arg(c, 5), (uint32_t)arg(c, 6), arg(c, 7), arg(c, 8), arg(c, 9));
	uint64_t dev = arg(c, 7) && hr >= 0 ? guest::load<uint64_t>(arg(c, 7)) : 0, ctx = arg(c, 9) && hr >= 0 ? guest::load<uint64_t>(arg(c, 9)) : 0;
	if (hr >= 0) registerDevice(dev, ctx);
	log("D3D11CreateDevice(driver %u, flags %x) -> %08x, feature level %x", (unsigned)arg(c, 1), flags, (unsigned)hr, arg(c, 8) ? guest::load<uint32_t>(arg(c, 8)) : 0);
	ret(c, (uint32_t)hr);
}
