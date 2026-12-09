// Import binding. Every imported function gets a stub address (in a reserved, inaccessible block of host memory);
// the IAT holds that address. A lifted `call [iat]` lands in call_target, which finds the host function by address.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct CPU;

namespace imports
{
using HostFn = void (*)(CPU*);

struct Entry
{
	std::string dll, name;   // name is "#<ordinal>" for ordinal imports
	uint64_t stub;           // address in the IAT
	HostFn fn;               // nullptr until implemented (logged as missing)
	uint64_t calls = 0;
	uint64_t user = 0;       // free for the implementation (COM method index, object)
	bool noisy = false;      // very frequent and uninformative: left out of the recent-calls ring
};

extern thread_local Entry* current;   // the entry being dispatched on this thread

void init();
void registerFn(const char* dll, const char* name, HostFn fn);
uint64_t bind(const std::string& dll, const std::string& name);              // stub address for an import
uint64_t addDynamic(const std::string& dll, const std::string& name, HostFn fn, uint64_t user);
uint64_t procAddress(const std::string& dll, const std::string& name);       // GetProcAddress: 0 when not implemented
Entry* lookup(uint64_t stubAddr);
const std::vector<Entry>& all();
}
