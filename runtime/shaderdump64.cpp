// What a frame is made of: a small stand-in for RenderDoc, which needs a PC.
//
// The D3D11 methods below get handlers (hostcall64.cpp) that note the shaders, the input layout, the targets and the
// viewport of each context, call DXVK as usual, and while a frame is captured add up the draws of every combination.
// The frame and the shaders behind its costly parts go to w3shaders.log as text (DXBC in base64).
#include "shaderdump64.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

#include "rt64.h"

namespace shaderdump
{
namespace
{
using rt::arg;
enum Stage { VS, HS, DS, GS, PS, CS, kStages };
const char* const stageNames[] = {"vs", "hs", "ds", "gs", "ps", "cs"};

struct Code { int stage; std::string bytes; };
std::shared_mutex mu;
std::map<uint64_t, uint64_t> objects;       // ID3D11*Shader or input layout -> hash
std::map<uint64_t, Code> codes;             // hash -> bytecode
std::map<uint64_t, std::string> layouts;    // hash -> elements
size_t held = 0;
constexpr size_t kHold = 256u << 20, kWrite = 5u << 20;

struct Ctx { uint64_t ptr = 0; uint64_t sh[kStages] = {}; uint64_t layout = 0; uint32_t topology = 0; uint32_t rtv[8] = {}; uint32_t nRtv = 0; bool depth = false; float vp[4] = {}; uint32_t stride[8] = {}; };
std::map<uint64_t, Ctx> contexts;

struct Key
{
	uint64_t sh[kStages]; uint64_t layout; uint32_t topology; uint32_t rtv[8]; uint32_t nRtv, depth; int32_t vp[4]; int32_t section, kind; uint32_t stride[8];
	bool operator<(const Key& o) const { return memcmp(this, &o, sizeof *this) < 0; }
};
struct Sum { uint32_t order = 0, calls = 0; uint64_t count = 0, instances = 0; uint32_t g[3] = {}; };
std::mutex frameMu;
std::map<Key, Sum> frame;
std::atomic<int> state{0};                  // 0 idle, 1 wanted, 2 being written down
thread_local int sectionNow = 0, sectionLeft = 0;

uint64_t fnv(const void* p, size_t n)
{
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t*)p)[i]) * 1099511628211ull;
	return h;
}
uint64_t callThrough(CPU* c, uint64_t addr)
{
	uint64_t a[12];
	for (int i = 0; i < 12; i++) a[i] = arg(c, i);
	using F = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
	return c->r[RAX] = ((F)(uintptr_t)addr)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
}
uint64_t method(uint64_t obj, int i) { return guest::load<uint64_t>(guest::load<uint64_t>(obj) + 8 * i); }

Ctx& of(CPU* c)
{
	uint64_t p = arg(c, 0);
	static thread_local Ctx* last = nullptr;
	if (last && last->ptr == p) return *last;
	std::unique_lock<std::shared_mutex> l(mu);
	Ctx& x = contexts[p];
	x.ptr = p;
	last = &x;
	return x;
}

