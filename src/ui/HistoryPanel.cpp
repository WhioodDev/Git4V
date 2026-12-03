// "History" tab: submitted changes (read-only), files of the selected change, diff on select.
#include <algorithm>
#include <cmath>

#include "imgui.h"
#include "ui/Actions.h"
#include "ui/UiCommon.h"

namespace gitp4 {
namespace ui {

static std::string Ellipsize(ImFont* font, float size, const std::string& s, float maxW) {
    if (font->CalcTextSizeA(size, FLT_MAX, 0.0f, s.c_str()).x <= maxW) return s;
    std::string t = s;
    while (!t.empty() && font->CalcTextSizeA(size, FLT_MAX, 0.0f, (t + "...").c_str()).x > maxW) t.pop_back();
    return t + "...";
}

// Two-line row: semibold summary + right-aligned mono #number / "user · time" muted.
static bool HistoryRow(const AppState& st, const Changelist& c, bool selected, float rowH, int& goBack) {
    ImGui::PushID(c.number);
    // Changes newer than the point the workspace was put back to are not in the workspace now.
    const bool future = st.workspaceAt > 0 && c.number > st.workspaceAt;
    const auto dim = [future](ImVec4 col) {
        if (future) col.w *= 0.4f;
        return col;
    };
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, selected ? pal::BgSelectedPressed : pal::BgHover);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Px(4));
    const bool clicked = ImGui::Selectable("##h", selected, ImGuiSelectableFlags_None, ImVec2(0, rowH));
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
        ImGui::Text("Change %d by %s@%s", c.number, c.user.c_str(), c.client.c_str());
        ImGui::Separator();
        ImGui::TextUnformatted(c.description.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    if (ImGui::BeginPopupContextItem("rowmenu")) {
        if (ImGui::MenuItem("Go back to this change")) goBack = c.number;
        ImGui::EndPopup();
    }
    const float w = ImGui::GetItemRectSize().x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float x = p.x + Px(8);
    const float top = p.y + Px(5);
    // number (mono, muted, right)
    char num[24];
    std::snprintf(num, sizeof(num), "#%d", c.number);
    ImFont* mono = st.monoFont ? st.monoFont : ImGui::GetFont();
    const float monoSize = kFontMono * Scale();
    const float numW = mono->CalcTextSizeA(monoSize, FLT_MAX, 0.0f, num).x;
    const float fs = ImGui::GetFontSize();
    dl->AddText(mono, monoSize, ImVec2(p.x + w - Px(8) - numW, top + (fs - monoSize) * 0.5f),
                ImGui::GetColorU32(dim(pal::TextMuted)), num);
    // summary
    ImFont* bold = st.boldFont ? st.boldFont : ImGui::GetFont();
    const std::string summary = Ellipsize(bold, fs, FirstLine(c.description), w - Px(24) - numW);
    dl->AddText(bold, fs, ImVec2(x, top), ImGui::GetColorU32(dim(pal::TextPrimary)), summary.c_str());
    // meta line
    const float small = kFontSmall * Scale();
    const std::string meta = c.user + "  \xC2\xB7  " + RelativeTime(c.time);
    dl->AddText(ImGui::GetFont(), small, ImVec2(x, top + ImGui::GetTextLineHeight() + Px(1)),
                ImGui::GetColorU32(dim(pal::TextMuted)), meta.c_str());
    ImGui::PopID();
    return clicked;
}

void DrawHistoryPanel(AppState& st) {
    const bool visible = ImGui::Begin(GITP4_WIN_HISTORY);
    if (!visible) {
        ImGui::End();
        return;
    }
    if (!st.focusTabPending && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) st.lastTab = "history";
    if (st.conn != ConnState::Connected) {
        if (st.conn == ConnState::Connecting) SkeletonRows(5);
        else EmptyState(st, ICO_DISCONNECTED, "Not connected", "Submitted changes show up here once Git4V can reach Perforce.");
        ImGui::End();
        return;
    }
    if (!st.historyRequested) LoadHistory(st);  // lazily, when the tab is first shown

    ImGui::AlignTextToFramePadding();
    PushBold(st);
    ImGui::TextColored(pal::TextSecondary, "Submitted changes");
    PopFont();
    ImGui::SameLine(0, Px(8));
    if (st.historyLoading) {
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (ImGui::GetFrameHeight() - ImGui::GetFontSize() * 0.7f) * 0.5f);
        Spinner(ImGui::GetFontSize() * 0.35f, 2.0f);
    } else {
        CountBadge(static_cast<int>(st.history.size()), pal::BgActive, pal::TextSecondary);
    }
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - ImGui::GetFrameHeight()));
    if (IconButton("reload", ICO_REFRESH, "Reload history", !st.historyLoading)) LoadHistory(st);

    if (st.workspaceAt > 0) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ColWarn(), "Workspace is at change %d", st.workspaceAt);
        ImGui::SameLine();
        ImGui::BeginDisabled(st.pullPreparing);
        if (ImGui::SmallButton("Back to latest")) RequestPull(st);
        ImGui::EndDisabled();
    }
    const float avail = ImGui::GetContentRegionAvail().y;
    const float rowH = std::floor(ImGui::GetTextLineHeight() + kFontSmall * Scale() * 1.25f + Px(11));
    const float listH = std::max(rowH * 3.0f, avail * 0.55f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal::BgApp);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Px(4, 4));
    if (ImGui::BeginChild("changes", ImVec2(0, listH), ImGuiChildFlags_ResizeY | ImGuiChildFlags_Borders |
                                                         ImGuiChildFlags_AlwaysUseWindowPadding)) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, Px(2)));
        if (!st.historyLoaded && st.history.empty()) SkeletonRows(5);
        int clicked = 0, goBack = 0;
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(st.history.size()), rowH + Px(2));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const Changelist& c = st.history[static_cast<size_t>(i)];
                if (HistoryRow(st, c, st.selectedChange == c.number, rowH, goBack)) clicked = c.number;
            }
        }
        clipper.End();
        if (st.historyLoaded && static_cast<int>(st.history.size()) >= st.historyMax) {
            ImGui::Dummy(ImVec2(0, Px(4)));
            ImGui::BeginDisabled(st.historyLoading);
            if (ImGui::Button("Load more", ImVec2(-FLT_MIN, 0))) {
                st.historyMax += 50;
                LoadHistory(st);
            }
            ImGui::EndDisabled();
        }
        ImGui::PopStyleVar();
        if (clicked) SelectHistoryChange(st, clicked);
        if (goBack) RequestGoBack(st, goBack);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // files of the selected change
    ImGui::Dummy(ImVec2(0, Px(4)));
    if (st.selectedChange == 0) {
        EmptyState(st, ICO_HISTORY, "No change selected", "Pick a change above to see its files.");
    } else if (st.detailLoading) {
        SkeletonRows(3);
    } else if (st.detail.change.number == st.selectedChange) {
        const Changelist& c = st.detail.change;
        PushBold(st, kFontTitle);
        ImGui::Text("Change %d", c.number);
        PopFont();
        ImGui::SameLine(0, Px(8));
        PushSmall();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + Px(2));
        ImGui::TextColored(pal::TextMuted, "%s  %s@%s  \xC2\xB7  %s", ICO_USER, c.user.c_str(), c.client.c_str(),
                           RelativeTime(c.time).c_str());
        PopFont();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, pal::TextSecondary);
        ImGui::TextUnformatted(Trim(c.description).c_str());
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, Px(2)));
        ImGui::Separator();
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, Px(6, 2));
        if (ImGui::BeginChild("files")) {
            const float lineH = ImGui::GetTextLineHeight();
            const float fileRowH = std::floor(lineH + Px(6));
            for (size_t i = 0; i < st.detail.files.size(); ++i) {
                const DescribedFile& f = st.detail.files[i];
                ImGui::PushID(static_cast<int>(i));
                const bool sel = st.selectedHistoryFile == static_cast<int>(i);
                const ImVec2 p = ImGui::GetCursorScreenPos();
                ImGui::PushStyleColor(ImGuiCol_HeaderHovered, sel ? pal::BgSelectedPressed : pal::BgHover);
                if (ImGui::Selectable("##f", sel, ImGuiSelectableFlags_None, ImVec2(0, fileRowH)))
                    SelectHistoryFile(st, static_cast<int>(i));
                ImGui::PopStyleColor();
                ImGui::SetItemTooltip("%s#%d (%s, %s)", f.depotPath.c_str(), f.rev, ToString(f.action), f.fileType.c_str());
                ImDrawList* dl = ImGui::GetWindowDrawList();
                const float pillH = std::floor(Px(16));
                float x = p.x + Px(4);
                StatusPill(dl, ImVec2(x, p.y + std::floor((fileRowH - pillH) * 0.5f)), pillH, f.action);
                x += pillH + Px(8);
                const float ty = p.y + std::floor((fileRowH - lineH) * 0.5f);
                const std::string name = FileName(f.depotPath) + "#" + std::to_string(f.rev);
                ImFont* nf = sel && st.boldFont ? st.boldFont : ImGui::GetFont();
                dl->AddText(nf, ImGui::GetFontSize(), ImVec2(x, ty), ImGui::GetColorU32(pal::TextPrimary), name.c_str());
                x += nf->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, 0.0f, name.c_str()).x + Px(8);
                FileEntry fe;
                fe.depotPath = f.depotPath;
                const std::string dir = DisplayDir(st, fe);
                const float small = kFontSmall * Scale();
                dl->AddText(ImGui::GetFont(), small, ImVec2(x, ty + (ImGui::GetFontSize() - small) * 0.5f),
                            ImGui::GetColorU32(pal::TextMuted), dir.c_str());
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
    }
    ImGui::End();
}

}  // namespace ui
}  // namespace gitp4
