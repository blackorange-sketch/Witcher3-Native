#include <cmath>
#include <ctime>
#include <cerrno>
// DXGI and D3D11 through DXVK (libdxvk_dxgi.so, libdxvk_d3d11.so). The entry points are imports; everything after
// that is COM calls on the DXVK objects themselves (hostcall64.cpp). The swap chain creation is translated so the
// game's window handle becomes the host window that DXVK's WSI draws into.
#include <dlfcn.h>

#include <mutex>

#ifdef W3_ADRENOTOOLS
#include <adrenotools/driver.h>
#endif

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
#ifdef W3_ADRENOTOOLS
		// a driver of our own (Turnip): the Qualcomm driver lacks shaderInt64, which DXVK requires
		if (!config.vkDriver.empty())
		{
			size_t k = config.vkDriver.find_last_of('/');
			std::string dir = config.vkDriver.substr(0, k + 1), name = config.vkDriver.substr(k + 1);
			void* vk = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM, nullptr, (config.nativeLibDir + "/").c_str(), dir.c_str(), name.c_str(), nullptr, nullptr);
			void* gipa = vk ? dlsym(vk, "vkGetInstanceProcAddr") : nullptr;
			log("Vulkan driver %s: %s", name.c_str(), gipa ? "loaded" : (vk ? "no vkGetInstanceProcAddr" : dlerror()));
			if (gipa) { char b[32]; snprintf(b, sizeof b, "%llx", (unsigned long long)(uintptr_t)gipa); setenv("DXVK_ANDROID_GIPA", b, 1); }
		}
		else log("Vulkan: the system driver");
#endif
		std::string dir = getenv("W3_DXVK_DIR") ? getenv("W3_DXVK_DIR") : ".";
		dxgiLib = dlopen((dir + "/libdxvk_dxgi.so").c_str(), RTLD_NOW | RTLD_GLOBAL);
		if (!dxgiLib) dxgiLib = dlopen("libdxvk_dxgi.so", RTLD_NOW | RTLD_GLOBAL);
		d3d11Lib = dlopen((dir + "/libdxvk_d3d11.so").c_str(), RTLD_NOW | RTLD_GLOBAL);
		if (!d3d11Lib) d3d11Lib = dlopen("libdxvk_d3d11.so", RTLD_NOW | RTLD_GLOBAL);
		log("DXVK: dxgi %s, d3d11 %s", dxgiLib ? "loaded" : dlerror(), d3d11Lib ? "loaded" : dlerror());
	});
}

static uint64_t nowNs() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }

// IDXGISwapChain::Present (vtable 8) counted: the loading screen of the Android app goes when frames come
void present(CPU* c, uint64_t addr)
{
	static thread_local bool raised = false;
	if (!raised) { raised = true; raisePriority("presenting"); }
	// the launcher's frame limit: even frame times (40 on a 120 Hz screen: every third refresh) instead of a rate
	// that wanders between refreshes and stutters
	if (config.fpsLimit > 0)
	{
		static uint64_t next = 0;
		uint64_t now = nowNs(), period = 1000000000ull / (uint64_t)config.fpsLimit;
		uint64_t refresh = refreshNs.load(std::memory_order_relaxed), vsync = lastVsyncNs.load(std::memory_order_relaxed);
		// a limit the screen's rate does not divide (40 while Android keeps 60 Hz) judders on every frame: the
		// nearest even rate below it instead (60 Hz: 30), noted once per change
		if (refresh)
		{
			uint64_t k = (period + refresh / 2) / refresh;
			if (k * refresh < period - refresh / 50) k++;
			if (k < 1) k = 1;
			period = k * refresh;
			static uint64_t told = 0;
			if (told != period) { told = period; log("frame limit: %.1f fps (every %llu refreshes of %.1f Hz)", 1e9 / period, (unsigned long long)k, 1e9 / refresh); }
		}
		// with the screen's vsync known and the limit dividing its rate (40 on 120 Hz): frames every N refreshes,
		// handed over half a refresh after a vsync, so a little lateness never moves one to another refresh
		bool locked = false;
		if (refresh && vsync)
		{
			double n = (double)period / (double)refresh;
			uint64_t ni = (uint64_t)(n + 0.5);
			if (ni >= 1 && std::fabs(n - (double)ni) < 0.02) { period = ni * refresh; locked = true; }
		}
		if (next <= now || next - now > period * 2) next = now + period;   // late (or the first frame): start over
		if (locked)
		{
			int64_t phase = (int64_t)((next - vsync) % refresh) - (int64_t)(refresh / 2);
			if (next > vsync) next -= phase;
			if (next <= now) next += refresh;
		}
		timespec ts{(time_t)(next / 1000000000ull), (long)(next % 1000000000ull)};
		while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {}
		next += period;
	}
	using F = int32_t (*)(uint64_t, uint64_t, uint64_t);
	c->r[RAX] = (uint32_t)((F)(uintptr_t)addr)(arg(c, 0), (uint32_t)arg(c, 1), (uint32_t)arg(c, 2));
	framesPresented.fetch_add(1, std::memory_order_relaxed);
	// frame times for the profiler: the longest, and how many took over 1.5x / 3x the target (or 25 ms)
	{
		static uint64_t last = 0;
		uint64_t t = nowNs();
		if (last)
		{
			uint64_t dt = t - last, target = config.fpsLimit > 0 ? 1000000000ull / (uint64_t)config.fpsLimit : 25000000ull;
			if (dt > frameMaxNs.load(std::memory_order_relaxed)) frameMaxNs.store(dt, std::memory_order_relaxed);
			if (dt > target * 3 / 2) framesLate.fetch_add(1, std::memory_order_relaxed);
			if (dt > target * 3) framesVeryLate.fetch_add(1, std::memory_order_relaxed);
			if (config.profile && dt > target * 5 / 2 && dt > 70000000ull) noteHitch(last, t);
		}
		last = t;
	}
}
void hookPresent(uint64_t swapChain)
{
	if (!swapChain) return;
	uint64_t vt = guest::load<uint64_t>(swapChain);
	hostcall::addSpecial(guest::load<uint64_t>(vt + 8 * 8), present);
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
	if (hr >= 0 && arg(c, 3)) hookPresent(guest::load<uint64_t>(arg(c, 3)));
	c->r[RAX] = (uint32_t)hr;
}
void createSwapChainForHwnd(CPU* c, uint64_t addr)
{
	using F = int32_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
	int32_t hr = ((F)(uintptr_t)addr)(arg(c, 0), arg(c, 1), (uint64_t)(uintptr_t)wsi::hostWindow(arg(c, 2)), arg(c, 3), arg(c, 4), arg(c, 5), arg(c, 6));
	log("IDXGIFactory2::CreateSwapChainForHwnd -> %08x", (unsigned)hr);
	if (hr >= 0 && arg(c, 6)) hookPresent(guest::load<uint64_t>(arg(c, 6)));
	c->r[RAX] = (uint32_t)hr;
}
// DXVK native's WCHAR is wchar_t (4 bytes); the game's is 2 bytes. Structures with WCHAR arrays are fetched into a
// host buffer and converted: DXGI_ADAPTER_DESC(1/2) (Description[128]) and DXGI_OUTPUT_DESC (DeviceName[32]).
void wcharsToGuest(uint8_t* dst, const uint8_t* src, size_t n)
{
	for (size_t i = 0; i < n; i++) { uint32_t ch; memcpy(&ch, src + 4 * i, 4); uint16_t w = ch > 0xffff ? '?' : (uint16_t)ch; memcpy(dst + 2 * i, &w, 2); }
}
template <int Extra> void adapterDesc(CPU* c, uint64_t addr)
{
	// host: 512 bytes of name, then the same fields as Windows after its 256 bytes
	uint8_t host[512 + 64] = {};
	using F = int32_t (*)(uint64_t, void*);
	int32_t hr = ((F)(uintptr_t)addr)(arg(c, 0), host);
	if (hr >= 0 && arg(c, 1))
	{
		uint8_t* g = ptr<uint8_t>(arg(c, 1));
		wcharsToGuest(g, host, 128);
		memcpy(g + 256, host + 512, 16 + 24 + 8 + Extra);   // ids, memory sizes, LUID (+ flags...)
		log("IDXGIAdapter::GetDesc: %s, %llu MB video memory", narrowN((const char16_t*)g, 64).c_str(), (unsigned long long)(guest::load<uint64_t>(arg(c, 1) + 272) >> 20));
	}
	c->r[RAX] = (uint32_t)hr;
}
void outputDesc(CPU* c, uint64_t addr)
{
	uint8_t host[128 + 64] = {};
	using F = int32_t (*)(uint64_t, void*);
	int32_t hr = ((F)(uintptr_t)addr)(arg(c, 0), host);
	if (hr >= 0 && arg(c, 1))
	{
		uint8_t* g = ptr<uint8_t>(arg(c, 1));
		wcharsToGuest(g, host, 32);
		memcpy(g + 64, host + 128, 32);   // RECT, AttachedToDesktop, Rotation, HMONITOR
	}
	c->r[RAX] = (uint32_t)hr;
}
void registerFactory(uint64_t f)
{
	if (!f) return;
	uint64_t vt = guest::load<uint64_t>(f);
	hostcall::addSpecial(guest::load<uint64_t>(vt + 8 * 10), createSwapChain);
	hostcall::addSpecial(guest::load<uint64_t>(vt + 8 * 15), createSwapChainForHwnd);
	// an adapter and an output of this factory, for their GetDesc methods
	static bool once = false;
	if (once) return;
	using Enum = int32_t (*)(uint64_t, uint32_t, uint64_t*);
	using Release = uint32_t (*)(uint64_t);
	uint64_t adapter = 0;
	if (((Enum)(uintptr_t)guest::load<uint64_t>(vt + 8 * 7))(f, 0, &adapter) < 0 || !adapter) return;
	once = true;
	uint64_t avt = guest::load<uint64_t>(adapter);
	hostcall::addSpecial(guest::load<uint64_t>(avt + 8 * 8), adapterDesc<0>);
	hostcall::addSpecial(guest::load<uint64_t>(avt + 8 * 10), adapterDesc<4>);
	hostcall::addSpecial(guest::load<uint64_t>(avt + 8 * 11), adapterDesc<12>);
	uint64_t output = 0;
	if (((Enum)(uintptr_t)guest::load<uint64_t>(avt + 8 * 7))(adapter, 0, &output) >= 0 && output)
	{
		hostcall::addSpecial(guest::load<uint64_t>(guest::load<uint64_t>(output) + 8 * 7), outputDesc);
		((Release)(uintptr_t)guest::load<uint64_t>(guest::load<uint64_t>(output) + 8 * 2))(output);
	}
	((Release)(uintptr_t)guest::load<uint64_t>(avt + 8 * 2))(adapter);
}
// method names for the profiler (vtable order of ID3D11DeviceContext and ID3D11Device)
static const char* const ctxNames[] = {"QueryInterface", "AddRef", "Release", "GetDevice", "GetPrivateData", "SetPrivateData", "SetPrivateDataInterface", "VSSetConstantBuffers", "PSSetShaderResources", "PSSetShader", "PSSetSamplers", "VSSetShader", "DrawIndexed", "Draw", "Map", "Unmap", "PSSetConstantBuffers", "IASetInputLayout", "IASetVertexBuffers", "IASetIndexBuffer", "DrawIndexedInstanced", "DrawInstanced", "GSSetConstantBuffers", "GSSetShader", "IASetPrimitiveTopology", "VSSetShaderResources", "VSSetSamplers", "Begin", "End", "GetData", "SetPredication", "GSSetShaderResources", "GSSetSamplers", "OMSetRenderTargets", "OMSetRenderTargetsAndUnorderedAccessViews", "OMSetBlendState", "OMSetDepthStencilState", "SOSetTargets", "DrawAuto", "DrawIndexedInstancedIndirect", "DrawInstancedIndirect", "Dispatch", "DispatchIndirect", "RSSetState", "RSSetViewports", "RSSetScissorRects", "CopySubresourceRegion", "CopyResource", "UpdateSubresource", "CopyStructureCount", "ClearRenderTargetView", "ClearUnorderedAccessViewUint", "ClearUnorderedAccessViewFloat", "ClearDepthStencilView", "GenerateMips", "SetResourceMinLOD", "GetResourceMinLOD", "ResolveSubresource", "ExecuteCommandList", "HSSetShaderResources", "HSSetShader", "HSSetSamplers", "HSSetConstantBuffers", "DSSetShaderResources", "DSSetShader", "DSSetSamplers", "DSSetConstantBuffers", "CSSetShaderResources", "CSSetUnorderedAccessViews", "CSSetShader", "CSSetSamplers", "CSSetConstantBuffers", "VSGetConstantBuffers", "PSGetShaderResources", "PSGetShader", "PSGetSamplers", "VSGetShader", "PSGetConstantBuffers", "IAGetInputLayout", "IAGetVertexBuffers", "IAGetIndexBuffer", "GSGetConstantBuffers", "GSGetShader", "IAGetPrimitiveTopology", "VSGetShaderResources", "VSGetSamplers", "GetPredication", "GSGetShaderResources", "GSGetSamplers", "OMGetRenderTargets", "OMGetRenderTargetsAndUnorderedAccessViews", "OMGetBlendState", "OMGetDepthStencilState", "SOGetTargets", "RSGetState", "RSGetViewports", "RSGetScissorRects", "HSGetShaderResources", "HSGetShader", "HSGetSamplers", "HSGetConstantBuffers", "DSGetShaderResources", "DSGetShader", "DSGetSamplers", "DSGetConstantBuffers", "CSGetShaderResources", "CSGetUnorderedAccessViews", "CSGetShader", "CSGetSamplers", "CSGetConstantBuffers", "ClearState", "Flush", "GetType", "GetContextFlags", "FinishCommandList"};
static const char* const devNames[] = {"QueryInterface", "AddRef", "Release", "CreateBuffer", "CreateTexture1D", "CreateTexture2D", "CreateTexture3D", "CreateShaderResourceView", "CreateUnorderedAccessView", "CreateRenderTargetView", "CreateDepthStencilView", "CreateInputLayout", "CreateVertexShader", "CreateGeometryShader", "CreateGeometryShaderWithStreamOutput", "CreatePixelShader", "CreateHullShader", "CreateDomainShader", "CreateComputeShader", "CreateClassLinkage", "CreateBlendState", "CreateDepthStencilState", "CreateRasterizerState", "CreateSamplerState", "CreateQuery", "CreatePredicate", "CreateCounter", "CreateDeferredContext", "OpenSharedResource", "CheckFormatSupport", "CheckMultisampleQualityLevels", "CheckCounterInfo", "CheckCounter", "CheckFeatureSupport", "GetPrivateData", "SetPrivateData", "SetPrivateDataInterface", "GetFeatureLevel", "GetCreationFlags", "GetDeviceRemovedReason", "GetImmediateContext", "SetExceptionMode", "GetExceptionMode"};