// Create*Shader(this, bytecode, length, linkage, out)
template <int S> void createShader(CPU* c, uint64_t addr)
{
	uint64_t code = arg(c, 1), n = arg(c, 2), out = arg(c, 4);
	int32_t hr = (int32_t)callThrough(c, addr);
	if (hr < 0 || !out || !code || n > (4u << 20)) return;
	uint64_t obj = guest::load<uint64_t>(out), h = fnv(guest::host(code), n);
	std::unique_lock<std::shared_mutex> l(mu);
	objects[obj] = h;
	if (held < kHold && !codes.count(h)) { codes[h] = {S, std::string((const char*)guest::host(code), n)}; held += n; }
}
// CreateInputLayout(this, elements, count, bytecode, length, out)
void createLayout(CPU* c, uint64_t addr)
{
	uint64_t el = arg(c, 1), out = arg(c, 5);
	uint32_t n = (uint32_t)arg(c, 2);
	int32_t hr = (int32_t)callThrough(c, addr);
	if (hr < 0 || !out || !el) return;
	std::string s;
	for (uint32_t i = 0; i < n && i < 32; i++)
	{
		uint64_t e = el + 32ull * i;   // name, index, format, slot, offset, class, step
		char b[160];
		snprintf(b, sizeof b, " %.40s%u:fmt%u,slot%u,off%d,%s%u", (const char*)guest::host(guest::load<uint64_t>(e)), guest::load<uint32_t>(e + 8), guest::load<uint32_t>(e + 12),
			guest::load<uint32_t>(e + 16), (int)guest::load<uint32_t>(e + 20), guest::load<uint32_t>(e + 24) ? "inst" : "vert", guest::load<uint32_t>(e + 28));
		s += b;
	}
	uint64_t h = fnv(s.data(), s.size()), obj = guest::load<uint64_t>(out);
	std::unique_lock<std::shared_mutex> l(mu);
	objects[obj] = h;
	layouts[h] = s;
}
template <int S> void setShader(CPU* c, uint64_t addr) { of(c).sh[S] = arg(c, 1); callThrough(c, addr); }
void setLayout(CPU* c, uint64_t addr) { of(c).layout = arg(c, 1); callThrough(c, addr); }
void setTopology(CPU* c, uint64_t addr) { of(c).topology = (uint32_t)arg(c, 1); callThrough(c, addr); }
// IASetVertexBuffers(this, first, count, buffers, strides, offsets)
void setVertexBuffers(CPU* c, uint64_t addr)
{
	Ctx& x = of(c);
	uint32_t first = (uint32_t)arg(c, 1), n = (uint32_t)arg(c, 2);
	uint64_t st = arg(c, 4);
	for (uint32_t i = 0; st && i < n && first + i < 8; i++) x.stride[first + i] = guest::load<uint32_t>(st + 4 * i);
	callThrough(c, addr);
}
void setTargets(CPU* c, uint64_t addr)
{
	Ctx& x = of(c);
	uint32_t n = (uint32_t)arg(c, 1);
	if (n != 0xffffffffu)   // (KEEP_RENDER_TARGETS of the call with UAVs)
	{
		x.nRtv = n > 8 ? 8 : n;
		x.depth = arg(c, 3) != 0;
		for (uint32_t i = 0; i < 8; i++)
		{
			uint64_t v = i < x.nRtv && arg(c, 2) ? guest::load<uint64_t>(arg(c, 2) + 8 * i) : 0;
			x.rtv[i] = 0;
			if (!v || state.load(std::memory_order_relaxed) != 2) continue;
			uint32_t desc[8] = {};
			((void (*)(uint64_t, void*))(uintptr_t)method(v, 8))(v, desc);   // ID3D11RenderTargetView::GetDesc
			x.rtv[i] = desc[0];
		}
	}
	callThrough(c, addr);
}
void setViewports(CPU* c, uint64_t addr)
{
	if (arg(c, 1) && arg(c, 2)) memcpy(of(c).vp, guest::host(arg(c, 2)), 16);
	callThrough(c, addr);
}
void forget(Ctx& x) { uint64_t p = x.ptr; x = Ctx{}; x.ptr = p; }
void clearState(CPU* c, uint64_t addr) { forget(of(c)); callThrough(c, addr); }
void finishList(CPU* c, uint64_t addr) { if (!(uint32_t)arg(c, 1)) forget(of(c)); callThrough(c, addr); }
void executeList(CPU* c, uint64_t addr) { if (!(uint32_t)arg(c, 2)) forget(of(c)); callThrough(c, addr); }

