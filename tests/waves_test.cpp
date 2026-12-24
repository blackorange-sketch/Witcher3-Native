// The sea's waves as the game computes them (20 dispatches) against the runtime's 2, both against a transform in
// double precision; as tests/terrain_test.cpp.   waves_test <folder with the game's shaders>
#include <d3d11.h>
#include <dlfcn.h>
#include <cmath>
#include <complex>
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
	c.r[RDX] = a[0]; c.r[R8] = a.size() > 1 ? a[1] : 0; c.r[R9] = a.size() > 2 ? a[2] : 0;
	for (size_t i = 3; i < a.size(); i++) stack[1 + i + 1] = a[i];
	h(&c, (*(uint64_t**)obj)[method]);
	return c.r[RAX];
}
static std::string rd(const std::string& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }
#define OK(x) do { HRESULT h_ = (x); if (FAILED(h_)) { printf("FAILED %s: %08x\n", #x, (unsigned)h_); exit(1); } } while (0)
constexpr int N = 512;
using C = std::complex<double>;
static uint16_t half(float f) { uint32_t u; memcpy(&u, &f, 4); uint32_t s = u >> 16 & 0x8000; int e = (int)(u >> 23 & 255) - 112; if (e <= 0) return s; return s | e << 10 | (u >> 13 & 1023); }   // truncates, as the game's own
static void fft(C* a) { for (int i = 0; i < N; i++) { int r = 0; for (int b = 0; b < 9; b++) r |= (i >> b & 1) << (8 - b); if (r > i) std::swap(a[i], a[r]); }
	for (int h = 1; h < N; h *= 2) for (int i = 0; i < N; i += 2 * h) for (int k = 0; k < h; k++) { C t = a[i + h + k] * std::polar(1., -M_PI * k / h); a[i + h + k] = a[i + k] - t; a[i + k] += t; } }
