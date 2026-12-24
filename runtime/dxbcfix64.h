#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Changes to the game's own compiled shaders (DXBC), made when the game creates them: nothing of the game's code is
// kept here, a shader is recognised by its shape and rewritten. Pure functions, tested against the originals on a
// software Vulkan driver (tests/terrain_test.cpp).
namespace dxbcfix
{
uint64_t hash(const void* p, size_t n);
// The terrain's pixel shader blends the materials of the 4 nearest cells of the control map: 8 to 32 texture samples
// a pixel, though the 4 cells are mostly the same material. Cells that are equal are put together, and a cell that
// has no (or next to no) weight is not sampled. False: another shader.
bool mergeTerrainCells(const std::string& in, std::string& out, float least = 0.04f);
// The sun's shadow mask filters every pixel with 13 (or 27) shadow map samples, though most pixels are wholly lit or
// wholly in shadow. The first samples (the middle and the outermost ones) decide: if they agree, the rest is left out.
// False: another shader.
bool earlyShadowFilter(const std::string& in, std::string& out);
// The terrain's vertex, hull and domain shaders as one vertex shader, for a tessellation factor of 1 (which this
// kind of patch rounds to 2x2 squares). Made from the domain shader; its inputs: POSITION, TESS_PATCH_SIZE,
// TESS_PATCH_BIAS as the original vertex shader's, and TESS_DOMAIN (the place in the patch, 0..1).
// holes: which patches the hull shader drops: false: those with holes, true: those without. False: another shader.
bool terrainVertexShader(const std::string& ds, bool holes, std::string& out);
// The game's sea waves: an inverse FFT of 512x512 in 20 dispatches (for the rows, then for the columns: a bit-reversed
// copy and 9 butterfly passes). Ours does each half in one dispatch of 1 x 256 groups: a group is 2 rows, its threads
// are 64 butterflies of 8 points a row, three rounds through shared memory. In: t0; out: u4 (x: real, y: imaginary part).
// columns: the second half, which also turns the picture (the game's second copy does).
std::string waveTransform(bool columns);
// Full-screen pixel shaders that follow each other, each reading its own pixel of the one before (t0), as one shader.
// The first may read t0 as it likes. Shader i's constants (slot 3) are b<i>, its vertex shader's (slot 3: the scale and
// offset of the texture coordinates) b<4+i>, its textures and samplers 0 and 1 are 2i and 2i+1. At most 4.
// Empty: one of them does something else.
std::string fusePasses(const std::vector<std::string>& shaders, uint32_t width, uint32_t height);
// The mesh for it: the 4 patch corners the game's vertex buffer holds (x, y each) -> vertices (corner, place in the
// patch) and indices: 8 triangles a patch around its centre, as the tessellator makes them.
void terrainGrid(const float corners[8], std::vector<float>& vertices, std::vector<uint16_t>& indices);
}
