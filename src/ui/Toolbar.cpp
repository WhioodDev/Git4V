// Top toolbar, conflict banner, bottom status bar, toasts and the connection card.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include <cstdlib>
#include <cfloat>
#include "imgui.h"
#include "imgui_internal.h"  // BeginViewportSideBar, BringWindowToDisplayFront
#include "misc/cpp/imgui_stdlib.h"
#include "ui/Actions.h"
#include "ui/UiCommon.h"

namespace gitp4 {
namespace ui {

static const ImGuiWindowFlags kBarFlags =
    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse;

static void HLine(ImVec2 a, float w, ImVec4 col) {
    ImGui::GetWindowDrawList()->AddLine(a, ImVec2(a.x + w, a.y), ImGui::GetColorU32(col));
}

// Muted caption over a semibold value ("Workspace" / client name). Returns true when clicked.
static bool ContextBlock(const AppState& st, const char* id, const char* caption, const char* icon, const char* value,
                         bool chevron) {
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    PushSmall(12.0f);
    const float capH = ImGui::GetTextLineHeight();
    const float capW = ImGui::CalcTextSize(caption).x;
    PopFont();
    PushBold(st);
    const std::string v = std::string(icon) + "  " + value + (chevron ? "  " ICO_CHEVRON_DOWN : "");
    const ImVec2 vs = ImGui::CalcTextSize(v.c_str());
    PopFont();
    const float w = std::max(capW, vs.x) + Px(12);
    const float h = capH + vs.y + Px(2);
    const bool clicked = ImGui::InvisibleButton("##ctx", ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hovered) dl->AddRectFilled(ImVec2(p.x - Px(6), p.y - Px(3)), ImVec2(p.x + w, p.y + h + Px(3)),
                                   ImGui::GetColorU32(pal::BgHover), Px(6));
    PushSmall(12.0f);
    dl->AddText(p, ImGui::GetColorU32(pal::TextMuted), caption);
    PopFont();
    PushBold(st);
    dl->AddText(ImVec2(p.x, p.y + capH + Px(2)), ImGui::GetColorU32(pal::TextPrimary), v.c_str());
    PopFont();
    ImGui::PopID();
    return clicked;
}

void DrawToolbar(AppState& st) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    const float h = std::floor(Px(48));
    const float frameH = ImGui::GetFrameHeight();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal::BgApp);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(14), std::floor((h - frameH) * 0.5f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    if (ImGui::BeginViewportSideBar("##toolbar", vp, ImGuiDir_Up, h, kBarFlags)) {
        const ImVec2 wp = ImGui::GetWindowPos();
        HLine(ImVec2(wp.x, wp.y + h - 1.0f), ImGui::GetWindowWidth(), pal::BorderSubtle);
        const bool connected = st.conn == ConnState::Connected;

        // context: workspace + server
        const float baseY = ImGui::GetCursorPosY();
        const float ctxH = ImGui::GetFontSize() * 2.0f + Px(4);
        ImGui::SetCursorPosY(std::floor((h - ctxH) * 0.5f));
        const std::string client = st.info.client.empty() ? std::string("No workspace") : st.info.client;
        if (ContextBlock(st, "ws", "Workspace", ICO_BRANCH, client.c_str(), true)) ImGui::OpenPopup("##wsinfo");
        ImGui::SetItemTooltip("Workspace details");
        ImGui::SameLine(0, Px(16));
        ImGui::SetCursorPosY(std::floor((h - ctxH) * 0.5f));
        const std::string server = st.info.serverAddress.empty() ? std::string("-") : st.info.serverAddress;
        ContextBlock(st, "srv", "Server", ICO_SERVER, server.c_str(), false);
        ImGui::SetItemTooltip("%s", st.info.serverVersion.empty() ? server.c_str() : st.info.serverVersion.c_str());
        if (ImGui::BeginPopup("##wsinfo")) {
            ImGui::TextDisabled("Workspace");
            ImGui::Text("%s  %s", ICO_BRANCH, client.c_str());
            if (!st.info.clientRoot.empty()) ImGui::TextColored(pal::TextSecondary, "%s  %s", ICO_EXPLORER, st.info.clientRoot.c_str());
            if (!st.info.user.empty()) ImGui::TextColored(pal::TextSecondary, "%s  %s", ICO_USER, st.info.user.c_str());
            ImGui::Separator();
            if (ImGui::MenuItem(ICO_SETTINGS "  Settings...")) st.showSettings = true;
            TooltipWithShortcut("Open the settings", "Ctrl+,");
            if (ImGui::MenuItem(ICO_REFRESH "  Reconnect")) Connect(st);
            ImGui::EndPopup();
        }

        // divider
        ImGui::SameLine(0, Px(16));
        {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, wp.y + Px(12)), ImVec2(p.x, wp.y + h - Px(12)),
                                                ImGui::GetColorU32(pal::BorderStrong));
            ImGui::Dummy(ImVec2(1, 1));
        }
        ImGui::SameLine(0, Px(16));
        ImGui::SetCursorPosY(baseY);

