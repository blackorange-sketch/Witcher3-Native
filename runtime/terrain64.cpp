// See terrain64.h. DXVK's objects are called through their vtables, as everywhere here; the indices are those of
// d3d11.h (tests/terrain_test.cpp runs all of this against a real DXVK).
#include "terrain64.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "dxbcfix64.h"
#include "rt64.h"

namespace rt { bool gpuStageSkips(int id); }   // gpustage64.cpp

namespace terrain
{
namespace
{
using rt::arg;
// the game's shaders this is for (hashes of their bytes)
constexpr uint64_t kHullSolid = 0xce0a772361ddff2full, kHullHoles = 0xa9b2fcff5dc4049eull, kDomain = 0xa3b175d8413a35d9ull;

template <class R = void, class... A> R call(uint64_t obj, int method, A... a)
{
	return ((R (*)(uint64_t, A...))(uintptr_t)guest::load<uint64_t>(guest::load<uint64_t>(obj) + 8 * method))(obj, a...);
}
void release(uint64_t o) { if (o) call<uint32_t>(o, 2); }

struct { uint64_t addr; hostcall::Handler h; } nexts[16];
std::atomic<int> nNexts{0};
void next(CPU* c, uint64_t addr)
{
	for (int i = 0, n = nNexts.load(std::memory_order_acquire); i < n; i++) if (nexts[i].addr == addr) return nexts[i].h(c, addr);
	uint64_t a[12];
	for (int i = 0; i < 12; i++) a[i] = arg(c, i);
	using F = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
	c->r[RAX] = ((F)(uintptr_t)addr)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
}

std::mutex mu;
std::map<uint64_t, int> hulls;       // ID3D11HullShader -> 0 patches without holes, 1 with
std::map<uint64_t, bool> domains;    // ID3D11DomainShader
uint64_t vertexShader[2] = {}, layout = 0;
std::atomic<bool> ready{false};      // all of it exists: draws are looked at
bool given = false;                  // something is not as expected: the game's own way from now on

struct Mesh { uint64_t source, at; uint64_t vb, ib; };   // the game's vertex buffer (held) and place -> ours
std::vector<Mesh> meshes;

struct BufferDesc { uint32_t bytes, usage, bind, cpu, misc, stride; };
struct Init { const void* p; uint32_t row, slice; };
uint64_t createBuffer(uint64_t dev, BufferDesc d, const void* data)
{
	Init in{data, 0, 0};
	uint64_t b = 0;
	return call<int32_t>(dev, 3, &d, data ? &in : (Init*)nullptr, &b) < 0 ? 0 : b;
}
void giveUp(const char* why) { given = true; ready = false; rt::log("ground: %s: drawn the game's way", why); }

// CreatePixelShader(this, bytecode, length, linkage, out)
void createPixel(CPU* c, uint64_t addr)
{
	uint64_t code = arg(c, 1), n = arg(c, 2);
	std::string fixed;
	const char* what = nullptr;
	if (code && n > 8000 && n < (1u << 20))
	{
		std::string bytes((const char*)guest::host(code), n);
		if (dxbcfix::mergeTerrainCells(bytes, fixed)) what = "ground: equal materials are read once";
		else if (dxbcfix::earlyShadowFilter(bytes, fixed)) what = "sun shadow mask: wholly lit and wholly dark pixels take fewer samples";
	}
	if (what)
	{
		c->r[RDX] = (uint64_t)(uintptr_t)fixed.data();
		c->r[R8] = fixed.size();
		next(c, addr);
		if ((int32_t)c->r[RAX] >= 0) { rt::log("%s (a pixel shader of %u bytes)", what, (unsigned)n); return; }
		rt::log("a changed pixel shader was refused (%08x)", (unsigned)c->r[RAX]);
		c->r[RDX] = code;
		c->r[R8] = n;
	}
	next(c, addr);
}
void createHull(CPU* c, uint64_t addr)
{
	uint64_t code = arg(c, 1), n = arg(c, 2), out = arg(c, 4);
	next(c, addr);
	if ((int32_t)c->r[RAX] < 0 || !out || !code) return;
	uint64_t h = dxbcfix::hash(guest::host(code), n);
	std::lock_guard<std::mutex> l(mu);
	if (h == kHullSolid || h == kHullHoles) hulls[guest::load<uint64_t>(out)] = h == kHullHoles;
	else hulls.erase(guest::load<uint64_t>(out));   // (an old one's address again)
}
void createDomain(CPU* c, uint64_t addr)
{
	uint64_t dev = arg(c, 0), code = arg(c, 1), n = arg(c, 2), out = arg(c, 4);
	next(c, addr);
	uint64_t rax = c->r[RAX];
	if ((int32_t)rax < 0 || !out || !code) return;
	std::lock_guard<std::mutex> l(mu);
	if (dxbcfix::hash(guest::host(code), n) != kDomain) { domains.erase(guest::load<uint64_t>(out)); return; }
	domains[guest::load<uint64_t>(out)] = true;
	if (ready || given) return;
	std::string bytes((const char*)guest::host(code), n), vs;
	for (int i = 0; i < 2; i++)
		if (!dxbcfix::terrainVertexShader(bytes, i == 1, vs) || call<int32_t>(dev, 12, vs.data(), vs.size(), (uint64_t)0, &vertexShader[i]) < 0) return giveUp("no vertex shader");
	struct Element { const char* name; uint32_t index, format, slot, offset, perInstance, step; };
	// R32G32_FLOAT 16, R32_FLOAT 41, R32G32B32_FLOAT 6
	const Element e[] = {{"POSITION", 0, 16, 0, 0, 0, 0}, {"TESS_PATCH_SIZE", 0, 41, 1, 0, 1, 1}, {"TESS_PATCH_BIAS", 0, 6, 1, 4, 1, 1}, {"TESS_DOMAIN", 0, 16, 0, 8, 0, 0}};
	if (call<int32_t>(dev, 11, e, 4u, vs.data(), vs.size(), &layout) < 0) return giveUp("no input layout");
	ready = true;
}

// Our mesh for the 4 patch corners in the game's vertex buffer. The corners are read back once.
const Mesh* meshFor(uint64_t ctx, uint64_t source, uint64_t at)
{
	for (const Mesh& m : meshes) if (m.source == source && m.at == at) return &m;
	if (meshes.size() >= 8) { giveUp("too many vertex buffers"); return nullptr; }
	BufferDesc d{};
	call(source, 10, &d);
	if (call<uint32_t>(ctx, 112) != 0) { giveUp("a deferred context"); return nullptr; }
	if (d.usage == 2 || at + 32 > d.bytes) { giveUp("an unexpected vertex buffer"); return nullptr; }   // 2: DYNAMIC
	uint64_t dev = 0;
	call(ctx, 3, &dev);
	float corners[8] = {};
	bool ok = false;
	if (uint64_t staging = createBuffer(dev, {32, 3, 0, 0x20000, 0, 0}, nullptr))
	{
		uint32_t box[6] = {(uint32_t)at, 0, 0, (uint32_t)at + 32, 1, 1};
		call(ctx, 46, staging, 0u, 0u, 0u, 0u, source, 0u, box);
		struct { const void* p; uint32_t row, depth; } m{};
		if (call<int32_t>(ctx, 14, staging, 0u, 1u, 0u, &m) >= 0)
		{
			memcpy(corners, m.p, 32);
			call(ctx, 15, staging, 0u);
			ok = true;
		}
		release(staging);
	}
	for (float v : corners) ok = ok && std::isfinite(v) && v >= -1 && v <= 1;
	rt::log("ground: patch corners (%g %g) (%g %g) (%g %g) (%g %g)", corners[0], corners[1], corners[2], corners[3], corners[4], corners[5], corners[6], corners[7]);
	std::vector<float> v;
	std::vector<uint16_t> ix;
	dxbcfix::terrainGrid(corners, v, ix);
	Mesh mesh{source, at, 0, 0};
	if (ok)
	{
		mesh.vb = createBuffer(dev, {(uint32_t)v.size() * 4, 1, 1, 0, 0, 0}, v.data());
		mesh.ib = createBuffer(dev, {(uint32_t)ix.size() * 2, 1, 2, 0, 0, 0}, ix.data());
	}
	release(dev);
	if (!mesh.vb || !mesh.ib) { giveUp("no mesh"); return nullptr; }
	call<uint32_t>(source, 1);
	meshes.push_back(mesh);
	return &meshes.back();
}

bool drawPlain(uint64_t ctx, uint32_t vertices, uint32_t instances, uint32_t firstVertex, uint32_t firstInstance)
{
	uint64_t hull = 0, domain = 0;
	call(ctx, 98, &hull, (uint64_t)0, (uint64_t)0);
	if (!hull) return false;
	call(ctx, 102, &domain, (uint64_t)0, (uint64_t)0);
	release(hull);     // (the context holds them)
	release(domain);
	uint32_t topology = 0;
	call(ctx, 83, &topology);
	std::lock_guard<std::mutex> l(mu);
	auto h = hulls.find(hull);
	if (h == hulls.end() || !domains.count(domain) || topology != 33 || vertices != 4) return false;

	uint64_t vb[2] = {}, oldLayout = 0, ib = 0, vs = 0, cb[8] = {}, srv[4] = {}, smp = 0;
	uint32_t stride[2] = {}, offset[2] = {}, ibFormat = 0, ibOffset = 0;
	call(ctx, 79, 0u, 2u, vb, stride, offset);
	const Mesh* m = vb[0] && vb[1] && stride[0] == 8 ? meshFor(ctx, vb[0], offset[0] + 8ull * firstVertex) : nullptr;
	if (m)
	{
		call(ctx, 78, &oldLayout);
		call(ctx, 80, &ib, &ibFormat, &ibOffset);
		call(ctx, 76, &vs, (uint64_t)0, (uint64_t)0);
		// what the shader reads: constants 1 and 5, textures 0, 3 and sampler 0 of the domain stage, texture 2 of the hull's
		const int slots[2] = {1, 5};
		uint64_t oldCb[2] = {}, oldSrv[4] = {}, oldSmp = 0;
		for (int i = 0; i < 2; i++) { call(ctx, 72, (uint32_t)slots[i], 1u, &oldCb[i]); call(ctx, 104, (uint32_t)slots[i], 1u, &cb[i]); }
		call(ctx, 84, 0u, 4u, oldSrv);
		call(ctx, 85, 0u, 1u, &oldSmp);
		call(ctx, 101, 0u, 1u, &srv[0]);
		srv[1] = oldSrv[1];
		call(ctx, 97, 2u, 1u, &srv[2]);
		call(ctx, 101, 3u, 1u, &srv[3]);
		call(ctx, 103, 0u, 1u, &smp);

		uint64_t none = 0, newVb[2] = {m->vb, vb[1]};
		uint32_t newStride[2] = {16, stride[1]}, newOffset[2] = {0, offset[1]};
		call(ctx, 60, none, none, 0u);
		call(ctx, 64, none, none, 0u);
		call(ctx, 11, vertexShader[h->second], none, 0u);
		call(ctx, 17, layout);
		call(ctx, 18, 0u, 2u, newVb, newStride, newOffset);
		call(ctx, 19, m->ib, 57u, 0u);   // R16_UINT
		call(ctx, 24, 4u);               // a triangle list
		for (int i = 0; i < 2; i++) call(ctx, 7, (uint32_t)slots[i], 1u, &cb[i]);
		call(ctx, 25, 0u, 4u, srv);
		call(ctx, 26, 0u, 1u, &smp);
		call(ctx, 20, 96u, instances, 0u, 0, firstInstance);

		call(ctx, 11, vs, none, 0u);
		call(ctx, 60, hull, none, 0u);
		call(ctx, 64, domain, none, 0u);
		call(ctx, 17, oldLayout);
		call(ctx, 18, 0u, 2u, vb, stride, offset);
		call(ctx, 19, ib, ibFormat, ibOffset);
		call(ctx, 24, topology);
		for (int i = 0; i < 2; i++) call(ctx, 7, (uint32_t)slots[i], 1u, &oldCb[i]);
		call(ctx, 25, 0u, 4u, oldSrv);
		call(ctx, 26, 0u, 1u, &oldSmp);
		for (uint64_t o : {oldLayout, ib, vs, cb[0], cb[1], oldCb[0], oldCb[1], oldSrv[0], oldSrv[1], oldSrv[2], oldSrv[3], srv[0], srv[2], srv[3], smp, oldSmp}) release(o);
		static bool said = false;
		if (!said) { said = true; rt::log("ground: drawn without tessellation"); }
	}
	else if (!given) giveUp("unexpected vertex buffers");
	release(vb[0]);
	release(vb[1]);
	return m != nullptr;
}
// DrawInstanced(this, vertices, instances, first vertex, first instance)
void drawInstanced(CPU* c, uint64_t addr)
{
	if (ready.load(std::memory_order_acquire) && !rt::gpuStageSkips(9) && drawPlain(arg(c, 0), (uint32_t)arg(c, 1), (uint32_t)arg(c, 2), (uint32_t)arg(c, 3), (uint32_t)arg(c, 4))) return;
	next(c, addr);
}
}

hostcall::Handler deviceMethod(const char* n)
{
	if (!rt::config.lightGround) return nullptr;
	if (!strcmp(n, "CreatePixelShader")) return createPixel;
	if (!rt::config.noTessellation) return nullptr;
	return !strcmp(n, "CreateHullShader") ? createHull : !strcmp(n, "CreateDomainShader") ? createDomain : nullptr;
}
hostcall::Handler contextMethod(const char* n)
{
	return rt::config.lightGround && rt::config.noTessellation && !strcmp(n, "DrawInstanced") ? drawInstanced : nullptr;
}
void chain(uint64_t addr, hostcall::Handler h)
{
	int n = nNexts.load();
	for (int i = 0; i < n; i++) if (nexts[i].addr == addr) return;
	if (n < 16) { nexts[n] = {addr, h}; nNexts.store(n + 1, std::memory_order_release); }
}
}