uint64_t hashOf(uint64_t obj)
{
	if (!obj) return 0;
	auto it = objects.find(obj);
	return it == objects.end() ? 1 : it->second;
}
void note(const Ctx& x, int kind, uint64_t count, uint64_t instances, const uint32_t* g)
{
	int sec = sectionNow;
	if (sectionLeft > 0 && --sectionLeft == 0) sectionNow = 0;
	if (state.load(std::memory_order_acquire) != 2) return;
	Key k;
	memset(&k, 0, sizeof k);
	{
		std::shared_lock<std::shared_mutex> l(mu);
		if (kind == 'c') k.sh[CS] = hashOf(x.sh[CS]);
		else
		{
			for (int i = 0; i < CS; i++) k.sh[i] = hashOf(x.sh[i]);
			k.layout = hashOf(x.layout);
		}
	}
	if (kind != 'c')
	{
		k.topology = x.topology;
		memcpy(k.rtv, x.rtv, sizeof k.rtv);
		memcpy(k.stride, x.stride, sizeof k.stride);
		k.nRtv = x.nRtv; k.depth = x.depth;
		for (int i = 0; i < 4; i++) k.vp[i] = (int32_t)x.vp[i];
	}
	k.section = sec; k.kind = kind;
	std::lock_guard<std::mutex> l(frameMu);
	Sum& s = frame[k];
	if (!s.calls) s.order = (uint32_t)frame.size();
	s.calls++; s.count += count; s.instances += instances;
	if (g) memcpy(s.g, g, sizeof s.g);
}
// kind: d Draw, i DrawIndexed, D/I instanced, x indirect; the counts' places in the arguments
template <int K> void draw(CPU* c, uint64_t addr)
{
	Ctx& x = of(c);
	if (x.sh[HS] && rt::gpuStageSkips(9)) return;   // the stage test: no tessellated draws
	uint64_t n = K == 'x' ? 0 : (uint32_t)arg(c, 1), inst = K == 'D' || K == 'I' ? (uint32_t)arg(c, 2) : 1;
	note(x, K, n * inst, inst, nullptr);
	callThrough(c, addr);
}
template <int Indirect> void dispatch(CPU* c, uint64_t addr)
{
	uint32_t g[3] = {(uint32_t)arg(c, 1), (uint32_t)arg(c, 2), (uint32_t)arg(c, 3)};
	if (Indirect) g[0] = g[1] = g[2] = 0;
	note(of(c), 'c', (uint64_t)g[0] * g[1] * g[2], 1, g);
	callThrough(c, addr);
}

std::string base64(const std::string& s)
{
	static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string o;
	o.reserve(s.size() * 4 / 3 + 8);
	for (size_t i = 0; i < s.size(); i += 3)
	{
		uint32_t v = (uint8_t)s[i] << 16 | (i + 1 < s.size() ? (uint8_t)s[i + 1] << 8 : 0) | (i + 2 < s.size() ? (uint8_t)s[i + 2] : 0);
		o += t[v >> 18]; o += t[v >> 12 & 63];
		o += i + 1 < s.size() ? t[v >> 6 & 63] : '=';
		o += i + 2 < s.size() ? t[v & 63] : '=';
	}
	return o;
}

void writeOut()
{
	std::vector<std::pair<Key, Sum>> rows;
	{
		std::lock_guard<std::mutex> l(frameMu);
		rows.assign(frame.begin(), frame.end());
		frame.clear();
	}
	std::sort(rows.begin(), rows.end(), [](auto& a, auto& b) { return a.second.order < b.second.order; });
	std::string path = rt::config.dataRoot + "/w3shaders.log";
	FILE* f = fopen(path.c_str(), "w");
	if (!f) { rt::log("shader dump: %s can not be written", path.c_str()); return; }
	fprintf(f, "witcher3-native frame, %zu kinds of draws\n", rows.size());
	std::map<uint64_t, double> want;   // shader -> how much it matters
	std::set<uint64_t> usedLayouts;
	uint32_t calls = 0;
	for (auto& [k, s] : rows)
	{
		calls += s.calls;
		fprintf(f, "%4u %c x%-4u n=%llu", s.order, k.kind, s.calls, (unsigned long long)s.count);
		if (s.instances > s.calls) fprintf(f, " inst=%llu", (unsigned long long)s.instances);
		if (k.kind == 'c') fprintf(f, " groups=%ux%ux%u", s.g[0], s.g[1], s.g[2]);
		else
		{
			fprintf(f, " topo=%u vp=%dx%d+%d+%d rt=", k.topology, k.vp[2], k.vp[3], k.vp[0], k.vp[1]);
			for (uint32_t i = 0; i < k.nRtv; i++) fprintf(f, "%s%u", i ? "," : "", k.rtv[i]);
			fprintf(f, "%s", k.depth ? "+z" : "");
		}
		if (k.section) fprintf(f, " LIGHT%d", k.section);
		for (int i = 0; i < kStages; i++) if (k.sh[i]) fprintf(f, " %s=%016llx", stageNames[i], (unsigned long long)k.sh[i]);
		bool tess = k.sh[HS] != 0;
		if (tess)
		{
			fprintf(f, " layout=%016llx strides=", (unsigned long long)k.layout);
			for (int i = 0; i < 8; i++) fprintf(f, "%s%u", i ? "," : "", k.stride[i]);
			usedLayouts.insert(k.layout);
		}
		fprintf(f, "\n");
		bool full = k.kind == 'd' && s.count <= 6ull * s.calls;
		double area = (double)k.vp[2] * k.vp[3] * s.calls;
		double w = k.section ? 4e12 : tess ? 3e12 : k.kind == 'c' ? 2e12 + (double)s.count : full ? 1e12 + area : (double)s.count;
		for (int i = 0; i < kStages; i++)
		{
			if (!k.sh[i]) continue;
			if (!k.section && !tess && (i == VS || i == GS) && full) continue;
			double& v = want[k.sh[i]];
			v = std::max(v, i == VS && !tess ? w * 0.5 : w);
		}
	}
	std::vector<std::pair<double, uint64_t>> order;
	for (auto& [h, w] : want) order.push_back({w, h});
	std::sort(order.rbegin(), order.rend());
	size_t bytes = 0, n = 0;
	{
		std::shared_lock<std::shared_mutex> l(mu);
		for (uint64_t h : usedLayouts) if (layouts.count(h)) fprintf(f, "layout %016llx%s\n", (unsigned long long)h, layouts[h].c_str());
		for (auto& [w, h] : order)
		{
			auto it = codes.find(h);
			if (it == codes.end() || bytes + it->second.bytes.size() > kWrite) continue;
			bytes += it->second.bytes.size();
			n++;
			fprintf(f, "shader %016llx %s %zu\n%s\n", (unsigned long long)h, stageNames[it->second.stage], it->second.bytes.size(), base64(it->second.bytes).c_str());
		}
	}
	fprintf(f, "end\n");
	fclose(f);
	rt::log("shader dump: a frame of %u draws and dispatches in %zu kinds, %zu of its %zu shaders (%zu KB) are in w3shaders.log", calls, rows.size(), n, want.size(), bytes >> 10);
}
}

