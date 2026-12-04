// Finds the functions of a PE32+ image and lifts them: coverage report, and C output with --emit-dir.
//   lift64_pe <exe> [--emit-dir DIR] [--per-file N] [--report FILE]
// Functions: .pdata entries (primary and chained chunks), the entry point, exports, direct call targets (found by
// decoding, to a fixpoint) and code pointers in the data sections that fall outside every .pdata range (leaf
// functions have no unwind data, virtual ones are only reached through vtables).
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <atomic>
#include <mutex>

#include "lift64.h"

struct PE : lift64::Reader
{
	struct S { uint32_t va, vsize, raw, rsize, flags; char name[9]; };
	std::vector<uint8_t> f;
	std::vector<S> s;
	uint64_t base = 0;
	uint32_t entry = 0, sizeOfImage = 0;
	uint32_t dir[16][2] = {};
	const S* find(uint64_t va) const
	{
		if (va < base) return nullptr;
		uint64_t rva = va - base;
		for (auto& x : s) if (rva >= x.va && rva < x.va + x.vsize) return &x;
		return nullptr;
	}
	bool read(uint64_t va, uint8_t* o, size_t n) override
	{
		auto x = find(va);
		if (!x || va + n > base + x->va + x->vsize) return false;
		uint64_t off = va - base - x->va;
		for (size_t i = 0; i < n; i++) o[i] = off + i < x->rsize ? f[x->raw + off + i] : 0;
		return true;
	}
	bool isCode(uint64_t va) override { auto x = find(va); return x && (x->flags & 0x20000000); }
	uint64_t imageBase() override { return base; }
	template <class T> T rd(size_t o) const { T v; memcpy(&v, &f[o], sizeof v); return v; }
	template <class T> T at(uint64_t va) { T v{}; read(va, (uint8_t*)&v, sizeof v); return v; }
	bool load(const char* p)
	{
		FILE* fp = fopen(p, "rb");
		if (!fp) return false;
		fseek(fp, 0, SEEK_END); f.resize(ftell(fp)); fseek(fp, 0, SEEK_SET);
		if (fread(f.data(), 1, f.size(), fp) != f.size()) return false;
		fclose(fp);
		uint32_t pe = rd<uint32_t>(0x3c);
		if (rd<uint16_t>(pe + 24) != 0x20b) { fprintf(stderr, "not PE32+\n"); return false; }
		uint16_t n = rd<uint16_t>(pe + 6), os = rd<uint16_t>(pe + 20);
		entry = rd<uint32_t>(pe + 24 + 16);
		base = rd<uint64_t>(pe + 24 + 24);
		sizeOfImage = rd<uint32_t>(pe + 24 + 56);
		for (int i = 0; i < 16; i++) { dir[i][0] = rd<uint32_t>(pe + 24 + 112 + i * 8); dir[i][1] = rd<uint32_t>(pe + 24 + 112 + i * 8 + 4); }
		for (int i = 0; i < n; i++)
		{
			size_t o = pe + 24 + os + i * 40;
			S x{};
			memcpy(x.name, &f[o], 8);
			x.vsize = rd<uint32_t>(o + 8); x.va = rd<uint32_t>(o + 12); x.rsize = rd<uint32_t>(o + 16); x.raw = rd<uint32_t>(o + 20); x.flags = rd<uint32_t>(o + 36);
			if (!x.vsize) x.vsize = x.rsize;
			s.push_back(x);
		}
		return true;
	}
};

