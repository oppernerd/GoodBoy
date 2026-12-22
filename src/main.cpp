#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <thread>
#include <system_error>

#include "emulator_core.h"
#include "cart.h"

static std::thread emulation_worker;
static bool host_started = false;

SDL_AppResult SDLCALL SDL_AppInit(void**, int, char**)
{
    // This limits only UI polling, never the emulated clock. Do not spin
    // waiting for frames; the native modal loop is free to redraw as needed.
    SDL_SetHintWithPriority(SDL_HINT_MAIN_CALLBACK_RATE, "120", SDL_HINT_OVERRIDE);
    if (core_init() != 0)
        return SDL_APP_FAILURE;
    host_started = true;
    try
    {
        emulation_worker = std::thread([] {
            core_start();
            while (core_iterate()) {}
            core_shutdown();
        });
    }
    catch (const std::system_error&)
    {
        cart_close(); // Ownership never passed to a worker.
        return SDL_APP_FAILURE;
    }
    return SDL_APP_CONTINUE;
}

SDL_AppResult SDLCALL SDL_AppIterate(void*)
{
    core_present();
    return core_quitting() ? SDL_APP_SUCCESS : SDL_APP_CONTINUE;
}

SDL_AppResult SDLCALL SDL_AppEvent(void*, SDL_Event* event)
{
    // May run on another thread. Only publish host input, expose or quit.
    core_handle_event(*event);
    return SDL_APP_CONTINUE;
}

void SDLCALL SDL_AppQuit(void*, SDL_AppResult)
{
    core_request_quit();
    if (emulation_worker.joinable())
        emulation_worker.join(); // RTC/SRAM/audio/link cleanup finished first.
    if (host_started)
    {
        core_release_host();
        host_started = false;
    }
}
