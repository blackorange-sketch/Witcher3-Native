// x86-64 -> C lifter. Pure library: bytes in, C text out. Derived from RA3-Native's x86-32 lifter (tools/lift.cpp).
#pragma once
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace lift64
{
struct Reader
{
	virtual ~Reader() = default;
	virtual bool read(uint64_t va, uint8_t* out, size_t n) = 0;   // false when va is not mapped
	virtual bool isCode(uint64_t va) = 0;
	virtual uint64_t imageBase() = 0;                             // for RVA jump tables
};

struct Result
{
	std::string code;                       // C source of the function, "f_<va>"
	size_t instructions = 0;
	std::vector<std::string> unsupported;   // "va mnemonic operands", one per unlifted instruction
	std::vector<uint64_t> calls;            // direct call targets (function discovery)
	size_t unresolvedJumps = 0;             // indirect jumps without a recovered table
};

struct Options
{
	const std::set<uint64_t>* funcEntries = nullptr;   // known function starts: jumps to them are tail calls
	bool emit = true;                                  // false: only decode and count (coverage runs)
};

Result liftFunction(Reader& r, uint64_t entry, const Options& opt);

// Decodes a function's reachable code and reports its direct call targets (no C), for function discovery.
std::vector<uint64_t> directCalls(Reader& r, uint64_t entry, const Options& opt);

void init();
}
