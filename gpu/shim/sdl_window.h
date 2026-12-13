// spartanport: the game window. Created by the VideoOut driver on first open; the
// event pump runs on the port's window thread (see window.cpp).
#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include "common/types.h"

struct SDL_Window;

namespace Frontend {

enum class WindowSystemType : u8 { Headless, Windows, X11, Wayland, Metal };

struct WindowSystemInfo {
    void* display_connection = nullptr;
    void* render_surface = nullptr;
    float render_surface_scale = 1.0f;
    WindowSystemType type = WindowSystemType::Headless;
};

/// The pause key lets go of the mouse lock while the game's pause menu is up; pressing it again or
/// clicking in the window takes it back (any thread).
void ToggleMousePause();

#ifdef __ANDROID__
/// gport: Android has no window and no SDL in the game process: frames reach the app through the
/// AHB swapchain (vk_swapchain_ahb.cpp). This class only carries the output size
/// (SPARTAN_SCREEN_W x SPARTAN_SCREEN_H from the start script, 1920x1080 by default); input comes
/// from the app through the runtime (src/runtime_pad.c), not from window events
/// (window_android.cpp).
class WindowSDL {
public:
    WindowSDL(s32 width, s32 height, const char* title);
    s32 GetWidth() const { return width.load(std::memory_order_relaxed); }
    s32 GetHeight() const { return height.load(std::memory_order_relaxed); }
    bool IsMinimized() const { return false; }
    SDL_Window* GetSDLWindow() const { return nullptr; }
    WindowSystemInfo GetWindowInfo() const { return window_info; }
    bool IsOpen() const { return true; }
    /// No events to pump; true (the app ends the process).
    bool PollEvents();
    /// No keyboard dialog here: the app's IME bridge answers text requests (runtime), so this
    /// answers "cancelled" (2).
    void BeginTextInput(const std::string& initial, const std::string& prompt);
    int PollTextInput(std::string& text);

private:
    std::atomic<s32> width, height;
    WindowSystemInfo window_info{};
};
#else
class WindowSDL {
public:
    WindowSDL(s32 width, s32 height, const char* title);
    ~WindowSDL();
    s32 GetWidth() const { return width.load(std::memory_order_relaxed); }
    s32 GetHeight() const { return height.load(std::memory_order_relaxed); }
    bool IsMinimized() const;
    SDL_Window* GetSDLWindow() const { return window; }
    WindowSystemInfo GetWindowInfo() const { return window_info; }
    bool IsOpen() const { return is_open.load(std::memory_order_relaxed); }
    /// Processes pending window events. Returns false once the user closed the window.
    bool PollEvents();
    /// Keyboard text entry for the system IME dialog; typed text shows in the title bar.
    void BeginTextInput(const std::string& initial, const std::string& prompt);
    /// 0 while typing, 1 confirmed (Enter), 2 cancelled (Escape); text is UTF-8.
    int PollTextInput(std::string& text);

private:
    std::atomic<s32> width, height;
    std::atomic<bool> is_open{true};
    std::atomic<bool> is_minimized{false};
    std::mutex text_mutex;
    bool text_requested{}, text_active{};
    int display_mode = -1; ///< applied SpartanSettings display mode (window thread)
    bool mouse_locked = false; ///< relative mouse mode on (window thread)
    bool cursor_shown = false; ///< the system cursor is visible (window thread)
    void ApplyDisplayMode(int mode);
    int text_state{};
    std::string text, text_prompt, base_title;
    void UpdateTextTitle();
    SDL_Window* window{};
    WindowSystemInfo window_info{};
};
#endif // __ANDROID__

} // namespace Frontend
