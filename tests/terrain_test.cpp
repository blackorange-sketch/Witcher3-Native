// The terrain as the game draws it (vertex, hull, domain and pixel shaders) against runtime/dxbcfix64.cpp's versions,
// on DXVK over any Vulkan driver (a software one will do). The game's shaders are not in the repository: the test takes
// a folder with them (from w3shaders.log), named <hash>.<stage>.
//   terrain_test <folder>   (DXVK_CONFIG="d3d11.maxTessFactor = 1;", as TESSELLATION OFF sets it)
#include <d3d11.h>
#include <dlfcn.h>
#include <algorithm>
#include <cstdarg>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "dxbcfix64.h"
#include "terrain64.h"
#include "rt64.h"

namespace rt { Config config; void log(const char* f, ...) { va_list a; va_start(a, f); printf("  log: "); vprintf(f, a); puts(""); va_end(a); } bool gpuStageSkips(int) { return false; } }
// a D3D11 call as the game makes it: through the runtime's handler of that method
static uint64_t guestCall(void* obj, int method, hostcall::Handler h, std::vector<uint64_t> a)
{
	alignas(16) static uint64_t stack[64];
	static CPU c;
	c.r[RCX] = (uint64_t)obj; c.r[RSP] = (uint64_t)stack;
	c.r[RDX] = a.size() > 0 ? a[0] : 0; c.r[R8] = a.size() > 1 ? a[1] : 0; c.r[R9] = a.size() > 2 ? a[2] : 0;
	for (size_t i = 3; i < a.size(); i++) stack[1 + i + 1] = a[i];
	h(&c, (*(uint64_t**)obj)[method]);
	return c.r[RAX];
}

static std::string rd(const std::string& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }
static ID3D11Device* dev; static ID3D11DeviceContext* ctx;
#define OK(x) do { HRESULT h_ = (x); if (FAILED(h_)) { printf("FAILED %s: %08x\n", #x, (unsigned)h_); exit(1); } } while (0)
static float rnd() { return rand() / (float)RAND_MAX; }

