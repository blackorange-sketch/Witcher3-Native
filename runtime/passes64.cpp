#include "passes64.h"

#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "dxbcfix64.h"
#include "rt64.h"

namespace passes
{
namespace
{
template <class R = void, class... A> R call(uint64_t obj, int method, A... a)
{
	return ((R (*)(uint64_t, A...))(uintptr_t)guest::load<uint64_t>(guest::load<uint64_t>(obj) + 8 * method))(obj, a...);
}
void release(uint64_t o) { if (o) call<uint32_t>(o, 2); }

// the game's shaders this knows (hashes of their bytes). Copy, Brightness, ..., End: the order they come in; the glow
// and the colour table may be missing.
enum Kind { None, Copy, Brightness, Glow, Colours, End };
Kind kindOf(uint64_t h)
{
	switch (h)
	{
	case 0x0b12aef7acb63438ull: return Copy;
	case 0x91aba1f96a881440ull: return Brightness;
	case 0xaef223e1db33307cull: return Glow;
	case 0x2759ad4738db1abbull: return Colours;
	case 0xdfad385f86a86defull: return End;
	}
	return None;
}
constexpr uint64_t kVsTwo = 0x454adae932da5339ull, kVsOne = 0x2303841b81f942a4ull;   // their texture coordinates: slot 3's scale and offset

std::mutex mu;                                    // shaders are created on other threads
std::map<uint64_t, Kind> pixel;
std::map<uint64_t, bool> vertex;
std::string bytes[End + 1];

struct Viewport { float v[6]; };
struct TextureDesc { uint32_t w, h, mips, layers, format, samples, quality, usage, bind, cpu, misc; };

// all of a held back pass
struct Pass
{
	Kind kind = None;
	uint32_t vertices = 0, first = 0, topology = 0;
	uint64_t vs = 0, ps = 0, layout = 0, vsCb = 0, psCb = 0, srv[2] = {}, smp[2] = {}, rtv = 0, blend = 0, depth = 0;
	uint32_t vsCbSize = 0, psCbSize = 0, mask = ~0u, stencil = 0;
	float factor[4] = {};
	Viewport vp{};
	uint64_t from = 0, to = 0;   // the picture it reads and writes: ID3D11Resource, not held (the views hold them)
	void drop() { for (uint64_t* o : {&vs, &ps, &layout, &srv[0], &srv[1], &smp[0], &smp[1], &rtv, &blend, &depth}) { release(*o); *o = 0; } }
};
std::vector<Pass> held;
uint64_t heldOn = 0;                              // the context
bool off = false;
uint64_t copies[5][2] = {};                       // constant buffers of ours for the passes held back: [place][vs, ps]
uint32_t copySize[5][2] = {};
uint64_t triangle = 0, strip = 0, noCull = 0;
struct Fused { std::vector<uint64_t> kinds; uint32_t w, h; uint64_t ps; };
std::vector<Fused> fused;
uint32_t doneFrames = 0, replayed = 0;

uint64_t resourceOf(uint64_t view)
{
	if (!view) return 0;
	uint64_t r = 0;
	call(view, 7, &r);
	release(r);
	return r;
}
struct BufferDesc { uint32_t bytes, usage, bind, cpu, misc, stride; };
uint64_t device(uint64_t ctx) { uint64_t d = 0; call(ctx, 3, &d); release(d); return d; }   // (lives as long as the game)
uint64_t buffer(uint64_t ctx, uint32_t size, uint32_t bind, const void* data)
{
	BufferDesc d{size, 0, bind, 0, 0, 0};
	struct { const void* p; uint32_t a, b; } in{data, 0, 0};
	uint64_t b = 0;
	return call<int32_t>(device(ctx), 3, &d, data ? (void*)&in : nullptr, &b) < 0 ? 0 : b;
}
bool make(uint64_t ctx)
{
	if (noCull) return true;
	const float t[12] = {-1, 1, 0, 1, 3, 1, 0, 1, -1, -3, 0, 1}, s[16] = {-1, 1, 0, 1, 1, 1, 0, 1, -1, -1, 0, 1, 1, -1, 0, 1};
	triangle = buffer(ctx, sizeof t, 1, t);
	strip = buffer(ctx, sizeof s, 1, s);
	const uint32_t raster[10] = {3, 1, 0, 0, 0, 0, 1, 0, 0, 0};   // solid, no culling, depth clip
	return triangle && strip && call<int32_t>(device(ctx), 22, raster, &noCull) >= 0;
}
// the constants of a pass as they are now (the game writes the same buffer for the next)
uint64_t keep(uint64_t ctx, uint64_t cb, int place, int which, uint32_t& size)
{
	if (!cb) return 0;
	BufferDesc d{};
	call(cb, 10, &d);
	uint64_t& c = copies[place][which];
	if (copySize[place][which] != d.bytes) { release(c); c = buffer(ctx, d.bytes, 4, nullptr); copySize[place][which] = c ? d.bytes : 0; }
	if (c) call(ctx, 47, c, cb);
	size = d.bytes;
	return c;
}

// what a drawing of ours changes on the context, and puts back
struct Now
{
	uint64_t ctx, vs = 0, ps = 0, layout = 0, vb = 0, vsCb[1] = {}, psCb[8] = {}, srv[8] = {}, smp[8] = {}, rtv[8] = {}, dsv = 0, blend = 0, depth = 0, raster = 0;
	uint32_t stride = 0, offset = 0, topology = 0, mask = 0, stencil = 0, nvp = 1;
	float factor[4];
	Viewport vp{};
	explicit Now(uint64_t c) : ctx(c)
	{
		call(c, 76, &vs, (uint64_t)0, (uint64_t)0); call(c, 74, &ps, (uint64_t)0, (uint64_t)0);
		call(c, 78, &layout); call(c, 79, 0u, 1u, &vb, &stride, &offset); call(c, 83, &topology);
		call(c, 72, 3u, 1u, vsCb); call(c, 77, 0u, 8u, psCb); call(c, 73, 0u, 8u, srv); call(c, 75, 0u, 8u, smp);
		call(c, 89, 8u, rtv, &dsv); call(c, 91, &blend, factor, &mask); call(c, 92, &depth, &stencil); call(c, 94, &raster); call(c, 95, &nvp, &vp);
	}
	~Now()
	{
		uint64_t c = ctx, none[8] = {};
		call(c, 8, 0u, 8u, none);            // no texture is a target at the same time
		call(c, 33, 8u, rtv, dsv);
		call(c, 11, vs, (uint64_t)0, 0u); call(c, 9, ps, (uint64_t)0, 0u);
		call(c, 17, layout); call(c, 18, 0u, 1u, &vb, &stride, &offset); call(c, 24, topology);
		call(c, 7, 3u, 1u, vsCb); call(c, 16, 0u, 8u, psCb); call(c, 8, 0u, 8u, srv); call(c, 10, 0u, 8u, smp);
		call(c, 35, blend, factor, mask); call(c, 36, depth, stencil); call(c, 43, raster); call(c, 44, nvp, &vp);
		for (uint64_t o : {vs, ps, layout, vb, vsCb[0], dsv, blend, depth, raster}) release(o);
		for (auto* a : {psCb, srv, smp, rtv}) for (int i = 0; i < 8; i++) release(a[i]);
	}
};

void forget() { for (Pass& p : held) p.drop(); held.clear(); heldOn = 0; }

// the passes held back, as the game asked for them
void replay(const char* why)
{
	const uint64_t c = heldOn;
	{
		Now now(c);
		for (Pass& p : held)
		{
			uint64_t none[8] = {}, vb = p.vertices == 4 ? strip : triangle;
			uint32_t stride = 16, zero = 0;
			call(c, 8, 0u, 8u, none);
			call(c, 33, 1u, &p.rtv, (uint64_t)0);
			call(c, 11, p.vs, (uint64_t)0, 0u); call(c, 9, p.ps, (uint64_t)0, 0u);
			call(c, 17, p.layout); call(c, 18, 0u, 1u, &vb, &stride, &zero); call(c, 24, p.topology);
			call(c, 7, 3u, 1u, &p.vsCb); call(c, 16, 3u, 1u, &p.psCb); call(c, 8, 0u, 2u, p.srv); call(c, 10, 0u, 2u, p.smp);
			call(c, 35, p.blend, p.factor, p.mask); call(c, 36, p.depth, p.stencil); call(c, 43, noCull); call(c, 44, 1u, &p.vp);
			call(c, 13, p.vertices, p.first);
		}
	}
	forget();
	if (replayed++ < 4) rt::log("passes: drawn one by one this time: %s", why);
}

uint64_t fusedShader(uint64_t ctx, const std::vector<uint64_t>& kinds, uint32_t w, uint32_t h)
{
	for (Fused& f : fused) if (f.kinds == kinds && f.w == w && f.h == h) return f.ps;
	std::vector<std::string> code;
	{
		std::lock_guard<std::mutex> l(mu);
		for (uint64_t k : kinds) code.push_back(bytes[k]);
	}
	std::string b = dxbcfix::fusePasses(code, w, h);
	uint64_t ps = 0;
	if (b.empty() || call<int32_t>(device(ctx), 15, b.data(), b.size(), (uint64_t)0, &ps) < 0) ps = 0;
	rt::log(ps ? "passes: %zu full-screen passes at the end of the picture drawn as one (%ux%u)" : "passes: no shader for %zu passes (%ux%u)", kinds.size() + (held.front().kind == Copy), w, h);
	fused.push_back({kinds, w, h, ps});
	return ps;
}

// the pass being asked for now; false: not one of ours or not as it should be
bool look(uint64_t c, uint32_t vertices, uint32_t first, Pass& p)
{
	call(c, 74, &p.ps, (uint64_t)0, (uint64_t)0);
	call(c, 76, &p.vs, (uint64_t)0, (uint64_t)0);
	bool vsKnown;
	{
		std::lock_guard<std::mutex> l(mu);
		auto it = pixel.find(p.ps);
		if (it == pixel.end()) return false;
		p.kind = it->second;
		vsKnown = vertex.count(p.vs) != 0;
	}
	if (p.kind >= Glow && !vsKnown) return false;
	p.vertices = vertices; p.first = first;
	uint64_t rtv[2] = {}, dsv = 0;
	call(c, 89, 2u, rtv, &dsv);
	p.rtv = rtv[0];
	bool ok = rtv[0] && !rtv[1] && !dsv && first == 0 && (vertices == 3 || vertices == 4);
	release(rtv[1]); release(dsv);
	call(c, 73, 0u, 2u, p.srv);
	if (!ok || !p.srv[0]) return false;
	p.from = resourceOf(p.srv[0]);
	p.to = resourceOf(p.rtv);
	uint32_t n = 1, stride = 0, offset = 0;
	call(c, 95, &n, &p.vp);
	call(c, 91, &p.blend, p.factor, &p.mask);
	if (p.blend) { uint32_t d[66] = {}; call(p.blend, 7, d); if (d[2] || (d[9] & 7) != 7) return false; }   // blending; the channels written
	call(c, 78, &p.layout);
	call(c, 83, &p.topology);
	if (p.layout) { uint64_t vb = 0; call(c, 79, 0u, 1u, &vb, &stride, &offset); release(vb); if (stride != 16) return false; }
	TextureDesc a{}, b{};
	call(p.from, 10, &a);
	call(p.to, 10, &b);
	if (n != 1 || p.vp.v[0] != 0 || p.vp.v[1] != 0 || a.samples != 1 || b.samples != 1) return false;
	// a copy that begins the row: the whole scene (RGBA16F) into a texture of the same size (R11G11B10F)
	if (p.kind == Copy && ((a.format != 10 && a.format != 9) || b.format != 26 || a.w != b.w || a.h != b.h || p.vp.v[2] != b.w || p.vp.v[3] != b.h)) return false;
	return true;
}
void hold(uint64_t c, Pass& p)
{
	uint64_t vs = 0, ps = 0;
	call(c, 72, 3u, 1u, &vs); call(c, 77, 3u, 1u, &ps);
	call(c, 75, 0u, 2u, p.smp);
	call(c, 92, &p.depth, &p.stencil);
	int place = (int)held.size();
	p.vsCb = keep(c, vs, place, 0, p.vsCbSize);
	p.psCb = p.kind == Copy ? 0 : keep(c, ps, place, 1, p.psCbSize);
	release(vs); release(ps);
	held.push_back(p);
	heldOn = c;
}
bool reads(uint64_t c, int getter, uint64_t resource)
{
	uint64_t v[8] = {};
	call(c, getter, 0u, 8u, v);
	bool r = false;
	for (uint64_t o : v) { r = r || (o && resourceOf(o) == resource); release(o); }
	return r;
}
bool onlyCopy() { return held.size() == 1 && held[0].kind == Copy; }
bool same(const Viewport& a, const Viewport& b) { return !memcmp(a.v, b.v, 16); }
}

void vertexShader(uint64_t shader, const void* code, size_t n)
{
	uint64_t h = n < 4000 ? dxbcfix::hash(code, n) : 0;
	std::lock_guard<std::mutex> l(mu);
	if (h == kVsOne || h == kVsTwo) vertex[shader] = true;
	else vertex.erase(shader);
}
void pixelShader(uint64_t shader, const void* code, size_t n)
{
	Kind k = n < 8000 ? kindOf(dxbcfix::hash(code, n)) : None;
	std::lock_guard<std::mutex> l(mu);
	if (!k) { pixel.erase(shader); return; }
	pixel[shader] = k;
	bytes[k].assign((const char*)code, n);
}

bool draw(uint64_t c, uint32_t vertices, uint32_t first)
{
	if (off || (heldOn && heldOn != c) || vertices > 4) { otherUse(c); return false; }
	Pass p;
	bool known = look(c, vertices, first, p);
	if (held.empty())
	{
		if (!known || (p.kind != Copy && p.kind != Brightness) || call<uint32_t>(c, 112) != 0) { p.drop(); return false; }
		if (!make(c)) { off = true; p.drop(); return false; }
		hold(c, p);
		return true;
	}
	if (onlyCopy())
	{
		const uint64_t scene = held[0].from, copy = held[0].to;
		if (known && p.kind == Brightness && p.from == copy && p.to != copy && p.to != scene) { hold(c, p); return true; }
		uint64_t rtv = 0, dsv = 0;
		call(c, 89, 1u, &rtv, &dsv);
		const uint64_t to = resourceOf(rtv);
		release(rtv); release(dsv);
		if (to == scene || to == copy) replay("the scene or its copy is drawn to");
		else if (reads(c, 73, copy))
		{
			uint64_t ps = 0, second = 0;
			call(c, 74, &ps, (uint64_t)0, (uint64_t)0);
			release(ps);
			call(c, 73, 1u, 1u, &second);
			release(second);
			bool plain;
			{ std::lock_guard<std::mutex> l(mu); auto it = pixel.find(ps); plain = it != pixel.end() && it->second == Copy; }
			uint64_t t0 = 0;
			call(c, 73, 0u, 1u, &t0);
			if (plain && t0 && resourceOf(t0) == copy)
			{
				// made smaller from the copy: from the scene itself
				call(c, 8, 0u, 1u, &held[0].srv[0]);
				call(c, 13, vertices, first);
				call(c, 8, 0u, 1u, &t0);
				release(t0);
				p.drop();
				return true;
			}
			release(t0);
			replay("the scene's copy is read");
		}
		p.drop();
		return false;
	}
	Pass& last = held.back();
	if (!known || p.kind <= last.kind || p.from != last.to || p.to == p.from || !same(p.vp, last.vp) || (held.front().kind == Copy && (p.to == held.front().from)))
	{
		p.drop();
		replay("another pass came");
		return false;
	}
	if (p.kind != End)
	{
		if (held.size() >= 5) { p.drop(); replay("too many"); return false; }
		hold(c, p);
		return true;
	}
	// the last one: all of them
	std::vector<uint64_t> kinds;
	const size_t begin = held.front().kind == Copy ? 1 : 0;
	for (size_t i = begin; i < held.size(); i++) kinds.push_back(held[i].kind);
	kinds.push_back(End);
	uint64_t shader = kinds.size() <= 4 ? fusedShader(c, kinds, (uint32_t)p.vp.v[2], (uint32_t)p.vp.v[3]) : 0;
	if (!shader) { off = true; p.drop(); replay("no shader"); return false; }
	{
		Now now(c);
		uint64_t cb[8] = {}, srv[8] = {}, smp[8] = {};
		size_t n = 0;
		for (size_t i = begin; i < held.size(); i++, n++)
		{
			cb[n] = held[i].psCb; cb[4 + n] = held[i].vsCb;
			for (int k = 0; k < 2; k++) { srv[2 * n + k] = held[i].srv[k]; smp[2 * n + k] = held[i].smp[k]; }
			if (n) srv[2 * n] = 0;
		}
		if (begin) srv[0] = held[0].srv[0];       // the scene instead of its copy
		cb[n] = now.psCb[3]; cb[4 + n] = now.vsCb[0];
		srv[2 * n + 1] = p.srv[1]; smp[2 * n] = now.smp[0]; smp[2 * n + 1] = now.smp[1];
		call(c, 9, shader, (uint64_t)0, 0u);
		call(c, 16, 0u, 8u, cb); call(c, 8, 0u, 8u, srv); call(c, 10, 0u, 8u, smp);
		call(c, 13, vertices, first);
	}
	p.drop();
	forget();
	if (++doneFrames == 1000) rt::log("passes: 1000 times as one, %u one by one", replayed);
	return true;
}
void otherUse(uint64_t c) { if (heldOn == c && heldOn) replay("something else is done"); }
void copy(uint64_t c, uint64_t to, uint64_t from)
{
	if (!heldOn || heldOn != c) return;
	if (onlyCopy() && to != held[0].from && to != held[0].to && from != held[0].to) return;
	replay("a copy");
}
void otherDraw(uint64_t c) { if (heldOn == c && heldOn) replay("another kind of draw"); }
void dispatch(uint64_t c)
{
	if (!heldOn || heldOn != c) return;
	if (!onlyCopy() || reads(c, 105, held[0].to) || reads(c, 106, held[0].to) || reads(c, 106, held[0].from)) replay("a dispatch");
}
void clear(uint64_t c, uint64_t view)
{
	if (!heldOn || heldOn != c) return;
	const uint64_t r = resourceOf(view);
	for (const Pass& p : held) if (p.to == r || p.from == r) return replay("a clear");
}
}