        ImGui::BeginDisabled(!connected);
        const size_t incoming = st.incoming.size();
        const bool pullPressed = incoming > 0 ? PrimaryButton(ICO_PULL "  Pull###pull") : ImGui::Button(ICO_PULL "  Pull###pull");
        if (incoming > 0) {
            // count badge on the button's top-right corner
            const ImVec2 mx = ImGui::GetItemRectMax(), mn = ImGui::GetItemRectMin();
            char buf[16];
            std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(incoming));
            PushSmall(11.0f);
            const ImVec2 ts = ImGui::CalcTextSize(buf);
            const float bh = ImGui::GetFontSize() + Px(4), bw = std::max(bh, ts.x + Px(8));
            const ImVec2 bp(mx.x - bw * 0.6f, mn.y - bh * 0.35f);
            ImDrawList* fg = ImGui::GetWindowDrawList();
            fg->AddRectFilled(bp, ImVec2(bp.x + bw, bp.y + bh), ImGui::GetColorU32(pal::Danger), bh * 0.5f);
            fg->AddText(ImVec2(bp.x + (bw - ts.x) * 0.5f, bp.y + (bh - ts.y) * 0.5f), ImGui::GetColorU32(pal::OnAccent), buf);
            PopFont();
        }
        if (pullPressed) RequestPull(st);
        if (incoming > 0) {
            char tip[160];
            std::snprintf(tip, sizeof(tip), "Get the latest files from the server (p4 sync).\n%s newer on the server.",
                          Plural(incoming, "file is", "files are").c_str());
            TooltipWithShortcut(tip, "Ctrl+Shift+P");
        } else {
            TooltipWithShortcut("Get the latest files from the server (p4 sync).", "Ctrl+Shift+P");
        }
        ImGui::SameLine();
        ImGui::SetCursorPosY(baseY);  // SameLine() snaps back to the context block's line Y
        if (ImGui::Button(ICO_REFRESH "  Refresh")) RequestRefresh(st, kRefreshAll);
        TooltipWithShortcut("Re-scan opened files and the workspace for changes (p4 opened, p4 reconcile -n, p4 sync -n).",
                            "Ctrl+R / F5");
        ImGui::SameLine();
        ImGui::SetCursorPosY(baseY);
        if (ImGui::Button(ICO_STASH "  Stash")) RequestStash(st);
        ImGui::SetItemTooltip("Put the staged files away: shelve them on the server and revert them locally.");
        ImGui::SameLine();
        ImGui::SetCursorPosY(baseY);
        const bool canUnstash = HasStash(st);
        ImGui::BeginDisabled(!canUnstash);
        if (ImGui::Button(ICO_UNSTASH "  Unstash")) RequestUnstash(st);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip(canUnstash ? "Bring back the stashed files (p4 unshelve) into Staged." : "Nothing stashed.");
        ImGui::EndDisabled();

        if (st.update == UpdateStatus::Available || st.update == UpdateStatus::Downloading) {
            ImGui::SameLine(0, Px(16));
            ImGui::SetCursorPosY(baseY);
            ImGui::BeginDisabled(st.update == UpdateStatus::Downloading);
            if (PrimaryButton(st.update == UpdateStatus::Downloading ? "Updating...###upd"
                                                                    : ("Update to " + st.updateRelease.tag + "###upd").c_str()))
                InstallUpdate(st);
            ImGui::EndDisabled();
        }

        // right side: busy spinner + settings
        const float spinW = ImGui::GetFontSize();
        const float right = ImGui::GetWindowContentRegionMax().x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), right - frameH - spinW - Px(12)));
        if (st.backend && st.backend->Busy()) {
            ImGui::SetCursorPosY(baseY + (frameH - spinW) * 0.5f);
            Spinner(spinW * 0.5f, 2.0f);
            ImGui::SetItemTooltip("Perforce is working...");
        } else {
            ImGui::Dummy(ImVec2(spinW, 1));
        }
        ImGui::SameLine(0, Px(12));
        ImGui::SetCursorPosY(baseY);
        if (IconButton("settings", ICO_SETTINGS, "Settings  (Ctrl+,)")) st.showSettings = !st.showSettings;
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

