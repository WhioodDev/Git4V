// Settings sheet (centred over a dim layer): allwrite, AI summaries, UI scale, connection.
#include <cmath>
#include <cstdio>

#include "imgui.h"
#include "imgui_internal.h"  // BringWindowToDisplayFront, GetTopMostAndVisiblePopupModal
#include "misc/cpp/imgui_stdlib.h"
#include "ui/Actions.h"
#include "ui/UiCommon.h"

namespace gitp4 {
namespace ui {

static void Section(const AppState& st, const char* title) {
    ImGui::Dummy(ImVec2(0, Px(6)));
    PushBold(st);
    ImGui::TextColored(pal::TextSecondary, "%s", title);
    PopFont();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddLine(p, ImVec2(p.x + ImGui::GetContentRegionAvail().x, p.y),
                                        ImGui::GetColorU32(pal::BorderSubtle));
    ImGui::Dummy(ImVec2(0, Px(4)));
}

static void InfoRow(const char* key, const std::string& value) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    TextMuted(key);
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(value.empty() ? "-" : value.c_str());
}

void DrawSettingsPanel(AppState& st) {
    if (!st.showSettings) return;
    const bool modalOpen = ImGui::GetTopMostAndVisiblePopupModal() != nullptr;
    // A dropdown (the Interface size combo) is a popup window. If this sheet or the dim layer is
    // raised to the front while it is open, it covers the dropdown and the combo looks dead.
    const bool popupOpen = ImGui::IsPopupOpen(static_cast<ImGuiID>(0), ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    static bool popupWasOpen = false;  // a click that just closed a dropdown must not close the sheet too
    const bool wasOpen = popupWasOpen;
    popupWasOpen = popupOpen;
    if (DimLayer("##settingsdim", !modalOpen && !popupOpen) && !modalOpen && !popupOpen && !wasOpen) {
        st.showSettings = false;
        return;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.45f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::floor(Px(560)), 0), ImGuiCond_Always);
    ImGui::SetNextWindowViewport(vp->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Px(22, 18));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, Px(10));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal::BgElevated);
    ImGui::PushStyleColor(ImGuiCol_Border, pal::BorderStrong);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoMove;
    const bool open = ImGui::Begin("Settings###settings", nullptr, flags);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    if (!open) {
        ImGui::End();
        return;
    }
    if (!modalOpen && !popupOpen) ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    if (ImGui::IsWindowAppearing()) ImGui::SetWindowFocus();

    // header
    ImGui::AlignTextToFramePadding();
    PushBold(st, kFontTitle + 2.0f);
    ImGui::TextUnformatted(ICO_SETTINGS "  Settings");
    PopFont();
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - ImGui::GetFrameHeight()));
    bool close = IconButton("close", ICO_CLOSE, "Close  (Esc)");
    if (!modalOpen && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        close = true;

    Section(st, "Editing files");
    {
        const bool atLatest = st.workspaceAt == 0;  // an old change is read-only
        const bool canChange = st.conn == ConnState::Connected && st.allWriteKnown && atLatest;
        bool allWrite = st.allWrite;
        ImGui::BeginDisabled(!canChange);
        if (CheckboxAccent("Make all files writable (allwrite)", &allWrite)) DoSetAllWrite(st, allWrite);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("%s", canChange ? "Every file in your workspace is writable, like in git. Turning it on also "
                                                "unlocks the files already on disk."
                                              : !atLatest ? "Go back to the latest change to change this."
                                                          : "Connect to Perforce to change this.");
    }

    Section(st, "AI commit summaries");
    ImGui::SetNextItemWidth(Px(360));
    static bool showKey = false;
    ImGui::InputText("##aikey", &st.anthropicApiKey, showKey ? 0 : ImGuiInputTextFlags_Password);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        SaveSettings(st);
        CheckAiKey(st);  // tells right away whether the key works
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(showKey ? "Hide" : "Show")) showKey = !showKey;
    ImGui::SameLine();
    ImGui::BeginDisabled(st.anthropicApiKey.empty() || st.aiKey == AiKeyStatus::Checking);
    if (ImGui::SmallButton("Test")) CheckAiKey(st);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) {
        st.anthropicApiKey.clear();
        st.aiKey = AiKeyStatus::Unknown;
        SaveSettings(st);
    }
    if (st.aiKey == AiKeyStatus::Checking) {
        TextMuted("Testing key...");
    } else if (st.aiKey == AiKeyStatus::Valid) {
        ImGui::TextColored(pal::Accent, "Key works%s%s", st.aiKeyMessage.empty() ? "" : " - ", st.aiKeyMessage.c_str());
    } else if (st.aiKey == AiKeyStatus::Invalid) {
        ImGui::TextColored(ColDeleted(), "Key not valid%s%s", st.aiKeyMessage.empty() ? "" : ": ", st.aiKeyMessage.c_str());
    } else if (st.aiKey == AiKeyStatus::Error) {
        ImGui::TextColored(ColWarn(), "Couldn't test the key: %s", st.aiKeyMessage.c_str());
    }
    PushSmall();
    TextMuted("Get a free key at aistudio.google.com -> Get API key.");
    PopFont();

    Section(st, "Appearance");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Theme");
    ImGui::SameLine(0, Px(12));
    ImGui::SetNextItemWidth(Px(170));
    if (ImGui::BeginCombo("##theme", ThemeName(st.theme))) {
        for (ThemeId t : AllThemes()) {
            const bool selected = t == st.theme;
            if (ImGui::Selectable(ThemeName(t), selected) && !selected) {
                st.theme = t;
                st.themeDirty = true;  // colours are re-applied at the start of the next frame
                SaveSettings(st);
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    static const float kScales[] = {0.90f, 1.00f, 1.10f, 1.25f, 1.50f};
    char cur[32];
    std::snprintf(cur, sizeof(cur), "%d%%", static_cast<int>(std::lround(st.uiScale * 100.0f)));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Interface size");
    ImGui::SameLine(0, Px(12));
    ImGui::SetNextItemWidth(Px(110));
    if (ImGui::BeginCombo("##uiscale", cur)) {
        for (float sc : kScales) {
            char lbl[16];
            std::snprintf(lbl, sizeof(lbl), "%d%%", static_cast<int>(std::lround(sc * 100.0f)));
            const bool selected = std::fabs(sc - st.uiScale) < 0.005f;
            if (ImGui::Selectable(lbl, selected) && !selected) {
                st.uiScale = sc;
                st.themeDirty = true;  // re-applied (fonts + spacing) at the start of the next frame
                SaveSettings(st);
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    if (st.updatesEnabled) {
        Section(st, "Updates");
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(pal::TextMuted, "Git4V %s", CurrentVersion());
        ImGui::SameLine(0, Px(16));
        bool autoUpdate = st.autoUpdate;
        if (CheckboxAccent("Check for updates automatically", &autoUpdate)) {
            st.autoUpdate = autoUpdate;
            SaveSettings(st);
        }
        const bool busy = st.update == UpdateStatus::Checking || st.update == UpdateStatus::Downloading;
        ImGui::BeginDisabled(busy);
        if (st.update == UpdateStatus::Available) {
            if (PrimaryButton(("Update to " + st.updateRelease.tag).c_str())) InstallUpdate(st);
        } else if (ImGui::Button("Check now")) {
            CheckForUpdates(st, false);
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0, Px(12));
        ImGui::AlignTextToFramePadding();
        if (st.update == UpdateStatus::Checking) TextMuted("Checking...");
        else if (st.update == UpdateStatus::Downloading) TextMuted("Downloading...");
        else if (st.update == UpdateStatus::UpToDate) TextMuted("Up to date");
        else if (st.update == UpdateStatus::Failed) ImGui::TextColored(ColDeleted(), "%s", st.updateError.c_str());
    }

    Section(st, "Connection");
    if (st.conn == ConnState::Connected) {
        if (ImGui::BeginTable("conn", 2, ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, Px(100));
            ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);
            InfoRow("Server", st.info.serverAddress);
            if (!st.info.serverVersion.empty()) InfoRow("Version", st.info.serverVersion);
            InfoRow("User", st.info.user);
            InfoRow("Workspace", st.info.client);
            InfoRow("Root", st.info.clientRoot);
            ImGui::EndTable();
        }
    } else {
        TextMuted("Not connected.");
    }
    ImGui::Dummy(ImVec2(0, Px(4)));
    {
        // Overrides for the P4V / `p4 set` environment. Empty = keep using that.
        const float labelW = Px(100);
        auto field = [&](const char* label, const char* id, const char* hint, std::string& value) {
            ImGui::AlignTextToFramePadding();
            TextMuted(label);
            ImGui::SameLine(labelW + ImGui::GetStyle().WindowPadding.x);
            ImGui::SetNextItemWidth(Px(330));
            ImGui::InputTextWithHint(id, hint, &value);
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                value = Trim(value);
                SaveSettings(st);
            }
        };
        field("Server address", "##p4port", "ssl:perforce.example.com:1666 (empty = P4V / p4 set)", st.p4Port);
        field("Workspace", "##p4client", "workspace name (empty = P4V / p4 set)", st.p4Client);
        PushSmall();
        TextMuted("Changes apply when you reconnect.");
        PopFont();
        ImGui::Dummy(ImVec2(0, Px(2)));
    }
    if (ImGui::Button(ICO_REFRESH "  Reconnect")) {
        st.p4Port = Trim(st.p4Port);
        st.p4Client = Trim(st.p4Client);
        SaveSettings(st);
        Connect(st);
    }
    ImGui::SameLine(0, Px(12));
    PushSmall();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(pal::TextMuted, "Settings file: %s", st.settingsPath.c_str());
    PopFont();
    ImGui::End();
    if (close) st.showSettings = false;
}

}  // namespace ui
}  // namespace gitp4