// ID3D11Device::CreateDeferredContext (27): deferred contexts are another class, with their own float methods
void createDeferredContext(CPU* c, uint64_t addr)
{
	using F = int32_t (*)(uint64_t, uint32_t, uint64_t);
	int32_t hr = ((F)(uintptr_t)addr)(arg(c, 0), (uint32_t)arg(c, 1), arg(c, 2));
	if (hr >= 0 && arg(c, 2)) { hostcall::registerContext(guest::load<uint64_t>(arg(c, 2))); nameVtable(guest::load<uint64_t>(arg(c, 2)), "dctx.", ctxNames, 115); }
	c->r[RAX] = (uint32_t)hr;
}
void registerDevice(uint64_t dev, uint64_t ctx)
{
	if (dev) hostcall::addSpecial(guest::load<uint64_t>(guest::load<uint64_t>(dev) + 8 * 27), createDeferredContext);
	hostcall::registerContext(ctx);
	if (dev) nameVtable(dev, "dev.", devNames, 43);
	if (ctx) nameVtable(ctx, "ctx.", ctxNames, 115);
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
	{
		std::string lv;
		for (uint32_t i = 0; i < (uint32_t)arg(c, 5) && arg(c, 4); i++) { char b[16]; snprintf(b, sizeof b, " %x", guest::load<uint32_t>(arg(c, 4) + 4 * i)); lv += b; }
		log("D3D11CreateDevice(adapter %llx, driver %u, flags %x, levels%s, sdk %u, ppDevice %llx, ppContext %llx)", (unsigned long long)arg(c, 0), (unsigned)arg(c, 1),
			(unsigned)arg(c, 3), lv.c_str(), (unsigned)arg(c, 6), (unsigned long long)arg(c, 7), (unsigned long long)arg(c, 9));
	}
	int32_t hr = f(arg(c, 0), (uint32_t)arg(c, 1), arg(c, 2), flags, arg(c, 4), (uint32_t)arg(c, 5), (uint32_t)arg(c, 6), arg(c, 7), arg(c, 8), arg(c, 9));
	uint64_t dev = arg(c, 7) && hr >= 0 ? guest::load<uint64_t>(arg(c, 7)) : 0, ctx = arg(c, 9) && hr >= 0 ? guest::load<uint64_t>(arg(c, 9)) : 0;
	if (hr >= 0) registerDevice(dev, ctx);
	log("D3D11CreateDevice(driver %u, flags %x) -> %08x, feature level %x", (unsigned)arg(c, 1), flags, (unsigned)hr, arg(c, 8) ? guest::load<uint32_t>(arg(c, 8)) : 0);
	ret(c, (uint32_t)hr);
}