// "exclusive file already opened by jan.devries@JAN-LAPTOP" -> "jan.devries"
static std::string WhoFromReason(const std::string& reason) {
    size_t by = reason.rfind(" by ");
    if (by == std::string::npos) return "";
    std::string who = reason.substr(by + 4);
    size_t at = who.find('@');
    if (at != std::string::npos) who.resize(at);
    size_t sp = who.find_first_of(" \t\r\n");
    if (sp != std::string::npos) who.resize(sp);
    return who;
}

static const UiFile* RowForPath(const AppState& st, const std::string& path) {
    const std::string n = NormPath(path);
    for (const auto& r : st.rows)
        if (NormPath(r.e.localPath) == n || NormPath(r.e.depotPath) == n) return &r;
    return nullptr;
}

void DrawConflictBanner(AppState& st) {
    if (st.conflicts.empty()) return;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    const size_t shown = std::min<size_t>(st.conflicts.size(), 2);
    const bool more = st.conflicts.size() > shown;
    const float lineH = ImGui::GetFrameHeight() + Px(4);
    const float padY = Px(8);
    const float h = std::floor(lineH * static_cast<float>(shown + (more ? 1 : 0)) + padY * 2.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal::DangerBannerBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(16), padY));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Px(8), Px(4)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    if (ImGui::BeginViewportSideBar("##conflicts", vp, ImGuiDir_Up, h, kBarFlags)) {
        const ImVec2 wp = ImGui::GetWindowPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(wp, ImVec2(wp.x + Px(3), wp.y + h), ImGui::GetColorU32(pal::Danger));
        HLine(ImVec2(wp.x, wp.y + h - 1.0f), ImGui::GetWindowWidth(), WithAlpha(pal::Danger, 0.35f));
        int remove = -1;
        for (size_t i = 0; i < shown; ++i) {
            const ConflictBanner& c = st.conflicts[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(pal::Danger, ICO_LOCK "  Locked");
            ImGui::SameLine(0, Px(10));
            PushBold(st);
            ImGui::TextUnformatted(FileName(c.path).c_str());
            PopFont();
            ImGui::SetItemTooltip("%s", c.path.c_str());
            ImGui::SameLine(0, Px(6));
            const std::string who = WhoFromReason(c.reason);
            const std::string msg = who.empty() ? "can't be checked out: " + c.reason + ". Your edits can't be merged."
                                                : "is checked out by " + who + ". Your edits can't be merged - talk to them first.";
            ImGui::TextColored(pal::TextSecondary, "%s", msg.c_str());
            ImGui::SetItemTooltip("%s\n%s\n\nThis is an exclusive (+l) file: only one person may have it checked out.\n"
                                  "Talk to them before you keep working on it, or copy your version somewhere safe.",
                                  c.path.c_str(), c.reason.c_str());
            // right-aligned actions
            const float closeW = ImGui::GetFrameHeight();
            const float showW = ImGui::CalcTextSize("Show file").x + ImGui::GetStyle().FramePadding.x * 2.0f;
            ImGui::SameLine(std::max(ImGui::GetCursorPosX(),
                                     ImGui::GetWindowContentRegionMax().x - showW - closeW - Px(8)));
            const UiFile* row = RowForPath(st, c.path);
            ImGui::BeginDisabled(row == nullptr);
            ImGui::PushStyleColor(ImGuiCol_Button, WithAlpha(pal::Danger, 0.14f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, WithAlpha(pal::Danger, 0.26f));
            ImGui::PushStyleColor(ImGuiCol_Border, WithAlpha(pal::Danger, 0.0f));
            if (ImGui::Button("Show file") && row) {
                const std::string key = row->key;
                st.selected = {key};
                st.anchorKey = key;
                SelectWorkspaceFile(st, key);
                ImGui::SetWindowFocus("###Changes");
            }
            ImGui::PopStyleColor(3);
            ImGui::EndDisabled();
            ImGui::SameLine(0, Px(8));
            if (IconButton("dismiss", ICO_CLOSE, "Dismiss")) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        if (more) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(pal::TextSecondary, "+%d more locked %s", static_cast<int>(st.conflicts.size() - shown),
                               st.conflicts.size() - shown == 1 ? "file" : "files");
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
            if (ImGui::SmallButton("Dismiss all")) remove = -2;
            ImGui::PopStyleColor(2);
        }
        if (remove == -2) st.conflicts.clear();
        else if (remove >= 0) st.conflicts.erase(st.conflicts.begin() + remove);
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
}

static std::string CurrentCommand(const AppState& st) {
    for (auto it = st.log.rbegin(); it != st.log.rend(); ++it)
        if (it->kind == LogLine::Kind::Command) return it->text;
    return "working...";
}

void DrawStatusBar(AppState& st) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    const float h = std::floor(Px(26));
    PushSmall();
    const float textH = ImGui::GetTextLineHeight();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(12), std::floor((h - textH) * 0.5f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Px(16), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal::BgApp);
    if (ImGui::BeginViewportSideBar("##statusbar", vp, ImGuiDir_Down, h, kBarFlags)) {
        const ImVec2 wp = ImGui::GetWindowPos();
        HLine(wp, ImGui::GetWindowWidth(), pal::BorderSubtle);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        // connection dot
        const ImVec4 dot = st.conn == ConnState::Connected ? pal::Success
                           : st.conn == ConnState::Connecting ? pal::Warn
                                                              : pal::Danger;
        {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float r = Px(3.5f);
            dl->AddCircleFilled(ImVec2(p.x + r, p.y + textH * 0.5f), r, ImGui::GetColorU32(dot));
            ImGui::Dummy(ImVec2(r * 2.0f, textH));
            ImGui::SameLine(0, Px(8));
        }
        switch (st.conn) {
            case ConnState::Connecting: ImGui::TextColored(pal::TextSecondary, "Connecting..."); break;
            case ConnState::Failed:
                ImGui::TextColored(pal::TextSecondary, st.info.serverAddress.empty() || st.info.loggedIn
                                                           ? "Not connected" : "Not logged in");
                break;
            case ConnState::Connected:
                ImGui::TextColored(pal::TextSecondary, "%s @ %s", st.info.user.c_str(), st.info.client.c_str());
                ImGui::SameLine();
                ImGui::TextColored(pal::TextMuted, "%s  %s", ICO_SERVER, st.info.serverAddress.c_str());
                if (st.stagingChange > 0) {
                    ImGui::SameLine();
                    ImGui::TextColored(pal::TextMuted, "staging CL %d", st.stagingChange);
                    ImGui::SetItemTooltip("Staged files live in pending changelist %d (\"[GitP4 staging]\").",
                                          st.stagingChange);
                }
                if (st.autoCheckout) {
                    ImGui::SameLine();
                    const bool watching = st.watcher && st.watcher->Running();
                    if (watching) ImGui::TextColored(pal::TextMuted, "%s  auto-checkout on", ICO_CHECK);
                    else ImGui::TextColored(pal::Warn, "%s  auto-checkout inactive", ICO_WARN);
                }
                break;
        }

        // right: busy + log toggle
        size_t errors = 0;
        for (const auto& l : st.log)
            if (l.kind == LogLine::Kind::Error) ++errors;
        const char* logLabel = st.showLog ? ICO_LOG "  Hide log" : ICO_LOG "  Log";
        const float logW = ImGui::CalcTextSize(logLabel).x + Px(12);
        const bool busy = st.backend && st.backend->Busy();
        std::string cmd = busy ? CurrentCommand(st) : std::string();
        if (cmd.size() > 60) cmd = cmd.substr(0, 57) + "...";
        const float cmdW = busy ? ImGui::CalcTextSize(cmd.c_str()).x + textH + Px(8) : 0.0f;
        const float right = ImGui::GetWindowContentRegionMax().x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), right - logW - cmdW - (busy ? Px(16) : 0.0f)));
        if (busy) {
            Spinner(textH * 0.45f, 1.5f);
            ImGui::SameLine(0, Px(8));
            ImGui::TextColored(pal::TextMuted, "%s", cmd.c_str());
            ImGui::SameLine();
        }
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(6), 0));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, st.showLog ? pal::TextPrimary : pal::TextSecondary);
        if (ImGui::Button(logLabel, ImVec2(0, textH))) st.showLog = !st.showLog;
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar();
        TooltipWithShortcut(errors ? "Show / hide the Perforce command log (it has errors)"
                                   : "Show / hide the Perforce command log", "Ctrl+`");
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
    PopFont();
}