int main(int, char** argv)
{
	if (void* sdl = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_GLOBAL)) if (auto init = (int (*)(uint32_t))dlsym(sdl, "SDL_Init")) init(0x20);
	ID3D11Device* dev; ID3D11DeviceContext* ctx; D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0, got;
	OK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &want, 1, D3D11_SDK_VERSION, &dev, &got, &ctx));
	const char* names[3] = {"/06c95ea322e1d6b8.cs", "/097e3204b8e36020.cs", "/f27911cbc76d568c.cs"};
	ID3D11ComputeShader* cs[3];
	for (int i = 0; i < 3; i++) { std::string b = rd(argv[1] + std::string(names[i])); OK(guestCall(dev, 18, terrain::deviceMethod("CreateComputeShader"), {(uint64_t)b.data(), b.size(), 0, (uint64_t)&cs[i]})); }
	std::vector<uint16_t> order(N), index(N * 9 * 4);
	for (int x = 0; x < N; x++)
	{
		int r = 0; for (int b = 0; b < 9; b++) r |= (x >> b & 1) << (8 - b);
		order[x] = half((r + .5f) / N);
		for (int s = 0; s < 9; s++) { int h = 1 << s; double a = -M_PI * (x & (2 * h - 1)) / h; uint16_t* p = &index[(s * N + x) * 4]; p[0] = half(((x & ~h) + .5f) / N); p[1] = half(((x | h) + .5f) / N); p[2] = half((float)cos(a)); p[3] = half((float)sin(a)); }
	}
	auto tex = [&](int w, int h, DXGI_FORMAT f, UINT bind, const void* data, UINT pitch) { D3D11_TEXTURE2D_DESC d{(UINT)w, (UINT)h, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, bind, 0, 0}; D3D11_SUBRESOURCE_DATA in{data, pitch, 0}; ID3D11Texture2D* t; OK(dev->CreateTexture2D(&d, data ? &in : nullptr, &t)); return t; };
	auto srv = [&](ID3D11Texture2D* t) { ID3D11ShaderResourceView* v; OK(dev->CreateShaderResourceView(t, nullptr, &v)); return v; };
	auto *order_ = srv(tex(N, 1, DXGI_FORMAT_R16_FLOAT, 8, order.data(), N * 2)), *index_ = srv(tex(N, 9, DXGI_FORMAT_R16G16B16A16_FLOAT, 8, index.data(), N * 8));
	std::vector<float> in(N * N * 4); std::vector<C> ref(N * N);
	srand(5);
	for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) { double k = hypot(std::min(x, N - x), std::min(y, N - y)), a = k > 0 ? 1 / (k * k) : 0; float re = a * (rand() / (double)RAND_MAX - .5), im = a * (rand() / (double)RAND_MAX - .5); float* p = &in[(y * N + x) * 4]; p[0] = p[2] = p[3] = re; p[1] = im; ref[y * N + x] = C(re, im); }
	// rows, then columns; the result is turned
	for (int y = 0; y < N; y++) fft(&ref[y * N]);
	std::vector<C> turned(N * N); for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) turned[y * N + x] = ref[x * N + y];
	for (int y = 0; y < N; y++) fft(&turned[y * N]);
	double peak = 0; for (C v : turned) peak = std::max(peak, std::abs(v));
	D3D11_BUFFER_DESC bd{16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0}; ID3D11Buffer* cb; OK(dev->CreateBuffer(&bd, nullptr, &cb));
	D3D11_TEXTURE2D_DESC sd{N, N, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0}; ID3D11Texture2D* st; OK(dev->CreateTexture2D(&sd, nullptr, &st));
	int bad = 0;
	for (int k = 0; k < 4; k++)
	{
		bool ours = k & 1;
		ID3D11Texture2D* t[2] = {tex(N, N, DXGI_FORMAT_R32G32B32A32_FLOAT, 0x88, in.data(), N * 16), tex(N, N, DXGI_FORMAT_R32G32B32A32_FLOAT, 0x88, nullptr, 0)};
		ID3D11ShaderResourceView* sv[2] = {srv(t[0]), srv(t[1])}; ID3D11UnorderedAccessView* uv[2]; for (int i = 0; i < 2; i++) OK(dev->CreateUnorderedAccessView(t[i], nullptr, &uv[i]));
		auto a = std::chrono::steady_clock::now();
		int now = 0;
		ctx->CSSetShaderResources(2, 1, &order_); ctx->CSSetShaderResources(3, 1, &index_); ctx->CSSetConstantBuffers(0, 1, &cb);
		for (int i = 0; i < 20; i++, now ^= 1)
		{
			float stage[4] = {(float)(i % 10 - 1)}; if (i % 10) ctx->UpdateSubresource(cb, 0, nullptr, stage, 0, 0);
			ID3D11UnorderedAccessView* none = nullptr; ctx->CSSetUnorderedAccessViews(4, 1, &none, nullptr);
			ctx->CSSetShaderResources(0, 1, &sv[now]); ctx->CSSetUnorderedAccessViews(4, 1, &uv[now ^ 1], nullptr);
			ctx->CSSetShader(cs[i % 10 ? 2 : i / 10], nullptr, 0);
			if (ours) guestCall(ctx, 41, terrain::contextMethod("Dispatch"), {32, 32, 1}); else ctx->Dispatch(32, 32, 1);
		}
		ctx->CopyResource(st, t[now]); D3D11_MAPPED_SUBRESOURCE m; OK(ctx->Map(st, 0, D3D11_MAP_READ, 0, &m));
		double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count(), worst = 0;
		for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) { float* p = (float*)((char*)m.pData + y * m.RowPitch) + x * 4; worst = std::max(worst, std::abs(C(p[0], p[1]) - turned[y * N + x])); if (p[2] != p[0] || p[3] != p[0]) worst = 1e9; }
		ctx->Unmap(st, 0);
		bool ok = worst / peak < (ours ? 1e-5 : 5e-3); bad += !ok;
		printf("%-22s %s: worst error %.2e of the highest wave, %.1f ms\n", ours ? "the runtime's (2)" : "the game's (20)", ok ? "ok" : "BAD", worst / peak, ms);
	}
	return bad;
}
