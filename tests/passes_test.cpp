// The end of the picture (copy, two smaller copies, brightness, glow, colour table, gamma) as the game draws it against
// runtime/passes64.cpp, also with something unexpected in between; as tests/terrain_test.cpp.
//   passes_test <folder with the game's shaders>
#include <d3d11.h>
#include <dlfcn.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "terrain64.h"
#include "rt64.h"
namespace rt { Config config; void log(const char* f, ...) { va_list a; va_start(a, f); printf("  log: "); vprintf(f, a); puts(""); va_end(a); } bool gpuStageSkips(int) { return false; } }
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
#define OK(x) do { HRESULT h_ = (x); if (FAILED(h_)) { printf("FAILED %s: %08x\n", #x, (unsigned)h_); exit(1); } } while (0)
static std::string rd(const std::string& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }
static uint16_t half(float f) { uint32_t u; memcpy(&u, &f, 4); int e = (int)(u >> 23 & 255) - 112; return e <= 0 ? 0 : (u >> 16 & 0x8000) | e << 10 | (u >> 13 & 1023); }
static ID3D11Device* dev; static ID3D11DeviceContext* ctx;
constexpr UINT W = 800, H = 360;
struct Tex { ID3D11Texture2D* t; ID3D11ShaderResourceView* s; ID3D11RenderTargetView* r; };
static Tex tex(UINT w, UINT h, DXGI_FORMAT f, const void* data = nullptr, UINT pitch = 0)
{
	D3D11_TEXTURE2D_DESC d{w, h, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0}; D3D11_SUBRESOURCE_DATA in{data, pitch, 0}; Tex t{};
	OK(dev->CreateTexture2D(&d, data ? &in : nullptr, &t.t)); OK(dev->CreateShaderResourceView(t.t, nullptr, &t.s)); OK(dev->CreateRenderTargetView(t.t, nullptr, &t.r)); return t;
}
int main(int, char** argv)
{
	if (void* sdl = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_GLOBAL)) if (auto init = (int (*)(uint32_t))dlsym(sdl, "SDL_Init")) init(0x20);
	D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0, got;
	OK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &want, 1, D3D11_SDK_VERSION, &dev, &got, &ctx));
	auto file = [&](const char* n) { return rd(std::string(argv[1]) + "/" + n); };
	auto PS = [&](const char* n) { std::string b = file(n); ID3D11PixelShader* p; OK(guestCall(dev, 15, terrain::deviceMethod("CreatePixelShader"), {(uint64_t)b.data(), b.size(), 0, (uint64_t)&p})); return p; };
	auto VS = [&](const char* n) { std::string b = file(n); ID3D11VertexShader* p; OK(guestCall(dev, 12, terrain::deviceMethod("CreateVertexShader"), {(uint64_t)b.data(), b.size(), 0, (uint64_t)&p})); return p; };
	auto *copyVs = VS("78dfcf89990fb3b9.vs"), *plainVs = VS("bf8c042abc6dfd41.vs"), *twoVs = VS("454adae932da5339.vs"), *oneVs = VS("2303841b81f942a4.vs");
	auto *copyPs = PS("0b12aef7acb63438.ps"), *brightPs = PS("91aba1f96a881440.ps"), *glowPs = PS("aef223e1db33307c.ps"), *colourPs = PS("2759ad4738db1abb.ps"), *endPs = PS("dfad385f86a86def.ps");
	std::string b = file("bf8c042abc6dfd41.vs"); D3D11_INPUT_ELEMENT_DESC e{"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}; ID3D11InputLayout* il; OK(dev->CreateInputLayout(&e, 1, b.data(), b.size(), &il));

	std::vector<uint16_t> scene(W * H * 4); srand(7);
	for (UINT y = 0; y < H; y++) for (UINT x = 0; x < W; x++) { float v = 3 * powf(.5f + .5f * sinf(x * .03f) * cosf(y * .05f), 3) + (rand() % 997 == 0 ? 40.f : 0.f) + .02f; float c[4] = {v, v * (.5f + .5f * x / W), v * (1 - .7f * y / H), 1}; if (x == 5) c[0] = -1; for (int k = 0; k < 4; k++) scene[(y * W + x) * 4 + k] = half(c[k]) | (c[k] < 0 ? 0x8000 : 0); }
	std::vector<uint32_t> lut(512 * 512); for (UINT y = 0; y < 512; y++) for (UINT x = 0; x < 512; x++) { UINT cell = y / 64 * 8 + x / 64; auto s = [](float v) { return (uint32_t)(255 * std::min(1.f, v * v * (3 - 2 * v))); }; lut[y * 512 + x] = s(x % 64 / 63.f) | s(y % 64 / 63.f) << 8 | s(cell / 63.f) << 16 | 255u << 24; }
	float one = .4f; std::vector<uint16_t> glow(200 * 90 * 4); for (int i = 0; i < 200 * 90; i++) for (int k = 0; k < 4; k++) glow[i * 4 + k] = half(.3f * (float)fabs(sin(i % 200 * .05 + k)));
	Tex sceneT = tex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, scene.data(), W * 8), lutT = tex(512, 512, DXGI_FORMAT_R8G8B8A8_UNORM, lut.data(), 2048), oneT = tex(1, 1, DXGI_FORMAT_R32_FLOAT, &one, 4), glowT = tex(200, 90, DXGI_FORMAT_R16G16B16A16_FLOAT, glow.data(), 1600);
	Tex A = tex(W, H, DXGI_FORMAT_R11G11B10_FLOAT), B = tex(W, H, DXGI_FORMAT_R11G11B10_FLOAT), halfT = tex(W / 2, H / 2, DXGI_FORMAT_R11G11B10_FLOAT), out = tex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM), other = tex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
	D3D11_SAMPLER_DESC sd{}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = 100; ID3D11SamplerState* lin; OK(dev->CreateSamplerState(&sd, &lin));
	D3D11_RASTERIZER_DESC rs{D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, FALSE}; ID3D11RasterizerState* ras; OK(dev->CreateRasterizerState(&rs, &ras));
	D3D11_BUFFER_DESC bd{17 * 16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0}; ID3D11Buffer *vcb, *pcb, *vb; OK(dev->CreateBuffer(&bd, nullptr, &vcb)); OK(dev->CreateBuffer(&bd, nullptr, &pcb));
	bd.ByteWidth = 64; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; OK(dev->CreateBuffer(&bd, nullptr, &vb));
	auto put = [&](ID3D11Buffer* b, const void* p, size_t n) { D3D11_MAPPED_SUBRESOURCE m; OK(ctx->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)); memcpy(m.pData, p, n); ctx->Unmap(b, 0); };
	bool ours = false;
	auto pass = [&](ID3D11VertexShader* vs, ID3D11PixelShader* ps, Tex& to, UINT w, UINT h, std::vector<ID3D11ShaderResourceView*> in, const float (*c)[4], bool quad) {
		ID3D11ShaderResourceView* none[2] = {}; ctx->PSSetShaderResources(0, 2, none);
		const float v[4] = {.5f, -.5f, .5f, .5f}, v2[2][4] = {{.5f, -.5f, .5f, .5f}, {.5f, -.5f, .5f, .5f}}, vq[4] = {0, 0, 1, 1}, tri[12] = {-1, -1, .5f, 1, -1, 3, .5f, 1, 3, -1, .5f, 1};
		if (quad) put(vcb, vq, 16); else put(vcb, v2, 32); (void)v;
		put(vb, tri, 48); if (c) put(pcb, c, 17 * 16);
		D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1}; ctx->RSSetViewports(1, &vp); ctx->RSSetState(ras); ctx->OMSetRenderTargets(1, &to.r, nullptr);
		UINT s = 16, o = 0; ctx->IASetInputLayout(quad ? nullptr : il); ctx->IASetVertexBuffers(0, 1, &vb, &s, &o); ctx->IASetPrimitiveTopology(quad ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ID3D11SamplerState* ss[2] = {lin, lin}; ctx->PSSetSamplers(0, 2, ss); ctx->PSSetShaderResources(0, in.size(), in.data());
		ctx->VSSetShader(vs, nullptr, 0); ctx->PSSetShader(ps, nullptr, 0); ctx->VSSetConstantBuffers(3, 1, &vcb); ctx->PSSetConstantBuffers(3, 1, &pcb);
		if (ours) guestCall(ctx, 13, terrain::contextMethod("Draw"), {quad ? 4u : 3u, 0}); else ctx->Draw(quad ? 4 : 3, 0);
	};
	float cb[17][4] = {}, cg[17][4] = {}, cc[17][4] = {}, ce[17][4] = {};
	cb[4][1] = .1f; cb[4][2] = 5; cb[16][0] = 1; cb[16][1] = 1.2f; cb[16][2] = .8f; float hable[2][4] = {{.15f, .05f, 1, 0}, {.2f, .02f, .3f, 0}}; memcpy(cb[7], hable, 32); cb[7][2] = .1f;
	cg[2][0] = cg[2][1] = 1.1f; cg[2][2] = .9f; cg[2][3] = 1; cg[3][0] = .7f;
	cc[0][0] = .5f / W; cc[0][1] = .5f / H; cc[0][2] = 1 - .5f / W; cc[0][3] = 1 - .5f / H; cc[1][1] = .8f; cc[1][2] = 1;
	ce[8][0] = 1 / 2.2f; ce[14][0] = 1; ce[14][2] = 1.05f; ce[9][0] = ce[9][1] = ce[9][2] = 1; ce[10][1] = ce[10][3] = 2; ce[10][2] = .5f; for (int i : {11, 12, 13}) for (int k = 0; k < 4; k++) ce[i][k] = 1 - .05f * (i - 11) * k; ce[15][1] = 1;
	// what: 0 as usual, 1 no glow, 2 no copy at the start, 3 something reads the brightness' target in between, 4 a copy of a texture in between
	auto run = [&](int what) {
		float zero[4] = {}; for (Tex* t : {&A, &B, &halfT, &out, &other}) ctx->ClearRenderTargetView(t->r, zero);
		Tex* from = &sceneT;
		if (what != 2) { pass(copyVs, copyPs, A, W, H, {sceneT.s}, nullptr, true); pass(copyVs, copyPs, halfT, W / 2, H / 2, {A.s}, nullptr, true); from = &A; }
		pass(plainVs, brightPs, B, W, H, {from->s, oneT.s}, cb, false);
		if (what == 3) pass(copyVs, copyPs, other, W, H, {B.s}, nullptr, true);
		if (what == 4) { if (ours) guestCall(ctx, 47, terrain::contextMethod("CopyResource"), {(uint64_t)other.t, (uint64_t)out.t}); else ctx->CopyResource(other.t, out.t); }
		Tex *in = &B, *to = &A;
		if (what != 1) { pass(twoVs, glowPs, A, W, H, {B.s, glowT.s}, cg, false); std::swap(in, to); }
		pass(oneVs, colourPs, *to, W, H, {in->s, lutT.s}, cc, false);
		pass(oneVs, endPs, out, W, H, {to->s}, ce, false);
		std::vector<uint8_t> r;
		for (Tex* t : {&out, &other, &halfT})
		{
			D3D11_TEXTURE2D_DESC d; t->t->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; ID3D11Texture2D* st; OK(dev->CreateTexture2D(&d, nullptr, &st)); ctx->CopyResource(st, t->t);
			D3D11_MAPPED_SUBRESOURCE m; OK(ctx->Map(st, 0, D3D11_MAP_READ, 0, &m)); for (UINT y = 0; y < d.Height; y++) r.insert(r.end(), (uint8_t*)m.pData + y * m.RowPitch, (uint8_t*)m.pData + y * m.RowPitch + d.Width * 4); ctx->Unmap(st, 0); st->Release();
		}
		return r;
	};
	int bad = 0; const char* names[] = {"as usual", "without the glow", "without the copy first", "its middle read by another pass", "a copy in between"};
	for (int what = 0; what < 5; what++) for (int again = 0; again < 2; again++)
	{
		ours = false; auto a = run(what);
		ours = true; auto b = run(what);
		int worst = 0, over = 0, lo = 255, hi = 0; double sum = 0; bool rest = true;
		for (size_t i = 0; i < a.size(); i++)
		{
			if (i < W * H * 4) { int d = abs(a[i] - b[i]); worst = std::max(worst, d); over += d > 4; sum += d; if (i % 4 < 3) { lo = std::min<int>(lo, a[i]); hi = std::max<int>(hi, a[i]); } }
			else if (i < W * H * 8) rest = rest && a[i] == b[i];
		}
		uint32_t halfOver = 0; for (size_t i = W * H * 8; i < a.size(); i += 4) { uint32_t p, q; memcpy(&p, &a[i], 4); memcpy(&q, &b[i], 4); halfOver += abs((int)(p & 2047) - (int)(q & 2047)) > 8; }
		bool ok = over < (int)(W * H * 4 / 200) && rest && halfOver < W * H / 4 / 50; bad += !ok;
		printf("%-34s %s: mean %.3f/255, worst %d, off by > 4: %.3f%%; the rest %s, half size off %u; range %d..%d\n", names[what], ok ? "ok" : "BAD", sum / (W * H * 4), worst, 100. * over / (W * H * 4), rest ? "same" : "DIFFERENT", halfOver, lo, hi);
	}
	return bad;
}
