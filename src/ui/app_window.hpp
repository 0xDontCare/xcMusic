#pragma once

#include <SDL3/SDL.h>

namespace xcm {

class AppWindow {
public:
    AppWindow() = default;
    ~AppWindow();

    AppWindow(const AppWindow&) = delete;
    AppWindow& operator=(const AppWindow&) = delete;

    bool init(const char* title, int width, int height);
    int  run_loop();
    void shutdown();

private:
    void render_frame();

    SDL_Window*   window_     = nullptr;
    SDL_GLContext gl_context_ = nullptr;
    bool          running_    = false;
};

} // namespace xcm
