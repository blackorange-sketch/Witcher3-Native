// Host windows for the game's HWNDs (what DXVK's WSI presents into). Development: SDL2 windows; Android: the surface.
#pragma once
#include <cstdint>

namespace wsi
{
void init();
void* hostWindow(uint64_t hwnd);           // created on first use, sized like the guest window
void windowCreated(uint64_t hwnd, int w, int h);
void pump();                               // host events (from PeekMessage)
void displaySize(int& w, int& h);           // the screen in landscape (what the game sees as its monitor)
}
