#pragma once
#include <cstdint>
#include "hostcall64.h"

// The ground, the costliest thing the GPU draws, made cheaper (the launcher's LIGHT SHADERS): its pixel shader samples
// a material once instead of up to 4 times (dxbcfix64.h), and with TESSELLATION OFF it is drawn without the
// tessellation stages, which also kept the GPU out of its tile memory for the whole pass. The same option covers the
// sun's shadow mask (dxbcfix64.h: earlyShadowFilter) and the sea's waves, computed in 2 dispatches instead of 20 (waveTransform), and the last
// full-screen passes drawn as one (passes64.h).
namespace terrain
{
hostcall::Handler deviceMethod(const char* name);    // nullptr: not of interest
hostcall::Handler contextMethod(const char* name);
void chain(uint64_t addr, hostcall::Handler next);   // the handler of the same method to go through (shaderdump64)
}
