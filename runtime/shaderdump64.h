#pragma once
#include <cstdint>
#include "hostcall64.h"

// For the run of the GPU stage test: one frame written down draw by draw, and the game's shaders that draw it
// (w3shaders.log). Without that option nothing here is registered.
namespace shaderdump
{
hostcall::Handler deviceMethod(const char* name);    // nullptr: not of interest
hostcall::Handler contextMethod(const char* name);
void section(int id);          // the next GPU call of this thread is this part of the lighting (w3_skip's ids)
void capture();                // write down the next whole frame
void frameStart();             // a view of the player begins (render thread)
}
namespace rt { bool gpuStageSkips(int id); }   // gpustage64.cpp: is this left out in the frame being drawn?
