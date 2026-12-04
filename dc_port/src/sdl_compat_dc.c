/*
 * sdl_compat_dc.c - the handful of SDL entry points the shared PC code calls,
 * on KOS timers. No keyboard or mouse on this target: both read as idle.
 */
#include <kos.h>

#include "SDL_timer.h"
#include "SDL_mouse.h"
#include "SDL_scancode.h"

Uint32 SDL_GetTicks(void)                { return (Uint32)(timer_ns_gettime64() / 1000000ULL); }
Uint64 SDL_GetPerformanceCounter(void)   { return (Uint64)timer_ns_gettime64(); }
Uint64 SDL_GetPerformanceFrequency(void) { return 1000000000ULL; }
void   SDL_Delay(Uint32 ms)              { thd_sleep((int)ms); }

static const unsigned char s_zeroKeys[SDL_NUM_SCANCODES] = { 0 };
const unsigned char* g_sdlKeyboardState = s_zeroKeys;

Uint32 SDL_GetMouseState(int* x, int* y)          { if (x) *x = 0; if (y) *y = 0; return 0; }
Uint32 SDL_GetRelativeMouseState(int* x, int* y)  { if (x) *x = 0; if (y) *y = 0; return 0; }
int    SDL_SetRelativeMouseMode(SDL_bool enabled) { (void)enabled; return 0; }
