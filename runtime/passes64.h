#pragma once
#include <cstddef>
#include <cstdint>

// The end of the picture (after the scene): a copy, the brightness, the glow, the colour table, the gamma: five
// full-screen passes over each other's targets, each reading its own pixel of the one before. Here they are held back
// and drawn as one (dxbcfix::fusePasses) when the last comes. If anything else comes instead, those held back are drawn
// as the game asked, before it. terrain64.cpp's handlers call this; everything is on the immediate context.
namespace passes
{
void vertexShader(uint64_t shader, const void* code, size_t n);   // created
void pixelShader(uint64_t shader, const void* code, size_t n);
bool draw(uint64_t ctx, uint32_t vertices, uint32_t first);       // Draw: true: held back or done
void otherDraw(uint64_t ctx);                                     // before any other kind of draw
void dispatch(uint64_t ctx);                                      // before a dispatch
void otherUse(uint64_t ctx);                                      // before what could be anything
void copy(uint64_t ctx, uint64_t to, uint64_t from);              // before a copy of a resource
void clear(uint64_t ctx, uint64_t view);                          // before ClearRenderTargetView
}