hostcall::Handler deviceMethod(const char* n)
{
	if (!rt::config.stageTest) return nullptr;
	struct { const char* name; hostcall::Handler h; } t[] = {{"CreateVertexShader", createShader<VS>}, {"CreateHullShader", createShader<HS>}, {"CreateDomainShader", createShader<DS>},
		{"CreateGeometryShader", createShader<GS>}, {"CreatePixelShader", createShader<PS>}, {"CreateComputeShader", createShader<CS>}, {"CreateInputLayout", createLayout}};
	for (auto& e : t) if (!strcmp(e.name, n)) return e.h;
	return nullptr;
}
hostcall::Handler contextMethod(const char* n)
{
	if (!rt::config.stageTest) return nullptr;
	struct { const char* name; hostcall::Handler h; } t[] = {{"VSSetShader", setShader<VS>}, {"HSSetShader", setShader<HS>}, {"DSSetShader", setShader<DS>}, {"GSSetShader", setShader<GS>},
		{"PSSetShader", setShader<PS>}, {"CSSetShader", setShader<CS>}, {"IASetInputLayout", setLayout}, {"IASetPrimitiveTopology", setTopology}, {"IASetVertexBuffers", setVertexBuffers},
		{"OMSetRenderTargets", setTargets}, {"RSSetViewports", setViewports}, {"ClearState", clearState}, {"FinishCommandList", finishList}, {"ExecuteCommandList", executeList},
		{"Draw", draw<'d'>}, {"DrawIndexed", draw<'i'>}, {"DrawInstanced", draw<'D'>}, {"DrawIndexedInstanced", draw<'I'>}, {"DrawInstancedIndirect", draw<'x'>},
		{"DrawIndexedInstancedIndirect", draw<'x'>}, {"Dispatch", dispatch<0>}, {"DispatchIndirect", dispatch<1>}};
	for (auto& e : t) if (!strcmp(e.name, n)) return e.h;
	return nullptr;
}
void section(int id) { sectionNow = id; sectionLeft = id == 7 ? 64 : 1; }
void capture() { int s = 0; state.compare_exchange_strong(s, 1); }
void frameStart()
{
	sectionNow = sectionLeft = 0;
	int s = state.load(std::memory_order_relaxed);
	if (s == 1) state.store(2, std::memory_order_release);
	else if (s == 2) { state.store(0, std::memory_order_release); std::thread(writeOut).detach(); }
}
}
