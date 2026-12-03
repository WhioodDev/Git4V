// The application: owns the backend, the watcher and all UI state. Platform mains
// (Win32+DX11, headless test) create it and call Frame() once per frame between
// ImGui::NewFrame() and ImGui::Render().
#pragma once
#include <memory>

#include "core/IP4Backend.h"

namespace gitp4 {

struct AppState;  // defined by the UI module (src/ui/AppState.h)

class App {
public:
    explicit App(std::unique_ptr<IP4Backend> backend);
    ~App();

    void Init();      // style/fonts already set up by the platform main; starts Connect()
    // Sets the monitor DPI scale ApplyTheme multiplies uiScale by (1.0 = 96 DPI / 100%). Call
    // once before Init() with the starting monitor's scale, and again whenever the platform
    // main gets a DPI-change notification (the window moved to a different-DPI monitor, or the
    // user changed Windows' scaling) - otherwise the UI stays sized for whichever monitor it
    // started on.
    void SetDpiScale(float scale);
    void Frame();     // pumps backend + watcher, draws all windows
    void Shutdown();  // stops watcher, lets queued writes finish (max 60 s), saves settings

    bool WantsQuit() const;
    void EnableUpdates();  // real (non-mock) builds only: check GitHub for new releases
    // Window background (RGBA, what the swap chain is cleared with) and whether the active theme
    // is dark (the platform main uses it for the native title bar).
    void BackgroundColor(float rgba[4]) const;
    bool IsDarkTheme() const;

private:
    std::unique_ptr<IP4Backend> backend_;
    std::unique_ptr<AppState> state_;
};

}  // namespace gitp4