static ID3D11Buffer* buf(const void* p, UINT n, UINT bind) { D3D11_BUFFER_DESC d{n, D3D11_USAGE_DEFAULT, bind, 0, 0, 0}; D3D11_SUBRESOURCE_DATA s{p, 0, 0}; ID3D11Buffer* b; OK(dev->CreateBuffer(&d, &s, &b)); return b; }
template <class F> static ID3D11ShaderResourceView* tex(UINT w, UINT h, UINT layers, UINT mips, DXGI_FORMAT f, UINT bpp, bool array, F fill)
{
	std::vector<std::vector<uint8_t>> data; std::vector<D3D11_SUBRESOURCE_DATA> init;
	for (UINT l = 0; l < layers; l++) for (UINT m = 0; m < mips; m++)
	{
		UINT mw = std::max(1u, w >> m), mh = std::max(1u, h >> m);
		std::vector<uint8_t> v((size_t)mw * mh * bpp);
		for (UINT y = 0; y < mh; y++) for (UINT x = 0; x < mw; x++) fill(&v[(y * (size_t)mw + x) * bpp], x, y, l, m);
		data.push_back(v);
		init.push_back({data.back().data(), mw * bpp, 0});
	}
	for (size_t i = 0; i < data.size(); i++) init[i].pSysMem = data[i].data();
	D3D11_TEXTURE2D_DESC d{w, h, mips, layers, f, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
	ID3D11Texture2D* t; OK(dev->CreateTexture2D(&d, init.data(), &t));
	D3D11_SHADER_RESOURCE_VIEW_DESC v{}; v.Format = f;
	if (array) { v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY; v.Texture2DArray = {0, mips, 0, layers}; }
	else { v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; v.Texture2D = {0, mips}; }
	ID3D11ShaderResourceView* r; OK(dev->CreateShaderResourceView(t, &v, &r)); return r;
}
constexpr int W = 800, H = 360, N = 8;
using Image = std::vector<uint8_t>;
struct Shot { Image rt[3]; std::vector<float> z; double ms; };

int main(int argc, char** argv)
{
	std::string dir = argc > 1 ? argv[1] : ".";
	// DXVK asks SDL for the Vulkan extensions of a window system: SDL has to be up
	if (void* sdl = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_GLOBAL)) if (auto init = (int (*)(uint32_t))dlsym(sdl, "SDL_Init")) if (init(0x20)) puts("SDL_Init failed");
	D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0, got;
	OK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &want, 1, D3D11_SDK_VERSION, &dev, &got, &ctx));
	std::string vsb = rd(dir + "/84ae417c2d5058e8.vs"), dsb = rd(dir + "/a3b175d8413a35d9.ds"), hsb[2] = {rd(dir + "/ce0a772361ddff2f.hs"), rd(dir + "/a9b2fcff5dc4049e.hs")},
		psb[2] = {rd(dir + "/0d2a869d10985ba0.ps"), rd(dir + "/1257578033d90534.ps")};
	ID3D11VertexShader *vs, *nvs[2]; ID3D11HullShader* hs[2]; ID3D11DomainShader* ds; ID3D11PixelShader *ps[2], *exact[2], *fast[2];
	OK(dev->CreateVertexShader(vsb.data(), vsb.size(), nullptr, &vs)); OK(dev->CreateDomainShader(dsb.data(), dsb.size(), nullptr, &ds));
	std::string nb;
	for (int i = 0; i < 2; i++)
	{
		OK(dev->CreateHullShader(hsb[i].data(), hsb[i].size(), nullptr, &hs[i])); OK(dev->CreatePixelShader(psb[i].data(), psb[i].size(), nullptr, &ps[i]));
		std::string o;
		if (!dxbcfix::mergeTerrainCells(psb[i], o, 0.0f)) { puts("pixel shader not recognised"); return 1; }
		OK(dev->CreatePixelShader(o.data(), o.size(), nullptr, &exact[i]));
		dxbcfix::mergeTerrainCells(psb[i], o); OK(dev->CreatePixelShader(o.data(), o.size(), nullptr, &fast[i]));
		if (!dxbcfix::terrainVertexShader(dsb, i == 1, nb)) { puts("domain shader not recognised"); return 1; }
		OK(dev->CreateVertexShader(nb.data(), nb.size(), nullptr, &nvs[i]));
	}
	rt::config.noTessellation = true;
	ID3D11PixelShader* gps[2]; ID3D11HullShader* ghs[2]; ID3D11DomainShader* gds;
	for (int i = 0; i < 2; i++)
	{
		OK(guestCall(dev, 15, terrain::deviceMethod("CreatePixelShader"), {(uint64_t)psb[i].data(), psb[i].size(), 0, (uint64_t)&gps[i]}));
		OK(guestCall(dev, 16, terrain::deviceMethod("CreateHullShader"), {(uint64_t)hsb[i].data(), hsb[i].size(), 0, (uint64_t)&ghs[i]}));
	}
	OK(guestCall(dev, 17, terrain::deviceMethod("CreateDomainShader"), {(uint64_t)dsb.data(), dsb.size(), 0, (uint64_t)&gds}));
	bool guest = false;   // draw through the handlers
	D3D11_INPUT_ELEMENT_DESC e[] = {{"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}, {"TESS_PATCH_SIZE", 0, DXGI_FORMAT_R32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1},
		{"TESS_PATCH_BIAS", 0, DXGI_FORMAT_R32G32B32_FLOAT, 1, 4, D3D11_INPUT_PER_INSTANCE_DATA, 1}, {"TESS_DOMAIN", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0}};
	ID3D11InputLayout *il, *nil;
	OK(dev->CreateInputLayout(e, 3, vsb.data(), vsb.size(), &il)); OK(dev->CreateInputLayout(e, 4, nb.data(), nb.size(), &nil));

	// geometry: N x N blocks of 4 patches over a square of 64 m, clipmap level 0 or 1
	float corners[8] = {0, 0, .5f, 0, 0, .5f, .5f, .5f};
	std::vector<float> inst, nv; std::vector<uint16_t> ni;
	for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) inst.insert(inst.end(), {64.f / N, x * 64.f / N - 32, y * 64.f / N - 32, (float)((x + y / 3) & 1)});
	dxbcfix::terrainGrid(corners, nv, ni);
	ID3D11Buffer *vb = buf(corners, sizeof corners, D3D11_BIND_VERTEX_BUFFER), *ib = buf(inst.data(), inst.size() * 4, D3D11_BIND_VERTEX_BUFFER), *nvb = buf(nv.data(), nv.size() * 4, D3D11_BIND_VERTEX_BUFFER),
		*nib = buf(ni.data(), ni.size() * 2, D3D11_BIND_INDEX_BUFFER);

	// textures: height, hole map, level rectangles, normals, control, materials, colour, normal fitting
	auto f = [](uint8_t* p, std::initializer_list<float> v) { memcpy(p, v.begin(), v.size() * 4); };
	auto hgt = [](float u, float v) { return .5f + .25f * sinf(u * 9) * cosf(v * 7) + .2f * std::max(0.f, sinf(u * 23 + v * 5)) ; };
	auto* t0 = tex(64, 64, 2, 1, DXGI_FORMAT_R32_FLOAT, 4, true, [&](uint8_t* p, UINT x, UINT y, UINT, UINT) { f(p, {hgt(x / 64.f, y / 64.f)}); });
	auto* t2 = tex(8, 8, 2, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 16, true, [&](uint8_t* p, UINT x, UINT y, UINT, UINT) { f(p, {1, 1, 1, (x * 3 + y) % 5 == 0 ? 1.f : 0.f}); });
	auto* t3 = tex(2, 2, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 16, false, [&](uint8_t* p, UINT, UINT y, UINT, UINT) { if (y) f(p, {0, 0, 1, 1}); else f(p, {-32, -32, 32, 32}); });
	auto* nrm = tex(64, 64, 2, 1, DXGI_FORMAT_R32G32_FLOAT, 8, true, [&](uint8_t* p, UINT x, UINT y, UINT, UINT) { float u = x / 64.f, v = y / 64.f, dx = (hgt(u + .015f, v) - hgt(u, v)) * 20, dy = (hgt(u, v + .015f) - hgt(u, v)) * 20, l = sqrtf(dx * dx + dy * dy + 1); f(p, {-dx / l, -dy / l}); });
	auto* ctl = tex(128, 128, 2, 1, DXGI_FORMAT_R16_UINT, 2, true, [&](uint8_t* p, UINT x, UINT y, UINT, UINT) {
		uint32_t a = 1 + (x / 9 + y / 7) % 5, b = 6 + (x / 13 + y / 11) % 4, s = (x / 17) % 8, u = (y / 15) % 8;
		if (x % 23 == 0) a = 1 + rand() % 28;
		bool hole = (x / 6 + y / 6) % 29 == 0;
		uint16_t v = hole ? 0 : a | b << 5 | s << 10 | u << 13; memcpy(p, &v, 2); });
	auto mat = [&](uint8_t* p, UINT x, UINT y, UINT l, UINT m) { UINT k = (x << m) / 8, q = (y << m) / 8; for (int i = 0; i < 4; i++) p[i] = (uint8_t)(60 + ((k * 37 + q * 59 + l * 91 + i * 53) % 140)); };
	auto* pt0 = tex(128, 128, 32, 8, DXGI_FORMAT_R8G8B8A8_UNORM, 4, true, mat);
	auto* pt1 = tex(128, 128, 32, 8, DXGI_FORMAT_R8G8B8A8_UNORM, 4, true, [&](uint8_t* p, UINT x, UINT y, UINT l, UINT m) { mat(p, x, y, l + 7, m); p[2] = 220; });
	auto* pt3 = tex(64, 64, 2, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 4, true, mat);
	auto* pt13 = tex(64, 64, 1, 1, DXGI_FORMAT_R8_UNORM, 1, false, [&](uint8_t* p, UINT, UINT, UINT, UINT) { *p = 250; });
	D3D11_SAMPLER_DESC sd{}; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP; sd.MaxLOD = 100; sd.Filter = D3D11_FILTER_ANISOTROPIC; sd.MaxAnisotropy = 4;
	ID3D11SamplerState *aniso, *linear; OK(dev->CreateSamplerState(&sd, &aniso)); sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.AddressU = sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP; OK(dev->CreateSamplerState(&sd, &linear));

	// constants: the camera (rows, for dp4), its place, the viewport; heights and level; materials
	float cb1[13][4] = {}, cb5[3][4] = {{0, 12, 0, 0}, {0, 0, 0, 1}, {5, 40, 0, 0}};
	{
		float eye[3] = {-20, -34, 16}, at[3] = {2, 4, 2}, z[3], x[3], y[3];
		float l = 0; for (int i = 0; i < 3; i++) { z[i] = at[i] - eye[i]; l += z[i] * z[i]; } for (float& v : z) v /= sqrtf(l);
		x[0] = z[1]; x[1] = -z[0]; x[2] = 0; l = sqrtf(x[0] * x[0] + x[1] * x[1]); x[0] /= l; x[1] /= l;
		y[0] = x[1] * z[2]; y[1] = -x[0] * z[2]; y[2] = x[0] * z[1] - x[1] * z[0];
		auto dot = [&](float* a) { return a[0] * eye[0] + a[1] * eye[1] + a[2] * eye[2]; };
		float n = .2f, fr = 200, sy = 1.6f, sx = sy * H / W;
		for (int i = 0; i < 3; i++) { cb1[0][i] = x[i] * sx; cb1[1][i] = y[i] * sy; cb1[2][i] = z[i] * fr / (fr - n); cb1[3][i] = z[i]; cb1[8][i] = eye[i]; }
		cb1[0][3] = -dot(x) * sx; cb1[1][3] = -dot(y) * sy; cb1[2][3] = -(dot(z) + n) * fr / (fr - n); cb1[3][3] = -dot(z); cb1[12][0] = W; cb1[12][1] = H;
	}
	float cb6[64][4]; for (auto& r : cb6) for (float& v : r) v = .1f + .8f * rnd();
	ID3D11Buffer *c1 = buf(cb1, sizeof cb1, D3D11_BIND_CONSTANT_BUFFER), *c5 = buf(cb5, sizeof cb5, D3D11_BIND_CONSTANT_BUFFER), *c6 = buf(cb6, sizeof cb6, D3D11_BIND_CONSTANT_BUFFER);

	ID3D11Texture2D *rt[3], *depth, *stage[4]; ID3D11RenderTargetView* rtv[3]; ID3D11DepthStencilView* dsv;
	D3D11_TEXTURE2D_DESC td{W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0}, st = td;
	st.Usage = D3D11_USAGE_STAGING; st.BindFlags = 0; st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	for (int i = 0; i < 3; i++) { OK(dev->CreateTexture2D(&td, nullptr, &rt[i])); OK(dev->CreateRenderTargetView(rt[i], nullptr, &rtv[i])); OK(dev->CreateTexture2D(&st, nullptr, &stage[i])); }
	td.Format = DXGI_FORMAT_D32_FLOAT; td.BindFlags = D3D11_BIND_DEPTH_STENCIL; OK(dev->CreateTexture2D(&td, nullptr, &depth)); OK(dev->CreateDepthStencilView(depth, nullptr, &dsv));
	st.Format = DXGI_FORMAT_D32_FLOAT; OK(dev->CreateTexture2D(&st, nullptr, &stage[3]));
	D3D11_RASTERIZER_DESC rs{D3D11_FILL_SOLID, D3D11_CULL_BACK, TRUE, 0, 0, 0, TRUE, FALSE, FALSE, FALSE};
	ID3D11RasterizerState* raster[2]; OK(dev->CreateRasterizerState(&rs, &raster[0])); rs.FrontCounterClockwise = FALSE; OK(dev->CreateRasterizerState(&rs, &raster[1]));

	auto shoot = [&](bool merged, ID3D11PixelShader** p, int which, int face) {
		ctx->ClearState();
		float bg[4] = {}; for (auto* v : rtv) ctx->ClearRenderTargetView(v, bg); ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 1, 0);
		D3D11_VIEWPORT vp{0, 0, W, H, 0, 1}; ctx->RSSetViewports(1, &vp); ctx->RSSetState(raster[face]); ctx->OMSetRenderTargets(3, rtv, dsv);
		ID3D11Buffer* cs[7] = {nullptr, c1, nullptr, nullptr, nullptr, c5, c6}; ID3D11ShaderResourceView *g[4] = {t0, nullptr, t2, t3}, *pr[14] = {pt0, pt1, nullptr, pt3, nrm, ctl}; pr[13] = pt13;
		ID3D11SamplerState* ss[14] = {aniso, nullptr, nullptr, linear}; ss[13] = linear;
		ctx->PSSetConstantBuffers(0, 7, cs); ctx->PSSetShaderResources(0, 14, pr); ctx->PSSetSamplers(0, 14, ss);
		for (int i = 0; i < 2; i++)
		{
			if (!(which >> i & 1)) continue;
			ctx->PSSetShader(p[i], nullptr, 0);
			if (merged)
			{
				ID3D11Buffer* v[2] = {nvb, ib}; UINT s[2] = {16, 16}, o[2] = {};
				ctx->IASetInputLayout(nil); ctx->IASetVertexBuffers(0, 2, v, s, o); ctx->IASetIndexBuffer(nib, DXGI_FORMAT_R16_UINT, 0); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
				ctx->VSSetShader(nvs[i], nullptr, 0); ctx->VSSetConstantBuffers(0, 7, cs); ctx->VSSetShaderResources(0, 4, g); ctx->VSSetSamplers(0, 1, &linear);
				ctx->DrawIndexedInstanced((UINT)ni.size(), N * N, 0, 0, 0);
			}
			else
			{
				ID3D11Buffer* v[2] = {vb, ib}; UINT s[2] = {8, 16}, o[2] = {};
				ctx->IASetInputLayout(il); ctx->IASetVertexBuffers(0, 2, v, s, o); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST);
				ctx->VSSetShader(vs, nullptr, 0); ctx->HSSetShader(guest ? ghs[i] : hs[i], nullptr, 0); ctx->DSSetShader(guest ? gds : ds, nullptr, 0);
				ctx->HSSetConstantBuffers(0, 7, cs); ctx->DSSetConstantBuffers(0, 7, cs); ctx->HSSetShaderResources(0, 4, g); ctx->DSSetShaderResources(0, 4, g); ctx->DSSetSamplers(0, 1, &linear);
				if (guest) guestCall(ctx, 21, terrain::contextMethod("DrawInstanced"), {4, N * N, 0, 0});
				else ctx->DrawInstanced(4, N * N, 0, 0);
			}
		}
		Shot r;
		auto a = std::chrono::steady_clock::now();
		for (int i = 0; i < 4; i++)
		{
			ctx->CopyResource(stage[i], i < 3 ? rt[i] : depth);
			D3D11_MAPPED_SUBRESOURCE m; OK(ctx->Map(stage[i], 0, D3D11_MAP_READ, 0, &m));
			if (i < 3) r.rt[i].resize(W * H * 4); else r.z.resize(W * H);
			for (int y = 0; y < H; y++) memcpy(i < 3 ? (void*)&r.rt[i][y * W * 4] : (void*)&r.z[y * W], (char*)m.pData + y * m.RowPitch, W * 4);
			ctx->Unmap(stage[i], 0);
		}
		r.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
		return r;
	};
	auto covered = [&](const Shot& s) { int n = 0; for (float z : s.z) n += z < 1; return n; };
	int bad = 0;
	auto compare = [&](const char* what, const Shot& a, const Shot& b, double most) {
		double sum = 0; int worst = 0, over = 0, zoff = 0;
		for (int i = 0; i < W * H; i++)
		{
			int m = 0; for (int k = 0; k < 3; k++) for (int c = 0; c < 4; c++) { int d = abs(a.rt[k][i * 4 + c] - b.rt[k][i * 4 + c]); sum += d; m = std::max(m, d); }
			worst = std::max(worst, m); over += m > 3; zoff += fabsf(a.z[i] - b.z[i]) > 1e-5f;
		}
		double share = 100.0 * over / (W * H);
		bool ok = share <= most && 100.0 * zoff / (W * H) <= 0.3;
		bad += !ok;
		printf("%-52s %s: mean difference %.4f/255, worst %d, pixels off by > 3: %.3f%%, depth off: %.3f%%, covered %d / %d\n", what, ok ? "ok" : "BAD", sum / (W * H * 12.0), worst, share, 100.0 * zoff / (W * H), covered(a), covered(b));
	};
	int face = covered(shoot(false, ps, 3, 0)) >= covered(shoot(false, ps, 3, 1)) ? 0 : 1;
	Shot a = shoot(false, ps, 3, face), b = shoot(true, ps, 3, face), c = shoot(false, exact, 3, face), d = shoot(false, fast, 3, face), e2 = shoot(true, fast, 3, face);
	compare("one vertex shader, all patches", a, b, 0.5);
	for (int i = 1; i < 3; i++) compare(i == 1 ? "one vertex shader, patches without holes" : "one vertex shader, patches with holes", shoot(false, ps, i, face), shoot(true, ps, i, face), 0.5);
	compare("equal cells put together (nothing left out)", a, c, 0.05);
	compare("... and cells under 4% left out", a, d, 12);
	compare("both", a, e2, 12);
	guest = true;
	Shot g = shoot(false, gps, 3, face);
	compare("through the runtime: the same as both", e2, g, 0);
	compare("through the runtime, against the original", a, g, 12);
	guest = false;
	compare("the original again (state put back)", a, shoot(false, ps, 3, face), 0);
	printf("time: original %.1f ms, pixel shader %.1f ms, both %.1f ms\n", shoot(false, ps, 3, face).ms, shoot(false, fast, 3, face).ms, shoot(true, fast, 3, face).ms);
	return bad ? 1 : 0;
}
