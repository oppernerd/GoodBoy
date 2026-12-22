#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "emulator_core.h"

static bool core_started = false;

SDL_AppResult SDLCALL SDL_AppInit(void**, int, char**)
{
	// GoodBoy already owns a fractional, adaptive host frame deadline.
	// Do not introduce a second rate limiter in SDL's callback loop.
	SDL_SetHintWithPriority(SDL_HINT_MAIN_CALLBACK_RATE, "0", SDL_HINT_OVERRIDE);
	if (core_init() != 0)
		return SDL_APP_FAILURE;

	core_start();
	core_started = true;
	return SDL_APP_CONTINUE;
}

SDL_AppResult SDLCALL SDL_AppIterate(void*)
{
	return core_iterate() ? SDL_APP_CONTINUE : SDL_APP_SUCCESS;
}

SDL_AppResult SDLCALL SDL_AppEvent(void*, SDL_Event* event)
{
	// SDL may deliver an event from another thread. Queue only host
	// input/quit; never execute guest hardware from this callback.
	core_handle_event(*event);
	return SDL_APP_CONTINUE;
}

void SDLCALL SDL_AppQuit(void*, SDL_AppResult)
{
	// SDL also calls this callback when initialisation fails.
	if (core_started)
	{
		core_shutdown();
		core_started = false;
	}
}