int main(int argc, char** argv)
{
	if (argc < 2) { fprintf(stderr, "usage: lift64_pe <exe> [--emit-dir DIR] [--per-file N] [--report FILE] [--threads N]\n"); return 1; }
	PE pe;
	if (!pe.load(argv[1])) return 1;
	const char* emitDir = nullptr; const char* report = nullptr;
	// module name for the runtime's table registry: the file name in lower case
	std::string module = argv[1];
	if (size_t k = module.find_last_of("/\\"); k != std::string::npos) module = module.substr(k + 1);
	for (auto& ch : module) ch = (char)tolower((unsigned char)ch);
	int perFile = 400, threads = (int)std::max(1u, std::thread::hardware_concurrency());
	for (int i = 2; i < argc; i++)
	{
		if (!strcmp(argv[i], "--emit-dir") && i + 1 < argc) emitDir = argv[++i];
		else if (!strcmp(argv[i], "--per-file") && i + 1 < argc) perFile = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--report") && i + 1 < argc) report = argv[++i];
		else if (!strcmp(argv[i], "--threads") && i + 1 < argc) threads = atoi(argv[++i]);
	}
	lift64::init();

	// ---- function discovery
	std::set<uint64_t> funcs;
	std::vector<std::pair<uint64_t, uint64_t>> ranges;   // .pdata [begin, end)
	{
		uint32_t rva = pe.dir[3][0], size = pe.dir[3][1];
		for (uint32_t k = 0; k + 12 <= size; k += 12)
		{
			uint32_t b = pe.at<uint32_t>(pe.base + rva + k), e = pe.at<uint32_t>(pe.base + rva + k + 4);
			if (!b) continue;
			funcs.insert(pe.base + b);
			ranges.push_back({pe.base + b, pe.base + e});
		}
	}
	std::sort(ranges.begin(), ranges.end());
	size_t nPdata = funcs.size();
	funcs.insert(pe.base + pe.entry);
	if (pe.dir[0][1])
	{
		uint64_t ed = pe.base + pe.dir[0][0];
		uint32_t nf = pe.at<uint32_t>(ed + 20), aof = pe.at<uint32_t>(ed + 28);
		for (uint32_t k = 0; k < nf; k++) { uint64_t a = pe.base + pe.at<uint32_t>(pe.base + aof + 4 * k); if (pe.isCode(a)) funcs.insert(a); }
	}
	auto insideRange = [&](uint64_t a) {
		auto it = std::upper_bound(ranges.begin(), ranges.end(), std::make_pair(a, UINT64_MAX));
		if (it == ranges.begin()) return false;
		--it;
		return a > it->first && a < it->second;   // strictly inside (not at a start)
	};
	// code pointers in non-code sections, outside every .pdata body
	size_t nPtr = 0;
	for (auto& sec : pe.s)
	{
		if (sec.flags & 0x20000000) continue;
		for (uint32_t off = 0; off + 8 <= std::min(sec.rsize, sec.vsize); off += 8)
		{
			uint64_t v = pe.rd<uint64_t>(sec.raw + off);
			if (pe.isCode(v) && !insideRange(v) && !funcs.count(v)) { funcs.insert(v); nPtr++; }
		}
	}
	// direct call targets, to a fixpoint
	lift64::Options dopt;
	dopt.funcEntries = &funcs;
	size_t nCall = 0, nLea = 0;
	{
		std::vector<uint64_t> todo(funcs.begin(), funcs.end());
		std::set<uint64_t> done;
		while (!todo.empty())
		{
			std::vector<uint64_t> next;
			for (uint64_t f : todo)
			{
				if (!done.insert(f).second) continue;
				for (uint64_t t : lift64::directCalls(pe, f, dopt))
					if (pe.isCode(t) && !funcs.count(t)) { funcs.insert(t); next.push_back(t); nCall++; }
				// code addresses taken in code, outside every .pdata body (leaf functions handed over as pointers)
				for (uint64_t t : lift64::codeAddressRefs(pe, f, dopt))
					if (!insideRange(t) && !funcs.count(t)) { funcs.insert(t); next.push_back(t); nLea++; }
			}
			todo.swap(next);
		}
	}
	fprintf(stderr, "functions: %zu (.pdata %zu, data pointers %zu, call targets %zu, code addresses %zu)\n", funcs.size(), nPdata, nPtr, nCall, nLea);

	// ---- lift
	std::vector<uint64_t> list(funcs.begin(), funcs.end());
	std::vector<lift64::Result> results(list.size());
	std::atomic<size_t> nextIdx{0};
	lift64::Options opt;
	opt.funcEntries = &funcs;
	opt.emit = emitDir != nullptr;
	std::mutex mu;
	// The lifter keeps some caches (flag needs of tail-call targets) in plain maps: one thread when emitting large
	// output is still fast enough; coverage runs use the same path.
	(void)threads;
	for (size_t i = 0; i < list.size(); i++) results[i] = lift64::liftFunction(pe, list[i], opt);

	size_t ins = 0, bad = 0, fnBad = 0, unres = 0;
	std::map<std::string, size_t> byMn;
	for (auto& r : results)
	{
		ins += r.instructions;
		bad += r.unsupported.size();
		if (!r.unsupported.empty()) fnBad++;
		unres += r.unresolvedJumps;
		for (auto& u : r.unsupported)
		{
			size_t sp = u.find(' ');
			std::string m = sp == std::string::npos ? u : u.substr(sp + 1);
			size_t sp2 = m.find(' ');
			byMn[sp2 == std::string::npos ? m : m.substr(0, sp2)]++;
		}
	}
	printf("functions %zu, instructions %zu, unsupported %zu (%.4f%%), functions fully lifted %zu (%.2f%%), unresolved indirect jumps %zu\n",
		list.size(), ins, bad, ins ? 100.0 * bad / ins : 0.0, list.size() - fnBad, 100.0 * (list.size() - fnBad) / list.size(), unres);
	std::vector<std::pair<size_t, std::string>> top;
	for (auto& [m, n] : byMn) top.push_back({n, m});
	std::sort(top.rbegin(), top.rend());
	printf("unsupported by mnemonic:");
	for (size_t k = 0; k < top.size() && k < 60; k++) printf(" %s:%zu", top[k].second.c_str(), top[k].first);
	printf("\n");
	if (report)
	{
		FILE* rf = fopen(report, "w");
		for (auto& r : results) for (auto& u : r.unsupported) fprintf(rf, "%s\n", u.c_str());
		for (auto& r : results) for (uint64_t a : r.unresolvedAt) fprintf(rf, "%llx unresolved indirect jmp\n", (unsigned long long)a);
		fclose(rf);
	}

	if (emitDir)
	{
		// lifted_NNNN.cpp files of perFile functions each, plus the address table and declarations
		std::string d = emitDir;
		{
			std::string decl = "#pragma once\n#include \"lifted64.h\"\n", old;
			char b[64];
			for (uint64_t a : list) { snprintf(b, sizeof b, "void f_%llx(CPU*);\n", (unsigned long long)a); decl += b; }
			std::string path = d + "/lifted_decl.h";
			if (FILE* in = fopen(path.c_str(), "rb")) { fseek(in, 0, SEEK_END); old.resize(ftell(in)); fseek(in, 0, SEEK_SET); if (fread(&old[0], 1, old.size(), in) != old.size()) old.clear(); fclose(in); }
			if (old != decl) { FILE* o = fopen(path.c_str(), "wb"); fwrite(decl.data(), 1, decl.size(), o); fclose(o); }
		}
		// files by address (64 KB of code each): adding or dropping a function changes only its own file, so the
		// objects of the others stay valid between lifter runs
		std::map<uint32_t, std::vector<size_t>> byFile;
		for (size_t i = 0; i < list.size(); i++) byFile[(uint32_t)((list[i] - pe.base) >> 16)].push_back(i);
		int nfiles = 0;
		for (auto& [k, idx] : byFile)
		{
			char name[64];
			snprintf(name, sizeof name, "/lifted_%04x.cpp", k);
			std::string body = "#include \"lifted_decl.h\"\n";
			for (size_t i : idx) body += results[i].code;
			// rewrite only when changed (keeps the file time, so make-style builds skip it)
			std::string path = d + name, old;
			if (FILE* in = fopen(path.c_str(), "rb")) { fseek(in, 0, SEEK_END); old.resize(ftell(in)); fseek(in, 0, SEEK_SET); if (fread(&old[0], 1, old.size(), in) != old.size()) old.clear(); fclose(in); }
			if (old != body) { FILE* o = fopen(path.c_str(), "wb"); fwrite(body.data(), 1, body.size(), o); fclose(o); }
			nfiles++;
		}
		(void)perFile;
		// the address table registers itself with the runtime (several modules: the exe and its lifted DLLs)
		FILE* t = fopen((d + "/lifted_table.cpp").c_str(), "w");
		fprintf(t, "#include \"lifted_decl.h\"\nstatic const LiftedEntry table[] = {\n");
		for (uint64_t a : list) fprintf(t, "\t{0x%llxull, f_%llx},\n", (unsigned long long)a, (unsigned long long)a);
		fprintf(t, "\t{0, nullptr}\n};\n");
		fprintf(t, "void w3_register_table(const char* module, uint64_t base, uint64_t size, const LiftedEntry* t, unsigned long n);\n");
		fprintf(t, "static const bool registered = (w3_register_table(\"%s\", 0x%llxull, 0x%llxull, table, %zu), true);\n", module.c_str(),
			(unsigned long long)pe.base, (unsigned long long)pe.sizeOfImage, list.size());
		fclose(t);
		fprintf(stderr, "emitted %d files\n", nfiles);
	}
	return 0;
}
