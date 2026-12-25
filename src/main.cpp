#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <system_error>

#include "emulator_core.h"
#include "cart.h"
#include "options.h"

namespace
{
    std::thread emulation_worker;
    bool host_started = false;
    std::atomic<bool> worker_started{false};

    // SDL can complete a native dialog on a different thread. Only copy
    // the result here; the cartridge, renderer and worker belong to the
    // main-thread startup state machine.
    enum class selection { pending, selected, cancelled, failed };
    std::mutex dialog_mutex;
    selection dialog_result = selection::pending;
    std::string dialog_path;
    std::string dialog_error;
    constexpr SDL_DialogFileFilter filters[] = {
        {"Game Boy ROMs", "gb;gbc"},
        {"All files", "*"}
    };

    void SDLCALL rom_selected(void*, const char* const* files, int)
    {
        std::lock_guard<std::mutex> lock(dialog_mutex);
        if (!files)
        {
            dialog_error = SDL_GetError();
            dialog_result = selection::failed;
        }
        // SDL's Unix Zenity backend may return { "", nullptr } on
        // cancellation rather than the documented { nullptr }.
        else if (!files[0] || !files[0][0]) dialog_result = selection::cancelled;
        else
        {
            dialog_path = files[0];
            dialog_result = selection::selected;
        }
    }

    bool load_selected_rom(const char* path)
    {
        hardware_request request = hardware_request::automatic;
        if (const char* model = options::get("model"))
            if (!parse_hardware_request(model, request)) return false;
        compatibility_request compatibility = compatibility_request::automatic;
        if (const char* value = options::get("compat"))
            if (!parse_compatibility_request(value, compatibility)) return false;
        if (!cart_load(path, request, compatibility)) return false;
        if (hardware_is_cgb() && (options::get("bgb-listen") || options::get("bgb-connect")))
        {
            std::fprintf(stderr, "BGB networking on CGB hardware is not implemented yet; use -model dmg for a DMG session.\n");
            cart_close();
            return false;
        }
        std::fprintf(stderr, "[Hardware] %s%s (%s selection)\n",
            hardware_model_name(current_hardware_model),
            hardware_is_cgb() && !hardware_native_cgb(cartridge_header->cgb_flag) ? " compatibility mode" : "",
            request == hardware_request::automatic ? "automatic" : "explicit");
        if (compatibility != compatibility_request::automatic)
        {
            std::fprintf(stderr, "[Hardware] compatibility override: %s (boot A=%02X)\n",
                compatibility_request_name(compatibility),
                compatibility == compatibility_request::dmg ? 0x01 : 0x11);
            if ((cartridge_header->cgb_flag & 0xC0) == 0xC0)
                std::fprintf(stderr, "[Hardware] warning: CGB-only cartridge may not run with compatibility forced.\n");
        }
        return true;
    }

    SDL_AppResult start_worker()
    {
        try
        {
            emulation_worker = std::thread([] {
                core_start();
                while (core_iterate()) {}
                core_shutdown();
            });
            worker_started.store(true, std::memory_order_release);
            return SDL_APP_CONTINUE;
        }
        catch (const std::system_error& error)
        {
            std::fprintf(stderr, "Could not start emulation worker: %s\n", error.what());
            return SDL_APP_FAILURE;
        }
    }
}

SDL_AppResult SDLCALL SDL_AppInit(void**, int argc, char** argv)
{
    std::string error;
    if (!options::parse(argc, argv, error))
    {
        std::fprintf(stderr, "%s\n", error.c_str());
        options::print_help();
        return SDL_APP_FAILURE;
    }
    if (options::help_requested())
    {
        options::print_help();
        return SDL_APP_SUCCESS;
    }

    // SDL's argv and dialog filenames are UTF-8. Load a direct path before
    // initializing the host, so bad paths and -help do not open windows.
    const char* rom = options::get("rom");
    if (rom && !load_selected_rom(rom)) return SDL_APP_FAILURE;

    // This limits only UI polling, never the emulated clock.
    SDL_SetHintWithPriority(SDL_HINT_MAIN_CALLBACK_RATE, "120", SDL_HINT_OVERRIDE);
    if (core_init() != 0) return SDL_APP_FAILURE;
    host_started = true;
    if (rom) return start_worker();

    SDL_ShowOpenFileDialog(rom_selected, nullptr, gfx_render_ctx->window,
        filters, int(sizeof(filters)/sizeof(filters[0])), nullptr, false);
    return SDL_APP_CONTINUE;
}

SDL_AppResult SDLCALL SDL_AppIterate(void*)
{
    if (core_quitting()) return SDL_APP_SUCCESS;
    if (!worker_started.load(std::memory_order_acquire))
    {
        selection result;
        std::string path, error;
        {
            std::lock_guard<std::mutex> lock(dialog_mutex);
            result = dialog_result;
            if (result == selection::selected) path = std::move(dialog_path);
            if (result == selection::failed) error = std::move(dialog_error);
            dialog_result = selection::pending;
        }
        if (result == selection::pending) return SDL_APP_CONTINUE;
        if (result == selection::cancelled) return SDL_APP_SUCCESS;
        if (result == selection::failed)
        {
            std::fprintf(stderr, "ROM selection failed: %s\n", error.c_str());
            return SDL_APP_FAILURE;
        }
        if (!load_selected_rom(path.c_str())) return SDL_APP_FAILURE;
        if (core_quitting()) return SDL_APP_SUCCESS;
        return start_worker();
    }
    core_present();
    return core_quitting() ? SDL_APP_SUCCESS : SDL_APP_CONTINUE;
}

SDL_AppResult SDLCALL SDL_AppEvent(void*, SDL_Event* event)
{
    // Events can arrive while a picker is active. Honor quit immediately
    // and retain device discovery for the first core_present(), but do
    // not queue keyboard/controller gameplay input before the worker.
    if (worker_started.load(std::memory_order_acquire) ||
        event->type == SDL_EVENT_GAMEPAD_ADDED ||
        event->type == SDL_EVENT_GAMEPAD_REMOVED ||
        event->type == SDL_EVENT_GAMEPAD_REMAPPED ||
        event->type == SDL_EVENT_WINDOW_FOCUS_GAINED)
        core_handle_event(*event);
    else if (event->type == SDL_EVENT_QUIT || event->type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
        core_request_quit();
    return SDL_APP_CONTINUE;
}

void SDLCALL SDL_AppQuit(void*, SDL_AppResult)
{
    core_request_quit();
    if (emulation_worker.joinable())
        emulation_worker.join(); // RTC/SRAM/audio/link cleanup finished first.
    else if (!cart_rom_path().empty())
        cart_close(); // Cartridge loaded, but no worker took ownership.
    worker_started.store(false, std::memory_order_release);
    if (host_started)
    {
        core_release_host();
        host_started = false;
    }
}
