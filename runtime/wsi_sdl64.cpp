// SDL2 windows for the development runner (DXVK native's SDL2 WSI takes an SDL_Window* as HWND).
#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>

#include <algorithm>
#include <map>
#include <mutex>

#include "rt64.h"
#include "wsi64.h"

namespace wsi
{
namespace
{
std::mutex mu;
std::map<uint64_t, SDL_Window*> windows;
std::map<uint64_t, std::pair<int, int>> sizes;
}

void init()
{
	static std::once_flag once;
	std::call_once(once, [] {
		setenv("DXVK_WSI_DRIVER", "SDL2", 0);
		if (SDL_Init(SDL_INIT_VIDEO) != 0) rt::log("SDL_Init: %s", SDL_GetError());
		else if (SDL_Vulkan_LoadLibrary(nullptr) != 0) rt::log("SDL_Vulkan_LoadLibrary: %s", SDL_GetError());
	});
}

void windowCreated(uint64_t hwnd, int w, int h) { std::lock_guard<std::mutex> l(mu); sizes[hwnd] = {w, h}; }

void* hostWindow(uint64_t hwnd)
{
	init();
	std::lock_guard<std::mutex> l(mu);
	auto it = windows.find(hwnd);
	if (it != windows.end()) return it->second;
	auto sz = sizes.count(hwnd) ? sizes[hwnd] : std::make_pair(1280, 720);
#ifdef __ANDROID__
	// the whole screen (immersive): the surface then matches the size the game was told
	displaySize(sz.first, sz.second);
	uint32_t flags = SDL_WINDOW_VULKAN | SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN;
#else
	uint32_t flags = SDL_WINDOW_VULKAN | SDL_WINDOW_SHOWN;
#endif
	SDL_Window* w = SDL_CreateWindow("The Witcher 3 (lifted)", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, sz.first, sz.second, flags);
	if (!w) rt::log("SDL_CreateWindow: %s", SDL_GetError());
	else rt::log("host window %p for HWND %llx (%dx%d)", (void*)w, (unsigned long long)hwnd, sz.first, sz.second);
	windows[hwnd] = w;
	return w;
}

void displaySize(int& w, int& h)
{
	static int cw = 0, ch = 0;
	if (!cw)
	{
		init();
		SDL_DisplayMode m{};
		if (SDL_GetDesktopDisplayMode(0, &m) == 0 && m.w > 0 && m.h > 0) { cw = std::max(m.w, m.h); ch = std::min(m.w, m.h); }
		else { cw = 1920; ch = 1080; }
#ifndef __ANDROID__
		cw = 1920; ch = 1080;   // development: a window, not the desktop
#endif
		rt::log("display %dx%d", cw, ch);
	}
	w = cw; h = ch;
}

void pump()
{
	SDL_Event e;
	while (SDL_PollEvent(&e)) {}
}
}
