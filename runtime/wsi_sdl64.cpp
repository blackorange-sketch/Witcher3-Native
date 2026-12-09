// SDL2 windows for the development runner (DXVK native's SDL2 WSI takes an SDL_Window* as HWND).
#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>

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
	SDL_Window* w = SDL_CreateWindow("The Witcher 3 (lifted)", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, sz.first, sz.second, SDL_WINDOW_VULKAN | SDL_WINDOW_SHOWN);
	if (!w) rt::log("SDL_CreateWindow: %s", SDL_GetError());
	else rt::log("host window %p for HWND %llx (%dx%d)", (void*)w, (unsigned long long)hwnd, sz.first, sz.second);
	windows[hwnd] = w;
	return w;
}

void pump()
{
	SDL_Event e;
	while (SDL_PollEvent(&e)) {}
}
}
