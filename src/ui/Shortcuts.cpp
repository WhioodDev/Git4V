// Global keyboard shortcuts. Only calls existing actions (src/ui/Actions.h); list-level
// shortcuts (Space, arrows, Delete...) live in ChangesPanel.cpp, modal Enter/Esc in Modals.cpp.
#include "imgui.h"
#include "ui/Actions.h"
#include "ui/UiCommon.h"

namespace gitp4 {
namespace ui {

bool CanCommitNow(const AppState& st) {
    return st.conn == ConnState::Connected && !StagedKeys(st).empty() && !Trim(st.summary).empty() && !st.committing &&
           st.stagingChange > 0;
}

void HandleGlobalShortcuts(AppState& st) {
    const ImGuiInputFlags global = ImGuiInputFlags_RouteGlobal;
    // Things that are fine any time (also while disconnected).
    if (st.modal == ModalKind::None) {
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Comma, global)) st.showSettings = !st.showSettings;
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_GraveAccent, global)) st.showLog = !st.showLog;
    }
    if (st.modal != ModalKind::None || st.showSettings || st.conn != ConnState::Connected) return;

    // Works while typing the commit message.
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Enter, global | ImGuiInputFlags_RouteOverActive) ||
        ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_KeypadEnter, global | ImGuiInputFlags_RouteOverActive)) {
        if (CanCommitNow(st)) RequestCommit(st);
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_R, global) || ImGui::Shortcut(ImGuiKey_F5, global))
        RequestRefresh(st, kRefreshAll);
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_P, global)) RequestPull(st);
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_1, global)) ImGui::SetWindowFocus("###Changes");
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_2, global)) ImGui::SetWindowFocus("###History");
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_F, global)) {
        ImGui::SetWindowFocus("###Changes");
        st.focusFilter = true;
    }
}

}  // namespace ui
}  // namespace gitp4
