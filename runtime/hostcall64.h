#pragma once
#include <cstdint>

#include "cpu64.h"

namespace hostcall
{
using Handler = void (*)(CPU* c, uint64_t addr);
// call into an allowed host library (DXVK); false when addr is no host function we may call
bool tryCall(CPU* c, uint64_t addr);
void addSpecial(uint64_t addr, Handler h);
// float arguments of ID3D11DeviceContext (immediate and deferred contexts)
void registerContext(uint64_t ctx);
}
