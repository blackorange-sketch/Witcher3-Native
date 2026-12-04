// Lifts every test snippet in snips.bin (base 0x10000000, 512 bytes each) and writes tests_gen.inc.
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "../tools/lift64.h"

struct Flat : lift64::Reader
{
	std::vector<uint8_t> d;
	uint64_t base = 0x10000000;
	bool read(uint64_t va, uint8_t* o, size_t n) override
	{
		if (va < base || va + n > base + d.size()) return false;
		for (size_t i = 0; i < n; i++) o[i] = d[va - base + i];
		return true;
	}
	bool isCode(uint64_t va) override { return va >= base && va < base + d.size(); }
	uint64_t imageBase() override { return 0; }
};

int main(int argc, char** argv)
{
	Flat f;
	FILE* in = fopen(argv[1], "rb");
	uint8_t b[4096];
	size_t n;
	while ((n = fread(b, 1, sizeof b, in)) > 0) f.d.insert(f.d.end(), b, b + n);
	fclose(in);
	std::vector<std::string> names;
	if (FILE* nf = fopen(argv[3], "r")) { char line[512]; while (fgets(line, sizeof line, nf)) { std::string s = line; while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back(); names.push_back(s); } fclose(nf); }
	lift64::init();
	int count = (int)(f.d.size() / 512);
	FILE* out = fopen(argv[2], "w");
	fprintf(out, "#define NT %d\n", count);
	std::set<uint64_t> entries;
	for (int i = 0; i < count; i++) entries.insert(0x10000000 + i * 512ull);
	lift64::Options opt;
	opt.funcEntries = &entries;
	int bad = 0;
	for (int i = 0; i < count; i++) fprintf(out, "void f_%llx(CPU*);\n", 0x10000000ull + i * 512);
	for (int i = 0; i < count; i++)
	{
		// "abi:" snippets follow the Win64 convention and are lifted in ABI mode; the rest change any register
		opt.abi = i < (int)names.size() && names[i].compare(0, 4, "abi:") == 0;
		auto r = lift64::liftFunction(f, 0x10000000 + i * 512ull, opt);
		fputs(r.code.c_str(), out);
		for (auto& u : r.unsupported) { fprintf(stderr, "test %d (%s): unsupported %s\n", i, i < (int)names.size() ? names[i].c_str() : "?", u.c_str()); bad++; }
	}
	fprintf(out, "static LiftedFn TESTFN[] = {\n");
	for (int i = 0; i < count; i++) fprintf(out, "\tf_%llx,\n", 0x10000000ull + i * 512);
	fprintf(out, "};\nstatic const char* TESTNAME[] = {\n");
	for (int i = 0; i < count; i++)
	{
		std::string s = i < (int)names.size() ? names[i] : "?", e;
		for (char ch : s) { if (ch == '"' || ch == '\\') e += '\\'; e += ch; }
		fprintf(out, "\t\"%s\",\n", e.c_str());
	}
	fprintf(out, "};\n");
	fclose(out);
	return bad ? 4 : 0;
}