void DrawToasts(AppState& st) {
    if (st.toasts.empty()) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float dt = ImGui::GetIO().DeltaTime;
    float y = vp->WorkPos.y + vp->WorkSize.y - Px(16);
    const bool modalOpen = ImGui::GetTopMostAndVisiblePopupModal() != nullptr;
    int errorRank = 0;
    for (size_t i = st.toasts.size(); i-- > 0;) {
        Toast& t = st.toasts[i];
        t.age += dt;
        // The two newest errors stay until dismissed (Tick() would otherwise expire them).
        if (t.error && !t.dismissed && errorRank++ < 2) t.timeLeft = std::max(t.timeLeft, 1.05f);
        if (t.dismissed) t.timeLeft = std::min(t.timeLeft, 0.25f);
        const float alpha = std::clamp(std::min(t.timeLeft, t.age * 5.0f), 0.0f, 1.0f);
        ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - Px(16), y), ImGuiCond_Always, ImVec2(1.0f, 1.0f));
        ImGui::SetNextWindowViewport(vp->ID);
        ImGui::SetNextWindowSizeConstraints(ImVec2(Px(220), 0), ImVec2(Px(360), FLT_MAX));
        ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                 ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
        if (!t.error) flags |= ImGuiWindowFlags_NoInputs;
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Px(14, 10));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, Px(8));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, pal::BgElevated);
        ImGui::PushStyleColor(ImGuiCol_Border, t.error ? WithAlpha(pal::Danger, 0.8f) : pal::BorderStrong);
        char name[32];
        std::snprintf(name, sizeof(name), "##toast%d", static_cast<int>(i));
        if (ImGui::Begin(name, nullptr, flags)) {
            if (!modalOpen) ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
            ImGui::TextColored(t.error ? pal::Danger : pal::Success, "%s", t.error ? ICO_ERROR : ICO_SUCCESS);
            ImGui::SameLine(0, Px(10));
            ImGui::BeginGroup();
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + Px(290));
            ImGui::TextUnformatted(t.text.c_str());
            ImGui::PopTextWrapPos();
            if (t.error) {
                ImGui::PushID(name);
                PushSmall();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_Text, pal::Accent);
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, Px(2)));
                if (ImGui::Button("Show log")) {
                    st.showLog = true;
                    st.logScrollToBottom = true;
                    ImGui::SetWindowFocus("###Log");
                }
                ImGui::SameLine(0, Px(14));
                ImGui::PushStyleColor(ImGuiCol_Text, pal::TextSecondary);
                if (ImGui::Button("Dismiss")) t.dismissed = true;
                ImGui::PopStyleColor();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(3);
                PopFont();
                ImGui::PopID();
            }
            ImGui::EndGroup();
            y -= ImGui::GetWindowHeight() + Px(8);
        }
        ImGui::End();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
    }
}

