// Loads the PE32+ image at its own base (guest addresses are host addresses), binds the imports to stubs and keeps
// what the TLS and the PEB need.
#include <sys/mman.h>

#include <map>

#include "imports64.h"
#include "rt64.h"

namespace rt
{
Image image;
bool liftedModule(const std::string& name);   // dispatch64.cpp

// lifted DLLs loaded next to the exe (PhysX3Common_x64.dll)
struct Module { std::string name; uint64_t base = 0, size = 0, entry = 0; std::map<std::string, uint64_t> exports; std::map<uint32_t, uint64_t> ordinals; };
static std::vector<Module>& modules() { static std::vector<Module> v; return v; }
static std::string lowerName(std::string s) { for (auto& ch : s) ch = (char)tolower((unsigned char)ch); return s; }
uint64_t moduleBase(const std::string& name)
{
	std::string n = lowerName(name);
	for (auto& m : modules()) if (m.name == n) return m.base;
	return 0;
}
uint64_t moduleExport(uint64_t base, const std::string& name)
{
	for (auto& m : modules())
		if (m.base == base)
		{
			if (!name.empty() && name[0] == '#') { auto it = m.ordinals.find((uint32_t)atoi(name.c_str() + 1)); return it == m.ordinals.end() ? 0 : it->second; }
			auto it = m.exports.find(name);
			return it == m.exports.end() ? 0 : it->second;
		}
	return 0;
}
static bool loadPe(const std::string& path, bool main, Module* mod);
static std::string exeDir() { size_t k = config.exePath.find_last_of('/'); return k == std::string::npos ? "." : config.exePath.substr(0, k); }
static uint64_t loadDll(const std::string& dll)
{
	std::string n = lowerName(dll);
	if (uint64_t b = moduleBase(n)) return b;
	Module m;
	m.name = n;
	// the file name in the game folder may differ in case
	std::string path = hostPath(winGameDir() + "\\" + dll);
	if (!loadPe(path, false, &m)) fatal("cannot load the lifted DLL %s (%s)", dll.c_str(), path.c_str());
	modules().push_back(m);
	return m.base;
}
void initModules(CPU* c)
{
	for (auto& m : modules())
	{
		if (!m.entry) continue;
		log("DllMain of %s", m.name.c_str());
		uint64_t ok = guestCall(c, m.entry, {m.base, 1, 0});   // DLL_PROCESS_ATTACH
		if (!(uint32_t)ok) log("DllMain of %s returned FALSE", m.name.c_str());
	}
}

template <class T> static T rd(const std::vector<uint8_t>& f, size_t o) { T v; memcpy(&v, &f[o], sizeof v); return v; }

bool loadImage(const std::string& path) { return loadPe(path, true, nullptr); }

static bool loadPe(const std::string& path, bool main, Module* mod)
{
	FILE* fp = fopen(path.c_str(), "rb");
	if (!fp) { log("cannot open %s", path.c_str()); return false; }
	fseek(fp, 0, SEEK_END);
	std::vector<uint8_t> f((size_t)ftell(fp));
	fseek(fp, 0, SEEK_SET);
	if (fread(f.data(), 1, f.size(), fp) != f.size()) { fclose(fp); return false; }
	fclose(fp);
	uint32_t pe = rd<uint32_t>(f, 0x3c);
	if (rd<uint32_t>(f, pe) != 0x4550 || rd<uint16_t>(f, pe + 24) != 0x20b) { log("not a PE32+ image"); return false; }
	uint16_t nsec = rd<uint16_t>(f, pe + 6), optSize = rd<uint16_t>(f, pe + 20);
	size_t oh = pe + 24;
	uint64_t prefBase = rd<uint64_t>(f, oh + 24);
	uint32_t sizeOfImage = rd<uint32_t>(f, oh + 56), sizeOfHeaders = rd<uint32_t>(f, oh + 60);
	uint32_t entryRva = rd<uint32_t>(f, oh + 16);
	if (main) image.stackReserve = (uint32_t)rd<uint64_t>(f, oh + 72);
	auto dir = [&](int i, uint32_t& rva, uint32_t& size) { rva = rd<uint32_t>(f, oh + 112 + 8 * i); size = rd<uint32_t>(f, oh + 112 + 8 * i + 4); };

	void* m = mmap((void*)(uintptr_t)prefBase, sizeOfImage, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (m == MAP_FAILED || (uint64_t)(uintptr_t)m != prefBase)
	{
		// the generated code has the image's addresses built in: it only runs at the preferred base
		fatal("image base %llx is not free", (unsigned long long)prefBase);
	}
	if (main) { image.base = prefBase; image.size = sizeOfImage; image.entry = prefBase + entryRva; }
	else { mod->base = prefBase; mod->size = sizeOfImage; mod->entry = entryRva ? prefBase + entryRva : 0; }
	memcpy(m, f.data(), std::min<size_t>(sizeOfHeaders, f.size()));
	for (int i = 0; i < nsec; i++)
	{
		size_t o = oh + optSize + 40 * i;
		uint32_t va = rd<uint32_t>(f, o + 12), rawSize = rd<uint32_t>(f, o + 16), raw = rd<uint32_t>(f, o + 20);
		if (rawSize && raw + rawSize <= f.size()) memcpy((uint8_t*)m + va, &f[raw], rawSize);
	}

	// imports
	uint32_t irva, isize;
	dir(1, irva, isize);
	size_t nImp = 0, nMissing = 0;
	for (uint64_t d = prefBase + irva; irva; d += 20)
	{
		uint32_t oft = guest::load<uint32_t>(d), nameRva = guest::load<uint32_t>(d + 12), ft = guest::load<uint32_t>(d + 16);
		if (!nameRva && !ft) break;
		std::string dll = (const char*)(uintptr_t)(prefBase + nameRva);
		uint64_t dllBase = liftedModule(lowerName(dll)) ? loadDll(dll) : 0;
		for (uint64_t k = 0;; k++)
		{
			uint64_t e = guest::load<uint64_t>(prefBase + (oft ? oft : ft) + 8 * k);
			if (!e) break;
			std::string name = (e >> 63) ? "#" + std::to_string(e & 0xffff) : std::string((const char*)(uintptr_t)(prefBase + (uint32_t)e + 2));
			nImp++;
			if (dllBase)
			{
				uint64_t a = moduleExport(dllBase, name);
				if (!a) { log("%s: no export %s", dll.c_str(), name.c_str()); nMissing++; }
				guest::store<uint64_t>(prefBase + ft + 8 * k, a);
				continue;
			}
			uint64_t stub = imports::bind(dll, name);
			guest::store<uint64_t>(prefBase + ft + 8 * k, stub);
			if (!imports::lookup(stub)->fn) nMissing++;
		}
	}
	log("image %s at %llx: %zu imports, %zu not implemented yet", path.c_str(), (unsigned long long)prefBase, nImp, nMissing);

	// exports of a DLL
	if (!main)
	{
		uint32_t erva, esize;
		dir(0, erva, esize);
		if (erva)
		{
			uint64_t ed = prefBase + erva;
			uint32_t ordBase = guest::load<uint32_t>(ed + 16), nf = guest::load<uint32_t>(ed + 20), nn = guest::load<uint32_t>(ed + 24);
			uint32_t aof = guest::load<uint32_t>(ed + 28), aon = guest::load<uint32_t>(ed + 32), aoo = guest::load<uint32_t>(ed + 36);
			for (uint32_t k = 0; k < nf; k++) { uint32_t r = guest::load<uint32_t>(prefBase + aof + 4 * k); if (r) mod->ordinals[ordBase + k] = prefBase + r; }
			for (uint32_t k = 0; k < nn; k++)
			{
				std::string nm = (const char*)(uintptr_t)(prefBase + guest::load<uint32_t>(prefBase + aon + 4 * k));
				uint16_t o = guest::load<uint16_t>(prefBase + aoo + 2 * k);
				mod->exports[nm] = prefBase + guest::load<uint32_t>(prefBase + aof + 4 * o);
			}
		}
		log("module %s at %llx: %zu exports", mod->name.c_str(), (unsigned long long)prefBase, mod->exports.size());
		return true;
	}
	// TLS directory: template [start, end) + zero fill, index variable, callbacks
	uint32_t trva, tsize;
	dir(9, trva, tsize);
	if (trva)
	{
		uint64_t t = prefBase + trva;
		image.tlsStart = guest::load<uint64_t>(t);
		image.tlsEnd = guest::load<uint64_t>(t + 8);
		image.tlsIndexAddr = guest::load<uint64_t>(t + 16);
		image.tlsCallbacks = guest::load<uint64_t>(t + 24);
		image.tlsZeroFill = guest::load<uint32_t>(t + 32);
		if (image.tlsIndexAddr) guest::store<uint32_t>(image.tlsIndexAddr, 0);
	}

	// PEB: BeingDebugged +2, ImageBaseAddress +0x10, ProcessParameters +0x20, ProcessHeap +0x30, NumberOfProcessors +0xb8
	void* peb = mmap(nullptr, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	image.peb = (uint64_t)(uintptr_t)peb;
	guest::store<uint64_t>(image.peb + 0x10, prefBase);
	guest::store<uint32_t>(image.peb + 0xb8, 8);
	return true;
}

uint64_t newTlsBlock()
{
	size_t n = image.tlsEnd - image.tlsStart;
	size_t total = n + image.tlsZeroFill;
	void* b = aligned_alloc(64, (total + 64) & ~63ull);
	memset(b, 0, (total + 64) & ~63ull);
	if (n) memcpy(b, (void*)(uintptr_t)image.tlsStart, n);
	return (uint64_t)(uintptr_t)b;
}

void runTlsCallbacks(CPU* c, uint32_t reason)
{
	if (!image.tlsCallbacks) return;
	for (uint64_t p = image.tlsCallbacks;; p += 8)
	{
		uint64_t cb = guest::load<uint64_t>(p);
		if (!cb) break;
		guestCall(c, cb, {image.base, reason, 0});
	}
}
}
