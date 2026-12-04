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
	std::vector<uint64_t> unresolvedAt;     // their addresses
};

struct Options
{
	const std::set<uint64_t>* funcEntries = nullptr;   // known function starts: jumps to them are tail calls
	bool emit = true;                                  // false: only decode and count (coverage runs)
	// Win64 calling convention: callees keep rbx rbp rsi rdi r12-r15, so calls hand over only the volatile registers
	// (rax rcx rdx r8-r11) and rsp, take back only the volatile ones read afterwards, and ret writes back only those.
	// Off: every call and return hands over all 16 registers (the differential tests, whose snippets ignore the ABI).
	bool abi = true;
};

Result liftFunction(Reader& r, uint64_t entry, const Options& opt);

// Decodes a function's reachable code and reports its direct call targets (no C), for function discovery.
std::vector<uint64_t> directCalls(Reader& r, uint64_t entry, const Options& opt);
// Addresses taken with lea [rip + x] (function pointers handed to callbacks, constructors for array iterators).
std::vector<uint64_t> codeAddressRefs(Reader& r, uint64_t entry, const Options& opt);

void init();
}
