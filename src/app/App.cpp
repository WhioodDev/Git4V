#include "app/App.h"

#include "imgui.h"
#include "imgui_internal.h"  // DockBuilder*
#include "mock/MockBackend.h"
#include "ui/Actions.h"
#include "ui/AppState.h"
#include "ui/UiCommon.h"

namespace gitp4 {

App::App(std::unique_ptr<IP4Backend> backend) : backend_(std::move(backend)), state_(std::make_unique<AppState>()) {
    state_->backend = backend_.get();
    // In mock mode the workspace files don't exist on disk: read them from the mock.
    if (IsMockBackend(backend_.get())) {
        IP4Backend* b = backend_.get();
        state_->readLocalFile = [b](const std::string& path, std::string& out) { return MockReadLocalFile(b, path, out); };
        state_->makeWritable = [](const std::string&) { return 0; };
        state_->makeReadOnly = [](const std::vector<std::string>&) { return 0; };
    }
    testhooks::SetCurrent(state_.get());
}

App::~App() {
    if (testhooks::Current() == state_.get()) testhooks::SetCurrent(nullptr);
    if (state_ && state_->watcher) state_->watcher->Stop();
    // Destroy the backend first (joins its worker; no callbacks are delivered after this),
    // then the UI state that the queued callbacks pointed at.
    backend_.reset();
    state_.reset();
}

void App::SetDpiScale(float scale) {
    state_->dpiScale = scale > 0.0f ? scale : 1.0f;
    state_->themeDirty = true;  // re-applied (style + font scale) at the start of the next frame
}

void App::Init() {
    AppState& st = *state_;
    ui::LoadSettings(st);
    ui::ApplyTheme(st);
    ui::LoadFonts(st);
    AppState* s = &st;
    backend_->SetLogSink([s](const LogLine& l) { ui::AddLog(*s, l.kind, l.text); });
    ui::AddLog(st, LogLine::Kind::Info, "Git4V started. Nothing is changed on the server until you click something.");
    ui::Connect(st);  // read-only
}

static void BuildDefaultLayout(ImGuiID dockId, const ImGuiViewport* vp) {
    ImGui::DockBuilderRemoveNode(dockId);
    ImGui::DockBuilderAddNode(dockId, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockId, vp->WorkSize);
    ImGuiID top = 0, bottom = 0, left = 0, right = 0;
    ImGui::DockBuilderSplitNode(dockId, ImGuiDir_Down, 0.18f, &bottom, &top);
    ImGui::DockBuilderSplitNode(top, ImGuiDir_Left, 0.34f, &left, &right);
    ImGui::DockBuilderDockWindow(GITP4_WIN_CHANGES, left);
    ImGui::DockBuilderDockWindow(GITP4_WIN_HISTORY, left);
    ImGui::DockBuilderDockWindow(GITP4_WIN_DIFF, right);
    ImGui::DockBuilderDockWindow(GITP4_WIN_LOG, bottom);
    ImGui::DockBuilderFinish(dockId);
}

void App::Frame() {
    AppState& st = *state_;
    ++st.frame;
    if (st.themeDirty) {
        st.themeDirty = false;
        ui::ApplyTheme(st);
    }
    backend_->Pump();
    ui::Tick(st);
    ui::TickAi(st);
    ui::TickUpdate(st);

    // New errors in the log open it (it starts collapsed behind the status bar toggle).
    size_t errors = 0;
    for (const auto& l : st.log)
        if (l.kind == LogLine::Kind::Error) ++errors;
    if (errors > st.logErrorsSeen) st.showLog = true;
    st.logErrorsSeen = errors;

    ui::HandleGlobalShortcuts(st);

    // Bars first: they shrink the viewport work area the dockspace uses.
    ui::DrawToolbar(st);
    ui::DrawConflictBanner(st);
    ui::DrawStatusBar(st);

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    // "v2": window IDs changed to "###Changes" etc. when the titles got icons; a layout saved by
    // an older build would leave them floating, so start from the new default layout once.
    const ImGuiID dockId = ImGui::GetID("GitP4DockSpace_v2");
    if (ImGui::DockBuilderGetNode(dockId) == nullptr) BuildDefaultLayout(dockId, vp);
    ImGui::DockSpaceOverViewport(dockId, vp, ImGuiDockNodeFlags_NoWindowMenuButton);

    ui::DrawChangesPanel(st);
    ui::DrawHistoryPanel(st);
    ui::DrawDiffPanel(st);
    ui::DrawLogPanel(st);
    ui::DrawSettingsPanel(st);

    // Re-open the remembered tab once connected (the connection card no longer takes focus,
    // and the panels don't overwrite lastTab while this is pending).
    if (st.focusTabPending && st.frame > 2 && st.conn == ConnState::Connected) {
        st.focusTabPending = false;
        ImGui::SetWindowFocus(st.lastTab == "history" ? "###History" : "###Changes");
    }
    if (st.frame > 3 && st.savedTab != st.lastTab) {
        if (!st.savedTab.empty()) ui::SaveSettings(st);
        st.savedTab = st.lastTab;
    }

    ui::DrawConnectionCard(st);
    ui::DrawModals(st);
    ui::DrawToasts(st);
}

void App::Shutdown() {
    if (state_ && state_->watcher) state_->watcher->Stop();
    // Let queued writes (and the follow-up steps of a stash/unstash/commit) finish instead of
    // dropping them when the backend is destroyed. Bounded so a hung server can't block exit.
    if (state_) ui::DrainBeforeExit(*state_, 60000);
    if (state_) ui::SaveSettings(*state_);
}

void App::EnableUpdates() {
    if (state_) state_->updatesEnabled = true;
}

bool App::WantsQuit() const { return state_ && state_->wantsQuit; }

void App::BackgroundColor(float rgba[4]) const {
    rgba[0] = ui::pal::BgApp.x;
    rgba[1] = ui::pal::BgApp.y;
    rgba[2] = ui::pal::BgApp.z;
    rgba[3] = 1.0f;
}

bool App::IsDarkTheme() const { return !state_ || ui::ThemeIsDark(state_->theme); }

}  // namespace gitp4