// Which part of the connection is missing: 1 = server, 2 = login, 3 = workspace, 0 = something else.
static int SetupStep(const AppState& st) {
    if (st.info.serverAddress.empty()) return 1;
    if (!st.info.loggedIn) return 2;
    if (!st.info.clientValid) return 3;
    return 0;
}

static void StepRow(const AppState& st, int n, const char* label, int current) {
    const bool done = current == 0 || n < current;
    const bool now = n == current;
    const float x0 = ImGui::GetCursorPosX();  // SameLine(offset) is from the window edge, not the padding
    ImGui::PushStyleColor(ImGuiCol_Text, done ? pal::Accent : now ? pal::TextPrimary : pal::TextMuted);
    ImGui::Text("%s", done ? ICO_CHECK : (n == 1 ? "1" : n == 2 ? "2" : "3"));
    ImGui::PopStyleColor();
    ImGui::SameLine(x0 + Px(26));
    if (now) PushBold(st);
    ImGui::PushStyleColor(ImGuiCol_Text, now ? pal::TextPrimary : done ? pal::TextSecondary : pal::TextMuted);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    if (now) PopFont();
}

static void Wrapped(const char* text, const ImVec4& col) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
}

static std::string ThisComputerName() {
    const char* n = std::getenv("COMPUTERNAME");
    if (!n) n = std::getenv("HOSTNAME");
    return n ? std::string(n) : std::string();
}

