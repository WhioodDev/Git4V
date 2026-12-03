// "Log" panel: every p4 command the backend ran, plus info/warnings/errors.
#include "imgui.h"
#include "ui/Actions.h"
#include "ui/UiCommon.h"

namespace gitp4 {
namespace ui {

void DrawLogPanel(AppState& st) {
    if (!st.showLog) return;  // collapsed behind the status bar toggle (opens itself on errors)
    if (!ImGui::Begin(GITP4_WIN_LOG, &st.showLog)) {
        ImGui::End();
        return;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, Px(8, 3));
    if (ImGui::Button("Clear")) st.log.clear();
    ImGui::SameLine();
    if (ImGui::Button(ICO_COPY "  Copy all")) {
        std::string all;
        for (const auto& e : st.log) all += e.time + "  " + e.text + "\n";
        ImGui::SetClipboardText(all.c_str());
    }
    ImGui::SameLine();
    CheckboxAccent("Auto-scroll", &st.logAutoScroll);
    ImGui::PopStyleVar();

    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal::BgApp);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Px(8, 6));
    const bool open = ImGui::BeginChild("logscroll", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding,
                                        ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::PopStyleVar();
    if (open) {
        PushMono(st, kFontMono);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Px(8), Px(3)));
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(st.log.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const LogEntry& e = st.log[static_cast<size_t>(i)];
                ImGui::TextColored(pal::TextMuted, "%s", e.time.c_str());
                ImGui::SameLine();
                ImVec4 c = ImGui::GetStyleColorVec4(ImGuiCol_Text);
                const char* prefix = "  ";
                switch (e.kind) {
                    case LogLine::Kind::Command: c = pal::DiffHunkText; prefix = "> "; break;
                    case LogLine::Kind::Warning: c = pal::Warn; prefix = "! "; break;
                    case LogLine::Kind::Error: c = pal::Danger; prefix = "x "; break;
                    default: break;
                }
                ImGui::PushStyleColor(ImGuiCol_Text, c);
                ImGui::TextUnformatted(prefix);
                ImGui::SameLine(0, 0);
                ImGui::TextUnformatted(e.text.c_str());
                ImGui::PopStyleColor();
            }
        }
        clipper.End();
        ImGui::PopStyleVar();
        PopFont();
        if (st.logScrollToBottom) {
            ImGui::SetScrollHereY(1.0f);
            st.logScrollToBottom = false;
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::End();
}

}  // namespace ui
}  // namespace gitp4
