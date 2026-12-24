// The sun's shadow mask as the game draws it against runtime/dxbcfix64.cpp's version, as tests/terrain_test.cpp.
//   shadow_test <folder with the game's shaders>
#include <d3d11.h>
#include <dlfcn.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "dxbcfix64.h"
static std::string rd(const std::string& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }
static ID3D11Device* dev; static ID3D11DeviceContext* ctx;
#define OK(x) do { HRESULT h_ = (x); if (FAILED(h_)) { printf("FAILED %s: %08x\n", #x, (unsigned)h_); exit(1); } } while (0)
static ID3D11Buffer* buf(const void* p, UINT n, UINT bind) { D3D11_BUFFER_DESC d{n, D3D11_USAGE_DEFAULT, bind, 0, 0, 0}; D3D11_SUBRESOURCE_DATA s{p, 0, 0}; ID3D11Buffer* b; OK(dev->CreateBuffer(&d, &s, &b)); return b; }
template <class F> static ID3D11ShaderResourceView* tex(UINT n, UINT m, UINT layers, bool array, bool depth, F fill)
{
	std::vector<std::vector<float>> data(layers, std::vector<float>((size_t)n * m)); std::vector<D3D11_SUBRESOURCE_DATA> in;
	for (UINT l = 0; l < layers; l++) { for (UINT y = 0; y < m; y++) for (UINT x = 0; x < n; x++) data[l][y * n + x] = fill(x, y, l); in.push_back({data[l].data(), n * 4, 0}); }
	D3D11_TEXTURE2D_DESC d{n, m, 1, layers, depth ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, (UINT)D3D11_BIND_SHADER_RESOURCE | (depth ? D3D11_BIND_DEPTH_STENCIL : 0), 0, 0};
	ID3D11Texture2D* t; OK(dev->CreateTexture2D(&d, in.data(), &t));
	D3D11_SHADER_RESOURCE_VIEW_DESC v{}; v.Format = DXGI_FORMAT_R32_FLOAT;
	if (array) { v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY; v.Texture2DArray = {0, 1, 0, layers}; } else { v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; v.Texture2D = {0, 1}; }
	ID3D11ShaderResourceView* r; OK(dev->CreateShaderResourceView(t, &v, &r)); return r;
}
constexpr int W = 800, H = 360, S = 1024;
int main(int, char** argv)
{
	if (void* sdl = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_GLOBAL)) if (auto init = (int (*)(uint32_t))dlsym(sdl, "SDL_Init")) init(0x20);
	D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0, got;
	OK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &want, 1, D3D11_SDK_VERSION, &dev, &got, &ctx));
	std::string v = rd(std::string(argv[1]) + "/bf8c042abc6dfd41.vs"), p = rd(std::string(argv[1]) + "/447999ab6737ae68.ps"), n;
	if (!dxbcfix::earlyShadowFilter(p, n)) { puts("shader not recognised"); return 1; }
	if (argv[2]) std::ofstream(argv[2], std::ios::binary) << n;
	ID3D11VertexShader* vs; ID3D11PixelShader* ps[2]; ID3D11InputLayout* il;
	OK(dev->CreateVertexShader(v.data(), v.size(), nullptr, &vs)); OK(dev->CreatePixelShader(p.data(), p.size(), nullptr, &ps[0])); OK(dev->CreatePixelShader(n.data(), n.size(), nullptr, &ps[1]));
	D3D11_INPUT_ELEMENT_DESC e{"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}; OK(dev->CreateInputLayout(&e, 1, v.data(), v.size(), &il));
	float tri[12] = {-1, -1, .5f, 1, -1, 3, .5f, 1, 3, -1, .5f, 1}; ID3D11Buffer* vb = buf(tri, sizeof tri, D3D11_BIND_VERTEX_BUFFER);
	// a wavy ground seen from above; in the shadow maps: rows of poles, blocks, leaves
	auto* depth = tex(W, H, 1, false, false, [](int x, int y, int) { return .4f + .05f * sinf(x * .02f) * cosf(y * .03f); });
	auto* flags = tex(W, H, 1, false, false, [](int, int, int) { return 0.f; });
	srand(3); std::vector<float> leaf(128 * 128); for (float& f : leaf) f = rand() / (float)RAND_MAX;
	auto* maps = tex(S, S, 4, true, true, [&](int x, int y, int l) { bool pole = x % 97 < 3, block = (x / 160 + y / 160) % 3 == 0, leaves = (x / 200) % 4 == 1 && leaf[(y / 5 % 128) * 128 + x / 5 % 128] > .8f; return pole || block || leaves ? .2f : .9f; });
	auto* zero = tex(4, 4, 4, true, false, [](int, int, int) { return 0.f; });
	float cb12[214][4] = {}, cb13[49][4] = {};
	cb12[22][0] = 1; cb12[210][0] = 1.8f / W; cb12[211][1] = 1.8f / H; cb12[212][2] = 1; cb12[213][0] = -.9f; cb12[213][1] = -.9f; cb12[213][3] = 1;
	cb12[66][0] = 1; cb13[0][2] = .2f; cb13[4][0] = cb13[5][1] = cb13[6][2] = 1;
	for (int i = 0; i < 4; i++) { cb13[10][i] = .3f * (i + 1); cb13[17][i] = .1f; cb13[11 + i][0] = cb13[11 + i][1] = .5f; cb13[11 + i][2] = .5f / cb13[10][i]; cb13[11 + i][3] = 3.f / S; cb13[19 + i][0] = 2.f / S; cb13[19 + i][1] = .001f; }
	cb13[15][2] = 4;
	D3D11_SAMPLER_DESC sd{}; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = 10; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	ID3D11SamplerState *lin, *cmp; OK(dev->CreateSamplerState(&sd, &lin)); sd.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT; sd.ComparisonFunc = D3D11_COMPARISON_LESS; OK(dev->CreateSamplerState(&sd, &cmp));
	D3D11_TEXTURE2D_DESC td{W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0}; ID3D11Texture2D *rt, *st; OK(dev->CreateTexture2D(&td, nullptr, &rt));
	td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; OK(dev->CreateTexture2D(&td, nullptr, &st)); ID3D11RenderTargetView* rv; OK(dev->CreateRenderTargetView(rt, nullptr, &rv));
	int bad = 0;
	for (int quality = 0; quality < 2; quality++)
	{
		int32_t q = quality; memcpy(&cb13[18][0], &q, 4);
		ID3D11Buffer *c12 = buf(cb12, sizeof cb12, D3D11_BIND_CONSTANT_BUFFER), *c13 = buf(cb13, sizeof cb13, D3D11_BIND_CONSTANT_BUFFER);
		std::vector<uint8_t> im[2]; double ms[2];
		for (int k = 0; k < 2; k++) for (int again = 0; again < 3; again++)
		{
			ctx->ClearState(); D3D11_VIEWPORT vp{0, 0, W, H, 0, 1}; ctx->RSSetViewports(1, &vp); ctx->OMSetRenderTargets(1, &rv, nullptr);
			UINT s = 16, o = 0; ctx->IASetVertexBuffers(0, 1, &vb, &s, &o); ctx->IASetInputLayout(il); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			ctx->VSSetShader(vs, nullptr, 0); ctx->PSSetShader(ps[k], nullptr, 0); ctx->PSSetConstantBuffers(12, 1, &c12); ctx->PSSetConstantBuffers(13, 1, &c13);
			ctx->PSSetShaderResources(0, 1, &depth); ctx->PSSetShaderResources(2, 1, &flags); ctx->PSSetShaderResources(8, 1, &maps); for (int t : {14, 15, 19}) ctx->PSSetShaderResources(t, 1, &zero);
			ctx->PSSetSamplers(9, 1, &cmp); ctx->PSSetSamplers(10, 1, &lin); ctx->PSSetSamplers(14, 1, &lin);
			auto a = std::chrono::steady_clock::now();
			ctx->Draw(3, 0); ctx->CopyResource(st, rt); D3D11_MAPPED_SUBRESOURCE m; OK(ctx->Map(st, 0, D3D11_MAP_READ, 0, &m)); im[k].resize(W * H);
			for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) im[k][y * W + x] = ((uint8_t*)m.pData)[y * m.RowPitch + x * 4];
			ctx->Unmap(st, 0); ms[k] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
		}
		int worst = 0, over = 0, lit = 0, dark = 0; double sum = 0;
		for (int i = 0; i < W * H; i++) { int d = abs(im[0][i] - im[1][i]); sum += d; worst = std::max(worst, d); over += d > 8; lit += im[0][i] == 255; dark += im[0][i] == 0; }
		bool ok = over < W * H / 50; bad += !ok;
		printf("%s samples: %s: lit %.1f%%, dark %.1f%%; mean difference %.3f/255, worst %d, off by > 8: %.3f%%; %.1f -> %.1f ms\n", quality ? "27" : "13", ok ? "ok" : "BAD", 100. * lit / W / H, 100. * dark / W / H, sum / W / H, worst, 100. * over / W / H, ms[0], ms[1]);
		if (argv[2]) for (int k = 0; k < 2; k++) { std::ofstream o(std::string(argv[2]) + (k ? ".new.pgm" : ".old.pgm"), std::ios::binary); o << "P5 " << W << " " << H << " 255\n"; o.write((char*)im[k].data(), W * H); }
	}
	return bad;
}