void DrawConnectionCard(AppState& st) {
    if (st.conn == ConnState::Connected) return;
    const bool modalOpen = ImGui::GetTopMostAndVisiblePopupModal() != nullptr;
    DimLayer("##conndim", !modalOpen);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.42f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(Px(500), 0), ImGuiCond_Always);
    ImGui::SetNextWindowViewport(vp->ID);
    // NoFocusOnAppearing + NoNav: the card must not steal focus from the remembered tab.
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Px(24, 20));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, Px(10));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal::BgElevated);
    ImGui::PushStyleColor(ImGuiCol_Border, pal::BorderStrong);
    if (ImGui::Begin("##conncard", nullptr, flags)) {
        if (!modalOpen) ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        if (st.conn == ConnState::Connecting) {
            Spinner(ImGui::GetFontSize() * 0.55f, 2.5f);
            ImGui::SameLine(0, Px(12));
            PushBold(st);
            ImGui::TextUnformatted("Connecting to Perforce...");
            PopFont();
            TextMuted("Reading your P4PORT / P4USER / P4CLIENT settings.");
        } else {
            const int step = SetupStep(st);
            // The boxes start with what Settings already holds (or what the server told us).
            if (!st.setupInit) {
                st.setupInit = true;
                st.setupPort = st.p4Port;
                st.setupClient = st.p4Client;
            }
            ImGui::PushFont(nullptr, 28.0f);
            ImGui::TextColored(step == 2 ? pal::Warn : pal::Accent, ICO_DISCONNECTED);
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0, Px(2)));
            PushBold(st, kFontTitle + 2.0f);
            ImGui::TextUnformatted(step == 0 ? "Can't reach Perforce" : "Let's connect to Perforce");
            PopFont();
            if (step != 0) {
                ImGui::Dummy(ImVec2(0, Px(4)));
                StepRow(st, 1, "Server", step);
                StepRow(st, 2, "Log in", step);
                StepRow(st, 3, "Workspace", step);
                ImGui::Dummy(ImVec2(0, Px(6)));
                ImGui::Separator();
                ImGui::Dummy(ImVec2(0, Px(6)));
            }

            if (step == 1) {
                Wrapped("Which Perforce server do you use? In P4V it's the Server box under Connection > Open Connection.",
                        pal::TextSecondary);
                ImGui::Dummy(ImVec2(0, Px(4)));
                ImGui::SetNextItemWidth(-1);
                const bool enter = ImGui::InputTextWithHint("##setupport", "ssl:perforce.example.com:1666", &st.setupPort,
                                                            ImGuiInputTextFlags_EnterReturnsTrue);
                ImGui::Dummy(ImVec2(0, Px(4)));
                ImGui::BeginDisabled(Trim(st.setupPort).empty());
                if (PrimaryButton(ICO_REFRESH "  Connect", ImVec2(Px(130), 0)) || (enter && !Trim(st.setupPort).empty())) {
                    st.p4Port = Trim(st.setupPort);
                    st.setupTried = true;
                    SaveSettings(st);
                    Connect(st);
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (ImGui::Button("Use P4V settings")) {
                    st.p4Port.clear();
                    st.setupPort.clear();
                    st.setupTried = true;
                    SaveSettings(st);
                    Connect(st);
                }
                if (st.setupTried && st.conn == ConnState::Failed && !st.connError.empty()) {
                    ImGui::Dummy(ImVec2(0, Px(6)));
                    Wrapped(FirstLine(st.connError).c_str(), pal::Danger);
                }
            } else if (step == 2) {
                ImGui::Text("Connected to %s", st.info.serverAddress.c_str());
                ImGui::Dummy(ImVec2(0, Px(2)));
                Wrapped("Now log in. Git4V never asks for your password: log in with P4V, or run the command below in a "
                        "terminal, then click Retry.", pal::TextSecondary);
                ImGui::Dummy(ImVec2(0, Px(6)));
                if (PrimaryButton(ICO_REFRESH "  Retry", ImVec2(Px(110), 0))) Connect(st);
                ImGui::SameLine();
                if (ImGui::Button(ICO_COPY "  Copy p4 login command")) {
                    std::string cmd = "p4";
                    if (!st.info.serverAddress.empty()) cmd += " -p " + st.info.serverAddress;
                    if (!st.info.user.empty()) cmd += " -u " + st.info.user;
                    cmd += " login";
                    ImGui::SetClipboardText(cmd.c_str());
                    ShowToast(st, "Copied: " + cmd);
                }
            } else if (step == 3) {
                LoadWorkspaces(st);
                if (!st.info.client.empty() && st.info.client != "*unknown*")
                    Wrapped(("The workspace \"" + st.info.client + "\" doesn't exist on this server.").c_str(), pal::Warn);
                Wrapped("Pick the workspace you use for this project (the folder where your files live). In P4V it's the "
                        "Workspace box under Connection > Open Connection.", pal::TextSecondary);
                ImGui::Dummy(ImVec2(0, Px(6)));
                if (st.workspacesLoading) {
                    Spinner(ImGui::GetFontSize() * 0.45f, 2.0f);
                    ImGui::SameLine(0, Px(10));
                    TextMuted("Looking up your workspaces...");
                } else if (!st.workspaces.empty()) {
                    const std::string me = ThisComputerName();
                    auto sameHost = [&](const WorkspaceInfo& w) {
                        if (me.empty() || w.host.empty()) return false;
                        return NormPath(w.host) == NormPath(me);
                    };
                    // Workspaces made for this computer first.
                    std::vector<const WorkspaceInfo*> order;
                    for (const auto& w : st.workspaces)
                        if (sameHost(w)) order.push_back(&w);
                    const size_t mine = order.size();
                    for (const auto& w : st.workspaces)
                        if (!sameHost(w)) order.push_back(&w);
                    const float rowH = std::floor(ImGui::GetTextLineHeight() * 2.0f + Px(10));
                    const float listH = std::min(rowH * static_cast<float>(order.size()), rowH * 5.0f) + Px(8);
                    if (ImGui::BeginChild("##wslist", ImVec2(0, listH), ImGuiChildFlags_Borders)) {
                        for (size_t i = 0; i < order.size(); ++i) {
                            const WorkspaceInfo& w = *order[i];
                            ImGui::PushID(static_cast<int>(i));
                            const ImVec2 p = ImGui::GetCursorScreenPos();
                            if (ImGui::Selectable("##ws", false, 0, ImVec2(0, rowH - Px(2)))) {
                                st.p4Client = w.name;
                                st.setupClient = w.name;
                                SaveSettings(st);
                                Connect(st);
                            }
                            ImDrawList* dl = ImGui::GetWindowDrawList();
                            const float pad = Px(8);
                            dl->AddText(ImVec2(p.x + pad, p.y + Px(3)), ImGui::GetColorU32(pal::TextPrimary), w.name.c_str());
                            std::string sub = w.root.empty() ? std::string("-") : w.root;
                            if (i < mine) sub += "   (this computer)";
                            dl->AddText(ImVec2(p.x + pad, p.y + Px(3) + ImGui::GetTextLineHeight()),
                                        ImGui::GetColorU32(i < mine ? pal::Accent : pal::TextMuted), sub.c_str());
                            ImGui::PopID();
                        }
                    }
                    ImGui::EndChild();
                } else {
                    TextMuted(st.workspacesError.empty() ? "No workspaces found for your user."
                                                         : ("Couldn't list workspaces: " + st.workspacesError).c_str());
                }
                ImGui::Dummy(ImVec2(0, Px(6)));
                TextMuted("Or type the name:");
                ImGui::SetNextItemWidth(-Px(120));
                const bool enter = ImGui::InputTextWithHint("##setupclient", "workspace name", &st.setupClient,
                                                            ImGuiInputTextFlags_EnterReturnsTrue);
                ImGui::SameLine();
                ImGui::BeginDisabled(Trim(st.setupClient).empty());
                if (PrimaryButton(ICO_REFRESH "  Connect", ImVec2(-FLT_MIN, 0)) || (enter && !Trim(st.setupClient).empty())) {
                    st.p4Client = Trim(st.setupClient);
                    SaveSettings(st);
                    Connect(st);
                }
                ImGui::EndDisabled();
            } else {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::PushStyleColor(ImGuiCol_Text, pal::TextSecondary);
                ImGui::TextUnformatted(FirstLine(st.connError).c_str());
                ImGui::PopStyleColor();
                ImGui::PopTextWrapPos();
                ImGui::Dummy(ImVec2(0, Px(6)));
                if (PrimaryButton(ICO_REFRESH "  Retry", ImVec2(Px(110), 0))) Connect(st);
            }

            ImGui::Dummy(ImVec2(0, Px(6)));
            ImGui::PushStyleColor(ImGuiCol_Text, pal::TextMuted);
            const bool details = ImGui::TreeNodeEx("Details", ImGuiTreeNodeFlags_SpanLabelWidth);
            ImGui::PopStyleColor();
            if (details) {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::PushStyleColor(ImGuiCol_Text, pal::TextSecondary);
                ImGui::TextUnformatted(st.connError.c_str());
                ImGui::Spacing();
                ImGui::TextUnformatted("Git4V uses your normal Perforce settings (P4PORT, P4USER, P4CLIENT from P4V or "
                                       "`p4 set`) unless you set a server or workspace here or in Settings. It never "
                                       "asks for your password.");
                ImGui::PopStyleColor();
                ImGui::PopTextWrapPos();
                ImGui::TreePop();
            }
        }
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

}  // namespace ui
}  // namespace gitp4
